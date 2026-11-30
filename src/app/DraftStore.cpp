#include "app/DraftStore.h"

#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"

#include <QDateTime>
#include <QSet>
#include <QUuid>

#include <utility>

#include <algorithm>

namespace {
const QString kHistorySeparator(QChar(0x1f));
constexpr int kShelfPreviewChars = 160;
}

DraftStore::DraftStore(QObject *parent)
    : QObject(parent)
{
}

void DraftStore::setClient(MatrixClient *client)
{
    if (m_client == client)
        return;
    if (m_client)
        m_client->disconnect(this);
    m_client = client;
    m_memory.clear();
    m_history.clear();
    Q_EMIT changed();
    if (m_client) {
        connect(m_client, &MatrixClient::loggedOut, this, [this] {
            m_memory.clear();
            m_history.clear();
            Q_EMIT changed();
        });
        connect(m_client, &MatrixClient::roomsChanged, this,
                &DraftStore::reconcileEncryption);
    }
    reconcileEncryption();
}

bool DraftStore::draftIsEmpty(const QVariantMap &draft)
{
    return draft.value(QStringLiteral("text")).toString().isEmpty()
        && draft.value(QStringLiteral("replyToEventId")).toString().isEmpty();
}

bool DraftStore::roomKnownEncrypted(const QString &realRoomId) const
{
    if (!m_client || realRoomId.isEmpty())
        return false;
    const RoomInfo info = m_client->roomInfo(realRoomId);
    return !info.id.isEmpty() && info.encryptionKnown && info.encrypted;
}

bool DraftStore::persistAllowed(const QString &realRoomId) const
{
    if (!m_client || !m_settings || realRoomId.isEmpty())
        return false;
    const RoomInfo info = m_client->roomInfo(realRoomId);
    if (info.id.isEmpty())
        return false;
    // Persist only on an affirmative "not encrypted": a just-joined room reads
    // encrypted=false before its encryption state has synced.
    return info.encryptionKnown && !info.encrypted;
}

QVariantMap DraftStore::contentOf(const QVariantMap &draft)
{
    QVariantMap content = draft;
    content.remove(QStringLiteral("updatedAt"));
    content.remove(QStringLiteral("draftKey"));
    content.remove(QStringLiteral("roomId"));
    return content;
}

QVariantMap DraftStore::versionOf(const QVariantMap &content, qint64 updatedAt)
{
    QVariantMap version = contentOf(content);
    version.insert(QStringLiteral("updatedAt"), updatedAt);
    version.insert(QStringLiteral("revisionId"),
                   QUuid::createUuid().toString(QUuid::WithoutBraces));
    return version;
}

QString DraftStore::historyKey(const QString &draftKey)
{
    return draftKey + kHistorySeparator + QStringLiteral("history");
}

QVariantList DraftStore::loadHistoryRaw(const QString &draftKey) const
{
    if (m_memory.contains(draftKey))
        return m_history.value(draftKey);
    const auto it = m_history.constFind(draftKey);
    if (it != m_history.constEnd())
        return it.value();
    if (!m_settings)
        return {};
    return m_settings->roomDraft(historyKey(draftKey))
        .value(QStringLiteral("versions"))
        .toList();
}

QVariantList DraftStore::loadHistory(const QString &draftKey) const
{
    // A memory-only draft's revisions stay memory-only with it.
    if (m_memory.contains(draftKey))
        return m_history.value(draftKey);
    const auto it = m_history.constFind(draftKey);
    if (it != m_history.constEnd())
        return it.value();
    if (!m_settings)
        return {};
    const QVariantMap stored = m_settings->roomDraft(historyKey(draftKey));
    const QString storedRoom = stored.value(QStringLiteral("roomId")).toString();
    if (roomKnownEncrypted(storedRoom))
        return {};
    return stored.value(QStringLiteral("versions")).toList();
}

void DraftStore::saveHistory(const QString &draftKey, const QString &realRoomId,
                             const QVariantList &history)
{
    if (history.isEmpty()) {
        m_history.remove(draftKey);
        if (m_settings)
            m_settings->setRoomDraft(historyKey(draftKey), {});
        return;
    }
    if (persistAllowed(realRoomId)) {
        m_history.remove(draftKey);
        m_settings->setRoomDraft(
            historyKey(draftKey),
            QVariantMap{ { QStringLiteral("versions"), history },
                         { QStringLiteral("draftKey"), draftKey },
                         { QStringLiteral("roomId"), realRoomId } });
    } else {
        m_history.insert(draftKey, history);
        if (m_settings)
            m_settings->setRoomDraft(historyKey(draftKey), {});
    }
}

