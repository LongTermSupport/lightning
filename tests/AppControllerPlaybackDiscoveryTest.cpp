#include "app/AppController.h"
#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"
#include "matrix/MockMatrixClient.h"
#include "matrix/TimelineEvent.h"
#include "models/TimelineModel.h"
#include "threads/ThreadController.h"
#include "storage/SecretStore.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

class FakeSecretStore final : public SecretStore
{
    Q_OBJECT
public:
    explicit FakeSecretStore(QObject *parent = nullptr) : SecretStore(parent) {}

    bool isSecure() const override { return true; }
    bool isAvailable() const override { return true; }
    QString backendName() const override { return QStringLiteral("test"); }

    bool storeSecret(const QString &userId, const QString &key,
                     const QString &value) override
    {
        m_values.insert(userId + QLatin1Char('/') + key, value);
        return true;
    }
    QString readSecret(const QString &userId, const QString &key) const override
    { return m_values.value(userId + QLatin1Char('/') + key); }
    bool deleteSecret(const QString &userId, const QString &key) override
    { return m_values.remove(userId + QLatin1Char('/') + key) > 0; }
    bool clearAccountSecrets(const QString &userId) override
    {
        const QString prefix = userId + QLatin1Char('/');
        for (auto it = m_values.begin(); it != m_values.end();) {
            if (it.key().startsWith(prefix))
                it = m_values.erase(it);
            else
                ++it;
        }
        return true;
    }
    QString lastError() const override { return {}; }

private:
    QHash<QString, QString> m_values;
};

const QString kAlice = QStringLiteral("@alice:one.example");
const QString kBob = QStringLiteral("@bob:one.example");
const QString kHsOne = QStringLiteral("https://one.example");
const QString kRoom = QStringLiteral("!room:one.example");
const QString kOtherRoom = QStringLiteral("!other:one.example");
const QString kSession = QStringLiteral("$session:one.example");
const QString kSource = QStringLiteral("$source:one.example");
const QString kRevision =
    QStringLiteral("0123456789abcdef0123456789abcdef"
                   "0123456789abcdef0123456789abcdef");

QVariantMap sessionContent(const QVariantMap &overrides = {})
{
    QVariantMap content{
        { QStringLiteral("v"), 1 },
        { QStringLiteral("source_event_id"), kSource },
        { QStringLiteral("source_revision"), kRevision },
        { QStringLiteral("max_duration_ms"), 3600000 },
    };
    for (auto it = overrides.constBegin(); it != overrides.constEnd(); ++it)
        content.insert(it.key(), it.value());
    return content;
}

MockMatrixClient *productMock(AppController &app)
{
    auto *mock = qobject_cast<MockMatrixClient *>(
        app.findChild<MatrixClient *>());
    if (!mock)
        return nullptr;
    mock->mockSupportsProductEvents = true;
    return mock;
}

void emitProduct(AppController &app, int kind, const QString &roomId,
                 const QString &sessionId, const QString &eventId,
                 const QString &senderId, const QVariantMap &content)
{
    MatrixClient *client = app.findChild<MatrixClient *>();
    QVERIFY(client != nullptr);
    QVERIFY(QMetaObject::invokeMethod(
        client, "productEventReceived", Qt::DirectConnection,
        Q_ARG(int, kind), Q_ARG(QString, roomId), Q_ARG(QString, QString()),
        Q_ARG(QString, sessionId), Q_ARG(QString, eventId),
        Q_ARG(QString, senderId), Q_ARG(QVariantMap, content),
        Q_ARG(quint64, quint64(1))));
}

} // namespace

class AppControllerPlaybackDiscoveryTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;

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
            QStringLiteral("app-controller-playback-discovery-test"));
        QSettings settings;
        settings.clear();
        settings.sync();
    }

    void validRemoteSessionProjectsInvitation()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        app.settings()->saveSession(kHsOne, kAlice,
                                    QStringLiteral("ALICEDEV"),
                                    QStringLiteral("alice-token-fixture"));
        app.switchToAccount(kAlice);
        QTRY_VERIFY(!app.accountSwitching());

        emitProduct(app, int(MatrixClient::ProductEventKind::PlaybackSession),
                    kRoom, kSession, kSession, kBob, sessionContent());

        const QVariantMap invitation = app.sharedPlaybackInvitation();
        QCOMPARE(invitation.value(QStringLiteral("roomId")).toString(),
                 kRoom);
        QCOMPARE(invitation.value(QStringLiteral("sessionId")).toString(),
                 kSession);
        QCOMPARE(
            invitation.value(QStringLiteral("sourceEventId")).toString(),
            kSource);
        QCOMPARE(
            invitation.value(QStringLiteral("sourceRevision")).toString(),
            kRevision);
        QCOMPARE(invitation.value(QStringLiteral("accountId")).toString(),
                 kAlice);
        QVERIFY(invitation.contains(QStringLiteral("senderDisplayName")));
        QVERIFY(!invitation.contains(QStringLiteral("senderId")));
        QVERIFY(invitation.value(QStringLiteral("ageMs")).toLongLong() >= 0);
        QCOMPARE(invitation.value(QStringLiteral("maxDurationMs"))
                     .toLongLong(),
                 3600000LL);
        QVERIFY(invitation.value(QStringLiteral("source"))
                    .toMap()
                    .isEmpty());
    }

    void malformedRemoteSessionsAreRejected()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        app.settings()->saveSession(kHsOne, kAlice,
                                    QStringLiteral("ALICEDEV"),
                                    QStringLiteral("alice-token-fixture"));
        app.switchToAccount(kAlice);
        QTRY_VERIFY(!app.accountSwitching());

        const int sessionKind =
            int(MatrixClient::ProductEventKind::PlaybackSession);
        const QList<QVariantMap> rejected{
            sessionContent({ { QStringLiteral("v"), 2 } }),
            sessionContent(
                { { QStringLiteral("source_revision"), QString(63, QLatin1Char('a')) } }),
            sessionContent(
                { { QStringLiteral("source_revision"), QString(64, QLatin1Char('A')) } }),
            sessionContent({ { QStringLiteral("max_duration_ms"), 0 } }),
            sessionContent(
                { { QStringLiteral("max_duration_ms"), 14400001 } }),
            sessionContent(
                { { QStringLiteral("source_event_id"), QStringLiteral("source") } }),
        };
        for (const QVariantMap &content : rejected) {
            emitProduct(app, sessionKind, kRoom, kSession, kSession, kBob,
                        content);
            QVERIFY2(app.sharedPlaybackInvitation().isEmpty(),
                     qPrintable(content.value(QStringLiteral("v")).toString()));
        }
        emitProduct(app, sessionKind, kRoom, QStringLiteral("session"),
                    kSession, kBob, sessionContent());
        QVERIFY(app.sharedPlaybackInvitation().isEmpty());
        emitProduct(app, sessionKind, kRoom, kSession, kSession, QString(),
                    sessionContent());
        QVERIFY(app.sharedPlaybackInvitation().isEmpty());
    }

    void remoteInvitationSourceRequiresMatchingRevision()
    {
        const QVariantMap resolved{
            { QStringLiteral("eventId"), kSource },
            { QStringLiteral("revision"), kRevision },
        };
        QCOMPARE(AppController::remoteInvitationSource(resolved, kRevision),
                 resolved);
        QVERIFY(AppController::remoteInvitationSource(
                    resolved, QString(64, QLatin1Char('b')))
                    .isEmpty());
        QVERIFY(AppController::remoteInvitationSource(QVariantMap{},
                                                      kRevision)
                    .isEmpty());

        const QVariantMap other{
            { QStringLiteral("eventId"), kSource },
            { QStringLiteral("revision"), QString(64, QLatin1Char('b')) },
        };
        QCOMPARE(AppController::remoteInvitationSource(
                     QList<QVariantMap>{ other, resolved }, kRevision),
                 resolved);
        QCOMPARE(AppController::remoteInvitationSource(
                     QList<QVariantMap>{ resolved, other }, kRevision),
                 resolved);
        QVERIFY(AppController::remoteInvitationSource(
                    QList<QVariantMap>{ other }, kRevision)
                    .isEmpty());
        QVERIFY(AppController::remoteInvitationSource(
                    QList<QVariantMap>{}, kRevision)
                    .isEmpty());
    }

    void discoveryResubscribesAfterLeaveAndRoomSwitch()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        app.settings()->saveSession(kHsOne, kAlice,
                                    QStringLiteral("ALICEDEV"),
                                    QStringLiteral("alice-token-fixture"));
        app.switchToAccount(kAlice);
        QTRY_VERIFY(!app.accountSwitching());
        MockMatrixClient *mock = productMock(app);
        QVERIFY(mock != nullptr);

        app.setCurrentRoomId(kRoom);
        QVERIFY(!mock->mockProductSubscriptions.isEmpty());
        const auto &discovery = mock->mockProductSubscriptions.last();
        QCOMPARE(discovery.roomId, kRoom);
        QVERIFY(discovery.sessionId.isEmpty());
        const quint64 discoveryGeneration = discovery.generation;

        const QString session2 = QStringLiteral("$session2:one.example");
        emitProduct(app, int(MatrixClient::ProductEventKind::PlaybackSession),
                    kRoom, kSession, kSession, kBob, sessionContent());
        QVERIFY(!app.sharedPlaybackInvitation().isEmpty());

        app.setCurrentRoomId(kOtherRoom);
        QVERIFY(mock->mockProductUnsubscribes.contains(discoveryGeneration));
        QCOMPARE(mock->mockProductSubscriptions.last().roomId, kOtherRoom);
        QVERIFY(app.sharedPlaybackInvitation().isEmpty());

        app.setCurrentRoomId(kRoom);
        const quint64 gen = app.sharedPlayback()->join(
            kRoom, kSession, kSource, kRevision, 3600000);
        QVERIFY(gen != 0);
        QCOMPARE(mock->mockProductSubscriptions.last().sessionId, kSession);

        app.sharedPlayback()->leave();
        QCOMPARE(mock->mockProductSubscriptions.last().roomId, kRoom);
        QVERIFY(mock->mockProductSubscriptions.last().sessionId.isEmpty());

        emitProduct(app, int(MatrixClient::ProductEventKind::PlaybackSession),
                    kRoom, session2, session2, kBob, sessionContent());
        QCOMPARE(app.sharedPlaybackInvitation()
                     .value(QStringLiteral("sessionId"))
                     .toString(),
                 session2);
    }

    void threadModelSourceEnrichesRemoteInvitation()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        app.settings()->saveSession(kHsOne, kAlice,
                                    QStringLiteral("ALICEDEV"),
                                    QStringLiteral("alice-token-fixture"));
        app.switchToAccount(kAlice);
        QTRY_VERIFY(!app.accountSwitching());
        MockMatrixClient *mock = productMock(app);
        QVERIFY(mock != nullptr);

        const QString rootId = QStringLiteral("$root:one.example");
        TimelineEvent root;
        root.eventId = rootId;
        root.roomId = kRoom;
        root.sender = kBob;
        root.body = QStringLiteral("root");
        root.timestamp = QDateTime::fromMSecsSinceEpoch(1700000000000);
        root.isThreadRoot = true;
        root.threadReplyCount = 1;
        TimelineEvent audio;
        audio.eventId = kSource;
        audio.roomId = kRoom;
        audio.sender = kBob;
        audio.body = QStringLiteral("voice.ogg");
        audio.type = TimelineEvent::Audio;
        audio.threadRootId = rootId;
        audio.mediaKey = kSource;
        audio.mediaMimetype = QStringLiteral("audio/ogg");
        audio.mediaFilename = QStringLiteral("voice.ogg");
        audio.mediaSourceAvailable = true;
        audio.mediaSize = 4096;
        audio.mediaDurationMs = 60000;
        audio.timestamp =
            QDateTime::fromMSecsSinceEpoch(1700000001000);
        mock->resetTimelineForTest(kRoom, { root, audio }, 0);

        app.openRoom(kRoom);
        QTRY_COMPARE(app.currentRoomId(), kRoom);
        app.setCurrentRoomId(kOtherRoom);
        app.setCurrentRoomId(kRoom);
        app.thread()->openThread(kRoom, rootId);
        TimelineModel *threadModel = app.thread()->model();
        QVERIFY(threadModel != nullptr);
        QTRY_COMPARE(threadModel->realRoomIdForEvent(kSource), kRoom);
        mock->resetTimelineForTest(kRoom, { root }, 0);
        QVERIFY(app.timeline()->realRoomIdForEvent(kSource).isEmpty());
        QTRY_COMPARE(threadModel->realRoomIdForEvent(kSource), kRoom);

        const QVariantMap resolved = threadModel->sharedPlaybackSource(
            kAlice, kRoom, kSource, true);
        const QString revision =
            resolved.value(QStringLiteral("revision")).toString();
        QCOMPARE(revision.size(), 64);
        const QString operationId =
            resolved.value(QStringLiteral("operationId")).toString();
        QVERIFY(!operationId.isEmpty());

        emitProduct(app, int(MatrixClient::ProductEventKind::PlaybackSession),
                    kRoom, kSession, kSession, kBob,
                    sessionContent({
                        { QStringLiteral("source_event_id"), kSource },
                        { QStringLiteral("source_revision"), revision },
                    }));
        const QVariantMap source =
            app.sharedPlaybackInvitation().value(QStringLiteral("source"))
                .toMap();
        QCOMPARE(source.value(QStringLiteral("eventId")).toString(), kSource);
        QCOMPARE(source.value(QStringLiteral("mediaKey")).toString(),
                 resolved.value(QStringLiteral("mediaKey")).toString());
        QCOMPARE(source.value(QStringLiteral("revision")).toString(),
                 revision);

        QSignalSpy changed(&app,
                           &AppController::sharedPlaybackInvitationChanged);
        QVERIFY(threadModel->recordSharedPlaybackSeekability(
            kSource, operationId, true));
        QTRY_VERIFY(changed.count() >= 1);
        QCOMPARE(app.sharedPlaybackInvitation()
                     .value(QStringLiteral("source"))
                     .toMap()
                     .value(QStringLiteral("seekability"))
                     .toString(),
                 QStringLiteral("verified"));
    }

    void endEventAndRoomSwitchClearRemoteInvitation()
    {
        AppController app(AppController::MockBackend);
        FakeSecretStore secrets;
        app.settings()->setSecretStore(&secrets);
        app.settings()->saveSession(kHsOne, kAlice,
                                    QStringLiteral("ALICEDEV"),
                                    QStringLiteral("alice-token-fixture"));
        app.switchToAccount(kAlice);
        QTRY_VERIFY(!app.accountSwitching());
        app.setCurrentRoomId(kRoom);

        const int sessionKind =
            int(MatrixClient::ProductEventKind::PlaybackSession);
        emitProduct(app, sessionKind, kRoom, kSession, kSession, kBob,
                    sessionContent());
        QVERIFY(!app.sharedPlaybackInvitation().isEmpty());

        const auto endContent = [](const QString &revision) {
            return QVariantMap{
                { QStringLiteral("v"), 1 },
                { QStringLiteral("kind"), QStringLiteral("end") },
                { QStringLiteral("clock"), 7 },
                { QStringLiteral("control_id"), QString(32, QLatin1Char('b')) },
                { QStringLiteral("source_revision"), revision },
                { QStringLiteral("m.relates_to"),
                  QVariantMap{
                      { QStringLiteral("rel_type"),
                        QStringLiteral("m.reference") },
                      { QStringLiteral("event_id"), kSession },
                  } },
            };
        };
        emitProduct(app, int(MatrixClient::ProductEventKind::Playback), kRoom,
                    kSession, QStringLiteral("$end:one.example"), kBob,
                    endContent(QString(64, QLatin1Char('c'))));
        QVERIFY(!app.sharedPlaybackInvitation().isEmpty());

        emitProduct(app, int(MatrixClient::ProductEventKind::Playback), kRoom,
                    kSession, QStringLiteral("$end:one.example"), kBob,
                    endContent(kRevision));
        QVERIFY(app.sharedPlaybackInvitation().isEmpty());

        emitProduct(app, sessionKind, kRoom, kSession, kSession, kBob,
                    sessionContent());
        QVERIFY(!app.sharedPlaybackInvitation().isEmpty());
        app.setCurrentRoomId(kOtherRoom);
        QVERIFY(app.sharedPlaybackInvitation().isEmpty());
    }
};

QTEST_MAIN(AppControllerPlaybackDiscoveryTest)
#include "AppControllerPlaybackDiscoveryTest.moc"
