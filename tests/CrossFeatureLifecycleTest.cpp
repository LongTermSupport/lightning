#include "support/CrossFeatureLifecycleHarness.h"

#include "ai/AiTypes.h"
#include "app/AppController.h"
#include "app/DocumentController.h"
#include "app/SettingsManager.h"
#include "crypto/BackupController.h"
#include "matrix/MatrixClient.h"
#include "matrix/MockMatrixClient.h"
#include "media/MediaBridge.h"
#include "media/MediaPlaybackController.h"
#include "media/SharedPlaybackController.h"
#include "models/OutboxModel.h"
#include "models/PaginationController.h"
#include "models/TimelineModel.h"
#include "summaries/SummaryController.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <functional>
#include <memory>

using namespace crossfeature;
using lightning::ai::Capability;
using lightning::ai::JobRequest;
using lightning::ai::JobResult;

namespace {

const QString kRoom = QStringLiteral("!room:example.org");
const QString kRoot = QStringLiteral("$root:example.org");
const QString kSession = QStringLiteral("$session:example.org");
const QString kSource = QStringLiteral("$media:example.org");
const QString kRev = QStringLiteral(
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
constexpr quint64 kMaxMs = 14'400'000;
constexpr quint64 kView = 7;

QString change(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toBase64());
}

class FakeDocumentClient final : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    bool supportsProductEvents() const override { return true; }
    QString currentUserId() const override { return userId; }

    quint64 subscribeProductEvents(const QString &roomId,
                                   const QString &documentEventId,
                                   const QString &) override
    {
        Q_UNUSED(roomId);
        Q_UNUSED(documentEventId);
        lastViewGeneration = ++nextViewGeneration;
        return lastViewGeneration;
    }
    void unsubscribeProductEvents(quint64) override {}

    quint64 createDocument(const QString &roomId, const QString &docUuid,
                           const QString &, const QString &, const QString &,
                           quint64) override
    {
        ++createCalls;
        lastRoom = roomId;
        lastDocUuid = docUuid;
        createOp = nextOp++;
        return createOp;
    }

    quint64 sendDocumentChanges(const QString &roomId,
                                const QString &documentEventId,
                                const QString &, const QString &,
                                const QStringList &changes,
                                quint64) override
    {
        ++sendCalls;
        lastRoom = roomId;
        lastRoot = documentEventId;
        batches.append(changes);
        sendOp = nextOp++;
        sendOps.append(sendOp);
        return sendOp;
    }

    void finish(quint64 op, MatrixClient::ProductEventKind kind, bool ok,
                bool shared, const QString &stage,
                const QString &eventId = QString(),
                const QString &category = QString())
    {
        const QString echoed =
            kind == MatrixClient::ProductEventKind::Document
                ? lastDocUuid
                : lastRoot.isEmpty() ? lastDocUuid : lastRoot;
        Q_EMIT productEventFinished(op, int(kind), lastRoom, echoed,
                                    QString(), lastViewGeneration, ok, shared,
                                    stage, eventId, category);
    }

    void finishAnnotated(quint64 op, MatrixClient::ProductEventKind kind,
                         bool ok, bool shared, const QString &stage,
                         const QString &room, const QString &documentId,
                         quint64 generation,
                         const QString &eventId = QString(),
                         const QString &category = QString())
    {
        Q_EMIT productEventFinished(op, int(kind), room, documentId,
                                    QString(), generation, ok, shared, stage,
                                    eventId, category);
    }

    QString userId;
    quint64 nextOp = 100;
    quint64 nextViewGeneration = 0;
    quint64 lastViewGeneration = 0;
    int createCalls = 0;
    int sendCalls = 0;
    QString lastRoom;
    QString lastDocUuid;
    QString lastRoot;
    quint64 createOp = 0;
    quint64 sendOp = 0;
    QList<quint64> sendOps;
    QList<QStringList> batches;
};

class FakeBackupClient final : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    quint64 backupAction(const QString &action) override
    {
        actions << action;
        lastOp = ++counter;
        return lastOp;
    }
    quint64 ackRecoveryKey(const QString &keyId) override
    {
        ++ackCalls;
        ackedKeyId = keyId;
        lastOp = ++counter;
        return lastOp;
    }
    quint64 requestBackupProgress() override
    {
        ++progressRequests;
        return 0;
    }

    int ackCalls = 0;
    int progressRequests = 0;
    QString ackedKeyId;
    QStringList actions;
    quint64 lastOp = 0;

