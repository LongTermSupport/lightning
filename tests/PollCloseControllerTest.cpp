#include <QtTest/QtTest>

#include "app/SettingsManager.h"
#include "matrix/MockMatrixClient.h"
#include "models/PollCloseController.h"
#include "storage/AppDataPaths.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>

namespace {
const QString kUser = QStringLiteral("@alice:test.local");
const QString kRoom = QStringLiteral("!poll:test.local");
const QString kEvent = QStringLiteral("$poll:test.local");

TimelineEvent pollEvent(bool ended = false, bool redacted = false)
{
    TimelineEvent e;
    e.eventId = kEvent;
    e.roomId = kRoom;
    e.sender = kUser;
    e.type = TimelineEvent::Poll;
    e.pollQuestion = QStringLiteral("When?");
    e.pollEnded = ended;
    e.redacted = redacted;
    return e;
}
}

class PollCloseControllerTest : public QObject
{
    Q_OBJECT
    QTemporaryDir m_config;
    std::unique_ptr<SettingsManager> m_settings;
    std::unique_ptr<MockMatrixClient> m_client;
    std::unique_ptr<PollCloseController> m_close;
    qint64 m_now = 1800000000000;

    void setup(qint64 now = 1800000000000)
    {
        m_now = now;
        m_settings = std::make_unique<SettingsManager>();
        const QString slug = matrix::app_data::safeUserSlug(kUser);
        QSettings raw;
        raw.setValue(QStringLiteral("accounts/%1/userId").arg(slug), kUser);
        raw.setValue(QStringLiteral("accounts/%1/homeserver").arg(slug),
                     QStringLiteral("https://test.local"));
        raw.sync();
        m_client = std::make_unique<MockMatrixClient>();
        RoomInfo room;
        room.id = kRoom;
        room.membership = RoomInfo::Joined;
        m_client->addRoomForTest(room);
        m_client->appendEventForTest(kRoom, pollEvent());
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
    }
    void settle()
    {
        for (int i = 0; i < 20; ++i)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    QString beginBound(const QString &roomId, const QString &threadRootId,
                       qint64 closeAtMs, const QString &transactionId)
    {
        const QString token = m_close->beginPending(
            roomId, threadRootId, closeAtMs);
        m_close->bindPending(token, transactionId);
        return token;
    }
    void teardown()
    {
        m_close.reset();
        m_client.reset();
        m_settings.reset();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_config.isValid());
        qputenv("XDG_CONFIG_HOME", m_config.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("PollCloseControllerTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_config.path());
    }

    void init()
    {
        QSettings raw;
        raw.clear();
        raw.sync();
        QCoreApplication::processEvents();
    }

    void aDuePollIsEndedExactlyOnceAndRemoved()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollEndsForTest(), 1);
        QVERIFY(m_close->entries().isEmpty());
        m_close->checkNowForTest();
        QCOMPARE(m_client->pollEndsForTest(), 1);
        teardown();
    }

