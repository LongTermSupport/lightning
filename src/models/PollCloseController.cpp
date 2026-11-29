#include "models/PollCloseController.h"

#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

#include <algorithm>

namespace {
constexpr int kMaxEntries = 50;

QString keyOf(const QString &roomId, const QString &eventId)
{
    return roomId + QLatin1Char('\x1f') + eventId;
}
}

PollCloseController::PollCloseController(QObject *parent)
    : QObject(parent)
    , m_timer(new QTimer(this))
{
    m_timer->setSingleShot(true);
    connect(m_timer, &QTimer::timeout, this, &PollCloseController::checkDue);
}

void PollCloseController::setClient(MatrixClient *client)
{
    if (m_client == client)
        return;
    if (m_client)
        m_client->disconnect(this);
    m_client = client;
    if (m_client) {
        connect(m_client, &MatrixClient::eventAppended, this,
                [this](const QString &roomId, const TimelineEvent &event) {
                    observe(roomId, event);
                });
        connect(m_client, &MatrixClient::roomsChanged, this, [this] {
            sweep();
            checkDue();
        });
    }
}

void PollCloseController::setSettings(SettingsManager *settings)
{
    m_settings = settings;
}

void PollCloseController::setActiveUser(const QString &userId)
{
    if (m_userId == userId)
        return;
    m_userId = userId;
    reload();
}

qint64 PollCloseController::now() const
{
    return m_nowForTest > 0 ? m_nowForTest : QDateTime::currentMSecsSinceEpoch();
}

void PollCloseController::reload()
{
    m_timer->stop();
    m_entries.clear();
    if (m_settings && !m_userId.isEmpty()) {
        const QJsonDocument doc =
            QJsonDocument::fromJson(m_settings->pollCloseSchedule(m_userId).toUtf8());
        const QJsonArray rows = doc.isArray() ? doc.array() : QJsonArray();
        for (const QJsonValue &v : rows) {
            if (m_entries.size() >= kMaxEntries)
                break;
            const QJsonObject o = v.toObject();
            Entry e{o.value(QStringLiteral("room")).toString(),
                    o.value(QStringLiteral("event")).toString(),
                    static_cast<qint64>(o.value(QStringLiteral("closeAtMs")).toDouble())};
            if (e.roomId.startsWith(QLatin1Char('!')) && e.eventId.startsWith(QLatin1Char('$'))
                && e.closeAtMs > 0
                && std::none_of(m_entries.cbegin(), m_entries.cend(),
                                [&e](const Entry &x) {
                                    return keyOf(x.roomId, x.eventId)
                                           == keyOf(e.roomId, e.eventId);
                                }))
                m_entries.append(e);
        }
    }
    ++m_revision;
    Q_EMIT changed();
    arm();
}

void PollCloseController::persist()
{
    if (!m_settings || m_userId.isEmpty())
        return;
    QJsonArray rows;
    for (const Entry &e : std::as_const(m_entries)) {
        rows.append(QJsonObject{{QStringLiteral("room"), e.roomId},
                                {QStringLiteral("event"), e.eventId},
                                {QStringLiteral("closeAtMs"), static_cast<double>(e.closeAtMs)}});
    }
    m_settings->setPollCloseSchedule(
        m_userId, QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact)));
}

void PollCloseController::schedule(const QString &roomId, const QString &eventId,
                                   qint64 closeAtMs)
{
    if (!roomId.startsWith(QLatin1Char('!')) || !eventId.startsWith(QLatin1Char('$'))
        || closeAtMs <= 0)
        return;
    for (Entry &e : m_entries) {
        if (e.roomId == roomId && e.eventId == eventId) {
            e.closeAtMs = closeAtMs;
            persist();
            ++m_revision;
            Q_EMIT changed();
            arm();
            return;
        }
    }
    if (m_entries.size() >= kMaxEntries)
        m_entries.removeFirst();
    m_entries.append({roomId, eventId, closeAtMs});
    persist();
    ++m_revision;
    Q_EMIT changed();
    arm();
}

void PollCloseController::schedulePending(const QString &roomId,
                                          const QString &question, qint64 closeAtMs)
{
    if (!roomId.startsWith(QLatin1Char('!')) || question.trimmed().isEmpty()
        || closeAtMs <= 0)
        return;
    m_pending.append({roomId, question, closeAtMs});
    if (m_pending.size() > 20)
        m_pending.removeFirst();
}

