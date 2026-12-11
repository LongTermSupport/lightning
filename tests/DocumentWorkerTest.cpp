#include "app/DocumentWorkerLimitsLinux.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <atomic>
#include <cerrno>
#include <signal.h>
#include <thread>
#include <vector>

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

// VmRSS of this test process in KiB, or -1 when unavailable.
qint64 parentRssKiB()
{
    QFile file(QStringLiteral("/proc/self/status"));
    if (!file.open(QIODevice::ReadOnly))
        return -1;
    for (const QByteArray &line : file.readAll().split('\n')) {
        if (line.startsWith("VmRSS:")) {
            const QList<QByteArray> parts = line.simplified().split(' ');
            if (parts.size() >= 2)
                return parts.at(1).toLongLong();
        }
    }
    return -1;
}

bool runCycle(const QStringList &mode, const LinuxWorkerBudget &budget,
              const QByteArray &payload, qint64 *pid)
{
    LinuxWorkerGuard guard(fixturePath(), budget, mode);
    if (admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard).state
        != GuardState::Ready)
        return false;
    *pid = guard.processId();
    const WorkerReply reply = guard.exchange(documentHeader("apply_change"), payload);
    const bool reaped = guard.reaped() || guard.terminateAndReap();
    return reply.ok && reaped && !processAlive(*pid);
}

} // namespace

