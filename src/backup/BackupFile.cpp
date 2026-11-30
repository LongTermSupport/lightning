#include "backup/BackupFile.h"

#include "app/LogExport.h"
#include "settings/SettingsPortable.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryDir>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace backup {

namespace {

constexpr auto kStagingPrefix = ".lightning-backup-";

#ifdef LIGHTNING_BACKUP_TEST
testing::Fault g_fault = testing::Fault::None;
#endif

const QString &manifestName()
{
    static const QString name = QString::fromLatin1(kManifestEntryName);
    return name;
}

const QString &keysName()
{
    static const QString name = QString::fromLatin1(kRoomKeysEntryName);
    return name;
}

const QString &settingsName()
{
    static const QString name = QString::fromLatin1(kSettingsEntryName);
    return name;
}

bool cancelled(const WriteRequest &request)
{
    return request.keepGoing && !request.keepGoing();
}

QFileDevice::Permissions ownerOnly()
{
    return QFileDevice::ReadOwner | QFileDevice::WriteOwner;
}

bool privateDirectory(const QString &path)
{
    if (!QFile::setPermissions(path, ownerOnly() | QFileDevice::ExeOwner))
        return false;
#ifdef Q_OS_UNIX
    struct stat st;
    if (::stat(QFile::encodeName(path).constData(), &st) != 0)
        return false;
    return st.st_uid == ::geteuid() && (st.st_mode & 0777) == 0700;
#else
    return true;
#endif
}

void syncParent(const QString &path)
{
#ifdef Q_OS_UNIX
    const int fd = ::open(QFile::encodeName(path).constData(), O_RDONLY);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
#else
    Q_UNUSED(path);
#endif
}

bool writeAll(QIODevice &device, const QByteArray &bytes)
{
    qint64 written = 0;
    while (written < bytes.size()) {
        const qint64 n = device.write(bytes.constData() + written, bytes.size() - written);
        if (n <= 0)
            return false;
        written += n;
    }
    return true;
}

bool writeStagedFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return false;
    file.setPermissions(ownerOnly());
    const bool ok = writeAll(file, bytes) && file.flush();
    file.close();
    if (!ok) {
        QFile::remove(path);
        return false;
    }
    return true;
}

QByteArray readStagedFile(const QString &path, bool *ok)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *ok = false;
        return {};
    }
    const QByteArray bytes = file.readAll();
    *ok = file.error() == QFileDevice::NoError;
    return bytes;
}

bool removeStagingContents(const QString &directory)
{
    bool ok = true;
    for (const QString &name : { keysName(), settingsName(), manifestName() }) {
        const QString path = QDir(directory).filePath(name);
        const QFileInfo info(path);
        if (info.isSymLink()) {
            if (!QFile::remove(path))
                ok = false;
        } else if (info.exists()) {
            if (!QFile::remove(path))
                ok = false;
        }
    }
    return ok;
}

bool removeStaging(const QString &directory)
{
    if (directory.isEmpty())
        return true;
    const QFileInfo info(directory);
    if (info.isSymLink())
        return QFile::remove(directory);
    if (!info.exists())
        return true;
    if (!removeStagingContents(directory))
        return false;
    // Only an empty directory we created is ours; unknown entries stay.
    return QDir().rmdir(directory);
}

bool validTarget(const QString &targetPath, bool overwrite, bool *existed, WriteResult *result)
{
    if (targetPath.isEmpty())
        return false;
    const QFileInfo target(targetPath);
    if (target.fileName().isEmpty())
        return false;
    if (target.isSymLink()) {
        result->status = WriteStatus::SymlinkRefused;
        result->error = QStringLiteral("symlink_target");
        return false;
    }
    *existed = target.exists();
    if (*existed) {
        if (!overwrite) {
            result->status = WriteStatus::TargetExists;
            result->error = QStringLiteral("target_exists");
            return false;
        }
        if (!target.isFile()) {
            result->status = WriteStatus::InvalidRequest;
            result->error = QStringLiteral("target_not_file");
            return false;
        }
    }
    const QFileInfo parent(target.absolutePath());
    if (!parent.isDir()) {
        result->status = WriteStatus::StagingFailed;
        result->error = QStringLiteral("no_parent");
        return false;
    }
    return true;
}

