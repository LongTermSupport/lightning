
#include "app/SettingsManager.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#ifdef ENABLE_RUST_SDK_BACKEND
#include "matrix/RustSdkMatrixClient.h"
#include "matrix_rust.h"
#endif

class RtcBridgePayloadTest : public QObject
{
    Q_OBJECT

#ifdef ENABLE_RUST_SDK_BACKEND
private:
    static QJsonObject publishedEvent(const QString &delayId,
                                      const QString &delayedCategory)
    {
        QJsonObject out;
        out.insert(QStringLiteral("type"),
                   QStringLiteral("rtc_membership_published"));
        out.insert(QStringLiteral("op_id"), 7);
        out.insert(QStringLiteral("lifecycle"), 1);
        out.insert(QStringLiteral("room_id"), QStringLiteral("!r:example.org"));
        out.insert(QStringLiteral("ok"), true);
        out.insert(QStringLiteral("indeterminate"), false);
        out.insert(QStringLiteral("category"), QString());
        out.insert(QStringLiteral("event_id"), QStringLiteral("$evt"));
        out.insert(QStringLiteral("delay_id"), delayId);
        out.insert(QStringLiteral("delayed_category"), delayedCategory);
        return out;
    }

    static QJsonObject takeRustEvent(void *handle)
    {
        char *raw = mx_rust_poll_event(handle);
        if (!raw)
            return {};
        const QByteArray bytes(raw);
        mx_rust_free_cstring(raw);
        return QJsonDocument::fromJson(bytes).object();
    }

    class LoopbackHomeserver
    {
    public:
        bool listen()
        {
            QObject::connect(&m_server, &QTcpServer::newConnection, &m_server,
                             [this] {
                while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                    QObject::connect(socket, &QTcpSocket::readyRead, socket,
                                     [this, socket] { serve(socket); });
                    QObject::connect(socket, &QTcpSocket::disconnected, socket,
                                     &QObject::deleteLater);
                }
            });
            return m_server.listen(QHostAddress::LocalHost, 0);
        }

        QString baseUrl() const
        {
            return QStringLiteral("http://127.0.0.1:%1")
                .arg(m_server.serverPort());
        }

    private:
        static void reply(QTcpSocket *socket, int code, const QByteArray &body)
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
                const QList<QByteArray> lines =
                    buffer.left(headerEnd).split('\n');
                for (const QByteArray &raw : lines) {
                    const QByteArray line = raw.trimmed().toLower();
                    if (line.startsWith("content-length:"))
                        length = line.mid(15).trimmed().toLongLong();
                }
                if (buffer.size() < headerEnd + 4 + length)
                    return;
                const QByteArray path = lines.value(0).trimmed()
                                            .split(' ').value(1)
                                            .split('?').value(0);
                buffer.remove(0, headerEnd + 4 + length);
                if (path == "/_matrix/client/versions") {
                    reply(socket, 200,
                          R"({"versions":["v1.1","v1.11"],"unstable_features":{}})");
                } else if (path
                           == "/_matrix/client/v3/account/whoami") {
                    reply(socket, 200,
                          R"({"user_id":"@probe:localhost","device_id":"PROBEDEVICE"})");
                } else {
                    reply(socket, 404,
                          R"({"errcode":"M_UNRECOGNIZED","error":"not here"})");
                }
            }
        }

        QTcpServer m_server;
        QHash<QTcpSocket *, QByteArray> m_buffers;
    };
#endif

