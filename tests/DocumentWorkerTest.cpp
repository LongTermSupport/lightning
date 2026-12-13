#include "app/DocumentWorkerLimitsLinux.h"

#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include <cerrno>
#include <signal.h>

using namespace lightning::documentworker;

namespace {

QString fixturePath()
{
#ifdef DOCUMENT_WORKER_BUDGET_FIXTURE
    return QString::fromUtf8(DOCUMENT_WORKER_BUDGET_FIXTURE);
#else
    return QString();
#endif
}

bool processAlive(qint64 pid)
{
    if (pid <= 0)
        return false;
    errno = 0;
    return ::kill(static_cast<pid_t>(pid), 0) == 0 || errno != ESRCH;
}

HelperArtifact artifactFor(const QString &path)
{
    const QFileInfo info(path);
    HelperArtifact artifact;
    artifact.path = path;
    artifact.exists = info.isFile();
    artifact.executable = artifact.exists && info.isExecutable();
    return artifact;
}

QByteArray documentHeader(const char *op, int id = 1)
{
    return "{\"v\":" + QByteArray::number(kProtocolVersion)
        + ",\"id\":" + QByteArray::number(id)
        + ",\"generation\":0,\"op\":\"" + QByteArray(op) + "\"}";
}

int frameCount(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    return int(file.readAll().count('\n'));
}
} // namespace

class DocumentWorkerTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY2(!fixturePath().isEmpty(),
                 "DOCUMENT_WORKER_BUDGET_FIXTURE is not configured");
        const QFileInfo fixture(fixturePath());
        QVERIFY(fixture.isFile());
        QVERIFY(fixture.isExecutable());
    }

    void helperExitAfterStartFailsExchangeAndNeverRespawnsOnSameGuard()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString record = directory.filePath(QStringLiteral("frames.txt"));

        LinuxWorkerGuard guard(fixturePath(), LinuxWorkerBudget(),
                               {QStringLiteral("exit-after-start"), record});
        QCOMPARE(admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard).state,
                 GuardState::Ready);
        const qint64 pid = guard.processId();
        QVERIFY(pid > 0);
        QCOMPARE(frameCount(record), 1);

        const WorkerReply reply = guard.exchange(documentHeader("apply_change"),
                                                 QByteArrayLiteral("document"));
        QVERIFY(!reply.ok);
        QVERIFY(guard.reaped());
        QVERIFY(!processAlive(pid));
        QCOMPARE(frameCount(record), 2);

        const WorkerReply second = guard.exchange(documentHeader("apply_change", 2),
                                                  QByteArrayLiteral("document"));
        QVERIFY(!second.ok);
        QCOMPARE(guard.processId(), pid);
        QCOMPARE(frameCount(record), 2);
        QVERIFY(!processAlive(pid));
        QVERIFY(guard.terminateAndReap());
    }

    void terminatedGuardRefusesFurtherExchangesWithoutRespawn()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString record = directory.filePath(QStringLiteral("frames.txt"));

        LinuxWorkerGuard guard(fixturePath(), LinuxWorkerBudget(),
                               {QStringLiteral("echo"), record});
        QCOMPARE(admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard).state,
                 GuardState::Ready);
        const qint64 pid = guard.processId();
        QVERIFY(pid > 0);
        QVERIFY(guard.exchange(documentHeader("apply_change"),
                               QByteArrayLiteral("document"))
                    .ok);
        QCOMPARE(frameCount(record), 2);

        QVERIFY(guard.terminateAndReap());
        QVERIFY(guard.reaped());
        QVERIFY(!processAlive(pid));

        const WorkerReply reply = guard.exchange(documentHeader("apply_change", 2),
                                                 QByteArrayLiteral("late"));
        QVERIFY(!reply.ok);
        QCOMPARE(guard.processId(), pid);
        QCOMPARE(frameCount(record), 2);
        QVERIFY(!processAlive(pid));
        QVERIFY(guard.terminateAndReap());
        QVERIFY(!processAlive(pid));
    }
};

QTEST_GUILESS_MAIN(DocumentWorkerTest)
#include "DocumentWorkerTest.moc"
