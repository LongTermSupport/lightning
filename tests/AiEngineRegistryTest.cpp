#include "ai/AiEngineRegistry.h"
#include "ai/AiRuntimeClient.h"
#include "ai/AiTypes.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using lightning::ai::AiEngineRegistry;
using lightning::ai::AiRuntime;
using lightning::ai::AiRuntimeFactory;
using lightning::ai::Capability;
using lightning::ai::EngineInfo;

class AiRegistryFakeRuntime : public AiRuntime
{
    Q_OBJECT

public:
    using AiRuntime::AiRuntime;

    void hello() override
    {
        ++helloCalls;
        if (replayCached && !cachedReply.isEmpty()) {
            if (autoHello)
                emit helloFinished(true, cachedReply);
            return;
        }
        cachedReply = replyFor(version, capabilities);
        replayCached = true;
        if (autoHello)
            emit helloFinished(true, cachedReply);
    }

    void restart() override
    {
        ++restarts;
        replayCached = false;
        cachedReply = {};
    }

    QJsonObject replyFor(const QString &engineVersion,
                         const QStringList &capabilityIds) const
    {
        QJsonObject info;
        info.insert(QStringLiteral("protocol"), 1);
        info.insert(QStringLiteral("engine"), engineId);
        info.insert(QStringLiteral("engineVersion"), engineVersion);
        QJsonArray caps;
        for (const QString &id : capabilityIds)
            caps.append(id);
        info.insert(QStringLiteral("capabilities"), caps);
        info.insert(QStringLiteral("modelFormats"), QJsonArray{QStringLiteral("mock")});
        return info;
    }

    void completeHello(const QString &engineVersion = QString(),
                       const QStringList &capabilityIds = QStringList{})
    {
        const QString replyVersion = engineVersion.isEmpty() ? version : engineVersion;
        const QStringList replyCapabilities =
            capabilityIds.isEmpty() ? capabilities : capabilityIds;
        cachedReply = replyFor(replyVersion, replyCapabilities);
        replayCached = true;
        emit helloFinished(true, cachedReply);
    }

    void completeCachedHello()
    {
        if (cachedReply.isEmpty())
            cachedReply = replyFor(version, capabilities);
        emit helloFinished(true, cachedReply);
    }

    void failHello() { emit helloFinished(false, {}); }

    quint64 probe(const QString &, Capability) override { return 0; }
    quint64 load(const QString &, Capability, int) override { return 0; }
    void run(quint64, const lightning::ai::JobRequest &) override {}
    void cancel(quint64) override {}
    void shutdown() override {}

    QString version = QStringLiteral("1.0.0");
    QString engineId = QStringLiteral("foo");
    bool reportRequestedId = true;
    QStringList capabilities = {QStringLiteral("transcription")};
    QJsonObject cachedReply;
    int helloCalls = 0;
    int restarts = 0;
    bool autoHello = true;
    bool replayCached = false;
};

class AiRegistryFakeFactory : public AiRuntimeFactory
{
public:
    AiRuntime *runtimeFor(const QString &engineId, const QString &) override
    {
        AiRegistryFakeRuntime *result = &runtime;
        if (!sequence.isEmpty())
            result = sequence.value(qMin(calls, sequence.size() - 1));
        if (result->reportRequestedId)
            result->engineId = engineId;
        ++calls;
        return result;
    }

    AiRegistryFakeRuntime runtime;
    QList<AiRegistryFakeRuntime *> sequence;
    int calls = 0;
};

namespace {

bool writeFile(const QString &path, const QByteArray &contents = QByteArrayLiteral("x"))
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    return file.write(contents) == contents.size();
}

} // namespace

class AiEngineRegistryTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void cleanup();
    void listingMatchesTheNamePatternAndMockNeedsOptIn();
    void searchOrderUsesTheFirstHit();
    void refreshNeverSpawns();
    void ensureHelloIsLazyAndCached();
    void staleHelloFromAReplacedRuntimeIsIgnored();
    void sameRuntimeIsRestartedWhenTheFingerprintChanges();
    void midFlightFingerprintChangeReissuesTheProbe();
    void helloWithAForeignEngineIdIsRefused();
    void helloWithAForeignCapabilityIsRefused();
    void transientHelloFailureIsRetriedOnTheSameExecutable();
};

