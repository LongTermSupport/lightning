#include "ai/runtimes/bergamot/BergamotBackend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <utility>

namespace lightning::ai::bergamot {

namespace {

constexpr int kMaxLoadedModels = 2;

struct TextChunk
{
    QString text;
    QString separator;
};

int characterCount(const QString &text)
{
    int count = 0;
    for (int i = 0; i < text.size(); ++i) {
        if (text.at(i).isHighSurrogate() && i + 1 < text.size()
            && text.at(i + 1).isLowSurrogate()) {
            ++i;
        }
        ++count;
    }
    return count;
}

QList<TextChunk> chunkText(const QString &text)
{
    QList<TextChunk> chunks;
    const int size = text.size();
    int start = 0;
    while (start < size) {
        int end = qMin(start + kMaxTranslationChunkChars, size);
        const int paragraph = text.indexOf(QStringLiteral("\n\n"), start);
        if (paragraph > start && paragraph < end)
            end = paragraph;
        if (end < size && text.at(end - 1).isHighSurrogate())
            --end;
        if (end <= start)
            end = qMin(start + kMaxTranslationChunkChars, size);

        TextChunk chunk;
        chunk.text = text.mid(start, end - start);
        int next = end;
        if (next + 1 < size && text.at(next) == QLatin1Char('\n')
            && text.at(next + 1) == QLatin1Char('\n')) {
            int separatorEnd = next;
            while (separatorEnd < size
                   && text.at(separatorEnd) == QLatin1Char('\n')) {
                ++separatorEnd;
            }
            chunk.separator = text.mid(next, separatorEnd - next);
            next = separatorEnd;
        }
        chunks.append(chunk);
        start = next;
    }
    return chunks;
}

ErrorCode errorFor(const QString &id, ErrorCode fallback)
{
    if (const auto error = errorFromId(id))
        return *error;
    return fallback;
}

QStringList requestedModels(const QJsonObject &params)
{
    QStringList paths;
    const QJsonArray array = params.value(QStringLiteral("models")).toArray();
    for (const QJsonValue &value : array) {
        const QString path = value.toString();
        if (!path.isEmpty())
            paths.append(path);
    }
    return paths;
}

} // namespace

BergamotBackend::BergamotBackend(EngineFactory factory)
    : m_factory(std::move(factory))
{
}

BergamotBackend::~BergamotBackend() = default;

QJsonObject BergamotBackend::hello() const
{
    QString version;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        version = m_version;
    }
    return {{QStringLiteral("protocol"), 1},
            {QStringLiteral("engine"), QStringLiteral("bergamot")},
            {QStringLiteral("engineVersion"), version},
            {QStringLiteral("capabilities"),
             QJsonArray{QStringLiteral("translation")}},
            {QStringLiteral("modelFormats"),
             QJsonArray{QStringLiteral("bergamot")}},
            {QStringLiteral("maxThreads"), 0}};
}

QJsonObject BergamotBackend::probe(const QString &modelPath,
                                   Capability capability)
{
    if (capability != Capability::Translation) {
        return {{QStringLiteral("ok"), false},
                {QStringLiteral("error"), errorId(ErrorCode::UnsupportedFormat)}};
    }
    if (!validateModelDir(modelPath, nullptr)) {
        return {{QStringLiteral("ok"), false},
                {QStringLiteral("error"), errorId(ErrorCode::ModelIncompatible)}};
    }

    const PairInfo info = readPairInfo(modelPath);
    QStringList languages = info.languages;
    QJsonArray pairs;
    for (const auto &pair : info.pairs) {
        pairs.append(QJsonArray{pair.first, pair.second});
        for (const QString &language : {pair.first, pair.second}) {
            if (!languages.contains(language))
                languages.append(language);
        }
    }

    QJsonObject reply{
        {QStringLiteral("ok"), true},
        {QStringLiteral("format"), QStringLiteral("bergamot")},
        {QStringLiteral("languages"), QJsonArray::fromStringList(languages)},
        {QStringLiteral("languagePairs"), pairs}};
    if (!info.modelId.isEmpty())
        reply.insert(QStringLiteral("id"), info.modelId);
    return reply;
}

bool BergamotBackend::load(const QString &modelPath, Capability capability,
                           int threads, QString *error)
{
    Q_UNUSED(threads);
    auto fail = [error](const QString &reason) {
        if (error)
            *error = reason;
        return false;
    };

    if (capability != Capability::Translation)
        return fail(errorId(ErrorCode::UnsupportedFormat));
    if (!m_factory)
        return fail(errorId(ErrorCode::EngineFailed));
    if (!validateModelDir(modelPath, error))
        return false;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_loadedPaths.contains(modelPath))
            return true;
    }

    std::unique_ptr<TranslationEngine> engine = m_factory();
    if (!engine)
        return fail(errorId(ErrorCode::EngineFailed));
    QString engineError;
    if (!engine->loadPair(modelPath, &engineError)) {
        return fail(engineError.isEmpty()
                        ? errorId(ErrorCode::ModelIncompatible)
                        : engineError);
    }
    const QString version = engine->version();
    const PairInfo info = readPairInfo(modelPath);

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_loadedPaths.contains(modelPath))
        return true;
    // A distinct third directory starts a new job's model set.
    if (m_loadedPaths.size() >= kMaxLoadedModels) {
        m_engines.clear();
        m_pairs.clear();
        m_loadedPaths.clear();
        m_version.clear();
    }
    m_engines.append(std::shared_ptr<TranslationEngine>(std::move(engine)));
    m_pairs.append(info);
    m_loadedPaths.append(modelPath);
    if (m_version.isEmpty())
        m_version = version;
    return true;
}

void BergamotBackend::unload()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_engines.clear();
    m_pairs.clear();
    m_loadedPaths.clear();
    m_version.clear();
}