bool validSettings(const QByteArray &settings, QString *error)
{
    if (settings.size() > kMaxSettingsBytes) {
        *error = QStringLiteral("settings_too_large");
        return false;
    }
    const settingsport::ParseResult parsed = settingsport::parseDocument(settings);
    if (!parsed.ok) {
        *error = parsed.error.isEmpty() ? QStringLiteral("settings_invalid") : parsed.error;
        return false;
    }
    if (parsed.newerVersion || !parsed.rejected.isEmpty() || !parsed.unknown.isEmpty()
        || !parsed.shortcutsRejected.isEmpty()) {
        *error = QStringLiteral("settings_not_allowed");
        return false;
    }
    return true;
}

bool buildManifestBytes(const WriteRequest &request, const QByteArray &keys,
                        const QByteArray &settings, QByteArray *out)
{
    Manifest manifest;
    manifest.createdAt = request.createdAt.isEmpty()
        ? QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)
        : request.createdAt;
    manifest.appVersion = request.appVersion;
    manifest.scope = request.scope;
    manifest.selectedRoomCount = request.scope == Scope::AllRooms ? 0
                                                                  : request.selectedRoomCount;
    manifest.omissions = { Omission::MessageBodies, Omission::Media };
    if (settings.isEmpty())
        manifest.omissions.append(Omission::Settings);
    if (manifest.scope == Scope::SelectedRooms)
        manifest.omissions.append(Omission::UnselectedRooms);

    Entry entry;
    if (!makeEntry(keysName(), keys, &entry))
        return false;
    manifest.entries.append(entry);
    if (!settings.isEmpty()) {
        if (!makeEntry(settingsName(), settings, &entry))
            return false;
        manifest.entries.append(entry);
    }

    *out = buildManifest(manifest, nullptr);
    return !out->isEmpty();
}

bool strictZipCheck(const QByteArray &zip)
{
    lightning::logexport::ZipLimits limits;
    limits.maxArchiveBytes = kMaxBundleBytes;
    limits.maxEntryBytes = kMaxKeyExportBytes;
    limits.maxTotalBytes = kMaxBundleBytes;
    limits.maxEntries = 3;
    limits.allowedNames = { manifestName(), keysName(), settingsName() };
    limits.requiredNames = { manifestName(), keysName() };
    limits.perEntryBytes.insert(manifestName(), kMaxManifestBytes);
    limits.perEntryBytes.insert(keysName(), kMaxKeyExportBytes);
    limits.perEntryBytes.insert(settingsName(), kMaxSettingsBytes);

    bool ok = false;
    const QList<lightning::logexport::ZipEntry> entries =
        lightning::logexport::readZip(zip, limits, nullptr, &ok);
    if (!ok || entries.size() < 2)
        return false;

    QByteArray manifestBytes;
    QByteArray keyBytes;
    QByteArray settingsBytes;
    for (const lightning::logexport::ZipEntry &entry : entries) {
        if (entry.name == manifestName())
            manifestBytes = entry.data;
        else if (entry.name == keysName())
            keyBytes = entry.data;
        else if (entry.name == settingsName())
            settingsBytes = entry.data;
        else
            return false;
    }
    const ParseResult parsed = parseManifest(manifestBytes);
    if (!parsed.ok || keyBytes.isEmpty())
        return false;
    bool hasKeys = false;
    bool hasSettings = false;
    for (const Entry &entry : parsed.manifest.entries) {
        const QByteArray *data = nullptr;
        if (entry.name == keysName()) {
            data = &keyBytes;
            hasKeys = true;
        } else if (entry.name == settingsName()) {
            data = &settingsBytes;
            hasSettings = true;
        } else {
            return false;
        }
        if (data->isEmpty() || !entryMatches(entry, *data))
            return false;
    }
    return hasKeys && hasSettings == !settingsBytes.isEmpty();
}

