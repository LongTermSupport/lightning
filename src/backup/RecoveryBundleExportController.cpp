#include "backup/RecoveryBundleExportController.h"

#include "app/RoomKeyExportController.h"
#include "app/SettingsManager.h"
#include "backup/BackupFile.h"
#include "backup/BackupManifest.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

#include <algorithm>

namespace {

constexpr int kDefaultTimeoutMs = 10 * 60 * 1000;

bool privateKeyFile(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink() || !info.isFile() || info.size() <= 0)
        return false;
    QFile::setPermissions(path, QFileDevice::ReadOwner
                                    | QFileDevice::WriteOwner);
    return true;
}

}

RecoveryBundleExportController::RecoveryBundleExportController(QObject *parent)
    : QObject(parent)
{
    m_timeout.setSingleShot(true);
    connect(&m_timeout, &QTimer::timeout, this,
            &RecoveryBundleExportController::onTimeout);
}

void RecoveryBundleExportController::setKeyExport(RoomKeyExportController *keys)
{
    if (m_keys == keys)
        return;
    if (m_keys)
        m_keys->disconnect(this);
    m_keys = keys;
    if (m_keys) {
        connect(m_keys, &RoomKeyExportController::finished, this,
                &RecoveryBundleExportController::onKeyFinished);
        connect(m_keys, &RoomKeyExportController::stateChanged, this,
                &RecoveryBundleExportController::changed);
    }
    Q_EMIT changed();
}

void RecoveryBundleExportController::setSettings(SettingsManager *settings)
{
    m_settings = settings;
}

void RecoveryBundleExportController::setAccountId(const QString &accountId)
{
    if (m_accountId == accountId)
        return;
    m_accountId = accountId;
    if (busy()) {
        // The pending SDK export can only settle for the account that started
        // it; discard its output instead of writing it into the new account.
        m_cancelRequested = true;
        m_message = tr("The account changed. No recovery bundle will be "
                       "written; start the backup again for this account.");
        Q_EMIT changed();
        return;
    }
    clear();
}

void RecoveryBundleExportController::setTimeoutMs(int ms)
{
    m_timeout.setInterval(ms > 0 ? ms : kDefaultTimeoutMs);
}

bool RecoveryBundleExportController::available() const
{
    return m_keys && m_keys->available();
}

bool RecoveryBundleExportController::busy() const
{
    return m_state == QLatin1String("exporting")
        || m_state == QLatin1String("writing")
        || m_state == QLatin1String("cancelling");
}

int RecoveryBundleExportController::collected() const
{
    return m_keys ? m_keys->collected() : 0;
}

int RecoveryBundleExportController::minimumLength() const
{
    return RoomKeyExportController::kMinimumLength;
}

int RecoveryBundleExportController::requiredStrength() const
{
    return RoomKeyExportController::kRequiredStrength;
}

int RecoveryBundleExportController::strength(const QString &passphrase) const
{
    return RoomKeyExportController::strengthOf(passphrase);
}

QString RecoveryBundleExportController::localProblem(
    const QString &passphrase, const QString &confirmation) const
{
    return RoomKeyExportController::localProblem(passphrase, confirmation);
}

bool RecoveryBundleExportController::targetExists(const QUrl &fileUrl) const
{
    if (!fileUrl.isValid() || !fileUrl.isLocalFile())
        return false;
    const QFileInfo info(fileUrl.toLocalFile());
    return info.exists() && !info.isDir();
}

QString RecoveryBundleExportController::suggestedFileName() const
{
    return QStringLiteral("lightning-recovery-%1.zip")
        .arg(QDate::currentDate().toString(Qt::ISODate));
}