private slots:
    void aNamelessPickerReactionReachesRustValidation_data()
    {
        QTest::addColumn<QString>("emoji");
        QTest::newRow("generic-fox") << QString::fromUtf8("🦊");
        QTest::newRow("preset-thumbsup") << QString::fromUtf8("👍");
    }

    void aNamelessPickerReactionReachesRustValidation()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        QFETCH(QString, emoji);
        QTemporaryDir store;
        QVERIFY(store.isValid());
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_rustHandle = mx_rust_create(store.path().toUtf8().constData());
        QVERIFY(client.m_rustHandle);
        const auto cleanup = qScopeGuard([&] {
            mx_rust_destroy(client.m_rustHandle);
            client.m_rustHandle = nullptr;
        });
        const auto before = client.m_opCounter;
        QCOMPARE(client.rtcSendCallReaction(QStringLiteral("!r:example.org"),
                                           QStringLiteral("$membership"),
                                           emoji, QString()), 0ULL);
        QCOMPARE(client.m_opCounter, before + 1);
        client.rtcSendCallReaction(QStringLiteral("!r:example.org"),
                                   QStringLiteral("$membership"),
                                   QString(), QString());
        QCOMPARE(client.m_opCounter, before + 1);
#endif
    }

    void anUnknownCallPermissionIsNotReportedAsRefused()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::roomMembersReceived);
        QJsonObject event;
        event.insert(QStringLiteral("type"), QStringLiteral("room_members"));
        event.insert(QStringLiteral("op_id"), 9);
        event.insert(QStringLiteral("room_id"),
                     QStringLiteral("!r:example.org"));
        event.insert(QStringLiteral("ok"), true);
        event.insert(QStringLiteral("partial"), true);
        event.insert(QStringLiteral("own_can_publish_rtc_membership"),
                     QJsonValue(QJsonValue::Null));
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        QVariantMap snapshot = spy.takeFirst().at(2).toMap();
        QVERIFY2(!snapshot.contains(QStringLiteral("canPublishCallMembership")),
                 "an unknown permission crossed the bridge as a refusal");

        event.insert(QStringLiteral("own_can_publish_rtc_membership"), false);
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        snapshot = spy.takeFirst().at(2).toMap();
        QCOMPARE(snapshot.value(QStringLiteral("canPublishCallMembership")),
                 QVariant(false));
        event.insert(QStringLiteral("own_can_publish_rtc_membership"), true);
        client.handleRustEventForTest(event);
        snapshot = spy.takeFirst().at(2).toMap();
        QCOMPARE(snapshot.value(QStringLiteral("canPublishCallMembership")),
                 QVariant(true));
#endif
    }

    void widgetRowsKeepTheirStateKeyAcrossTheBridge()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::roomWidgetsReceived);
        QJsonArray discloses{ QStringLiteral("connection") };
        QJsonObject first;
        first.insert(QStringLiteral("id"), QStringLiteral("bounded-id"));
        first.insert(QStringLiteral("stateKey"), QStringLiteral("state-key-one"));
        first.insert(QStringLiteral("creator"), QStringLiteral("@a:example.org"));
        first.insert(QStringLiteral("kind"), QStringLiteral("jitsi"));
        first.insert(QStringLiteral("name"), QStringLiteral("Standup"));
        first.insert(QStringLiteral("url"), QStringLiteral("https://ok.example/a"));
        first.insert(QStringLiteral("refusal"), QString());
        first.insert(QStringLiteral("discloses"), discloses);
        QJsonObject second = first;
        second.insert(QStringLiteral("stateKey"), QStringLiteral("state-key-two"));
        QJsonArray widgets;
        widgets.append(first);
        widgets.append(second);
        QJsonObject event;
        event.insert(QStringLiteral("type"), QStringLiteral("room_widgets"));
        event.insert(QStringLiteral("op_id"), 13);
        event.insert(QStringLiteral("room_id"), QStringLiteral("!r:example.org"));
        event.insert(QStringLiteral("ok"), true);
        event.insert(QStringLiteral("can_manage"), true);
        event.insert(QStringLiteral("widgets"), widgets);
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        const QList<QVariant> args = spy.takeFirst();
        QCOMPARE(args.at(0).toULongLong(), 13ULL);
        QCOMPARE(args.at(1).toString(), QStringLiteral("!r:example.org"));
        QCOMPARE(args.at(2).toBool(), true);
        QCOMPARE(args.at(3).toBool(), true);
        const QVariantList rows = args.at(4).toList();
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("id")).toString(),
                 QStringLiteral("bounded-id"));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("id")).toString(),
                 QStringLiteral("bounded-id"));
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("stateKey")).toString(),
                 QStringLiteral("state-key-one"));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("stateKey")).toString(),
                 QStringLiteral("state-key-two"));
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("url")).toString(),
                 QStringLiteral("https://ok.example/a"));
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("url")).toString(),
                 QStringLiteral("https://ok.example/a"));
        QCOMPARE(rows.at(0).toMap().value(QStringLiteral("discloses")).toStringList(),
                 QStringList{ QStringLiteral("connection") });
        QCOMPARE(rows.at(1).toMap().value(QStringLiteral("discloses")).toStringList(),
                 QStringList{ QStringLiteral("connection") });