    void anAlreadyEndedPollIsNotEndedAgain()
    {
        setup();
        m_client->resetTimelineForTest(kRoom, {pollEvent(true)}, 0);
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollEndsForTest(), 0);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aRedactedPollOrALeftRoomRemovesTheEntry()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now + 1000);
        m_client->resetTimelineForTest(kRoom, {pollEvent(false, true)}, 0);
        m_client->appendEventForTest(kRoom, pollEvent(false, true));
        QVERIFY(m_close->entries().isEmpty());

        m_client->appendEventForTest(kRoom, pollEvent());
        m_close->schedule(kRoom, QString(), kEvent, m_now + 1000);
        m_client->setRoomMembershipForTest(kRoom, RoomInfo::Left);
        QVERIFY(m_close->entries().isEmpty());
        QCOMPARE(m_client->pollEndsForTest(), 0);
        teardown();
    }

    void aPendingCloseResolvesFromTheChangedEchoId()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        beginBound(kRoom, QString(), m_now + 1000, QStringLiteral("t1"));
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("t1");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent changed = pollEvent();
        changed.transactionId = QStringLiteral("t1");
        m_client->changeEventAtForTest(kRoom, 0, changed);
        QCOMPARE(m_close->entries().size(), 1);
        QCOMPARE(m_close->closeAt(kRoom, kEvent), m_now + 1000);
        QVERIFY(!m_settings->pollCloseSchedule(kUser).isEmpty());
        teardown();
    }

    void aScheduleSurvivesRestartWithAnEmptyRoomMirror()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now + 1000);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->setRoomMembershipForTest(kRoom, RoomInfo::Joined);
        QCOMPARE(m_close->entries().size(), 1);
        m_close.reset();
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
        QCOMPARE(m_close->entries().size(), 1);
        teardown();
    }

    void anUnknownCloseLookupKeepsTheSchedulePending()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 0);
        QCOMPARE(m_close->entries().size(), 1);
        m_client->setPollCloseStateForTest(
            kRoom, QString(), kEvent, MockMatrixClient::PollCloseState::Open);
        m_close->setNowForTest(m_now + 1000);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 1);
        QCOMPARE(m_client->pollEndsForTest(), 1);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aFailedCloseBacksOffInsteadOfRedispatchingEverySecond()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        quint64 op = m_client->lastPollEndOpForTest();
        QVERIFY(op != 0);
        const QString dispatch = m_client->lastPollEndTransactionForTest();
        m_client->finishPollEndInBackgroundForTest(op, false);
        settle();
        QCOMPARE(m_close->entries().size(), 1);
        int attempts = 1;
        for (int elapsed = 1000; elapsed <= 10000; elapsed += 1000) {
            m_close->setNowForTest(m_now + elapsed);
            m_close->checkNowForTest();
            settle();
            const quint64 nextOp = m_client->lastPollEndOpForTest();
            if (nextOp != op) {
                op = nextOp;
                ++attempts;
                QCOMPARE(m_client->lastPollEndTransactionForTest(), dispatch);
                m_client->finishPollEndInBackgroundForTest(op, false);
                settle();
            }
        }
        // Backoff 1s, 2s, 4s: retries at +1s, +3s, +7s within the window,
        // never one dispatch per 1s tick, and never stuck either.
        QVERIFY2(attempts >= 2 && attempts <= 4,
                 qPrintable(QStringLiteral("attempts=%1").arg(attempts)));
        QCOMPARE(m_close->entries().size(), 1);
        teardown();
    }

    void aSecondTimerTickDoesNotDuplicateAnInFlightClose()
    {
        setup();
        const QString second = QStringLiteral("$poll2:test.local");
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_close->schedule(kRoom, QString(), second, m_now - 1);
        m_client->setPollCloseStateForTest(
            kRoom, QString(), kEvent, MockMatrixClient::PollCloseState::Open);
        m_client->setPollCloseStateForTest(
            kRoom, QString(), second, MockMatrixClient::PollCloseState::Open);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        const quint64 op = m_client->lastPollEndOpForTest();
        QVERIFY(op != 0);
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 2);
        m_close->checkNowForTest();
        QCOMPARE(m_client->lastPollEndOpForTest(), op);
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 2);
        m_client->finishPollEndInBackgroundForTest(op, true);
        settle();
        teardown();
    }

    void anObservedEndRemovesTheEntryWithoutSending()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now + 1000);
        m_client->appendEventForTest(kRoom, pollEvent(true));
        QVERIFY(m_close->entries().isEmpty());
        QCOMPARE(m_client->pollEndsForTest(), 0);
        teardown();
    }

    void twoSameTextPollsClaimPendingClosesInSendOrder()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        beginBound(kRoom, QString(), m_now + 1000, QStringLiteral("t1"));
        beginBound(kRoom, QString(), m_now + 2000, QStringLiteral("t2"));
        m_client->resetTimelineForTest(kRoom, {}, 0);
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("t1");
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent first = pollEvent();
        first.eventId = QStringLiteral("$first:test.local");
        first.transactionId = QStringLiteral("t1");
        m_client->changeEventAtForTest(kRoom, 0, first);
        TimelineEvent echo2 = pollEvent();
        echo2.eventId.clear();
        echo2.status = TimelineEvent::Sending;
        echo2.transactionId = QStringLiteral("t2");
        m_client->appendEventPreservingIdForTest(kRoom, echo2);
        TimelineEvent second = pollEvent();
        second.eventId = QStringLiteral("$second:test.local");
        second.transactionId = QStringLiteral("t2");
        m_client->changeEventAtForTest(kRoom, 1, second);
        QCOMPARE(m_close->closeAt(kRoom, first.eventId), m_now + 1000);
        QCOMPARE(m_close->closeAt(kRoom, second.eventId), m_now + 2000);
        teardown();
    }

    void aPendingCloseDoesNotFollowAnotherAccount()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        beginBound(kRoom, QString(), m_now + 1000, QStringLiteral("tb"));
        const QString bob = QStringLiteral("@bob:test.local");
        m_client->setCurrentUserIdForTest(bob);
        m_close->setActiveUser(bob);
        m_client->setCurrentUserIdForTest(bob);
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.sender = bob;
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("tb");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent done = pollEvent();
        done.sender = bob;
        done.transactionId = QStringLiteral("tb");
        m_client->changeEventAtForTest(kRoom, 0, done);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aRefusedBackgroundEndKeepsTheEntryAndRetries()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_client->setEndPollInBackgroundResultForTest(false);
        m_close->checkNowForTest();
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 0);
        QCOMPARE(m_close->entries().size(), 1);
        QVERIFY(!m_settings->pollCloseSchedule(kUser).isEmpty());
        m_client->setEndPollInBackgroundResultForTest(true);
        m_close->setNowForTest(m_now + 1000);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 1);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aPendingCloseThatBecomesDueSendsOneEnd()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        beginBound(kRoom, QString(), m_now - 1, QStringLiteral("td"));
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("td");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent changed = pollEvent();
        changed.transactionId = QStringLiteral("td");
        m_client->changeEventAtForTest(kRoom, 0, changed);
        QCOMPARE(m_close->entries().size(), 1);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 1);
        QCOMPARE(m_client->pollEndsForTest(), 1);
        QVERIFY(m_close->entries().isEmpty());
        m_close->checkNowForTest();
        QCOMPARE(m_client->pollEndsForTest(), 1);
        teardown();
    }

    void anEchoBeforeTheCreateAckUsesTheStartedSubmission()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString token = m_close->beginPending(
            kRoom, QString(), m_now + 1000);
        QVERIFY(!token.isEmpty());
        QCOMPARE(m_close->pendingCount(), 1);
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("early");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent changed = pollEvent();
        changed.transactionId = QStringLiteral("early");
        m_client->changeEventAtForTest(kRoom, 0, changed);
        QVERIFY2(m_close->entries().isEmpty(),
                 "a pre-ack echo was claimed before its transaction was bound");
        QCOMPARE(m_close->pendingCount(), 1);
        m_close->bindPending(token, QStringLiteral("early"));
        QCOMPARE(m_close->closeAt(kRoom, kEvent), m_now + 1000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void aCancelledSubmissionDiscardsItsEchoAndEntry()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString token = m_close->beginPending(
            kRoom, QString(), m_now + 1000);
        m_close->cancelPending(token);
        QCOMPARE(m_close->pendingCount(), 0);
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("late");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent changed = pollEvent();
        changed.transactionId = QStringLiteral("late");
        m_client->changeEventAtForTest(kRoom, 0, changed);
        QVERIFY(m_close->entries().isEmpty());
        QCOMPARE(m_close->closeAt(kRoom, kEvent), qint64(0));
        teardown();
    }

    void anotherThreadOrPollDoesNotTakeThePendingClose()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString root = QStringLiteral("$thread:test.local");
        const QString otherRoot = QStringLiteral("$other:test.local");
        const QString token = m_close->beginPending(
            kRoom, root, m_now + 1000);
        QVERIFY(!token.isEmpty());
        m_close->bindPending(token, QStringLiteral("right"));
        TimelineEvent wrongThread = pollEvent();
        wrongThread.eventId.clear();
        wrongThread.threadRootId = otherRoot;
        wrongThread.status = TimelineEvent::Sending;
        wrongThread.transactionId = QStringLiteral("wrong");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, wrongThread);
        TimelineEvent wrongChanged = pollEvent();
        wrongChanged.threadRootId = otherRoot;
        wrongChanged.eventId = QStringLiteral("$wrong:test.local");
        wrongChanged.transactionId = QStringLiteral("wrong");
        m_client->changeEventAtForTest(kRoom, 0, wrongChanged);
        QCOMPARE(m_close->closeAt(kRoom, wrongChanged.eventId), qint64(0));
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.threadRootId = root;
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("right");
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent changed = pollEvent();
        changed.threadRootId = root;
        changed.eventId = QStringLiteral("$right:test.local");
        changed.transactionId = QStringLiteral("right");
        m_client->changeEventAtForTest(kRoom, 1, changed);
        QCOMPARE(m_close->closeAt(kRoom, changed.eventId), m_now + 1000);
        QCOMPARE(m_close->closeAt(kRoom, wrongChanged.eventId), qint64(0));
        teardown();
    }

    void aPreviouslySentIdenticalPollDoesNotTakeThePendingClose()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        beginBound(kRoom, QString(), m_now + 1000, QStringLiteral("new"));
        TimelineEvent old = pollEvent();
        old.eventId = QStringLiteral("$old:test.local");
        old.status = TimelineEvent::Sent;
        old.transactionId = QStringLiteral("old");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventForTest(kRoom, old);
        QCOMPARE(m_close->closeAt(kRoom, old.eventId), qint64(0));
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("new");
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent fresh = pollEvent();
        fresh.eventId = QStringLiteral("$new:test.local");
        fresh.transactionId = QStringLiteral("new");
        m_client->changeEventAtForTest(kRoom, 1, fresh);
        QCOMPARE(m_close->closeAt(kRoom, fresh.eventId), m_now + 1000);
        QCOMPARE(m_close->closeAt(kRoom, old.eventId), qint64(0));
        teardown();
    }

    void aStaleCompletionCannotRemoveANewDispatch()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        const quint64 staleOp = m_client->lastPollEndOpForTest();
        QVERIFY(staleOp != 0);
        const QString bob = QStringLiteral("@bob:test.local");
        m_close->setActiveUser(bob);
        m_client->setCurrentUserIdForTest(kUser);
        m_close->setActiveUser(kUser);
        QCOMPARE(m_close->entries().size(), 1);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        const quint64 freshOp = m_client->lastPollEndOpForTest();
        QVERIFY(freshOp != 0 && freshOp != staleOp);
        m_client->finishPollEndInBackgroundForTest(staleOp, true);
        settle();
        QCOMPARE(m_close->entries().size(), 1);
        m_client->finishPollEndInBackgroundForTest(freshOp, true);
        settle();
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aThreadedCloseKeepsItsRootAndRetryIdentity()
    {
        setup();
        const QString root = QStringLiteral("$thread:test.local");
        m_close->schedule(kRoom, root, kEvent, m_now - 1);
        m_client->setPollCloseStateForTest(
            kRoom, root, kEvent, MockMatrixClient::PollCloseState::Open);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        const QString dispatch = m_client->lastPollEndTransactionForTest();
        QCOMPARE(m_client->lastPollEndThreadForTest(), root);
        const quint64 op = m_client->lastPollEndOpForTest();
        m_client->finishPollEndInBackgroundForTest(op, false);
        settle();
        QCOMPARE(m_close->entries().size(), 1);
        m_close->setActiveUser(QStringLiteral("@reload:test.local"));
        m_close->setActiveUser(kUser);
        QCOMPARE(m_close->entries().size(), 1);
        m_client->deferPollEndInBackgroundForTest(false);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->lastPollEndTransactionForTest(), dispatch);
        QCOMPARE(m_client->lastPollEndThreadForTest(), root);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aDeferredFailureKeepsTheDispatchAndRetriesWithIt()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        const quint64 op = m_client->lastPollEndOpForTest();
        const QString dispatch = m_client->lastPollEndTransactionForTest();
        QVERIFY(op != 0 && !dispatch.isEmpty());
        QCOMPARE(m_close->entries().size(), 1);
        m_client->finishPollEndInBackgroundForTest(op, false);
        settle();
        QCOMPARE(m_close->entries().size(), 1);
        m_client->deferPollEndInBackgroundForTest(false);
        m_close->setNowForTest(m_now + 1000);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->lastPollEndTransactionForTest(), dispatch);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aRestartKeepsTheDispatchIdentityForRetry()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_client->deferPollEndInBackgroundForTest(true);
        m_close->checkNowForTest();
        const QString dispatch = m_client->lastPollEndTransactionForTest();
        QVERIFY(!dispatch.isEmpty());
        m_close.reset();
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
        QCOMPARE(m_close->entries().size(), 1);
        m_client->deferPollEndInBackgroundForTest(false);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->lastPollEndTransactionForTest(), dispatch);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void aRestartRearmsThePersistedSchedule()
    {
        setup();
        m_close->schedule(kRoom, QString(), kEvent, m_now - 1);
        m_close.reset();
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
        QCOMPARE(m_close->entries().size(), 1);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollEndsForTest(), 1);
        teardown();
    }

    void aThreadEchoDoesNotTakeARoomPendingClose()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString root = QStringLiteral("$thread:test.local");
        const QString token = m_close->beginPending(
            kRoom, QString(), m_now + 1000);
        QVERIFY(!token.isEmpty());
        TimelineEvent echo = pollEvent();
        echo.eventId.clear();
        echo.threadRootId = root;
        echo.status = TimelineEvent::Sending;
        echo.transactionId = QStringLiteral("thread");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventPreservingIdForTest(kRoom, echo);
        TimelineEvent changed = pollEvent();
        changed.eventId = QStringLiteral("$thread-poll:test.local");
        changed.threadRootId = root;
        changed.transactionId = QStringLiteral("thread");
        m_client->changeEventAtForTest(kRoom, 0, changed);
        QCOMPARE(m_close->closeAt(kRoom, changed.eventId), qint64(0));
        QVERIFY(m_close->entries().isEmpty());
        QCOMPARE(m_close->pendingCount(), 1);
        teardown();
    }

    void sameQuestionSubmissionsFollowTheirOwnEchoes()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString firstToken = m_close->beginPending(
            kRoom, QString(), m_now + 1000);
        const QString secondToken = m_close->beginPending(
            kRoom, QString(), m_now + 2000);
        QVERIFY(!firstToken.isEmpty() && !secondToken.isEmpty());
        m_close->bindPending(firstToken, QStringLiteral("txn-one"));
        m_close->bindPending(secondToken, QStringLiteral("txn-two"));
        m_client->resetTimelineForTest(kRoom, {}, 0);
        TimelineEvent secondEcho = pollEvent();
        secondEcho.eventId.clear();
        secondEcho.status = TimelineEvent::Sending;
        secondEcho.transactionId = QStringLiteral("txn-two");
        m_client->appendEventPreservingIdForTest(kRoom, secondEcho);
        TimelineEvent second = pollEvent();
        second.eventId = QStringLiteral("$second:test.local");
        second.transactionId = QStringLiteral("txn-two");
        m_client->changeEventAtForTest(kRoom, 0, second);
        TimelineEvent firstEcho = pollEvent();
        firstEcho.eventId.clear();
        firstEcho.status = TimelineEvent::Sending;
        firstEcho.transactionId = QStringLiteral("txn-one");
        m_client->appendEventPreservingIdForTest(kRoom, firstEcho);
        TimelineEvent first = pollEvent();
        first.eventId = QStringLiteral("$first:test.local");
        first.transactionId = QStringLiteral("txn-one");
        m_client->changeEventAtForTest(kRoom, 1, first);
        QCOMPARE(m_close->closeAt(kRoom, first.eventId), m_now + 1000);
        QCOMPARE(m_close->closeAt(kRoom, second.eventId), m_now + 2000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void aConfirmedEchoBeforeTheAckIsClaimedWhenBound()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString token = m_close->beginPending(
            kRoom, QString(), m_now + 1000);
        QVERIFY(!token.isEmpty());
        TimelineEvent confirmed = pollEvent();
        confirmed.eventId = QStringLiteral("$early:test.local");
        confirmed.transactionId = QStringLiteral("early");
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->appendEventForTest(kRoom, confirmed);
        QVERIFY(m_close->entries().isEmpty());
        m_close->bindPending(token, QStringLiteral("early"));
        QCOMPARE(m_close->closeAt(kRoom, confirmed.eventId), m_now + 1000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void aRestartChecksTheThreadTargetBeforeEnding()
    {
        setup();
        const QString endedRoot = QStringLiteral("$ended-thread:test.local");
        const QString redactedRoot = QStringLiteral("$redacted-thread:test.local");
        const QString openRoot = QStringLiteral("$open-thread:test.local");
        const QString ended = QStringLiteral("$ended-poll:test.local");
        const QString redacted = QStringLiteral("$redacted-poll:test.local");
        const QString open = QStringLiteral("$open-poll:test.local");
        m_close->schedule(kRoom, endedRoot, ended, m_now - 1);
        m_close->schedule(kRoom, redactedRoot, redacted, m_now - 1);
        m_close->schedule(kRoom, openRoot, open, m_now - 1);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->setPollCloseStateForTest(
            kRoom, endedRoot, ended,
            MockMatrixClient::PollCloseState::Closed);
        m_client->setPollCloseStateForTest(
            kRoom, redactedRoot, redacted,
            MockMatrixClient::PollCloseState::Closed);
        m_client->setPollCloseStateForTest(
            kRoom, openRoot, open, MockMatrixClient::PollCloseState::Open);
        m_close.reset();
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
        QCOMPARE(m_close->entries().size(), 3);
        m_close->checkNowForTest();
        settle();
        QCOMPARE(m_client->pollBackgroundEndsForTest(), 1);
        QCOMPARE(m_client->pollEndsForTest(), 1);
        QVERIFY(m_close->entries().isEmpty());
        teardown();
    }

    void preAckSameQuestionEchoesKeepTheirOwnTransactions()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString firstToken = m_close->beginPending(
            kRoom, QString(), m_now + 1000);
        const QString secondToken = m_close->beginPending(
            kRoom, QString(), m_now + 2000);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        TimelineEvent secondEcho = pollEvent();
        secondEcho.eventId.clear();
        secondEcho.status = TimelineEvent::Sending;
        secondEcho.transactionId = QStringLiteral("txn-two");
        m_client->appendEventPreservingIdForTest(kRoom, secondEcho);
        TimelineEvent firstEcho = pollEvent();
        firstEcho.eventId.clear();
        firstEcho.status = TimelineEvent::Sending;
        firstEcho.transactionId = QStringLiteral("txn-one");
        m_client->appendEventPreservingIdForTest(kRoom, firstEcho);
        TimelineEvent first = pollEvent();
        first.eventId = QStringLiteral("$first:test.local");
        first.transactionId = QStringLiteral("txn-one");
        m_client->appendEventForTest(kRoom, first);
        TimelineEvent second = pollEvent();
        second.eventId = QStringLiteral("$second:test.local");
        second.transactionId = QStringLiteral("txn-two");
        m_client->appendEventForTest(kRoom, second);
        QVERIFY2(m_close->entries().isEmpty(),
                 "an unbound same-question echo was claimed");
        QCOMPARE(m_close->pendingCount(), 2);
        m_close->bindPending(firstToken, QStringLiteral("txn-one"));
        m_close->bindPending(secondToken, QStringLiteral("txn-two"));
        QCOMPARE(m_close->closeAt(kRoom, first.eventId), m_now + 1000);
        QCOMPARE(m_close->closeAt(kRoom, second.eventId), m_now + 2000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void aQueuedCloseSurvivesRestartWhileTheTimelineStaysUnopened()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString token = beginBound(
            kRoom, QString(), m_now + 1000, QStringLiteral("queued"));
        QVERIFY(!token.isEmpty());
        QCOMPARE(m_close->pendingCount(), 1);
        const QString persisted = m_settings->pendingPollCloses(kUser);
        QVERIFY(!persisted.isEmpty());
        QVERIFY2(!persisted.contains(QStringLiteral("When?")),
                 "the pending close settings kept the poll question");
        QVERIFY2(!persisted.contains(QStringLiteral("Lunch?")),
                 "the pending close settings kept poll content");
        m_close.reset();
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
        QCOMPARE(m_close->pendingCount(), 1);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->emitPollCreateSettledForTest(
            QStringLiteral("queued"), kRoom,
            QStringLiteral("$queued:test.local"));
        QCOMPARE(m_close->closeAt(kRoom, QStringLiteral("$queued:test.local")),
                 m_now + 1000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void aRoomChangeBeforeTheAckStillSchedulesTheClose()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString token = beginBound(
            kRoom, QString(), m_now + 1000, QStringLiteral("moved"));
        QVERIFY(!token.isEmpty());
        m_client->resetTimelineForTest(kRoom, {}, 0);
        m_client->emitPollCreateSettledForTest(
            QStringLiteral("moved"), kRoom,
            QStringLiteral("$moved:test.local"));
        QCOMPARE(m_close->closeAt(kRoom, QStringLiteral("$moved:test.local")),
                 m_now + 1000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void aRecoveredSettledCloseSurvivesRestart()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        const QString token = beginBound(
            kRoom, QStringLiteral("$thread:test.local"), m_now + 1000,
            QStringLiteral("queued"));
        QVERIFY(!token.isEmpty());
        const auto saved = QJsonDocument::fromJson(
            m_settings->pendingPollCloses(kUser).toUtf8()).array();
        QCOMPARE(saved.size(), 1);
        auto legacy = saved.at(0).toObject();
        legacy.insert(QStringLiteral("matchKey"), QStringLiteral("old-content-key"));
        m_settings->setPendingPollCloses(
            kUser, QString::fromUtf8(QJsonDocument(QJsonArray{legacy}).toJson()));
        m_close.reset();
        m_close = std::make_unique<PollCloseController>();
        m_close->setClient(m_client.get());
        m_close->setSettings(m_settings.get());
        m_close->setActiveUser(kUser);
        m_close->setNowForTest(m_now);
        QCOMPARE(m_close->pendingCount(), 1);
        m_client->resetTimelineForTest(kRoom, {}, 0);
        const QString older = QStringLiteral("$older:test.local");
        const QString recovered = QStringLiteral("$recovered:test.local");
        m_client->emitPollCreateRecoveredForTest(
            QStringLiteral("old-content-key"), kRoom, older, kUser);
        m_client->emitPollCreateRecoveredForTest(
            QStringLiteral("older-send"), kRoom, older, kUser);
        m_client->emitPollCreateRecoveredForTest(
            QString(), kRoom, older, kUser);
        m_client->emitPollCreateRecoveredForTest(
            QStringLiteral("queued"), QStringLiteral("!other:test.local"), older, kUser);
        m_client->emitPollCreateRecoveredForTest(
            QStringLiteral("queued"), kRoom, older, QStringLiteral("@other:test.local"));
        QCOMPARE(m_close->pendingCount(), 1);
        QVERIFY(m_close->entries().isEmpty());

        m_client->emitPollCreateRecoveredForTest(
            QStringLiteral("queued"), kRoom, recovered, kUser);
        QCOMPARE(m_close->closeAt(kRoom, recovered), m_now + 1000);
        QCOMPARE(m_close->pendingCount(), 0);
        m_client->emitPollCreateRecoveredForTest(
            QStringLiteral("queued"), kRoom, recovered, kUser);
        QCOMPARE(m_close->entries().size(), 1);
        m_close->reload();
        QCOMPARE(m_close->closeAt(kRoom, recovered), m_now + 1000);
        QCOMPARE(m_close->pendingCount(), 0);
        teardown();
    }

    void accountRemovalDeletesTheScheduleKey()
    {
        setup();
        m_client->setCurrentUserIdForTest(kUser);
        m_close->schedule(kRoom, QString(), kEvent, m_now + 1000);
        beginBound(kRoom, QString(), m_now + 1000, QStringLiteral("removed"));
        QVERIFY(!m_settings->pollCloseSchedule(kUser).isEmpty());
        QVERIFY(!m_settings->pendingPollCloses(kUser).isEmpty());
        QVERIFY(m_settings->clearSessionForAccount(kUser));
        QVERIFY(m_settings->pollCloseSchedule(kUser).isEmpty());
        QVERIFY(m_settings->pendingPollCloses(kUser).isEmpty());
        teardown();
    }
};

QTEST_GUILESS_MAIN(PollCloseControllerTest)
#include "PollCloseControllerTest.moc"