void AiEngineRegistryTest::cleanup()
{
    qunsetenv("LIGHTNING_AI_ALLOW_MOCK");
}

void AiEngineRegistryTest::listingMatchesTheNamePatternAndMockNeedsOptIn()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-foo"))));
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-mock"))));
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-Bad"))));
    QVERIFY(writeFile(directory.filePath(QStringLiteral("not-ai"))));

    AiRegistryFakeFactory factory;
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});

    qunsetenv("LIGHTNING_AI_ALLOW_MOCK");
    registry.refresh();

    QVERIFY(registry.engine(QStringLiteral("foo")).has_value());
    QVERIFY(!registry.engine(QStringLiteral("mock")).has_value());
    QVERIFY(!registry.engine(QStringLiteral("Bad")).has_value());
    QVERIFY(!registry.engine(QStringLiteral("not-ai")).has_value());
    QCOMPARE(factory.calls, 0);
    QCOMPARE(registry.spawnCountForTest(), 0);

    qputenv("LIGHTNING_AI_ALLOW_MOCK", "1");
    registry.refresh();
    QVERIFY(registry.engine(QStringLiteral("mock")).has_value());
}

void AiEngineRegistryTest::searchOrderUsesTheFirstHit()
{
    QTemporaryDir first;
    QTemporaryDir second;
    QVERIFY(first.isValid());
    QVERIFY(second.isValid());
    QVERIFY(writeFile(first.filePath(QStringLiteral("lightning-ai-foo"))));
    QVERIFY(writeFile(second.filePath(QStringLiteral("lightning-ai-foo"))));

    AiRegistryFakeFactory factory;
    AiEngineRegistry registry(&factory);

    registry.setSearchDirectoriesForTest({first.path(), second.path()});
    registry.refresh();
    QCOMPARE(registry.engine(QStringLiteral("foo"))->path,
             QFileInfo(first.filePath(QStringLiteral("lightning-ai-foo")))
                 .absoluteFilePath());

    registry.setSearchDirectoriesForTest({second.path(), first.path()});
    registry.refresh();
    QCOMPARE(registry.engine(QStringLiteral("foo"))->path,
             QFileInfo(second.filePath(QStringLiteral("lightning-ai-foo")))
                 .absoluteFilePath());
}

void AiEngineRegistryTest::refreshNeverSpawns()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-foo"))));

    AiRegistryFakeFactory factory;
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});

    registry.refresh();
    registry.refresh();

    QCOMPARE(registry.spawnCountForTest(), 0);
    QCOMPARE(factory.calls, 0);
    QCOMPARE(factory.runtime.helloCalls, 0);
}

void AiEngineRegistryTest::ensureHelloIsLazyAndCached()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("lightning-ai-foo"));
    QVERIFY(writeFile(path));

    AiRegistryFakeFactory factory;
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    int callbacks = 0;
    QList<Capability> capabilities;
    const auto callback = [&](const EngineInfo &info) {
        ++callbacks;
        capabilities = info.capabilities;
    };

    registry.ensureHello(QStringLiteral("foo"), callback);
    QCOMPARE(callbacks, 1);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QCOMPARE(factory.calls, 1);
    QVERIFY(capabilities.contains(Capability::Transcription));
    QCOMPARE(registry.engines(Capability::Transcription).size(), 1);

    registry.ensureHello(QStringLiteral("foo"), callback);
    QCOMPARE(callbacks, 2);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QCOMPARE(factory.calls, 1);

    QVERIFY(writeFile(path, QByteArrayLiteral("changed-size")));
    registry.ensureHello(QStringLiteral("foo"), callback);
    QCOMPARE(callbacks, 3);
    QCOMPARE(registry.spawnCountForTest(), 2);
    QCOMPARE(factory.calls, 2);

    registry.refresh();
    QCOMPARE(registry.spawnCountForTest(), 2);
    QVERIFY(registry.engine(QStringLiteral("foo"))->capabilities.contains(
        Capability::Transcription));
}