JobResult BergamotBackend::run(Capability capability,
                               const QJsonObject &params,
                               const QJsonObject &payloadInfo,
                               const QByteArray &payload,
                               const RunContext &context)
{
    Q_UNUSED(payloadInfo);
    JobResult result;
    result.capability = capability;
    result.engineId = QStringLiteral("bergamot");
    if (capability != Capability::Translation) {
        result.error = ErrorCode::UnsupportedFormat;
        return result;
    }

    const QStringList requested = requestedModels(params);
    if (int(requested.size()) > kMaxLoadedModels) {
        result.error = ErrorCode::ModelIncompatible;
        return result;
    }
    if (!requested.isEmpty()) {
        bool sameSet = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            sameSet = requested == m_loadedPaths;
        }
        if (!sameSet) {
            unload();
            for (const QString &path : requested) {
                QString error;
                if (!load(path, capability, 0, &error)) {
                    result.error = errorFor(error, ErrorCode::ModelMissing);
                    std::lock_guard<std::mutex> lock(m_mutex);
                    result.engineVersion = m_version;
                    return result;
                }
            }
        }
    }

    QList<std::shared_ptr<TranslationEngine>> engines;
    QList<PairInfo> pairs;
    QStringList paths;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        engines = m_engines;
        pairs = m_pairs;
        paths = m_loadedPaths;
        result.engineVersion = m_version;
    }

    if (engines.isEmpty()) {
        result.error = ErrorCode::ModelMissing;
        return result;
    }

    QString target;
    if (!pairs.isEmpty()) {
        result.modelId = pairs.last().modelId;
        if (!pairs.last().pairs.isEmpty())
            target = pairs.last().pairs.first().second;
    }
    result.language = target.isEmpty()
        ? params.value(QStringLiteral("target")).toString()
        : target;
    result.extra.insert(QStringLiteral("models"),
                        QJsonArray::fromStringList(paths));

    if (payload.size() > kMaxTranslationChars * 4) {
        result.error = ErrorCode::InputTooLarge;
        return result;
    }
    const QString text = QString::fromUtf8(payload);
    if (characterCount(text) > kMaxTranslationChars) {
        result.error = ErrorCode::InputTooLarge;
        return result;
    }

    const QList<TextChunk> chunks = chunkText(text);
    const int chunkCount = int(chunks.size());
    result.extra.insert(QStringLiteral("chunks"), chunkCount);
    if (chunkCount == 0)
        return result;

    QString assembled;
    for (int i = 0; i < chunkCount; ++i) {
        if (context.cancelled.load()) {
            result.error = ErrorCode::Cancelled;
            return result;
        }
        QString translated = chunks.at(i).text;
        for (const std::shared_ptr<TranslationEngine> &engine : engines) {
            QString error;
            translated = engine->translate(translated, context.cancelled, &error);
            if (!error.isEmpty()) {
                result.error = context.cancelled.load()
                    ? ErrorCode::Cancelled
                    : errorFor(error, ErrorCode::EngineFailed);
                return result;
            }
            if (context.cancelled.load()) {
                result.error = ErrorCode::Cancelled;
                return result;
            }
        }
        assembled += translated;
        assembled += chunks.at(i).separator;
        if (context.progress)
            context.progress(double(i + 1) / double(chunkCount));
    }

    result.text = assembled;
    return result;
}

bool BergamotBackend::validateModelDir(const QString &modelDir, QString *error)
{
    auto fail = [error](const char *reason) {
        if (error)
            *error = QString::fromLatin1(reason);
        return false;
    };

    if (!QFileInfo(modelDir).isDir())
        return fail("model_incompatible");
    const QStringList names =
        QDir(modelDir).entryList(QDir::Files, QDir::Name);
    auto has = [&names](const QRegularExpression &pattern) {
        for (const QString &name : names) {
            if (pattern.match(name).hasMatch())
                return true;
        }
        return false;
    };

    static const QRegularExpression model(
        QStringLiteral("^model(\\..+)?\\.bin$"));
    static const QRegularExpression vocab(
        QStringLiteral("^vocab(\\..+)?\\.spm$"));
    static const QRegularExpression sourceVocab(
        QStringLiteral("^srcvocab(\\..+)?\\.spm$"));
    static const QRegularExpression targetVocab(
        QStringLiteral("^trgvocab(\\..+)?\\.spm$"));
    static const QRegularExpression shortlist(
        QStringLiteral("^lex(\\..+)?\\.s2t\\.bin$"));

    if (!has(model))
        return fail("model_incompatible");
    if (!has(vocab) && !(has(sourceVocab) && has(targetVocab)))
        return fail("model_incompatible");
    if (!has(shortlist))
        return fail("model_incompatible");
    return true;
}

BergamotBackend::PairInfo BergamotBackend::readPairInfo(const QString &modelDir)
{
    PairInfo info;
    QFile file(modelDir + QStringLiteral("/model.json"));
    if (!file.open(QIODevice::ReadOnly))
        return info;

    QJsonParseError parseError;
    const QJsonDocument document =
        QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return info;

    const QJsonObject object = document.object();
    info.modelId = object.value(QStringLiteral("id")).toString();
    const QJsonArray languages = object.value(QStringLiteral("languages")).toArray();
    for (const QJsonValue &value : languages) {
        const QString language = value.toString();
        if (!language.isEmpty())
            info.languages.append(language);
    }
    const QJsonArray pairs = object.value(QStringLiteral("languagePairs")).toArray();
    for (const QJsonValue &value : pairs) {
        const QJsonArray pair = value.toArray();
        if (pair.size() == 2)
            info.pairs.append({pair.at(0).toString(), pair.at(1).toString()});
    }
    return info;
}

} // namespace lightning::ai::bergamot
