#include "support/CrossFeatureLifecycleHarness.h"

#include "ai/AiController.h"
#include "ai/AiRuntimeClient.h"
#include "ai/AiTypes.h"
#include "app/AppController.h"
#include "app/DocumentController.h"
#include "backup/ArchiveExportController.h"
#include "matrix/MatrixClient.h"
#include "media/MediaBridge.h"
#include "media/SharedPlaybackController.h"
#include "models/TimelineModel.h"
#include "summaries/SummaryController.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <optional>

using namespace crossfeature;
using namespace crossfeature::redaction;
using lightning::ai::Capability;
using lightning::ai::JobRequest;
using lightning::ai::JobResult;

namespace {

QString change(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toBase64());
}

QString head64()
{
    return QString(64, QLatin1Char('a'));
}

QByteArray pngBytes()
{
    QImage image(2, 2, QImage::Format_RGB32);
    image.fill(Qt::red);
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return buffer.data();
}

QStringList claimsOf(const summaries::SummaryController &controller)
{
    QStringList out;
    const QVariantList claims =
        controller.result().value(QStringLiteral("claims")).toList();
    for (const QVariant &claim : claims)
        out.append(claim.toMap().value(QStringLiteral("text")).toString());
    return out;
}

QByteArray readAllBytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return file.readAll();
}

QVariantMap sampleContent(quint64 clock, const QString &controlId,
                          quint64 seq, qint64 position, bool playing)
{
    QVariantMap content;
    content.insert(QStringLiteral("v"), 1);
    content.insert(QStringLiteral("kind"), QStringLiteral("sample"));
    content.insert(QStringLiteral("clock"), clock);
    content.insert(QStringLiteral("control_id"), controlId);
    content.insert(QStringLiteral("source_revision"), kRev);
    content.insert(QStringLiteral("sample_seq"), seq);
    content.insert(QStringLiteral("playing"), playing);
    content.insert(QStringLiteral("m.relates_to"),
                   QVariantMap{ { QStringLiteral("rel_type"),
                                  QStringLiteral("m.reference") },
                                { QStringLiteral("event_id"), kSession } });
    content.insert(QStringLiteral("position_ms"), position);
    content.insert(QStringLiteral("rate_milli"), 1000);
    return content;
}

struct SummaryRig {
    TimelineModel model;
    summaries::SummaryController controller;
    QHash<quint64, lightning::ai::JobSource> sources;
    QList<quint64> cancels;
    quint64 nextJob = 40;
    int submits = 0;
    QString account = kAlice;

    SummaryRig(MockMatrixClient &modelClient, MockMatrixClient &signalClient)
    {
        model.setClient(&modelClient);
        model.setRoomId(kRoom);
        controller.setClient(&signalClient);
        controller.setTimelineModel(&model);
        controller.setCurrentUserId([this] { return account; });

        summaries::SummaryEngine engine;
        engine.availability = [] { return QStringLiteral("ready"); };
        engine.modelLabel = [] { return QStringLiteral("Fixture model"); };
        engine.enabled = [] { return true; };
        engine.submit = [this](const JobRequest &request) {
            ++submits;
            const quint64 jobId = nextJob++;
            sources.insert(jobId, request.source);
            return jobId;
        };
        engine.cancel = [this](quint64 jobId) { cancels.append(jobId); };
        engine.openModelSettings = [] {};
        controller.setEngine(engine);
    }

    quint64 lastJob() const { return nextJob - 1; }

    JobResult resultFor(quint64 jobId, const QString &text) const
    {
        JobResult job;
        job.jobId = jobId;
        job.capability = Capability::Summarization;
        job.text = text;
        job.source = sources.value(jobId);
        return job;
    }
};