WriteResult fail(WriteResult result, const QString &staging)
{
    if (!staging.isEmpty() && !removeStaging(staging))
        result.cleanupFailed = true;
    return result;
}

}  // namespace

WriteResult writeBundle(const WriteRequest &request)
{
    WriteResult result;
    if (!request.writeKeys) {
        result.status = WriteStatus::InvalidRequest;
        result.error = QStringLiteral("no_key_writer");
        return result;
    }
    if (request.appVersion.isEmpty() || request.appVersion.size() > 64) {
        result.status = WriteStatus::InvalidRequest;
        result.error = QStringLiteral("app_version");
        return result;
    }
    if (request.scope == Scope::SelectedRooms
        && (request.selectedRoomCount <= 0
            || request.selectedRoomCount > kMaxSelectedRoomCount)) {
        result.status = WriteStatus::InvalidRequest;
        result.error = QStringLiteral("selected_room_count");
        return result;
    }
    if (request.scope == Scope::AllRooms && request.selectedRoomCount != 0) {
        result.status = WriteStatus::InvalidRequest;
        result.error = QStringLiteral("selected_room_count");
        return result;
    }
    if (!request.settings.isEmpty()) {
        QString error;
        if (!validSettings(request.settings, &error)) {
            result.status = WriteStatus::SettingsRejected;
            result.error = error;
            return result;
        }
    }
    bool targetExisted = false;
    const bool targetOk = validTarget(request.targetPath, request.overwrite, &targetExisted, &result);
    result.targetExisted = targetExisted;
    if (!targetOk)
        return result;
    if (cancelled(request)) {
        result.status = WriteStatus::WriteFailed;
        result.error = QStringLiteral("cancelled");
        return result;
    }

    const QFileInfo target(request.targetPath);
    const QString parent = target.absolutePath();
    QTemporaryDir stagingDir(QDir(parent).filePath(QString::fromLatin1(kStagingPrefix)
                                                   + QStringLiteral("XXXXXX")));
    if (!stagingDir.isValid()) {
        result.status = WriteStatus::StagingFailed;
        result.error = QStringLiteral("staging");
        return result;
    }
    stagingDir.setAutoRemove(false);
    const QString staging = stagingDir.path();
    if (!privateDirectory(staging)) {
        result.status = WriteStatus::StagingFailed;
        result.error = QStringLiteral("staging_permissions");
        return fail(result, staging);
    }

    const QString keyPath = QDir(staging).filePath(keysName());
    QString writerError;
    if (!request.writeKeys(keyPath, &writerError))
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_export") }, staging);
    if (cancelled(request))
        return fail({ WriteStatus::WriteFailed, QStringLiteral("cancelled") }, staging);

    const QFileInfo keyInfo(keyPath);
    if (keyInfo.isSymLink() || !keyInfo.isFile())
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_export") }, staging);
    QFile::setPermissions(keyPath, ownerOnly());
    bool readOk = false;
    const QByteArray keys = readStagedFile(keyPath, &readOk);
    if (!readOk || keys.isEmpty() || keys.size() > kMaxKeyExportBytes)
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_export") }, staging);

    if (!request.settings.isEmpty()) {
        const QString path = QDir(staging).filePath(settingsName());
        if (!writeStagedFile(path, request.settings))
            return fail({ WriteStatus::SettingsRejected, QStringLiteral("settings_write") },
                        staging);
    }

    QByteArray manifest;
    if (!buildManifestBytes(request, keys, request.settings, &manifest))
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest") }, staging);
    const QString manifestPath = QDir(staging).filePath(manifestName());
    if (!writeStagedFile(manifestPath, manifest))
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_write") }, staging);

    readOk = false;
    const QByteArray storedManifest = readStagedFile(manifestPath, &readOk);
    if (!readOk || storedManifest != manifest)
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_read") }, staging);
    const ParseResult parsed = parseManifest(storedManifest);
    if (!parsed.ok)
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_invalid") }, staging);
    for (const Entry &entry : parsed.manifest.entries) {
        QByteArray data;
        if (entry.name == keysName()) {
            data = keys;
        } else if (entry.name == settingsName()) {
            bool settingsOk = false;
            data = readStagedFile(QDir(staging).filePath(settingsName()), &settingsOk);
            if (!settingsOk)
                return fail({ WriteStatus::SettingsRejected, QStringLiteral("settings_read") },
                            staging);
        } else {
            return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_entry") },
                        staging);
        }
        if (!entryMatches(entry, data))
            return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_digest") },
                        staging);
    }

    QList<lightning::logexport::ZipEntry> entries;
    entries.append({ manifestName(), manifest });
    entries.append({ keysName(), keys });
    if (!request.settings.isEmpty())
        entries.append({ settingsName(), request.settings });
    const QByteArray zip = lightning::logexport::writeZip(entries, QDateTime::currentDateTimeUtc());
    if (zip.isEmpty() || zip.size() > kMaxBundleBytes)
        return fail({ WriteStatus::WriteFailed, QStringLiteral("bundle_too_large") }, staging);

    if (cancelled(request))
        return fail({ WriteStatus::WriteFailed, QStringLiteral("cancelled") }, staging);
    if (!strictZipCheck(zip))
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("bundle_invalid") }, staging);

    QSaveFile out(request.targetPath);
    out.setDirectWriteFallback(false);
    if (!out.open(QIODevice::WriteOnly))
        return fail({ WriteStatus::WriteFailed, QStringLiteral("open") }, staging);
    out.setPermissions(ownerOnly());

