#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <functional>
#include <utility>

class QEvent;
class SettingsManager;

// A local presentation lock, not encryption: it hides the window and stops
// message previews, while the store and files on disk stay readable to the OS.
class AppLockController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled NOTIFY stateChanged)
    Q_PROPERTY(bool locked READ locked NOTIFY stateChanged)
    Q_PROPERTY(int timeoutMinutes READ timeoutMinutes
                   WRITE setTimeoutMinutes NOTIFY stateChanged)
    Q_PROPERTY(int failedAttempts READ failedAttempts NOTIFY stateChanged)
    Q_PROPERTY(bool resetInProgress READ resetInProgress NOTIFY stateChanged)
    Q_PROPERTY(QString resetError READ resetError NOTIFY stateChanged)

public:
    explicit AppLockController(SettingsManager *settings,
                               QObject *parent = nullptr);
    ~AppLockController() override;

    static constexpr int kMinPasscodeLength = 4;
    static constexpr int kMaxPasscodeLength = 12;
    static constexpr int kDefaultTimeoutMinutes = 5;
    static constexpr int kMaxTimeoutMinutes = 120;
    static constexpr int kPbkdf2Iterations = 150000;

    bool enabled() const;
    bool locked() const { return m_locked; }
    int timeoutMinutes() const { return m_timeoutMinutes; }
    int failedAttempts() const { return m_failedAttempts; }
    bool resetInProgress() const { return m_resetInProgress; }
    QString resetError() const { return m_resetError; }

    static QByteArray derive(const QString &passcode, const QByteArray &salt,
                             int iterations);
    Q_INVOKABLE QString passcodeProblem(const QString &passcode) const;
    Q_INVOKABLE bool setPasscode(const QString &passcode);
    Q_INVOKABLE bool changePasscode(const QString &current,
                                    const QString &next);
    Q_INVOKABLE bool disable(const QString &passcode);
    Q_INVOKABLE void lockNow();
    Q_INVOKABLE bool unlock(const QString &passcode);
    Q_INVOKABLE int accountCount() const;
    Q_INVOKABLE void resetForForgottenPasscode();
    Q_INVOKABLE void noteActivity();

    void setTimeoutMinutes(int minutes);
    void setAccountSource(std::function<QStringList()> source)
    { m_accountSource = std::move(source); }
    void setAccountRemover(std::function<void(const QString &)> remover)
    { m_accountRemover = std::move(remover); }

    void setPbkdf2IterationsForTest(int iterations)
    { m_iterations = iterations > 0 ? iterations : kPbkdf2Iterations; }
    void setIdleTimeoutMsForTest(int ms) { m_testIdleMs = ms; }
    void setResetTimeoutMsForTest(int ms) { m_resetTimeoutMs = ms; }

Q_SIGNALS:
    void stateChanged();
    void lockedChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setLocked(bool locked);
    void startIdleTimer();
    void stopIdleTimer();
    bool verify(const QString &passcode) const;
    void storePasscode(const QString &passcode);
    void clearLockMaterial();
    void advanceReset();
    void finishReset();
    void failReset();
    int idleIntervalMs() const;

    SettingsManager *m_settings = nullptr;
    bool m_locked = false;
    bool m_filterInstalled = false;
    int m_timeoutMinutes = kDefaultTimeoutMinutes;
    int m_failedAttempts = 0;
    int m_iterations = kPbkdf2Iterations;
    int m_testIdleMs = -1;
    QTimer m_idleTimer;
    std::function<QStringList()> m_accountSource;
    std::function<void(const QString &)> m_accountRemover;
    bool m_resetInProgress = false;
    QString m_resetError;
    QString m_resetPendingId;
    QElapsedTimer m_resetElapsed;
    int m_resetTimeoutMs = 60000;
    QTimer m_resetTimer;
};
