#include "models/PollCloseController.h"

#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QUuid>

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
    ++m_generation;
    m_dispatchOps.clear();
    if (m_client) {
        const auto seen = [this](const QString &timelineId, const TimelineEvent &event) {
            observe(MatrixClient::threadTimelineRoomId(timelineId), event);
        };
        connect(m_client, &MatrixClient::eventAppended, this, seen);
        connect(m_client, &MatrixClient::eventInsertedAt, this,
                [seen](const QString &roomId, int, const TimelineEvent &event) {
                    seen(roomId, event);
                });
        connect(m_client, &MatrixClient::eventChangedAt, this,
                [seen](const QString &roomId, int, const TimelineEvent &event) {
                    seen(roomId, event);
                });
        connect(m_client, &MatrixClient::eventReplaced, this,
                [seen](const QString &roomId, const QString &, const TimelineEvent &event) {
                    seen(roomId, event);
                });
        connect(m_client, &MatrixClient::eventRedacted, this,
                [this](const QString &timelineId, const QString &eventId) {
                    remove(MatrixClient::threadTimelineRoomId(timelineId), eventId);
                });
        connect(m_client, &MatrixClient::roomsChanged, this, [this] {
            sweep();
            checkDue();
        });
        connect(m_client, &MatrixClient::pollEndBackgroundFinished, this,
                [this](quint64 opId, const QString &roomId,
                       const QString &eventId, bool ok) {
                    const Dispatch dispatch = m_dispatchOps.take(opId);
                    if (dispatch.key.isEmpty()
                        || dispatch.generation != m_generation
                        || dispatch.key != keyOf(roomId, eventId)) {
                        return;
                    }
                    if (!ok) {
                        arm();
                        return;
                    }
                    for (int i = 0; i < m_entries.size(); ++i) {
                        if (m_entries.at(i).roomId == roomId
                            && m_entries.at(i).eventId == eventId) {
                            removeAt(i);
                            return;
                        }
                    }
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
    ++m_generation;
    m_pending.clear();
    m_dispatchOps.clear();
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
                    o.value(QStringLiteral("thread")).toString(),
                    o.value(QStringLiteral("event")).toString(),
                    static_cast<qint64>(o.value(QStringLiteral("closeAtMs")).toDouble()),
                    o.value(QStringLiteral("dispatch")).toString(),
                    o.value(QStringLiteral("token")).toString()};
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
                                {QStringLiteral("thread"), e.threadRootId},
                                {QStringLiteral("event"), e.eventId},
                                {QStringLiteral("closeAtMs"), static_cast<double>(e.closeAtMs)},
                                {QStringLiteral("dispatch"), e.dispatchId},
                                {QStringLiteral("token"), e.token}});
    }
    m_settings->setPollCloseSchedule(
        m_userId, QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact)));
}

void PollCloseController::schedule(const QString &roomId, const QString &threadRootId,
                                   const QString &eventId, qint64 closeAtMs,
                                   const QString &token)
{
    if (!roomId.startsWith(QLatin1Char('!')) || !eventId.startsWith(QLatin1Char('$'))
        || (!threadRootId.isEmpty() && !threadRootId.startsWith(QLatin1Char('$')))
        || closeAtMs <= 0)
        return;
    for (Entry &e : m_entries) {
        if (e.roomId == roomId && e.eventId == eventId) {
            e.closeAtMs = closeAtMs;
            e.threadRootId = threadRootId;
            e.token = token;
            persist();
            ++m_revision;
            Q_EMIT changed();
            arm();
            return;
        }
    }
    if (m_entries.size() >= kMaxEntries)
        m_entries.removeFirst();
    m_entries.append({roomId, threadRootId, eventId, closeAtMs, QString(), token});
    persist();
    ++m_revision;
    Q_EMIT changed();
    arm();
}

QString PollCloseController::beginPending(const QString &roomId,
                                           const QString &threadRootId,
                                           const QString &question, qint64 closeAtMs)
{
    if (!roomId.startsWith(QLatin1Char('!')) || question.trimmed().isEmpty()
        || (!threadRootId.isEmpty() && !threadRootId.startsWith(QLatin1Char('$')))
        || closeAtMs <= 0)
        return {};
    const QString owner = m_client && !m_client->currentUserId().isEmpty()
        ? m_client->currentUserId() : m_userId;
    const QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_pending.append({roomId, threadRootId, question, closeAtMs, owner,
                      QString(), token, false});
    if (m_pending.size() > 20)
        m_pending.removeFirst();
    return token;
}

