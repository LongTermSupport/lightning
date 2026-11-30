#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickItem>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest/QtTest>

#include <memory>

#if __has_include("backup/RecoveryBundleExportController.h")
#include "app/LogExport.h"
#include "app/RoomKeyExportController.h"
#include "backup/BackupManifest.h"
#include "backup/RecoveryBundleExportController.h"
#include "matrix/MockMatrixClient.h"
#define HAVE_RECOVERY_BUNDLE_EXPORT 1

class FakeExportClient : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    bool supportsRoomKeyExport() const override { return true; }

    quint64 exportSelectedRoomKeys(const QString &path, const QString &passphrase,
                                   const QStringList &rooms) override
    {
        Q_UNUSED(passphrase)
        ++selectedCalls;
        selectedRooms = rooms;
        return scheduleWrite(path);
    }
    quint64 exportRoomKeys(const QString &path, const QString &passphrase) override
    {
        Q_UNUSED(passphrase)
        ++allCalls;
        return scheduleWrite(path);
    }

    int selectedCalls = 0;
    int allCalls = 0;
    QStringList selectedRooms;
    quint64 counter = 700;

private:
    quint64 scheduleWrite(const QString &path)
    {
        const quint64 op = ++counter;
        QTimer::singleShot(0, this, [this, path, op] {
            QFile file(path);
            if (file.open(QIODevice::WriteOnly)) {
                file.write(QByteArrayLiteral("encrypted-room-key-export"));
                file.close();
            }
            Q_EMIT roomKeyExportFinished(op, true, 3, QString());
        });
        return op;
    }
};
#endif

namespace {

QObject *findNamed(QQuickItem *item, const QString &name)
{
    if (!item)
        return nullptr;
    if (item->objectName() == name)
        return item;
    for (QQuickItem *child : item->childItems()) {
        if (QObject *hit = findNamed(child, name))
            return hit;
    }
    return nullptr;
}

QObject *findIn(QObject *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    if (auto *item = qobject_cast<QQuickItem *>(root)) {
        if (QObject *hit = findNamed(item, name))
            return hit;
    }
    const QVariant content = root->property("contentItem");
    if (content.canConvert<QObject *>()) {
        if (QObject *hit = findIn(content.value<QObject *>(), name))
            return hit;
    }
    return root->findChild<QObject *>(name);
}

QString accessibleName(QObject *object)
{
    if (!object)
        return {};
    return QQmlProperty(object, QStringLiteral("Accessible.name"),
                        qmlContext(object)).read().toString();
}

QObject *createFake(QQmlEngine *engine, const QByteArray &source)
{
    QQmlComponent component(engine);
    component.setData(source, QUrl(QStringLiteral("file:///fake.qml")));
    if (component.isError()) {
        qWarning() << component.errors();
        return nullptr;
    }
    QObject *object = component.create();
    if (object)
        object->setParent(engine);
    return object;
}

const char *kExportFake = R"(
import QtQml
QtObject {
    property bool available: true
    property bool busy: false
    property int collected: 0
    property string state: "idle"
    property string message: ""
    property bool resultOk: false
    property string resultMessage: ""
    property int minimumLength: 8
    property int requiredStrength: 3
    property int starts: 0
    property int lastRoomCount: 0
    property string lastScope: ""
    property string lastPassphrase: ""
    property bool replacedExisting: false
    function strength(text) {
        return text.length >= 16 ? 4 : text.length >= 12 ? 3 : 1
    }
    function localProblem(pass, confirmation) {
        if (pass.length === 0) return "empty"
        if (pass !== confirmation) return "mismatch"
        if (pass.length < 12) return "too_short"
        return ""
    }
    function targetExists(url) { return false }
    function suggestedFileName() { return "lightning-recovery.zip" }
    function start(target, pass, confirmation, scope, roomIds, settings, overwrite) {
        ++starts
        lastScope = scope
        lastRoomCount = roomIds.length
        lastPassphrase = pass
        replacedExisting = overwrite
        return true
    }
    function cancel() {}
    function clear() { state = "idle"; message = ""; resultMessage = ""; resultOk = false }
}
)";