void DraftStore::save(const QString &draftKey, const QString &realRoomId,
                      const QVariantMap &draft)
{
    saveInternal(draftKey, realRoomId, draft);
}

void DraftStore::saveOnLogout(const QString &draftKey,
                              const QString &realRoomId,
                              const QVariantMap &draft,
                              const QString &accountId, bool persistable)
{
    if (draftKey.isEmpty() || accountId.isEmpty() || draftIsEmpty(draft))
        return;
    if (!m_settings || !persistable)
        return;
    if (m_settings->activeAccountUserId() != accountId)
        return;
    QVariantMap current = contentOf(draft);
    current.insert(QStringLiteral("updatedAt"),
                   QDateTime::currentMSecsSinceEpoch());
    current.insert(QStringLiteral("draftKey"), draftKey);
    if (!realRoomId.isEmpty())
        current.insert(QStringLiteral("roomId"), realRoomId);
    m_settings->setRoomDraft(draftKey, current);
    Q_EMIT changed();
}

void DraftStore::saveInternal(const QString &draftKey,
                              const QString &realRoomId,
                              const QVariantMap &draft)
{
    if (draftKey.isEmpty())
        return;
    if (!m_client || !m_client->isLoggedIn())
        return;
    if (draftIsEmpty(draft)) {
        clear(draftKey);
        return;
    }
    const bool persist = persistAllowed(realRoomId);
    const QVariantMap old = load(draftKey);
    QVariantList history = loadHistoryRaw(draftKey);
    const QVariantMap content = contentOf(draft);
    if (!old.isEmpty() && contentOf(old) != content) {
        history.prepend(versionOf(old, old.value(QStringLiteral("updatedAt"))
                                         .toLongLong()));
        while (history.size() > kMaxVersions)
            history.removeLast();
    }
    QVariantMap current = content;
    current.insert(QStringLiteral("updatedAt"),
                   QDateTime::currentMSecsSinceEpoch());
    current.insert(QStringLiteral("draftKey"), draftKey);
    if (!realRoomId.isEmpty())
        current.insert(QStringLiteral("roomId"), realRoomId);
    if (persist) {
        m_memory.remove(draftKey);
        m_settings->setRoomDraft(draftKey, current);
    } else {
        m_memory.insert(draftKey, current);
        if (m_settings)
            m_settings->setRoomDraft(draftKey, {});
    }
    saveHistory(draftKey, realRoomId, history);
    Q_EMIT changed();
}

QVariantMap DraftStore::load(const QString &draftKey) const
{
    if (draftKey.isEmpty())
        return {};
    const auto it = m_memory.constFind(draftKey);
    if (it != m_memory.constEnd())
        return it.value();
    if (!m_settings)
        return {};
    const QVariantMap stored = m_settings->roomDraft(draftKey);
    if (stored.isEmpty())
        return {};
    const QString storedRoom = stored.value(QStringLiteral("roomId")).toString();
    if (roomKnownEncrypted(storedRoom))
        return {};
    return stored;
}

void DraftStore::clear(const QString &draftKey)
{
    if (draftKey.isEmpty())
        return;
    m_memory.remove(draftKey);
    m_history.remove(draftKey);
    if (m_settings) {
        m_settings->setRoomDraft(draftKey, {});
        m_settings->setRoomDraft(historyKey(draftKey), {});
    }
    Q_EMIT changed();
}

QVariantList DraftStore::versions(const QString &draftKey) const
{
    if (draftKey.isEmpty())
        return {};
    return loadHistory(draftKey);
}

bool DraftStore::restoreVersion(const QString &draftKey, int versionIndex)
{
    return restoreVersionPreserving(draftKey, QString(), QVariantMap{},
                                    versionIndex);
}