#endif
    }

    void theSendRedactAndMembershipAnswersSurviveTheBridge()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::roomMembersReceived);
        QJsonObject event;
        event.insert(QStringLiteral("type"), QStringLiteral("room_members"));
        event.insert(QStringLiteral("op_id"), 11);
        event.insert(QStringLiteral("room_id"),
                     QStringLiteral("!r:example.org"));
        event.insert(QStringLiteral("ok"), true);
        event.insert(QStringLiteral("partial"), true);
        event.insert(QStringLiteral("own_can_send_message"),
                     QJsonValue(QJsonValue::Null));
        event.insert(QStringLiteral("own_can_redact_other"),
                     QJsonValue(QJsonValue::Null));
        event.insert(QStringLiteral("own_membership"), QStringLiteral("joined"));
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        QVariantMap snapshot = spy.takeFirst().at(2).toMap();
        QVERIFY2(!snapshot.contains(QStringLiteral("canSendMessages")),
                 "an unknown send permission crossed as an answer");
        QVERIFY2(!snapshot.contains(QStringLiteral("canRedactOthers")),
                 "an unknown redaction permission crossed as an answer");
        QCOMPARE(snapshot.value(QStringLiteral("ownMembership")).toString(),
                 QStringLiteral("joined"));

        event.insert(QStringLiteral("own_can_send_message"), false);
        event.insert(QStringLiteral("own_can_redact_other"), true);
        client.handleRustEventForTest(event);
        snapshot = spy.takeFirst().at(2).toMap();
        QCOMPARE(snapshot.value(QStringLiteral("canSendMessages")), QVariant(false));
        QCOMPARE(snapshot.value(QStringLiteral("canRedactOthers")), QVariant(true));

        QJsonObject notJoined;
        notJoined.insert(QStringLiteral("type"), QStringLiteral("room_members"));
        notJoined.insert(QStringLiteral("op_id"), 12);
        notJoined.insert(QStringLiteral("room_id"),
                         QStringLiteral("!r:example.org"));
        notJoined.insert(QStringLiteral("ok"), false);
        notJoined.insert(QStringLiteral("category"), QStringLiteral("not_joined"));
        notJoined.insert(QStringLiteral("own_membership"), QStringLiteral("invited"));
        client.handleRustEventForTest(notJoined);
        snapshot = spy.takeFirst().at(2).toMap();
        QCOMPARE(snapshot.value(QStringLiteral("ok")), QVariant(false));
        QCOMPARE(snapshot.value(QStringLiteral("ownMembership")).toString(),
                 QStringLiteral("invited"));