const char *kRestoreFake = R"(
import QtQml
QtObject {
    property bool previewReady: false
    property bool busy: false
    property string state: "idle"
    property string message: ""
    property string keyState: "none"
    property string keyMessage: ""
    property string settingsState: "none"
    property string settingsMessage: ""
    property string bundleCreatedAt: "2026-11-30T10:00:00.000Z"
    property string bundleAppVersion: "0.11.0"
    property string bundleScope: "selected_rooms"
    property int bundleSelectedRoomCount: 2
    property bool bundleHasSettings: true
    property var settingChanges: [ { name: "textScale" } ]
    property int keyImported: 0
    property int keyTotal: 0
    property int confirms: 0
    property bool lastKeys: true
    property bool lastSettings: true
    property string lastPassphrase: ""
    function preview(url) { previewReady = true; return true }
    function confirm(pass, keys, settings) {
        ++confirms
        lastPassphrase = pass
        lastKeys = keys
        lastSettings = settings
        return true
    }
    function cancel() {}
    function clear() { previewReady = false; state = "idle"; message = "" }
}
)";

class LoadedDialog
{
public:
    explicit LoadedDialog(QQmlApplicationEngine *engine)
    {
        QSignalSpy created(engine, &QQmlApplicationEngine::objectCreated);
        engine->loadFromModule(QStringLiteral("MatrixClient"),
                               QStringLiteral("RecoveryBundleDialog"));
        if (created.isEmpty())
            created.wait(8000);
        m_root = engine->rootObjects().value(0);
    }
    QObject *root() const { return m_root; }
    QObject *find(const QString &name) const { return findIn(m_root, name); }

private:
    QObject *m_root = nullptr;
};

}

class RecoveryBundleQmlTest : public QObject
{
    Q_OBJECT

private:
    QVariantList sampleRooms() const
    {
        return {
            QVariantMap{ { QStringLiteral("roomId"), QStringLiteral("!a:example.org") },
                         { QStringLiteral("name"), QStringLiteral("Alpha") } },
            QVariantMap{ { QStringLiteral("roomId"), QStringLiteral("!b:example.org") },
                         { QStringLiteral("name"), QStringLiteral("Beta") } },
        };
    }

private Q_SLOTS:
    void initTestCase()
    {
        QCoreApplication::setApplicationVersion(QStringLiteral("0.11.0-test"));
    }

    void settingsSectionOffersRecoveryBundleWithHonestScope()
    {
        QQmlApplicationEngine engine;
        QSignalSpy created(&engine, &QQmlApplicationEngine::objectCreated);
        engine.loadFromModule(QStringLiteral("MatrixClient"),
                              QStringLiteral("SettingsBackupSection"));
        if (created.isEmpty())
            QVERIFY(created.wait(8000));
        QObject *root = engine.rootObjects().value(0);
        QVERIFY(root);

        QVERIFY2(findIn(root, QStringLiteral("recoveryBundleCard")),
                 "SettingsBackupSection has no recovery-bundle card");
        QObject *hint = findIn(root, QStringLiteral("recoveryBundleHint"));
        QVERIFY(hint);
        const QString copy = hint->property("text").toString();
        QVERIFY2(copy.contains(QStringLiteral("not a full offline archive")),
                 qPrintable(copy));
        QVERIFY2(copy.contains(QStringLiteral("message history")), qPrintable(copy));
        QVERIFY2(copy.contains(QStringLiteral("media")), qPrintable(copy));
        QVERIFY2(copy.contains(QStringLiteral("homeserver")), qPrintable(copy));
        QVERIFY2(copy.contains(QStringLiteral("Only the room keys are encrypted")),
                 qPrintable(copy));
        QVERIFY2(copy.contains(QStringLiteral("readable without the passphrase")),
                 qPrintable(copy));

        QObject *backup = findIn(root, QStringLiteral("recoveryBundleBackupButton"));
        QObject *restore = findIn(root, QStringLiteral("recoveryBundleRestoreButton"));
        QVERIFY(backup);
        QVERIFY(restore);
        QVERIFY(backup->property("text").toString().contains(
            QStringLiteral("Back up this account")));
        QVERIFY(restore->property("text").toString().contains(
            QStringLiteral("Restore recovery bundle")));
    }

