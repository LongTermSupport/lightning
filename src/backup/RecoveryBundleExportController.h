#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>

#include <memory>

class RoomKeyExportController;
class SettingsManager;
class QTemporaryDir;

// Builds a recovery bundle: the SDK's passphrase-encrypted room-key export
// plus optional portable settings and a clear manifest. The key export is
// asynchronous and the ZIP is written only after it settles; an empty selected
// room set is refused rather than treated as every room.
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

    void setKeyExport(RoomKeyExportController *keys);
    void setSettings(SettingsManager *settings);
    void setAccountId(const QString &accountId);
    QString accountId() const { return m_accountId; }
    void setTimeoutMs(int ms);

    bool available() const;
    bool busy() const;
    int collected() const;
    QString state() const { return m_state; }
    QString message() const { return m_message; }
    bool resultOk() const { return m_resultOk; }
    QString resultMessage() const { return m_resultMessage; }
    int minimumLength() const;
    int requiredStrength() const;

    Q_INVOKABLE int strength(const QString &passphrase) const;
    Q_INVOKABLE QString localProblem(const QString &passphrase,
                                     const QString &confirmation) const;
    Q_INVOKABLE bool targetExists(const QUrl &fileUrl) const;
    Q_INVOKABLE QString suggestedFileName() const;
    // scope is "all" or "selected"; an empty selected set is an error, never
    // an alias for every room.
    Q_INVOKABLE bool start(const QUrl &target, const QString &passphrase,
                           const QString &confirmation, const QString &scope,
                           const QStringList &roomIds, bool includeSettings,
                           bool overwrite);
    // Before the key export settles this stops the bundle from being written;
    // the SDK export itself may still finish and is never retried.
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void clear();

Q_SIGNALS:
    void changed();

private Q_SLOTS:
    void onKeyFinished(bool ok, int exported);
    void writeBundleNow();
    void onTimeout();

private:
    void setError(const QString &category);
    void setSuccess(const QString &message);
    void finishCleanly();
    bool runMatches() const;

    RoomKeyExportController *m_keys = nullptr;
    SettingsManager *m_settings = nullptr;
    QString m_accountId;

    QString m_state = QStringLiteral("idle");
    QString m_message;
    bool m_resultOk = false;
    QString m_resultMessage;

    QString m_targetPath;
    QString m_scope;
    QStringList m_roomIds;
    bool m_includeSettings = false;
    bool m_overwrite = false;
    bool m_waitingKeys = false;
    bool m_cancelRequested = false;
    QString m_runAccountId;
    QString m_keyPath;
    std::unique_ptr<QTemporaryDir> m_staging;
    QTimer m_timeout;
};
