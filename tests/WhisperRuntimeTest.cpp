#include "ai/AiCatalog.h"
#include "ai/AiModelDownloader.h"
#include "ai/AiModelManager.h"
#include "ai/AiRuntimeClient.h"
#include "ai/AiSettings.h"
#include "ai/runtime/AiFrame.h"
#include "ai/runtimes/whisper/WhisperBackend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QProcess>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QUrl>
#include <QtTest>

#include <atomic>
#include <memory>

using lightning::ai::AiCatalog;
using lightning::ai::AiModelDownloader;
using lightning::ai::AiModelManager;
using lightning::ai::AiRuntime;
using lightning::ai::AiRuntimeClient;
using lightning::ai::AiSettings;
using lightning::ai::Capability;
using lightning::ai::CatalogFile;
using lightning::ai::ErrorCode;
using lightning::ai::JobRequest;
using lightning::ai::JobResult;
using lightning::ai::Segment;
using lightning::ai::runtime::Frame;
using lightning::ai::runtime::FrameReader;
using lightning::ai::runtime::RunContext;
using lightning::ai::runtime::encodeFrame;
using lightning::ai::whisper::TranscriptionResult;
using lightning::ai::whisper::WhisperBackend;
using lightning::ai::whisper::WhisperEngine;
using lightning::ai::whisper::WhisperEngineFactory;

namespace {

const QString kWhisperRuntime = QString::fromUtf8(AI_WHISPER_RUNTIME);
const QString kCatalogDir = QString::fromUtf8(LIGHTNING_AI_TEST_CATALOG_DIR);
constexpr qint64 kMaxInputBytes = 20LL * 60 * 16000 * 2;

struct FakeState
{
    mutable QMutex mutex;
    int loadCount = 0;
    int transcribeCount = 0;
    qsizetype lastPayloadBytes = 0;
    QString lastLanguage;
    bool rejectLoad = false;
    bool cancelDuring = false;
    bool failTranscription = false;
};

class FakeWhisperEngine final : public WhisperEngine
{
public:
    explicit FakeWhisperEngine(std::shared_ptr<FakeState> state)
        : m_state(std::move(state))
    {
    }

    bool load(const QString &modelPath, int, QString *errorId) override
    {
        QMutexLocker lock(&m_state->mutex);
        if (m_state->rejectLoad || modelPath.contains(QStringLiteral("garbage"))) {
            if (errorId)
                *errorId = QStringLiteral("model_incompatible");
            return false;
        }
        ++m_state->loadCount;
        return true;
    }

    void unload() override {}

    bool multilingual() const override { return true; }

    QString version() const override { return QStringLiteral("fake-1"); }

    int languageCount() const override { return 2; }

    int languageId(const QString &code) const override
    {
        if (code == QLatin1String("en"))
            return 0;
        if (code == QLatin1String("de"))
            return 1;
        return -1;
    }

    QString languageCode(int id) const override
    {
        if (id == 0)
            return QStringLiteral("en");
        if (id == 1)
            return QStringLiteral("de");
        return {};
    }

