#include "app/DocumentWorkerLimits.h"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

using namespace lightning::documentworker;

namespace {

class FakeGuard : public PlatformGuard
{
public:
    explicit FakeGuard(GuardResult result)
        : m_result(result)
    {
    }

    GuardResult prepare() override
    {
        ++prepared;
        return m_result;
    }

    int prepared = 0;

private:
    GuardResult m_result;
};

HelperArtifact validArtifact()
{
    HelperArtifact artifact;
    artifact.path = QStringLiteral("/opt/lightning/lightning-doc-worker");
    artifact.protocolVersion = kProtocolVersion;
    artifact.exists = true;
    artifact.executable = true;
    return artifact;
}

bool writeExecutable(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write("#!/bin/sh\nexit 0\n");
    file.close();
    return file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner
                               | QFileDevice::ExeOwner);
}

} // namespace

class DocumentWorkerLimitsTest : public QObject
{
    Q_OBJECT

private slots:
    void configuredProtocolIsPositive()
    {
        QVERIFY(kProtocolVersion > 0);
    }

    void missingHelperIsUnavailable()
    {
        HelperArtifact artifact = validArtifact();
        artifact.exists = false;
        FakeGuard guard(GuardResult::ready());

        const Admission admission = admitDocumentWorker(artifact, &guard);

        QCOMPARE(admission.state, GuardState::Unsupported);
        QCOMPARE(admission.reason, UnavailableReason::HelperMissing);
        QVERIFY(!admission.maySendStartFrame());
        QVERIFY(!admission.maySendDocumentPayload());
        QCOMPARE(guard.prepared, 0);
    }

    void nonExecutableHelperIsUnavailable()
    {
        HelperArtifact artifact = validArtifact();
        artifact.executable = false;
        FakeGuard guard(GuardResult::ready());

        const Admission admission = admitDocumentWorker(artifact, &guard);

        QCOMPARE(admission.state, GuardState::Unsupported);
        QCOMPARE(admission.reason, UnavailableReason::HelperNotExecutable);
        QVERIFY(!admission.maySendStartFrame());
        QVERIFY(!admission.maySendDocumentPayload());
    }

    void protocolMismatchIsUnavailable_data()
    {
        QTest::addColumn<quint32>("protocol");
        QTest::newRow("older") << (kProtocolVersion + 1);
        QTest::newRow("zero") << quint32(0);
    }

    void protocolMismatchIsUnavailable()
    {
        QFETCH(quint32, protocol);
        HelperArtifact artifact = validArtifact();
        artifact.protocolVersion = protocol;
        FakeGuard guard(GuardResult::ready());

        const Admission admission = admitDocumentWorker(artifact, &guard);

        QCOMPARE(admission.state, GuardState::Unsupported);
        QCOMPARE(admission.reason, UnavailableReason::ProtocolMismatch);
        QVERIFY(!admission.maySendStartFrame());
        QVERIFY(!admission.maySendDocumentPayload());
        QCOMPARE(guard.prepared, 0);
    }

    void unsupportedGuardBlocksStartFrameAndPayload()
    {
        FakeGuard guard(GuardResult::unsupported());

        const Admission admission = admitDocumentWorker(validArtifact(), &guard);

        QCOMPARE(admission.state, GuardState::Unsupported);
        QCOMPARE(admission.reason, UnavailableReason::PlatformGuardUnsupported);
        QVERIFY(!admission.maySendStartFrame());
        QVERIFY(!admission.maySendDocumentPayload());
        QCOMPARE(guard.prepared, 1);
    }

    void failedGuardBlocksStartFrameAndPayload()
    {
        FakeGuard guard(GuardResult::failed());

        const Admission admission = admitDocumentWorker(validArtifact(), &guard);

        QCOMPARE(admission.state, GuardState::Failed);
        QCOMPARE(admission.reason, UnavailableReason::PlatformGuardFailed);
        QVERIFY(!admission.maySendStartFrame());
        QVERIFY(!admission.maySendDocumentPayload());
        QCOMPARE(guard.prepared, 1);
    }

    void missingPlatformGuardIsUnavailable()
    {
        const Admission admission = admitDocumentWorker(validArtifact(), nullptr);

        QCOMPARE(admission.state, GuardState::Unsupported);
        QCOMPARE(admission.reason, UnavailableReason::PlatformGuardUnsupported);
        QVERIFY(!admission.maySendStartFrame());
        QVERIFY(!admission.maySendDocumentPayload());
    }

    void readyGuardAdmitsStartFrameAndPayload()
    {
        FakeGuard guard(GuardResult::ready());

        const Admission admission = admitDocumentWorker(validArtifact(), &guard);

        QCOMPARE(admission.state, GuardState::Ready);
        QCOMPARE(admission.reason, UnavailableReason::None);
        QVERIFY(admission.maySendStartFrame());
        QVERIFY(admission.maySendDocumentPayload());
        QCOMPARE(guard.prepared, 1);
    }

    void discoveryUsesApplicationDirectoryOnly()
    {
        QTemporaryDir applicationDir(QStringLiteral("lightning-app-XXXXXX"));
        QTemporaryDir searchDir(QStringLiteral("lightning-path-XXXXXX"));
        QVERIFY(applicationDir.isValid());
        QVERIFY(searchDir.isValid());
        QVERIFY(writeExecutable(QDir(searchDir.path()).filePath(helperExecutableName())));

        const QByteArray savedPath = qgetenv("PATH");
        qputenv("PATH", searchDir.path().toUtf8());

        const HelperArtifact absent = discoverHelperArtifact(applicationDir.path());
        QVERIFY(!absent.exists);

        const QString besideApp =
            QDir(applicationDir.path()).filePath(helperExecutableName());
        QVERIFY(writeExecutable(besideApp));

        const HelperArtifact found = discoverHelperArtifact(applicationDir.path());
        qputenv("PATH", savedPath);

        QVERIFY(found.exists);
        QVERIFY(found.executable);
        QCOMPARE(QFileInfo(found.path).absoluteFilePath(),
                 QFileInfo(besideApp).absoluteFilePath());
        QCOMPARE(found.protocolVersion, kProtocolVersion);
    }

    void discoveryReportsMissingHelper()
    {
        QTemporaryDir applicationDir(QStringLiteral("lightning-empty-XXXXXX"));
        QVERIFY(applicationDir.isValid());

        const HelperArtifact artifact = discoverHelperArtifact(applicationDir.path());

        QVERIFY(!artifact.exists);
        QVERIFY(!artifact.executable);
    }

    void discoveryRejectsEmptyApplicationDirectory()
    {
        const HelperArtifact artifact = discoverHelperArtifact(QString());
        QVERIFY(!artifact.exists);
    }
};

QTEST_GUILESS_MAIN(DocumentWorkerLimitsTest)
#include "DocumentWorkerLimitsTest.moc"