void AiEngineRegistryTest::staleHelloFromAReplacedRuntimeIsIgnored()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("lightning-ai-foo"));
    QVERIFY(writeFile(path));

    AiRegistryFakeRuntime firstRuntime;
    firstRuntime.autoHello = false;
    AiRegistryFakeRuntime replacementRuntime;
    replacementRuntime.autoHello = false;

    AiRegistryFakeFactory factory;
    factory.sequence = {&firstRuntime, &replacementRuntime};

    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    QString firstVersion;
    QString replacementVersion;
    registry.ensureHello(QStringLiteral("foo"),
                         [&](const EngineInfo &info) { firstVersion = info.version; });
    QCOMPARE(factory.calls, 1);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QVERIFY(firstVersion.isEmpty());

    QVERIFY(writeFile(path, QByteArrayLiteral("changed-size")));
    registry.refresh();
    registry.ensureHello(QStringLiteral("foo"),
                         [&](const EngineInfo &info) {
                             replacementVersion = info.version;
                         });
    QCOMPARE(factory.calls, 2);
    QCOMPARE(registry.spawnCountForTest(), 2);

    replacementRuntime.completeHello(QStringLiteral("2.0"));
    QCOMPARE(firstVersion, QStringLiteral("2.0"));
    QCOMPARE(replacementVersion, QStringLiteral("2.0"));
    QCOMPARE(registry.engine(QStringLiteral("foo"))->version, QStringLiteral("2.0"));

    firstRuntime.completeHello(QStringLiteral("1.0"));
    QCOMPARE(registry.engine(QStringLiteral("foo"))->version, QStringLiteral("2.0"));
}

void AiEngineRegistryTest::sameRuntimeIsRestartedWhenTheFingerprintChanges()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("lightning-ai-foo"));
    QVERIFY(writeFile(path));

    AiRegistryFakeRuntime runtime;
    runtime.version = QStringLiteral("1.0.0");
    AiRegistryFakeFactory factory;
    factory.sequence = {&runtime};
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    QString firstVersion;
    registry.ensureHello(QStringLiteral("foo"),
                         [&](const EngineInfo &info) { firstVersion = info.version; });
    QCOMPARE(firstVersion, QStringLiteral("1.0.0"));
    QCOMPARE(factory.calls, 1);
    const int restartsAfterFirst = runtime.restarts;

    QVERIFY(writeFile(path, QByteArrayLiteral("changed-size")));
    registry.refresh();
    runtime.version = QStringLiteral("2.0.0");

    QString secondVersion;
    registry.ensureHello(QStringLiteral("foo"),
                         [&](const EngineInfo &info) { secondVersion = info.version; });

    QCOMPARE(secondVersion, QStringLiteral("2.0.0"));
    QVERIFY(runtime.restarts > restartsAfterFirst);
    QCOMPARE(registry.engine(QStringLiteral("foo"))->version,
             QStringLiteral("2.0.0"));
}

void AiEngineRegistryTest::midFlightFingerprintChangeReissuesTheProbe()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("lightning-ai-foo"));
    QVERIFY(writeFile(path));

    AiRegistryFakeRuntime runtime;
    runtime.version = QStringLiteral("1.0.0");
    runtime.autoHello = false;
    AiRegistryFakeFactory factory;
    factory.sequence = {&runtime};
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    QString answeredVersion;
    registry.ensureHello(QStringLiteral("foo"),
                         [&](const EngineInfo &info) {
                             answeredVersion = info.version;
                         });
    QVERIFY(answeredVersion.isEmpty());

    QVERIFY(writeFile(path, QByteArrayLiteral("changed-size")));
    registry.refresh();
    runtime.version = QStringLiteral("2.0.0");
    runtime.autoHello = true;

    runtime.completeCachedHello();

    QCOMPARE(answeredVersion, QStringLiteral("2.0.0"));
    QCOMPARE(registry.engine(QStringLiteral("foo"))->version,
             QStringLiteral("2.0.0"));
}