void PollCloseController::remove(const QString &roomId, const QString &eventId)
{
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i).roomId == roomId && m_entries.at(i).eventId == eventId) {
            removeAt(i);
            return;
        }
    }
}

void PollCloseController::removeAt(int index)
{
    if (index < 0 || index >= m_entries.size())
        return;
    m_entries.removeAt(index);
    persist();
    ++m_revision;
    Q_EMIT changed();
    arm();
}

qint64 PollCloseController::closeAt(const QString &roomId, const QString &eventId) const
{
    for (const Entry &e : m_entries)
        if (e.roomId == roomId && e.eventId == eventId)
            return e.closeAtMs;
    return 0;
}

QVariantList PollCloseController::entries() const
{
    QVariantList out;
    for (const Entry &e : m_entries)
        out.append(QVariantMap{{QStringLiteral("room"), e.roomId},
                               {QStringLiteral("event"), e.eventId},
                               {QStringLiteral("closeAtMs"), e.closeAtMs}});
    return out;
}

void PollCloseController::arm()
{
    m_timer->stop();
    if (m_entries.isEmpty())
        return;
    qint64 next = m_entries.first().closeAtMs;
    for (const Entry &e : std::as_const(m_entries))
        next = std::min(next, e.closeAtMs);
    const qint64 delay = std::max<qint64>(0, next - now());
    m_timer->start(static_cast<int>(std::min<qint64>(delay, 24 * 3600 * 1000)));
}

void PollCloseController::checkNowForTest()
{
    checkDue();
}

void PollCloseController::sweep()
{
    if (!m_client || m_entries.isEmpty())
        return;
    bool changedEntries = false;
    for (int i = m_entries.size() - 1; i >= 0; --i) {
        const Entry e = m_entries.at(i);
        const RoomInfo room = m_client->roomInfo(e.roomId);
        bool keep = room.membership == RoomInfo::Joined;
        bool present = false;
        if (keep) {
            for (const TimelineEvent &event : m_client->timeline(e.roomId)) {
                if (event.eventId != e.eventId)
                    continue;
                present = event.type == TimelineEvent::Poll && !event.redacted;
                if (event.pollEnded)
                    keep = false;
                break;
            }
        }
        if (keep && present)
            continue;
        m_entries.removeAt(i);
        changedEntries = true;
    }
    if (changedEntries) {
        persist();
        ++m_revision;
        Q_EMIT changed();
    }
    arm();
}

void PollCloseController::checkDue()
{
    if (!m_client || m_entries.isEmpty())
        return;
    const qint64 due = now();
    bool changedEntries = false;
    for (int i = m_entries.size() - 1; i >= 0; --i) {
        const Entry e = m_entries.at(i);
        if (e.closeAtMs > due)
            continue;
        const RoomInfo room = m_client->roomInfo(e.roomId);
        bool joined = room.membership == RoomInfo::Joined;
        bool ended = false;
        bool present = false;
        for (const TimelineEvent &event : m_client->timeline(e.roomId)) {
            if (event.eventId != e.eventId)
                continue;
            present = event.type == TimelineEvent::Poll && !event.redacted;
            ended = event.pollEnded;
            break;
        }
        if (joined && present && !ended)
            m_client->endPoll(e.roomId, QString(), e.eventId);
        m_entries.removeAt(i);
        changedEntries = true;
    }
    if (changedEntries) {
        persist();
        ++m_revision;
        Q_EMIT changed();
    }
    arm();
}

void PollCloseController::observe(const QString &roomId, const TimelineEvent &event)
{
    if (event.type != TimelineEvent::Poll || event.eventId.isEmpty())
        return;
    if (m_client && event.sender == m_client->currentUserId()) {
        for (int i = 0; i < m_pending.size(); ++i) {
            const Pending p = m_pending.at(i);
            if (p.roomId == roomId && p.question == event.pollQuestion) {
                m_pending.removeAt(i);
                schedule(roomId, event.eventId, p.closeAtMs);
                return;
            }
        }
    }
    if (!event.pollEnded && !event.redacted)
        return;
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i).roomId == roomId && m_entries.at(i).eventId == event.eventId) {
            removeAt(i);
            return;
        }
    }
}