    TranscriptionResult transcribe(
        const QByteArray &pcm16, const QString &language,
        const std::atomic_bool &cancelled,
        const std::function<void(double)> &progress, QString *errorId) override
    {
        {
            QMutexLocker lock(&m_state->mutex);
            ++m_state->transcribeCount;
            m_state->lastPayloadBytes = pcm16.size();
            m_state->lastLanguage = language;
            if (m_state->failTranscription) {
                if (errorId)
                    *errorId = QStringLiteral("engine_failed");
                return {};
            }
            if (m_state->cancelDuring) {
                const_cast<std::atomic_bool &>(cancelled).store(true);
                if (errorId)
                    *errorId = QStringLiteral("cancelled");
                return {};
            }
        }
        if (progress)
            progress(1.0);

        TranscriptionResult result;
        result.text = QStringLiteral("hello world");
        result.language = QStringLiteral("en");
        result.confidence = 0.7;
        result.segments = {Segment{0, 1000, QStringLiteral("hello"), 0.9},
                           Segment{1000, 2000, QStringLiteral("world"), 0.5}};
        return result;
    }

private:
    std::shared_ptr<FakeState> m_state;
};

WhisperEngineFactory fakeFactory(std::shared_ptr<FakeState> state)
{
    return [state] {
        return std::unique_ptr<WhisperEngine>(
            std::make_unique<FakeWhisperEngine>(state));
    };
}

JobRequest transcriptionRequest(const QByteArray &payload = QByteArray(3200, '\0'),
                                const QJsonObject &params = {},
                                const QJsonObject &payloadInfo = {})
{
    JobRequest request;
    request.capability = Capability::Transcription;
    request.params = params;
    request.payloadInfo = payloadInfo;
    request.payloadInfo.insert(QStringLiteral("kind"), QStringLiteral("pcm16"));
    request.payloadInfo.insert(QStringLiteral("sampleRate"), 16000);
    request.payload = payload;
    return request;
}

JobResult takeResult(QSignalSpy &spy)
{
    return spy.takeFirst().at(0).value<JobResult>();
}

QJsonObject readCatalogObject()
{
    QFile file(kCatalogDir + QStringLiteral("/transcription.json"));
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QJsonObject modelById(const QJsonObject &catalog, const QString &id)
{
    const QJsonArray models = catalog.value(QStringLiteral("models")).toArray();
    for (const QJsonValue &value : models) {
        if (value.toObject().value(QStringLiteral("id")).toString() == id)
            return value.toObject();
    }
    return {};
}

bool readWavPcm16kMono(const QString &path, QByteArray *pcm, QString *reason)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *reason = QStringLiteral("cannot read wav");
        return false;
    }
    const QByteArray bytes = file.readAll();
    if (!bytes.startsWith("RIFF") || bytes.size() < 44) {
        *reason = QStringLiteral("not a RIFF wav");
        return false;
    }
    auto u16 = [&bytes](int offset) {
        return quint16(quint8(bytes.at(offset)))
            | quint16(quint8(bytes.at(offset + 1))) << 8;
    };
    auto u32 = [&bytes](int offset) {
        return quint32(quint8(bytes.at(offset)))
            | quint32(quint8(bytes.at(offset + 1))) << 8
            | quint32(quint8(bytes.at(offset + 2))) << 16
            | quint32(quint8(bytes.at(offset + 3))) << 24;
    };
    int offset = 12;
    bool formatOk = false;
    while (offset + 8 <= bytes.size()) {
        const QByteArray id = bytes.mid(offset, 4);
        const quint32 size = u32(offset + 4);
        const int body = offset + 8;
        if (body + int(size) > bytes.size())
            break;
        if (id == "fmt " && size >= 16) {
            formatOk = u16(body) == 1 && u16(body + 2) == 1
                && u32(body + 4) == 16000 && u16(body + 14) == 16;
        } else if (id == "data" && formatOk) {
            *pcm = bytes.mid(body, int(size));
            return true;
        }
        offset = body + int(size) + (int(size) & 1);
    }
    *reason = QStringLiteral("not 16 kHz mono s16");
    return false;
}

} // namespace

class WhisperRuntimeTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_dataHome;
    QTemporaryDir m_configHome;
    std::unique_ptr<AiSettings> m_settings;
    std::unique_ptr<AiModelManager> m_manager;

    void makeManager()
    {
        m_settings = std::make_unique<AiSettings>();
        m_manager = std::make_unique<AiModelManager>(nullptr, m_settings.get(),
                                                     nullptr);
        m_manager->setFreeSpaceFunctionForTest(
            [](const QString &) { return qint64(16) * 1024 * 1024 * 1024; });
    }

    QString storeRoot() const
    {
        return m_dataHome.path()
            + QStringLiteral("/MatrixClient/matrix-client/ai/models");
    }

