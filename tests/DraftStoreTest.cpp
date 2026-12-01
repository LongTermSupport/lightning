
#include "app/DraftStore.h"
#include "app/SettingsManager.h"
#include "matrix/MockMatrixClient.h"
#include "models/MessageComposer.h"
#include "storage/SecretStore.h"
#include "threads/ThreadController.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {
constexpr int kSignalTimeoutMs = 3000;
// Seeded mock rooms: !general is unencrypted, !devs is encrypted.
const QString kPlainRoom = QStringLiteral("!general:mock.local");
const QString kEncryptedRoom = QStringLiteral("!devs:mock.local");

class DraftFakeSecretStore final : public SecretStore
{
public:
    explicit DraftFakeSecretStore(QObject *parent = nullptr)
        : SecretStore(parent)
    {
    }
    bool isSecure() const override { return true; }
    bool isAvailable() const override { return true; }
    QString backendName() const override { return QStringLiteral("test"); }
    bool storeSecret(const QString &userId, const QString &key,
                     const QString &value) override
    {
        m_values.insert(userId + QLatin1Char('/') + key, value);
        return true;
    }
    QString readSecret(const QString &userId,
                       const QString &key) const override
    {
        return m_values.value(userId + QLatin1Char('/') + key);
    }
    bool deleteSecret(const QString &userId, const QString &key) override
    {
        m_values.remove(userId + QLatin1Char('/') + key);
        return true;
    }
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

class ToggleEncryptionClient final : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    bool plainEncrypted = false;

    void setPlainEncrypted(bool on)
    {
        plainEncrypted = on;
        Q_EMIT roomsChanged();
    }

    QList<RoomInfo> rooms() const override
    {
        QList<RoomInfo> all = MockMatrixClient::rooms();
        if (plainEncrypted) {
            for (RoomInfo &info : all) {
                if (info.id == kPlainRoom) {
                    info.encrypted = true;
                    info.encryptionKnown = true;
                }
            }
        }
        return all;
    }
};

bool settingsContainText(SettingsManager &settings, const QString &needle)
{
    for (const QVariant &value : settings.roomDrafts()) {
        const QVariantMap row = value.toMap();
        if (row.value(QStringLiteral("text")).toString().contains(needle))
            return true;
        for (const QVariant &version : row.value(QStringLiteral("versions")).toList())
            if (version.toMap().value(QStringLiteral("text")).toString()
                    .contains(needle))
                return true;
    }
    return false;
}

QVariantMap textDraft(const QString &text)
{
    QVariantMap draft;
    draft.insert(QStringLiteral("text"), text);
    return draft;
}
}

class DraftStoreTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_configHome;

    static bool login(MockMatrixClient &client)
    {
        QSignalSpy spy(&client, &MatrixClient::loginSucceeded);
        client.login(QStringLiteral("https://mock.local"),
                     QStringLiteral("alice"), QStringLiteral("x"));
        if (!spy.wait(kSignalTimeoutMs))
            return false;
        client.startSync();
        return true;
    }

    static void activateAccount(SettingsManager &settings,
                                const QString &userId)
    {
        settings.saveSession(QStringLiteral("https://mock.local"), userId,
                             QStringLiteral("DEVICE"),
                             QStringLiteral("token-fixture"));
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("draft-store-test"));
    }

    void init()
    {
        QSettings settings;
        settings.clear();
        settings.sync();
    }

    void imageMetadataModeDefaultsRoundTripsAndNeverReadsAsKeep()
    {
        SettingsManager settings;
        QCOMPARE(settings.imageMetadataMode(), QStringLiteral("location"));
        QSignalSpy changed(&settings, &SettingsManager::imageMetadataModeChanged);
        settings.setImageMetadataMode(QStringLiteral("all"));
        QCOMPARE(settings.imageMetadataMode(), QStringLiteral("all"));
        settings.setImageMetadataMode(QStringLiteral("keep"));
        QCOMPARE(settings.imageMetadataMode(), QStringLiteral("keep"));
        QVERIFY(changed.count() >= 2);
        settings.setImageMetadataMode(QStringLiteral("something-newer"));
        QCOMPARE(settings.imageMetadataMode(), QStringLiteral("location"));
        {
            QSettings raw;
            raw.setValue(QStringLiteral("composer/imageMetadataMode"),
                         QStringLiteral("garbage"));
            raw.sync();
        }
        QCOMPARE(settings.imageMetadataMode(), QStringLiteral("location"));
    }

    void textAsCaptionIsOnUnlessTheUserTurnedItOff()
    {
        {
            SettingsManager settings;
            QVERIFY(settings.sendTextAsCaption());
            settings.setSendTextAsCaption(false);
            QVERIFY(!settings.sendTextAsCaption());
        }
        SettingsManager reopened;
        QVERIFY(!reopened.sendTextAsCaption());
        {
            QSettings raw;
            raw.remove(QStringLiteral("composer/textAsCaption"));
            raw.sync();
        }
        QVERIFY(reopened.sendTextAsCaption());
    }

    void settingsRoundTripRequiresAnActiveAccount()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        settings.setRoomDraft(kPlainRoom, textDraft(QStringLiteral("lost")));
        QVERIFY(settings.roomDraft(kPlainRoom).isEmpty());

        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        settings.setRoomDraft(kPlainRoom, textDraft(QStringLiteral("kept")));
        QCOMPARE(settings.roomDraft(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("kept"));
        settings.setRoomDraft(kPlainRoom, {});
        QVERIFY(settings.roomDraft(kPlainRoom).isEmpty());
    }

    void encryptedAndUnknownRoomsNeverPersist()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));

        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        store.save(kPlainRoom, kPlainRoom, textDraft(QStringLiteral("plain")));
        store.clearMemoryDrafts();
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("plain"));

        store.save(kEncryptedRoom, kEncryptedRoom,
                   textDraft(QStringLiteral("secret sentence")));
        QCOMPARE(store.load(kEncryptedRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("secret sentence"));
        QVERIFY(settings.roomDraft(kEncryptedRoom).isEmpty());
        store.clearMemoryDrafts();
        QVERIFY(store.load(kEncryptedRoom).isEmpty());

        const QString unknown = QStringLiteral("!nowhere:mock.local");
        store.save(unknown, unknown, textDraft(QStringLiteral("limbo")));
        QVERIFY(settings.roomDraft(unknown).isEmpty());
        store.clearMemoryDrafts();
        QVERIFY(store.load(unknown).isEmpty());

        const QString fresh = QStringLiteral("!fresh:mock.local");
        QSignalSpy joined(&client, &MatrixClient::roomJoinFinished);
        client.joinRoomByIdOrAlias(fresh, {});
        QTRY_VERIFY(joined.count() >= 1);
        QVERIFY(!client.roomInfo(fresh).id.isEmpty());
        store.save(fresh, fresh, textDraft(QStringLiteral("first words")));
        QVERIFY(settings.roomDraft(fresh).isEmpty());
        QCOMPARE(store.load(fresh)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("first words"));
        store.clearMemoryDrafts();
        QVERIFY(store.load(fresh).isEmpty());
    }

    void composerSavesAndRestoresAcrossRoomSwitches()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("half-written thought"));
        composer.setRoomId(kEncryptedRoom);
        QVERIFY(composer.text().isEmpty());
        composer.setText(QStringLiteral("encrypted-room words"));
        composer.setRoomId(kPlainRoom);
        QCOMPARE(composer.text(), QStringLiteral("half-written thought"));
        composer.setRoomId(QString());
        composer.setRoomId(kPlainRoom);
        QCOMPARE(composer.text(), QStringLiteral("half-written thought"));
        composer.setRoomId(kEncryptedRoom);
        QCOMPARE(composer.text(), QStringLiteral("encrypted-room words"));
    }

    void sendAndExplicitClearRetireTheDraftEvenAgainstTheTimer()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("about to send"));
        composer.send();
        QVERIFY(composer.text().isEmpty());
        QTest::qWait(1300);
        composer.setRoomId(QString());
        composer.setRoomId(kPlainRoom);
        QVERIFY(composer.text().isEmpty());

        composer.setText(QStringLiteral("typed then cleared"));
        composer.clear();
        QTest::qWait(1300);
        composer.setRoomId(QString());
        composer.setRoomId(kPlainRoom);
        QVERIFY(composer.text().isEmpty());
    }

    void staleTimerCannotWriteAcrossRooms()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("room A text"));
        composer.setRoomId(kEncryptedRoom);
        QTest::qWait(1300);
        QVERIFY(store.load(kEncryptedRoom).isEmpty());
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("room A text"));
    }

    void replyTargetRestoresAndEditModeNeverSaves()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.beginReply(QStringLiteral("$target"),
                            QStringLiteral("Bob"),
                            QStringLiteral("the original"),
                            QStringLiteral("$target"));
        composer.setText(QStringLiteral("replying to that"));
        composer.setRoomId(QString());
        composer.setRoomId(kPlainRoom);
        QCOMPARE(composer.text(), QStringLiteral("replying to that"));
        QCOMPARE(composer.replyingToEventId(), QStringLiteral("$target"));
        QCOMPARE(composer.replyingToSender(), QStringLiteral("Bob"));
        QCOMPARE(composer.replyingToMediaKey(), QStringLiteral("$target"));

        composer.beginEdit(QStringLiteral("$edited"),
                           QStringLiteral("old message body"));
        composer.setRoomId(QString());
        composer.setRoomId(kPlainRoom);
        QVERIFY(composer.text() != QStringLiteral("old message body"));
    }

    void aDraftThatBecomesEncryptedTakesItsHistoryOffDisk()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        ToggleEncryptionClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("plain current"));
        QTRY_COMPARE(settings.roomDraft(kPlainRoom)
                         .value(QStringLiteral("text")).toString(),
                     QStringLiteral("plain current"));
        composer.setText(QStringLiteral("plain revised"));
        QTRY_COMPARE(settings.roomDraft(kPlainRoom)
                         .value(QStringLiteral("text")).toString(),
                     QStringLiteral("plain revised"));
        QVERIFY(store.versions(kPlainRoom).size() >= 1);
        QVERIFY(settingsContainText(settings, QStringLiteral("plain current")));

        client.plainEncrypted = true;
        composer.setText(QStringLiteral("secret current"));
        QTRY_COMPARE(store.load(kPlainRoom)
                         .value(QStringLiteral("text")).toString(),
                     QStringLiteral("secret current"));
        QVERIFY(settings.roomDraft(kPlainRoom).isEmpty());
        QVERIFY(!settingsContainText(settings, QStringLiteral("plain current")));
        QVERIFY(!settingsContainText(settings, QStringLiteral("plain revised")));
        QVERIFY(!settingsContainText(settings, QStringLiteral("secret current")));
        QVERIFY(store.versions(kPlainRoom).isEmpty());

        DraftStore reopened;
        reopened.setSettings(&settings);
        reopened.setClient(&client);
        QVERIFY(reopened.load(kPlainRoom).isEmpty());
        QVERIFY(reopened.versions(kPlainRoom).isEmpty());
        QVERIFY(!settingsContainText(settings, QStringLiteral("plain current")));
        QVERIFY(!settingsContainText(settings, QStringLiteral("plain revised")));
        QVERIFY(!settingsContainText(settings, QStringLiteral("secret current")));
    }

    void legacyDraftsResolveByRouteAndWithholdEncryptedText()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        ToggleEncryptionClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        settings.setRoomDraft(kPlainRoom,
                              { { QStringLiteral("text"),
                                  QStringLiteral("legacy room") } });
        const QString root = QStringLiteral("$thread-root");
        const QString threadKey =
            MatrixClient::threadTimelineId(kPlainRoom, root);
        Q_EMIT client.threadListUpdated(
            kPlainRoom,
            { QVariantMap{ { QStringLiteral("rootEventId"), root } } },
            true, false);
        settings.setRoomDraft(threadKey,
                              { { QStringLiteral("text"),
                                  QStringLiteral("legacy thread") } });

        const QVariantList shelf = store.shelf();
        bool roomSeen = false;
        bool threadSeen = false;
        for (const QVariant &value : shelf) {
            const QVariantMap row = value.toMap();
            if (row.value(QStringLiteral("draftKey")).toString() == kPlainRoom) {
                roomSeen = true;
                QCOMPARE(row.value(QStringLiteral("roomId")).toString(),
                         kPlainRoom);
            }
            if (row.value(QStringLiteral("draftKey")).toString() == threadKey) {
                threadSeen = true;
                QCOMPARE(row.value(QStringLiteral("threadRootId")).toString(),
                         root);
            }
        }
        QVERIFY(roomSeen);
        QVERIFY(threadSeen);
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text")).toString(),
                 QStringLiteral("legacy room"));
        QCOMPARE(store.load(threadKey)
                     .value(QStringLiteral("text")).toString(),
                 QStringLiteral("legacy thread"));

        const QString encryptedThreadKey =
            MatrixClient::threadTimelineId(kEncryptedRoom, root);
        settings.setRoomDraft(encryptedThreadKey,
                              { { QStringLiteral("text"),
                                  QStringLiteral("legacy thread secret") } });
        QSignalSpy changed(&store, &DraftStore::changed);
        Q_EMIT client.threadListUpdated(
            kEncryptedRoom,
            { QVariantMap{ { QStringLiteral("rootEventId"), root } } },
            true, false);
        QVERIFY(!changed.isEmpty());
        QVERIFY(settings.roomDraft(encryptedThreadKey).isEmpty());

        settings.setRoomDraft(kEncryptedRoom,
                              { { QStringLiteral("text"),
                                  QStringLiteral("legacy secret") } });
        QVERIFY(store.load(kEncryptedRoom).isEmpty());
        QVERIFY(settings.roomDraft(kEncryptedRoom).isEmpty());
        QVERIFY(!settingsContainText(settings, QStringLiteral("legacy secret")));
        for (const QVariant &value : store.shelf())
            QVERIFY(value.toMap().value(QStringLiteral("draftKey")).toString()
                    != kEncryptedRoom);
    }

    void aKnownEncryptionTransitionPurgesPersistedDraftsWithoutAnEdit()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        ToggleEncryptionClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("persisted current"));
        QTRY_COMPARE(settings.roomDraft(kPlainRoom)
                         .value(QStringLiteral("text")).toString(),
                     QStringLiteral("persisted current"));
        composer.setText(QStringLiteral("persisted revised"));
        QTRY_COMPARE(settings.roomDraft(kPlainRoom)
                         .value(QStringLiteral("text")).toString(),
                     QStringLiteral("persisted revised"));
        QVERIFY(store.versions(kPlainRoom).size() >= 1);

        client.setPlainEncrypted(true);
        QTRY_VERIFY(settings.roomDraft(kPlainRoom).isEmpty());
        QVERIFY(!settingsContainText(settings,
                                     QStringLiteral("persisted current")));
        QVERIFY(!settingsContainText(settings,
                                     QStringLiteral("persisted revised")));
        QVERIFY(store.shelf().isEmpty());
        QVERIFY(store.versions(kPlainRoom).isEmpty());
        QVERIFY(store.load(kPlainRoom).isEmpty());

        DraftStore reopened;
        reopened.setSettings(&settings);
        reopened.setClient(&client);
        QVERIFY(reopened.shelf().isEmpty());
        QVERIFY(reopened.versions(kPlainRoom).isEmpty());
        QVERIFY(reopened.load(kPlainRoom).isEmpty());
    }

    void aThreadReplyRestoresItsExplicitThreadRoute()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.beginReply(QStringLiteral("$in-thread"),
                            QStringLiteral("Bob"),
                            QStringLiteral("the original"),
                            QString(),
                            QStringLiteral("$thread-root"));
        composer.setText(QStringLiteral("thread reply draft"));
        composer.setRoomId(QString());
        composer.setRoomId(kPlainRoom);
        QCOMPARE(composer.replyingToEventId(),
                 QStringLiteral("$in-thread"));
        QCOMPARE(composer.sendThreadRootId(),
                 QStringLiteral("$thread-root"));
    }

    void replacingADraftKeepsBoundedRestorableVersions()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        store.save(kPlainRoom, kPlainRoom,
                   textDraft(QStringLiteral("one")));
        store.save(kPlainRoom, kPlainRoom,
                   textDraft(QStringLiteral("two")));
        store.save(kPlainRoom, kPlainRoom,
                   textDraft(QStringLiteral("three")));
        const QVariantList versions = store.versions(kPlainRoom);
        QCOMPARE(versions.size(), 2);
        QCOMPARE(versions.at(0).toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("two"));
        QVERIFY(store.restoreVersion(kPlainRoom, 0));
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("two"));
        QCOMPARE(store.versions(kPlainRoom)
                     .at(0).toMap().value(QStringLiteral("text")).toString(),
                 QStringLiteral("three"));

        for (int i = 0; i < DraftStore::kMaxVersions + 4; ++i)
            store.save(kPlainRoom, kPlainRoom,
                       textDraft(QStringLiteral("draft %1").arg(i)));
        QCOMPARE(store.versions(kPlainRoom).size(), DraftStore::kMaxVersions);
    }

    void theShelfListsRoomAndThreadDraftsMostRecentFirst()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        store.save(kPlainRoom, kPlainRoom,
                   textDraft(QStringLiteral("room draft")));
        QTest::qWait(5);
        const QString threadKey = MatrixClient::threadTimelineId(
            kPlainRoom, QStringLiteral("$root"));
        store.save(threadKey, kPlainRoom,
                   textDraft(QStringLiteral("thread draft")));
        const QVariantList shelf = store.shelf();
        QCOMPARE(shelf.size(), 2);
        QCOMPARE(shelf.at(0).toMap().value(QStringLiteral("draftKey")).toString(),
                 threadKey);
        QCOMPARE(shelf.at(1).toMap().value(QStringLiteral("draftKey")).toString(),
                 kPlainRoom);
        QVERIFY(shelf.at(0).toMap().value(QStringLiteral("updatedAt")).toLongLong()
                > 0);

        settings.clearSessionForAccount(QStringLiteral("@alice:mock.local"));
        store.clearMemoryDrafts();
        QVERIFY(store.shelf().isEmpty());
        QVERIFY(store.versions(kPlainRoom).isEmpty());
    }

    void anEncryptedDraftsHistoryStaysInMemory()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        store.save(kEncryptedRoom, kEncryptedRoom,
                   textDraft(QStringLiteral("first secret")));
        store.save(kEncryptedRoom, kEncryptedRoom,
                   textDraft(QStringLiteral("second secret")));
        QCOMPARE(store.versions(kEncryptedRoom).size(), 1);
        store.clearMemoryDrafts();
        QVERIFY(store.versions(kEncryptedRoom).isEmpty());
        QVERIFY(store.load(kEncryptedRoom).isEmpty());
        QVERIFY(!settings.roomDrafts().contains(QVariantMap{
            { QStringLiteral("text"), QStringLiteral("second secret") } }));
    }

    void insertingAMentionRestartsTheIdleDraftSave()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("hi @bo"));
        QTRY_COMPARE_WITH_TIMEOUT(store.load(kPlainRoom)
                                      .value(QStringLiteral("text"))
                                      .toString(),
                                  QStringLiteral("hi @bo"), 3000);
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("mentions"))
                     .toList()
                     .size(),
                 0);
        composer.insertMention(QStringLiteral("@bob:mock.local"),
                               QStringLiteral("Bob"), 3, 6);
        QTRY_COMPARE_WITH_TIMEOUT(store.load(kPlainRoom)
                                      .value(QStringLiteral("mentions"))
                                      .toList()
                                      .size(),
                                  1, 3000);
    }

    void mentionRefsRestoreFailClosed()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        QVariantMap draft;
        draft.insert(QStringLiteral("text"),
                     QStringLiteral("hi @Bob and @Eve"));
        QVariantList refs;
        refs.append(QVariantMap{
            { QStringLiteral("userId"), QStringLiteral("@bob:mock.local") },
            { QStringLiteral("displayText"), QStringLiteral("@Bob") },
            { QStringLiteral("start"), 3 },
            { QStringLiteral("length"), 4 },
        });
        refs.append(QVariantMap{
            { QStringLiteral("userId"), QStringLiteral("@eve:mock.local") },
            { QStringLiteral("displayText"), QStringLiteral("@Someone") },
            { QStringLiteral("start"), 12 },
            { QStringLiteral("length"), 4 },
        });
        draft.insert(QStringLiteral("mentions"), refs);
        store.save(kPlainRoom, kPlainRoom, draft);

        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);
        composer.setRoomId(kPlainRoom);
        QCOMPARE(composer.text(), QStringLiteral("hi @Bob and @Eve"));
        QCOMPARE(composer.mentionRanges().size(), 1);
    }

    void threadDraftsAreScopedPerThreadAndRetiredOnSend()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        ThreadController thread;
        thread.setClient(&client);
        thread.setDraftStore(&store);

        thread.openThread(kPlainRoom, QStringLiteral("$root1"));
        thread.setText(QStringLiteral("thread one draft"));
        thread.openThread(kPlainRoom, QStringLiteral("$root2"));
        QVERIFY(thread.text().isEmpty());
        thread.setText(QStringLiteral("thread two draft"));
        thread.openThread(kPlainRoom, QStringLiteral("$root1"));
        QCOMPARE(thread.text(), QStringLiteral("thread one draft"));
        thread.close();
        thread.openThread(kPlainRoom, QStringLiteral("$root1"));
        QCOMPARE(thread.text(), QStringLiteral("thread one draft"));
        thread.sendText(thread.text());
        QVERIFY(thread.text().isEmpty());
        thread.close();
        thread.openThread(kPlainRoom, QStringLiteral("$root1"));
        QVERIFY(thread.text().isEmpty());
    }

    void inlineThreadTargetsKeepPerConversationDrafts()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("room text"));
        composer.beginReply(QStringLiteral("$target"),
                            QStringLiteral("Bob"),
                            QStringLiteral("the original"),
                            QStringLiteral("$target"));

        composer.setThreadTargetRootId(QStringLiteral("$rootA"));
        QVERIFY2(composer.text().isEmpty(),
                 "the room draft followed the composer into thread A");
        QVERIFY2(composer.replyingToEventId().isEmpty(),
                 "the room's reply chip followed the composer into thread A");
        QCOMPARE(composer.draftKey(),
                 MatrixClient::threadTimelineId(kPlainRoom,
                                                QStringLiteral("$rootA")));
        composer.setText(QStringLiteral("thread A text"));

        composer.setThreadTargetRootId(QStringLiteral("$rootB"));
        QVERIFY2(composer.text().isEmpty(),
                 "thread A's draft appeared in thread B");
        composer.setText(QStringLiteral("thread B text"));

        composer.setThreadTargetRootId(QStringLiteral("$rootA"));
        QCOMPARE(composer.text(), QStringLiteral("thread A text"));

        composer.setThreadTargetRootId(QString());
        QCOMPARE(composer.text(), QStringLiteral("room text"));
        QCOMPARE(composer.replyingToEventId(), QStringLiteral("$target"));

        composer.setThreadTargetRootId(QStringLiteral("$rootB"));
        composer.setRoomId(kEncryptedRoom);
        QVERIFY(composer.threadTargetRootId().isEmpty());
        composer.setRoomId(kPlainRoom);
        QCOMPARE(composer.text(), QStringLiteral("room text"));

        ThreadController thread;
        thread.setClient(&client);
        thread.setDraftStore(&store);
        thread.openThread(kPlainRoom, QStringLiteral("$rootB"));
        QCOMPARE(thread.text(), QStringLiteral("thread B text"));
    }

    void leavingEditModeRestoresThePreEditDraft()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);
        MessageComposer composer;
        composer.setClient(&client);
        composer.setDraftStore(&store);

        composer.setRoomId(kPlainRoom);
        composer.setText(QStringLiteral("half-written reply"));
        composer.beginEdit(QStringLiteral("$edited"),
                           QStringLiteral("old message body"));
        QCOMPARE(composer.text(), QStringLiteral("old message body"));
        composer.cancelReplyOrEdit();
        QCOMPARE(composer.text(), QStringLiteral("half-written reply"));

        composer.beginEdit(QStringLiteral("$edited"),
                           QStringLiteral("old message body"));
        composer.setText(QStringLiteral("new message body"));
        composer.send();
        QVERIFY(!composer.isEditing());
        QCOMPARE(composer.text(), QStringLiteral("half-written reply"));
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("half-written reply"));
    }

    void accountsAreIsolated()
    {
        DraftFakeSecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        activateAccount(settings, QStringLiteral("@alice:mock.local"));
        MockMatrixClient client;
        QVERIFY(login(client));
        DraftStore store;
        store.setSettings(&settings);
        store.setClient(&client);

        store.save(kPlainRoom, kPlainRoom,
                   textDraft(QStringLiteral("alice draft")));
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("alice draft"));

        activateAccount(settings, QStringLiteral("@second:mock.local"));
        store.clearMemoryDrafts();
        QVERIFY(store.load(kPlainRoom).isEmpty());
        store.save(kPlainRoom, kPlainRoom,
                   textDraft(QStringLiteral("second draft")));
        settings.setActiveAccountUserId(QStringLiteral("@alice:mock.local"));
        QCOMPARE(store.load(kPlainRoom)
                     .value(QStringLiteral("text"))
                     .toString(),
                 QStringLiteral("alice draft"));
    }
};

QTEST_MAIN(DraftStoreTest)
#include "DraftStoreTest.moc"
