#include "app/AppLockController.h"
#include "app/SettingsManager.h"

#include <QCoreApplication>
#include <QFile>
#include <QKeyEvent>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

class AppLockControllerTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_configHome;
    QStringList m_removed;

    std::unique_ptr<SettingsManager> settings()
    {
        auto value = std::make_unique<SettingsManager>();
        value->flushPendingWrites();
        return value;
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("app-lock-test"));
    }
    void init()
    {
        QSettings store;
        store.clear();
        store.sync();
        m_removed.clear();
    }

    void aPasscodeEnablesTheLockAndItStartsLockedOnRestart()
    {
        auto first = settings();
        AppLockController lock(first.get());
        lock.setPbkdf2IterationsForTest(1000);
        QVERIFY(!lock.enabled());
        QVERIFY(!lock.locked());
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        QVERIFY(lock.enabled());
        QVERIFY2(!lock.locked(), "enabling the lock must not hide the settings page");
        first->flushPendingWrites();

        auto second = settings();
        AppLockController restarted(second.get());
        QVERIFY(restarted.enabled());
        QVERIFY2(restarted.locked(), "a stored passcode must lock on next start");
    }

    void deriveMatchesPublishedPbkdf2Sha256Vectors()
    {
        QCOMPARE(AppLockController::derive(
                     QStringLiteral("password"), QByteArray("salt"), 1).toHex(),
                 QByteArray("120fb6cffcf8b32c43e7225256c4f837"
                            "a86548c92ccc35480805987cb70be17b"));
        QCOMPARE(AppLockController::derive(
                     QStringLiteral("password"), QByteArray("salt"), 2).toHex(),
                 QByteArray("ae4d0c95af6b46d32d0adff928f06dd0"
                            "2a303f8ef3c251dfd6e2d85a95474c43"));
    }

    void onlyAHashAndSaltAreStored()
    {
        const QString passcode = QStringLiteral("9753");
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QVERIFY(lock.setPasscode(passcode));
        store->flushPendingWrites();

        QSettings raw;
        const QString hash = raw.value(QStringLiteral("security/appLockHash")).toString();
        const QString salt = raw.value(QStringLiteral("security/appLockSalt")).toString();
        QVERIFY(!hash.isEmpty());
        QVERIFY(!salt.isEmpty());
        QVERIFY(hash != passcode);
        QVERIFY(salt != passcode);
        const QString all = raw.allKeys().join(QLatin1Char('|')).append(hash).append(salt);
        QVERIFY(!all.contains(passcode));

        QFile file(raw.fileName());
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        QVERIFY2(!bytes.contains(passcode.toUtf8()),
                 "the passcode was written to the settings file in plaintext");
    }

    void theSamePasscodeGetsAFreshSalt()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QVERIFY(lock.setPasscode(QStringLiteral("4321")));
        store->flushPendingWrites();
        const QString firstSalt =
            QSettings().value(QStringLiteral("security/appLockSalt")).toString();
        QVERIFY(lock.disable(QStringLiteral("4321")));
        QVERIFY(lock.setPasscode(QStringLiteral("4321")));
        store->flushPendingWrites();
        const QString secondSalt =
            QSettings().value(QStringLiteral("security/appLockSalt")).toString();
        QVERIFY(!firstSalt.isEmpty());
        QVERIFY(firstSalt != secondSalt);
    }

    void aWrongPasscodeNeverUnlocks()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QVERIFY(lock.setPasscode(QStringLiteral("2468")));
        lock.lockNow();
        QVERIFY(lock.locked());

        QVERIFY(!lock.unlock(QStringLiteral("1111")));
        QVERIFY(lock.locked());
        QCOMPARE(lock.failedAttempts(), 1);

        QVERIFY(lock.unlock(QStringLiteral("2468")));
        QVERIFY(!lock.locked());
        QCOMPARE(lock.failedAttempts(), 0);
    }

    void passcodeRulesRejectShortLongOrNonDigit()
    {
        auto store = settings();
        AppLockController lock(store.get());
        QVERIFY(!lock.setPasscode(QStringLiteral("123")));
        QVERIFY(!lock.setPasscode(QStringLiteral("1234567890123")));
        QVERIFY(!lock.setPasscode(QStringLiteral("12a4")));
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        QVERIFY2(!lock.setPasscode(QStringLiteral("5678")),
                 "a set passcode was replaced without the current one");
    }

    void changingThePasscodeRequiresTheCurrentOne()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QVERIFY(lock.setPasscode(QStringLiteral("1111")));
        QVERIFY(!lock.changePasscode(QStringLiteral("2222"),
                                     QStringLiteral("3333")));
        QVERIFY(lock.changePasscode(QStringLiteral("1111"),
                                    QStringLiteral("3333")));
        QVERIFY(!lock.changePasscode(QStringLiteral("1111"),
                                     QStringLiteral("4444")));
        lock.lockNow();
        QVERIFY(!lock.unlock(QStringLiteral("1111")));
        QVERIFY(lock.unlock(QStringLiteral("3333")));
    }

    void disablingTheLockRequiresTheCurrentPasscode()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QVERIFY(lock.setPasscode(QStringLiteral("1212")));
        QVERIFY(!lock.disable(QStringLiteral("2121")));
        QVERIFY(lock.enabled());
        QVERIFY(lock.disable(QStringLiteral("1212")));
        QVERIFY(!lock.enabled());
        QVERIFY(!lock.locked());
    }

    void idlenessLocksTheApplication()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        lock.setIdleTimeoutMsForTest(80);
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        QTRY_VERIFY_WITH_TIMEOUT(lock.locked(), 2000);
    }

    void userInputPostponesTheIdleLock()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        lock.setIdleTimeoutMsForTest(200);
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        QTest::qWait(80);
        QKeyEvent key(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier);
        QCoreApplication::sendEvent(QCoreApplication::instance(), &key);
        QTest::qWait(100);
        QVERIFY2(!lock.locked(), "input did not postpone the idle lock");
        QTRY_VERIFY_WITH_TIMEOUT(lock.locked(), 2000);
    }

    void timeoutPersistsAndClamps()
    {
        auto store = settings();
        AppLockController lock(store.get());
        QCOMPARE(lock.timeoutMinutes(), 5);
        lock.setTimeoutMinutes(15);
        QCOMPARE(lock.timeoutMinutes(), 15);
        lock.setTimeoutMinutes(10000);
        QCOMPARE(lock.timeoutMinutes(), AppLockController::kMaxTimeoutMinutes);
        store->flushPendingWrites();

        auto second = settings();
        AppLockController restarted(second.get());
        QCOMPARE(restarted.timeoutMinutes(),
                 AppLockController::kMaxTimeoutMinutes);
        restarted.setTimeoutMinutes(0);
        QCOMPARE(restarted.timeoutMinutes(), 0);
    }

    void forgotPasscodeSignsOutEveryAccountThenClearsTheLock()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QStringList accounts{ QStringLiteral("@alice:example.org"),
                              QStringLiteral("@bob:example.org") };
        lock.setAccountSource([&accounts] { return accounts; });
        lock.setAccountRemover([this, &accounts](const QString &userId) {
            m_removed << userId;
            accounts.removeAll(userId);
        });
        lock.setResetTimeoutMsForTest(2000);
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        lock.lockNow();
        QCOMPARE(lock.accountCount(), 2);

        lock.resetForForgottenPasscode();
        QTRY_VERIFY_WITH_TIMEOUT(!lock.locked(), 4000);
        QVERIFY(!lock.enabled());
        QVERIFY(lock.resetError().isEmpty());
        QCOMPARE(m_removed.size(), 2);
        QVERIFY(accounts.isEmpty());
    }

    void resetRefusesToUnlockWhenAnAccountCannotBeSignedOut()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        QStringList accounts{ QStringLiteral("@alice:example.org") };
        lock.setAccountSource([&accounts] { return accounts; });
        lock.setAccountRemover([](const QString &) {});
        lock.setResetTimeoutMsForTest(100);
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        lock.lockNow();

        lock.resetForForgottenPasscode();
        QTRY_VERIFY_WITH_TIMEOUT(!lock.resetInProgress(), 2000);
        QVERIFY2(lock.locked(), "a failed reset must leave the app locked");
        QVERIFY(lock.enabled());
        QVERIFY(!lock.resetError().isEmpty());
    }

    void resetWithNoAccountsOnlyClearsTheLock()
    {
        auto store = settings();
        AppLockController lock(store.get());
        lock.setPbkdf2IterationsForTest(1000);
        lock.setAccountSource([] { return QStringList{}; });
        QVERIFY(lock.setPasscode(QStringLiteral("1234")));
        lock.lockNow();
        lock.resetForForgottenPasscode();
        QVERIFY(!lock.locked());
        QVERIFY(!lock.enabled());
    }

    void theHashIsNotInThePortableSettingsSchema()
    {
        QFile schema(QStringLiteral(LIGHTNING_SOURCE_DIR)
                     + QStringLiteral("/src/settings/SettingsSchemaTable.inc"));
        QVERIFY(schema.open(QIODevice::ReadOnly));
        const QByteArray table = schema.readAll();
        QVERIFY2(!table.contains("appLock"),
                 "the local lock hash must not be exported by settings sync");
        QVERIFY2(!table.contains("passcode"),
                 "the local lock hash must not be exported by settings sync");
    }

    void theLockScreenIsWiredIntoTheWindow()
    {
        QFile main(QStringLiteral(LIGHTNING_SOURCE_DIR)
                   + QStringLiteral("/qml/Main.qml"));
        QVERIFY(main.open(QIODevice::ReadOnly));
        const QByteArray window = main.readAll();
        QVERIFY(window.contains("LockScreen {"));
        QVERIFY(window.contains("appLockScreen"));
        QVERIFY(window.contains("Overlay.overlay"));

        QFile screen(QStringLiteral(LIGHTNING_SOURCE_DIR)
                     + QStringLiteral("/qml/LockScreen.qml"));
        QVERIFY(screen.open(QIODevice::ReadOnly));
        const QByteArray lock = screen.readAll();
        QVERIFY(lock.contains("app.appLock.accountCount()"));
        QVERIFY(lock.contains("lockCallMuteButton"));
        QVERIFY(lock.contains("lockCallLeaveButton"));
        QVERIFY(lock.contains("resetForForgottenPasscode()"));
    }
};

QTEST_GUILESS_MAIN(AppLockControllerTest)
#include "AppLockControllerTest.moc"