#endif
    }

    void theOpenRoomFactsSurviveTheBridge()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::roomOwnPermissionsReceived);
        QJsonObject event;
        event.insert(QStringLiteral("type"),
                     QStringLiteral("room_own_permissions"));
        event.insert(QStringLiteral("op_id"), 21);
        event.insert(QStringLiteral("room_id"),
                     QStringLiteral("!r:example.org"));
        event.insert(QStringLiteral("own_membership"), QStringLiteral("joined"));
        event.insert(QStringLiteral("own_can_send_message"),
                     QJsonValue(QJsonValue::Null));
        event.insert(QStringLiteral("own_can_redact_other"),
                     QJsonValue(QJsonValue::Null));
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        QList<QVariant> args = spy.takeFirst();
        QCOMPARE(args.at(0).toULongLong(), 21ULL);
        QCOMPARE(args.at(1).toString(), QStringLiteral("!r:example.org"));
        QVariantMap facts = args.at(2).toMap();
        QVERIFY2(!facts.contains(QStringLiteral("canSendMessages")),
                 "an unknown send permission crossed as an answer");
        QVERIFY2(!facts.contains(QStringLiteral("canRedactOthers")),
                 "an unknown redaction permission crossed as an answer");
        QCOMPARE(facts.value(QStringLiteral("ownMembership")).toString(),
                 QStringLiteral("joined"));

        event.insert(QStringLiteral("own_can_send_message"), false);
        event.insert(QStringLiteral("own_can_redact_other"), true);
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        facts = spy.takeFirst().at(2).toMap();
        QCOMPARE(facts.value(QStringLiteral("canSendMessages")), QVariant(false));
        QCOMPARE(facts.value(QStringLiteral("canRedactOthers")), QVariant(true));

        event.insert(QStringLiteral("own_membership"), QStringLiteral("left"));
        event.insert(QStringLiteral("own_can_send_message"),
                     QJsonValue(QJsonValue::Null));
        event.insert(QStringLiteral("own_can_redact_other"),
                     QJsonValue(QJsonValue::Null));
        client.handleRustEventForTest(event);
        facts = spy.takeFirst().at(2).toMap();
        QCOMPARE(facts.value(QStringLiteral("ownMembership")).toString(),
                 QStringLiteral("left"));
        QVERIFY(!facts.contains(QStringLiteral("canSendMessages")));
#endif
    }

    void theOpenRoomModerationFactsSurviveTheBridge()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::roomOwnPermissionsReceived);
        QJsonObject event;
        event.insert(QStringLiteral("type"),
                     QStringLiteral("room_own_permissions"));
        event.insert(QStringLiteral("op_id"), 31);
        event.insert(QStringLiteral("room_id"),
                     QStringLiteral("!r:example.org"));
        event.insert(QStringLiteral("own_membership"), QStringLiteral("joined"));
        const QStringList keys = {"canKick",      "canBan",       "canUnban",
                                  "canInvite",    "canEditTopic", "canEditName"};
        const QStringList wire = {"own_can_kick",       "own_can_ban",
                                  "own_can_unban",      "own_can_invite",
                                  "own_can_edit_topic", "own_can_edit_name"};
        const QList<bool> values = {true, false, true, false, true, false};
        for (int i = 0; i < wire.size(); ++i)
            event.insert(wire.at(i), values.at(i));
        client.handleRustEventForTest(event);
        QCOMPARE(spy.count(), 1);
        QVariantMap facts = spy.takeFirst().at(2).toMap();
        for (int i = 0; i < keys.size(); ++i)
            QCOMPARE(facts.value(keys.at(i)), QVariant(values.at(i)));

        for (const QString &w : wire)
            event.insert(w, QJsonValue(QJsonValue::Null));
        client.handleRustEventForTest(event);
        facts = spy.takeFirst().at(2).toMap();
        for (const QString &key : keys)
            QVERIFY2(!facts.contains(key),
                     "an unknown moderation fact crossed as an answer");

        for (const QString &w : wire)
            event.remove(w);
        client.handleRustEventForTest(event);
        facts = spy.takeFirst().at(2).toMap();
        for (const QString &key : keys)
            QVERIFY(!facts.contains(key));
