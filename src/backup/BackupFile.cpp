#include "backup/BackupFile.h"

#include "app/LogExport.h"
#include "settings/SettingsPortable.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QTemporaryDir>
#include <QTemporaryFile>

#include <string>
#include <utility>
#include <vector>

#ifdef Q_OS_UNIX
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef Q_OS_WIN
#include <aclapi.h>
#include <io.h>
#include <windows.h>
#endif

namespace backup {

namespace {

constexpr auto kStagingPrefix = ".lightning-backup-";

#ifdef LIGHTNING_BACKUP_TEST
testing::Fault g_fault = testing::Fault::None;
#endif

struct DirectoryIdentity
{
    bool valid = false;
#ifdef Q_OS_WIN
    DWORD volume = 0;
    DWORD indexHigh = 0;
    DWORD indexLow = 0;
#else
    quint64 device = 0;
    quint64 inode = 0;
#endif
};

using FileIdentity = DirectoryIdentity;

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

#ifdef Q_OS_WIN
bool currentUserSid(std::vector<BYTE> *storage, PSID *sid)
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return false;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        CloseHandle(token);
        return false;
    }
    storage->resize(size);
    const bool ok = GetTokenInformation(token, TokenUser, storage->data(), size, &size) != 0;
    CloseHandle(token);
    if (!ok)
        return false;
    *sid = reinterpret_cast<TOKEN_USER *>(storage->data())->User.Sid;
    return true;
}

bool applyOwnerOnlyAcl(HANDLE handle)
{
    std::vector<BYTE> storage;
    PSID sid = nullptr;
    if (!currentUserSid(&storage, &sid))
        return false;

    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = GENERIC_ALL;
    access.grfAccessMode = SET_ACCESS;
    access.grfInheritance = NO_INHERITANCE;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);

    PACL acl = nullptr;
    if (SetEntriesInAclW(1, &access, nullptr, &acl) != ERROR_SUCCESS)
        return false;

    SECURITY_DESCRIPTOR descriptor{};
    const bool described = InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION)
        && SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE)
        && SetSecurityDescriptorOwner(&descriptor, sid, FALSE);
    const DWORD result = described
        ? SetSecurityInfo(handle, SE_FILE_OBJECT,
                          OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION
                              | PROTECTED_DACL_SECURITY_INFORMATION,
                          sid, nullptr, acl, nullptr)
        : ERROR_INVALID_PARAMETER;
    LocalFree(acl);
    return result == ERROR_SUCCESS;
}

bool verifyOwnerOnlyAcl(HANDLE handle)
{
    std::vector<BYTE> storage;
    PSID sid = nullptr;
    if (!currentUserSid(&storage, &sid))
        return false;

    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT,
                        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
                        &dacl, nullptr, &descriptor)
        != ERROR_SUCCESS)
        return false;

    bool ok = owner && EqualSid(owner, sid) && dacl && dacl->AceCount == 1;
    if (ok) {
        LPVOID raw = nullptr;
        ok = GetAce(dacl, 0, &raw) != 0;
        if (ok) {
            const auto *ace = static_cast<const ACCESS_ALLOWED_ACE *>(raw);
            ok = ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE
                && EqualSid(reinterpret_cast<PSID>(
                                const_cast<DWORD *>(&ace->SidStart)),
                            sid);
        }
    }
    LocalFree(descriptor);
    return ok;
}
#endif

