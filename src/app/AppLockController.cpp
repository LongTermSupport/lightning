#include "app/AppLockController.h"

#include "app/SettingsManager.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QEvent>
#include <QMessageAuthenticationCode>
#include <QRandomGenerator>

#include <algorithm>

namespace {

constexpr int kResetPollMs = 250;

QByteArray randomSalt()
{
    QByteArray salt;
    salt.reserve(16);
    for (int i = 0; i < 2; ++i) {
        const quint64 value = QRandomGenerator::system()->generate64();
        salt.append(reinterpret_cast<const char *>(&value), sizeof(value));
    }
    return salt;
}

bool constantTimeEquals(const QByteArray &a, const QByteArray &b)
{
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (qsizetype i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a.at(i) ^ b.at(i));
    return diff == 0;
}

} // namespace

AppLockController::AppLockController(SettingsManager *settings, QObject *parent)
    : QObject(parent)
    , m_settings(settings)
    , m_timeoutMinutes(qBound(0, settings ? settings->appLockTimeoutMinutes()
                                          : kDefaultTimeoutMinutes,
                              kMaxTimeoutMinutes))
{
    m_idleTimer.setSingleShot(true);
    m_idleTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_idleTimer, &QTimer::timeout, this, [this] {
        if (enabled())
            lockNow();
    });
    m_resetTimer.setInterval(kResetPollMs);
    m_resetTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_resetTimer, &QTimer::timeout, this,
            &AppLockController::advanceReset);

    if (auto *app = QCoreApplication::instance()) {
        app->installEventFilter(this);
        m_filterInstalled = true;
    }
    m_locked = enabled();
    if (!m_locked)
        startIdleTimer();
}

AppLockController::~AppLockController()
{
    if (m_filterInstalled) {
        if (auto *app = QCoreApplication::instance())
            app->removeEventFilter(this);
    }
}

bool AppLockController::enabled() const
{
    return m_settings && !m_settings->appLockHash().isEmpty()
        && !m_settings->appLockSalt().isEmpty();
}

QByteArray AppLockController::derive(const QString &passcode,
                                     const QByteArray &salt, int iterations)
{
    // PBKDF2-HMAC-SHA256 (RFC 8018) over QtCore's HMAC, since
    // QPasswordDigestor lives in QtNetwork.
    static constexpr int kLength = 32;
    const QByteArray key = passcode.toUtf8();
    const int rounds = std::max(1, iterations);
    QByteArray result;
    result.reserve(kLength);
    for (quint32 block = 1; result.size() < kLength; ++block) {
        QByteArray input = salt;
        input.append(char((block >> 24) & 0xff));
        input.append(char((block >> 16) & 0xff));
        input.append(char((block >> 8) & 0xff));
        input.append(char(block & 0xff));
        QByteArray u = QMessageAuthenticationCode::hash(
            input, key, QCryptographicHash::Sha256);
        QByteArray t = u;
        for (int i = 1; i < rounds; ++i) {
            u = QMessageAuthenticationCode::hash(
                u, key, QCryptographicHash::Sha256);
            for (qsizetype j = 0; j < t.size(); ++j)
                t[j] = char(t.at(j) ^ u.at(j));
        }
        result.append(t);
    }
    return result.left(kLength);
}

QString AppLockController::passcodeProblem(const QString &passcode) const
{
    if (passcode.size() < kMinPasscodeLength)
        return tr("Use at least %1 digits.").arg(kMinPasscodeLength);
    if (passcode.size() > kMaxPasscodeLength)
        return tr("Use at most %1 digits.").arg(kMaxPasscodeLength);
    for (const QChar c : passcode) {
        if (!c.isDigit())
            return tr("Use digits only.");
    }
    return {};
}

bool AppLockController::verify(const QString &passcode) const
{
    if (!enabled())
        return false;
    const QByteArray salt =
        QByteArray::fromBase64(m_settings->appLockSalt().toLatin1());
    const QByteArray hash =
        QByteArray::fromBase64(m_settings->appLockHash().toLatin1());
    if (salt.isEmpty() || hash.isEmpty())
        return false;
    const int iterations = m_settings->appLockIterations() > 0
        ? m_settings->appLockIterations() : kPbkdf2Iterations;
    return constantTimeEquals(derive(passcode, salt, iterations), hash);
}

void AppLockController::storePasscode(const QString &passcode)
{
    const QByteArray salt = randomSalt();
    const int iterations = m_iterations > 0 ? m_iterations : kPbkdf2Iterations;
    m_settings->setAppLockSalt(QString::fromLatin1(salt.toBase64()));
    m_settings->setAppLockIterations(iterations);
    m_settings->setAppLockHash(QString::fromLatin1(
        derive(passcode, salt, iterations).toBase64()));
}

