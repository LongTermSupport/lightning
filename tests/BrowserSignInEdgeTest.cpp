
#include "auth/OAuthCallbackServer.h"
#include "matrix/RustSdkMatrixClient.h"
#include "app/AppController.h"
#include "app/SettingsManager.h"
#include "auth/AuthManager.h"
#include "storage/AppDataPaths.h"
#include "storage/InMemorySecretStore.h"
#include "matrix_rust.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest/QtTest>

#include <chrono>

namespace {
class DiscoveryHomeserver : public QObject
{
    Q_OBJECT
public:
    bool offerSso = false;
    int loginDelayMs = 0;
    int logouts = 0;
    int tokenLoginDelayMs = 0;
    int tokenLogins = 0;
    QString lastLogoutAuthorization;
    QString tokenUser = QStringLiteral("@new:example.org");
    QString tokenDevice = QStringLiteral("NEWDEVICE");
    QString tokenAccess = QStringLiteral("new-access");
    QString tokenRefresh = QStringLiteral("new-refresh");

    quint16 listen()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this,
                        [this, socket] { serve(socket); });
                connect(socket, &QTcpSocket::disconnected, socket,
                        &QObject::deleteLater);
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0) ? m_server.serverPort() : 0;
    }

private:
    void reply(QTcpSocket *socket, int code, const QByteArray &body)
    {
        socket->write("HTTP/1.1 " + QByteArray::number(code) + " X\r\n"
                      "Content-Type: application/json\r\n"
                      "Content-Length: " + QByteArray::number(body.size())
                      + "\r\n\r\n" + body);
    }

    void serve(QTcpSocket *socket)
    {
        QByteArray &buffer = m_buffers[socket];
        buffer += socket->readAll();
        for (;;) {
            const qsizetype headerEnd = buffer.indexOf("\r\n\r\n");
            if (headerEnd < 0)
                return;
            qsizetype length = 0;
            QByteArray authorization;
            const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
            for (const QByteArray &raw : lines) {
                const QByteArray line = raw.trimmed();
                const QByteArray lower = line.toLower();
                if (lower.startsWith("content-length:"))
                    length = lower.mid(15).trimmed().toLongLong();
                else if (lower.startsWith("authorization:"))
                    authorization = line.mid(14).trimmed();
            }
            if (buffer.size() < headerEnd + 4 + length)
                return;
            const QList<QByteArray> requestLine = lines.value(0).trimmed().split(' ');
            const QByteArray method = requestLine.value(0);
            const QByteArray path = requestLine.value(1).split('?').value(0);
            buffer.remove(0, headerEnd + 4 + length);
            if (method == "POST" && path == "/_matrix/client/v3/login") {
                ++tokenLogins;
                QTimer::singleShot(tokenLoginDelayMs, socket, [this, socket] {
                    const QJsonObject session{
                        { QStringLiteral("user_id"), tokenUser },
                        { QStringLiteral("device_id"), tokenDevice },
                        { QStringLiteral("access_token"), tokenAccess },
                        { QStringLiteral("refresh_token"), tokenRefresh },
                    };
                    reply(socket, 200,
                          QJsonDocument(session).toJson(QJsonDocument::Compact));
                });
            } else if (path == "/_matrix/client/versions") {
                reply(socket, 200, R"({"versions":["v1.1","v1.11"],"unstable_features":{}})");
            } else if (path == "/_matrix/client/v3/login" && offerSso) {
                QTimer::singleShot(loginDelayMs, socket, [this, socket] {
                    reply(socket, 200, R"({"flows":[{"type":"m.login.password"},)"
                                       R"({"type":"m.login.sso","identity_providers":)"
                                       R"([{"id":"oidc-example","name":"Example"}]}]})");
                });
            } else if (path == "/_matrix/client/v3/login") {
                reply(socket, 200, R"({"flows":[{"type":"m.login.password"}]})");
            } else if (path.contains("auth_metadata")) {
                const QString base =
                    QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort());
                const QByteArray metadata = QStringLiteral(
                    R"({"issuer":"%1/","authorization_endpoint":"%1/oauth2/authorize",)"
                    R"("token_endpoint":"%1/oauth2/token",)"
                    R"("registration_endpoint":"%1/oauth2/registration",)"
                    R"("revocation_endpoint":"%1/oauth2/revoke",)"
                    R"("response_types_supported":["code"],)"
                    R"("response_modes_supported":["query","fragment"],)"
                    R"("grant_types_supported":["authorization_code","refresh_token"],)"
                    R"("code_challenge_methods_supported":["S256"]})").arg(base).toUtf8();
                reply(socket, 200, metadata);
            } else if (path.startsWith("/oauth2/revoke")) {
                reply(socket, 404, R"({"errcode":"M_NOT_FOUND","error":"not here"})");
            } else if (path == "/_matrix/client/v3/logout") {
                ++logouts;
                lastLogoutAuthorization = QString::fromUtf8(authorization);
                reply(socket, 200, "{}");
            } else {
                reply(socket, 404, R"({"errcode":"M_UNRECOGNIZED","error":"not here"})");
            }
        }
    }

    QTcpServer m_server;
    QHash<QTcpSocket *, QByteArray> m_buffers;
};