bool RecoveryBundleExportController::start(const QUrl &target,
                                           const QString &passphrase,
                                           const QString &confirmation,
                                           const QString &scope,
                                           const QStringList &roomIds,
                                           bool includeSettings, bool overwrite)
{
    if (busy())
        return false;
    if (m_keys && m_keys->busy()) {
        setError(QStringLiteral("already_running"));
        return false;
    }
    if (!m_keys || !m_keys->available()) {
        setError(QStringLiteral("unavailable"));
        return false;
    }
    if (scope != QLatin1String("all") && scope != QLatin1String("selected")) {
        setError(QStringLiteral("invalid_scope"));
        return false;
    }
    QStringList unique;
    for (const QString &roomId : roomIds) {
        if (!roomId.isEmpty() && !unique.contains(roomId))
            unique.append(roomId);
    }
    if (scope == QLatin1String("selected") && unique.isEmpty()) {
        setError(QStringLiteral("empty_selection"));
        return false;
    }
    if (!target.isValid() || !target.isLocalFile()) {
        setError(QStringLiteral("invalid_path"));
        return false;
    }
    const QFileInfo targetInfo(target.toLocalFile());
    const QString targetPath = targetInfo.absoluteFilePath();
    if (targetPath.isEmpty() || targetInfo.isDir()
        || targetInfo.fileName().isEmpty()) {
        setError(QStringLiteral("invalid_path"));
        return false;
    }
    if (!QFileInfo(targetInfo.absolutePath()).isDir()) {
        setError(QStringLiteral("invalid_path"));
        return false;
    }
    if (m_accountId.isEmpty()) {
        setError(QStringLiteral("not_signed_in"));
        return false;
    }
    const QString problem = m_keys->localProblem(passphrase, confirmation);
    if (!problem.isEmpty()) {
        setError(problem);
        return false;
    }
    if (includeSettings && !m_settings) {
        setError(QStringLiteral("no_settings"));
        return false;
    }

    m_resultOk = false;
    m_resultMessage.clear();
    m_message.clear();
    m_targetPath = targetPath;
    m_scope = scope;
    m_roomIds = unique;
    m_includeSettings = includeSettings;
    m_overwrite = overwrite;
    m_cancelRequested = false;
    m_runAccountId = m_accountId;
    m_staging = std::make_unique<QTemporaryDir>();
    if (!m_staging->isValid()) {
        m_staging.reset();
        setError(QStringLiteral("staging"));
        return false;
    }
    m_keyPath = m_staging->filePath(QStringLiteral("room-keys.txt"));

    m_waitingKeys = true;
    m_state = QStringLiteral("exporting");
    m_message = tr("Exporting room keys…");
    Q_EMIT changed();
    m_timeout.start(m_timeout.interval() > 0 ? m_timeout.interval()
                                             : kDefaultTimeoutMs);

    const QUrl keyUrl = QUrl::fromLocalFile(m_keyPath);
    const bool started = scope == QLatin1String("all")
        ? m_keys->exportKeys(keyUrl, passphrase, confirmation)
        : m_keys->exportSelectedKeys(keyUrl, passphrase, confirmation, m_roomIds);
    if (!started) {
        m_timeout.stop();
        m_waitingKeys = false;
        const QString message = m_keys->resultMessage();
        finishCleanly();
        m_state = QStringLiteral("failed");
        m_resultOk = false;
        m_resultMessage = message;
        m_message = message;
        Q_EMIT changed();
        return false;
    }
    return true;
}

void RecoveryBundleExportController::cancel()
{
    if (m_waitingKeys) {
        m_cancelRequested = true;
        m_state = QStringLiteral("cancelling");
        m_message = tr("Cancelling… Room-key export may still finish; no "
                       "bundle will be written.");
        Q_EMIT changed();
        return;
    }
    if (m_state == QLatin1String("writing")) {
        // The write runs synchronously; the flag stops it before publication.
        m_cancelRequested = true;
        return;
    }
    clear();
}

