
#include "app/AppController.h"
#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"
#include "matrix/MockMatrixClient.h"
#include "storage/AppDataPaths.h"
#include "storage/SecretStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

class FailingSecretStore final : public SecretStore
{
    Q_OBJECT

public:
    explicit FailingSecretStore(QObject *parent = nullptr)
        : SecretStore(parent) {}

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
        if (m_failClear) {
            m_lastError = QStringLiteral("test keyring deletion failure");
            return false;
        }
        const QString prefix = userId + QLatin1Char('/');
        for (auto it = m_values.begin(); it != m_values.end();) {
            if (it.key().startsWith(prefix))
                it = m_values.erase(it);
            else
                ++it;
        }
        return true;
    }
    QString lastError() const override { return m_lastError; }
    void setFailClear(bool fail) { m_failClear = fail; }

private:
    QHash<QString, QString> m_values;
    bool m_failClear = false;
    QString m_lastError;
};

class AccountRemovalRetryTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;

private slots:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_DATA_HOME", m_home.path().toUtf8() + "/data");
        qputenv("XDG_CONFIG_HOME", m_home.path().toUtf8() + "/config");
        qputenv("HOME", m_home.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("account-removal-retry-test"));
        QSettings().clear();
    }

    void aPartlyFailedRemovalBecomesARetryCardAndARetryFinishesIt()
    {
        AppController controller(AppController::MockBackend);
        controller.settings()->setSecretStore(nullptr);
        const QString server = QStringLiteral("https://example.org");
        const QString uid = QStringLiteral("@ivy:example.org");
        controller.settings()->saveSession(server, uid, QStringLiteral("DEVICEONE"),
                                           QStringLiteral("old-token"), QString(),
                                           QStringLiteral("oauth"),
                                           QStringLiteral("client-id"));
        QVERIFY(controller.settings()->hasSavedAccount(uid));

        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(server, uid, &identity));
        const QString locked = identity.rustStorePath + QStringLiteral("/locked");
        QVERIFY(QDir().mkpath(locked));
        QFile keys(locked + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(keys.open(QIODevice::WriteOnly));
        keys.write("keys");
        keys.close();
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const auto unlock = qScopeGuard([&locked] {
            QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                              | QFileDevice::ExeOwner);
        });
        {
            QFile probe(locked + QStringLiteral("/probe"));
            if (probe.open(QIODevice::WriteOnly)) {
                probe.close();
                probe.remove();
                QSKIP("Permissions do not stop deletion here (running as root?).");
            }
        }

        controller.setLocalSessionFailure(QStringLiteral("existing_store_requires_restore"),
                                          uid, server);
        controller.removeAccount(uid);

        QVERIFY(!controller.settings()->hasSavedAccount(uid));
        QCOMPARE(controller.localSessionFailureReasonCode(),
                 QStringLiteral("removal_incomplete"));
        QCOMPARE(controller.localSessionFailureUserId(), uid);
        const QStringList left = controller.accountRemovalLeftovers();
        QVERIFY2(left.contains(identity.rustStorePath), qPrintable(left.join(QLatin1Char(','))));
        QVERIFY(QFileInfo::exists(keys.fileName()));

        controller.retryAccountRemoval();
        QCOMPARE(controller.localSessionFailureReasonCode(),
                 QStringLiteral("removal_incomplete"));

        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                  | QFileDevice::ExeOwner));
        controller.retryAccountRemoval();
        QCOMPARE(controller.localSessionFailureReasonCode(), QString());
        QVERIFY(controller.accountRemovalLeftovers().isEmpty());
        QVERIFY(!QFileInfo::exists(identity.rustStorePath));
        QVERIFY(!QFileInfo::exists(identity.accountRoot));
    }

    void aRetryNeverTouchesAnAccountThatSignedInAgain()
    {
        AppController controller(AppController::MockBackend);
        controller.settings()->setSecretStore(nullptr);
        const QString server = QStringLiteral("https://example.org");
        const QString uid = QStringLiteral("@kim:example.org");
        controller.settings()->saveSession(server, uid, QStringLiteral("DEVICEONE"),
                                           QStringLiteral("old-token"), QString(),
                                           QStringLiteral("oauth"),
                                           QStringLiteral("client-id"));
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(server, uid, &identity));
        const QString locked = identity.rustStorePath + QStringLiteral("/locked");
        QVERIFY(QDir().mkpath(locked));
        QFile keys(locked + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(keys.open(QIODevice::WriteOnly));
        keys.write("keys");
        keys.close();
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        const auto unlock = qScopeGuard([&locked] {
            QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                              | QFileDevice::ExeOwner);
        });
        {
            QFile probe(locked + QStringLiteral("/probe"));
            if (probe.open(QIODevice::WriteOnly)) {
                probe.close();
                probe.remove();
                QSKIP("Permissions do not stop deletion here (running as root?).");
            }
        }
        controller.setLocalSessionFailure(QStringLiteral("existing_store_requires_restore"),
                                          uid, server);
        controller.removeAccount(uid);
        QCOMPARE(controller.localSessionFailureReasonCode(),
                 QStringLiteral("removal_incomplete"));

        controller.settings()->saveSession(server, uid, QStringLiteral("DEVICETWO"),
                                           QStringLiteral("new-token"), QString(),
                                           QStringLiteral("oauth"),
                                           QStringLiteral("client-id"));
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                                                  | QFileDevice::ExeOwner));
        controller.retryAccountRemoval();
        QVERIFY2(QFileInfo::exists(identity.rustStorePath),
                 "a retry deleted the store of an account that signed in again");
        QVERIFY(controller.settings()->hasSavedAccount(uid));
    }

    void aCompleteRemovalClearsTheCard()
    {
        AppController controller(AppController::MockBackend);
        controller.settings()->setSecretStore(nullptr);
        const QString server = QStringLiteral("https://example.org");
        const QString uid = QStringLiteral("@jo:example.org");
        controller.settings()->saveSession(server, uid, QStringLiteral("DEVICEONE"),
                                           QStringLiteral("old-token"), QString(),
                                           QStringLiteral("oauth"),
                                           QStringLiteral("client-id"));
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(server, uid, &identity));
        QVERIFY(QDir().mkpath(identity.rustStorePath));

        controller.setLocalSessionFailure(QStringLiteral("existing_store_requires_restore"),
                                          uid, server);
        controller.removeAccount(uid);
        QCOMPARE(controller.localSessionFailureReasonCode(), QString());
        QVERIFY(controller.accountRemovalLeftovers().isEmpty());
        QVERIFY(!QFileInfo::exists(identity.rustStorePath));
    }

    void removingTheNeverConnectedAccountClearsAStaleErrorStatus()
    {
        AppController controller(AppController::MockBackend);
        controller.settings()->setSecretStore(nullptr);
        const QString server = QStringLiteral("https://example.org");
        const QString uid = QStringLiteral("@ivy:example.org");
        controller.settings()->saveSession(server, uid, QStringLiteral("DEVICEONE"),
                                           QStringLiteral("old-token"), QString(),
                                           QStringLiteral("oauth"),
                                           QStringLiteral("client-id"));
        QVERIFY(controller.settings()->hasSavedAccount(uid));

        auto *mock = qobject_cast<MockMatrixClient *>(
            controller.findChild<MatrixClient *>());
        QVERIFY(mock);
        mock->failNextRestoreForTest();
        QVERIFY(mock->restoreSession());
        QTRY_COMPARE(controller.connectionStatus(), QStringLiteral("Error"));
        QVERIFY(!mock->isLoggedIn());

        controller.removeAccount(uid);

        QVERIFY(!controller.settings()->hasSavedAccount(uid));
        QCOMPARE(controller.connectionStatus(), QStringLiteral("Not connected"));
    }

    void aForegroundResetRetriesARecordlessFailedCleanupAfterRestart()
    {
        const QString server = QStringLiteral("https://example.org");
        const QString uid = QStringLiteral("@alice:example.org");
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(server, uid, &identity));
        const QString locked = identity.rustStorePath
            + QStringLiteral("/locked");
        QVERIFY(QDir().mkpath(locked));
        QFile keys(locked + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(keys.open(QIODevice::WriteOnly));
        keys.write("keys");
        keys.close();
        QVERIFY(QFile::setPermissions(
            locked, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        {
            QFile probe(locked + QStringLiteral("/probe"));
            if (probe.open(QIODevice::WriteOnly)) {
                probe.close();
                probe.remove();
                QSKIP("Permissions do not stop deletion here (running as root?).");
            }
        }
        {
            AppController controller(AppController::MockBackend);
            controller.settings()->setSecretStore(nullptr);
            QVERIFY(controller.settings()->saveSession(
                server, uid, QStringLiteral("LOCKDEV"),
                QStringLiteral("lock-token"), QString(),
                QStringLiteral("password")));
            QSignalSpy login(controller.auth(), &AuthManager::loginSucceeded);
            controller.auth()->login(server, QStringLiteral("alice"),
                                     QStringLiteral("fixture-password"));
            QVERIFY(login.count() > 0 || login.wait(8000));
            QTRY_VERIFY(controller.loggedIn());
            QCOMPARE(controller.settings()->activeAccountUserId(), uid);

            auto *lock = controller.appLock();
            lock->setScryptLogNForTest(10);
            QSignalSpy enabled(lock, &AppLockController::operationFinished);
            lock->setPasscode(QStringLiteral("secret1"));
            QVERIFY(enabled.count() > 0 || enabled.wait(8000));
            QTRY_VERIFY(lock->enabled());
            lock->lockNow();
            QVERIFY(lock->locked());

            lock->resetForForgottenPasscode(QStringLiteral("SIGN OUT"));
            QTRY_VERIFY_WITH_TIMEOUT(!lock->resetInProgress(), 5000);
            QVERIFY(lock->locked());
            QVERIFY(lock->enabled());
            QVERIFY2(!controller.settings()->hasSavedAccount(uid),
                     "the foreground sign-out should remove the saved record");
            QVERIFY2(QFileInfo::exists(keys.fileName()),
                     "the test needs the locked file to survive cleanup");
            controller.settings()->flushPendingWrites();
        }

        QVERIFY(QFile::setPermissions(
            locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner
                        | QFileDevice::ExeOwner));
        AppController restarted(AppController::MockBackend);
        restarted.settings()->setSecretStore(nullptr);
        QVERIFY(restarted.appLock()->enabled());
        QVERIFY(restarted.appLock()->locked());
        restarted.appLock()->resetForForgottenPasscode(
            QStringLiteral("SIGN OUT"));
        QTRY_VERIFY_WITH_TIMEOUT(!restarted.appLock()->locked(), 5000);
        QVERIFY(!restarted.appLock()->enabled());
        QVERIFY(!QFileInfo::exists(identity.rustStorePath));
    }

    void aKeyringDeletionFailureAfterSuccessfulFileCleanupKeepsTheLock()
    {
        AppController controller(AppController::MockBackend);
        FailingSecretStore secrets;
        controller.settings()->setSecretStore(&secrets);
        const QString server = QStringLiteral("https://example.org");
        const QString uid = QStringLiteral("@ivy:example.org");
        QVERIFY(controller.settings()->saveSession(
            server, uid, QStringLiteral("KEYDEV"),
            QStringLiteral("key-token"), QString(),
            QStringLiteral("password")));
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(server, uid, &identity));
        QVERIFY(QDir().mkpath(identity.rustStorePath));
        QFile storeFile(identity.rustStorePath
                        + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(storeFile.open(QIODevice::WriteOnly));
        storeFile.write("keys");
        storeFile.close();

        auto *lock = controller.appLock();
        lock->setScryptLogNForTest(10);
        QSignalSpy enabled(lock, &AppLockController::operationFinished);
        lock->setPasscode(QStringLiteral("secret1"));
        QVERIFY(enabled.count() > 0 || enabled.wait(8000));
        QTRY_VERIFY(lock->enabled());
        lock->lockNow();
        QVERIFY(lock->locked());

        secrets.setFailClear(true);
        lock->resetForForgottenPasscode(QStringLiteral("SIGN OUT"));
        QTRY_VERIFY_WITH_TIMEOUT(!lock->resetInProgress(), 5000);
        QVERIFY(lock->locked());
        QVERIFY(lock->enabled());
        QVERIFY2(lock->resetError().contains(
                     QStringLiteral("local data could not be cleaned up")),
                 qPrintable(lock->resetError()));
        QVERIFY2(!QFileInfo::exists(identity.rustStorePath),
                 "the files should have been removed before the keyring failed");
        QVERIFY(!controller.settings()->hasSavedAccount(uid));

        secrets.setFailClear(false);
        lock->resetForForgottenPasscode(QStringLiteral("SIGN OUT"));
        QTRY_VERIFY_WITH_TIMEOUT(!lock->locked(), 5000);
        QVERIFY(!lock->enabled());
    }
};

QTEST_MAIN(AccountRemovalRetryTest)
#include "AccountRemovalRetryTest.moc"
