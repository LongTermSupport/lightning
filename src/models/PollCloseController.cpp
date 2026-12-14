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

qint64 retryDelayMs(int failures)
{
    qint64 delay = 1000;
    for (int i = 1; i < failures && delay < 60000; ++i)
        delay *= 2;
    return std::min<qint64>(delay, 60000);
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
        connect(m_client, &MatrixClient::pollCreateSettled, this,
                [this](const QString &transactionId, const QString &roomId,
                       const QString &eventId) {
                    resolveSettled(transactionId, roomId, eventId);
                });
        connect(m_client, &MatrixClient::pollCreateRecovered, this,
                [this](const QString &transactionId, const QString &roomId,
                       const QString &eventId, const QString &userId) {
                    if (!userId.isEmpty() && userId == m_userId
                        && userId == m_client->currentUserId()) {
                        resolveSettled(transactionId, roomId, eventId);
                    }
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
                        for (Entry &entry : m_entries) {
                            if (entry.roomId == roomId
                                && entry.eventId == eventId) {
                                entry.retryAtMs =
                                    now() + retryDelayMs(++entry.failures);
                                break;
                            }
                        }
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
    m_seenEchoes.clear();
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
    reloadPending();
    if (m_client)
        m_client->reconcilePollSettles();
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

void PollCloseController::persistPending()
{
    if (!m_settings || m_userId.isEmpty())
        return;
    QJsonArray rows;
    for (const Pending &p : std::as_const(m_pending)) {
        if (p.transactionId.isEmpty())
            continue;
        rows.append(QJsonObject{{QStringLiteral("room"), p.roomId},
                                {QStringLiteral("thread"), p.threadRootId},
                                {QStringLiteral("closeAtMs"), static_cast<double>(p.closeAtMs)},
                                {QStringLiteral("user"), p.userId},
                                {QStringLiteral("transaction"), p.transactionId},
                                {QStringLiteral("token"), p.token}});
    }
    m_settings->setPendingPollCloses(
        m_userId, QString::fromUtf8(QJsonDocument(rows).toJson(QJsonDocument::Compact)));
}

void PollCloseController::reloadPending()
{
    m_pending.clear();
    if (!m_settings || m_userId.isEmpty())
        return;
    const QJsonDocument doc =
        QJsonDocument::fromJson(m_settings->pendingPollCloses(m_userId).toUtf8());
    const QJsonArray rows = doc.isArray() ? doc.array() : QJsonArray();
    for (const QJsonValue &v : rows) {
        if (m_pending.size() >= 20)
            break;
        const QJsonObject o = v.toObject();
        Pending p{o.value(QStringLiteral("room")).toString(),
                  o.value(QStringLiteral("thread")).toString(),
                  static_cast<qint64>(o.value(QStringLiteral("closeAtMs")).toDouble()),
                  o.value(QStringLiteral("user")).toString(),
                  o.value(QStringLiteral("transaction")).toString(),
                  o.value(QStringLiteral("token")).toString()};
        if (!p.roomId.startsWith(QLatin1Char('!'))
            || (!p.threadRootId.isEmpty()
                && !p.threadRootId.startsWith(QLatin1Char('$')))
            || p.closeAtMs <= 0
            || p.transactionId.isEmpty() || p.token.isEmpty()
            || (!p.userId.isEmpty() && p.userId != m_userId))
            continue;
        m_pending.append(p);
    }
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
            e.retryAtMs = 0;
            e.failures = 0;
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
                                           qint64 closeAtMs)
{
    if (!roomId.startsWith(QLatin1Char('!'))
        || (!threadRootId.isEmpty() && !threadRootId.startsWith(QLatin1Char('$')))
        || closeAtMs <= 0)
        return {};
    const QString owner = m_client && !m_client->currentUserId().isEmpty()
        ? m_client->currentUserId() : m_userId;
    const QString token = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_pending.append({roomId, threadRootId, closeAtMs, owner,
                      QString(), token});
    if (m_pending.size() > 20)
        m_pending.removeFirst();
    return token;
}

void PollCloseController::bindPending(const QString &token,
                                      const QString &transactionId)
{
    if (token.isEmpty() || transactionId.isEmpty())
        return;
    for (int i = 0; i < m_pending.size(); ++i) {
        Pending &pending = m_pending[i];
        if (pending.token != token)
            continue;
        if (!pending.transactionId.isEmpty()
            && pending.transactionId != transactionId)
            return;
        pending.transactionId = transactionId;
        persistPending();
        for (int j = 0; j < m_seenEchoes.size(); ++j) {
            const SeenEcho seen = m_seenEchoes.at(j);
            if (seen.transactionId != transactionId
                || seen.roomId != pending.roomId
                || seen.threadRootId != pending.threadRootId
                || (!pending.userId.isEmpty() && seen.sender != pending.userId))
                continue;
            if (!seen.eventId.isEmpty()) {
                const QString roomId = pending.roomId;
                m_seenEchoes.removeAt(j);
                claimPending(i, roomId, seen.eventId);
                return;
            }
        }
        return;
    }
}

void PollCloseController::cancelPending(const QString &token)
{
    if (token.isEmpty())
        return;
    for (int i = m_pending.size() - 1; i >= 0; --i) {
        if (m_pending.at(i).token != token)
            continue;
        const QString transactionId = m_pending.at(i).transactionId;
        m_pending.removeAt(i);
        if (!transactionId.isEmpty()) {
            for (int j = m_seenEchoes.size() - 1; j >= 0; --j)
                if (m_seenEchoes.at(j).transactionId == transactionId)
                    m_seenEchoes.removeAt(j);
        }
    }
    persistPending();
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
    const auto effectiveAt = [](const Entry &e) {
        return std::max(e.closeAtMs, e.retryAtMs);
    };
    qint64 next = effectiveAt(m_entries.first());
    for (const Entry &e : std::as_const(m_entries))
        next = std::min(next, effectiveAt(e));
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
        if (e.closeAtMs > due || e.retryAtMs > due)
            continue;
        const RoomInfo room = m_client->roomInfo(e.roomId);
        if (!room.id.isEmpty() && room.membership != RoomInfo::Joined) {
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
        if (op != 0) {
            m_dispatchOps.insert(op, {keyOf(roomId, eventId), m_generation});
        } else {
            entry.retryAtMs = due + retryDelayMs(++entry.failures);
        }
    }
    if (changedEntries) {
        persist();
        ++m_revision;
        Q_EMIT changed();
    }
    arm();
}

bool PollCloseController::pendingMatches(const Pending &pending,
                                          const QString &roomId,
                                          const TimelineEvent &event) const
{
    return pending.roomId == roomId
        && pending.threadRootId == event.threadRootId
        && (pending.userId.isEmpty() || pending.userId == event.sender);
}

void PollCloseController::claimPending(int index, const QString &roomId,
                                       const QString &eventId)
{
    const Pending pending = m_pending.at(index);
    schedule(roomId, pending.threadRootId, eventId, pending.closeAtMs,
             pending.token);
    m_pending.removeAt(index);
    if (!pending.transactionId.isEmpty()) {
        for (int i = m_seenEchoes.size() - 1; i >= 0; --i)
            if (m_seenEchoes.at(i).transactionId == pending.transactionId)
                m_seenEchoes.removeAt(i);
    }
    persistPending();
}

void PollCloseController::resolveSettled(const QString &transactionId,
                                          const QString &roomId,
                                          const QString &eventId)
{
    if (transactionId.isEmpty() || !eventId.startsWith(QLatin1Char('$')))
        return;
    for (int i = 0; i < m_pending.size(); ++i) {
        const Pending &pending = m_pending.at(i);
        if (pending.transactionId != transactionId)
            continue;
        if (pending.roomId != roomId)
            continue;
        claimPending(i, roomId, eventId);
        return;
    }
}

void PollCloseController::observe(const QString &roomId, const TimelineEvent &event)
{
    if (event.type != TimelineEvent::Poll)
        return;
    const bool own = m_client && !m_client->currentUserId().isEmpty()
        && event.sender == m_client->currentUserId();
    if (own && event.status == TimelineEvent::Sending
        && event.eventId.isEmpty()) {
        if (event.transactionId.isEmpty())
            return;
        for (const Pending &pending : std::as_const(m_pending)) {
            if (pending.transactionId == event.transactionId
                && pendingMatches(pending, roomId, event))
                return;
        }
        m_seenEchoes.append({event.transactionId, roomId, event.threadRootId,
                             event.sender, QString()});
        if (m_seenEchoes.size() > 20)
            m_seenEchoes.removeFirst();
        return;
    }
    if (own && event.eventId.startsWith(QLatin1Char('$'))
        && !event.transactionId.isEmpty()) {
        for (int i = 0; i < m_pending.size(); ++i) {
            const Pending &pending = m_pending.at(i);
            if (pending.transactionId == event.transactionId
                && pendingMatches(pending, roomId, event)) {
                claimPending(i, roomId, event.eventId);
                return;
            }
        }
        m_seenEchoes.append({event.transactionId, roomId, event.threadRootId,
                             event.sender, event.eventId});
        if (m_seenEchoes.size() > 20)
            m_seenEchoes.removeFirst();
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