void RecoveryBundleExportController::clear()
{
    if (busy())
        return;
    m_timeout.stop();
    m_waitingKeys = false;
    m_cancelRequested = false;
    m_staging.reset();
    m_keyPath.clear();
    m_targetPath.clear();
    m_scope.clear();
    m_roomIds.clear();
    m_includeSettings = false;
    m_overwrite = false;
    m_runAccountId.clear();
    m_state = QStringLiteral("idle");
    m_message.clear();
    m_resultOk = false;
    m_resultMessage.clear();
    Q_EMIT changed();
}

void RecoveryBundleExportController::onKeyFinished(bool ok, int exported)
{
    Q_UNUSED(exported);
    if (!m_waitingKeys)
        return;
    m_waitingKeys = false;
    m_timeout.stop();

    if (!ok) {
        const QString message = m_keys ? m_keys->resultMessage()
                                       : tr("The room-key export failed.");
        finishCleanly();
        m_state = QStringLiteral("failed");
        m_resultOk = false;
        m_resultMessage = message;
        m_message = message;
        Q_EMIT changed();
        return;
    }
    if (m_cancelRequested || !runMatches()) {
        finishCleanly();
        m_state = QStringLiteral("cancelled");
        m_resultOk = false;
        m_resultMessage = runMatches()
            ? tr("Cancelled. No recovery bundle was written.")
            : tr("The account changed. No recovery bundle was written.");
        m_message = m_resultMessage;
        Q_EMIT changed();
        return;
    }
    if (!privateKeyFile(m_keyPath)) {
        finishCleanly();
        setError(QStringLiteral("key_export"));
        return;
    }
    m_state = QStringLiteral("writing");
    m_message = tr("Writing the recovery bundle…");
    Q_EMIT changed();
    QTimer::singleShot(0, this, &RecoveryBundleExportController::writeBundleNow);
}

void RecoveryBundleExportController::writeBundleNow()
{
    if (m_state != QLatin1String("writing"))
        return;
    if (m_cancelRequested || !runMatches()) {
        finishCleanly();
        m_state = QStringLiteral("cancelled");
        m_resultOk = false;
        m_resultMessage = tr("Cancelled. No recovery bundle was written.");
        m_message = m_resultMessage;
        Q_EMIT changed();
        return;
    }

    backup::WriteRequest request;
    request.targetPath = m_targetPath;
    request.createdAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    request.appVersion = QCoreApplication::applicationVersion();
    request.scope = m_scope == QLatin1String("all") ? backup::Scope::AllRooms
                                                    : backup::Scope::SelectedRooms;
    request.selectedRoomCount = request.scope == backup::Scope::AllRooms
        ? 0 : m_roomIds.size();
    request.overwrite = m_overwrite;
    if (m_includeSettings) {
        QString error;
        request.settings = backup::settingsForBackup(
            m_settings, request.appVersion, request.createdAt, &error);
        if (request.settings.isEmpty()) {
            finishCleanly();
            setError(error.isEmpty() ? QStringLiteral("settings") : error);
            return;
        }
    }
    const QString keyPath = m_keyPath;
    request.writeKeys = [keyPath](const QString &path, QString *error) {
        if (!QFile::copy(keyPath, path)) {
            if (error)
                *error = QStringLiteral("key_copy");
            return false;
        }
        return privateKeyFile(path);
    };
    request.keepGoing = [this] { return !m_cancelRequested; };

    const backup::WriteResult result = backup::writeBundle(request);
    finishCleanly();
    if (result.status == backup::WriteStatus::Ok) {
        setSuccess(tr("Recovery bundle saved. It holds your encrypted room "
                      "keys%1. Message history and media are not in it; they "
                      "come from your homeserver and are decrypted by the "
                      "restored keys.")
                       .arg(m_includeSettings
                                ? tr(" and the readable portable settings")
                                : QString()));
        return;
    }
    if (result.status == backup::WriteStatus::TargetExists) {
        m_state = QStringLiteral("needs_overwrite");
        m_resultOk = false;
        m_resultMessage = tr("A file with that name already exists. Confirm "
                             "replacing it, or choose another name.");
        m_message = m_resultMessage;
        Q_EMIT changed();
        return;
    }
    setError(result.status == backup::WriteStatus::KeyExportFailed
                 ? QStringLiteral("key_export")
                 : result.status == backup::WriteStatus::SettingsRejected
                     ? QStringLiteral("settings")
                     : result.status == backup::WriteStatus::FlushFailed
                         || result.status == backup::WriteStatus::RenameFailed
                         || result.status == backup::WriteStatus::WriteFailed
                         ? QStringLiteral("write_failed")
                         : QStringLiteral("bundle"));
}

