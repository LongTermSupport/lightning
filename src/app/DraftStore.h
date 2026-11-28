#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QVariantMap>

class MatrixClient;
class MessageComposer;
class SettingsManager;

// Composer drafts, scoped to (account, room[, thread root]).
//
// Drafts in unencrypted rooms persist (account-scoped QSettings, bounded LRU).
// Drafts in encrypted rooms are memory-only, because encrypted-room plaintext
// is never persisted; a room whose encryption state is unknown counts as
// encrypted. Drafts hold text, mentions and the reply target only, and are
// never logged.
//
// The scratchpad is the account's private note area: plain text typed by the
// user, never sent, persisted per account like an unencrypted-room draft and
// never logged or exported. Moving a note makes it the chosen room's draft;
// for the open room it is staged into the composer for review, so nothing is
// ever sent by the move itself.
class DraftStore : public QObject
{
    Q_OBJECT

    Q_PROPERTY(QString scratchpadText READ scratchpadText
               WRITE setScratchpadText NOTIFY scratchpadTextChanged)
    Q_PROPERTY(bool scratchpadEmpty READ scratchpadEmpty
               NOTIFY scratchpadTextChanged)

public:
    explicit DraftStore(QObject *parent = nullptr);

    void setSettings(SettingsManager *settings);
    void setClient(MatrixClient *client);
    void setComposer(MessageComposer *composer) { m_composer = composer; }

    void save(const QString &draftKey, const QString &realRoomId,
              const QVariantMap &draft);
    QVariantMap load(const QString &draftKey) const;
    void clear(const QString &draftKey);

    void clearMemoryDrafts() { m_memory.clear(); }

    QString scratchpadText() const { return m_scratchpad; }
    bool scratchpadEmpty() const { return m_scratchpad.isEmpty(); }
    void setScratchpadText(const QString &text);

    // Writes the scratchpad note as `roomId`'s draft and clears the note.
    // Returns false (keeping the note) when the note is empty, there is no
    // session, the room is unknown, or the room is open with a busy composer
    // whose next save would clobber the moved draft.
    Q_INVOKABLE bool moveToRoomDraft(const QString &roomId);

    static bool draftIsEmpty(const QVariantMap &draft);

Q_SIGNALS:
    void scratchpadTextChanged();

private:
    bool persistAllowed(const QString &realRoomId) const;
    void reloadScratchpad();

    SettingsManager *m_settings = nullptr;
    MatrixClient *m_client = nullptr;
    MessageComposer *m_composer = nullptr;
    QHash<QString, QVariantMap> m_memory;
    QString m_scratchpad;
};
