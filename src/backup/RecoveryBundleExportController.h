#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <memory>

class MatrixClient;
class SettingsManager;
class QTemporaryDir;

// Builds a recovery bundle: the SDK's passphrase-encrypted room-key export
// plus optional portable settings and a clear manifest. The key export uses
// the SDK's strict staging policy (never a direct destination write) and its
// private staging is kept until the accepted writer reports its terminal, even
// if the UI detached. An empty selected room set is refused rather than
// treated as every room.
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

    void setClient(MatrixClient *client);
    void setSettings(SettingsManager *settings);
    void setAccountId(const QString &accountId);
    QString accountId() const { return m_accountId; }
    void setExportTimeoutMs(int ms);
    // Tests only: gives the private key-export staging a known parent.
    void setStagingRoot(const QString &root);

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
    // Detaches the UI from the running export; the staging directory stays
    // until the accepted writer reports its terminal and is never published.
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clear();

Q_SIGNALS:
    void changed();

private Q_SLOTS:
    void onKeyProgress(quint64 opId, int collected);
    void onKeyFinished(quint64 opId, bool ok, int exported,
                       const QString &category);
    void onTimeout();
    void publishNow();

private:
    void setError(const QString &category);
    void setSuccess(const QString &message);
    void releaseStaging();
    bool runMatches() const;

    MatrixClient *m_client = nullptr;
    SettingsManager *m_settings = nullptr;
    QString m_accountId;
    QString m_stagingRoot;
    quint64 m_generation = 1;

    QString m_state = QStringLiteral("idle");
    QString m_message;
    bool m_resultOk = false;
    QString m_resultMessage;
    int m_collected = 0;

    QString m_targetPath;
    QString m_scope;
    QStringList m_roomIds;
    bool m_includeSettings = false;
    bool m_overwrite = false;
    quint64 m_keyOp = 0;
    quint64 m_keyGeneration = 0;
    bool m_keySettled = true;
    bool m_detached = false;
    QString m_keyPath;
    std::unique_ptr<QTemporaryDir> m_staging;
    QTimer m_timeout;
};