private:
    quint64 counter = 0;
};

bool showRecoveryKeyWithId(FakeBackupClient &client, quint64 op,
                           const QString &action, const QString &key,
                           const QString &keyId)
{
    return QMetaObject::invokeMethod(
        &client, "backupActionFinished", Qt::DirectConnection,
        Q_ARG(quint64, op), Q_ARG(QString, action), Q_ARG(bool, true),
        Q_ARG(QString, key), Q_ARG(QString, QString()), Q_ARG(QString, keyId));
}

class FakeMediaClient final : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    bool supportsMediaBridge() const override { return true; }

    quint64 fetchMedia(const QString &mediaKey, int kind,
                       int timeoutClass) override
    {
        Q_UNUSED(timeoutClass);
        const quint64 op = nextOp++;
        fetches.append({ op, mediaKey, kind });
        return op;
    }
    quint64 fetchMxcThumbnail(const QString &mxc, int width,
                              int height) override
    {
        Q_UNUSED(width);
        Q_UNUSED(height);
        const quint64 op = nextOp++;
        fetches.append({ op, mxc, 2 });
        return op;
    }
    void cancelMediaFetch(quint64 opId) override { cancels.append(opId); }

    void succeed(quint64 opId, const QByteArray &bytes)
    {
        Q_EMIT mediaReady(opId, QString(), 0, bytes,
                          QStringLiteral("image/png"), QString());
    }

    struct Fetch { quint64 opId; QString key; int kind; };
    QList<Fetch> fetches;
    QList<quint64> cancels;

private:
    quint64 nextOp = 1;
};

QByteArray pngBytes()
{
    QImage image(2, 2, QImage::Format_RGB32);
    image.fill(Qt::red);
    QBuffer buffer;
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return buffer.data();
}

QDateTime atMinute(int minute)
{
    return QDateTime(QDate(2026, 11, 29), QTime(9, minute));
}

TimelineEvent makeEvent(const QString &eventId, const QString &body,
                        int minute)
{
    TimelineEvent event;
    event.eventId = eventId;
    event.sender = QStringLiteral("@peer:test");
    event.senderDisplayName = QStringLiteral("Peer");
    event.body = body;
    event.type = TimelineEvent::TextMessage;
    event.status = TimelineEvent::Sent;
    event.timestamp = atMinute(minute);
    return event;
}

struct SummaryFixture {
    MockMatrixClient client;
    TimelineModel model;
    summaries::SummaryController controller;
    QString account = kAlice;
    QString room = kRoom;
    QStringList eventIds{ QStringLiteral("$e1"), QStringLiteral("$e2") };
    QHash<quint64, lightning::ai::JobSource> sources;
    QList<quint64> cancels;
    quint64 nextJob = 40;
    int submits = 0;

    SummaryFixture()
    {
        QList<TimelineEvent> events;
        events.append(makeEvent(eventIds.at(0), QStringLiteral("First body"), 5));
        events.append(makeEvent(eventIds.at(1), QStringLiteral("Second body"), 7));
        client.resetTimelineForTest(room, events, 0);
        model.setClient(&client);
        model.setRoomId(room);

        controller.setClient(&client);
        controller.setTimelineModel(&model);
        controller.setCurrentUserId(
            [this] { return account; });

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

    void reseedTimeline()
    {
        QList<TimelineEvent> events;
        events.append(makeEvent(eventIds.at(0), QStringLiteral("First body"), 5));
        events.append(makeEvent(eventIds.at(1), QStringLiteral("Second body"), 7));
        model.setRoomId(QString());
        client.resetTimelineForTest(room, events, 0);
        model.setRoomId(room);
    }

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

QStringList claimsOf(const summaries::SummaryController &controller)
{
    QStringList out;
    const QVariantList claims =
        controller.result().value(QStringLiteral("claims")).toList();
    for (const QVariant &claim : claims)
        out.append(claim.toMap().value(QStringLiteral("text")).toString());
    return out;
}

QVariantMap outboxRow(const QString &roomId, const QString &txn,
                      const QString &state = QStringLiteral("queued"),
                      const QVariantMap &progress = {})
{
    return {
        { QStringLiteral("roomId"), roomId },
        { QStringLiteral("transactionId"), txn },
        { QStringLiteral("threadRoot"), QStringLiteral("$root") },
        { QStringLiteral("kind"), QStringLiteral("text") },
        { QStringLiteral("preview"), QStringLiteral("hello outbox") },
        { QStringLiteral("state"), state },
        { QStringLiteral("progressRestarted"), false },
        { QStringLiteral("progress"),
          progress.isEmpty() ? QVariant() : QVariant(progress) },
        { QStringLiteral("retryable"), false },
        { QStringLiteral("cancelable"), true },
        { QStringLiteral("errorCategory"), QString() },
    };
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

} // namespace

class CrossFeatureLifecycleTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        QVERIFY(m_dataHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("cross-feature-lifecycle-test"));
    }

