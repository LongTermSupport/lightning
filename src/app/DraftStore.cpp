#include "app/DraftStore.h"

#include "app/SettingsManager.h"
#include "models/MessageComposer.h"
#include "matrix/MatrixClient.h"

DraftStore::DraftStore(QObject *parent)
    : QObject(parent)
{
}

void DraftStore::setSettings(SettingsManager *settings)
{
    if (m_settings == settings)
        return;
    if (m_settings)
        m_settings->disconnect(this);
    m_settings = settings;
    if (m_settings) {
        connect(m_settings, &SettingsManager::sessionChanged, this,
                &DraftStore::reloadScratchpad);
    }
    reloadScratchpad();
}

void DraftStore::setClient(MatrixClient *client)
{
    if (m_client == client)
        return;
    if (m_client)
        m_client->disconnect(this);
    m_client = client;
    m_memory.clear();
    if (m_client) {
        connect(m_client, &MatrixClient::loggedOut, this, [this] {
            m_memory.clear();
            // The note stays under the account's stored slug, like a room
            // draft; only the in-memory copy goes with the session.
            if (m_scratchpad.isEmpty())
                return;
            m_scratchpad.clear();
            Q_EMIT scratchpadTextChanged();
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
    if (!m_client || realRoomId.isEmpty())
        return false;
    const RoomInfo info = m_client->roomInfo(realRoomId);
    if (info.id.isEmpty())
        return false;
    // Persist only on an affirmative "not encrypted": a just-joined room reads
    // encrypted=false before its encryption state has synced.
    return info.encryptionKnown && !info.encrypted;
}

void DraftStore::save(const QString &draftKey, const QString &realRoomId,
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
    if (persistAllowed(realRoomId)) {
        m_memory.remove(draftKey);
        if (m_settings)
            m_settings->setRoomDraft(draftKey, draft);
        return;
    }
    m_memory.insert(draftKey, draft);
    if (m_settings)
        m_settings->setRoomDraft(draftKey, {});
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
    if (m_settings)
        m_settings->setRoomDraft(draftKey, {});
}

void DraftStore::setScratchpadText(const QString &text)
{
    if (m_scratchpad == text)
        return;
    m_scratchpad = text;
    // Storage refuses without an active account; the note stays in memory and
    // the next account switch reloads over it, like the composer's unsaved
    // text on a session change.
    if (m_settings)
        m_settings->setScratchpadText(text);
    Q_EMIT scratchpadTextChanged();
}

void DraftStore::reloadScratchpad()
{
    const QString text =
        m_settings ? m_settings->scratchpadText() : QString();
    if (m_scratchpad == text)
        return;
    m_scratchpad = text;
    Q_EMIT scratchpadTextChanged();
}

bool DraftStore::moveToRoomDraft(const QString &roomId)
{
    const QString text = m_scratchpad;
    if (text.isEmpty() || !m_client || !m_client->isLoggedIn())
        return false;
    if (roomId.isEmpty() || m_client->roomInfo(roomId).id.isEmpty())
        return false;
    const bool openHere = m_composer && m_composer->roomId() == roomId;
    if (openHere
        && (m_composer->isEditing() || m_composer->isReplying()
            || !m_composer->threadTargetRootId().isEmpty()
            || !m_composer->text().isEmpty()))
        return false;
    if (openHere) {
        // The open room reads its draft back only on a room switch, so stage
        // the note into the composer; its debounced save becomes the draft.
        m_composer->setText(text);
    } else {
        QVariantMap draft;
        draft.insert(QStringLiteral("text"), text);
        save(roomId, roomId, draft);
    }
    setScratchpadText(QString());
    return true;
}