#endif
    }

    void aTypingSetNobodyRefreshesExpires()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_typingExpiryMs = 300;
        const QString room = QStringLiteral("!r:example.org");
        QJsonObject listed;
        listed.insert(QStringLiteral("id"), room);
        listed.insert(QStringLiteral("name"), QStringLiteral("Room"));
        QJsonObject rooms;
        rooms.insert(QStringLiteral("type"), QStringLiteral("rooms"));
        rooms.insert(QStringLiteral("rooms"), QJsonArray{listed});
        client.handleRustEventForTest(rooms);
        QJsonObject who;
        who.insert(QStringLiteral("user_id"), QStringLiteral("@alice:example.org"));
        QJsonObject typing;
        typing.insert(QStringLiteral("type"), QStringLiteral("typing_update"));
        typing.insert(QStringLiteral("room_id"), room);
        typing.insert(QStringLiteral("users"), QJsonArray{who});
        QSignalSpy changed(&client, &MatrixClient::typingChanged);

        client.handleRustEventForTest(typing);
        QCOMPARE(client.typingUsersFor(room).size(), 1);
        QTest::qWait(200);
        client.handleRustEventForTest(typing);
        QTest::qWait(200);
        QCOMPARE(client.typingUsersFor(room).size(), 1);
        const int before = changed.size();
        QTRY_VERIFY_WITH_TIMEOUT(client.typingUsersFor(room).isEmpty(), 2000);
        QVERIFY(changed.size() > before);
        typing.insert(QStringLiteral("users"), QJsonArray{});
        client.handleRustEventForTest(typing);
        QVERIFY(client.typingUsersFor(room).isEmpty());
#endif
    }

    void aFullRosterDropsTypistsWhoAreNoLongerJoined()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        const QString room = QStringLiteral("!r:example.org");
        QJsonObject listed;
        listed.insert(QStringLiteral("id"), room);
        listed.insert(QStringLiteral("name"), QStringLiteral("Room"));
        QJsonObject rooms;
        rooms.insert(QStringLiteral("type"), QStringLiteral("rooms"));
        rooms.insert(QStringLiteral("rooms"), QJsonArray{listed});
        client.handleRustEventForTest(rooms);

        auto user = [](const QString &id) {
            QJsonObject o;
            o.insert(QStringLiteral("user_id"), id);
            return o;
        };
        QJsonObject typing;
        typing.insert(QStringLiteral("type"), QStringLiteral("typing_update"));
        typing.insert(QStringLiteral("room_id"), room);
        typing.insert(QStringLiteral("users"),
                      QJsonArray{user(QStringLiteral("@alice:example.org")),
                                 user(QStringLiteral("@bob:example.org"))});
        client.handleRustEventForTest(typing);
        QCOMPARE(client.typingUsersFor(room).size(), 2);

        auto row = [](const QString &id, const QString &membership) {
            QJsonObject o;
            o.insert(QStringLiteral("user_id"), id);
            o.insert(QStringLiteral("membership"), membership);
            return o;
        };
        QJsonObject roster;
        roster.insert(QStringLiteral("type"), QStringLiteral("room_members"));
        roster.insert(QStringLiteral("op_id"), 21);
        roster.insert(QStringLiteral("room_id"), room);
        roster.insert(QStringLiteral("ok"), true);
        roster.insert(QStringLiteral("members"),
                      QJsonArray{row(QStringLiteral("@alice:example.org"),
                                     QStringLiteral("joined")),
                                 row(QStringLiteral("@bob:example.org"),
                                     QStringLiteral("banned"))});
        QSignalSpy typingSpy(&client, &MatrixClient::typingChanged);

        roster.insert(QStringLiteral("partial"), true);
        client.handleRustEventForTest(roster);
        QCOMPARE(client.typingUsersFor(room).size(), 2);
        roster.insert(QStringLiteral("partial"), false);
        roster.insert(QStringLiteral("truncated"), true);
        client.handleRustEventForTest(roster);
        QCOMPARE(client.typingUsersFor(room).size(), 2);
        QCOMPARE(typingSpy.count(), 0);

        roster.insert(QStringLiteral("truncated"), false);
        client.handleRustEventForTest(roster);
        QCOMPARE(client.typingUsersFor(room),
                 QStringList{QStringLiteral("@alice:example.org")});
        QCOMPARE(typingSpy.count(), 1);