void RecoveryBundleExportController::onTimeout()
{
    if (!m_waitingKeys)
        return;
    m_waitingKeys = false;
    m_cancelRequested = true;
    finishCleanly();
    m_state = QStringLiteral("indeterminate");
    m_resultOk = false;
    m_resultMessage = tr("The room-key export did not finish in time, so no "
                         "recovery bundle was written. Its outcome is unknown; "
                         "it will not be retried.");
    m_message = m_resultMessage;
    Q_EMIT changed();
}

void RecoveryBundleExportController::finishCleanly()
{
    m_timeout.stop();
    m_waitingKeys = false;
    m_staging.reset();
    m_keyPath.clear();
    m_runAccountId.clear();
}

bool RecoveryBundleExportController::runMatches() const
{
    return !m_accountId.isEmpty() && m_accountId == m_runAccountId;
}

void RecoveryBundleExportController::setError(const QString &category)
{
    m_resultOk = false;
    m_state = QStringLiteral("failed");
    if (category == QLatin1String("empty_selection"))
        m_resultMessage = tr("Choose at least one room. An empty selection does "
                             "not export everything.");
    else if (category == QLatin1String("invalid_scope"))
        m_resultMessage = tr("Choose all rooms or at least one room for the "
                             "bundle.");
    else if (category == QLatin1String("empty"))
        m_resultMessage = tr("Enter a passphrase to protect the room keys.");
    else if (category == QLatin1String("mismatch"))
        m_resultMessage = tr("The passphrases do not match.");
    else if (category == QLatin1String("too_short"))
        m_resultMessage = tr("Use at least %1 characters.").arg(minimumLength());
    else if (category == QLatin1String("too_weak"))
        m_resultMessage = tr("This passphrase is too weak to protect your keys. "
                             "Use at least 12 characters, or 10 that mix upper "
                             "and lower case, digits or symbols.");
    else if (category == QLatin1String("invalid_path"))
        m_resultMessage = tr("Lightning cannot save to that location. Choose "
                             "another folder or file name.");
    else if (category == QLatin1String("not_signed_in"))
        m_resultMessage = tr("Sign in before backing up this account.");
    else if (category == QLatin1String("unavailable"))
        m_resultMessage = tr("Backing up room keys needs the Matrix SDK "
                             "backend.");
    else if (category == QLatin1String("already_running"))
        m_resultMessage = tr("A room-key export is already running. Wait for it "
                             "to finish before making a recovery bundle.");
    else if (category == QLatin1String("no_settings"))
        m_resultMessage = tr("Portable settings are not available in this "
                             "build.");
    else if (category == QLatin1String("key_export"))
        m_resultMessage = tr("The room keys could not be prepared. Nothing was "
                             "written.");
    else if (category == QLatin1String("write_failed")
             || category == QLatin1String("staging"))
        m_resultMessage = tr("Writing the bundle failed. The previous file, if "
                             "any, is unchanged.");
    else
        m_resultMessage = tr("The recovery bundle could not be written. The "
                             "previous file, if any, is unchanged.");
    m_message = m_resultMessage;
    Q_EMIT changed();
}

void RecoveryBundleExportController::setSuccess(const QString &message)
{
    m_state = QStringLiteral("success");
    m_resultOk = true;
    m_resultMessage = message;
    m_message = message;
    Q_EMIT changed();
}