private Q_SLOTS:
    void initTestCase();
    void cleanup();

    void helloAdvertisesSpeechOnly();
    void helloReportsEngineVersion();
    void probeRejectsGarbage();
    void probeReportsMultilingualLanguages();
    void loadThenRunProducesTimedSegments();
    void loadRejectsGarbageModel();
    void unloadForgetsTheModel();
    void runWithoutLoadIsModelMissing();
    void unsupportedLanguageIsRejectedBeforeInference();
    void oversizedInputIsRejectedBeforeInference();
    void nonPcmPayloadIsRejected();
    void cancelBeforeRunIsCancelled();
    void cancelDuringInferenceIsCancelled();
    void autoLanguageIsForwarded();

    void realRuntimeHelloProbeAndStdoutAreFramed();
    void realRuntimeLoadOfGarbageFails();
    void realRuntimeRunWithoutLoadIsModelMissing();
    void realModelTranscription();

    void catalogPinsVerifiedWhisperModels();
    void catalogEntriesPassTheProductionParser();
    void changedModelBytesFailDownloadAndStayUninstalled();
};

void WhisperRuntimeTest::initTestCase()
{
    QVERIFY(m_dataHome.isValid());
    QVERIFY(m_configHome.isValid());
    qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
    QCoreApplication::setOrganizationName(QStringLiteral("MatrixClient"));
    QCoreApplication::setApplicationName(QStringLiteral("matrix-client"));
    QVERIFY2(!kCatalogDir.isEmpty(), "catalog directory is not configured");
}

void WhisperRuntimeTest::cleanup()
{
    m_manager.reset();
    m_settings.reset();
    QSettings().clear();
    QDir(storeRoot()).removeRecursively();
}

void WhisperRuntimeTest::helloAdvertisesSpeechOnly()
{
    WhisperBackend backend(fakeFactory(std::make_shared<FakeState>()));
    const QJsonObject hello = backend.hello();
    QCOMPARE(hello.value(QStringLiteral("protocol")).toInt(), 1);
    QCOMPARE(hello.value(QStringLiteral("engine")).toString(),
             QStringLiteral("whisper"));
    QVERIFY(hello.value(QStringLiteral("modelFormats")).toArray()
            == QJsonArray{QStringLiteral("ggml-whisper")});
    QStringList capabilities;
    for (const QJsonValue &value :
         hello.value(QStringLiteral("capabilities")).toArray())
        capabilities.append(value.toString());
    QCOMPARE(capabilities, (QStringList{QStringLiteral("transcription"),
                                        QStringLiteral("dictation")}));
}

void WhisperRuntimeTest::helloReportsEngineVersion()
{
    WhisperBackend backend(fakeFactory(std::make_shared<FakeState>()));
    QCOMPARE(backend.hello().value(QStringLiteral("engineVersion")).toString(),
             QStringLiteral("fake-1"));
}

void WhisperRuntimeTest::probeRejectsGarbage()
{
    auto state = std::make_shared<FakeState>();
    state->rejectLoad = true;
    WhisperBackend backend(fakeFactory(state));
    const QJsonObject reply = backend.probe(QStringLiteral("/tmp/garbage.bin"),
                                            Capability::Transcription);
    QVERIFY(!reply.value(QStringLiteral("ok")).toBool());
    QCOMPARE(reply.value(QStringLiteral("error")).toString(),
             QStringLiteral("model_incompatible"));
}

void WhisperRuntimeTest::probeReportsMultilingualLanguages()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    const QJsonObject reply = backend.probe(QStringLiteral("/tmp/model.bin"),
                                            Capability::Transcription);
    QVERIFY(reply.value(QStringLiteral("ok")).toBool());
    QCOMPARE(reply.value(QStringLiteral("format")).toString(),
             QStringLiteral("ggml-whisper"));
    QStringList languages;
    for (const QJsonValue &value :
         reply.value(QStringLiteral("languages")).toArray())
        languages.append(value.toString());
    QCOMPARE(languages, (QStringList{QStringLiteral("en"), QStringLiteral("de")}));
    QCOMPARE(state->loadCount, 1);
}