    void emptySelectedScopeCannotStartAnExport()
    {
        QQmlApplicationEngine engine;
        LoadedDialog dialog(&engine);
        QVERIFY2(dialog.root(), "RecoveryBundleDialog did not load");
        QObject *bundle = createFake(&engine, QByteArray(kExportFake));
        QVERIFY(bundle);
        QVERIFY(dialog.root()->setProperty("bundle", QVariant::fromValue(bundle)));

        QObject *all = dialog.find(QStringLiteral("recoveryBundleAllRoomsButton"));
        QObject *selected =
            dialog.find(QStringLiteral("recoveryBundleSelectedRoomsButton"));
        QVERIFY(all);
        QVERIFY(selected);
        QVERIFY(dialog.root()->setProperty("allRooms", false));

        QObject *error = dialog.find(QStringLiteral("recoveryBundleEmptyScopeError"));
        QVERIFY(error);
        qInfo() << "empty-scope" << dialog.root()->property("allRooms").toBool()
                << dialog.root()->property("selectedEmpty").toBool()
                << error->objectName() << error->property("visible").toBool();
        QTRY_VERIFY(error->property("visible").toBool());
        QVERIFY(error->property("text").toString().contains(
            QStringLiteral("does not export everything")));
        QVERIFY(!accessibleName(error).isEmpty());

        QObject *create = dialog.find(QStringLiteral("recoveryBundleCreateButton"));
        QVERIFY(create);
        QVERIFY(!create->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog.root(), "startExport"));
        QCOMPARE(bundle->property("starts").toInt(), 0);
    }

    void exportNeedsPreviewAndClearsThePassphrase()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QQmlApplicationEngine engine;
        LoadedDialog dialog(&engine);
        QVERIFY(dialog.root());
        QObject *bundle = createFake(&engine, QByteArray(kExportFake));
        QVERIFY(bundle);
        dialog.root()->setProperty("bundle", QVariant::fromValue(bundle));
        dialog.root()->setProperty("rooms", sampleRooms());
        dialog.root()->setProperty(
            "target", QUrl::fromLocalFile(dir.filePath(QStringLiteral("out.zip"))));

        QObject *pass = dialog.find(QStringLiteral("recoveryBundlePassphraseField"));
        QObject *confirm = dialog.find(QStringLiteral("recoveryBundleConfirmField"));
        QObject *create = dialog.find(QStringLiteral("recoveryBundleCreateButton"));
        QVERIFY(pass);
        QVERIFY(confirm);
        QVERIFY(create);
        const QString secret = QStringLiteral("correct horse battery staple");
        pass->setProperty("text", secret);
        confirm->setProperty("text", secret);

        QVERIFY2(!create->property("enabled").toBool(),
                 "the bundle can be created without previewing it");
        QVERIFY(QMetaObject::invokeMethod(dialog.root(), "showPreview"));
        QVERIFY(create->property("enabled").toBool());
        QVERIFY(QMetaObject::invokeMethod(dialog.root(), "startExport"));

        QCOMPARE(bundle->property("starts").toInt(), 1);
        QCOMPARE(bundle->property("lastScope").toString(), QStringLiteral("all"));
        QCOMPARE(bundle->property("lastPassphrase").toString(), secret);
        QVERIFY(pass->property("text").toString().isEmpty());
        QVERIFY(confirm->property("text").toString().isEmpty());
    }

    void restoreRequiresPreviewAndReportsKeysAndSettingsSeparately()
    {
        QQmlApplicationEngine engine;
        LoadedDialog dialog(&engine);
        QVERIFY(dialog.root());
        QObject *restore = createFake(&engine, QByteArray(kRestoreFake));
        QVERIFY(restore);
        dialog.root()->setProperty("restore", QVariant::fromValue(restore));
        dialog.root()->setProperty("mode", QStringLiteral("restore"));

        QObject *previewPanel = dialog.find(QStringLiteral("recoveryBundleRestorePreview"));
        QVERIFY(previewPanel);
        qInfo() << "restore-panel" << dialog.root()->property("mode").toString()
                << dialog.root()->property("restorePreviewReady").toBool()
                << previewPanel->objectName()
                << previewPanel->property("visible").toBool();
        QVERIFY(dialog.root()->setProperty(
            "restorePath",
            QUrl::fromLocalFile(QStringLiteral("/tmp/bundle.zip"))));
        qInfo() << "after-preview" << dialog.root()->property("restorePreviewReady").toBool()
                << restore->property("previewReady").toBool()
                << previewPanel->property("visible").toBool();
        QTRY_VERIFY(previewPanel->property("visible").toBool());

        QObject *meta = dialog.find(QStringLiteral("recoveryBundleRestoreMeta"));
        QVERIFY(meta);
        QVERIFY(meta->property("text").toString().contains(QStringLiteral("selected room")));

        restore->setProperty("keyState", QStringLiteral("success"));
        restore->setProperty("keyMessage",
                             QStringLiteral("Imported 12 room keys."));
        restore->setProperty("settingsState", QStringLiteral("failed"));
        restore->setProperty("settingsMessage",
                             QStringLiteral("Could not apply text scale."));
        restore->setProperty("state", QStringLiteral("partial"));
        restore->setProperty("message",
                             QStringLiteral("Room keys were imported, but the "
                                            "portable settings could not be fully restored."));

        QObject *keyResult = dialog.find(QStringLiteral("recoveryBundleKeyResult"));
        QObject *settingsResult =
            dialog.find(QStringLiteral("recoveryBundleSettingsResult"));
        QObject *overall = dialog.find(QStringLiteral("recoveryBundleOverallResult"));
        QVERIFY(keyResult);
        QVERIFY(settingsResult);
        QVERIFY(overall);
        QVERIFY(keyResult->property("text").toString().contains(
            QStringLiteral("room keys")));
        QVERIFY(settingsResult->property("text").toString().contains(
            QStringLiteral("settings")));
        QVERIFY(overall->property("text").toString().contains(
            QStringLiteral("could not be fully restored")));
        QCOMPARE(accessibleName(keyResult),
                 keyResult->property("text").toString());
        QCOMPARE(accessibleName(settingsResult),
                 settingsResult->property("text").toString());
        QCOMPARE(accessibleName(overall),
                 overall->property("text").toString());
    }

    void restoreConfirmsTheChosenOperationsAndClearsThePassphrase()
    {
        QQmlApplicationEngine engine;
        LoadedDialog dialog(&engine);
        QVERIFY(dialog.root());
        QObject *restore = createFake(&engine, QByteArray(kRestoreFake));
        QVERIFY(restore);
        dialog.root()->setProperty("restore", QVariant::fromValue(restore));
        dialog.root()->setProperty("mode", QStringLiteral("restore"));
        QVERIFY(dialog.root()->setProperty(
            "restorePath",
            QUrl::fromLocalFile(QStringLiteral("/tmp/bundle.zip"))));

        QObject *pass = dialog.find(QStringLiteral("recoveryBundleRestorePassphrase"));
        QVERIFY(pass);
        pass->setProperty("text", QStringLiteral("secret passphrase"));
        QVERIFY(QMetaObject::invokeMethod(dialog.root(), "startRestore"));
        QCOMPARE(restore->property("confirms").toInt(), 1);
        QVERIFY(restore->property("lastKeys").toBool());
        QVERIFY(restore->property("lastSettings").toBool());
        QVERIFY(pass->property("text").toString().isEmpty());

        dialog.root()->setProperty("restoreRoomKeys", false);
        QVERIFY(QMetaObject::invokeMethod(dialog.root(), "startRestore"));
        QCOMPARE(restore->property("confirms").toInt(), 2);
        QVERIFY(!restore->property("lastKeys").toBool());
    }

    void cancellationCopyIsVisibleAndAccessible()
    {
        QQmlApplicationEngine engine;
        LoadedDialog dialog(&engine);
        QVERIFY(dialog.root());
        QObject *restore = createFake(&engine, QByteArray(kRestoreFake));
        QVERIFY(restore);
        dialog.root()->setProperty("restore", QVariant::fromValue(restore));
        dialog.root()->setProperty("mode", QStringLiteral("restore"));

        restore->setProperty("state", QStringLiteral("canceled"));
        restore->setProperty(
            "message", QStringLiteral("Restoring was canceled. The room-key "
                                      "import may still finish; it will not be "
                                      "retried."));
        QObject *overall = dialog.find(QStringLiteral("recoveryBundleOverallResult"));
        QVERIFY(overall);
        QVERIFY(overall->property("text").toString().contains(
            QStringLiteral("canceled")));
        QCOMPARE(accessibleName(overall),
                 overall->property("text").toString());
    }