bool applyPrivatePermissions(const QString &path, bool directory)
{
#ifdef Q_OS_UNIX
    const mode_t mode = directory ? 0700 : 0600;
    if (::chmod(QFile::encodeName(path).constData(), mode) != 0)
        return false;
    struct stat st;
    if (::stat(QFile::encodeName(path).constData(), &st) != 0)
        return false;
    return st.st_uid == ::geteuid() && (st.st_mode & 0777) == mode;
#elif defined(Q_OS_WIN)
    const std::wstring wide = path.toStdWString();
    const DWORD flags = directory ? FILE_FLAG_BACKUP_SEMANTICS : 0;
    HANDLE handle = CreateFileW(wide.c_str(),
                                READ_CONTROL | FILE_READ_ATTRIBUTES | WRITE_DAC | WRITE_OWNER,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, flags, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    const bool ok = applyOwnerOnlyAcl(handle) && verifyOwnerOnlyAcl(handle);
    CloseHandle(handle);
    return ok;
#else
    const auto permissions = directory
        ? (QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)
        : (QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return QFile::setPermissions(path, permissions);
#endif
}

bool nodeIdentity(const QString &path, DirectoryIdentity *identity, bool follow)
{
#ifdef Q_OS_UNIX
    struct stat st;
    const int result = follow ? ::stat(QFile::encodeName(path).constData(), &st)
                              : ::lstat(QFile::encodeName(path).constData(), &st);
    if (result != 0)
        return false;
    identity->device = quint64(st.st_dev);
    identity->inode = quint64(st.st_ino);
    identity->valid = true;
    return true;
#elif defined(Q_OS_WIN)
    const std::wstring wide = path.toStdWString();
    DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
    if (!follow)
        flags |= FILE_FLAG_OPEN_REPARSE_POINT;
    HANDLE handle = CreateFileW(wide.c_str(), FILE_READ_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, flags, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(handle, &info) != 0;
    CloseHandle(handle);
    if (!ok)
        return false;
    identity->volume = info.dwVolumeSerialNumber;
    identity->indexHigh = info.nFileIndexHigh;
    identity->indexLow = info.nFileIndexLow;
    identity->valid = true;
    return true;
#else
    Q_UNUSED(path);
    Q_UNUSED(identity);
    Q_UNUSED(follow);
    return false;
#endif
}

bool directoryIdentity(const QString &path, DirectoryIdentity *identity)
{
    return nodeIdentity(path, identity, true);
}

bool fileIdentityFromPath(const QString &path, FileIdentity *identity)
{
    return nodeIdentity(path, identity, false);
}

bool fileIdentityFromHandle(int fd, FileIdentity *identity)
{
#ifdef Q_OS_UNIX
    struct stat st;
    if (::fstat(fd, &st) != 0)
        return false;
    identity->device = quint64(st.st_dev);
    identity->inode = quint64(st.st_ino);
    identity->valid = true;
    return true;
#elif defined(Q_OS_WIN)
    HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(fd));
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info))
        return false;
    identity->volume = info.dwVolumeSerialNumber;
    identity->indexHigh = info.nFileIndexHigh;
    identity->indexLow = info.nFileIndexLow;
    identity->valid = true;
    return true;
#else
    Q_UNUSED(fd);
    Q_UNUSED(identity);
    return false;
#endif
}

#ifdef Q_OS_UNIX
bool fileIdentityAt(int dirFd, const QString &leaf, FileIdentity *identity)
{
    struct stat st;
    if (::fstatat(dirFd, QFile::encodeName(leaf).constData(), &st, AT_SYMLINK_NOFOLLOW) != 0)
        return false;
    identity->device = quint64(st.st_dev);
    identity->inode = quint64(st.st_ino);
    identity->valid = true;
    return true;
}
#endif