void WhisperRuntimeTest::loadThenRunProducesTimedSegments()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 4, &error));

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result =
        backend.run(Capability::Transcription, {}, {}, QByteArray(3200, '\0'),
                    context);

    QVERIFY(result.error == ErrorCode::None);
    QCOMPARE(result.text, QStringLiteral("hello world"));
    QCOMPARE(result.language, QStringLiteral("en"));
    QCOMPARE(result.confidence, 0.7);
    QCOMPARE(result.engineId, QStringLiteral("whisper"));
    QCOMPARE(result.engineVersion, QStringLiteral("fake-1"));
    QCOMPARE(result.modelId, QStringLiteral("model.bin"));
    QCOMPARE(result.segments.size(), 2);
    QCOMPARE(result.segments.at(0).startMs, qint64(0));
    QCOMPARE(result.segments.at(0).endMs, qint64(1000));
    QCOMPARE(result.segments.at(0).confidence, 0.9);
    QCOMPARE(result.segments.at(1).startMs, qint64(1000));
    QCOMPARE(result.segments.at(1).endMs, qint64(2000));
    QCOMPARE(result.segments.at(1).confidence, 0.5);
}

void WhisperRuntimeTest::loadRejectsGarbageModel()
{
    auto state = std::make_shared<FakeState>();
    state->rejectLoad = true;
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(!backend.load(QStringLiteral("/tmp/garbage.bin"),
                          Capability::Transcription, 0, &error));
    QCOMPARE(error, QStringLiteral("model_incompatible"));
}

void WhisperRuntimeTest::unloadForgetsTheModel()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));
    backend.unload();

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result =
        backend.run(Capability::Transcription, {}, {}, QByteArray(3200, '\0'),
                    context);
    QVERIFY(result.error == ErrorCode::ModelMissing);
    QCOMPARE(state->transcribeCount, 0);
}

void WhisperRuntimeTest::runWithoutLoadIsModelMissing()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result =
        backend.run(Capability::Transcription, {}, {}, QByteArray(3200, '\0'),
                    context);
    QVERIFY(result.error == ErrorCode::ModelMissing);
    QCOMPARE(state->transcribeCount, 0);
}

void WhisperRuntimeTest::unsupportedLanguageIsRejectedBeforeInference()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result = backend.run(
        Capability::Transcription,
        QJsonObject{{QStringLiteral("language"), QStringLiteral("xx")}}, {},
        QByteArray(3200, '\0'), context);
    QVERIFY(result.error == ErrorCode::UnsupportedLanguage);
    QCOMPARE(state->transcribeCount, 0);
}

void WhisperRuntimeTest::oversizedInputIsRejectedBeforeInference()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result = backend.run(Capability::Transcription, {}, {},
                                         QByteArray(kMaxInputBytes + 2, '\0'),
                                         context);
    QVERIFY(result.error == ErrorCode::InputTooLarge);
    QCOMPARE(state->transcribeCount, 0);
}

void WhisperRuntimeTest::nonPcmPayloadIsRejected()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result = backend.run(
        Capability::Transcription, {},
        QJsonObject{{QStringLiteral("kind"), QStringLiteral("wav")}},
        QByteArray(3200, '\0'), context);
    QVERIFY(result.error == ErrorCode::UnsupportedFormat);
    QCOMPARE(state->transcribeCount, 0);
}

void WhisperRuntimeTest::cancelBeforeRunIsCancelled()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));

    std::atomic_bool cancelled{true};
    RunContext context{cancelled, {}, {}};
    const JobResult result =
        backend.run(Capability::Transcription, {}, {}, QByteArray(3200, '\0'),
                    context);
    QVERIFY(result.error == ErrorCode::Cancelled);
    QCOMPARE(state->transcribeCount, 0);
}

void WhisperRuntimeTest::cancelDuringInferenceIsCancelled()
{
    auto state = std::make_shared<FakeState>();
    state->cancelDuring = true;
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result =
        backend.run(Capability::Transcription, {}, {}, QByteArray(3200, '\0'),
                    context);
    QVERIFY(result.error == ErrorCode::Cancelled);
    QCOMPARE(state->transcribeCount, 1);
    QVERIFY(cancelled.load());
}