    void init()
    {
        QSettings settings;
        settings.clear();
        settings.sync();
    }

    void switchBeforeCompletionAppliesNothingToBob()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        saveAliceBob(app);
        switchTo(app, kAlice);

        CallbackScheduler scheduler;

        FakeDocumentClient docA;
        docA.userId = kAlice;
        DocumentController *doc = app.document();
        QVERIFY(doc != nullptr);
        doc->setClient(&docA);
        QVERIFY(doc->createDocument(kRoom, QStringLiteral("Notes"),
                                    change("init")));
        QCOMPARE(docA.createCalls, 1);
        const quint64 docOpA = docA.createOp;

        SummaryFixture summary;
        summary.controller.summarizeSelection(summary.room, summary.eventIds);
        const quint64 summaryJobA = summary.lastJob();
        QCOMPARE(summary.controller.state(), QStringLiteral("running"));

        FakeBackupClient backupA;
        BackupController backup;
        backup.setClient(&backupA);
        backup.runAction(QStringLiteral("enable"));
        QVERIFY(showRecoveryKeyWithId(backupA, backupA.lastOp,
                                      QStringLiteral("enable"),
                                      QStringLiteral("EsTx A key"),
                                      QStringLiteral("public-key-a")));
        backup.acknowledgeSavedRecoveryKey();
        QCOMPARE(backupA.ackCalls, 1);
        QVERIFY(backup.busy());
        const quint64 ackOpA = backupA.lastOp;

        SharedPlaybackController *playback = app.sharedPlayback();
        qint64 nowMs = 1000;
        playback->setMonotonicClockForTest([&nowMs] { return nowMs; });
        QCOMPARE(playback->accountId(), kAlice);
        const quint64 joinGenA =
            playback->join(kRoom, kSession, kSource, kRev, kMaxMs);
        QVERIFY(joinGenA != 0);
        playback->setViewGeneration(kView);
        QCOMPARE(playback->state(), SharedPlaybackController::State::Loading);
        QSignalSpy starts(playback, &SharedPlaybackController::startRequested);

        MockMatrixClient *mock = mockClient(app);
        QVERIFY(mock != nullptr);
        auto *outbox = qobject_cast<OutboxModel *>(app.outbox());
        QVERIFY(outbox != nullptr);
        mock->setOutboxRowsForTest(
            { outboxRow(kRoom, QStringLiteral("txn-a")) });
        outbox->refresh();
        QTRY_COMPARE(outbox->rowCount(), 1);

        app.setCurrentRoomId(kRoom);
        app.pagination()->saveSelection(kRoom, QStringLiteral("$alice-pick"));

        scheduler.hold(QStringLiteral("document"), [&] {
            docA.finish(docOpA, MatrixClient::ProductEventKind::Document,
                        true, true, QStringLiteral("sent"), kRoot);
        });
        const JobResult summaryResultA =
            summary.resultFor(summaryJobA, QStringLiteral("- A late [m1]\n"));
        scheduler.hold(QStringLiteral("summary"), [&] {
            summary.controller.onJobResult(summaryResultA);
        });
        scheduler.hold(QStringLiteral("backup"), [&] {
            Q_EMIT backupA.backupActionFinished(
                ackOpA, QStringLiteral("ack_recovery_key"), false, QString(),
                QStringLiteral("rejected"));
        });
        scheduler.hold(QStringLiteral("playback"),
                       [&] { playback->sourceReady(joinGenA); });
        scheduler.hold(QStringLiteral("outbox"), [&] {
            Q_EMIT mock->outboxUpdated(
                0, 0, QStringLiteral("healthy"),
                { outboxRow(kRoom, QStringLiteral("txn-a")) });
        });
        QCOMPARE(scheduler.pending(), 5);

