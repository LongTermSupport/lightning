#pragma once

#include <QObject>
#include <QHash>
#include <QVariantList>

#include "matrix/TimelineEvent.h"

class MatrixClient;
class QTimer;
class SettingsManager;

// The creator's app only: schedules an ordinary poll end while it is running.
// It is a best-effort reminder, never a protocol close-time guarantee.
class PollCloseController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)
public:
    explicit PollCloseController(QObject *parent = nullptr);

    void setClient(MatrixClient *client);
    void setSettings(SettingsManager *settings);
    void setActiveUser(const QString &userId);
    void reload();

    int revision() const { return m_revision; }

    Q_INVOKABLE void schedule(const QString &roomId, const QString &threadRootId,
                              const QString &eventId, qint64 closeAtMs,
                              const QString &token = QString());
    Q_INVOKABLE QString beginPending(const QString &roomId,
                                     const QString &threadRootId,
                                     const QString &question, qint64 closeAtMs);
    // Ties the pending intent to the SDK transaction (or the confirmed event
    // identity) the create operation reported.
    Q_INVOKABLE void bindPending(const QString &token,
                                 const QString &transactionId);
    Q_INVOKABLE void cancelPending(const QString &token);
    Q_INVOKABLE int pendingCount() const { return m_pending.size(); }
    Q_INVOKABLE void remove(const QString &roomId, const QString &eventId);
    // Resolved to the local echo whose question matches, after the send queue
    // accepts the poll. Memory only; nothing is persisted without an event id.
    Q_INVOKABLE void schedulePending(const QString &roomId,
                                     const QString &threadRootId,
                                     const QString &question, qint64 closeAtMs);
    Q_INVOKABLE qint64 closeAt(const QString &roomId, const QString &eventId) const;
    Q_INVOKABLE QVariantList entries() const;

    void setNowForTest(qint64 ms) { m_nowForTest = ms; }
    void checkNowForTest();

Q_SIGNALS:
    void changed();

private:
    struct Entry {
        QString roomId;
        QString threadRootId;
        QString eventId;
        qint64 closeAtMs = 0;
        QString dispatchId;
        QString token;
    };
    void arm();
    void checkDue();
    void sweep();
    void persist();
    void observe(const QString &roomId, const TimelineEvent &event);
    qint64 now() const;
    void removeAt(int index);

    MatrixClient *m_client = nullptr;
    SettingsManager *m_settings = nullptr;
    QString m_userId;
    QList<Entry> m_entries;
    struct Pending {
        QString roomId;
        QString threadRootId;
        QString question;
        qint64 closeAtMs = 0;
        QString userId;
        QString transactionId;
        QString token;
        bool sawEcho = false;
    };
    QList<Pending> m_pending;
    struct SeenEcho {
        QString transactionId;
        QString roomId;
        QString threadRootId;
        QString question;
        QString sender;
        QString eventId;
    };
    QList<SeenEcho> m_seenEchoes;
    bool pendingMatches(const Pending &pending, const QString &roomId,
                        const TimelineEvent &event) const;
    void claimPending(int index, const QString &roomId, const QString &eventId);
    struct Dispatch { QString key; quint64 generation = 0; };
    QHash<quint64, Dispatch> m_dispatchOps;
    QTimer *m_timer = nullptr;
    qint64 m_nowForTest = 0;
    int m_revision = 0;
    quint64 m_generation = 0;
};