void WhisperRuntimeTest::autoLanguageIsForwarded()
{
    auto state = std::make_shared<FakeState>();
    WhisperBackend backend(fakeFactory(state));
    QString error;
    QVERIFY(backend.load(QStringLiteral("/tmp/model.bin"),
                         Capability::Transcription, 0, &error));

    std::atomic_bool cancelled{false};
    RunContext context{cancelled, {}, {}};
    const JobResult result = backend.run(
        Capability::Transcription,
        QJsonObject{{QStringLiteral("language"), QStringLiteral("auto")}}, {},
        QByteArray(3200, '\0'), context);
    QVERIFY(result.error == ErrorCode::None);
    QCOMPARE(state->lastLanguage, QStringLiteral("auto"));
    QCOMPARE(state->lastPayloadBytes, qsizetype(3200));
}

void WhisperRuntimeTest::realRuntimeHelloProbeAndStdoutAreFramed()
{
    QVERIFY2(QFileInfo::exists(kWhisperRuntime), qPrintable(kWhisperRuntime));

    QTemporaryFile garbage;
    QVERIFY(garbage.open());
    garbage.write("not a whisper model");
    garbage.flush();

    QProcess process;
    process.setProgram(kWhisperRuntime);
    process.start();
    QVERIFY(process.waitForStarted(5000));

    QByteArray input;
    input += encodeFrame(QJsonObject{{QStringLiteral("op"), QStringLiteral("hello")},
                                     {QStringLiteral("protocol"), 1},
                                     {QStringLiteral("re"), 1}});
    input += encodeFrame(QJsonObject{
        {QStringLiteral("op"), QStringLiteral("probe")},
        {QStringLiteral("re"), 2},
        {QStringLiteral("capability"), QStringLiteral("transcription")},
        {QStringLiteral("modelPath"), garbage.fileName()}});
    input += encodeFrame(
        QJsonObject{{QStringLiteral("op"), QStringLiteral("shutdown")}});
    process.write(input);
    QVERIFY(process.waitForBytesWritten(5000));
    process.closeWriteChannel();
    QVERIFY(process.waitForFinished(20000));

    const QByteArray output = process.readAllStandardOutput();
    FrameReader reader;
    reader.feed(output);
    QVERIFY(!reader.failed());
    QList<Frame> frames;
    while (auto frame = reader.next())
        frames.append(*frame);
    QCOMPARE(reader.bufferedBytes(), qsizetype(0));
    QCOMPARE(frames.size(), 3);

    const QJsonObject hello = frames.at(0).header;
    QCOMPARE(hello.value(QStringLiteral("protocol")).toInt(), 1);
    QStringList capabilities;
    for (const QJsonValue &value :
         hello.value(QStringLiteral("capabilities")).toArray())
        capabilities.append(value.toString());
    QVERIFY(capabilities.contains(QStringLiteral("transcription")));
    QVERIFY(capabilities.contains(QStringLiteral("dictation")));

    const QJsonObject probe = frames.at(1).header;
    QVERIFY(!probe.value(QStringLiteral("ok")).toBool());
    QVERIFY(frames.at(2).header.value(QStringLiteral("ok")).toBool());

    const QByteArray standardError = process.readAllStandardError();
    QVERIFY2(!standardError.toLower().contains("whisper"),
             standardError.constData());
}

void WhisperRuntimeTest::realRuntimeLoadOfGarbageFails()
{
    QVERIFY2(QFileInfo::exists(kWhisperRuntime), qPrintable(kWhisperRuntime));
    QTemporaryFile garbage;
    QVERIFY(garbage.open());
    garbage.write("not a whisper model");
    garbage.flush();

    AiRuntimeClient client(kWhisperRuntime);
    QSignalSpy loadFinished(&client, &AiRuntime::loadFinished);
    client.load(garbage.fileName(), Capability::Transcription, 0);
    QVERIFY(loadFinished.wait(20000));
    const QList<QVariant> arguments = loadFinished.takeFirst();
    QVERIFY(!arguments.at(1).toBool());
    QCOMPARE(arguments.at(2).toString(), QStringLiteral("model_incompatible"));
}