void PollCloseController::schedulePending(const QString &roomId,
                                          const QString &threadRootId,
                                          const QString &question, qint64 closeAtMs)
{
    beginPending(roomId, threadRootId, question, closeAtMs);
}

void PollCloseController::cancelPending(const QString &token)
{
    if (token.isEmpty())
        return;
    for (int i = m_pending.size() - 1; i >= 0; --i)
        if (m_pending.at(i).token == token)
            m_pending.removeAt(i);
    bool removed = false;
    for (int i = m_entries.size() - 1; i >= 0; --i) {
        if (m_entries.at(i).token != token)
            continue;
        removeAt(i);
        removed = true;
    }
    if (removed)
        arm();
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
    const QString key = keyOf(m_entries.at(index).roomId, m_entries.at(index).eventId);
    for (auto it = m_dispatchOps.begin(); it != m_dispatchOps.end();) {
        if (it.value().key == key)
            it = m_dispatchOps.erase(it);
        else
            ++it;
    }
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
                               {QStringLiteral("thread"), e.threadRootId},
                               {QStringLiteral("event"), e.eventId},
                               {QStringLiteral("closeAtMs"), e.closeAtMs},
                               {QStringLiteral("dispatch"), e.dispatchId},
                               {QStringLiteral("token"), e.token}});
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
    const qint64 delay = next <= now() ? 1000 : next - now();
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
        if (room.id.isEmpty() || room.membership == RoomInfo::Joined)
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
        if (!room.id.isEmpty() && room.membership != RoomInfo::Joined) {
            m_entries.removeAt(i);
            changedEntries = true;
            continue;
        }
        bool done = false;
        for (const TimelineEvent &event : m_client->timeline(e.roomId)) {
            if (event.eventId != e.eventId)
                continue;
            done = event.pollEnded || event.redacted;
            break;
        }
        if (done) {
            m_entries.removeAt(i);
            changedEntries = true;
            continue;
        }
        const auto inFlight = [this](const QString &key) {
            return std::any_of(m_dispatchOps.cbegin(), m_dispatchOps.cend(),
                               [&key](const Dispatch &d) { return d.key == key; });
        };
        if (inFlight(keyOf(e.roomId, e.eventId)))
            continue;
        Entry &entry = m_entries[i];
        if (entry.dispatchId.isEmpty())
            entry.dispatchId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString key = entry.dispatchId;
        const QString roomId = entry.roomId;
        const QString threadRoot = entry.threadRootId;
        const QString eventId = entry.eventId;
        persist();
        const quint64 op = m_client->endPollInBackground(
            roomId, threadRoot, eventId, key);
        if (op != 0)
            m_dispatchOps.insert(op, {keyOf(roomId, eventId), m_generation});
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
    if (event.type != TimelineEvent::Poll)
        return;
    const bool own = m_client && event.sender == m_client->currentUserId();
    if (own && event.status == TimelineEvent::Sending
        && event.eventId.isEmpty()) {
        for (int i = 0; i < m_pending.size(); ++i) {
            Pending &p = m_pending[i];
            if (p.sawEcho || p.roomId != roomId
                || p.question != event.pollQuestion
                || (!p.threadRootId.isEmpty()
                    && p.threadRootId != event.threadRootId)
                || (!p.userId.isEmpty() && p.userId != event.sender))
                continue;
            p.sawEcho = true;
            p.transactionId = event.transactionId;
            return;
        }
    }
    if (own && event.eventId.startsWith(QLatin1Char('$'))) {
        for (int i = 0; i < m_pending.size(); ++i) {
            const Pending p = m_pending.at(i);
            const bool sameTxn = !p.transactionId.isEmpty()
                && p.transactionId == event.transactionId;
            const bool fallback = p.sawEcho && p.transactionId.isEmpty()
                && p.roomId == roomId && p.question == event.pollQuestion;
            if (!sameTxn && !fallback)
                continue;
            m_pending.removeAt(i);
            schedule(roomId, p.threadRootId, event.eventId, p.closeAtMs, p.token);
            return;
        }
    }
    if (!event.eventId.startsWith(QLatin1Char('$')))
        return;
    if (!event.pollEnded && !event.redacted)
        return;
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i).roomId == roomId && m_entries.at(i).eventId == event.eventId) {
            removeAt(i);
            return;
        }
    }
}
