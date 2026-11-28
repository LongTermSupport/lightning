#include "RoomTabs.h"

#include <QtGlobal>

namespace lightning {

namespace {
const QChar kSeparator(0x1f);
}

int RoomTabs::indexOf(const Tab &tab) const
{
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs.at(i) == tab)
            return i;
    }
    return -1;
}

int RoomTabs::open(const Tab &tab)
{
    if (tab.roomId.isEmpty())
        return -1;
    const int existing = indexOf(tab);
    if (existing >= 0) {
        m_active = existing;
        return existing;
    }
    if (m_tabs.size() >= kMaxTabs) {
        const int drop = m_active == 0 ? m_tabs.size() - 1 : 0;
        m_tabs.removeAt(drop);
        if (drop < m_active)
            --m_active;
        else if (drop == m_active)
            m_active = -1;
    }
    m_tabs.append(tab);
    m_active = m_tabs.size() - 1;
    return m_active;
}

void RoomTabs::select(int index)
{
    if (index >= 0 && index < m_tabs.size())
        m_active = index;
}

int RoomTabs::close(int index)
{
    if (index < 0 || index >= m_tabs.size())
        return m_active;
    m_tabs.removeAt(index);
    if (m_active > index) {
        --m_active;
    } else if (m_active == index) {
        m_active = m_tabs.isEmpty() ? -1
                                    : qMin(index, int(m_tabs.size()) - 1);
    }
    return m_active;
}

void RoomTabs::clear()
{
    m_tabs.clear();
    m_active = -1;
}

QStringList RoomTabs::toEntries() const
{
    QStringList entries;
    entries.reserve(m_tabs.size());
    for (const Tab &tab : m_tabs) {
        entries.append(tab.rootEventId.isEmpty()
                           ? tab.roomId
                           : tab.roomId + kSeparator + tab.rootEventId);
    }
    return entries;
}

RoomTabs RoomTabs::fromEntries(const QStringList &entries, int activeIndex)
{
    RoomTabs tabs;
    for (const QString &entry : entries) {
        const qsizetype split = entry.indexOf(kSeparator);
        Tab tab;
        tab.roomId = split < 0 ? entry : entry.left(split);
        if (split >= 0)
            tab.rootEventId = entry.mid(split + 1);
        if (tab.roomId.isEmpty() || tabs.indexOf(tab) >= 0)
            continue;
        tabs.m_tabs.append(tab);
        if (tabs.m_tabs.size() == kMaxTabs)
            break;
    }
    if (tabs.m_tabs.isEmpty())
        return tabs;
    const int count = int(tabs.m_tabs.size());
    tabs.m_active = activeIndex >= 0 && activeIndex < count
                        ? activeIndex : count - 1;
    return tabs;
}

}
