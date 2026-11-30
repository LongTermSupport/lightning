#include "backup/RecoveryBundleExportController.h"

#include "app/RoomKeyExportController.h"
#include "app/SettingsManager.h"
#include "backup/BackupFile.h"
#include "backup/BackupManifest.h"
#include "matrix/MatrixClient.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>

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

void RecoveryBundleExportController::setClient(MatrixClient *client)
{
    if (m_client == client)
        return;
    if (m_client)
        m_client->disconnect(this);
    m_client = client;
    if (m_client) {
        connect(m_client, &MatrixClient::roomKeyExportProgress, this,
                &RecoveryBundleExportController::onKeyProgress);
        connect(m_client, &MatrixClient::roomKeyExportFinished, this,
                &RecoveryBundleExportController::onKeyFinished);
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
    ++m_generation;
    if (!m_keySettled) {
        // The accepted writer may still run; keep its private staging until
        // that exact operation reports its terminal, and never publish it.
        m_detached = true;
        m_resultOk = false;
        m_resultMessage = tr("The account changed. No recovery bundle will be "
                             "written; start the backup again for this account.");
        m_message = m_resultMessage;
        Q_EMIT changed();
        return;
    }
    clear();
}

void RecoveryBundleExportController::setExportTimeoutMs(int ms)
{
    m_timeout.setInterval(ms > 0 ? ms : kDefaultTimeoutMs);
}

void RecoveryBundleExportController::setStagingRoot(const QString &root)
{
    m_stagingRoot = root;
}

bool RecoveryBundleExportController::available() const
{
    return m_client && m_client->supportsRoomKeyExport();
}

bool RecoveryBundleExportController::busy() const
{
    return !m_keySettled || m_state == QLatin1String("exporting")
        || m_state == QLatin1String("writing")
        || m_state == QLatin1String("cancelling");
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
    if (busy() || !m_keySettled)
        return false;
    if (!available()) {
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
    const QString problem = localProblem(passphrase, confirmation);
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
    m_collected = 0;
    m_targetPath = targetPath;
    m_scope = scope;
    m_roomIds = unique;
    m_includeSettings = includeSettings;
    m_overwrite = overwrite;
    m_detached = false;
    m_keyGeneration = m_generation;

    if (!m_stagingRoot.isEmpty()) {
        QDir().mkpath(m_stagingRoot);
        m_staging = std::make_unique<QTemporaryDir>(
            QDir(m_stagingRoot).filePath(QStringLiteral(".lightning-keys-XXXXXX")));
    } else {
        m_staging = std::make_unique<QTemporaryDir>();
    }
    if (!m_staging->isValid()) {
        m_staging.reset();
        setError(QStringLiteral("staging"));
        return false;
    }
    m_keyPath = m_staging->filePath(QStringLiteral("room-keys.txt"));

    m_keySettled = false;
    m_state = QStringLiteral("exporting");
    m_message = tr("Exporting room keys…");
    Q_EMIT changed();
    m_timeout.start(m_timeout.interval() > 0 ? m_timeout.interval()
                                             : kDefaultTimeoutMs);

    const QUrl keyUrl = QUrl::fromLocalFile(m_keyPath);
    const quint64 op = scope == QLatin1String("all")
        ? m_client->exportRoomKeysStrict(keyUrl.toLocalFile(), passphrase)
        : m_client->exportSelectedRoomKeysStrict(keyUrl.toLocalFile(), passphrase,
                                                 m_roomIds);
    if (op == 0) {
        m_timeout.stop();
        m_keySettled = true;
        releaseStaging();
        setError(QStringLiteral("not_signed_in"));
        return false;
    }
    m_keyOp = op;
    return true;
}

void RecoveryBundleExportController::cancel()
{
    if (!m_keySettled) {
        m_detached = true;
        m_state = QStringLiteral("cancelling");
        m_message = tr("Cancelling… Room-key export may still finish; no "
                       "bundle will be written.");
        Q_EMIT changed();
        return;
    }
    if (m_state == QLatin1String("writing")) {
        m_detached = true;
        return;
    }
    clear();
}

void RecoveryBundleExportController::clear()
{
    if (!m_keySettled)
        return;
    m_timeout.stop();
    releaseStaging();
    m_targetPath.clear();
    m_scope.clear();
    m_roomIds.clear();
    m_includeSettings = false;
    m_overwrite = false;
    m_detached = false;
    m_keyOp = 0;
    m_collected = 0;
    m_state = QStringLiteral("idle");
    m_message.clear();
    m_resultOk = false;
    m_resultMessage.clear();
    Q_EMIT changed();
}

void RecoveryBundleExportController::onKeyProgress(quint64 opId, int collected)
{
    if (m_keySettled || opId == 0 || opId != m_keyOp
        || collected <= m_collected) {
        return;
    }
    m_collected = collected;
    Q_EMIT changed();
}

void RecoveryBundleExportController::onKeyFinished(quint64 opId, bool ok,
                                                    int exported,
                                                    const QString &category)
{
    Q_UNUSED(exported);
    if (m_keySettled || opId == 0 || opId != m_keyOp)
        return;
    m_keySettled = true;
    m_timeout.stop();

    if (m_detached || m_keyGeneration != m_generation || !runMatches()) {
        releaseStaging();
        m_state = m_state == QLatin1String("indeterminate")
            ? QStringLiteral("indeterminate") : QStringLiteral("cancelled");
        m_resultOk = false;
        m_resultMessage =
            tr("The room-key export finished after the backup was no longer "
               "pending. No bundle was written.");
        m_message = m_resultMessage;
        Q_EMIT changed();
        return;
    }
    if (!ok) {
        releaseStaging();
        setError(category.isEmpty() ? QStringLiteral("failed") : category);
        return;
    }
    if (!privateKeyFile(m_keyPath)) {
        releaseStaging();
        setError(QStringLiteral("key_export"));
        return;
    }
    m_state = QStringLiteral("writing");
    m_message = tr("Writing the recovery bundle…");
    Q_EMIT changed();
    QTimer::singleShot(0, this, &RecoveryBundleExportController::publishNow);
}

void RecoveryBundleExportController::publishNow()
{
    if (m_state != QLatin1String("writing"))
        return;
    if (m_detached || m_keyGeneration != m_generation || !runMatches()) {
        releaseStaging();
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
            releaseStaging();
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
    request.keepGoing = [this] { return !m_detached; };

    const backup::WriteResult result = backup::writeBundle(request);
    releaseStaging();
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
    if (m_keySettled)
        return;
    m_detached = true;
    m_state = QStringLiteral("indeterminate");
    m_resultOk = false;
    m_resultMessage = tr("The room-key export did not finish in time, so no "
                         "recovery bundle was written. Its outcome is unknown; "
                         "it will not be retried, and its private staging is kept "
                         "until the writer stops.");
    m_message = m_resultMessage;
    Q_EMIT changed();
}

void RecoveryBundleExportController::releaseStaging()
{
    m_staging.reset();
    m_keyPath.clear();
}

bool RecoveryBundleExportController::runMatches() const
{
    return !m_accountId.isEmpty() && m_keyGeneration == m_generation;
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
    else if (category == QLatin1String("permission_denied"))
        m_resultMessage = tr("Lightning is not allowed to write the room-key "
                             "staging file. Choose another folder.");
    else if (category == QLatin1String("disk_full"))
        m_resultMessage = tr("There is not enough space to prepare the room "
                             "keys. Nothing was written.");
    else if (category == QLatin1String("partial_file"))
        m_resultMessage = tr("The room-key staging file was incomplete. "
                             "Nothing was published.");
    else if (category == QLatin1String("no_encryption"))
        m_resultMessage = tr("Encryption is not ready on this session yet. Try "
                             "again in a moment.");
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
    if (m_keySettled)
        releaseStaging();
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
