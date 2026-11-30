#include "ai/AiEngineRegistry.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>

namespace lightning::ai {

namespace {

constexpr char kRuntimePrefix[] = "lightning-ai-";

void applyHelloFields(EngineInfo &info, const QJsonObject &hello)
{
    info.version = hello.value(QStringLiteral("engineVersion")).toString();
    info.installed = true;

    QList<Capability> capabilities;
    const QJsonArray caps = hello.value(QStringLiteral("capabilities")).toArray();
    for (const QJsonValue &value : caps) {
        if (const auto capability = capabilityFromId(value.toString()))
            capabilities.append(*capability);
    }
    info.capabilities = capabilities;

    QStringList formats;
    const QJsonArray modelFormats = hello.value(QStringLiteral("modelFormats")).toArray();
    for (const QJsonValue &value : modelFormats)
        formats.append(value.toString());
    info.modelFormats = formats;
}

} // namespace

AiEngineRegistry::AiEngineRegistry(AiRuntimeFactory *factory, QObject *parent)
    : QObject(parent)
    , m_factory(factory)
{
}

void AiEngineRegistry::setSearchDirectoriesForTest(const QStringList &directories)
{
    m_searchOverride = directories;
    m_searchOverrideSet = true;
}

QStringList AiEngineRegistry::searchDirectories() const
{
    if (m_searchOverrideSet)
        return m_searchOverride;

    QStringList directories;
    const QString runtimeDir = qEnvironmentVariable("LIGHTNING_AI_RUNTIME_DIR");
    if (!runtimeDir.isEmpty())
        directories.append(runtimeDir);

    const QString appDir = QCoreApplication::applicationDirPath();
    directories.append(appDir + QStringLiteral("/ai-runtimes"));
    directories.append(QDir::cleanPath(appDir + QStringLiteral("/../libexec/lightning")));
    directories.append(appDir);
    return directories;
}

void AiEngineRegistry::refresh()
{
    static const QRegularExpression pattern(
        QStringLiteral("^lightning-ai-[a-z0-9]+(\\.exe)?$"));
    const bool allowMock = qEnvironmentVariable("LIGHTNING_AI_ALLOW_MOCK") == QLatin1String("1");
    const qsizetype prefixLength = qsizetype(sizeof(kRuntimePrefix) - 1);

    QMap<QString, EngineInfo> found;
    for (const QString &directoryPath : searchDirectories()) {
        QDir directory(directoryPath);
        if (!directory.exists())
            continue;

        const QFileInfoList files = directory.entryInfoList(
            QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &file : files) {
            const QString name = file.fileName();
            if (!pattern.match(name).hasMatch())
                continue;

            QString id = name.mid(prefixLength);
            if (id.endsWith(QLatin1String(".exe")))
                id.chop(4);
            if (id == QLatin1String("mock") && !allowMock)
                continue;
            if (found.contains(id))
                continue;

            EngineInfo info;
            info.id = id;
            info.path = file.absoluteFilePath();
            info.installed = true;

            const CacheEntry cached = m_cache.value(id);
            if (cached.helloDone && cached.path == info.path
                && cached.size == file.size()
                && cached.modified == file.lastModified()) {
                info = cached.answer;
                info.id = id;
                info.path = file.absoluteFilePath();
                info.installed = true;
            }
            found.insert(id, info);
        }
    }

    m_engines = found;
    emit enginesChanged();
}

QList<EngineInfo> AiEngineRegistry::engines(Capability capability) const
{
    QList<EngineInfo> result;
    for (const EngineInfo &info : m_engines) {
        if (info.capabilities.contains(capability))
            result.append(info);
    }
    return result;
}

std::optional<EngineInfo> AiEngineRegistry::engine(const QString &id) const
{
    auto it = m_engines.constFind(id);
    if (it == m_engines.constEnd())
        return std::nullopt;
    return it.value();
}

void AiEngineRegistry::ensureHello(const QString &engineId,
                                   std::function<void(const EngineInfo &)> callback)
{
    auto it = m_engines.find(engineId);
    if (it == m_engines.end()) {
        if (callback)
            callback(EngineInfo{});
        return;
    }

    const QFileInfo file(it->path);
    const CacheEntry cached = m_cache.value(engineId);
    if (cached.helloDone && cached.path == it->path && cached.size == file.size()
        && cached.modified == file.lastModified()) {
        if (callback)
            callback(cached.answer);
        return;
    }

    m_pending[engineId].append(std::move(callback));
    if (m_inFlight.value(engineId).serial != 0)
        return;

    startHello(engineId);
}

void AiEngineRegistry::startHello(const QString &engineId, bool retried)
{
    auto it = m_engines.find(engineId);
    if (it == m_engines.end())
        return;

    const QFileInfo file(it->path);
    const quint64 serial = ++m_helloSerial;
    m_inFlight.insert(engineId, InFlightHello{serial, it->path, file.size(),
                                              file.lastModified(), retried});
    ++m_spawnCount;
    AiRuntime *runtime = m_factory ? m_factory->runtimeFor(engineId, it->path) : nullptr;
    if (!runtime) {
        finishHello(engineId, serial, false, {});
        return;
    }

    if (!m_connections.contains(runtime)) {
        m_connections.insert(runtime);
        connect(runtime, &QObject::destroyed, this, [this, runtime] {
            m_connections.remove(runtime);
        });
    }
    if (m_helloConnection)
        QObject::disconnect(m_helloConnection);
    m_helloConnection = connect(runtime, &AiRuntime::helloFinished, this,
                                [this, engineId, serial](bool ok,
                                                         const QJsonObject &hello) {
                                    finishHello(engineId, serial, ok, hello);
                                });

    runtime->restart();
    if (m_inFlight.value(engineId).serial == serial)
        runtime->hello();
}

void AiEngineRegistry::finishHello(const QString &engineId, quint64 serial, bool ok,
                                   const QJsonObject &hello)
{
    const InFlightHello inFlight = m_inFlight.value(engineId);
    if (serial == 0 || inFlight.serial != serial)
        return;

    auto it = m_engines.find(engineId);
    if (it == m_engines.end()) {
        m_inFlight.remove(engineId);
        const auto callbacks = m_pending.take(engineId);
        for (const auto &callback : callbacks) {
            if (callback)
                callback(EngineInfo{});
        }
        return;
    }

    const QFileInfo file(it->path);
    if (inFlight.path != it->path || inFlight.size != file.size()
        || inFlight.modified != file.lastModified()) {
        startHello(engineId, inFlight.retried);
        return;
    }

    if (!ok) {
        const bool retried = inFlight.retried;
        m_inFlight.remove(engineId);
        if (!retried) {
            startHello(engineId, true);
            return;
        }
        const auto callbacks = m_pending.take(engineId);
        const EngineInfo answer = it.value();
        for (const auto &callback : callbacks) {
            if (callback)
                callback(answer);
        }
        emit enginesChanged();
        return;
    }

    m_inFlight.remove(engineId);
    applyHelloFields(*it, hello);

    CacheEntry cache;
    cache.path = it->path;
    cache.size = file.size();
    cache.modified = file.lastModified();
    cache.helloDone = true;
    cache.answer = it.value();
    m_cache.insert(engineId, cache);

    const QList<std::function<void(const EngineInfo &)>> callbacks =
        m_pending.take(engineId);
    const EngineInfo answer = it.value();
    for (const auto &callback : callbacks) {
        if (callback)
            callback(answer);
    }
    emit enginesChanged();
}

} // namespace lightning::ai
