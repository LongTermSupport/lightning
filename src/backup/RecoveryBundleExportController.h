#pragma once

#include "backup/BackupFile.h"

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <functional>
#include <memory>

class MatrixClient;
class SettingsManager;
class QTemporaryDir;

// Builds a recovery bundle: the SDK's passphrase-encrypted room-key export
// plus optional portable settings and a clear manifest. Key exports use the
// SDK's strict private staging; a retired export keeps its staging until that
// exact writer reports its terminal, without blocking the next account. ZIP
// preparation and writing run on a worker; only the publication boundary is
// cancellable and the previous destination survives a cancelled attempt.
class RecoveryBundleExportController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(int collected READ collected NOTIFY changed)
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString message READ message NOTIFY changed)
    Q_PROPERTY(bool resultOk READ resultOk NOTIFY changed)
    Q_PROPERTY(QString resultMessage READ resultMessage NOTIFY changed)
    Q_PROPERTY(int minimumLength READ minimumLength CONSTANT)
    Q_PROPERTY(int requiredStrength READ requiredStrength CONSTANT)

public:
    explicit RecoveryBundleExportController(QObject *parent = nullptr);
    ~RecoveryBundleExportController() override;

    void setClient(MatrixClient *client);
    void setSettings(SettingsManager *settings);
    void setAccountId(const QString &accountId);
    QString accountId() const { return m_accountId; }
    void setExportTimeoutMs(int ms);
    // Tests only: gives the private key staging a known parent.
    void setStagingRoot(const QString &root);
    // Tests only: runs on the ZIP worker before every cancellation check.
    void setPreparationGateForTest(std::function<void()> gate);
    bool workerActive() const { return !m_publishJobs.isEmpty(); }

    bool available() const;
    bool busy() const;
    int collected() const { return m_collected; }
    QString state() const { return m_state; }
    QString message() const { return m_message; }
    bool resultOk() const { return m_resultOk; }
    QString resultMessage() const { return m_resultMessage; }
    int minimumLength() const;
    int requiredStrength() const;

    Q_INVOKABLE int strength(const QString &passphrase) const;
    Q_INVOKABLE QString localProblem(const QString &passphrase,
                                     const QString &confirmation) const;
    Q_INVOKABLE QString suggestedFileName() const;
    // scope is "all" or "selected"; an empty selected set is an error, never
    // an alias for every room.
    Q_INVOKABLE bool start(const QUrl &target, const QString &passphrase,
                           const QString &confirmation, const QString &scope,
                           const QStringList &roomIds, bool includeSettings,
                           bool overwrite);
    // Detaches the UI from the running export. A retired key writer keeps its
    // staging until its terminal; a retired ZIP worker is cancelled before
    // publication and releases its own staging when it returns.
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clear();

Q_SIGNALS:
    void changed();

private Q_SLOTS:
    void onKeyProgress(quint64 opId, int collected);
    void onKeyFinished(quint64 opId, bool ok, int exported,
                       const QString &category);
    void onTimeout();

private:
    struct Job;

    void setError(const QString &category);
    void setSuccess(const QString &message);
    void retireKeyWriter(const QString &reason);
    void retirePublisher();
    void startPublication(const std::shared_ptr<Job> &job);
    void onPublishFinished(const std::shared_ptr<Job> &job,
                           const backup::WriteResult &result);
    bool runMatches(const Job &job) const;
    void releaseUiState();

    MatrixClient *m_client = nullptr;
    SettingsManager *m_settings = nullptr;
    QString m_accountId;
    QString m_stagingRoot;
    quint64 m_generation = 1;
    quint64 m_nextPublishId = 0;
    std::function<void()> m_preparationGate;

    QString m_state = QStringLiteral("idle");
    QString m_message;
    bool m_resultOk = false;
    QString m_resultMessage;
    int m_collected = 0;

    std::shared_ptr<Job> m_activeKey;
    std::shared_ptr<Job> m_activePublish;
    QHash<quint64, std::shared_ptr<Job>> m_retiredKey;
    QHash<quint64, std::shared_ptr<Job>> m_publishJobs;
    QTimer m_timeout;
};
