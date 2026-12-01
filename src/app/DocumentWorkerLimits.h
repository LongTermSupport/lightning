#pragma once

#include <QDir>
#include <QFileInfo>
#include <QString>

#include <cstdint>

namespace lightning::documentworker {

// cmake/LightningDocumentWorker.cmake parses this from the helper source, so
// the app and the helper it ships with cannot silently disagree. Zero means
// the build configured no helper at all.
#ifndef LIGHTNING_DOCUMENT_WORKER_PROTOCOL_VERSION
#define LIGHTNING_DOCUMENT_WORKER_PROTOCOL_VERSION 0
#endif

inline constexpr std::uint32_t kProtocolVersion =
    LIGHTNING_DOCUMENT_WORKER_PROTOCOL_VERSION;

enum class GuardState {
    Ready,
    Unsupported,
    Failed,
};

enum class UnavailableReason {
    None,
    HelperMissing,
    HelperNotExecutable,
    ProtocolMismatch,
    PlatformGuardUnsupported,
    PlatformGuardFailed,
};

struct GuardResult {
    GuardState state = GuardState::Unsupported;
    UnavailableReason reason = UnavailableReason::PlatformGuardUnsupported;

    static GuardResult ready()
    {
        return {GuardState::Ready, UnavailableReason::None};
    }
    static GuardResult unsupported(
        UnavailableReason reason = UnavailableReason::PlatformGuardUnsupported)
    {
        return {GuardState::Unsupported, reason};
    }
    static GuardResult failed(
        UnavailableReason reason = UnavailableReason::PlatformGuardFailed)
    {
        return {GuardState::Failed, reason};
    }
};

// Implemented once per platform (PJ-DOC-21/22/23). Ready is valid only after
// the process memory/CPU limits are in force on the spawned helper; anything
// else keeps untrusted document bytes out of that process.
class PlatformGuard
{
public:
    virtual ~PlatformGuard() = default;
    virtual GuardResult prepare() = 0;
};

struct HelperArtifact {
    QString path;
    std::uint32_t protocolVersion = 0;
    bool exists = false;
    bool executable = false;
};

struct Admission {
    GuardState state = GuardState::Unsupported;
    UnavailableReason reason = UnavailableReason::PlatformGuardUnsupported;

    // The start frame is the helper's first input; only a Ready guard may see
    // it, and document bytes follow only after the start reply is accepted.
    bool maySendStartFrame() const { return state == GuardState::Ready; }
    bool maySendDocumentPayload() const { return state == GuardState::Ready; }
};

inline QString helperExecutableName()
{
#if defined(Q_OS_WIN)
    return QStringLiteral("lightning-doc-worker.exe");
#else
    return QStringLiteral("lightning-doc-worker");
#endif
}

// Deterministic: the helper is resolved beside the application executable
// only. There is no PATH lookup and no runtime download.
inline HelperArtifact discoverHelperArtifact(const QString &applicationDirPath,
                                             const QString &executableName =
                                                 helperExecutableName())
{
    HelperArtifact artifact;
    if (applicationDirPath.isEmpty() || executableName.isEmpty())
        return artifact;
    artifact.path = QDir(applicationDirPath).filePath(executableName);
    const QFileInfo info(artifact.path);
    artifact.exists = info.isFile();
    artifact.executable = artifact.exists && info.isExecutable();
    artifact.protocolVersion = kProtocolVersion;
    return artifact;
}

// The guard is consulted only when a real, matching helper could start; its
// result is the last word on admitting the start frame and any document bytes.
inline Admission admitDocumentWorker(const HelperArtifact &artifact,
                                     PlatformGuard *guard)
{
    Admission admission;
    if (!artifact.exists) {
        admission.reason = UnavailableReason::HelperMissing;
        return admission;
    }
    if (!artifact.executable) {
        admission.reason = UnavailableReason::HelperNotExecutable;
        return admission;
    }
    if (kProtocolVersion == 0 || artifact.protocolVersion != kProtocolVersion) {
        admission.reason = UnavailableReason::ProtocolMismatch;
        return admission;
    }
    if (!guard)
        return admission;

    const GuardResult result = guard->prepare();
    admission.state = result.state;
    switch (result.state) {
    case GuardState::Ready:
        admission.reason = UnavailableReason::None;
        break;
    case GuardState::Failed:
        admission.reason = result.reason == UnavailableReason::None
            ? UnavailableReason::PlatformGuardFailed
            : result.reason;
        break;
    case GuardState::Unsupported:
        admission.reason = result.reason == UnavailableReason::None
            ? UnavailableReason::PlatformGuardUnsupported
            : result.reason;
        break;
    }
    return admission;
}

} // namespace lightning::documentworker