class MarkerWatchingSecrets : public InMemorySecretStore
{
public:
    bool storeSecret(const QString &, const QString &, const QString &) override
    {
        ++writes;
        markerSeen = markerSeen || QSettings().contains(markerKey);
        return false;
    }

    QString markerKey;
    int writes = 0;
    bool markerSeen = false;
};

class CountingSecrets : public InMemorySecretStore
{
public:
    bool storeSecret(const QString &user, const QString &key,
                     const QString &value) override
    {
        ++writes;
        return InMemorySecretStore::storeSecret(user, key, value);
    }
    int writes = 0;
};
}

class BrowserSignInEdgeTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_CONFIG_HOME", (m_home.path() + QStringLiteral("/config")).toUtf8());
        qputenv("XDG_DATA_HOME", (m_home.path() + QStringLiteral("/data")).toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("browser-sign-in-edge-test"));
    }

    void aStoppedAttemptsDeadlineNeverCountsInTheNextOne()
    {
        OAuthCallbackServer server;
        server.setRequestDeadline(std::chrono::milliseconds(1));
        QVERIFY(server.listen());
        QTcpSocket silent;
        silent.connectToHost(server.serverAddress(), QUrl(server.redirectUri()).port());
        QTRY_COMPARE_WITH_TIMEOUT(server.pendingConnectionCount(), 1, 5000);
        QThread::msleep(30);
        server.stop();
        QVERIFY(server.listen());
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();
        QTest::ignoreMessage(
            QtInfoMsg,
            QRegularExpression(QStringLiteral(
                "sign-in callback listener closed outcome= stopped connections= 0 "
                "not-the-callback= 0 refused= 0 closed-silent= 0")));
        server.stop();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void aDiscoveryStartedFromTheAnswerToTheLastOneIsAnswered()
    {
        DiscoveryHomeserver homeserver;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        InMemorySecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        QSignalSpy discovered(&client, &MatrixClient::authMethodsDiscovered);
        bool askedAgain = false;
        connect(&client, &MatrixClient::authMethodsDiscovered, this,
                [&](const QString &) {
                    if (askedAgain)
                        return;
                    askedAgain = true;
                    client.discoverAuthMethods(hs);
                });
        client.discoverAuthMethods(hs);
        QTRY_VERIFY_WITH_TIMEOUT(discovered.size() >= 1, 30000);
        QVERIFY(askedAgain);
        QTRY_VERIFY2_WITH_TIMEOUT(discovered.size() >= 2, "the second discovery was never answered",
                                  30000);
        for (const QList<QVariant> &answer : std::as_const(discovered))
            QVERIFY(answer.at(1).toBool());
    }

    void theNamedSsoProvidersSurviveASignInStartedBeforeTheyArrive()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        homeserver.loginDelayMs = 1500;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        InMemorySecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        QSignalSpy providers(&client, &MatrixClient::ssoProvidersReceived);
        client.requestSsoProviders(hs);
        client.beginSsoLogin(hs, QString());
        QTRY_VERIFY2_WITH_TIMEOUT(!providers.isEmpty(),
                                  "the providers' answer was lost to the sign-in", 30000);
        QVERIFY(providers.first().at(1).toBool());
        const QVariantList named = providers.first().at(2).toList();
        QCOMPARE(named.size(), 1);
        QCOMPARE(named.first().toMap().value(QStringLiteral("id")).toString(),
                 QStringLiteral("oidc-example"));
        client.cancelSsoLogin();
    }

    void aRefusedBrowserSignInIsEndedAtTheServer()
    {
        DiscoveryHomeserver homeserver;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        InMemorySecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        const QString kai = QStringLiteral("@kai:example.org");
        settings.saveSession(hs, kai, QStringLiteral("OLDDEVICE"),
                             QStringLiteral("old-access"));
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, kai, &identity));
        QVERIFY(QDir().mkpath(identity.rustStorePath));

        RustSdkMatrixClient client(&settings);
        QVERIFY(client.ensureOAuthBootstrapHandle(hs));
        client.m_ssoHomeserver = hs;
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        client.completeSsoLogin(kai, QStringLiteral("NEWDEVICE"),
                                QStringLiteral("new-access"), QString());
        QVERIFY(!failed.isEmpty());
        QCOMPARE(settings.accountRecord(kai).value(QStringLiteral("deviceId")).toString(),
                 QStringLiteral("OLDDEVICE"));
        QTRY_COMPARE_WITH_TIMEOUT(homeserver.logouts, 1, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!client.m_revokeHandle, 10000);
    }

    void aBrowserSignInMarksItsStoreUnfinishedBeforeTheKeyringIsAsked()
    {
        DiscoveryHomeserver homeserver;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);
        const QString mira = QStringLiteral("@mira:example.org");
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, mira, &identity));

        MarkerWatchingSecrets secrets;
        secrets.markerKey = QStringLiteral("pendingSignIn/") + identity.slug
            + QStringLiteral("/storePath");
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        QVERIFY(client.ensureOAuthBootstrapHandle(hs));
        client.m_ssoHomeserver = hs;
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        client.completeSsoLogin(mira, QStringLiteral("NEWDEVICE"),
                                QStringLiteral("new-access"), QString());
        QVERIFY(!failed.isEmpty());
        QVERIFY(secrets.writes > 0);
        QVERIFY2(secrets.markerSeen,
                 "the store existed with no record and no pending sign-in marker");
        QTRY_COMPARE_WITH_TIMEOUT(homeserver.logouts, 1, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!client.m_revokeHandle, 10000);
    }

    void aRefusedSignInPageEndsTheAttemptInsteadOfWaiting()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        InMemorySecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        AuthManager auth(&client);
        QSignalSpy refused(&client, &MatrixClient::browserLaunchFailed);
        QSignalSpy failed(&auth, &AuthManager::loginFailed);
        QStringList stages;
        connect(&auth, &AuthManager::loginStageChanged, this,
                [&] { stages.append(auth.loginStage()); });

        auth.beginSsoLogin(hs, QString());
        QVERIFY(auth.browserLoginInProgress());
        QTRY_VERIFY_WITH_TIMEOUT(!refused.isEmpty(), 30000);
        QTRY_VERIFY2_WITH_TIMEOUT(!auth.browserLoginInProgress(),
                                  "the refused attempt was left waiting", 5000);
        QVERIFY(!auth.isLoggingIn());
        QVERIFY2(!stages.contains(QStringLiteral("waiting_for_browser")),
                 qPrintable(stages.join(QLatin1Char(','))));
        QCOMPARE(auth.loginStage(), QStringLiteral("idle"));
        QCOMPARE(failed.count(), 1);
        QVERIFY2(auth.lastError().contains(QStringLiteral("sign-in page")),
                 qPrintable(auth.lastError()));
        QVERIFY(auth.browserLoginUnavailable());
    }

    void aCancelledBrowserSignInBeforeTheCallbackLeavesNothingBehind()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);
        const QStringList rootsBefore =
            QDir(matrix::app_data::primaryRoot())
                .entryList(QDir::Dirs | QDir::NoDotAndDotDot);

        CountingSecrets secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);

        client.beginSsoLogin(hs, QString());
        QVERIFY(client.m_ssoInFlight);
        QVERIFY(client.m_ssoCallback);
        QVERIFY(client.m_ssoCallback->isListening());
        const QString redirect = client.m_ssoCallback->redirectUri();
        QVERIFY(!redirect.isEmpty());

        client.cancelSsoLogin();

        QCOMPARE(failed.count(), 1);
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("cancelled")),
                 qPrintable(failed.last().at(0).toString()));
        QVERIFY(!client.m_ssoInFlight);
        QVERIFY2(!client.m_ssoCallback,
                 "the callback listener outlived the cancelled attempt");
        QCOMPARE(secrets.writes, 0);
        QVERIFY(!settings.hasSession());
        QCOMPARE(QDir(matrix::app_data::primaryRoot())
                     .entryList(QDir::Dirs | QDir::NoDotAndDotDot),
                 rootsBefore);

        QTcpServer probe;
        QVERIFY2(probe.listen(QHostAddress::LocalHost, quint16(QUrl(redirect).port())),
                 "the cancelled attempt still holds its loopback port");
    }

    void aCancelledBrowserSignInAfterTheServerIssuedItEndsThatSession()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        homeserver.tokenLoginDelayMs = 2000;
        homeserver.tokenUser = QStringLiteral("@new:example.org");
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        CountingSecrets secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        const QString oldUser = QStringLiteral("@old:example.org");
        QVERIFY(settings.saveSession(hs, oldUser, QStringLiteral("OLDDEVICE"),
                                     QStringLiteral("old-access"),
                                     QStringLiteral("old-refresh"),
                                     QStringLiteral("oauth"),
                                     QStringLiteral("client-id")));
        matrix::app_data::AccountIdentity oldIdentity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, oldUser, &oldIdentity));
        QVERIFY(QDir().mkpath(oldIdentity.rustStorePath));
        QFile oldKeys(oldIdentity.rustStorePath
                      + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(oldKeys.open(QIODevice::WriteOnly));
        oldKeys.write("keys");
        oldKeys.close();
        const int writesBefore = secrets.writes;

        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        QSignalSpy succeeded(&client, &MatrixClient::loginSucceeded);
        QSignalSpy urlReady(&client, &MatrixClient::ssoBrowserUrlReady);

        client.beginSsoLogin(hs, QString());
        QVERIFY(client.m_ssoInFlight);
        QVERIFY(client.m_ssoCallback);
        QTRY_COMPARE_WITH_TIMEOUT(urlReady.count(), 1, 30000);
        const QUrl callback(client.m_ssoCallback->redirectUri());

        QTcpSocket browser;
        browser.connectToHost(callback.host(), quint16(callback.port()));
        QVERIFY(browser.waitForConnected(5000));
        browser.write("GET " + callback.path().toUtf8()
                      + "?loginToken=not-a-real-token HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        browser.flush();

        QTRY_COMPARE_WITH_TIMEOUT(homeserver.tokenLogins, 1, 30000);
        client.cancelSsoLogin();
        QCOMPARE(failed.count(), 1);
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("cancelled")),
                 qPrintable(failed.last().at(0).toString()));

        QTRY_COMPARE_WITH_TIMEOUT(homeserver.logouts, 1, 30000);
        QCOMPARE(homeserver.lastLogoutAuthorization,
                 QStringLiteral("Bearer ") + homeserver.tokenAccess);
        QVERIFY2(succeeded.isEmpty(), "a cancelled sign-in adopted an account");
        QVERIFY(!settings.hasSavedAccount(homeserver.tokenUser));
        matrix::app_data::AccountIdentity newIdentity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(
            hs, homeserver.tokenUser, &newIdentity));
        QVERIFY2(!QFileInfo::exists(newIdentity.rustStorePath),
                 "a cancelled sign-in left a store behind");
        QVERIFY(settings.accessTokenFor(homeserver.tokenUser).isEmpty());
        QCOMPARE(secrets.writes, writesBefore);

        QCOMPARE(settings.accountRecord(oldUser).value(QStringLiteral("deviceId")).toString(),
                 QStringLiteral("OLDDEVICE"));
        QCOMPARE(settings.accessTokenFor(oldUser), QStringLiteral("old-access"));
        QVERIFY(QFileInfo::exists(oldKeys.fileName()));
    }

    void aCancelledOAuthFinishEndsOnlyTheIssuedSession()
    {
        DiscoveryHomeserver homeserver;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);
        const QString oldUser = QStringLiteral("@old:example.org");
        const QString issuedUser = QStringLiteral("@issued-oauth:example.org");
        const QString clientId = QStringLiteral("client-id");

        CountingSecrets secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        QVERIFY(settings.saveSession(hs, oldUser, QStringLiteral("OLDDEVICE"),
                                     QStringLiteral("old-access"),
                                     QStringLiteral("old-refresh"),
                                     QStringLiteral("oauth"), clientId));
        matrix::app_data::AccountIdentity oldIdentity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, oldUser, &oldIdentity));
        QVERIFY(QDir().mkpath(oldIdentity.rustStorePath));
        QFile oldKeys(oldIdentity.rustStorePath
                      + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(oldKeys.open(QIODevice::WriteOnly));
        oldKeys.write("keys");
        oldKeys.close();
        const int writesBefore = secrets.writes;

        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        QSignalSpy succeeded(&client, &MatrixClient::loginSucceeded);
        QVERIFY(client.ensureOAuthBootstrapHandle(hs));
        client.m_oauthInFlight = true;
        client.m_oauthFinishing = true;
        client.m_oauthHomeserver = hs;

        client.cancelOAuthLogin();
        QCOMPARE(failed.count(), 1);
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("cancelled")),
                 qPrintable(failed.last().at(0).toString()));

        client.completeOAuthLogin(issuedUser, QStringLiteral("ISSUEDDEVICE"),
                                  clientId, QStringLiteral("issued-access"),
                                  QStringLiteral("issued-refresh"));
        client.m_pollTimer.stop();
        QTRY_VERIFY_WITH_TIMEOUT(client.m_revokeHandle != nullptr, 10000);
        QByteArray raw;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            char *event = mx_rust_poll_event(client.m_revokeHandle);
            if (!event)
                return false;
            raw = QByteArray(event);
            mx_rust_free_cstring(event);
            // An empty queue answers with an empty string, not a null pointer.
            return !raw.isEmpty();
        })(), 15000);
        const QJsonObject revocation = QJsonDocument::fromJson(raw).object();
        QCOMPARE(revocation.value(QStringLiteral("type")).toString(),
                 QStringLiteral("refused_sign_in_revoked"));
        QCOMPARE(revocation.value(QStringLiteral("category")).toString(),
                 QStringLiteral("refused"));
        QCOMPARE(homeserver.logouts, 0);
        QVERIFY2(succeeded.isEmpty(), "a cancelled OAuth finish emitted success");
        QVERIFY(!settings.hasSavedAccount(issuedUser));
        matrix::app_data::AccountIdentity issuedIdentity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, issuedUser, &issuedIdentity));
        QVERIFY(!QFileInfo::exists(issuedIdentity.rustStorePath));
        QCOMPARE(secrets.writes, writesBefore);
        QCOMPARE(settings.accountRecord(oldUser).value(QStringLiteral("deviceId")).toString(),
                 QStringLiteral("OLDDEVICE"));
        QCOMPARE(settings.accessTokenFor(oldUser), QStringLiteral("old-access"));
        QVERIFY(QFileInfo::exists(oldKeys.fileName()));
        client.releaseRevokeHandle();
    }

    void aCancelAfterAdoptionStartsEndsOnlyTheIssuedSession()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);
        const QString issuedAccess = QStringLiteral("issued-access");
        const QString issuedRefresh = QStringLiteral("issued-refresh");
        const QString user = QStringLiteral("@issued:example.org");
        const QString device = QStringLiteral("ISSUEDDEVICE");

        InMemorySecretStore secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        QSignalSpy succeeded(&client, &MatrixClient::loginSucceeded);
        QSignalSpy urlReady(&client, &MatrixClient::ssoBrowserUrlReady);

        client.beginSsoLogin(hs, QString());
        QVERIFY(client.m_ssoInFlight);
        QTRY_COMPARE_WITH_TIMEOUT(urlReady.count(), 1, 30000);

        // The handoff starts the asynchronous restore; cancel before the poll
        // timer can deliver its answer, then let that late answer arrive.
        client.completeSsoLogin(user, device, issuedAccess, issuedRefresh);
        QVERIFY2(failed.isEmpty(), "the handoff did not reach the restore");
        QVERIFY(succeeded.isEmpty());

        client.cancelSsoLogin();
        QCOMPARE(failed.count(), 1);
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("cancelled")),
                 qPrintable(failed.last().at(0).toString()));

        // Wait for the restore's late answer: it must be dropped and the
        // attempt's provisional record and store removed, never adopted.
        QTRY_VERIFY_WITH_TIMEOUT(!settings.hasSavedAccount(user), 30000);
        QVERIFY2(succeeded.isEmpty(), "a cancelled pending adoption emitted success");

        QTRY_COMPARE_WITH_TIMEOUT(homeserver.logouts, 1, 30000);
        QCOMPARE(homeserver.lastLogoutAuthorization,
                 QStringLiteral("Bearer ") + issuedAccess);
        QCOMPARE(failed.count(), 1);
        QVERIFY2(succeeded.isEmpty(), "a cancelled pending adoption emitted success");
        QVERIFY(!settings.hasSavedAccount(user));
        QVERIFY(settings.accessTokenFor(user).isEmpty());
        QVERIFY(settings.refreshTokenFor(user).isEmpty());
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, user, &identity));
        QVERIFY2(!QFileInfo::exists(identity.rustStorePath),
                 "a cancelled pending adoption kept its store");
        client.releaseRevokeHandle();
    }

    void aCancelledSsoExchangeKeepsItsHandleFromANewOAuthStart()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        homeserver.tokenLoginDelayMs = 2000;
        homeserver.tokenUser = QStringLiteral("@new:example.org");
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        CountingSecrets secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        const QString oldUser = QStringLiteral("@old:example.org");
        QVERIFY(settings.saveSession(hs, oldUser, QStringLiteral("OLDDEVICE"),
                                     QStringLiteral("old-access"),
                                     QStringLiteral("old-refresh"),
                                     QStringLiteral("oauth"),
                                     QStringLiteral("client-id")));
        matrix::app_data::AccountIdentity oldIdentity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, oldUser, &oldIdentity));
        QVERIFY(QDir().mkpath(oldIdentity.rustStorePath));
        QFile oldKeys(oldIdentity.rustStorePath
                      + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(oldKeys.open(QIODevice::WriteOnly));
        oldKeys.write("keys");
        oldKeys.close();
        const int writesBefore = secrets.writes;

        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        QSignalSpy succeeded(&client, &MatrixClient::loginSucceeded);
        QSignalSpy ssoUrl(&client, &MatrixClient::ssoBrowserUrlReady);
        QSignalSpy oauthUrl(&client, &MatrixClient::oauthBrowserUrlReady);

        client.beginSsoLogin(hs, QString());
        QTRY_COMPARE_WITH_TIMEOUT(ssoUrl.count(), 1, 30000);
        const QUrl callback(client.m_ssoCallback->redirectUri());
        QTcpSocket browser;
        browser.connectToHost(callback.host(), quint16(callback.port()));
        QVERIFY(browser.waitForConnected(5000));
        browser.write("GET " + callback.path().toUtf8()
                      + "?loginToken=not-a-real-token HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        browser.flush();

        QTRY_COMPARE_WITH_TIMEOUT(homeserver.tokenLogins, 1, 30000);
        client.cancelSsoLogin();
        QCOMPARE(failed.count(), 1);

        client.beginOAuthLogin(hs);
        QCOMPARE(failed.count(), 2);
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("still ending")),
                 qPrintable(failed.last().at(0).toString()));
        QVERIFY(!client.m_oauthInFlight);
        QCOMPARE(oauthUrl.count(), 0);

        QTRY_COMPARE_WITH_TIMEOUT(homeserver.logouts, 1, 30000);
        QCOMPARE(homeserver.lastLogoutAuthorization,
                 QStringLiteral("Bearer ") + homeserver.tokenAccess);
        QVERIFY(succeeded.isEmpty());
        QVERIFY(!settings.hasSavedAccount(homeserver.tokenUser));
        matrix::app_data::AccountIdentity newIdentity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(
            hs, homeserver.tokenUser, &newIdentity));
        QVERIFY2(!QFileInfo::exists(newIdentity.rustStorePath),
                 "a refused start left a store behind");
        QVERIFY(settings.accessTokenFor(homeserver.tokenUser).isEmpty());
        QCOMPARE(secrets.writes, writesBefore);
        QCOMPARE(settings.accountRecord(oldUser).value(QStringLiteral("deviceId")).toString(),
                 QStringLiteral("OLDDEVICE"));
        QCOMPARE(settings.accessTokenFor(oldUser), QStringLiteral("old-access"));
        QVERIFY(QFileInfo::exists(oldKeys.fileName()));
    }

    void aStartOfSsoIsRefusedWhileACancelledOAuthExchangeDrains()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        CountingSecrets secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        QSignalSpy ssoUrl(&client, &MatrixClient::ssoBrowserUrlReady);

        client.m_oauthInFlight = true;
        client.m_oauthFinishing = true;
        client.m_oauthCancelAfterFinish = true;
        client.beginSsoLogin(hs, QString());

        QCOMPARE(failed.count(), 1);
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("still ending")),
                 qPrintable(failed.last().at(0).toString()));
        QVERIFY(!client.m_ssoInFlight);
        QVERIFY(!client.m_ssoCallback);
        QCOMPARE(ssoUrl.count(), 0);

        client.m_oauthInFlight = false;
        client.m_oauthFinishing = false;
        client.m_oauthCancelAfterFinish = false;
    }

    void aRemovedAccountIsNotRecreatedWhenItsBrowserExchangeCompletes()
    {
        DiscoveryHomeserver homeserver;
        homeserver.offerSso = true;
        homeserver.tokenLoginDelayMs = 2000;
        const QString gone = QStringLiteral("@gone:example.org");
        homeserver.tokenUser = gone;
        homeserver.tokenAccess = QStringLiteral("gone-access");
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);

        CountingSecrets secrets;
        SettingsManager settings;
        settings.setSecretStore(&secrets);
        QVERIFY(settings.saveSession(hs, gone, QStringLiteral("OLDDEVICE"),
                                     QStringLiteral("old-access"),
                                     QStringLiteral("old-refresh"),
                                     QStringLiteral("oauth"),
                                     QStringLiteral("client-id")));
        matrix::app_data::AccountIdentity identity;
        QVERIFY(matrix::app_data::resolveAccountIdentity(hs, gone, &identity));
        QVERIFY(QDir().mkpath(identity.rustStorePath));
        QFile oldKeys(identity.rustStorePath
                      + QStringLiteral("/matrix-sdk-crypto.sqlite3"));
        QVERIFY(oldKeys.open(QIODevice::WriteOnly));
        oldKeys.write("keys");
        oldKeys.close();

        RustSdkMatrixClient client(&settings);
        QSignalSpy failed(&client, &MatrixClient::loginFailed);
        QSignalSpy succeeded(&client, &MatrixClient::loginSucceeded);
        QSignalSpy ssoUrl(&client, &MatrixClient::ssoBrowserUrlReady);

        client.beginSsoLogin(hs, QString());
        QTRY_COMPARE_WITH_TIMEOUT(ssoUrl.count(), 1, 30000);
        const QUrl callback(client.m_ssoCallback->redirectUri());
        QTcpSocket browser;
        browser.connectToHost(callback.host(), quint16(callback.port()));
        QVERIFY(browser.waitForConnected(5000));
        browser.write("GET " + callback.path().toUtf8()
                      + "?loginToken=not-a-real-token HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
        browser.flush();
        QTRY_COMPARE_WITH_TIMEOUT(homeserver.tokenLogins, 1, 30000);

        // The account is removed before the pending exchange can adopt it.
        QVERIFY(settings.clearSessionForAccount(gone));
        QVERIFY(secrets.clearAccountSecrets(gone));
        QVERIFY(matrix::app_data::removeAccountRustState(identity).ok());
        QVERIFY(!settings.hasSavedAccount(gone));
        QVERIFY(!QFileInfo::exists(identity.rustStorePath));
        const int writesAfterRemoval = secrets.writes;

        QTRY_COMPARE_WITH_TIMEOUT(homeserver.logouts, 1, 30000);
        QCOMPARE(homeserver.lastLogoutAuthorization,
                 QStringLiteral("Bearer ") + homeserver.tokenAccess);
        QVERIFY2(succeeded.isEmpty(), "a removed account's browser sign-in was adopted");
        QVERIFY(!failed.isEmpty());
        QVERIFY2(failed.last().at(0).toString().contains(QStringLiteral("removed")),
                 qPrintable(failed.last().at(0).toString()));
        QVERIFY2(!settings.hasSavedAccount(gone),
                 "the removed account's record was saved again");
        QVERIFY(settings.accessTokenFor(gone).isEmpty());
        QVERIFY2(!QFileInfo::exists(identity.rustStorePath),
                 "the removed account's store was recreated");
        QCOMPARE(secrets.writes, writesAfterRemoval);
    }

    void leavingTheSignInScreenCancelsTheBrowserSignIn()
    {
        DiscoveryHomeserver homeserver;
        const quint16 port = homeserver.listen();
        QVERIFY(port != 0);
        const QString hs = QStringLiteral("http://127.0.0.1:%1").arg(port);
        QCoreApplication::setApplicationName(QStringLiteral("browser-sign-in-abandon"));
        AppController app(AppController::RustBackend, false,
                          [](QObject *parent) -> std::unique_ptr<SecretStore> {
                              return std::make_unique<InMemorySecretStore>(parent);
                          });
        app.showLogin();
        app.auth()->beginSsoLogin(hs, QString());
        QVERIFY(app.auth()->browserLoginInProgress());
        app.showMain();
        QVERIFY(!app.auth()->browserLoginInProgress());
        QCOMPARE(app.currentScreen(), AppController::MainScreen);
    }

private:
    QTemporaryDir m_home;
};

QTEST_MAIN(BrowserSignInEdgeTest)
#include "BrowserSignInEdgeTest.moc"