void AppLockController::clearLockMaterial()
{
    m_settings->setAppLockHash(QString());
    m_settings->setAppLockSalt(QString());
    m_settings->setAppLockIterations(0);
}

bool AppLockController::setPasscode(const QString &passcode)
{
    if (enabled() || locked() || !passcodeProblem(passcode).isEmpty())
        return false;
    storePasscode(passcode);
    m_failedAttempts = 0;
    startIdleTimer();
    Q_EMIT stateChanged();
    return true;
}

bool AppLockController::changePasscode(const QString &current,
                                       const QString &next)
{
    if (!enabled() || !verify(current)
        || !passcodeProblem(next).isEmpty())
        return false;
    storePasscode(next);
    m_failedAttempts = 0;
    Q_EMIT stateChanged();
    return true;
}

bool AppLockController::disable(const QString &passcode)
{
    if (!enabled())
        return true;
    if (!verify(passcode))
        return false;
    clearLockMaterial();
    m_failedAttempts = 0;
    setLocked(false);
    Q_EMIT stateChanged();
    return true;
}

void AppLockController::lockNow()
{
    if (!enabled() || locked())
        return;
    m_failedAttempts = 0;
    setLocked(true);
}

bool AppLockController::unlock(const QString &passcode)
{
    if (!locked())
        return true;
    if (!verify(passcode)) {
        ++m_failedAttempts;
        Q_EMIT stateChanged();
        return false;
    }
    m_failedAttempts = 0;
    setLocked(false);
    Q_EMIT stateChanged();
    return true;
}

void AppLockController::setLocked(bool locked)
{
    if (m_locked == locked)
        return;
    m_locked = locked;
    if (m_locked)
        stopIdleTimer();
    else
        startIdleTimer();
    Q_EMIT lockedChanged();
    Q_EMIT stateChanged();
}

void AppLockController::setTimeoutMinutes(int minutes)
{
    const int next = qBound(0, minutes, kMaxTimeoutMinutes);
    if (m_timeoutMinutes == next)
        return;
    m_timeoutMinutes = next;
    if (m_settings)
        m_settings->setAppLockTimeoutMinutes(next);
    if (!m_locked)
        startIdleTimer();
    Q_EMIT stateChanged();
}

int AppLockController::idleIntervalMs() const
{
    if (m_testIdleMs >= 0)
        return m_testIdleMs;
    return m_timeoutMinutes * 60000;
}

void AppLockController::startIdleTimer()
{
    if (!enabled() || m_locked || idleIntervalMs() <= 0)
        return;
    m_idleTimer.start(idleIntervalMs());
}

void AppLockController::stopIdleTimer()
{
    m_idleTimer.stop();
}

void AppLockController::noteActivity()
{
    if (m_locked || !m_idleTimer.isActive())
        return;
    m_idleTimer.start(idleIntervalMs());
}

bool AppLockController::eventFilter(QObject *watched, QEvent *event)
{
    switch (event->type()) {
    case QEvent::KeyPress:
    case QEvent::MouseButtonPress:
    case QEvent::MouseMove:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
        noteActivity();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

int AppLockController::accountCount() const
{
    return m_accountSource ? m_accountSource().size() : 0;
}

void AppLockController::resetForForgottenPasscode()
{
    if (!m_locked || !enabled() || m_resetInProgress)
        return;
    m_resetError.clear();
    if (accountCount() == 0) {
        finishReset();
        return;
    }
    m_resetInProgress = true;
    m_resetPendingId.clear();
    m_resetElapsed.start();
    m_resetTimer.start();
    Q_EMIT stateChanged();
    advanceReset();
}

void AppLockController::advanceReset()
{
    if (!m_resetInProgress)
        return;
    const QStringList current = m_accountSource ? m_accountSource()
                                                : QStringList{};
    if (current.isEmpty()) {
        finishReset();
        return;
    }
    if (!m_resetPendingId.isEmpty()) {
        if (!current.contains(m_resetPendingId)) {
            m_resetPendingId.clear();
        } else if (m_resetElapsed.elapsed() >= m_resetTimeoutMs) {
            failReset();
            return;
        } else {
            return;
        }
    }
    if (!m_accountRemover) {
        failReset();
        return;
    }
    m_resetPendingId = current.first();
    m_resetElapsed.restart();
    m_accountRemover(m_resetPendingId);
}

void AppLockController::finishReset()
{
    m_resetTimer.stop();
    m_resetPendingId.clear();
    m_resetInProgress = false;
    m_resetError.clear();
    clearLockMaterial();
    m_failedAttempts = 0;
    setLocked(false);
    Q_EMIT stateChanged();
}

void AppLockController::failReset()
{
    m_resetTimer.stop();
    m_resetPendingId.clear();
    m_resetInProgress = false;
    m_resetError = tr("The accounts could not be signed out. Nothing was "
                      "deleted, and Lightning stays locked.");
    Q_EMIT stateChanged();
}
