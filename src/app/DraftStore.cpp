#include "app/DraftStore.h"

#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"

#include <QDateTime>
#include <QSet>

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
    }
}

bool DraftStore::draftIsEmpty(const QVariantMap &draft)
{
    return draft.value(QStringLiteral("text")).toString().isEmpty()
        && draft.value(QStringLiteral("replyToEventId")).toString().isEmpty();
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
    return version;
}

QString DraftStore::historyKey(const QString &draftKey)
{
    return draftKey + kHistorySeparator + QStringLiteral("history");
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
    return m_settings->roomDraft(historyKey(draftKey))
        .value(QStringLiteral("versions"))
        .toList();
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
            QVariantMap{ { QStringLiteral("versions"), history } });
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
    QVariantList history = loadHistory(draftKey);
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
    return m_settings ? m_settings->roomDraft(draftKey) : QVariantMap{};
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
    if (draftKey.isEmpty())
        return false;
    QVariantList history = loadHistory(draftKey);
    if (versionIndex < 0 || versionIndex >= history.size())
        return false;
    const QVariantMap chosen = history.at(versionIndex).toMap();
    history.removeAt(versionIndex);
    const QVariantMap old = load(draftKey);
    if (!old.isEmpty()) {
        history.prepend(versionOf(old, old.value(QStringLiteral("updatedAt"))
                                         .toLongLong()));
        while (history.size() > kMaxVersions)
            history.removeLast();
    }
    const QString roomId = old.value(QStringLiteral("roomId")).toString();
    const bool persist = persistAllowed(roomId);
    QVariantMap current = contentOf(chosen);
    current.insert(QStringLiteral("updatedAt"),
                   QDateTime::currentMSecsSinceEpoch());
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
        for (const QVariant &value : persisted)
            add(value.toMap());
    }
    std::sort(rows.begin(), rows.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("updatedAt")).toLongLong()
            > b.toMap().value(QStringLiteral("updatedAt")).toLongLong();
    });
    return rows;
}

void DraftStore::clearMemoryDrafts()
{
    m_memory.clear();
    m_history.clear();
    Q_EMIT changed();
}
