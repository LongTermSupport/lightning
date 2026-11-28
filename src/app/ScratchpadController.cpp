#include "app/ScratchpadController.h"

#include "app/DraftStore.h"
#include "app/SettingsManager.h"
#include "models/MessageComposer.h"
#include "matrix/MatrixClient.h"

ScratchpadController::ScratchpadController(QObject *parent)
    : QObject(parent)
{
}

void ScratchpadController::setSettings(SettingsManager *settings)
{
    if (m_settings == settings)
        return;
    if (m_settings)
        m_settings->disconnect(this);
    m_settings = settings;
    if (m_settings) {
        connect(m_settings, &SettingsManager::sessionChanged, this,
                &ScratchpadController::reloadScratchpad);
    }
    reloadScratchpad();
}

void ScratchpadController::setClient(MatrixClient *client)
{
    if (m_client == client)
        return;
    if (m_client)
        m_client->disconnect(this);
    m_client = client;
    if (m_client) {
        connect(m_client, &MatrixClient::loggedOut, this, [this] {
            // The note stays under the account's stored slug, like a room
            // draft; only the in-memory copy goes with the session.
            if (m_text.isEmpty())
                return;
            m_text.clear();
            Q_EMIT scratchpadTextChanged();
        });
    }
}

void ScratchpadController::setScratchpadText(const QString &text)
{
    if (m_text == text)
        return;
    m_text = text;
    // Storage refuses without an active account; the note stays in memory
    // and the next account switch reloads over it, like the composer's
    // unsaved text on a session change.
    if (m_settings)
        m_settings->setScratchpadText(text);
    Q_EMIT scratchpadTextChanged();
}

void ScratchpadController::reloadScratchpad()
{
    const QString text = m_settings ? m_settings->scratchpadText() : QString();
    if (m_text == text)
        return;
    m_text = text;
    Q_EMIT scratchpadTextChanged();
}

bool ScratchpadController::moveToRoomDraft(const QString &roomId)
{
    const QString text = m_text;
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
        if (m_drafts)
            m_drafts->save(roomId, roomId, draft);
    }
    setScratchpadText(QString());
    return true;
}