#ifdef LIGHTNING_BACKUP_TEST
    if (g_fault == testing::Fault::DiskFull) {
        out.write(zip.left(zip.size() / 2));
        out.cancelWriting();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("disk_full") }, staging);
    }
#endif
    if (!writeAll(out, zip)) {
        out.cancelWriting();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("write") }, staging);
    }
    if (cancelled(request)) {
        out.cancelWriting();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("cancelled") }, staging);
    }
    if (!out.flush()) {
        out.cancelWriting();
        return fail({ WriteStatus::FlushFailed, QStringLiteral("flush") }, staging);
    }
#ifdef LIGHTNING_BACKUP_TEST
    if (g_fault == testing::Fault::Flush) {
        out.cancelWriting();
        return fail({ WriteStatus::FlushFailed, QStringLiteral("flush") }, staging);
    }
    if (g_fault == testing::Fault::Rename) {
        out.cancelWriting();
        return fail({ WriteStatus::RenameFailed, QStringLiteral("rename") }, staging);
    }
#endif
    const QFileInfo arriving(request.targetPath);
    if (arriving.isSymLink()) {
        out.cancelWriting();
        return fail({ WriteStatus::SymlinkRefused, QStringLiteral("symlink_target") }, staging);
    }
    if (!request.overwrite && arriving.exists()) {
        out.cancelWriting();
        return fail({ WriteStatus::TargetExists, QStringLiteral("target_exists") }, staging);
    }
    if (!out.commit()) {
        out.cancelWriting();
        return fail({ WriteStatus::RenameFailed, QStringLiteral("rename") }, staging);
    }

    QFile::setPermissions(request.targetPath, ownerOnly());
    syncParent(parent);

    WriteResult done;
    done.status = WriteStatus::Ok;
    done.targetExisted = targetExisted;
    if (!removeStaging(staging))
        done.cleanupFailed = true;
    return done;
}

#ifdef LIGHTNING_BACKUP_TEST
namespace testing {
void setFault(Fault fault)
{
    g_fault = fault;
}
}
#endif

}
