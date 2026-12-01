#include "support/LabsAppHarness.h"

#include "app/AppController.h"
#include "app/AutoMarkReadController.h"
#include "app/ConversationPane.h"
#include "app/PaneManager.h"
#include "app/SettingsManager.h"
#include "app/WorkspaceController.h"
#include "matrix/MockMatrixClient.h"
#include "models/MessageComposer.h"
#include "models/ReadReceiptCoordinator.h"
#include "models/TimelineModel.h"
#include "notifications/NotificationContextBuilder.h"

#include <QPointer>
#include <QQuickWindow>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace labstest;

namespace {
const QString kRoomA = QStringLiteral("!general:mock.local");
const QString kRoomB = QStringLiteral("!devs:mock.local");
const QString kRoomC = QStringLiteral("!dm-bob:mock.local");
const QString kRoomD = QStringLiteral("!space-team:mock.local");

QString firstThreadRoot(MockMatrixClient *mock, const QString &roomId)
{
    for (const TimelineEvent &event : mock->timeline(roomId)) {
        if (!event.threadRootId.isEmpty())
            return event.threadRootId;
    }
    return {};
}

QStringList paneBodies(ConversationPane *pane)
{
    QStringList out;
    TimelineModel *model = pane->timeline();
    for (int row = 0; row < model->rowCount(); ++row)
        out << model->index(row, 0).data(TimelineModel::BodyRole).toString();
    return out;
}
}

class PaneManagerTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        QVERIFY(m_dataHome.isValid());
        isolateSettings(m_configHome.path(), m_dataHome.path(),
                        "pane-manager-test");
    }

    void init() { clearSettings(); }

    void aSinglePaneKeepsTodaysCallSequence()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        mock->clearClientRequestLogForTest();
        app.setCurrentRoomId(kRoomB);
        const QStringList expected{ QStringLiteral("requestRoomOwnPermissions"),
                                    QStringLiteral("requestRoomMembers"),
                                    QStringLiteral("roomBridges") };
        QCOMPARE(mock->clientRequestLogForTest(), expected);
        app.setCurrentRoomId(QStringLiteral("invalid-room"));
        QCOMPARE(app.currentRoomId(), kRoomB);
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
    }

    void openInNewPaneOpensASecondViewAndFocusesIt()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        QVERIFY(first);
        QVERIFY(!paneBodies(first).isEmpty());

        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
        QCOMPARE(app.currentRoomId(), kRoomB);
        QCOMPARE(app.composer(), app.focusedPane()->composer());

        const QStringList views = mock->openRoomViews();
        QCOMPARE(views.size(), 2);
        QVERIFY(views.contains(kRoomA));
        QVERIFY(views.contains(kRoomB));

        QCOMPARE(first->roomId(), kRoomA);
        QCOMPARE(first->timeline()->roomId(), kRoomA);
        QVERIFY(paneBodies(first).contains(
            QStringLiteral("Welcome to the mock backend!")));
        ConversationPane *second = app.focusedPane();
        QCOMPARE(second->timeline()->roomId(), kRoomB);
        QVERIFY(!paneBodies(second).isEmpty());
        QVERIFY(paneBodies(second) != paneBodies(first));
    }

    void sendingFromAPaneTargetsItsRoomAndKeepsTheOtherDraft()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *second = app.focusedPane();
        QCOMPARE(second->roomId(), kRoomB);

        first->composer()->setText(QStringLiteral("draft for A"));
        second->composer()->setText(QStringLiteral("sent from B"));
        const int firstRows = first->timeline()->rowCount();

        second->composer()->send();
        QTRY_VERIFY_WITH_TIMEOUT(
            paneBodies(second).contains(QStringLiteral("sent from B")), 3000);
        QCOMPARE(first->timeline()->rowCount(), firstRows);
        QVERIFY(!paneBodies(first).contains(QStringLiteral("sent from B")));
        QCOMPARE(first->composer()->text(), QStringLiteral("draft for A"));

        app.panes()->focusPane(first->paneId());
        QCOMPARE(app.focusedPane(), first);
        QCOMPARE(app.composer(), first->composer());
        QCOMPARE(app.composer()->text(), QStringLiteral("draft for A"));
    }

    void focusChangeDoesNotReopenTimelines()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        const QStringList before = mock->openRoomViews();

        QVERIFY(app.panes()->focusPane(QStringLiteral("p1")));
        QCOMPARE(app.currentRoomId(), kRoomA);
        QVERIFY(app.panes()->focusPane(QStringLiteral("p2")));
        QCOMPARE(app.currentRoomId(), kRoomB);
        QTest::qWait(50);
        QCOMPARE(mock->openRoomViews(), before);
    }

    void setCurrentRoomIdOnAShownRoomFocusesItsPane()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        const QStringList before = mock->openRoomViews();

        app.panes()->focusPane(QStringLiteral("p1"));
        QCOMPARE(app.focusedPane()->paneId(), QStringLiteral("p1"));
        app.setCurrentRoomId(kRoomB);
        QCOMPARE(app.focusedPane()->paneId(), QStringLiteral("p2"));
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
        QCOMPARE(app.currentRoomId(), kRoomB);
        QCOMPARE(mock->openRoomViews(), before);
    }

    void aHiddenPaneSendsNoReceiptsAndReleasesItsView()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *second = app.focusedPane();
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);

        for (ConversationPane *pane : { first, second }) {
            pane->readReceipts()->setWindowActive(true);
            pane->readReceipts()->setNearBottom(true);
        }
        QSignalSpy firstReceipts(first->readReceipts(),
                                 &ReadReceiptCoordinator::receiptSent);
        QSignalSpy secondReceipts(second->readReceipts(),
                                  &ReadReceiptCoordinator::receiptSent);

        app.panes()->setRenderedPanes({ second->paneId() });
        QVERIFY(!app.panes()->isPaneVisible(first->paneId()));
        QCOMPARE(first->timeline()->rowCount(), 0);
        QVERIFY(!mock->openRoomViews().contains(kRoomA));
        QVERIFY(mock->openRoomViews().contains(kRoomB));

        first->readReceipts()->reevaluate();
        second->readReceipts()->reevaluate();
        QTRY_VERIFY_WITH_TIMEOUT(secondReceipts.count() >= 1, 3000);
        QTest::qWait(100);
        QCOMPARE(firstReceipts.count(), 0);

        app.panes()->setRenderedPanes(
            { first->paneId(), second->paneId() });
        QTRY_VERIFY_WITH_TIMEOUT(app.panes()->isPaneVisible(first->paneId()),
                                 3000);
        QTRY_VERIFY_WITH_TIMEOUT(first->timeline()->rowCount() > 0, 3000);
        QVERIFY(mock->openRoomViews().contains(kRoomA));
    }

    void backendViewsFollowVisiblePanesAcrossTwoOneZeroOne()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        QCOMPARE(mock->openRoomViews().size(), 2);
        QCOMPARE(app.panes()->focusedPaneId(), QStringLiteral("p2"));

        app.panes()->setRenderedPanes({ QStringLiteral("p1") });
        QCOMPARE(app.panes()->focusedPaneId(), QStringLiteral("p2"));
        QCOMPARE(mock->openRoomViews(), QStringList{ kRoomA });
        QCOMPARE(app.panes()->paneForId(QStringLiteral("p2"))->timeline()->rowCount(), 0);

        app.panes()->setRenderedPanes({});
        QVERIFY(mock->openRoomViews().isEmpty());

        app.panes()->setRenderedPanes({ QStringLiteral("p1") });
        QTRY_COMPARE_WITH_TIMEOUT(mock->openRoomViews(), QStringList{ kRoomA },
                                  3000);
        QCOMPARE(app.panes()->focusedPaneId(), QStringLiteral("p2"));
        QVERIFY(app.panes()->paneForId(QStringLiteral("p1"))->timeline()->rowCount() > 0);
        app.panes()->setRenderedPanes({ QStringLiteral("p1") });
        QCOMPARE(mock->openRoomViews(), QStringList{ kRoomA });

        app.panes()->setRenderedPanes(
            { QStringLiteral("p1"), QStringLiteral("p2") });
        QTRY_COMPARE_WITH_TIMEOUT(mock->openRoomViews().size(), 2, 3000);
    }

    void showingAThreadRoutesToItsRoomPaneAndSurvivesHiding()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *second = app.focusedPane();
        const QString root = firstThreadRoot(mock, kRoomA);
        QVERIFY(!root.isEmpty());

        app.showThread(kRoomA, root);
        QCOMPARE(app.focusedPane(), first);
        QCOMPARE(first->thread()->state(), ThreadController::Ready);
        QCOMPARE(first->thread()->rootEventId(), root);
        QVERIFY(!second->thread()->active());
        QCOMPARE(app.currentRoomId(), kRoomA);

        app.panes()->setRenderedPanes({ second->paneId() });
        QVERIFY(!first->thread()->active());
        app.panes()->setRenderedPanes(
            { first->paneId(), second->paneId() });
        QTRY_COMPARE_WITH_TIMEOUT(first->thread()->state(),
                                  ThreadController::Ready, 3000);
        QCOMPARE(first->thread()->rootEventId(), root);
        int shown = 0;
        for (ConversationPane *pane : app.panes()->panes()) {
            if (pane->thread()->active() && pane->thread()->rootEventId() == root)
                ++shown;
        }
        QCOMPARE(shown, 1);
    }

    void receiptCoordinatorsFollowTheMainWindowForEveryPane()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *second = app.focusedPane();

        QQuickWindow main;
        app.registerMainWindow(&main);
        main.resize(200, 200);
        main.show();
        main.requestActivate();
        if (!QTest::qWaitForWindowActive(&main))
            QSKIP("this platform plugin cannot activate windows");
        QTRY_VERIFY_WITH_TIMEOUT(first->readReceipts()->windowActive(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(second->readReceipts()->windowActive(), 3000);

        second->readReceipts()->setNearBottom(true);
        QSignalSpy sent(second->readReceipts(),
                        &ReadReceiptCoordinator::receiptSent);
        second->readReceipts()->reevaluate();
        QTRY_VERIFY_WITH_TIMEOUT(sent.count() >= 1, 3000);

        QQuickWindow pip;
        pip.resize(100, 100);
        pip.show();
        pip.requestActivate();
        if (!QTest::qWaitForWindowActive(&pip))
            QSKIP("this platform plugin cannot activate a second window");
        QTRY_VERIFY_WITH_TIMEOUT(!second->readReceipts()->windowActive(), 3000);
        const int before = sent.count();
        second->readReceipts()->reevaluate();
        QTest::qWait(100);
        QCOMPARE(sent.count(), before);
        pip.hide();

        main.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&main));
        QTRY_VERIFY_WITH_TIMEOUT(second->readReceipts()->windowActive(), 3000);
        app.panes()->setRenderedPanes({ first->paneId() });
        QVERIFY(!second->readReceipts()->timelineVisible());
        const int hiddenBefore = sent.count();
        second->readReceipts()->reevaluate();
        QTest::qWait(100);
        QCOMPARE(sent.count(), hiddenBefore);
    }

    void retargetingALatestPaneBindsStateToTheNewRoom()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        app.setActiveRoomAtLatest(true);
        app.setActiveRoomHydrating(true);
        QCOMPARE(app.panes()->visibleRoomsAtLatest(), QStringList{ kRoomA });

        const QList<TimelineEvent> other = mock->timeline(kRoomB);
        QVERIFY(!other.isEmpty());
        const QString anchor = other.last().eventId;
        app.pagination()->saveScrollAnchor(kRoomB, anchor, 4.0, false);

        app.setCurrentRoomId(kRoomB);
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
        QVERIFY(!app.activeRoomAtLatest());
        QVERIFY(!app.activeRoomHydrating());
        QVERIFY(app.panes()->visibleRoomsAtLatest().isEmpty());
        QVERIFY(app.pagination()->hasHistoricalScrollAnchor(kRoomB));
    }

    void focusSwitchKeepsEachPanesHydrationState()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *second = app.focusedPane();

        app.setActiveRoomHydrating(true);
        QVERIFY(app.activeRoomHydrating());
        app.panes()->focusPane(first->paneId());
        QVERIFY(!app.activeRoomHydrating());
        app.setActiveRoomHydrating(true);
        QVERIFY(app.activeRoomHydrating());
        app.panes()->focusPane(second->paneId());
        QVERIFY(app.activeRoomHydrating());
        app.setActiveRoomHydrating(false);
        QVERIFY(!app.activeRoomHydrating());
        app.panes()->focusPane(first->paneId());
        QVERIFY(app.activeRoomHydrating());
    }

    void notificationsAreSuppressedOnlyForVisiblePanesAtLatest()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        app.setActiveRoomAtLatest(true);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        app.setActiveRoomAtLatest(true);

        QCOMPARE(app.panes()->visibleRoomsAtLatest().size(), 2);
        for (const QString &room : { kRoomA, kRoomB }) {
            lightning::notifications::NotificationContextInputs in;
            in.roomId = room;
            in.eventId = QStringLiteral("$e");
            in.roomsVisibleAtLatest = app.panes()->visibleRoomsAtLatest();
            QVERIFY(lightning::notifications::NotificationContextBuilder::build(in)
                        .roomVisibleAtLatest);
        }

        app.panes()->setRenderedPanes({ app.focusedPane()->paneId() });
        QCOMPARE(app.panes()->visibleRoomsAtLatest(),
                 QStringList{ app.focusedPane()->roomId() });
        const QString hidden = app.focusedPane()->roomId() == kRoomA
            ? kRoomB : kRoomA;
        lightning::notifications::NotificationContextInputs in;
        in.roomId = hidden;
        in.eventId = QStringLiteral("$e");
        in.roomsVisibleAtLatest = app.panes()->visibleRoomsAtLatest();
        QVERIFY(!lightning::notifications::NotificationContextBuilder::build(in)
                     .roomVisibleAtLatest);
    }

    void singlePaneNotificationContextIsUnchanged()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);

        app.setActiveRoomAtLatest(true);
        auto contextFor = [&app](const QString &room) {
            lightning::notifications::NotificationContextInputs in;
            in.roomId = room;
            in.eventId = QStringLiteral("$e");
            in.currentRoomId = app.currentRoomId();
            in.roomsVisibleAtLatest = app.panes()->visibleRoomsAtLatest();
            return lightning::notifications::NotificationContextBuilder::build(in);
        };
        QCOMPARE(app.panes()->visibleRoomsAtLatest(), QStringList{ kRoomA });
        QVERIFY(contextFor(kRoomA).roomVisibleAtLatest);
        QVERIFY(!contextFor(kRoomB).roomVisibleAtLatest);

        app.setActiveRoomAtLatest(false);
        QVERIFY(app.panes()->visibleRoomsAtLatest().isEmpty());
        QVERIFY(!contextFor(kRoomA).roomVisibleAtLatest);
    }

    void autoMarkReadExcludesEveryPaneRoom()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        auto *autoMark = app.findChild<AutoMarkReadController *>();
        QVERIFY(autoMark);
        const QStringList excluded = autoMark->excludedRoomsForTest();
        QVERIFY(excluded.contains(kRoomA));
        QVERIFY(excluded.contains(kRoomB));
    }

    void fifthPaneAndSingleViewBackendsAreRefusedWithAReason()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        QVERIFY(app.workspaces()->canOpenPane());
        for (const QString &room : { kRoomB, kRoomC, kRoomD }) {
            const int before = app.panes()->rowCount();
            app.workspaces()->openInNewPane(room);
            QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), before + 1, 3000);
        }
        QCOMPARE(app.panes()->rowCount(), 4);
        QVERIFY(!app.workspaces()->canOpenPane());
        QVERIFY(!app.workspaces()->paneLimitReason().isEmpty());
        app.workspaces()->openInNewPane(QStringLiteral("!extra:mock.local"));
        QTest::qWait(100);
        QCOMPARE(app.panes()->rowCount(), 4);

        AppController single(AppController::MockBackend, false,
                             inMemoryKeyring());
        auto *mock = single.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        mock->setMaxRoomViewsForTest(1);
        QVERIFY(signIn(single, kAlice));
        QVERIFY(!single.workspaces()->canOpenPane());
        QCOMPARE(single.workspaces()->paneLimitReason(),
                 QStringLiteral("Side-by-side panes need the Matrix SDK backend."));
        single.workspaces()->openInNewPane(kRoomB);
        QTest::qWait(100);
        QCOMPARE(single.panes()->rowCount(), 1);
    }

    void aRoomPaneAndItsThreadPaneShareOneRoomView()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        const QString root = firstThreadRoot(mock, kRoomA);
        QVERIFY(!root.isEmpty());

        app.workspaces()->openInNewPane(kRoomA, root);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        QCOMPARE(mock->openRoomViews().size(), 1);
        QCOMPARE(mock->openRoomViews().first(), kRoomA);
        QCOMPARE(mock->openThreadViewsForTest().size(), 1);

        QVERIFY(app.workspaces()->closePane(app.focusedPane()->paneId()));
        QCOMPARE(app.panes()->rowCount(), 1);
        QVERIFY(mock->openRoomViews().contains(kRoomA));
        QVERIFY(mock->openThreadViewsForTest().isEmpty());
    }

    void movingAFocusedExtraPaneToRowZeroKeepsAliasesAndDrafts()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        ConversationPane *first = app.focusedPane();
        first->composer()->setText(QStringLiteral("draft for A"));
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *focused = app.focusedPane();
        QCOMPARE(focused->paneId(), QStringLiteral("p2"));
        focused->composer()->setText(QStringLiteral("draft for B"));

        QSignalSpy focusChanged(&app, &AppController::focusedPaneChanged);
        QVERIFY(app.workspaces()->movePane(QStringLiteral("p2"), -1));
        QCOMPARE(app.panes()->rowCount(), 2);
        QCOMPARE(app.panes()->index(0, 0).data(PaneManager::PaneRole)
                     .value<QObject *>(), static_cast<QObject *>(focused));
        QCOMPARE(app.panes()->index(0, 0).data(PaneManager::PaneIdRole).toString(),
                 QStringLiteral("p2"));
        QCOMPARE(app.panes()->index(1, 0).data(PaneManager::PaneRole)
                     .value<QObject *>(), static_cast<QObject *>(first));
        QCOMPARE(app.panes()->index(1, 0).data(PaneManager::PaneIdRole).toString(),
                 QStringLiteral("p1"));
        QCOMPARE(app.focusedPane(), focused);
        QCOMPARE(app.focusedPane()->paneId(), QStringLiteral("p2"));
        QCOMPARE(app.composer(), focused->composer());
        QCOMPARE(app.composer()->text(), QStringLiteral("draft for B"));
        QCOMPARE(first->composer()->text(), QStringLiteral("draft for A"));
        QCOMPARE(focusChanged.count(), 0);

        app.workspaces()->openInNewPane(kRoomC);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 3, 3000);
        QCOMPARE(app.panes()->paneForId(QStringLiteral("p1")), first);
        QCOMPARE(app.panes()->paneForId(QStringLiteral("p2")), focused);
        ConversationPane *inserted = app.panes()->paneForId(QStringLiteral("p3"));
        QVERIFY(inserted && inserted != first && inserted != focused);
        QCOMPARE(app.focusedPane(), inserted);
        QCOMPARE(first->roomId(), kRoomA);
        QCOMPARE(first->composer()->text(), QStringLiteral("draft for A"));
        QCOMPARE(focused->roomId(), kRoomB);
        QCOMPARE(focused->composer()->text(), QStringLiteral("draft for B"));
        QCOMPARE(inserted->roomId(), kRoomC);
    }

    void sizeUpdateKeepsAnUnchangedPanesHydrationAndLatestState()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        ConversationPane *second = app.focusedPane();
        app.setActiveRoomHydrating(true);
        app.setActiveRoomAtLatest(true);
        QVERIFY(app.panes()->paneHydrating(second->paneId()));
        QVERIFY(app.panes()->paneAtLatest(second->paneId()));

        app.workspaces()->setPaneSizes({ 0.6, 0.4 });
        QCOMPARE(app.panes()->rowCount(), 2);
        QCOMPARE(app.focusedPane(), second);
        QVERIFY(app.panes()->paneHydrating(second->paneId()));
        QVERIFY(app.panes()->paneAtLatest(second->paneId()));
        QVERIFY(app.activeRoomHydrating());
        QVERIFY(app.activeRoomAtLatest());
        QVERIFY(!app.panes()->paneHydrating(QStringLiteral("p1")));
        const double first = app.panes()->index(0, 0)
                                 .data(PaneManager::SizeRole).toDouble();
        QVERIFY(qAbs(first - 0.6) < 0.02);
    }

    void switchingWorkspacesReleasesTheInactiveOnesAndRestoresFocus()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
        const QString firstWorkspace = app.workspaces()->activeWorkspaceId();

        const QString other = app.workspaces()->createWorkspace(
            QStringLiteral("Other"));
        QVERIFY(!other.isEmpty());
        QCOMPARE(app.panes()->rowCount(), 1);
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
        QVERIFY(!mock->openRoomViews().contains(kRoomA));

        app.workspaces()->switchWorkspace(firstWorkspace);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(app.focusedPane()->paneId(),
                                  QStringLiteral("p2"), 3000);
        QCOMPARE(app.focusedPane()->roomId(), kRoomB);
        QCOMPARE(app.panes()->panes().at(0)->roomId(), kRoomA);
        QCOMPARE(app.panes()->panes().at(1)->roomId(), kRoomB);
        QVERIFY(mock->openRoomViews().contains(kRoomA));
        QVERIFY(mock->openRoomViews().contains(kRoomB));
    }

    void accountSwitchCarriesNoPaneOrActionAcross()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        auto *settings = app.settings();
        settings->saveSession(kHsOne, kAlice, QStringLiteral("ALICEDEV"),
                              QStringLiteral("alice-token"));
        settings->saveSession(kHsTwo, kBob, QStringLiteral("BOBDEV"),
                              QStringLiteral("bob-token"));
        QVERIFY(signIn(app, kAlice));
        app.setCurrentRoomId(kRoomA);
        app.workspaces()->openInNewPane(kRoomB);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);

        QPointer<ConversationPane> outgoing(app.panes()->panes().at(1));
        QVERIFY(outgoing);
        outgoing->composer()->setText(QStringLiteral("old account draft"));
        QVERIFY(outgoing->timeline()->rowCount() > 0);
        auto *mock = app.findChild<MockMatrixClient *>();
        QVERIFY(mock);
        const int sendsBefore = mock->property("roomTextSends").toInt();
        app.workspaces()->openInNewPane(kRoomC);
        app.switchToAccount(kBob);
        QVERIFY(outgoing);
        QCOMPARE(outgoing->roomId(), QString());
        QCOMPARE(outgoing->timeline()->rowCount(), 0);
        QVERIFY(outgoing->composer()->text().isEmpty());
        outgoing->composer()->setText(QStringLiteral("must not send"));
        outgoing->composer()->send();
        QCOMPARE(outgoing->timeline()->rowCount(), 0);
        QCOMPARE(mock->property("roomTextSends").toInt(), sendsBefore);
        QTRY_VERIFY_WITH_TIMEOUT(!app.accountSwitching(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(app.auth()->currentUserId(), kBob, 5000);
        QTest::qWait(100);
        QCOMPARE(app.panes()->rowCount(), 1);
        QVERIFY(app.focusedPane()->roomId() != kRoomA);
        QVERIFY(app.focusedPane()->roomId() != kRoomC);

        app.switchToAccount(kAlice);
        QTRY_VERIFY_WITH_TIMEOUT(!app.accountSwitching(), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(app.auth()->currentUserId(), kAlice, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
        QStringList rooms;
        for (ConversationPane *pane : app.panes()->panes())
            rooms << pane->roomId();
        QVERIFY(rooms.contains(kRoomA));
        QVERIFY(rooms.contains(kRoomB));
        QVERIFY(!rooms.contains(kRoomC));
    }

    void workspacesPersistDebouncedAndRestoreAfterRestart()
    {
        {
            AppController app(AppController::MockBackend, false,
                              inMemoryKeyring());
            QVERIFY(signIn(app, kAlice));
            app.setCurrentRoomId(kRoomA);
            app.workspaces()->openInNewPane(kRoomB);
            QTRY_COMPARE_WITH_TIMEOUT(app.panes()->rowCount(), 2, 3000);
            app.workspaces()->flushNow();
            app.settings()->setWorkspacesJson(kAlice, QByteArray());
            app.workspaces()->setPaneSizes({ 0.7, 0.3 });
            QVERIFY(app.settings()->workspacesJson(kAlice).isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(
                !app.settings()->workspacesJson(kAlice).isEmpty(), 4000);
            app.panes()->focusPane(QStringLiteral("p1"));
            app.workspaces()->flushNow();
        }

        AppController restored(AppController::MockBackend, false,
                               inMemoryKeyring());
        QVERIFY(signIn(restored, kAlice));
        QTRY_COMPARE_WITH_TIMEOUT(restored.panes()->rowCount(), 2, 5000);
        QCOMPARE(restored.panes()->focusedPaneId(), QStringLiteral("p1"));
        QCOMPARE(restored.panes()->panes().at(0)->roomId(), kRoomA);
        QCOMPARE(restored.panes()->panes().at(1)->roomId(), kRoomB);
        const double first = restored.panes()
            ->index(0, 0).data(PaneManager::SizeRole).toDouble();
        const double second = restored.panes()
            ->index(1, 0).data(PaneManager::SizeRole).toDouble();
        QVERIFY(qAbs(first - 0.7) < 0.02);
        QVERIFY(qAbs(second - 0.3) < 0.02);
    }

    void aNewerWorkspaceFileIsNotOverwrittenBeforeAUserChange()
    {
        AppController app(AppController::MockBackend, false, inMemoryKeyring());
        QVERIFY(signIn(app, kAlice));
        const QByteArray newer = R"({"v":2,"active":"w9","workspaces":[]})";
        app.settings()->setWorkspacesJson(kAlice, newer);
        app.workspaces()->loadForAccount(kAlice);
        QVERIFY(!app.workspaces()->isWritable());
        QTest::qWait(1300);
        QCOMPARE(app.settings()->workspacesJson(kAlice), newer);

        QVERIFY(!app.workspaces()->createWorkspace(QStringLiteral("Fresh"))
                    .isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(
            app.settings()->workspacesJson(kAlice).contains("\"v\":1"), 4000);
    }

private:
    bool signIn(AppController &app, const QString &userId)
    {
        if (!app.settings()->hasSavedAccount(userId)) {
            const QString hs = userId == kBob ? kHsTwo : kHsOne;
            const QString device = userId == kBob
                ? QStringLiteral("BOBDEV") : QStringLiteral("ALICEDEV");
            app.settings()->saveSession(hs, userId, device,
                                        QStringLiteral("test-token"));
        }
        app.switchToAccount(userId);
        if (!QTest::qWaitFor([&app, userId] {
                return !app.accountSwitching()
                    && app.auth()->currentUserId() == userId;
            }, 5000))
            return false;
        return true;
    }

    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;
};

QTEST_MAIN(PaneManagerTest)
#include "PaneManagerTest.moc"