        mock->setOutboxRowsForTest({});
        beginSwitch(app, kBob);
        QVERIFY(scheduler.release(QStringLiteral("outbox")));
        completeSwitch(app, kBob);
        Q_EMIT backupA.loggedOut();
        Q_EMIT summary.client.loggedOut();
        summary.account = kBob;
        summary.reseedTimeline();
        summary.nextJob = summaryJobA;
        summary.controller.summarizeSelection(summary.room, summary.eventIds);
        QCOMPARE(summary.lastJob(), summaryJobA);
        QCOMPARE(summary.controller.state(), QStringLiteral("running"));
        const int summaryRevision = summary.controller.revision();
        const int backupProgressBefore = backupA.progressRequests;

        scheduler.releaseReverse();
        QCOMPARE(scheduler.pending(), 0);

        QVERIFY(doc->documentId().isEmpty());
        QCOMPARE(doc->status(), QStringLiteral("unavailable"));
        QCOMPARE(doc->pendingBatches(), 0);
        QVERIFY(doc->text().isEmpty());
        QCOMPARE(summary.controller.state(), QStringLiteral("running"));
        QCOMPARE(summary.controller.revision(), summaryRevision);
        QVERIFY(claimsOf(summary.controller).isEmpty());
        QVERIFY(!backup.busy());
        QVERIFY(backup.recoveryKey().isEmpty());
        QVERIFY(backup.error().isEmpty());
        QCOMPARE(backupA.ackCalls, 1);
        QCOMPARE(backupA.progressRequests, backupProgressBefore);
        QCOMPARE(playback->accountId(), kBob);
        QCOMPARE(playback->state(), SharedPlaybackController::State::Idle);
        QVERIFY(playback->sessionId().isEmpty());
        QCOMPARE(starts.count(), 0);
        QCOMPARE(outbox->rowCount(), 0);
        QVERIFY(app.currentRoomId().isEmpty());
        QCOMPARE(app.pagination()->savedSelection(kRoom), QString());
    }

    void retireBeforeProgressAppliesNothingToBob()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        saveAliceBob(app);
        switchTo(app, kAlice);

        CallbackScheduler scheduler;

        FakeDocumentClient docA;
        docA.userId = kAlice;
        DocumentController *doc = app.document();
        doc->setClient(&docA);
        QVERIFY(doc->createDocument(kRoom, QStringLiteral("Notes"),
                                    change("init")));
        const quint64 docOpA = docA.createOp;

        SharedPlaybackController *playback = app.sharedPlayback();
        qint64 nowMs = 1000;
        playback->setMonotonicClockForTest([&nowMs] { return nowMs; });
        const quint64 joinGenA =
            playback->join(kRoom, kSession, kSource, kRev, kMaxMs);
        playback->setViewGeneration(kView);
        playback->sourceReady(joinGenA);
        QCOMPARE(playback->state(),
                 SharedPlaybackController::State::JoinedPaused);
        QSignalSpy starts(playback, &SharedPlaybackController::startRequested);

        MockMatrixClient *mock = mockClient(app);
        auto *outbox = qobject_cast<OutboxModel *>(app.outbox());
        mock->setOutboxRowsForTest(
            { outboxRow(kRoom, QStringLiteral("txn-a")) });
        outbox->refresh();
        QTRY_COMPARE(outbox->rowCount(), 1);

        scheduler.hold(QStringLiteral("document-progress"), [&] {
            docA.finish(docOpA, MatrixClient::ProductEventKind::Document,
                        true, false, QStringLiteral("queued"));
        });
        scheduler.hold(QStringLiteral("playback-progress"), [&] {
            playback->handlePlaybackEvent(
                kRoom, kSession, QStringLiteral("$sample:example.org"),
                QStringLiteral("@peer:example.org"),
                sampleContent(5, QStringLiteral("11111111111111111111111111111111"),
                              1, 1000, true),
                false, false, kView);
        });
        scheduler.hold(QStringLiteral("outbox-progress"), [&] {
            Q_EMIT mock->outboxUpdated(
                0, 0, QStringLiteral("healthy"),
                { outboxRow(kRoom, QStringLiteral("txn-a"),
                            QStringLiteral("sending"),
                            QVariantMap{ { QStringLiteral("current"), 3 },
                                         { QStringLiteral("total"), 4 } }) });
        });

        mock->setOutboxRowsForTest({});
        beginSwitch(app, kBob);
        QVERIFY(scheduler.release(QStringLiteral("outbox-progress")));
        completeSwitch(app, kBob);
        app.removeAccount(kAlice);
        QTRY_VERIFY_WITH_TIMEOUT(!app.settings()->hasSavedAccount(kAlice), 20000);
        QCOMPARE(app.auth()->currentUserId(), kBob);

        scheduler.releaseAll();
        QCOMPARE(scheduler.pending(), 0);

        QVERIFY(doc->documentId().isEmpty());
        QCOMPARE(doc->status(), QStringLiteral("unavailable"));
        QCOMPARE(doc->pendingBatches(), 0);
        QCOMPARE(playback->accountId(), kBob);
        QCOMPARE(playback->state(), SharedPlaybackController::State::Idle);
        QCOMPARE(starts.count(), 0);
        QCOMPARE(outbox->rowCount(), 0);
        QCOMPARE(docA.createCalls, 1);
    }

    void duplicateTerminalSettlesConsumerOnce()
    {
        FakeDocumentClient client;
        client.userId = kBob;
        DocumentController doc;
        doc.setClient(&client);
        QVERIFY(doc.createDocument(kRoom, QStringLiteral("Notes"),
                                   change("init")));
        client.finish(client.createOp,
                      MatrixClient::ProductEventKind::Document, true, true,
                      QStringLiteral("sent"), kRoot);
        QCOMPARE(doc.status(), QStringLiteral("shared"));
        client.finish(client.createOp,
                      MatrixClient::ProductEventKind::Document, false, false,
                      QStringLiteral("failed"), kRoot,
                      QStringLiteral("rejected"));
        QCOMPARE(doc.status(), QStringLiteral("shared"));
        QCOMPARE(doc.documentId(), kRoot);
        QCOMPARE(doc.pendingBatches(), 0);
        QCOMPARE(client.createCalls, 1);

        QVERIFY(doc.appendEdits({ change("one") }));
        QTRY_COMPARE(client.sendCalls, 1);
        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      true, QStringLiteral("sent"),
                      QStringLiteral("$change:example.org"));
        QCOMPARE(doc.pendingBatches(), 0);
        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, false,
                      false, QStringLiteral("failed"),
                      QStringLiteral("$change:example.org"),
                      QStringLiteral("rejected"));
        QCOMPARE(doc.status(), QStringLiteral("shared"));
        QCOMPARE(client.sendCalls, 1);

        SummaryFixture summary;
        summary.account = kBob;
        summary.controller.summarizeSelection(summary.room, summary.eventIds);
        const quint64 job = summary.lastJob();
        summary.controller.onJobResult(
            summary.resultFor(job, QStringLiteral("- Bob [m1]\n")));
        QCOMPARE(summary.controller.state(), QStringLiteral("done"));
        QCOMPARE(claimsOf(summary.controller),
                 QStringList{ QStringLiteral("Bob") });
        const int revision = summary.controller.revision();
        summary.controller.onJobResult(
            summary.resultFor(job, QStringLiteral("- Bob again [m1]\n")));
        QCOMPARE(summary.controller.revision(), revision);
        QCOMPARE(claimsOf(summary.controller),
                 QStringList{ QStringLiteral("Bob") });

        FakeBackupClient backupClient;
        BackupController backup;
        backup.setClient(&backupClient);
        backup.runAction(QStringLiteral("enable"));
        QVERIFY(showRecoveryKeyWithId(backupClient, backupClient.lastOp,
                                      QStringLiteral("enable"),
                                      QStringLiteral("EsTx B key"),
                                      QStringLiteral("public-key-b")));
        backup.acknowledgeSavedRecoveryKey();
        const quint64 ackOp = backupClient.lastOp;
        Q_EMIT backupClient.backupActionFinished(
            ackOp, QStringLiteral("ack_recovery_key"), true, QString(),
            QString());
        QVERIFY(!backup.busy());
        Q_EMIT backupClient.backupActionFinished(
            ackOp, QStringLiteral("ack_recovery_key"), false, QString(),
            QString());
        QVERIFY(!backup.busy());
        QVERIFY(backup.error().isEmpty());
        QCOMPARE(backupClient.ackCalls, 1);

        FakeMediaClient mediaClient;
        mediaClient.setLoggedInForTest(true);
        MediaBridge bridge;
        bridge.setClient(&mediaClient);
        QSignalSpy cached(&bridge, &MediaBridge::mediaCached);
        QSignalSpy failed(&bridge, &MediaBridge::mediaFetchFailed);
        const QString mxc = QStringLiteral("mxc://example.org/avatar-b");
        bridge.avatarSource(mxc, 64);
        QCOMPARE(mediaClient.fetches.size(), 1);
        const quint64 fetchOp = mediaClient.fetches.first().opId;
        mediaClient.succeed(fetchOp, pngBytes());
        mediaClient.succeed(fetchOp, pngBytes());
        QCOMPARE(cached.count(), 1);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(mediaClient.fetches.size(), 1);
    }

    void indeterminateThenTerminalReconcilesWithoutRetry()
    {
        FakeDocumentClient client;
        client.userId = kBob;
        DocumentController doc;
        doc.setClient(&client);
        QVERIFY(doc.createDocument(kRoom, QStringLiteral("Notes"),
                                   change("init")));
        client.finish(client.createOp,
                      MatrixClient::ProductEventKind::Document, false, false,
                      QStringLiteral("indeterminate"));
        QCOMPARE(doc.pendingBatches(), 1);
        QCOMPARE(client.createCalls, 1);
        client.finish(client.createOp,
                      MatrixClient::ProductEventKind::Document, true, false,
                      QStringLiteral("saving"));
        QCOMPARE(doc.pendingBatches(), 1);
        QCOMPARE(client.createCalls, 1);
        client.finish(client.createOp,
                      MatrixClient::ProductEventKind::Document, true, true,
                      QStringLiteral("sent"), kRoot);
        QCOMPARE(doc.status(), QStringLiteral("shared"));
        QCOMPARE(doc.pendingBatches(), 0);
        QCOMPARE(client.createCalls, 1);
    }

    void timeoutThenLateTerminalDoesNotRetry()
    {
        FakeMediaClient client;
        client.setLoggedInForTest(true);
        MediaBridge bridge;
        bridge.setClient(&client);
        bridge.setInflightTimeoutMsForTest(0);
        bridge.setFailureRetryMsForTest(0);
        QSignalSpy cached(&bridge, &MediaBridge::mediaCached);
        QSignalSpy failed(&bridge, &MediaBridge::mediaFetchFailed);

        const QString mxc = QStringLiteral("mxc://example.org/avatar-timeout");
        bridge.avatarSource(mxc, 64);
        QCOMPARE(client.fetches.size(), 1);
        const quint64 firstOp = client.fetches.first().opId;

        CallbackScheduler scheduler;
        scheduler.hold(QStringLiteral("late-success"),
                       [&] { client.succeed(firstOp, pngBytes()); });

        bridge.checkInflightTimeouts();
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().at(1).toString(), QStringLiteral("timeout"));
        QCOMPARE(client.fetches.size(), 1);

        scheduler.releaseAll();
        QCOMPARE(cached.count(), 0);
        QCOMPARE(client.fetches.size(), 1);

        bridge.avatarSource(mxc, 64);
        QCOMPARE(client.fetches.size(), 2);
        client.succeed(client.fetches.last().opId, pngBytes());
        QCOMPARE(cached.count(), 1);
        QCOMPARE(failed.count(), 1);
    }

    void sameEventIdentityUnderTwoAccountContexts()
    {
        FakeDocumentClient aliceClient;
        aliceClient.userId = kAlice;
        aliceClient.nextOp = 100;
        aliceClient.nextViewGeneration = 0;
        DocumentController doc;
        doc.setClient(&aliceClient);
        QVERIFY(doc.createDocument(kRoom, QStringLiteral("Notes"),
                                   change("init")));
        aliceClient.finish(aliceClient.createOp,
                           MatrixClient::ProductEventKind::Document, true,
                           true, QStringLiteral("sent"), kRoot);
        QCOMPARE(doc.documentId(), kRoot);
        QVERIFY(doc.appendEdits({ change("one") }));
        QTRY_COMPARE(aliceClient.sendCalls, 1);
        const quint64 aliceSendOp = aliceClient.sendOp;
        const quint64 aliceGeneration = 1;
        QCOMPARE(doc.pendingBatches(), 1);

        FakeDocumentClient bobClient;
        bobClient.userId = kBob;
        bobClient.nextOp = 100;
        bobClient.nextViewGeneration = 100;
        doc.setClient(&bobClient);
        QCOMPARE(doc.pendingBatches(), 0);
        QVERIFY(doc.createDocument(kRoom, QStringLiteral("Notes"),
                                   change("init")));
        bobClient.finish(bobClient.createOp,
                         MatrixClient::ProductEventKind::Document, true,
                         true, QStringLiteral("sent"), kRoot);
        QCOMPARE(doc.documentId(), kRoot);
        QVERIFY(doc.appendEdits({ change("two") }));
        QTRY_COMPARE(bobClient.sendCalls, 1);
        QCOMPARE(bobClient.sendOp, aliceSendOp);
        QCOMPARE(doc.pendingBatches(), 1);

        bobClient.finishAnnotated(aliceSendOp,
                                  MatrixClient::ProductEventKind::DocumentChange,
                                  true, true, QStringLiteral("sent"), kRoom,
                                  kRoot, aliceGeneration,
                                  QStringLiteral("$change-a:example.org"));
        QCOMPARE(doc.pendingBatches(), 1);

        bobClient.finishAnnotated(bobClient.sendOp,
                                  MatrixClient::ProductEventKind::DocumentChange,
                                  true, true, QStringLiteral("sent"), kRoom,
                                  kRoot, 101,
                                  QStringLiteral("$change-b:example.org"));
        QCOMPARE(doc.pendingBatches(), 0);
        QCOMPARE(bobClient.sendCalls, 1);
    }

    void restoreReturnsOnlyDurableState()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        saveAliceBob(app);
        switchTo(app, kAlice);

        const QString clip = QStringLiteral("$clip:one.example");
        const QString watched = QStringLiteral("$watched:one.example");
        app.pagination()->saveSelection(kRoom, QStringLiteral("$alice-pick"));
        app.playback()->rememberVideoPosition(clip, 55000, 180000);
        app.playback()->markVideoFinished(watched);

        FakeDocumentClient docA;
        docA.userId = kAlice;
        DocumentController *doc = app.document();
        doc->setClient(&docA);
        QVERIFY(doc->createDocument(kRoom, QStringLiteral("Notes"),
                                    change("init")));
        const quint64 docOpA = docA.createOp;

        MockMatrixClient *mock = mockClient(app);
        auto *outbox = qobject_cast<OutboxModel *>(app.outbox());
        mock->setOutboxRowsForTest(
            { outboxRow(kRoom, QStringLiteral("txn-a")) });
        outbox->refresh();
        QTRY_COMPARE(outbox->rowCount(), 1);

        mock->setOutboxRowsForTest({});
        switchTo(app, kBob);
        QCOMPARE(app.pagination()->savedSelection(kRoom), QString());
        QCOMPARE(app.playback()->videoResumePosition(clip), qint64(0));
        QVERIFY(!app.playback()->videoFinished(watched));
        docA.finish(docOpA, MatrixClient::ProductEventKind::Document, true,
                    true, QStringLiteral("sent"), kRoot);
        QCOMPARE(doc->pendingBatches(), 0);
        QCOMPARE(outbox->rowCount(), 0);

        mock->setOutboxRowsForTest(
            { outboxRow(kRoom, QStringLiteral("txn-a")) });
        switchTo(app, kAlice);
        QCOMPARE(app.pagination()->savedSelection(kRoom),
                 QStringLiteral("$alice-pick"));
        QCOMPARE(app.playback()->videoResumePosition(clip), qint64(0));
        QVERIFY(!app.playback()->videoFinished(watched));
        QVERIFY(doc->documentId().isEmpty());
        QCOMPARE(doc->pendingBatches(), 0);
        outbox->refresh();
        QTRY_COMPARE(outbox->rowCount(), 1);
        const QModelIndex row = outbox->index(0, 0);
        QCOMPARE(outbox->data(row, OutboxModel::TransactionIdRole).toString(),
                 QStringLiteral("txn-a"));
    }

private:
    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;
};

QTEST_GUILESS_MAIN(CrossFeatureLifecycleTest)
#include "CrossFeatureLifecycleTest.moc"