#ifdef HAVE_RECOVERY_BUNDLE_EXPORT
    void exportControllerRefusesAnEmptySelectedScope()
    {
        RoomKeyExportController keys;
        FakeExportClient client;
        keys.setClient(&client);
        RecoveryBundleExportController controller;
        controller.setKeyExport(&keys);
        controller.setAccountId(QStringLiteral("@alice:example.org"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QUrl target =
            QUrl::fromLocalFile(dir.filePath(QStringLiteral("bundle.zip")));
        const QString pass = QStringLiteral("correct horse battery staple");
        QVERIFY(!controller.start(target, pass, pass,
                                  QStringLiteral("selected"), {}, false, false));
        QCOMPARE(client.selectedCalls, 0);
        QCOMPARE(controller.state(), QStringLiteral("failed"));
        QVERIFY(controller.resultMessage().contains(
            QStringLiteral("at least one room")));
        QVERIFY(!QFileInfo::exists(target.toLocalFile()));
    }

    void exportControllerWritesAScopedBundle()
    {
        RoomKeyExportController keys;
        FakeExportClient client;
        keys.setClient(&client);
        RecoveryBundleExportController controller;
        controller.setKeyExport(&keys);
        controller.setAccountId(QStringLiteral("@alice:example.org"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QUrl target =
            QUrl::fromLocalFile(dir.filePath(QStringLiteral("bundle.zip")));
        const QString pass = QStringLiteral("correct horse battery staple");
        const QStringList rooms{ QStringLiteral("!a:example.org"),
                                 QStringLiteral("!b:example.org") };
        QVERIFY(controller.start(target, pass, pass,
                                 QStringLiteral("selected"), rooms, false, false));
        QTRY_COMPARE_WITH_TIMEOUT(controller.state(), QStringLiteral("success"),
                                  8000);
        QVERIFY(controller.resultOk());
        QCOMPARE(client.selectedRooms, rooms);

        QFile file(target.toLocalFile());
        QVERIFY(file.open(QIODevice::ReadOnly));
        bool zipOk = false;
        const QList<lightning::logexport::ZipEntry> entries =
            lightning::logexport::readZip(file.readAll(), &zipOk);
        QVERIFY(zipOk);
        QByteArray manifestBytes;
        for (const auto &entry : entries) {
            if (entry.name == QLatin1String(backup::kManifestEntryName))
                manifestBytes = entry.data;
        }
        const backup::ParseResult parsed = backup::parseManifest(manifestBytes);
        QVERIFY(parsed.ok);
        QVERIFY(parsed.manifest.scope == backup::Scope::SelectedRooms);
        QCOMPARE(parsed.manifest.selectedRoomCount, qint64(2));
        QVERIFY(parsed.manifest.omissions.contains(backup::Omission::MessageBodies));
        QVERIFY(parsed.manifest.omissions.contains(backup::Omission::Media));
    }
#endif
};

QTEST_MAIN(RecoveryBundleQmlTest)
#include "RecoveryBundleQmlTest.moc"