class FakeAiRuntime final : public lightning::ai::AiRuntime
{
    Q_OBJECT

public:
    quint64 hello() override
    {
        QJsonArray capabilities;
        for (const char *id : { "transcription", "ocr", "translation",
                                "dictation", "summarization" })
            capabilities.append(QString::fromLatin1(id));
        QJsonObject helloValue{
            { QStringLiteral("protocol"), 1 },
            { QStringLiteral("engine"), QStringLiteral("mock") },
            { QStringLiteral("engineVersion"), QStringLiteral("1.0.0") },
            { QStringLiteral("capabilities"), capabilities },
            { QStringLiteral("modelFormats"), QJsonArray{ QStringLiteral("mock") } },
        };
        const quint64 id = ++m_nextRequest;
        emit helloFinished(id, true, helloValue);
        return id;
    }
    quint64 probe(const QString &, Capability) override { return 0; }
    quint64 load(const QString &path, Capability capability, int threads) override
    {
        return loadModels({ path }, capability, threads);
    }
    quint64 loadModels(const QStringList &paths, Capability, int) override
    {
        const quint64 id = ++m_nextRequest;
        m_loadedModel = paths.value(0);
        emit loadFinished(id, true, QString());
        return id;
    }
    QString loadedModel() const override { return m_loadedModel; }
    void run(quint64 jobId, const JobRequest &request) override
    {
        runs.append(request);
        requests.insert(jobId, request);
        pending.append(jobId);
    }
    void cancel(quint64 jobId) override { cancels.append(jobId); }
    void shutdown() override {}

    void finishNext()
    {
        if (pending.isEmpty())
            return;
        const quint64 id = pending.takeFirst();
        const JobRequest request = requests.take(id);
        JobResult result;
        result.jobId = id;
        result.capability = request.capability;
        result.text = QStringLiteral("mock transcript");
        result.engineId = QStringLiteral("mock");
        result.engineVersion = QStringLiteral("1.0.0");
        result.source = request.source;
        emit jobFinished(result);
    }

    QList<JobRequest> runs;
    QList<quint64> pending;
    QList<quint64> cancels;
    QHash<quint64, JobRequest> requests;

private:
    quint64 m_nextRequest = 0;
    QString m_loadedModel;
};

class FakeAiFactory final : public lightning::ai::AiRuntimeFactory
{
public:
    lightning::ai::AiRuntime *runtimeFor(const QString &, const QString &) override
    {
        return &runtime;
    }

    FakeAiRuntime runtime;
};

class ImmediatePreparer final : public lightning::ai::SourcePreparer
{
public:
    bool accepts(const QString &roomId, const QString &eventId) const override
    {
        return !roomId.isEmpty() && !eventId.isEmpty();
    }

    void prepare(const QString &roomId, const QString &eventId,
                 const QVariantMap &params,
                 std::function<void(std::optional<JobRequest>,
                                    lightning::ai::ErrorCode)> done) override
    {
        JobRequest request;
        request.capability = Capability::Transcription;
        request.source.accountId = kAlice;
        request.source.roomId = roomId;
        request.source.eventIds = { eventId };
        request.source.contentHash = QByteArrayLiteral("hash");
        request.payload = QByteArrayLiteral("hello");
        request.payloadInfo.insert(QStringLiteral("kind"),
                                   QStringLiteral("text"));
        request.params = QJsonObject::fromVariantMap(params);
        done(request, lightning::ai::ErrorCode::None);
    }
};

ArchiveExportController::ExportRequest archiveRequest(const QString &target,
                                                      bool overwrite)
{
    ArchiveExportController::ExportRequest request;
    request.accountId = kAlice;
    request.rooms = { { kRoom, QStringLiteral("Room") } };
    request.includeMedia = false;
    request.targetPath = target;
    request.overwriteConsent = overwrite;
    request.passphrase = QStringLiteral("archive-test-passphrase");
    request.archiveId = QStringLiteral("redaction-export-1");
    return request;
}

bool writeBytes(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    const bool ok = file.write(bytes) == bytes.size();
    file.close();
    return ok;
}

} // namespace

class CrossFeatureRedactionTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;
    QTemporaryDir m_runtimeDir;

    QString storeRoot() const
    {
        return m_dataHome.path()
            + QStringLiteral("/MatrixClient/matrix-client/ai/models");
    }

    void writeModel(const QString &id)
    {
        const QString dir = storeRoot() + QStringLiteral("/mock/") + id;
        QVERIFY(QDir().mkpath(dir));
        QFile file(dir + QStringLiteral("/model.bin"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("MOCKMODEL");
        file.close();

        QJsonObject record{
            { QStringLiteral("id"), id },
            { QStringLiteral("engine"), QStringLiteral("mock") },
            { QStringLiteral("format"), QStringLiteral("mock") },
            { QStringLiteral("displayName"), id },
            { QStringLiteral("size"), 9 },
            { QStringLiteral("capabilities"),
              QJsonArray{ lightning::ai::capabilityId(Capability::Transcription) } },
            { QStringLiteral("languages"), QJsonArray{ QStringLiteral("en") } },
        };
        QFile modelJson(dir + QStringLiteral("/model.json"));
        QVERIFY(modelJson.open(QIODevice::WriteOnly | QIODevice::Truncate));
        modelJson.write(QJsonDocument(record).toJson());
    }

    QString aiState(const lightning::ai::AiController &ai) const
    {
        return ai.result(kSource, QStringLiteral("transcription"))
            .value(QStringLiteral("state"))
            .toString();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        QVERIFY(m_dataHome.isValid());
        QVERIFY(m_runtimeDir.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
        qputenv("LIGHTNING_AI_ALLOW_MOCK", "1");
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClient"));
        QCoreApplication::setApplicationName(QStringLiteral("matrix-client"));
        qRegisterMetaType<JobResult>("lightning::ai::JobResult");
    }

    void init()
    {
        QSettings settings;
        settings.clear();
        settings.sync();
    }

    void redactionWhilePendingDiscardsEveryLateResult()
    {
        Client client;
        client.testUserId = kAlice;
        client.setLoggedInForTest(true);
        client.resetTimelineForTest(
            kRoom,
            { sourceEvent(kSource, QStringLiteral("secret source body"), 5),
              sourceEvent(kOther, QStringLiteral("other body"), 7) },
            0);

        SummaryRig summary(client, client);
        summary.controller.summarizeSelection(
            kRoom, { kSource, kOther });
        QCOMPARE(summary.controller.state(), QStringLiteral("running"));
        const quint64 summaryJob = summary.lastJob();
        QCOMPARE(summary.model.visibleTextForEvent(kSource),
                 QStringLiteral("secret source body"));

        QDir(storeRoot()).removeRecursively();
        writeModel(QStringLiteral("mock-a"));
        FakeAiFactory aiFactory;
        auto ai = std::make_unique<lightning::ai::AiController>(nullptr,
                                                                &aiFactory);
        QVERIFY(QDir().mkpath(m_runtimeDir.path()));
        {
            QFile runtime(m_runtimeDir.path()
                          + QStringLiteral("/lightning-ai-mock"));
            if (!runtime.exists()) {
                QVERIFY(runtime.open(QIODevice::WriteOnly));
                runtime.write("#!/bin/sh\n");
                runtime.close();
            }
        }
        ai->engineRegistry()->setSearchDirectoriesForTest(
            { m_runtimeDir.path() });
        ai->setEnabled(true);
        ai->setCapabilityEnabled(QStringLiteral("transcription"), true);
        ai->setLabsVisible(true);
        ai->selectModel(QStringLiteral("transcription"),
                        QStringLiteral("mock-a"));
        ai->registerPreparer(Capability::Transcription,
                             std::make_unique<ImmediatePreparer>());
        connect(&client, &MatrixClient::eventRedacted, ai.get(),
                [&ai](const QString &roomId, const QString &eventId) {
                    ai->invalidateSource(roomId, eventId, true);
                });
        ai->runForEvent(QStringLiteral("transcription"), kRoom, kSource);
        QTRY_COMPARE(aiState(*ai), QStringLiteral("running"));

        DocumentController doc;
        doc.setClient(&client);
        QVERIFY(doc.openDocument(kAlice, kRoom, kSource,
                                 QStringLiteral("docuuid123"),
                                 QStringLiteral("nonce123")));
        const quint64 docGeneration = doc.viewGeneration();
        QVERIFY(docGeneration != 0);
        QCOMPARE(doc.status(), QStringLiteral("loading"));
        QVERIFY(doc.applyRemotePatch(
            QStringLiteral("secret document text"), { head64() },
            docGeneration));
        QCOMPARE(doc.text(), QStringLiteral("secret document text"));
        QCOMPARE(doc.status(), QStringLiteral("shared"));
        QVERIFY(doc.appendEdits({ change("edit1") }));
        doc.flush();
        QCOMPARE(client.sendCalls, 1);
        const quint64 docSendOp = client.sendOp;

        MediaBridge bridge;
        bridge.setClient(&client);
        connect(&client, &MatrixClient::eventRedacted, &bridge,
                &MediaBridge::invalidateEvent);
        QSignalSpy mediaCached(&bridge, &MediaBridge::mediaCached);
        QCOMPARE(bridge.mediaSource(kSource, QStringLiteral("full")),
                 QString());
        QCOMPARE(client.fetches.size(), 1);
        const quint64 fetchOp = client.fetches.first().opId;

        QTemporaryDir archiveDir;
        QVERIFY(archiveDir.isValid());
        const QString target = archiveDir.filePath(QStringLiteral("archive.age"));
        QVERIFY(writeBytes(target, "prior-archive-sentinel"));
        ArchiveExportController archive;
        archive.setAccountId(kAlice);
        archive.setClient(&client);
        QSignalSpy archiveFinished(&archive,
                                   &ArchiveExportController::finished);
        QVERIFY2(archive.startExport(archiveRequest(target, true)).isEmpty(),
                 "export did not start");
        client.emitPage({ archiveRow(kSource, QStringLiteral("text"), 1000,
                                      QStringLiteral("secret source body")),
                          archiveRow(kOther, QStringLiteral("text"), 2000,
                                     QStringLiteral("other body")) },
                        false);
        QVERIFY(!client.records.isEmpty());
        QVERIFY(archive.busy());

        client.emitRedacted(kRoom, kSource);

        QCOMPARE(summary.controller.state(),
                 QStringLiteral("invalidated"));
        QVERIFY(claimsOf(summary.controller).isEmpty());
        QCOMPARE(aiState(*ai), QStringLiteral("none"));
        QVERIFY(!aiFactory.runtime.cancels.isEmpty());
        QCOMPARE(doc.status(), QStringLiteral("unavailable"));
        QCOMPARE(doc.error(), QStringLiteral("redacted"));
        QVERIFY(doc.text().isEmpty());
        QVERIFY(doc.documentId().isEmpty());
        QCOMPARE(doc.pendingBatches(), 0);
        QVERIFY(!doc.canEdit());
        QVERIFY(bridge.cachedSource(QStringLiteral("full:") + kSource)
                    .isEmpty());
        QVERIFY(client.cancels.contains(fetchOp));
        QCOMPARE(mediaCached.count(), 0);
        QCOMPARE(archiveFinished.count(), 1);
        QVERIFY(!archiveFinished.takeFirst().at(0).toBool());
        QVERIFY(client.writerAborted);
        QVERIFY(!archive.busy());
        QVERIFY(archive.resultMessage().contains(
            QStringLiteral("Nothing was saved")));
        QCOMPARE(readAllBytes(target), QByteArray("prior-archive-sentinel"));
        QCOMPARE(QDir(archiveDir.path()).entryList(
                     QDir::AllEntries | QDir::NoDotAndDotDot),
                 QStringList{ QStringLiteral("archive.age") });
        QVERIFY(summary.model.visibleTextForEvent(kSource).isEmpty());
        QCOMPARE(summary.model.visibleTextForEvent(kOther),
                 QStringLiteral("other body"));

        summary.controller.onJobResult(
            summary.resultFor(summaryJob,
                              QStringLiteral("- stale claim [m1]\n")));
        QCOMPARE(summary.controller.state(),
                 QStringLiteral("invalidated"));
        QVERIFY(claimsOf(summary.controller).isEmpty());

        aiFactory.runtime.finishNext();
        QCOMPARE(aiState(*ai), QStringLiteral("none"));
        QVERIFY(ai->result(kSource, QStringLiteral("transcription"))
                    .value(QStringLiteral("text"))
                    .toString()
                    .isEmpty());

        QVERIFY(!doc.applyRemotePatch(QStringLiteral("stale document text"),
                                      { head64() }, docGeneration));
        QVERIFY(doc.text().isEmpty());
        client.finishProduct(docSendOp,
                             int(MatrixClient::ProductEventKind::DocumentChange),
                             kSource, docGeneration, true, true,
                             QStringLiteral("sent"),
                             QStringLiteral("$change:example.org"));
        QCOMPARE(doc.status(), QStringLiteral("unavailable"));
        QCOMPARE(doc.pendingBatches(), 0);
        QVERIFY(doc.text().isEmpty());

        client.succeedMedia(fetchOp, pngBytes());
        QCOMPARE(mediaCached.count(), 0);
        QVERIFY(bridge.cachedSource(QStringLiteral("full:") + kSource)
                    .isEmpty());

        client.emitPage({ archiveRow(kOther, QStringLiteral("text"), 3000,
                                      QStringLiteral("other body")) },
                        true);
        QCOMPARE(archiveFinished.count(), 0);
        QVERIFY(!archive.resultOk());
        QCOMPARE(readAllBytes(target), QByteArray("prior-archive-sentinel"));

        summary.controller.resetForAccountChange();
        summary.controller.onJobResult(
            summary.resultFor(summaryJob,
                              QStringLiteral("- stale claim [m1]\n")));
        QCOMPARE(summary.controller.state(), QStringLiteral("idle"));
        QVERIFY(claimsOf(summary.controller).isEmpty());
        ai->accountChanged();
        aiFactory.runtime.finishNext();
        QCOMPARE(aiState(*ai), QStringLiteral("none"));

        QDir(storeRoot()).removeRecursively();
    }

    void redactedRootBeforeCreateCompletesNeverOpens()
    {
        Client client;
        client.testUserId = kAlice;
        DocumentController doc;
        doc.setClient(&client);
        QVERIFY(doc.createDocument(kRoom, QStringLiteral("Notes"),
                                   change("init")));
        QCOMPARE(doc.status(), QStringLiteral("creating"));

        client.emitRedacted(kRoom, kSource);
        client.finishProduct(client.createOp,
                             int(MatrixClient::ProductEventKind::Document),
                             client.lastDocUuid, 0, true, true,
                             QStringLiteral("sent"), kSource);

        QCOMPARE(doc.status(), QStringLiteral("unavailable"));
        QCOMPARE(doc.error(), QStringLiteral("redacted"));
        QVERIFY(doc.documentId().isEmpty());
        QVERIFY(doc.text().isEmpty());
        QCOMPARE(doc.pendingBatches(), 0);
        QVERIFY(!doc.applyRemotePatch(QStringLiteral("stale document text"),
                                      { head64() }, 1));
    }

    void redactedVersionAndRootClearTheEditor()
    {
        Client client;
        client.testUserId = kAlice;
        DocumentController doc;
        doc.setClient(&client);
        QVERIFY(doc.openDocument(kAlice, kRoom, kSource,
                                 QStringLiteral("docuuid123"),
                                 QStringLiteral("nonce123")));
        const quint64 generation = doc.viewGeneration();
        QVERIFY(doc.applyRemotePatch(QStringLiteral("current text"),
                                     { head64() }, generation));

        const QString versionId = QStringLiteral("$version:example.org");
        client.versionsSnapshot = {
            QVariantMap{ { QStringLiteral("event_id"), versionId },
                         { QStringLiteral("label"), QStringLiteral("v1") },
                         { QStringLiteral("sender"), kAlice },
                         { QStringLiteral("origin_server_ts_ms"), 123 },
                         { QStringLiteral("heads"),
                           QStringList{ head64() } } },
        };
        client.versionTexts.insert(versionId,
                                   QStringLiteral("version secret text"));
        doc.refreshVersions();
        QVERIFY(doc.selectVersion(versionId));
        QCOMPARE(doc.versionText(),
                 QStringLiteral("version secret text"));
        QVERIFY(doc.prepareRestore(versionId));
        QVERIFY(doc.hasRestorePreview());
        QCOMPARE(doc.restoreVersionText(),
                 QStringLiteral("version secret text"));

        client.emitRedacted(kRoom, versionId);
        QVERIFY(!doc.hasRestorePreview());
        QVERIFY(doc.restoreVersionText().isEmpty());
        QCOMPARE(doc.restoreError(), QStringLiteral("unavailable"));
        QVERIFY(!doc.confirmRestore());
        QCOMPARE(doc.text(), QStringLiteral("current text"));
        QVERIFY(!doc.viewingVersion());
        QVERIFY(doc.versionText().isEmpty());
        QVERIFY(doc.versions()->entryFor(versionId) == nullptr);
        QCOMPARE(doc.text(), QStringLiteral("current text"));

        client.emitRedacted(kRoom, kSource);
        QCOMPARE(doc.status(), QStringLiteral("unavailable"));
        QCOMPARE(doc.error(), QStringLiteral("redacted"));
        QVERIFY(doc.text().isEmpty());
        QVERIFY(doc.heads().isEmpty());
        QVERIFY(!doc.applyRemotePatch(QStringLiteral("stale document text"),
                                      { head64() }, generation));
    }

    void sourceAndSessionRedactionRefuseStalePlaybackControls()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        saveAliceBob(app);
        switchTo(app, kAlice);

        SharedPlaybackController *playback = app.sharedPlayback();
        QVERIFY(playback != nullptr);
        qint64 nowMs = 1000;
        playback->setMonotonicClockForTest([&nowMs] { return nowMs; });
        const quint64 joinGeneration =
            playback->join(kRoom, kSession, kSource, kRev, 14'400'000);
        QVERIFY(joinGeneration != 0);
        playback->setViewGeneration(7);
        playback->sourceReady(joinGeneration);
        QCOMPARE(playback->state(),
                 SharedPlaybackController::State::JoinedPaused);

        QSignalSpy published(playback,
                             &SharedPlaybackController::controlPublished);
        QSignalSpy starts(playback,
                          &SharedPlaybackController::startRequested);
        QVERIFY(playback->publishSeek(500));
        QCOMPARE(published.count(), 1);

        MockMatrixClient *mock = mockClient(app);
        QVERIFY(mock != nullptr);
        Q_EMIT mock->eventRedacted(kRoom, kSource);

        QCOMPARE(playback->state(), SharedPlaybackController::State::Error);
        QCOMPARE(playback->lastError(), QStringLiteral("redacted"));
        QVERIFY(!playback->playing());
        QVERIFY(!playback->publishSeek(600));
        QVERIFY(!playback->publishPlay());
        QVERIFY(!playback->publishPause());
        QVERIFY(!playback->publishEnd());
        QCOMPARE(published.count(), 1);

        playback->handlePlaybackEvent(
            kRoom, kSession, QStringLiteral("$sample:example.org"),
            QStringLiteral("@peer:example.org"),
            sampleContent(9, QStringLiteral("11111111111111111111111111111111"),
                          1, 1000, true),
            false, false, 7);
        playback->sourceReady(joinGeneration);
        QCOMPARE(starts.count(), 0);
        QCOMPARE(playback->state(), SharedPlaybackController::State::Error);

        switchTo(app, kBob);
        QCOMPARE(playback->accountId(), kBob);
        QCOMPARE(playback->state(), SharedPlaybackController::State::Idle);
        QVERIFY(playback->sessionId().isEmpty());
        playback->handlePlaybackEvent(
            kRoom, kSession, QStringLiteral("$sample2:example.org"),
            QStringLiteral("@peer:example.org"),
            sampleContent(10,
                          QStringLiteral("22222222222222222222222222222222"),
                          1, 1000, true),
            false, false, 7);
        QVERIFY(!playback->publishSeek(1));
        QCOMPARE(starts.count(), 0);

        const quint64 bobJoin =
            playback->join(kRoom, kSession, kSource, kRev, 14'400'000);
        QVERIFY(bobJoin != 0);
        QVERIFY(bobJoin != joinGeneration);
        playback->setViewGeneration(7);
        playback->sourceReady(bobJoin);
        QCOMPARE(playback->state(),
                 SharedPlaybackController::State::JoinedPaused);
        QVERIFY(playback->publishSeek(700));
        QCOMPARE(published.count(), 2);

        Q_EMIT mock->eventRedacted(kRoom, kSession);
        QCOMPARE(playback->state(), SharedPlaybackController::State::Ended);
        QCOMPARE(playback->lastError(),
                 QStringLiteral("session-redacted"));
        QVERIFY(!playback->publishSeek(800));
        QVERIFY(!playback->publishPlay());
        QCOMPARE(published.count(), 2);

        playback->handlePlaybackEvent(
            kRoom, kSession, QStringLiteral("$sample3:example.org"),
            QStringLiteral("@peer:example.org"),
            sampleContent(11,
                          QStringLiteral("33333333333333333333333333333333"),
                          1, 1000, true),
            false, false, 7);
        QCOMPARE(starts.count(), 0);
    }

    void runningExportAbortLeavesPriorArchiveUnchanged()
    {
        QTemporaryDir archiveDir;
        QVERIFY(archiveDir.isValid());
        const QString target = archiveDir.filePath(QStringLiteral("archive.age"));
        QVERIFY(writeBytes(target, "prior-archive-sentinel"));

        Client client;
        client.testUserId = kAlice;
        ArchiveExportController archive;
        archive.setAccountId(kAlice);
        archive.setClient(&client);
        QSignalSpy finished(&archive, &ArchiveExportController::finished);

        QVERIFY2(archive.startExport(archiveRequest(target, true)).isEmpty(),
                 "first export did not start");
        client.emitPage({ archiveRow(kOther, QStringLiteral("text"), 1000,
                                      QStringLiteral("keep me")) },
                        true);
        QCOMPARE(finished.count(), 1);
        QVERIFY(finished.takeFirst().at(0).toBool());
        QVERIFY(archive.resultOk());
        QVERIFY(client.writerFinished);
        const QByteArray published = readAllBytes(target);
        QVERIFY(!published.isEmpty());
        QVERIFY(published.contains("keep me"));

        client.records.clear();
        client.mediaBytes.clear();
        client.writerAborted = false;
        client.writerFinished = false;

        QVERIFY2(archive.startExport(archiveRequest(target, true)).isEmpty(),
                 "second export did not start");
        client.emitPage({ archiveRow(kSource, QStringLiteral("text"), 2000,
                                      QStringLiteral("secret source body")) },
                        false);
        QVERIFY(!client.records.isEmpty());

        client.emitRedacted(kRoom, kSource);
        QCOMPARE(finished.count(), 1);
        QVERIFY(!finished.takeFirst().at(0).toBool());
        QVERIFY(client.writerAborted);
        QVERIFY(!archive.busy());
        QVERIFY(archive.resultMessage().contains(
            QStringLiteral("Nothing was saved")));
        QCOMPARE(readAllBytes(target), published);

        client.emitPage({ archiveRow(kOther, QStringLiteral("text"), 3000,
                                      QStringLiteral("keep me")) },
                        true);
        QCOMPARE(finished.count(), 0);
        QCOMPARE(readAllBytes(target), published);
    }

    void negativeControlBypassingSummaryRedactionShowsStaleClaim()
    {
        Client modelClient;
        modelClient.testUserId = kAlice;
        modelClient.resetTimelineForTest(
            kRoom,
            { sourceEvent(kSource, QStringLiteral("secret source body"), 5),
              sourceEvent(kOther, QStringLiteral("other body"), 7) },
            0);
        Client signalClient;
        signalClient.testUserId = kAlice;

        SummaryRig summary(modelClient, signalClient);
        summary.controller.summarizeSelection(kRoom, { kSource, kOther });
        QCOMPARE(summary.controller.state(), QStringLiteral("running"));
        const quint64 job = summary.lastJob();

        QObject::disconnect(&signalClient, &MatrixClient::eventRedacted,
                            &summary.controller, nullptr);
        signalClient.emitRedacted(kRoom, kSource);
        QCOMPARE(summary.controller.state(), QStringLiteral("running"));

        summary.controller.onJobResult(
            summary.resultFor(job, QStringLiteral("- stale claim [m1]\n")));
        QCOMPARE(summary.controller.state(), QStringLiteral("done"));
        QCOMPARE(claimsOf(summary.controller),
                 QStringList{ QStringLiteral("stale claim") });
    }
};

QTEST_GUILESS_MAIN(CrossFeatureRedactionTest)
#include "CrossFeatureRedactionTest.moc"