#endif
    }

    void theJoinedCountAndJoinRuleReachTheRoom()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        const QString room = QStringLiteral("!r:example.org");
        QJsonObject listed;
        listed.insert(QStringLiteral("id"), room);
        listed.insert(QStringLiteral("member_count"), 1);
        listed.insert(QStringLiteral("active_member_count"), 2);
        listed.insert(QStringLiteral("join_rule"), QStringLiteral("invite"));
        QJsonObject rooms;
        rooms.insert(QStringLiteral("type"), QStringLiteral("rooms"));
        rooms.insert(QStringLiteral("rooms"), QJsonArray{listed});
        client.handleRustEventForTest(rooms);
        const QList<RoomInfo> all = client.rooms();
        QCOMPARE(all.size(), 1);
        QCOMPARE(all.first().joinedMemberCount, 1);
        QCOMPARE(all.first().activeMemberCount, 2);
        QCOMPARE(all.first().joinRule, QStringLiteral("invite"));
#endif
    }

    void theDelayedRefusalReasonSurvivesTheBridge()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::rtcMembershipPublished);
        client.handleRustEventForTest(
            publishedEvent(QString(), QStringLiteral("unrecognized")));
        QCOMPARE(spy.count(), 1);
        const QList<QVariant> args = spy.takeFirst();
        QCOMPARE(args.at(1).toBool(), true);
        QCOMPARE(args.at(3).toString(), QStringLiteral("$evt"));
        QVERIFY(args.at(4).toString().isEmpty());
        QCOMPARE(args.at(5).toString(), QStringLiteral("unrecognized"));
#endif
    }

    void theInconclusiveCountSurvivesTheBridge()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &RustSdkMatrixClient::cryptoBootstrapEvent);

        QJsonObject out;
        out.insert(QStringLiteral("type"),
                   QStringLiteral("crypto_bootstrap"));
        out.insert(QStringLiteral("kind"),
                   QStringLiteral("auto_key_recovery"));
        out.insert(QStringLiteral("state"), QStringLiteral("ok"));
        out.insert(QStringLiteral("count"), 1);
        out.insert(QStringLiteral("inconclusive"), 31);
        client.handleRustEventForTest(out);

        QCOMPARE(spy.count(), 1);
        const QList<QVariant> args = spy.takeFirst();
        QCOMPARE(args.at(0).toString(), QStringLiteral("auto_key_recovery"));
        QCOMPARE(args.at(1).toString(), QStringLiteral("ok"));
        QCOMPARE(args.at(2).toULongLong(), 1ULL);
        QCOMPARE(args.at(3).toULongLong(), 31ULL);
#endif
    }

    void anEventWithoutTheCountReportsZero()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &RustSdkMatrixClient::cryptoBootstrapEvent);

        QJsonObject out;
        out.insert(QStringLiteral("type"),
                   QStringLiteral("crypto_bootstrap"));
        out.insert(QStringLiteral("kind"), QStringLiteral("backup_state"));
        out.insert(QStringLiteral("state"), QStringLiteral("enabled"));
        client.handleRustEventForTest(out);

        QCOMPARE(spy.count(), 1);
        const QList<QVariant> args = spy.takeFirst();
        QCOMPARE(args.at(2).toULongLong(), 0ULL);
        QCOMPARE(args.at(3).toULongLong(), 0ULL);
#endif
    }

    void anArmedDelayedRetractionCarriesNoReason()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy spy(&client, &MatrixClient::rtcMembershipPublished);
        client.handleRustEventForTest(
            publishedEvent(QStringLiteral("delay-1"), QString()));
        QCOMPARE(spy.count(), 1);
        const QList<QVariant> args = spy.takeFirst();
        QCOMPARE(args.at(4).toString(), QStringLiteral("delay-1"));
        QVERIFY(args.at(5).toString().isEmpty());
