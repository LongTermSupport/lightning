#pragma once

#include <QObject>
#include <QString>

class DraftStore;
class MatrixClient;
class MessageComposer;
class SettingsManager;

// The account's private note area: plain text typed by the user, never sent,
// persisted per account like an unencrypted-room draft and never logged or
// exported. It is NOT an encrypted note store.
//
// Moving a note makes it the chosen room's draft (DraftStore, which keeps
// encrypted-room drafts memory-only); for the room whose composer is open the
// note is staged straight into that composer for review, and the move is
// refused — keeping the note — when the composer's next draft save would
// clobber it. Nothing here has a send path.
class ScratchpadController : public QObject
{
    Q_OBJECT

    Q_PROPERTY(QString scratchpadText READ scratchpadText
               WRITE setScratchpadText NOTIFY scratchpadTextChanged)
    Q_PROPERTY(bool scratchpadEmpty READ scratchpadEmpty
               NOTIFY scratchpadTextChanged)

public:
    explicit ScratchpadController(QObject *parent = nullptr);

    void setSettings(SettingsManager *settings);
    void setClient(MatrixClient *client);
    void setDrafts(DraftStore *drafts) { m_drafts = drafts; }
    void setComposer(MessageComposer *composer) { m_composer = composer; }

    QString scratchpadText() const { return m_text; }
    bool scratchpadEmpty() const { return m_text.isEmpty(); }
    void setScratchpadText(const QString &text);

    // Writes the note as `roomId`'s draft and clears the note. Returns false
    // (keeping the note) when the note is empty, there is no session, the
    // room is unknown, or the room is open with a busy composer.
    Q_INVOKABLE bool moveToRoomDraft(const QString &roomId);

Q_SIGNALS:
    void scratchpadTextChanged();

private:
    void reloadScratchpad();

    SettingsManager *m_settings = nullptr;
    MatrixClient *m_client = nullptr;
    DraftStore *m_drafts = nullptr;
    MessageComposer *m_composer = nullptr;
    QString m_text;
};
