#include <QtTest/QtTest>

#include <memory>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariantMap>

#include "app/AppController.h"
#include "auth/AuthManager.h"
#include "crypto/BackupController.h"
#include "crypto/CryptoBootstrapModel.h"
#include "crypto/CryptoHealthModel.h"
#include "crypto/RecoveryCenterModel.h"
#include "matrix/MockMatrixClient.h"

namespace {

constexpr int kSignalTimeoutMs = 5000;

QVariantMap readySnapshot()
{
    QVariantMap snapshot;
    snapshot.insert(QStringLiteral("device_id"), QStringLiteral("LIGHTDEV1"));
    snapshot.insert(QStringLiteral("device_verified"), true);
    snapshot.insert(QStringLiteral("device_cross_signed"), true);
    snapshot.insert(QStringLiteral("own_identity_available"), true);
    snapshot.insert(QStringLiteral("own_identity_verified"), true);
    snapshot.insert(QStringLiteral("has_master"), true);
    snapshot.insert(QStringLiteral("has_self_signing"), true);
    snapshot.insert(QStringLiteral("has_user_signing"), true);
    snapshot.insert(QStringLiteral("backup_exists_on_server"), true);
    snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("enabled"));
    snapshot.insert(QStringLiteral("recovery_state"), QStringLiteral("enabled"));
    snapshot.insert(QStringLiteral("secret_storage_enabled"), true);
    return snapshot;
}

class FakeBackupClient : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    quint64 backupAction(const QString &action) override
    {
        Q_UNUSED(action);
        ++backupActions;
        lastOp = ++op;
        return lastOp;
    }

    quint64 crossSigningAction(const QString &action, const QString &recoveryKey,
                               bool replaceRecoveryKeyConfirmed) override
    {
        Q_UNUSED(action);
        Q_UNUSED(recoveryKey);
        Q_UNUSED(replaceRecoveryKeyConfirmed);
        ++crossSigningActions;
        lastOp = ++op;
        return lastOp;
    }

    quint64 requestBackupProgress() override
    {
        ++progressRequests;
        lastProgressId = ++op;
        return lastProgressId;
    }

    void acknowledgeInterruptedSetup() override { ++acknowledged; }

    int mutations() const
    {
        return backupActions + crossSigningActions + acknowledged;
    }

    int backupActions = 0;
    int crossSigningActions = 0;
    int progressRequests = 0;
    int acknowledged = 0;
    quint64 op = 0;
    quint64 lastOp = 0;
    quint64 lastProgressId = 0;
};

class FakeApp : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *recoveryCenter READ recoveryCenter CONSTANT)
    Q_PROPERTY(QObject *cryptoHealth READ cryptoHealth CONSTANT)
public:
    explicit FakeApp(RecoveryCenterModel *model, QObject *health,
                     QObject *parent = nullptr)
        : QObject(parent), m_model(model), m_health(health)
    {
    }
    QObject *recoveryCenter() const { return m_model; }
    QObject *cryptoHealth() const { return m_health; }

private:
    RecoveryCenterModel *m_model = nullptr;
    QObject *m_health = nullptr;
};

const char *kSectionScene = R"QML(
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MatrixClient

ApplicationWindow {
    objectName: "recoveryCenterHarnessWindow"
    width: 720
    height: 900
    visible: true
    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        RecoveryCenterSection {
            Layout.fillWidth: true
        }
    }
}
)QML";

const char *kSettingsScene = R"QML(
import QtQuick
import QtQuick.Controls
import MatrixClient

ApplicationWindow {
    objectName: "recoveryCenterSettingsWindow"
    width: 1200
    height: 820
    visible: true
    SettingsScreen {
        anchors.fill: parent
    }
}
)QML";

QQuickItem *findItem(QQuickItem *parent, const QString &name)
{
    if (!parent)
        return nullptr;
    if (parent->objectName() == name)
        return parent;
    const auto children = parent->childItems();
    for (QQuickItem *child : children) {
        if (QQuickItem *hit = findItem(child, name))
            return hit;
    }
    return nullptr;
}

void collectNamed(QQuickItem *parent, const QString &prefix, QList<QQuickItem *> &out)
{
    if (!parent)
        return;
    if (parent->objectName().startsWith(prefix))
        out.append(parent);
    const auto children = parent->childItems();
    for (QQuickItem *child : children)
        collectNamed(child, prefix, out);
}

QList<QQuickItem *> named(QQuickItem *root, const QString &prefix)
{
    QList<QQuickItem *> out;
    collectNamed(root, prefix, out);
    return out;
}

int visibleRows(QQuickItem *section)
{
    int count = 0;
    for (QQuickItem *row : named(section, QStringLiteral("recoveryCenterRow_"))) {
        if (row->isVisible())
            ++count;
    }
    return count;
}

int visibleActionButtons(QQuickItem *section)
{
    int count = 0;
    for (QQuickItem *button :
         named(section, QStringLiteral("recoveryCenterAction_"))) {
        if (button->isVisible())
            ++count;
    }
    return count;
}

struct SectionHarness {
    CryptoHealthModel health;
    CryptoBootstrapModel bootstrap;
    BackupController backup;
    FakeBackupClient client;
    RecoveryCenterModel model;
    FakeApp *fakeApp = nullptr;
    QQmlEngine *engine = nullptr;
    QQmlComponent *component = nullptr;
    QObject *root = nullptr;
    QQuickWindow *window = nullptr;
    QQuickItem *section = nullptr;
    QString loadError;
    int healthRefreshes = 0;