void AiEngineRegistryTest::helloWithAForeignEngineIdIsRefused()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-foo"))));

    AiRegistryFakeFactory factory;
    factory.runtime.reportRequestedId = false;
    factory.runtime.engineId = QStringLiteral("bar");
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    EngineInfo answer;
    int callbacks = 0;
    registry.ensureHello(QStringLiteral("foo"), [&](const EngineInfo &info) {
        ++callbacks;
        answer = info;
    });

    QCOMPARE(callbacks, 1);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QVERIFY(!answer.installed);
    QVERIFY(answer.version.isEmpty());
    QVERIFY(answer.capabilities.isEmpty());
    QVERIFY(registry.engines(Capability::Transcription).isEmpty());
    QVERIFY(!registry.engine(QStringLiteral("foo"))->installed);

    registry.ensureHello(QStringLiteral("foo"), [&](const EngineInfo &info) {
        ++callbacks;
        answer = info;
    });
    QCOMPARE(callbacks, 2);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QVERIFY(!answer.installed);
}

void AiEngineRegistryTest::helloWithAForeignCapabilityIsRefused()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-whisper"))));

    AiRegistryFakeFactory factory;
    factory.runtime.capabilities = {QStringLiteral("ocr")};
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    EngineInfo answer;
    int callbacks = 0;
    registry.ensureHello(QStringLiteral("whisper"), [&](const EngineInfo &info) {
        ++callbacks;
        answer = info;
    });

    QCOMPARE(callbacks, 1);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QVERIFY(!answer.installed);
    QVERIFY(answer.capabilities.isEmpty());
    QVERIFY(registry.engines(Capability::Ocr).isEmpty());
    QVERIFY(registry.engines(Capability::Transcription).isEmpty());
    QVERIFY(!registry.engine(QStringLiteral("whisper"))->installed);

    registry.ensureHello(QStringLiteral("whisper"), [&](const EngineInfo &info) {
        ++callbacks;
        answer = info;
    });
    QCOMPARE(callbacks, 2);
    QCOMPARE(registry.spawnCountForTest(), 1);
    QVERIFY(!answer.installed);
    QVERIFY(answer.capabilities.isEmpty());
}

void AiEngineRegistryTest::transientHelloFailureIsRetriedOnTheSameExecutable()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVERIFY(writeFile(directory.filePath(QStringLiteral("lightning-ai-foo"))));

    AiRegistryFakeRuntime runtime;
    runtime.autoHello = false;
    AiRegistryFakeFactory factory;
    factory.sequence = {&runtime};
    AiEngineRegistry registry(&factory);
    registry.setSearchDirectoriesForTest({directory.path()});
    registry.refresh();

    EngineInfo firstAnswer;
    int firstCallbacks = 0;
    registry.ensureHello(QStringLiteral("foo"), [&](const EngineInfo &info) {
        ++firstCallbacks;
        firstAnswer = info;
    });
    QCOMPARE(firstCallbacks, 0);
    QCOMPARE(registry.spawnCountForTest(), 1);

    runtime.failHello();
    QCOMPARE(firstCallbacks, 1);
    QVERIFY(firstAnswer.capabilities.isEmpty());

    EngineInfo secondAnswer;
    int secondCallbacks = 0;
    registry.ensureHello(QStringLiteral("foo"), [&](const EngineInfo &info) {
        ++secondCallbacks;
        secondAnswer = info;
    });
    QCOMPARE(registry.spawnCountForTest(), 2);
    QCOMPARE(secondCallbacks, 0);

    runtime.completeHello(QStringLiteral("2.0.0"));
    QCOMPARE(secondCallbacks, 1);
    QVERIFY(secondAnswer.installed);
    QVERIFY(secondAnswer.capabilities.contains(Capability::Transcription));
    QCOMPARE(registry.engine(QStringLiteral("foo"))->version, QStringLiteral("2.0.0"));
}

QTEST_GUILESS_MAIN(AiEngineRegistryTest)
#include "AiEngineRegistryTest.moc"