#endif
    }

    void anUnsupportedProtocolIsRefusedOnceWithItsOperation()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        QTemporaryDir store;
        QVERIFY(store.isValid());
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_rustHandle = mx_rust_create(store.path().toUtf8().constData());
        QVERIFY(client.m_rustHandle);
        const auto cleanup = qScopeGuard([&] {
            mx_rust_destroy(client.m_rustHandle);
            client.m_rustHandle = nullptr;
        });
        QSignalSpy outcome(&client, &MatrixClient::rtcMembershipPublishOutcome);
        QSignalSpy published(&client, &MatrixClient::rtcMembershipPublished);

        const QString room = QStringLiteral("!r:example.org");
        const quint64 op = client.rtcPublishMembership(
            room, QString(), QStringLiteral("audio"), false, false,
            QStringLiteral("stable4143"));
        QVERIFY2(op != 0, "a refused start must still return the op it settles");

        QList<QJsonObject> outcomes;
        for (int i = 0; i < 64; ++i) {
            const QJsonObject next = takeRustEvent(client.m_rustHandle);
            if (next.isEmpty())
                break;
            if (next.value(QStringLiteral("type")).toString()
                == QLatin1String("rtc_membership_published"))
                outcomes.append(next);
        }
        QCOMPARE(outcomes.size(), 1);
        const QJsonObject event = outcomes.first();
        QCOMPARE(static_cast<quint64>(
                     event.value(QStringLiteral("op_id")).toDouble()),
                 op);
        QVERIFY(event.contains(QStringLiteral("lifecycle")));
        QCOMPARE(event.value(QStringLiteral("room_id")).toString(), room);
        QCOMPARE(event.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(event.value(QStringLiteral("category")).toString(),
                 QStringLiteral("unsupported_protocol"));
        QCOMPARE(event.value(QStringLiteral("indeterminate")).toBool(), false);

        const quint64 lifecycle = static_cast<quint64>(
            event.value(QStringLiteral("lifecycle")).toDouble());
        client.handleRustEventForTest(event);
        QCOMPARE(outcome.count(), 1);
        const QList<QVariant> outcomeArgs = outcome.takeFirst();
        QCOMPARE(outcomeArgs.at(0).toULongLong(), op);
        QCOMPARE(outcomeArgs.at(1).toULongLong(), lifecycle);
        QCOMPARE(outcomeArgs.at(2).toBool(), false);
        QCOMPARE(outcomeArgs.at(3).toBool(), false);
        QCOMPARE(outcomeArgs.at(4).toString(),
                 QStringLiteral("unsupported_protocol"));
        QCOMPARE(published.count(), 1);
        QCOMPARE(published.takeFirst().at(0).toULongLong(), op);
#endif
    }

    void anUnjoinedRoomIsRefusedOnceWithItsOperation()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        QTemporaryDir store;
        QVERIFY(store.isValid());
        LoopbackHomeserver homeserver;
        QVERIFY(homeserver.listen());

        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_rustHandle = mx_rust_create(store.path().toUtf8().constData());
        QVERIFY(client.m_rustHandle);
        const auto cleanup = qScopeGuard([&] {
            mx_rust_destroy(client.m_rustHandle);
            client.m_rustHandle = nullptr;
        });

        const QByteArray hs = homeserver.baseUrl().toUtf8();
        char *raw = mx_rust_restore(
            client.m_rustHandle, hs.constData(), "@probe:localhost",
            "PROBEDEVICE", "fake-access-token", "");
        const QString started = raw ? QString::fromUtf8(raw) : QString();
        if (raw)
            mx_rust_free_cstring(raw);
        QVERIFY2(started.isEmpty(), qPrintable(started));

        QElapsedTimer timer;
        timer.start();
        bool restored = false;
        QString failure;
        while (!restored && timer.elapsed() < 15000) {
            const QJsonObject event = takeRustEvent(client.m_rustHandle);
            if (event.isEmpty()) {
                QTest::qWait(20);
                continue;
            }
            const QString type = event.value(QStringLiteral("type")).toString();
            if (type == QLatin1String("login_ok"))
                restored = true;
            else if (type == QLatin1String("login_failed"))
                failure = event.value(QStringLiteral("message")).toString();
        }
        QVERIFY2(restored, qPrintable(failure));

        QSignalSpy outcome(&client, &MatrixClient::rtcMembershipPublishOutcome);
        QSignalSpy published(&client, &MatrixClient::rtcMembershipPublished);
        const quint64 op = client.rtcPublishMembership(
            QStringLiteral("!unjoined:localhost"), QString(),
            QStringLiteral("audio"), false, false, QString());
        QVERIFY2(op != 0, "a known-session refusal must return its operation");
        QCOMPARE(outcome.count(), 0);

        QJsonObject refusal;
        for (int i = 0; i < 64; ++i) {
            const QJsonObject next = takeRustEvent(client.m_rustHandle);
            if (next.isEmpty())
                break;
            if (next.value(QStringLiteral("type")).toString()
                == QLatin1String("rtc_membership_published")) {
                refusal = next;
                break;
            }
        }
        QVERIFY2(!refusal.isEmpty(), "the unjoined-room refusal was not queued");
        QCOMPARE(static_cast<quint64>(
                     refusal.value(QStringLiteral("op_id")).toDouble()),
                 op);
        QVERIFY(refusal.contains(QStringLiteral("lifecycle")));
        QCOMPARE(refusal.value(QStringLiteral("ok")).toBool(), false);
        QCOMPARE(refusal.value(QStringLiteral("category")).toString(),
                 QStringLiteral("not_joined"));
        QCOMPARE(refusal.value(QStringLiteral("indeterminate")).toBool(), false);

        const quint64 lifecycle = static_cast<quint64>(
            refusal.value(QStringLiteral("lifecycle")).toDouble());
        client.handleRustEventForTest(refusal);
        QCOMPARE(outcome.count(), 1);
        const QList<QVariant> outcomeArgs = outcome.takeFirst();
        QCOMPARE(outcomeArgs.at(0).toULongLong(), op);
        QCOMPARE(outcomeArgs.at(1).toULongLong(), lifecycle);
        QCOMPARE(outcomeArgs.at(2).toBool(), false);
        QCOMPARE(outcomeArgs.at(3).toBool(), false);
        QCOMPARE(outcomeArgs.at(4).toString(), QStringLiteral("not_joined"));
        QCOMPARE(published.count(), 1);
        QCOMPARE(published.takeFirst().at(0).toULongLong(), op);