bool DraftStore::restoreVersionPreserving(const QString &draftKey,
                                          const QString &realRoomId,
                                          const QVariantMap &liveDraft,
                                          int versionIndex)
{
    if (draftKey.isEmpty())
        return false;
    QVariantList history = loadHistory(draftKey);
    if (versionIndex < 0 || versionIndex >= history.size())
        return false;
    const QVariantMap chosen = history.at(versionIndex).toMap();
    const QString chosenId = chosen.value(QStringLiteral("revisionId")).toString();
    for (int i = 0; i < history.size(); ++i) {
        const QVariantMap row = history.at(i).toMap();
        const bool same = chosenId.isEmpty()
            ? contentOf(row) == contentOf(chosen)
            : row.value(QStringLiteral("revisionId")).toString() == chosenId;
        if (same) {
            history.removeAt(i);
            break;
        }
    }
    const QVariantMap old = load(draftKey);
    const QString roomId = realRoomId.isEmpty()
        ? old.value(QStringLiteral("roomId")).toString() : realRoomId;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto keep = [&](const QVariantMap &draft, qint64 updatedAt) {
        if (draftIsEmpty(draft) || contentOf(draft) == contentOf(chosen))
            return;
        history.prepend(versionOf(draft, updatedAt));
    };
    keep(old, old.value(QStringLiteral("updatedAt")).toLongLong());
    if (contentOf(liveDraft) != contentOf(old))
        keep(liveDraft, now);
    while (history.size() > kMaxVersions)
        history.removeLast();

    const bool persist = persistAllowed(roomId);
    QVariantMap current = contentOf(chosen);
    current.insert(QStringLiteral("updatedAt"), now);
    current.insert(QStringLiteral("draftKey"), draftKey);
    if (!roomId.isEmpty())
        current.insert(QStringLiteral("roomId"), roomId);
    if (persist) {
        m_memory.remove(draftKey);
        m_settings->setRoomDraft(draftKey, current);
    } else {
        m_memory.insert(draftKey, current);
        if (m_settings)
            m_settings->setRoomDraft(draftKey, {});
    }
    saveHistory(draftKey, roomId, history);
    Q_EMIT changed();
    return true;
}

void DraftStore::clearVersions(const QString &draftKey)
{
    if (draftKey.isEmpty())
        return;
    m_history.remove(draftKey);
    if (m_settings)
        m_settings->setRoomDraft(historyKey(draftKey), {});
    Q_EMIT changed();
}

QVariantList DraftStore::shelf() const
{
    if (!m_settings && m_memory.isEmpty())
        return {};
    QVariantList rows;
    QSet<QString> seen;
    const auto add = [&](const QVariantMap &draft) {
        const QString key = draft.value(QStringLiteral("draftKey")).toString();
        if (key.isEmpty() || seen.contains(key) || draftIsEmpty(draft))
            return;
        seen.insert(key);
        QString preview = draft.value(QStringLiteral("text")).toString();
        preview = preview.left(kShelfPreviewChars);
        rows.append(QVariantMap{
            { QStringLiteral("draftKey"), key },
            { QStringLiteral("roomId"), draft.value(QStringLiteral("roomId")) },
            { QStringLiteral("preview"), preview },
            { QStringLiteral("updatedAt"),
              draft.value(QStringLiteral("updatedAt")) },
            { QStringLiteral("hasReply"),
              !draft.value(QStringLiteral("replyToEventId")).toString().isEmpty() },
        });
    };
    for (auto it = m_memory.constBegin(); it != m_memory.constEnd(); ++it)
        add(it.value());
    if (m_settings) {
        const QVariantList persisted = m_settings->roomDrafts();
        for (const QVariant &value : persisted) {
            const QVariantMap row = value.toMap();
            if (!row.contains(QStringLiteral("text"))
                && !row.contains(QStringLiteral("replyToEventId")))
                continue;
            const QString storedRoom = row.value(QStringLiteral("roomId")).toString();
            if (roomKnownEncrypted(storedRoom))
                continue;
            add(row);
        }
    }
    std::sort(rows.begin(), rows.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("updatedAt")).toLongLong()
            > b.toMap().value(QStringLiteral("updatedAt")).toLongLong();
    });
    return rows;
}

void DraftStore::reconcileEncryption()
{
    if (!m_settings)
        return;
    QSet<QString> victims;
    for (const QVariant &value : m_settings->roomDrafts()) {
        const QVariantMap row = value.toMap();
        const QString key = row.value(QStringLiteral("draftKey")).toString();
        const QString roomId = row.value(QStringLiteral("roomId")).toString();
        if (!key.isEmpty() && roomKnownEncrypted(roomId))
            victims.insert(key);
    }
    if (victims.isEmpty())
        return;
    for (const QString &key : std::as_const(victims)) {
        m_memory.remove(key);
        m_history.remove(key);
        m_settings->setRoomDraft(key, {});
        m_settings->setRoomDraft(historyKey(key), {});
    }
    Q_EMIT changed();
}

void DraftStore::clearMemoryDrafts()
{
    m_memory.clear();
    m_history.clear();
    Q_EMIT changed();
}