bool sameIdentity(const DirectoryIdentity &a, const DirectoryIdentity &b)
{
    if (!a.valid || !b.valid)
        return false;
#ifdef Q_OS_WIN
    return a.volume == b.volume && a.indexHigh == b.indexHigh && a.indexLow == b.indexLow;
#else
    return a.device == b.device && a.inode == b.inode;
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

bool writeStagedFile(const QString &path, const QByteArray &bytes, FileIdentity *identity)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return false;
    if (!applyPrivatePermissions(path, false)) {
        file.close();
        QFile::remove(path);
        return false;
    }
    const bool ok = writeAll(file, bytes) && file.flush();
    file.close();
    if (!ok || !fileIdentityFromPath(path, identity)) {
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

struct StagingState
{
    QString directory;
    DirectoryIdentity identity;
    QHash<QString, FileIdentity> entries;
};

bool stagingUnchanged(const StagingState &state)
{
    if (state.directory.isEmpty())
        return false;
    DirectoryIdentity current;
    return directoryIdentity(state.directory, &current)
        && sameIdentity(state.identity, current);
}

bool entryUnchanged(const StagingState &state, const QString &name)
{
    const auto it = state.entries.constFind(name);
    if (it == state.entries.constEnd())
        return false;
    FileIdentity current;
    if (!fileIdentityFromPath(QDir(state.directory).filePath(name), &current))
        return false;
    return sameIdentity(it.value(), current);
}

void rememberEntry(StagingState *state, const QString &name, const QString &path)
{
    FileIdentity identity;
    if (fileIdentityFromPath(path, &identity))
        state->entries.insert(name, identity);
}

bool removeStaging(StagingState &state)
{
    if (state.directory.isEmpty())
        return true;
    if (!stagingUnchanged(state))
        return false;
    bool ok = true;
    for (auto it = state.entries.constBegin(); it != state.entries.constEnd(); ++it) {
        const QString path = QDir(state.directory).filePath(it.key());
        FileIdentity current;
        if (!fileIdentityFromPath(path, &current)) {
            const QFileInfo info(path);
            if (info.exists() || info.isSymLink())
                ok = false;
            continue;
        }
        if (!sameIdentity(it.value(), current)) {
            ok = false;
            continue;
        }
        if (!QFile::remove(path))
            ok = false;
    }
    if (!ok)
        return false;
    return QDir().rmdir(state.directory);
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

#ifndef Q_OS_UNIX
bool replaceFile(const QString &from, const QString &to)
{
#ifdef Q_OS_WIN
    const std::wstring wideFrom = from.toStdWString();
    const std::wstring wideTo = to.toStdWString();
    return MoveFileExW(wideFrom.c_str(), wideTo.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
        != 0;
#else
    return QFile::rename(from, to);
#endif
}

bool exclusivePublish(const QString &from, const QString &to, WriteStatus *status)
{
#ifdef Q_OS_WIN
    const std::wstring wideFrom = from.toStdWString();
    const std::wstring wideTo = to.toStdWString();
    if (MoveFileExW(wideFrom.c_str(), wideTo.c_str(), MOVEFILE_WRITE_THROUGH) != 0)
        return true;
    const DWORD error = GetLastError();
    *status = (error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS)
        ? WriteStatus::TargetExists
        : WriteStatus::RenameFailed;
    return false;
#else
    if (QFileInfo::exists(to)) {
        *status = WriteStatus::TargetExists;
        return false;
    }
    if (!QFile::rename(from, to)) {
        *status = WriteStatus::RenameFailed;
        return false;
    }
    return true;
#endif
}
#endif

class AtomicDestination
{
public:
    AtomicDestination(QString target, bool overwrite)
        : m_target(std::move(target))
        , m_overwrite(overwrite)
    {
    }
    ~AtomicDestination()
    {
        cancel();
        closeParent();
    }
    AtomicDestination(const AtomicDestination &) = delete;
    AtomicDestination &operator=(const AtomicDestination &) = delete;

    bool open()
    {
        const QFileInfo target(m_target);
        m_parent = target.absolutePath();
        m_targetLeaf = target.fileName();
#ifdef Q_OS_UNIX
        m_parentFd = ::open(QFile::encodeName(m_parent).constData(), O_RDONLY | O_CLOEXEC);
        if (m_parentFd < 0) {
            m_error = QStringLiteral("open");
            return false;
        }
        if (!fileIdentityFromHandle(m_parentFd, &m_parentIdentity)) {
            m_error = QStringLiteral("identity");
            return false;
        }
#else
        if (!directoryIdentity(m_parent, &m_parentIdentity)) {
            m_error = QStringLiteral("identity");
            return false;
        }
#endif
        m_file.setFileTemplate(
            QDir(m_parent).filePath(QStringLiteral(".%1.tmp-XXXXXX").arg(m_targetLeaf)));
        m_file.setAutoRemove(false);
        if (!m_file.open()) {
            m_error = QStringLiteral("open");
            return false;
        }
        m_open = true;
        m_temp = m_file.fileName();
#ifdef Q_OS_UNIX
        m_tempLeaf = QFileInfo(m_temp).fileName();
#endif
        if (!fileIdentityFromHandle(m_file.handle(), &m_tempIdentity)) {
            m_error = QStringLiteral("identity");
            m_file.close();
            QFile::remove(m_temp);
            m_open = false;
            m_temp.clear();
#ifdef Q_OS_UNIX
            m_tempLeaf.clear();
#endif
            return false;
        }
#ifdef LIGHTNING_BACKUP_TEST
        if (g_fault == testing::Fault::Permissions) {
            m_error = QStringLiteral("permissions");
            cancel();
            return false;
        }
#endif
        if (!applyPrivatePermissions(m_temp, false)) {
            m_error = QStringLiteral("permissions");
            cancel();
            return false;
        }
        return true;
    }

    const QString &error() const { return m_error; }

    bool write(const QByteArray &bytes) { return writeAll(m_file, bytes); }

    bool flush()
    {
        if (!m_file.flush())
            return false;
#ifdef Q_OS_UNIX
        if (::fsync(m_file.handle()) != 0)
            return false;
#elif defined(Q_OS_WIN)
        if (FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(m_file.handle()))) == 0)
            return false;
#endif
        FileIdentity current;
        if (!fileIdentityFromHandle(m_file.handle(), &current)
            || !sameIdentity(current, m_tempIdentity))
            return false;
        m_file.close();
        return true;
    }

    bool publish(WriteStatus *status)
    {
        if (!m_open)
            return false;
        if (m_file.isOpen())
            m_file.close();
        if (!parentUnchanged() || !temporaryUnchanged()) {
            *status = WriteStatus::TemporaryChanged;
            return false;
        }
#ifdef Q_OS_UNIX
        if (m_overwrite) {
            if (::renameat(m_parentFd, QFile::encodeName(m_tempLeaf).constData(), m_parentFd,
                           QFile::encodeName(m_targetLeaf).constData())
                != 0) {
                *status = WriteStatus::RenameFailed;
                return false;
            }
        } else {
            if (::linkat(m_parentFd, QFile::encodeName(m_tempLeaf).constData(), m_parentFd,
                         QFile::encodeName(m_targetLeaf).constData(), 0)
                != 0) {
                *status = errno == EEXIST ? WriteStatus::TargetExists
                                          : WriteStatus::RenameFailed;
                return false;
            }
            if (::unlinkat(m_parentFd, QFile::encodeName(m_tempLeaf).constData(), 0) != 0)
                QFile::remove(m_temp);
        }
        ::fsync(m_parentFd);
#else
        if (m_overwrite) {
            if (!replaceFile(m_temp, m_target)) {
                *status = WriteStatus::RenameFailed;
                return false;
            }
        } else if (!exclusivePublish(m_temp, m_target, status)) {
            return false;
        }
#endif
        m_published = true;
        return true;
    }

    void cancel()
    {
        if (m_file.isOpen())
            m_file.close();
        if (m_open && !m_published && !m_temp.isEmpty() && temporaryUnchanged()) {
#ifdef Q_OS_UNIX
            ::unlinkat(m_parentFd, QFile::encodeName(m_tempLeaf).constData(), 0);
#else
            QFile::remove(m_temp);
#endif
        }
        m_open = false;
        m_published = false;
        m_temp.clear();
#ifdef Q_OS_UNIX
        m_tempLeaf.clear();
#endif
    }

private:
    bool parentUnchanged()
    {
#ifdef Q_OS_UNIX
        FileIdentity current;
        if (!fileIdentityFromHandle(m_parentFd, &current)
            || !sameIdentity(current, m_parentIdentity))
            return false;
        DirectoryIdentity path;
        return directoryIdentity(m_parent, &path) && sameIdentity(path, m_parentIdentity);
#else
        DirectoryIdentity current;
        return directoryIdentity(m_parent, &current) && sameIdentity(current, m_parentIdentity);
#endif
    }

    bool temporaryUnchanged()
    {
        FileIdentity current;
#ifdef Q_OS_UNIX
        if (!fileIdentityAt(m_parentFd, m_tempLeaf, &current))
            return false;
#else
        if (!fileIdentityFromPath(m_temp, &current))
            return false;
#endif
        return sameIdentity(current, m_tempIdentity);
    }

    void closeParent()
    {
#ifdef Q_OS_UNIX
        if (m_parentFd >= 0) {
            ::close(m_parentFd);
            m_parentFd = -1;
        }
#endif
    }

    QString m_target;
    QString m_parent;
    QString m_temp;
    QString m_targetLeaf;
    QString m_error;
    FileIdentity m_tempIdentity;
    DirectoryIdentity m_parentIdentity;
    QTemporaryFile m_file;
#ifdef Q_OS_UNIX
    int m_parentFd = -1;
    QString m_tempLeaf;
#endif
    bool m_overwrite = false;
    bool m_open = false;
    bool m_published = false;
};

WriteResult fail(WriteResult result, StagingState &staging)
{
    if (!staging.directory.isEmpty() && !removeStaging(staging))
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
    StagingState staging;
    staging.directory = stagingDir.path();
    if (!directoryIdentity(staging.directory, &staging.identity)) {
        result.status = WriteStatus::StagingFailed;
        result.error = QStringLiteral("staging_identity");
        return result;
    }
    if (!stagingUnchanged(staging)) {
        result.status = WriteStatus::StagingReplaced;
        result.error = QStringLiteral("staging_changed");
        return fail(result, staging);
    }
    if (!applyPrivatePermissions(staging.directory, true)) {
        result.status = WriteStatus::StagingFailed;
        result.error = QStringLiteral("staging_permissions");
        return fail(result, staging);
    }
    if (!stagingUnchanged(staging)) {
        result.status = WriteStatus::StagingReplaced;
        result.error = QStringLiteral("staging_changed");
        return fail(result, staging);
    }

    const QString keyPath = QDir(staging.directory).filePath(keysName());
    QString writerError;
    if (!request.writeKeys(keyPath, &writerError)) {
        if (!stagingUnchanged(staging))
            return fail({ WriteStatus::StagingReplaced, QStringLiteral("staging_changed") },
                        staging);
        rememberEntry(&staging, keysName(), keyPath);
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_export") }, staging);
    }
    if (!stagingUnchanged(staging)) {
        result.status = WriteStatus::StagingReplaced;
        result.error = QStringLiteral("staging_changed");
        return fail(result, staging);
    }
    rememberEntry(&staging, keysName(), keyPath);
    if (cancelled(request))
        return fail({ WriteStatus::WriteFailed, QStringLiteral("cancelled") }, staging);

    const QFileInfo keyInfo(keyPath);
    if (keyInfo.isSymLink() || !keyInfo.isFile()) {
        rememberEntry(&staging, keysName(), keyPath);
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_export") }, staging);
    }
    FileIdentity keyIdentity;
    if (!fileIdentityFromPath(keyPath, &keyIdentity))
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_identity") }, staging);
    staging.entries.insert(keysName(), keyIdentity);
    if (!applyPrivatePermissions(keyPath, false))
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_permissions") }, staging);
    FileIdentity keyNow;
    if (!fileIdentityFromPath(keyPath, &keyNow) || !sameIdentity(keyIdentity, keyNow))
        return fail({ WriteStatus::StagingReplaced, QStringLiteral("key_replaced") }, staging);
    if (!stagingUnchanged(staging) || !entryUnchanged(staging, keysName()))
        return fail({ WriteStatus::StagingReplaced, QStringLiteral("staging_changed") }, staging);
    bool readOk = false;
    const QByteArray keys = readStagedFile(keyPath, &readOk);
    if (!readOk || keys.isEmpty() || keys.size() > kMaxKeyExportBytes)
        return fail({ WriteStatus::KeyExportFailed, QStringLiteral("key_export") }, staging);

    if (!request.settings.isEmpty()) {
        const QString path = QDir(staging.directory).filePath(settingsName());
        FileIdentity settingsIdentity;
        if (!writeStagedFile(path, request.settings, &settingsIdentity))
            return fail({ WriteStatus::SettingsRejected, QStringLiteral("settings_write") },
                        staging);
        staging.entries.insert(settingsName(), settingsIdentity);
    }

    QByteArray manifest;
    if (!buildManifestBytes(request, keys, request.settings, &manifest))
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest") }, staging);
    const QString manifestPath = QDir(staging.directory).filePath(manifestName());
    FileIdentity manifestIdentity;
    if (!writeStagedFile(manifestPath, manifest, &manifestIdentity))
        return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_write") }, staging);
    staging.entries.insert(manifestName(), manifestIdentity);

    if (!stagingUnchanged(staging) || !entryUnchanged(staging, manifestName()))
        return fail({ WriteStatus::StagingReplaced, QStringLiteral("staging_changed") }, staging);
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
            if (!entryUnchanged(staging, settingsName()))
                return fail({ WriteStatus::StagingReplaced, QStringLiteral("staging_changed") },
                            staging);
            bool settingsOk = false;
            data = readStagedFile(QDir(staging.directory).filePath(settingsName()), &settingsOk);
            if (!settingsOk)
                return fail({ WriteStatus::SettingsRejected, QStringLiteral("settings_read") },
                            staging);
        } else {
            return fail({ WriteStatus::ManifestFailed, QStringLiteral("manifest_entry") }, staging);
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

    AtomicDestination destination(request.targetPath, request.overwrite);
    if (!destination.open())
        return fail({ WriteStatus::WriteFailed, destination.error() }, staging);
#ifdef LIGHTNING_BACKUP_TEST
    if (g_fault == testing::Fault::DiskFull) {
        destination.write(zip.left(zip.size() / 2));
        destination.cancel();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("disk_full") }, staging);
    }
#endif
    if (!destination.write(zip)) {
        destination.cancel();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("write") }, staging);
    }
    if (cancelled(request)) {
        destination.cancel();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("cancelled") }, staging);
    }
    if (!destination.flush()) {
        destination.cancel();
        return fail({ WriteStatus::FlushFailed, QStringLiteral("flush") }, staging);
    }
