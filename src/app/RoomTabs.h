#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace lightning {

// Persistent open-room tabs for one account. A tab is a room, optionally
// focused on one thread root; the list is bounded and the active tab is the
// one whose room/thread is open. Pure state: persistence is the caller's job.
class RoomTabs
{
public:
    static constexpr int kMaxTabs = 8;

    struct Tab {
        QString roomId;
        QString rootEventId;
        bool operator==(const Tab &) const = default;
    };

    int count() const { return int(m_tabs.size()); }
    bool isEmpty() const { return m_tabs.isEmpty(); }
    int activeIndex() const { return m_active; }
    bool isActive(int index) const { return index == m_active; }
    Tab tabAt(int index) const { return m_tabs.value(index); }
    Tab activeTab() const { return m_tabs.value(m_active); }
    const QList<Tab> &tabs() const { return m_tabs; }

    // Selects an existing room+thread tab or appends one and selects it.
    // Returns the tab index, or -1 for an empty room id.
    int open(const Tab &tab);
    void select(int index);
    // Returns the active index after removal (-1 when no tab remains).
    int close(int index);
    void clear();

    QStringList toEntries() const;
    static RoomTabs fromEntries(const QStringList &entries, int activeIndex);

    bool operator==(const RoomTabs &) const = default;

private:
    int indexOf(const Tab &tab) const;

    QList<Tab> m_tabs;
    int m_active = -1;
};

}
