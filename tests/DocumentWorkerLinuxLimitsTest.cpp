#include "app/DocumentWorkerLimitsLinux.h"

#include <QElapsedTimer>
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

struct DocumentProbe {
    QString text = QStringLiteral("unchanged");

    void apply(const WorkerReply &reply)
    {
        if (reply.ok && reply.header.contains("\"kind\":\"patch\""))
            text = QStringLiteral("patched");
    }
};

bool startSucceeded(const WorkerReply &reply)
{
    return reply.ok && reply.header.contains("\"state\":\"started\"");
}

} // namespace

class DocumentWorkerLinuxLimitsTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QVERIFY2(!fixturePath().isEmpty(),
                 "DOCUMENT_WORKER_BUDGET_FIXTURE is not configured");
        const QFileInfo fixture(fixturePath());
        QVERIFY(fixture.isFile());
        QVERIFY(fixture.isExecutable());
    }

    void defaultBudgetIsTheContractCeiling()
    {
        QCOMPARE(kLinuxWorkerAddressSpaceBytes, quint64(256) * 1024 * 1024);
        QVERIFY(kLinuxWorkerCpuSeconds > 0);
    }

    void refusesPayloadBeforeReady()
    {
        LinuxWorkerGuard guard(fixturePath());
        DocumentProbe document;

        const WorkerReply reply = guard.exchange(
            QByteArrayLiteral("{\"v\":1,\"id\":1,\"generation\":1,\"op\":\"apply_change\"}"),
            QByteArrayLiteral("untrusted"));

        QVERIFY(!reply.ok);
        QVERIFY(!guard.ready());
        QCOMPARE(guard.processId(), qint64(0));
        document.apply(reply);
        QCOMPARE(document.text, QStringLiteral("unchanged"));
    }

    void missingHelperIsNotReady()
    {
        LinuxWorkerGuard guard(QStringLiteral("/nonexistent/lightning-doc-worker"));
        const GuardResult result = guard.prepare();
        QVERIFY(result.state != GuardState::Ready);
        QCOMPARE(result.reason, UnavailableReason::HelperMissing);
        QVERIFY(!guard.ready());
    }

    void nonExecutableHelperIsNotReady()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("lightning-doc-worker"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("#!/bin/sh\nexit 0\n");
        file.close();
        QVERIFY(file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner));

        LinuxWorkerGuard guard(path);
        const GuardResult result = guard.prepare();
        QVERIFY(result.state != GuardState::Ready);
        QCOMPARE(result.reason, UnavailableReason::HelperNotExecutable);
        QVERIFY(!guard.ready());
    }

    void appliesLimitsBeforeTheStartFrame()
    {
        LinuxWorkerGuard guard(fixturePath());
        const GuardResult result = guard.prepare();
        QCOMPARE(result.state, GuardState::Ready);
        QVERIFY(guard.ready());
        QCOMPARE(guard.appliedAddressSpaceBytes(), kLinuxWorkerAddressSpaceBytes);
        QCOMPARE(guard.appliedCpuSeconds(), kLinuxWorkerCpuSeconds);

        const WorkerReply started = guard.start(3);
        QVERIFY(startSucceeded(started));
        QVERIFY(guard.terminateAndReap());
    }

    void memoryBudgetTerminatesOverBudgetHelper()
    {
        LinuxWorkerGuard guard(fixturePath(), LinuxWorkerBudget(),
                               QStringList{QStringLiteral("memory")});
        QCOMPARE(guard.prepare().state, GuardState::Ready);
        QVERIFY(startSucceeded(guard.start(1)));
        const qint64 pid = guard.processId();
        DocumentProbe document;

        QElapsedTimer timer;
        timer.start();
        const WorkerReply reply = guard.exchange(
            QByteArrayLiteral("{\"v\":1,\"id\":1,\"generation\":1,\"op\":\"apply_change\"}"),
            QByteArray(512, 'x'));
        const qint64 elapsed = timer.elapsed();

        document.apply(reply);
        QVERIFY2(!reply.ok || !reply.header.contains("\"state\":\"allocated\""),
                 "helper allocated past the 256 MiB address-space ceiling");
        QCOMPARE(guard.appliedAddressSpaceBytes(),
                 quint64(256) * 1024 * 1024);
        QVERIFY(guard.reaped());
        QVERIFY(elapsed < 5000);
        QVERIFY(!processAlive(pid));
        QCOMPARE(document.text, QStringLiteral("unchanged"));
    }

    void cpuBudgetTerminatesSpinningHelper()
    {
        LinuxWorkerBudget budget;
        budget.cpuSeconds = 1;
        budget.exchangeDeadlineMs = 12000;
        LinuxWorkerGuard guard(fixturePath(), budget,
                               QStringList{QStringLiteral("cpu")});
        QCOMPARE(guard.prepare().state, GuardState::Ready);
        QCOMPARE(guard.appliedCpuSeconds(), quint32(1));
        QVERIFY(startSucceeded(guard.start(1)));
        const qint64 pid = guard.processId();
        DocumentProbe document;

        QElapsedTimer timer;
        timer.start();
        const WorkerReply reply = guard.exchange(
            QByteArrayLiteral("{\"v\":1,\"id\":1,\"generation\":1,\"op\":\"apply_change\"}"),
            QByteArrayLiteral("spin"));
        const qint64 elapsed = timer.elapsed();

        document.apply(reply);
        QVERIFY(!reply.ok);
        QVERIFY(guard.reaped());
        QVERIFY2(elapsed < 8000, "CPU ceiling did not end the helper");
        QVERIFY(!processAlive(pid));
        QCOMPARE(document.text, QStringLiteral("unchanged"));
    }

    void hangDuringExchangeIsKilledAndReaped()
    {
        LinuxWorkerBudget budget;
        budget.exchangeDeadlineMs = 500;
        LinuxWorkerGuard guard(fixturePath(), budget,
                               QStringList{QStringLiteral("hang")});
        QCOMPARE(guard.prepare().state, GuardState::Ready);
        QVERIFY(startSucceeded(guard.start(1)));
        const qint64 pid = guard.processId();
        DocumentProbe document;

        QElapsedTimer timer;
        timer.start();
        const WorkerReply reply = guard.exchange(
            QByteArrayLiteral("{\"v\":1,\"id\":1,\"generation\":1,\"op\":\"apply_change\"}"),
            QByteArrayLiteral("hang"));
        const qint64 elapsed = timer.elapsed();

        document.apply(reply);
        QVERIFY(!reply.ok);
        QVERIFY(guard.reaped());
        QVERIFY(elapsed < 5000);
        QVERIFY(!processAlive(pid));
        QCOMPARE(document.text, QStringLiteral("unchanged"));
    }

    void helperExitDuringStartHandshakeKeepsDocumentState()
    {
        LinuxWorkerBudget budget;
        budget.exchangeDeadlineMs = 3000;
        LinuxWorkerGuard guard(fixturePath(), budget,
                               QStringList{QStringLiteral("exit-start")});
        QCOMPARE(guard.prepare().state, GuardState::Ready);
        const qint64 pid = guard.processId();
        DocumentProbe document;

        QElapsedTimer timer;
        timer.start();
        const WorkerReply started = guard.start(1);
        const qint64 elapsed = timer.elapsed();

        document.apply(started);
        QVERIFY(!started.ok);
        QVERIFY(guard.reaped());
        QVERIFY(elapsed < 5000);
        QVERIFY(!processAlive(pid));
        QCOMPARE(document.text, QStringLiteral("unchanged"));
    }
};

QTEST_GUILESS_MAIN(DocumentWorkerLinuxLimitsTest)
#include "DocumentWorkerLinuxLimitsTest.moc"