void WhisperRuntimeTest::realRuntimeRunWithoutLoadIsModelMissing()
{
    QVERIFY2(QFileInfo::exists(kWhisperRuntime), qPrintable(kWhisperRuntime));
    AiRuntimeClient client(kWhisperRuntime);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(1, transcriptionRequest());
    QVERIFY(finished.wait(20000));
    QVERIFY(takeResult(finished).error == ErrorCode::ModelMissing);
}

void WhisperRuntimeTest::realModelTranscription()
{
    const QString model = qEnvironmentVariable("LIGHTNING_AI_TEST_WHISPER_MODEL");
    const QString wav = qEnvironmentVariable("LIGHTNING_AI_TEST_WHISPER_WAV");
    if (model.isEmpty() || wav.isEmpty()) {
        QSKIP("set LIGHTNING_AI_TEST_WHISPER_MODEL and "
              "LIGHTNING_AI_TEST_WHISPER_WAV to run real inference");
    }
    QVERIFY2(QFileInfo::exists(model), qPrintable(model));

    QByteArray pcm;
    QString reason;
    QVERIFY2(readWavPcm16kMono(wav, &pcm, &reason), qPrintable(reason));

    AiRuntimeClient client(kWhisperRuntime);
    QSignalSpy loadFinished(&client, &AiRuntime::loadFinished);
    client.load(model, Capability::Transcription, 4);
    QVERIFY(loadFinished.wait(120000));
    QVERIFY(loadFinished.takeFirst().at(1).toBool());

    QSignalSpy finished(&client, &AiRuntime::jobFinished);
    client.run(1, transcriptionRequest(pcm));
    QVERIFY(finished.wait(600000));
    const JobResult result = takeResult(finished);
    QVERIFY2(result.error == ErrorCode::None,
             qPrintable(lightning::ai::errorId(result.error)));
    QVERIFY(!result.text.trimmed().isEmpty());
    QVERIFY(!result.segments.isEmpty());
    QVERIFY(result.segments.first().startMs >= 0);
    QVERIFY(result.segments.first().endMs >= result.segments.first().startMs);
}

void WhisperRuntimeTest::catalogPinsVerifiedWhisperModels()
{
    const QJsonObject catalog = readCatalogObject();
    QCOMPARE(catalog.value(QStringLiteral("models")).toArray().size(), 3);

    struct Expected
    {
        const char *id;
        const char *file;
        qint64 size;
        const char *sha256;
        bool recommended;
    };
    const Expected expected[] = {
        {"whisper-tiny-q5_1", "ggml-tiny-q5_1.bin", 32152673,
         "818710568da3ca15689e31a743197b520007872ff9576237bda97bd1b469c3d7",
         false},
        {"whisper-base-q5_1", "ggml-base-q5_1.bin", 59707625,
         "422f1ae452ade6f30a004d7e5c6a43195e4433bc370bf23fac9cc591f01a8898",
         true},
        {"whisper-small-q5_1", "ggml-small-q5_1.bin", 190085487,
         "ae85e4a935d7a567bd102fe55afc16bb595bdb618e11b2fc7591bc08120411bb",
         false},
    };

    for (const Expected &entry : expected) {
        const QString id = QString::fromLatin1(entry.id);
        const QJsonObject model = modelById(catalog, id);
        QVERIFY2(!model.isEmpty(), qPrintable(id));
        QCOMPARE(model.value(QStringLiteral("engine")).toString(),
                 QStringLiteral("whisper"));
        QCOMPARE(model.value(QStringLiteral("format")).toString(),
                 QStringLiteral("ggml-whisper"));
        QCOMPARE(model.value(QStringLiteral("recommended")).toBool(),
                 entry.recommended);

        QStringList capabilities;
        for (const QJsonValue &value :
             model.value(QStringLiteral("capabilities")).toArray())
            capabilities.append(value.toString());
        QVERIFY(capabilities.contains(QStringLiteral("transcription")));
        QVERIFY(capabilities.contains(QStringLiteral("dictation")));

        QStringList hosts;
        for (const QJsonValue &value :
             model.value(QStringLiteral("allowedHosts")).toArray())
            hosts.append(value.toString());
        QVERIFY(hosts.contains(QStringLiteral("huggingface.co")));
        QVERIFY(hosts.contains(QStringLiteral("us.aws.cdn.hf.co")));

        const QJsonArray files = model.value(QStringLiteral("files")).toArray();
        QCOMPARE(files.size(), 1);
        const QJsonObject file = files.first().toObject();
        QCOMPARE(file.value(QStringLiteral("name")).toString(),
                 QString::fromLatin1(entry.file));
        QCOMPARE(file.value(QStringLiteral("size")).toInteger(), entry.size);
        QCOMPARE(file.value(QStringLiteral("sha256")).toString(),
                 QString::fromLatin1(entry.sha256));
        QCOMPARE(file.value(QStringLiteral("url")).toString(),
                 QStringLiteral("https://huggingface.co/ggerganov/whisper.cpp/resolve/"
                                "5359861c739e955e79d9a303bcbc70fb988958b1/")
                     + QString::fromLatin1(entry.file));
    }
}

