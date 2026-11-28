#include <QtTest>

#include "app/RoomTabs.h"

using lightning::RoomTabs;

namespace {
QString room(int n) { return QStringLiteral("!r%1:x").arg(n); }
QString root(int n) { return QStringLiteral("$e%1:x").arg(n); }

RoomTabs opened(int n)
{
    RoomTabs tabs;
    for (int i = 1; i <= n; ++i)
        tabs.open({ room(i), {} });
    return tabs;
}
}

class RoomTabsTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void emptyListHasNoActiveTab()
    {
        RoomTabs tabs;
        QVERIFY(tabs.isEmpty());
        QCOMPARE(tabs.activeIndex(), -1);
        QCOMPARE(tabs.open({}), -1);
        QVERIFY(tabs.isEmpty());
    }

    void openingARoomAppendsAndSelectsIt()
    {
        RoomTabs tabs;
        QCOMPARE(tabs.open({ room(1), {} }), 0);
        QCOMPARE(tabs.open({ room(2), {} }), 1);
        QCOMPARE(tabs.activeIndex(), 1);
        QCOMPARE(tabs.activeTab().roomId, room(2));
    }

    void openingAnOpenRoomSelectsItWithoutDuplicating()
    {
        RoomTabs tabs = opened(3);
        tabs.select(0);
        QCOMPARE(tabs.open({ room(3), {} }), 2);
        QCOMPARE(tabs.count(), 3);
        QCOMPARE(tabs.activeIndex(), 2);
    }

    void aThreadTabIsDistinctFromItsRoomTab()
    {
        RoomTabs tabs;
        tabs.open({ room(1), {} });
        tabs.open({ room(1), root(9) });
        QCOMPARE(tabs.count(), 2);
        QCOMPARE(tabs.activeIndex(), 1);
        QCOMPARE(tabs.activeTab().rootEventId, root(9));
        tabs.open({ room(1), root(9) });
        QCOMPARE(tabs.count(), 2);
        QCOMPARE(tabs.activeIndex(), 1);
        tabs.open({ room(1), root(10) });
        QCOMPARE(tabs.count(), 3);
    }

    void theListIsBoundedAndKeepsTheNewestTab()
    {
        RoomTabs tabs = opened(RoomTabs::kMaxTabs);
        QCOMPARE(tabs.count(), RoomTabs::kMaxTabs);
        QCOMPARE(tabs.open({ room(99), {} }), RoomTabs::kMaxTabs - 1);
        QCOMPARE(tabs.count(), RoomTabs::kMaxTabs);
        QCOMPARE(tabs.activeTab().roomId, room(99));
        QCOMPARE(tabs.tabAt(0).roomId, room(2));
        QCOMPARE(RoomTabs::kMaxTabs, 8);
    }

    void theActiveTabSurvivesTheCapWhenItWasFirst()
    {
        RoomTabs tabs = opened(RoomTabs::kMaxTabs);
        tabs.select(0);
        tabs.open({ room(99), {} });
        QCOMPARE(tabs.count(), RoomTabs::kMaxTabs);
        QCOMPARE(tabs.activeTab().roomId, room(99));
        QCOMPARE(tabs.tabAt(0).roomId, room(1));
        QCOMPARE(tabs.tabAt(RoomTabs::kMaxTabs - 1).roomId, room(99));
    }

    void closingTheActiveTabSelectsItsRightNeighbourThenTheLeft()
    {
        RoomTabs tabs = opened(3);
        tabs.select(1);
        QCOMPARE(tabs.close(1), 1);
        QCOMPARE(tabs.count(), 2);
        QCOMPARE(tabs.activeTab().roomId, room(3));
        QCOMPARE(tabs.close(1), 0);
        QCOMPARE(tabs.activeTab().roomId, room(1));
        QCOMPARE(tabs.close(0), -1);
        QVERIFY(tabs.isEmpty());
    }

    void closingAnInactiveTabKeepsTheActiveOne()
    {
        RoomTabs tabs = opened(3);
        tabs.select(2);
        QCOMPARE(tabs.close(0), 1);
        QCOMPARE(tabs.activeTab().roomId, room(3));
        tabs.select(0);
        QCOMPARE(tabs.close(1), 0);
        QCOMPARE(tabs.activeTab().roomId, room(2));
    }

    void entriesRoundTripRoomsThreadsAndTheActiveIndex()
    {
        RoomTabs tabs;
        tabs.open({ room(1), {} });
        tabs.open({ room(2), root(7) });
        tabs.open({ room(3), {} });
        tabs.select(1);
        const RoomTabs restored =
            RoomTabs::fromEntries(tabs.toEntries(), tabs.activeIndex());
        QCOMPARE(restored.count(), 3);
        QCOMPARE(restored.tabAt(1).roomId, room(2));
        QCOMPARE(restored.tabAt(1).rootEventId, root(7));
        QCOMPARE(restored.activeIndex(), 1);
    }

    void malformedEntriesAreDroppedAndTheCapHolds()
    {
        QStringList entries{ QString(), room(1) + QChar(0x1f),
                             room(2), room(2),
                             room(3) + QChar(0x1f) + root(4) };
        for (int i = 4; i <= 20; ++i)
            entries.append(room(i));
        const RoomTabs tabs = RoomTabs::fromEntries(entries, 99);
        QCOMPARE(tabs.count(), RoomTabs::kMaxTabs);
        QCOMPARE(tabs.tabAt(0).roomId, room(1));
        QCOMPARE(tabs.tabAt(1).roomId, room(2));
        QCOMPARE(tabs.tabAt(2).roomId, room(3));
        QCOMPARE(tabs.tabAt(2).rootEventId, root(4));
        QCOMPARE(tabs.activeIndex(), RoomTabs::kMaxTabs - 1);
    }

    void anEmptyEntryListHasNoActiveTab()
    {
        const RoomTabs tabs = RoomTabs::fromEntries({}, 3);
        QVERIFY(tabs.isEmpty());
        QCOMPARE(tabs.activeIndex(), -1);
    }
};

QTEST_GUILESS_MAIN(RoomTabsTest)
#include "RoomTabsTest.moc"
