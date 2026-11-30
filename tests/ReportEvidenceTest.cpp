#include "app/ReportEvidence.h"
#include "matrix/MatrixClient.h"
#include "matrix/TimelineEvent.h"
#include "models/TimelineModel.h"

#include <QtTest/QtTest>

#include <algorithm>

namespace {

const QString kRoom = QStringLiteral("!room:example.org");
const QString kRoot = QStringLiteral("$root:example.org");
const QString kReply = QStringLiteral("$reply:example.org");

TimelineEvent textEvent(const QString &eventId, const QString &roomId,
                        const QString &body)
{
    TimelineEvent event;
    event.eventId = eventId;
    event.itemId = QStringLiteral("uid-") + eventId;
    event.roomId = roomId;
    event.sender = QStringLiteral("@bob:example.org");
    event.senderDisplayName = QStringLiteral("Bob");
    event.body = body;
    event.type = TimelineEvent::TextMessage;
    event.status = TimelineEvent::Sent;
    event.timestamp = QDateTime::fromMSecsSinceEpoch(1700000000000);
    return event;
}

class FakeClient : public MatrixClient
{
    Q_OBJECT
public:
    explicit FakeClient(QObject *parent = nullptr) : MatrixClient(parent) {}

    QHash<QString, QList<TimelineEvent>> timelines;

    void login(const QString &, const QString &, const QString &) override {}
    void logout() override { Q_EMIT loggedOut(); }
    bool restoreSession() override { return false; }
    bool isLoggedIn() const override { return true; }
    QString currentUserId() const override
    {
        return QStringLiteral("@me:example.org");
    }
    QString homeserverUrl() const override { return {}; }
    void startSync() override {}
    void stopSync() override {}
    ConnectionState connectionState() const override { return Syncing; }
    QList<RoomInfo> rooms() const override { return {}; }
    QList<TimelineEvent> timeline(const QString &roomId) const override
    {
        return timelines.value(roomId);
    }
    QString displayNameFor(const QString &, const QString &userId) const override
    {
        return userId;
    }
    QString avatarMxcFor(const QString &, const QString &) const override
    {
        return {};
    }
    QStringList typingUsersFor(const QString &) const override { return {}; }
    QUrl mediaDownloadUrl(const QString &) const override { return {}; }
    QUrl mediaThumbnailUrl(const QString &, int, int, bool) const override
    {
        return {};
    }
    void sendTextMessage(const QString &, const QString &) override {}
    void sendReply(const QString &, const QString &, const QString &) override {}
    void editMessage(const QString &, const QString &, const QString &) override {}
    void redactEvent(const QString &, const QString &, const QString &) override {}
    void toggleReaction(const QString &, const QString &, const QString &) override {}
    void sendTyping(const QString &, bool, int) override {}
    quint64 fetchUserProfile(const QString &) override { return 0; }
    void sendReadReceipt(const QString &, const QString &) override {}
    void sendImage(const QString &, const QString &) override {}
    void sendFile(const QString &, const QString &) override {}
    void loadOlderMessages(const QString &) override {}
    bool canPaginate(const QString &) const override { return false; }
    bool paginating(const QString &) const override { return false; }
    void retryFailedSend(const QString &, const QString &) override {}
    bool supportsCancelSend() const override { return false; }
    void cancelSend(const QString &, const QString &) override {}
};

}

class ReportEvidenceTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void aThreadReplyIsFoundInTheThreadModel()
    {
        FakeClient client;
        const QString threadId =
            MatrixClient::threadTimelineId(kRoom, kRoot);
        TimelineEvent root = textEvent(kRoot, threadId,
                                       QStringLiteral("thread root"));
        TimelineEvent reply = textEvent(kReply, threadId,
                                        QStringLiteral("thread reply"));
        reply.isEncrypted = true;
        reply.isDecrypted = true;
        client.timelines.insert(kRoom,
                                { textEvent(kRoot, kRoom,
                                            QStringLiteral("thread root")) });
        client.timelines.insert(threadId, { root, reply });

        TimelineModel main;
        main.setClient(&client);
        main.setRoomId(kRoom);
        TimelineModel thread;
        thread.setClient(&client);
        thread.setRoomId(threadId);

        const QList<ReportEvidenceItem> items =
            report::collectEvidence({ &main, &thread }, kRoom, kReply);
        const auto found = std::find_if(
            items.cbegin(), items.cend(), [](const ReportEvidenceItem &item) {
                return item.eventId == kReply;
            });
        QVERIFY2(found != items.cend(),
                 "the thread reply is missing from the evidence");
        QCOMPARE(found->permalink,
                 QStringLiteral("https://matrix.to/#/!room:example.org/"
                                "$reply:example.org"));
        QCOMPARE(found->text, QStringLiteral("thread reply"));
        QCOMPARE(found->preview, QStringLiteral("Bob: thread reply"));
        QVERIFY(found->encrypted);
        QVERIFY(found->includable);
    }

    void aMissingEventStillCarriesItsLink()
    {
        const QList<ReportEvidenceItem> items =
            report::collectEvidence({}, kRoom, QStringLiteral("$gone:example.org"));
        QCOMPARE(items.size(), 1);
        QCOMPARE(items.first().eventId, QStringLiteral("$gone:example.org"));
        QVERIFY2(!items.first().permalink.isEmpty(),
                 "a report without a link would send an empty message entry");
        QVERIFY(items.first().permalink.contains(
            QStringLiteral("$gone:example.org")));
        QVERIFY(items.first().permalink.startsWith(
            QStringLiteral("https://matrix.to/#/")));
    }
};

QTEST_MAIN(ReportEvidenceTest)
#include "ReportEvidenceTest.moc"