#endif
    }

    void aBackendCompletionCarriesOneCorrelatedOutcome()
    {
#ifndef ENABLE_RUST_SDK_BACKEND
        QSKIP("needs the Rust backend");
#else
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy outcome(&client, &MatrixClient::rtcMembershipPublishOutcome);
        QSignalSpy published(&client, &MatrixClient::rtcMembershipPublished);

        QJsonObject event = publishedEvent(QString(), QString());
        event.insert(QStringLiteral("ok"), false);
        event.insert(QStringLiteral("category"), QStringLiteral("network"));
        event.insert(QStringLiteral("indeterminate"), true);
        client.handleRustEventForTest(event);

        QCOMPARE(outcome.count(), 1);
        const QList<QVariant> outcomeArgs = outcome.takeFirst();
        QCOMPARE(outcomeArgs.at(0).toULongLong(), 7ULL);
        QCOMPARE(outcomeArgs.at(1).toULongLong(), 1ULL);
        QCOMPARE(outcomeArgs.at(2).toBool(), false);
        QCOMPARE(outcomeArgs.at(3).toBool(), true);
        QCOMPARE(outcomeArgs.at(4).toString(), QStringLiteral("network"));
        QCOMPARE(published.count(), 1);
        QCOMPARE(published.takeFirst().at(0).toULongLong(), 7ULL);
#endif
    }
};

QTEST_MAIN(RtcBridgePayloadTest)
#include "RtcBridgePayloadTest.moc"