class DocumentWorkerTest : public QObject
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

    void frameCapsAcceptAtTheCapAndRefuseOneByteOver()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString record = directory.filePath(QStringLiteral("frames.txt"));

        LinuxWorkerGuard guard(fixturePath(), LinuxWorkerBudget(),
                               {QStringLiteral("echo"), record});
        QCOMPARE(admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard).state,
                 GuardState::Ready);
        const qint64 pid = guard.processId();
        QCOMPARE(frameCount(record), 1);

        const QByteArray atHeaderCap(int(kMaxHeaderBytes), 'h');
        QVERIFY(guard.exchange(atHeaderCap, QByteArrayLiteral("x")).ok);
        QCOMPARE(frameCount(record), 2);

        const QByteArray atPayloadCap(int(kMaxPayloadBytes), 'x');
        QVERIFY(guard.exchange(documentHeader("apply_change"), atPayloadCap).ok);
        QCOMPARE(frameCount(record), 3);

        QVERIFY(!guard.exchange(QByteArray(int(kMaxHeaderBytes) + 1, 'h'),
                                QByteArrayLiteral("x"))
                     .ok);
        QCOMPARE(frameCount(record), 3);
        QCOMPARE(guard.processId(), pid);
        QVERIFY(processAlive(pid));

        QVERIFY(!guard.exchange(documentHeader("apply_change"),
                                QByteArray(int(kMaxPayloadBytes) + 1, 'x'))
                     .ok);
        QCOMPARE(frameCount(record), 3);
        QCOMPARE(guard.processId(), pid);
        QVERIFY(processAlive(pid));

        QVERIFY(guard.exchange(documentHeader("apply_change", 4),
                               QByteArrayLiteral("still-admitted"))
                     .ok);
        QCOMPARE(frameCount(record), 4);
        QVERIFY(guard.terminateAndReap());
        QVERIFY(!processAlive(pid));
    }

    void repeatedCyclesLeaveNoHelperAndNoParentGrowth()
    {
        qint64 pid = 0;
        QVERIFY(runCycle({QStringLiteral("echo")}, LinuxWorkerBudget(),
                         QByteArrayLiteral("warmup"), &pid));
        const qint64 rssBefore = parentRssKiB();
        QVERIFY(rssBefore > 0);

        std::vector<qint64> pids;
        QElapsedTimer timer;
        timer.start();
        for (int cycle = 0; cycle < 12; ++cycle) {
            qint64 cyclePid = 0;
            bool ok = false;
            switch (cycle % 3) {
            case 0: {
                LinuxWorkerGuard guard(fixturePath());
                QCOMPARE(admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard)
                             .state,
                         GuardState::Ready);
                cyclePid = guard.processId();
                ok = guard.exchange(documentHeader("apply_change"),
                                    QByteArrayLiteral("cycle"))
                         .ok
                     && guard.terminateAndReap();
                break;
            }
            case 1: {
                LinuxWorkerGuard guard(fixturePath(), LinuxWorkerBudget(),
                                       QStringList{QStringLiteral("memory")});
                QCOMPARE(admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard)
                             .state,
                         GuardState::Ready);
                cyclePid = guard.processId();
                const WorkerReply reply = guard.exchange(
                    documentHeader("apply_change"), QByteArray(512, 'x'));
                ok = !reply.ok && (guard.reaped() || guard.terminateAndReap());
                break;
            }
            default: {
                LinuxWorkerBudget budget;
                budget.exchangeDeadlineMs = 300;
                LinuxWorkerGuard guard(fixturePath(), budget,
                                       QStringList{QStringLiteral("hang")});
                QCOMPARE(admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard)
                             .state,
                         GuardState::Ready);
                cyclePid = guard.processId();
                const WorkerReply reply =
                    guard.exchange(documentHeader("apply_change"),
                                   QByteArrayLiteral("hang"));
                ok = !reply.ok && (guard.reaped() || guard.terminateAndReap());
                break;
            }
            }
            QVERIFY2(ok, qPrintable(QStringLiteral("cycle %1 failed").arg(cycle)));
            QVERIFY(cyclePid > 0);
            QVERIFY2(!processAlive(cyclePid),
                     qPrintable(QStringLiteral("cycle %1 left helper %2 behind")
                                    .arg(cycle)
                                    .arg(cyclePid)));
            pids.push_back(cyclePid);
        }
        const qint64 elapsed = timer.elapsed();
        qInfo("pjdoc17 repeated cycles: 12 cycles in %lld ms", elapsed);
        QVERIFY(elapsed < 60000);

        const qint64 rssAfter = parentRssKiB();
        QVERIFY(rssAfter > 0);
        qInfo("pjdoc17 parent VmRSS: %lld KiB before, %lld KiB after 12 cycles",
              rssBefore, rssAfter);
        QVERIFY2(rssAfter - rssBefore <= 16384,
                 "parent RSS grew across repeated helper cycles");
    }

    void hangingHelperKeepsParentEventLoopResponsive()
    {
        std::atomic<qint64> helperPid{0};
        std::atomic<bool> exchangeDone{false};
        std::atomic<bool> exchangeOk{true};
        std::atomic<bool> reaped{false};

        std::thread worker([&] {
            LinuxWorkerBudget budget;
            budget.exchangeDeadlineMs = 800;
            LinuxWorkerGuard guard(fixturePath(), budget,
                                   QStringList{QStringLiteral("hang")});
            if (admitDocumentWorker(artifactFor(fixturePath()), &guard, &guard).state
                != GuardState::Ready) {
                exchangeOk.store(false);
                exchangeDone.store(true);
                return;
            }
            helperPid.store(guard.processId());
            const WorkerReply reply =
                guard.exchange(documentHeader("apply_change"),
                               QByteArrayLiteral("hang"));
            exchangeOk.store(reply.ok);
            reaped.store(guard.reaped() || guard.terminateAndReap());
            exchangeDone.store(true);
        });

        int ticks = 0;
        QEventLoop loop;
        QTimer tickTimer;
        tickTimer.setInterval(20);
        connect(&tickTimer, &QTimer::timeout, &loop, [&] {
            ++ticks;
            if (exchangeDone.load())
                loop.quit();
        });
        QTimer watchdog;
        watchdog.setSingleShot(true);
        watchdog.setInterval(10000);
        connect(&watchdog, &QTimer::timeout, &loop, &QEventLoop::quit);

        QElapsedTimer timer;
        timer.start();
        tickTimer.start();
        watchdog.start();
        loop.exec();
        const qint64 elapsed = timer.elapsed();
        tickTimer.stop();
        watchdog.stop();
        worker.join();

        qInfo("pjdoc17 hang: %d event-loop ticks in %lld ms", ticks, elapsed);
        QVERIFY2(exchangeDone.load(), "hanging exchange never returned");
        QVERIFY(!exchangeOk.load());
        QVERIFY(reaped.load());
        QVERIFY(helperPid.load() > 0);
        QVERIFY(!processAlive(helperPid.load()));
        QVERIFY(elapsed < 8000);
        QVERIFY2(ticks >= 5,
                 "parent event loop starved while the helper hung");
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