void WhisperRuntimeTest::catalogEntriesPassTheProductionParser()
{
    const QJsonObject catalog = readCatalogObject();
    const QJsonArray models = catalog.value(QStringLiteral("models")).toArray();
    QCOMPARE(models.size(), 3);
    for (const QJsonValue &value : models) {
        QString reason;
        const auto parsed =
            AiCatalog::parseEntry(value.toObject(), &reason);
        QVERIFY2(parsed.has_value(), qPrintable(reason));
        QCOMPARE(parsed->format, QStringLiteral("ggml-whisper"));
        QCOMPARE(parsed->capabilities.size(), 2);
    }
}

void WhisperRuntimeTest::changedModelBytesFailDownloadAndStayUninstalled()
{
    makeManager();
    AiCatalog catalog;
    const auto entry = catalog.entry(QStringLiteral("whisper-tiny-q5_1"));
    QVERIFY(entry.has_value());
    QVERIFY(!entry->files.isEmpty());

    const QString id = QStringLiteral("whisper-tiny-q5_1");
    const CatalogFile file = entry->files.first();
    QTemporaryDir targetDir;
    QVERIFY(targetDir.isValid());
    const QString target = targetDir.path() + QStringLiteral("/model.bin");

    AiModelDownloader downloader(nullptr, entry->allowedHosts);
    QSignalSpy downloadSpy(&downloader,
                           &lightning::update::UpdateTransferBase::finished);
    downloader.deliverForTest(QUrl(file.url), file.size,
                              file.sha256.toLatin1(), target,
                              QByteArray(file.size, '\0'));
    QCOMPARE(downloadSpy.count(), 1);
    const QList<QVariant> downloadArgs = downloadSpy.takeFirst();
    QVERIFY(!downloadArgs.at(0).toBool());
    QCOMPARE(downloadArgs.at(1).toInt(),
             int(lightning::update::TransferError::HashMismatch));
    QVERIFY(!QFile::exists(target));
    QVERIFY(!QFile::exists(target + QStringLiteral(".part")));

    m_manager->setOfflineBytesForTest(id, QByteArray(file.size, '\0'));
    QSignalSpy managerSpy(m_manager.get(), &AiModelManager::downloadFinished);
    QVERIFY(m_manager->startDownload(id));
    QCOMPARE(managerSpy.count(), 1);
    const QList<QVariant> managerArgs = managerSpy.takeFirst();
    QVERIFY(!managerArgs.at(1).toBool());
    QCOMPARE(managerArgs.at(2).toString(), QStringLiteral("hash_mismatch"));
    const auto info = m_manager->model(id);
    QVERIFY(info.has_value());
    QVERIFY(info->state != lightning::ai::ModelInfo::State::Installed);
    QCOMPARE(m_settings->model(Capability::Transcription), QString());
    QVERIFY(m_manager->modelPath(id).isEmpty());
}

QTEST_GUILESS_MAIN(WhisperRuntimeTest)
#include "WhisperRuntimeTest.moc"