#ifdef LIGHTNING_BACKUP_TEST
    if (g_fault == testing::Fault::Flush) {
        destination.cancel();
        return fail({ WriteStatus::FlushFailed, QStringLiteral("flush") }, staging);
    }
    if (g_fault == testing::Fault::Rename) {
        destination.cancel();
        return fail({ WriteStatus::RenameFailed, QStringLiteral("rename") }, staging);
    }
    if (request.beforePublish)
        request.beforePublish();
#endif
    if (cancelled(request)) {
        destination.cancel();
        return fail({ WriteStatus::WriteFailed, QStringLiteral("cancelled") }, staging);
    }
    const QFileInfo arriving(request.targetPath);
    if (arriving.isSymLink()) {
        destination.cancel();
        return fail({ WriteStatus::SymlinkRefused, QStringLiteral("symlink_target") }, staging);
    }
    WriteStatus publishStatus = WriteStatus::RenameFailed;
    if (!destination.publish(&publishStatus)) {
        destination.cancel();
        result.status = publishStatus;
        if (publishStatus == WriteStatus::TargetExists) {
            result.error = QStringLiteral("target_exists");
            result.targetExisted = true;
        } else if (publishStatus == WriteStatus::TemporaryChanged) {
            result.error = QStringLiteral("temporary_changed");
        } else {
            result.error = QStringLiteral("rename");
        }
        return fail(result, staging);
    }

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