    explicit SectionHarness(bool supported = true)
    {
        health.setSupported(true);
        backup.setClient(&client);
        model.setSources(&health, &bootstrap, &backup);
        if (!supported)
            health.setSupported(false);
        model.setHealthRefresh([this] { ++healthRefreshes; });
        fakeApp = new FakeApp(&model, &health);

        engine = new QQmlEngine;
        engine->rootContext()->setContextProperty(QStringLiteral("app"), fakeApp);
        component = new QQmlComponent(engine);
        component->setData(QByteArray(kSectionScene), QUrl());
        root = component->create();
        if (!root) {
            loadError = component->errorString();
            return;
        }
        window = qobject_cast<QQuickWindow *>(root);
        if (!window) {
            loadError = QStringLiteral("the section scene is not a window");
            return;
        }
        QTest::qWaitForWindowExposed(window);
        section = findItem(window->contentItem(),
                           QStringLiteral("recoveryCenterSection"));
        if (!section) {
            loadError = QStringLiteral("RecoveryCenterSection was not created");
            return;
        }
        settleInitialRefresh();
    }

    ~SectionHarness()
    {
        delete root;
        delete component;
        delete engine;
        delete fakeApp;
    }

    QQuickItem *find(const QString &name) const
    {
        return findItem(section, name);
    }

    void click(const QString &name)
    {
        auto *target = find(name);
        QVERIFY2(target, qPrintable(name));
        QMetaObject::invokeMethod(target, "clicked");
    }

    void apply(const QVariantMap &snapshot)
    {
        health.applySnapshot(snapshot, health.generation());
        QCoreApplication::processEvents();
    }

    void deliverProgress(const QString &backupState, const QString &uploadState,
                         qint64 backedUp, qint64 total)
    {
        Q_EMIT client.backupProgress(backupState, uploadState, backedUp, total,
                                     client.lastProgressId);
    }

    void settleInitialRefresh()
    {
        QCoreApplication::processEvents();
        if (model.refreshing() && client.lastProgressId != 0)
            deliverProgress(QStringLiteral("unknown"), QStringLiteral("unknown"),
                            0, 0);
        QCoreApplication::processEvents();
    }

    void resetCounters()
    {
        client.backupActions = 0;
        client.crossSigningActions = 0;
        client.acknowledged = 0;
        client.progressRequests = 0;
        healthRefreshes = 0;
    }
};

}

class RecoveryCenterQmlTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;
    AppController *m_controller = nullptr;
    QQmlEngine *m_settingsEngine = nullptr;
    QQmlComponent *m_settingsComponent = nullptr;
    QObject *m_settingsRoot = nullptr;
    QQuickWindow *m_settingsWindow = nullptr;

    QQuickItem *settingsItem(const QString &name) const
    {
        return findItem(m_settingsWindow->contentItem(), name);
    }

    QQuickItem *settingsScreen() const
    {
        return settingsItem(QStringLiteral("settingsScreenRoot"));
    }

    QVariant callScreen(const char *method, const QVariant &a = QVariant())
    {
        auto *screen = settingsScreen();
        QVariant ret;
        if (a.isValid()) {
            const bool ok = QMetaObject::invokeMethod(
                screen, method, Q_RETURN_ARG(QVariant, ret),
                Q_ARG(QVariant, a));
            if (!ok)
                qWarning("could not call %s on the settings screen", method);
        } else {
            const bool ok = QMetaObject::invokeMethod(
                screen, method, Q_RETURN_ARG(QVariant, ret));
            if (!ok)
                qWarning("could not call %s on the settings screen", method);
        }
        return ret;
    }

    void showPrivacySection()
    {
        auto *screen = settingsScreen();
        QVERIFY(screen);
        screen->setProperty("section", QStringLiteral("privacy"));
        QCoreApplication::processEvents();
        QTest::qWait(100);
    }

    void exposeCryptoSettings()
    {
        // These cards are Rust-only; surface them on the mock fixture so the
        // navigation lands on the real controls.
        for (const char *name : { "recoveryKeyCard", "crossSigningSetupCard" }) {
            if (auto *item = settingsItem(QString::fromLatin1(name)))
                item->setProperty("visible", true);
        }
        QCoreApplication::processEvents();
    }

    void resetControllerState()
    {
        m_controller->recoveryCenter()->setCredentialsUnavailable(false);
        m_controller->cryptoHealth()->resetForNewGeneration();
        m_controller->cryptoHealth()->setError(false);
        QCoreApplication::processEvents();
    }

    void applyHealth(const QVariantMap &snapshot)
    {
        m_controller->cryptoHealth()->setSupported(true);
        m_controller->cryptoHealth()->applySnapshot(
            snapshot, m_controller->cryptoHealth()->generation());
        QCoreApplication::processEvents();
    }

    void clickItem(QQuickItem *item)
    {
        QVERIFY(item);
        QMetaObject::invokeMethod(item, "clicked");
        QCoreApplication::processEvents();
    }

    qreal itemTopInViewport(QQuickItem *target) const
    {
        auto *flick = settingsItem(QStringLiteral("settingsContentFlick"));
        if (!flick || !target)
            return -1000;
        return target->mapToItem(flick, QPointF(0, 0)).y();
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        QVERIFY(m_dataHome.isValid());
        qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("recovery-center-qml-test"));
        QSettings().clear();

        m_controller = new AppController(AppController::MockBackend);
        QSignalSpy loginSpy(m_controller->auth(), &AuthManager::loginSucceeded);
        m_controller->auth()->login(QStringLiteral("https://mock.local"),
                                    QStringLiteral("alice"),
                                    QStringLiteral("mock-password-fixture"));
        QVERIFY(loginSpy.wait(kSignalTimeoutMs));
        QTRY_VERIFY(m_controller->loggedIn());

        m_settingsEngine = new QQmlEngine;
        m_settingsEngine->rootContext()->setContextProperty(
            QStringLiteral("app"), m_controller);
        m_settingsComponent = new QQmlComponent(m_settingsEngine);
        m_settingsComponent->setData(QByteArray(kSettingsScene), QUrl());
        m_settingsRoot = m_settingsComponent->create();
        QVERIFY2(m_settingsRoot,
                 qPrintable(m_settingsComponent->errorString()));
        m_settingsWindow = qobject_cast<QQuickWindow *>(m_settingsRoot);
        QVERIFY(m_settingsWindow);
        QVERIFY(QTest::qWaitForWindowExposed(m_settingsWindow));
    }

    void cleanupTestCase()
    {
        delete m_settingsRoot;
        delete m_settingsComponent;
        delete m_settingsEngine;
        delete m_controller;
    }

    void rowsShowLabelExplanationIndicatorAndOneAction()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), false);
        snapshot.insert(QStringLiteral("has_self_signing"), false);
        snapshot.insert(QStringLiteral("has_user_signing"), false);
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        harness.apply(snapshot);

        auto *row = harness.find(QStringLiteral("recoveryCenterRow_deviceUnverified"));
        QVERIFY(row && row->isVisible());
        auto *label = harness.find(
            QStringLiteral("recoveryCenterLabel_deviceUnverified"));
        QVERIFY(label);
        QVERIFY(!label->property("text").toString().isEmpty());
        QCOMPARE(label->property("textFormat").toInt(),
                 int(Qt::PlainText));
        auto *explanation = harness.find(
            QStringLiteral("recoveryCenterExplanation_deviceUnverified"));
        QVERIFY(explanation);
        QVERIFY(!explanation->property("text").toString().isEmpty());
        QCOMPARE(explanation->property("textFormat").toInt(),
                 int(Qt::PlainText));

        auto *indicator = harness.find(
            QStringLiteral("recoveryCenterIndicator_deviceUnverified"));
        QVERIFY(indicator);
        QCOMPARE(indicator->property("tone").toString(), QStringLiteral("warning"));
        QCOMPARE(indicator->property("label").toString(), QStringLiteral("Known"));

        auto *action = harness.find(
            QStringLiteral("recoveryCenterAction_deviceUnverified"));
        QVERIFY(action && action->isVisible());
        QCOMPARE(action->property("text").toString(),
                 QStringLiteral("Verify this session"));
        QCOMPARE(visibleActionButtons(harness.section), 2);
        QCOMPARE(harness.client.mutations(), 0);
    }

    void unsupportedBackendHasNoFunctionalControl()
    {
        SectionHarness harness(false);
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        QVERIFY(!harness.model.refreshing());
        QCOMPARE(harness.client.progressRequests, 0);
        QCOMPARE(harness.healthRefreshes, 0);

        auto *row = harness.find(QStringLiteral("recoveryCenterRow_unsupported"));
        QVERIFY(row && row->isVisible());
        auto *indicator = harness.find(
            QStringLiteral("recoveryCenterIndicator_unsupported"));
        QVERIFY(indicator);
        QCOMPARE(indicator->property("label").toString(),
                 QStringLiteral("Unavailable"));
        auto *action = harness.find(
            QStringLiteral("recoveryCenterAction_unsupported"));
        QVERIFY(action);
        QVERIFY(!action->isVisible());
        QCOMPARE(visibleActionButtons(harness.section), 0);
        auto *refresh = harness.find(QStringLiteral("recoveryCenterRefresh"));
        QVERIFY(refresh);
        QVERIFY(!refresh->isVisible());
        QVERIFY(!refresh->property("enabled").toBool());
        QCOMPARE(harness.client.mutations(), 0);
    }

    void observedAtIsShownAsCheckedTime()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        harness.apply(snapshot);

        auto *checked = harness.find(
            QStringLiteral("recoveryCenterChecked_deviceVerified"));
        QVERIFY(checked);
        QVERIFY(checked->isVisible());
        const QString text = checked->property("text").toString();
        QVERIFY2(text.startsWith(QStringLiteral("Checked ")),
                 qPrintable(text));
        QCOMPARE(harness.client.mutations(), 0);
    }

    void pendingCheckIsNotShownAsChecked()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.apply(readySnapshot());
        harness.resetCounters();

        harness.click(QStringLiteral("recoveryCenterRefresh"));
        QCoreApplication::processEvents();
        QVERIFY(harness.model.refreshing());
        auto *row = harness.find(QStringLiteral("recoveryCenterRow_checking"));
        QVERIFY(row && row->isVisible());
        auto *checked = harness.find(
            QStringLiteral("recoveryCenterChecked_checking"));
        QVERIFY(checked);
        QVERIFY(!checked->isVisible());
        QCOMPARE(harness.client.mutations(), 0);
    }

    void checkAgainRefreshesWithoutMutating()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.apply(readySnapshot());
        harness.resetCounters();

        harness.click(QStringLiteral("recoveryCenterRefresh"));
        QCoreApplication::processEvents();

        QCOMPARE(harness.healthRefreshes, 1);
        QCOMPARE(harness.client.progressRequests, 1);
        QCOMPARE(harness.client.mutations(), 0);
        harness.deliverProgress(QStringLiteral("enabled"),
                                QStringLiteral("done"), 10, 10);
        QVERIFY(!harness.model.refreshing());
    }

    void followingEveryInfoLinkNavigatesAndNeverMutates()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), false);
        snapshot.insert(QStringLiteral("has_self_signing"), false);
        snapshot.insert(QStringLiteral("has_user_signing"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        snapshot.insert(QStringLiteral("recovery_state"),
                        QStringLiteral("incomplete"));
        harness.apply(snapshot);
        harness.model.setCredentialsUnavailable(true);
        QCoreApplication::processEvents();

        QSignalSpy navigated(harness.section,
                             SIGNAL(navigateRequested(QString, QString)));
        QVERIFY(navigated.isValid());

        struct Expected {
            const char *issue;
            const char *section;
            const char *anchor;
        };
        const Expected expected[] = {
            { "deviceUnverified", "sessions", "sessionsTrustCard" },
            { "backupUnusable", "privacy", "recoveryEntry" },
            { "setupIncomplete", "sessions", "backupManagementCard" },
            { "credentialsUnavailable", "privacy", "privacyStorageFactsCard" },
        };
        for (const Expected &e : expected) {
            const QString buttonName =
                QStringLiteral("recoveryCenterAction_")
                + QLatin1String(e.issue);
            auto *button = harness.find(buttonName);
            QVERIFY2(button && button->isVisible(),
                     qPrintable(QStringLiteral("missing %1").arg(buttonName)));
            harness.click(buttonName);
            QCOMPARE(navigated.count(), 1);
            const QList<QVariant> args = navigated.takeFirst();
            QCOMPARE(args.at(0).toString(), QString::fromLatin1(e.section));
            QCOMPARE(args.at(1).toString(), QString::fromLatin1(e.anchor));
        }
        QCOMPARE(harness.client.mutations(), 0);
        QCOMPARE(harness.client.acknowledged, 0);

        const auto children =
            harness.section->findChildren<QQuickItem *>();
        for (QQuickItem *child : children) {
            QVERIFY2(!QString::fromLatin1(child->metaObject()->className())
                          .contains(QStringLiteral("RecoveryKeyEntry")),
                     "the center embedded a second recovery-key entry");
        }
        const auto objects = harness.section->findChildren<QObject *>();
        for (QObject *object : objects) {
            const QString className =
                QString::fromLatin1(object->metaObject()->className());
            QVERIFY2(!className.contains(QStringLiteral("BackupController")),
                     "the center created a second backup controller");
            QVERIFY2(!className.contains(QStringLiteral("RecoveryCenterModel")),
                     "the center created a second recovery-center model");
        }
    }

    void usableBackupLinksToProgressWithoutMutating()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.apply(readySnapshot());
        harness.resetCounters();
        harness.click(QStringLiteral("recoveryCenterRefresh"));
        harness.deliverProgress(QStringLiteral("enabled"),
                                QStringLiteral("done"), 10, 10);

        auto *row = harness.find(QStringLiteral("recoveryCenterRow_backupUsable"));
        QVERIFY(row && row->isVisible());
        auto *action = harness.find(
            QStringLiteral("recoveryCenterAction_backupUsable"));
        QVERIFY(action && action->isVisible());
        QCOMPARE(action->property("text").toString(),
                 QStringLiteral("View backup progress"));

        QSignalSpy navigated(harness.section,
                             SIGNAL(navigateRequested(QString, QString)));
        harness.click(QStringLiteral("recoveryCenterAction_backupUsable"));
        QCOMPARE(navigated.count(), 1);
        QCOMPARE(navigated.at(0).at(0).toString(), QStringLiteral("sessions"));
        QCOMPARE(navigated.at(0).at(1).toString(),
                 QStringLiteral("backupManagementCard"));
        QCOMPARE(harness.client.mutations(), 0);
    }

    void accountSwitchWhileRefreshPendingClearsTheSection()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.model.setAccountUserId(QStringLiteral("alice:example.org"));
        harness.apply(readySnapshot());
        QVERIFY(visibleRows(harness.section) > 0);

        harness.click(QStringLiteral("recoveryCenterRefresh"));
        QVERIFY(harness.model.refreshing());
        const quint64 staleRequest = harness.client.lastProgressId;

        harness.model.setAccountUserId(QStringLiteral("bob:example.org"));
        QCoreApplication::processEvents();
        QTest::qWait(10);
        QCOMPARE(harness.model.accountUserId(), QStringLiteral("bob:example.org"));
        QVERIFY(!harness.model.refreshing());
        QCOMPARE(visibleRows(harness.section), 0);

        Q_EMIT harness.client.backupProgress(QStringLiteral("enabled"),
                                             QStringLiteral("done"), 10, 10,
                                             staleRequest);
        QCoreApplication::processEvents();
        QCOMPARE(visibleRows(harness.section), 0);
        QCOMPARE(harness.client.mutations(), 0);
    }

    void accountRemovalClearsTheSection()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.model.setAccountUserId(QStringLiteral("alice:example.org"));
        harness.apply(readySnapshot());
        QVERIFY(visibleRows(harness.section) > 0);

        harness.model.resetForAccount(QString());
        QCoreApplication::processEvents();
        QTest::qWait(10);
        QCOMPARE(harness.model.accountUserId(), QString());
        QCOMPARE(visibleRows(harness.section), 0);
        QCOMPARE(harness.client.mutations(), 0);
    }

    void lockedKeyringShowsCredentialGuidance()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.apply(readySnapshot());
        harness.model.setCredentialsUnavailable(true);
        QCoreApplication::processEvents();

        auto *row = harness.find(
            QStringLiteral("recoveryCenterRow_credentialsUnavailable"));
        QVERIFY(row && row->isVisible());
        auto *action = harness.find(
            QStringLiteral("recoveryCenterAction_credentialsUnavailable"));
        QVERIFY(action && action->isVisible());
        QCOMPARE(action->property("text").toString(),
                 QStringLiteral("Credential help"));
        QCOMPARE(harness.client.mutations(), 0);
    }

    void failedBackupProgressStaysUnknownNotUsable()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.model.setRefreshTimeoutMsForTest(10);
        harness.apply(readySnapshot());
        harness.resetCounters();
        harness.click(QStringLiteral("recoveryCenterRefresh"));
        QVERIFY(harness.model.refreshing());

        QTRY_VERIFY_WITH_TIMEOUT(!harness.model.refreshing(), 1000);

        auto *row = harness.find(QStringLiteral("recoveryCenterRow_checkFailed"));
        QVERIFY(row && row->isVisible());
        QVERIFY(!harness.find(QStringLiteral("recoveryCenterRow_backupUsable")));
        auto *checked = harness.find(
            QStringLiteral("recoveryCenterChecked_checkFailed"));
        QVERIFY(checked);
        QVERIFY(!checked->isVisible());
        QCOMPARE(harness.client.mutations(), 0);
    }

    void failedBackupUploadShowsPendingKeysWithoutMutating()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        harness.apply(readySnapshot());
        harness.resetCounters();
        harness.click(QStringLiteral("recoveryCenterRefresh"));
        QVERIFY(harness.model.refreshing());

        harness.deliverProgress(QStringLiteral("enabled"),
                                QStringLiteral("failed"), 3, 10);
        QVERIFY(!harness.model.refreshing());

        auto *row = harness.find(QStringLiteral("recoveryCenterRow_uploadPending"));
        QVERIFY(row && row->isVisible());
        auto *explanation = harness.find(
            QStringLiteral("recoveryCenterExplanation_uploadPending"));
        QVERIFY(explanation);
        const QString text = explanation->property("text").toString();
        QVERIFY2(text.contains(QStringLiteral("3")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("10")), qPrintable(text));
        auto *usable = harness.find(
            QStringLiteral("recoveryCenterRow_backupUsable"));
        QVERIFY(usable);
        QVERIFY(usable->isVisible());
        QCOMPARE(harness.client.mutations(), 0);
    }

    void interruptedSetupIsNotReadAsCompleted()
    {
        SectionHarness harness;
        QVERIFY2(harness.section, qPrintable(harness.loadError));
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("recovery_state"),
                        QStringLiteral("incomplete"));
        harness.apply(snapshot);

        auto *row = harness.find(QStringLiteral("recoveryCenterRow_setupIncomplete"));
        QVERIFY(row && row->isVisible());

        Q_EMIT harness.client.backupActionFinished(
            0, QStringLiteral("enable"), false, QString(),
            QStringLiteral("setup_interrupted"));
        QCoreApplication::processEvents();
        QCOMPARE(harness.backup.errorCategory(),
                 QStringLiteral("setup_interrupted"));
        QVERIFY2(harness.backup.error().contains(QStringLiteral("interrupted")),
                 qPrintable(harness.backup.error()));
        QCOMPARE(harness.client.acknowledged, 1);
        QCOMPARE(harness.client.backupActions, 0);
        QCOMPARE(harness.client.crossSigningActions, 0);

        QSignalSpy navigated(harness.section,
                             SIGNAL(navigateRequested(QString, QString)));
        harness.click(QStringLiteral("recoveryCenterAction_setupIncomplete"));
        QCOMPARE(navigated.count(), 1);
        QCOMPARE(navigated.at(0).at(1).toString(),
                 QStringLiteral("backupManagementCard"));
        QCoreApplication::processEvents();
        auto *afterNavigation = harness.find(
            QStringLiteral("recoveryCenterRow_setupIncomplete"));
        QVERIFY(afterNavigation);
        QVERIFY(afterNavigation->isVisible());
        QCOMPARE(harness.client.acknowledged, 1);

        harness.click(QStringLiteral("recoveryCenterRefresh"));
        QCoreApplication::processEvents();
        auto *afterRefresh = harness.find(
            QStringLiteral("recoveryCenterRow_setupIncomplete"));
        QVERIFY(afterRefresh);
        QVERIFY(afterRefresh->isVisible());
        QCOMPARE(harness.client.acknowledged, 1);
        QCOMPARE(harness.client.backupActions, 0);
        QCOMPARE(harness.client.crossSigningActions, 0);

        Q_EMIT harness.client.loggedOut();
        QCoreApplication::processEvents();
        QVERIFY(harness.backup.error().isEmpty());
        QVERIFY(harness.backup.notice().isEmpty());
        auto *afterClear = harness.find(
            QStringLiteral("recoveryCenterRow_setupIncomplete"));
        QVERIFY(afterClear);
        QVERIFY(afterClear->isVisible());
        QCOMPARE(harness.client.acknowledged, 1);
        QCOMPARE(harness.client.backupActions, 0);
        QCOMPARE(harness.client.crossSigningActions, 0);
    }

    void settingsSearchAndOutlineReachTheSection()
    {
        showPrivacySection();
        auto *search = settingsItem(QStringLiteral("settingsSearchField"));
        QVERIFY(search);
        search->setProperty("text", QStringLiteral("Recovery center"));
        QCoreApplication::processEvents();

        const QVariantList matches =
            settingsScreen()->property("matchedSearchResults").toList();
        QVERIFY(!matches.isEmpty());
        bool foundInSearch = false;
        for (const QVariant &entry : matches) {
            const QVariantMap map = entry.toMap();
            if (map.value(QStringLiteral("anchor")).toString()
                == QStringLiteral("recoveryCenterSection")) {
                foundInSearch = true;
                QCOMPARE(map.value(QStringLiteral("section")).toString(),
                         QStringLiteral("privacy"));
            }
        }
        QVERIFY(foundInSearch);
        search->setProperty("text", QString());
        QCoreApplication::processEvents();

        const QVariantList outline =
            callScreen("outlineEntries", QStringLiteral("privacy")).toList();
        bool foundInOutline = false;
        for (const QVariant &entry : outline) {
            const QVariantMap map = entry.toMap();
            if (map.value(QStringLiteral("label")).toString()
                == QStringLiteral("Recovery center")) {
                foundInOutline =
                    map.value(QStringLiteral("anchors")).toStringList()
                        .contains(QStringLiteral("recoveryCenterSection"));
            }
        }
        QVERIFY(foundInOutline);

        QVERIFY(settingsItem(QStringLiteral("recoveryCenterSection")));
    }

    void settingsActionScrollsToTheExistingAnchor()
    {
        resetControllerState();
        m_controller->cryptoBootstrap()->reset();
        showPrivacySection();
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), false);
        snapshot.insert(QStringLiteral("has_self_signing"), false);
        snapshot.insert(QStringLiteral("has_user_signing"), false);
        snapshot.insert(QStringLiteral("own_identity_available"), true);
        snapshot.insert(QStringLiteral("own_identity_verified"), false);
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        snapshot.insert(QStringLiteral("recovery_state"), QStringLiteral("enabled"));
        applyHealth(snapshot);

        auto *verifyAction = settingsItem(
            QStringLiteral("recoveryCenterAction_deviceUnverified"));
        QVERIFY2(verifyAction && verifyAction->isVisible(),
                 "the recovery center did not show the verification action");
        QSignalSpy verificationSpy(
            m_controller, &AppController::verificationStateChanged);
        clickItem(verifyAction);
        QTest::qWait(500);

        auto *screen = settingsScreen();
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("sessions"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("sessionsTrustCard"));
        auto *verificationEntry =
            settingsItem(QStringLiteral("trustCardVerifyButton"));
        auto *flick = settingsItem(QStringLiteral("settingsContentFlick"));
        QVERIFY(verificationEntry && flick && verificationEntry->isVisible());
        QVERIFY(verificationEntry->property("enabled").toBool());
        const qreal entryTop = itemTopInViewport(verificationEntry);
        QVERIFY2(entryTop >= -1 && entryTop < flick->height(),
                 qPrintable(QStringLiteral("verification entry sits %1px into "
                                           "a %2px viewport")
                                .arg(entryTop).arg(flick->height())));
        QCOMPARE(verificationSpy.count(), 0);
        QVERIFY(m_controller->verificationState().isEmpty());
        QVERIFY(!m_controller->verificationActive());

        snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        applyHealth(snapshot);
        m_controller->recoveryCenter()->setCredentialsUnavailable(true);
        showPrivacySection();
        auto *credentialAction = settingsItem(
            QStringLiteral("recoveryCenterAction_credentialsUnavailable"));
        QVERIFY2(credentialAction && credentialAction->isVisible(),
                 "the recovery center did not show the credential action");
        clickItem(credentialAction);
        QTest::qWait(500);

        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("privacy"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("privacyStorageFactsCard"));
        auto *facts = settingsItem(QStringLiteral("privacyStorageFactsCard"));
        QVERIFY(facts && flick && facts->isVisible());
        const qreal factsTop = itemTopInViewport(facts);
        QVERIFY2(factsTop >= -1 && factsTop < flick->height(),
                 qPrintable(QStringLiteral("credential guidance sits %1px into "
                                           "a %2px viewport")
                                .arg(factsTop).arg(flick->height())));
    }

    void settingsCryptoLinksRevealTheirCards()
    {
        resetControllerState();
        m_controller->cryptoBootstrap()->reset();
        showPrivacySection();
        exposeCryptoSettings();
        auto *screen = settingsScreen();
        auto *flick = settingsItem(QStringLiteral("settingsContentFlick"));
        QVERIFY(screen && flick);

        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), true);
        snapshot.insert(QStringLiteral("backup_exists_on_server"), true);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        applyHealth(snapshot);
        showPrivacySection();
        exposeCryptoSettings();

        auto *keyAction = settingsItem(
            QStringLiteral("recoveryCenterAction_backupUnusable"));
        QVERIFY2(keyAction && keyAction->isVisible(),
                 "the recovery center did not show the recovery-key action");
        clickItem(keyAction);
        QTest::qWait(500);
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("privacy"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("recoveryEntry"));
        auto *entry = settingsItem(QStringLiteral("recoveryEntry"));
        QVERIFY(entry && entry->isVisible());
        const qreal entryTop = itemTopInViewport(entry);
        QVERIFY2(entryTop >= -1 && entryTop < flick->height(),
                 qPrintable(QStringLiteral("recovery entry sits %1px into "
                                           "a %2px viewport")
                                .arg(entryTop).arg(flick->height())));

        snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), true);
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        applyHealth(snapshot);
        showPrivacySection();
        auto *setupAction = settingsItem(
            QStringLiteral("recoveryCenterAction_backupAbsent"));
        QVERIFY2(setupAction && setupAction->isVisible(),
                 "the recovery center did not show the backup-setup action");
        clickItem(setupAction);
        QTest::qWait(500);
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("sessions"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("backupManagementCard"));
        auto *backupCard = settingsItem(QStringLiteral("backupManagementCard"));
        QVERIFY(backupCard && backupCard->isVisible());
        const qreal setupTop = itemTopInViewport(backupCard);
        QVERIFY2(setupTop >= -1 && setupTop < flick->height(),
                 qPrintable(QStringLiteral("backup card sits %1px into "
                                           "a %2px viewport")
                                .arg(setupTop).arg(flick->height())));

        snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), true);
        applyHealth(snapshot);
        showPrivacySection();
        auto *refresh = settingsItem(QStringLiteral("recoveryCenterRefresh"));
        QVERIFY2(refresh && refresh->isVisible(),
                 "the recovery center did not offer a check");
        clickItem(refresh);
        auto *client = m_controller->findChild<MockMatrixClient *>();
        QVERIFY(client);
        Q_EMIT client->backupProgress(QStringLiteral("enabled"),
                                      QStringLiteral("done"), 10, 10, 0);
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(!m_controller->recoveryCenter()->refreshing(),
                                 1000);
        auto *progressAction = settingsItem(
            QStringLiteral("recoveryCenterAction_backupUsable"));
        QVERIFY2(progressAction && progressAction->isVisible(),
                 "the recovery center did not show the backup-progress action");
        QCOMPARE(progressAction->property("text").toString(),
                 QStringLiteral("View backup progress"));
        clickItem(progressAction);
        QTest::qWait(500);
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("sessions"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("backupManagementCard"));
        auto *progressCard = settingsItem(
            QStringLiteral("backupManagementCard"));
        QVERIFY(progressCard && progressCard->isVisible());
        const qreal progressTop = itemTopInViewport(progressCard);
        QVERIFY2(progressTop >= -1 && progressTop < flick->height(),
                 qPrintable(QStringLiteral("backup progress card sits %1px into "
                                           "a %2px viewport")
                                .arg(progressTop).arg(flick->height())));
    }

    void settingsCheckedTimeFollowsTheClockPreference()
    {
        resetControllerState();
        auto *settings = m_controller->settings();
        const int previous = settings->clockFormat();
        settings->setClockFormat(SettingsManager::kClockFormat24Hour);
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        applyHealth(snapshot);
        showPrivacySection();

        auto *checked = settingsItem(
            QStringLiteral("recoveryCenterChecked_deviceVerified"));
        QVERIFY(checked && checked->isVisible());
        const QString text = checked->property("text").toString();
        const QString prefix = QStringLiteral("Checked ");
        QVERIFY2(text.startsWith(prefix), qPrintable(text));
        const QString time = text.mid(prefix.size());
        QVERIFY2(QRegularExpression(QStringLiteral("^\\d{2}:\\d{2}$"))
                     .match(time).hasMatch(),
                 qPrintable(time));
        settings->setClockFormat(previous);
    }

    void settingsMockBackendShowsUnsupportedWithoutRowActions()
    {
        auto *health = m_controller->cryptoHealth();
        health->resetForNewGeneration();
        health->setSupported(false);
        m_controller->recoveryCenter()->setCredentialsUnavailable(false);
        showPrivacySection();

        auto *row = settingsItem(QStringLiteral("recoveryCenterRow_unsupported"));
        QVERIFY2(row && row->isVisible(),
                 "the mock backend did not show the unsupported row");
        QCOMPARE(visibleActionButtons(row), 0);
        QVERIFY(!m_controller->recoveryCenter()->refreshing());
        auto *refresh = settingsItem(QStringLiteral("recoveryCenterRefresh"));
        QVERIFY(refresh);
        QVERIFY(!refresh->isVisible());
        QVERIFY(!refresh->property("enabled").toBool());
    }

    void settingsNoIdentityUnverifiedOffersSetupGuidance()
    {
        resetControllerState();
        m_controller->cryptoBootstrap()->reset();
        showPrivacySection();
        exposeCryptoSettings();
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), false);
        snapshot.insert(QStringLiteral("has_master"), false);
        snapshot.insert(QStringLiteral("has_self_signing"), false);
        snapshot.insert(QStringLiteral("has_user_signing"), false);
        snapshot.insert(QStringLiteral("own_identity_available"), false);
        snapshot.insert(QStringLiteral("own_identity_verified"), false);
        snapshot.insert(QStringLiteral("backup_exists_on_server"), false);
        snapshot.insert(QStringLiteral("backup_state"), QStringLiteral("unknown"));
        snapshot.insert(QStringLiteral("recovery_state"), QStringLiteral("enabled"));
        applyHealth(snapshot);
        showPrivacySection();
        exposeCryptoSettings();

        auto *verifyAction = settingsItem(
            QStringLiteral("recoveryCenterAction_deviceUnverified"));
        QVERIFY2(verifyAction && verifyAction->isVisible(),
                 "the recovery center did not show an action");
        QCOMPARE(verifyAction->property("text").toString(),
                 QStringLiteral("Set up cross-signing"));
        auto *explanation = settingsItem(
            QStringLiteral("recoveryCenterExplanation_deviceUnverified"));
        QVERIFY(explanation);
        QCOMPARE(explanation->property("text").toString(),
                 QStringLiteral("This account has no cross-signing identity, "
                                "so this session cannot be verified yet. "
                                "Verification needs one; set up cross-signing "
                                "first."));

        QSignalSpy verificationSpy(
            m_controller, &AppController::verificationStateChanged);
        clickItem(verifyAction);
        QTest::qWait(500);

        auto *screen = settingsScreen();
        auto *flick = settingsItem(QStringLiteral("settingsContentFlick"));
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("privacy"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("crossSigningSetupCard"));
        auto *card = settingsItem(QStringLiteral("crossSigningSetupCard"));
        QVERIFY(card && flick && card->isVisible());
        const qreal top = itemTopInViewport(card);
        QVERIFY2(top >= -1 && top < flick->height(),
                 qPrintable(QStringLiteral("cross-signing setup sits %1px into "
                                           "a %2px viewport")
                                .arg(top).arg(flick->height())));
        QCOMPARE(verificationSpy.count(), 0);
        QVERIFY(m_controller->verificationState().isEmpty());
        QVERIFY(!m_controller->verificationActive());
    }

    void settingsUnconfirmedUnverifiedOffersSetupGuidance()
    {
        resetControllerState();
        m_controller->cryptoBootstrap()->reset();
        showPrivacySection();
        exposeCryptoSettings();
        QVariantMap snapshot = readySnapshot();
        snapshot.insert(QStringLiteral("device_cross_signed"), false);
        applyHealth(snapshot);
        showPrivacySection();
        exposeCryptoSettings();

        auto *verifyAction = settingsItem(
            QStringLiteral("recoveryCenterAction_deviceUnverified"));
        QVERIFY2(verifyAction && verifyAction->isVisible(),
                 "the recovery center did not show an action");
        QCOMPARE(verifyAction->property("text").toString(),
                 QStringLiteral("Finish cross-signing setup"));
        auto *explanation = settingsItem(
            QStringLiteral("recoveryCenterExplanation_deviceUnverified"));
        QVERIFY(explanation);
        QCOMPARE(explanation->property("text").toString(),
                 QStringLiteral("Cross-signing setup has not finished, so this "
                                "session cannot be verified yet. Finish the "
                                "cross-signing setup first."));

        QSignalSpy verificationSpy(
            m_controller, &AppController::verificationStateChanged);
        clickItem(verifyAction);
        QTest::qWait(500);

        auto *screen = settingsScreen();
        auto *flick = settingsItem(QStringLiteral("settingsContentFlick"));
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("privacy"));
        QCOMPARE(screen->property("searchRevealAnchor").toString(),
                 QStringLiteral("crossSigningSetupCard"));
        auto *card = settingsItem(QStringLiteral("crossSigningSetupCard"));
        QVERIFY(card && flick && card->isVisible());
        const qreal top = itemTopInViewport(card);
        QVERIFY2(top >= -1 && top < flick->height(),
                 qPrintable(QStringLiteral("cross-signing setup sits %1px into "
                                           "a %2px viewport")
                                .arg(top).arg(flick->height())));
        QCOMPARE(verificationSpy.count(), 0);
        QVERIFY(m_controller->verificationState().isEmpty());
        QVERIFY(!m_controller->verificationActive());
    }

    void settingsKeepsOneRecoveryKeyEntryAndTheCenterAddsNone()
    {
        showPrivacySection();
        auto *screen = settingsScreen();
        QCOMPARE(screen->property("section").toString(),
                 QStringLiteral("privacy"));
        const auto entries =
            named(m_settingsWindow->contentItem(),
                  QStringLiteral("recoveryEntry"));
        int exact = 0;
        for (QQuickItem *item : entries) {
            if (item->objectName() == QStringLiteral("recoveryEntry"))
                ++exact;
        }
        QCOMPARE(exact, 1);

        auto *section = settingsItem(QStringLiteral("recoveryCenterSection"));
        QVERIFY(section);
        const auto children = section->findChildren<QQuickItem *>();
        for (QQuickItem *child : children) {
            QVERIFY2(!QString::fromLatin1(child->metaObject()->className())
                          .contains(QStringLiteral("RecoveryKeyEntry")),
                     "the recovery center embedded a second recovery-key entry");
        }
    }
};

QTEST_MAIN(RecoveryCenterQmlTest)
#include "RecoveryCenterQmlTest.moc"
