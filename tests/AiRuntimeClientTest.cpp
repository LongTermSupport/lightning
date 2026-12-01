#include "ai/AiRuntimeClient.h"
#include "ai/AiTypes.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QProcess>
#include <QSet>
#include <QSignalSpy>
#include <QStringList>
#include <QtTest>

#include <algorithm>
#include <utility>

using lightning::ai::AiRuntime;
using lightning::ai::AiRuntimeClient;
using lightning::ai::Capability;
using lightning::ai::ErrorCode;
using lightning::ai::JobRequest;
using lightning::ai::JobResult;

namespace {

const QString kMockRuntime = QString::fromUtf8(AI_MOCK_RUNTIME);
const QString kStderrSecret = QStringLiteral("sk-live-MOCK-STDERR-secret");

QStringList g_capturedMessages;

void captureMessage(QtMsgType, const QMessageLogContext &, const QString &message)
{
    g_capturedMessages.append(message);
}

JobRequest transcriptionRequest(const QString &mode = {})
{
    JobRequest request;
    request.capability = Capability::Transcription;
    request.source.accountId = QStringLiteral("@tester:example.org");
    request.source.sessionGeneration = 1;
    request.source.roomId = QStringLiteral("!room:example.org");
    request.source.eventIds = {QStringLiteral("$event")};
    request.source.contentHash = QByteArrayLiteral("hash");
    request.payloadInfo.insert(QStringLiteral("kind"), QStringLiteral("pcm16"));
    request.payloadInfo.insert(QStringLiteral("sampleRate"), 16000);
    request.payload = QByteArray(3200, '\0');
    if (!mode.isEmpty())
        request.params.insert(QStringLiteral("mock"), mode);
    return request;
}

JobResult takeResult(QSignalSpy &spy)
{
    const QList<QVariant> arguments = spy.takeFirst();
    return arguments.at(0).value<JobResult>();
}

} // namespace

class AiRuntimeClientTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase();
    void helloReportsProtocolAndCapabilities();
    void transcriptionReturnsTheMockSegments();
    void slowRunReportsProgress();
    void cancelOfSlowIsCancelledAndProcessStaysUsable();
    void cancelOfHangKillsAndNextRunSpawnsAgain();
    void crashIsRuntimeCrashed();
    void watchdogTimeoutKills();
    void idleUnloadExitsOnItsOwn();
    void stderrContentNeverReachesTheLog();
    void runtimeTempDirectoryIsRemovedOnShutdownDuringWork();
    void runtimeTempDirectoryIsRemovedAfterForcedStop();
    void cancelThenSecondRunSettlesBoth();
    void cancelForAnotherJobDoesNotCancelTheActiveJob();
    void replacementStartedFromFailureCallbackKeepsItsStaging();
    void oldShutdownTimerDoesNotKillAReplacement();
    void childEnvironmentCarriesOnlyTheAllowlist();
};

void AiRuntimeClientTest::initTestCase()
{
    qRegisterMetaType<JobResult>("lightning::ai::JobResult");
    QLoggingCategory::setFilterRules(QStringLiteral("lightning.ai.info=true\n"
                                                   "lightning.ai.debug=true"));
    QVERIFY(!kMockRuntime.isEmpty());
    QVERIFY2(QFileInfo::exists(kMockRuntime), qPrintable(kMockRuntime));
}

void AiRuntimeClientTest::helloReportsProtocolAndCapabilities()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy hello(&client, &AiRuntime::helloFinished);

    client.hello();
    QVERIFY(hello.wait(15000));
    const QList<QVariant> arguments = hello.takeFirst();
    QVERIFY(arguments.at(0).toBool());

    const QJsonObject info = arguments.at(1).toJsonObject();
    QCOMPARE(info.value(QStringLiteral("protocol")).toInt(), 1);
    QStringList capabilities;
    const QJsonArray array = info.value(QStringLiteral("capabilities")).toArray();
    for (const QJsonValue &value : array)
        capabilities.append(value.toString());
    QCOMPARE(capabilities.size(), 5);
    for (const QString &id :
         {QStringLiteral("transcription"), QStringLiteral("ocr"),
          QStringLiteral("translation"), QStringLiteral("dictation"),
          QStringLiteral("summarization")}) {
        QVERIFY2(capabilities.contains(id), qPrintable(id));
    }
    QCOMPARE(client.spawnCount(), 1);
}

void AiRuntimeClientTest::transcriptionReturnsTheMockSegments()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(1, transcriptionRequest());
    QVERIFY(finished.wait(15000));
    const JobResult result = takeResult(finished);

    QVERIFY(result.error == ErrorCode::None);
    QCOMPARE(result.text, QStringLiteral("mock transcript"));
    QCOMPARE(result.segments.size(), 2);
    QCOMPARE(result.segments.at(0).startMs, qint64(0));
    QCOMPARE(result.segments.at(0).endMs, qint64(1000));
    QCOMPARE(result.segments.at(0).confidence, 0.9);
    QCOMPARE(result.segments.at(1).startMs, qint64(1000));
    QCOMPARE(result.segments.at(1).endMs, qint64(2000));
    QCOMPARE(result.segments.at(1).confidence, 0.4);
}

void AiRuntimeClientTest::slowRunReportsProgress()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy progress(&client, &AiRuntime::jobProgress);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(2, transcriptionRequest(QStringLiteral("slow")));
    QVERIFY(finished.wait(15000));
    QVERIFY(progress.count() >= 2);
    QVERIFY(takeResult(finished).error == ErrorCode::None);
}

void AiRuntimeClientTest::cancelOfSlowIsCancelledAndProcessStaysUsable()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy progress(&client, &AiRuntime::jobProgress);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(3, transcriptionRequest(QStringLiteral("slow")));
    QTRY_VERIFY_WITH_TIMEOUT(progress.count() > 0, 5000);
    client.cancel(3);
    QVERIFY(finished.wait(10000));
    QVERIFY(takeResult(finished).error == ErrorCode::Cancelled);

    QSignalSpy finishedAgain(&client, &AiRuntime::jobFinished);
    client.run(4, transcriptionRequest());
    QVERIFY(finishedAgain.wait(15000));
    QVERIFY(takeResult(finishedAgain).error == ErrorCode::None);
}

void AiRuntimeClientTest::cancelOfHangKillsAndNextRunSpawnsAgain()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(5, transcriptionRequest(QStringLiteral("hang")));
    QTest::qWait(300);
    client.cancel(5);
    QVERIFY(finished.wait(8000));
    QVERIFY(takeResult(finished).error == ErrorCode::Cancelled);

    const int spawns = client.spawnCount();
    QSignalSpy finishedAgain(&client, &AiRuntime::jobFinished);
    client.run(6, transcriptionRequest());
    QVERIFY(finishedAgain.wait(15000));
    QVERIFY(takeResult(finishedAgain).error == ErrorCode::None);
    QCOMPARE(client.spawnCount(), spawns + 1);
}

void AiRuntimeClientTest::crashIsRuntimeCrashed()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(7, transcriptionRequest(QStringLiteral("crash")));
    QVERIFY(finished.wait(15000));
    QVERIFY(takeResult(finished).error == ErrorCode::RuntimeCrashed);
}

void AiRuntimeClientTest::watchdogTimeoutKills()
{
    AiRuntimeClient client(kMockRuntime);
    client.setWatchdogTimeoutForTest(300);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(8, transcriptionRequest(QStringLiteral("hang")));
    QVERIFY(finished.wait(10000));
    QVERIFY(takeResult(finished).error == ErrorCode::Timeout);
}

void AiRuntimeClientTest::idleUnloadExitsOnItsOwn()
{
    AiRuntimeClient client(kMockRuntime);
    client.setIdleTimeoutForTest(200);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);
    QSignalSpy exited(&client, &AiRuntime::exited);

    client.run(9, transcriptionRequest());
    QVERIFY(finished.wait(15000));
    QVERIFY(takeResult(finished).error == ErrorCode::None);

    QTRY_VERIFY_WITH_TIMEOUT(exited.count() >= 1, 5000);
}

void AiRuntimeClientTest::stderrContentNeverReachesTheLog()
{
    g_capturedMessages.clear();
    QtMessageHandler previous = qInstallMessageHandler(captureMessage);

    {
        AiRuntimeClient client(kMockRuntime);
        QSignalSpy finished(&client, &AiRuntime::jobFinished);
        QSignalSpy exited(&client, &AiRuntime::exited);

        client.run(10, transcriptionRequest(QStringLiteral("stderr")));
        QVERIFY(finished.wait(15000));
        QVERIFY(takeResult(finished).error == ErrorCode::None);

        client.shutdown();
        QVERIFY(exited.wait(5000));
        QVERIFY(client.stderrBytes() > 0);
    }

    qInstallMessageHandler(previous);

    for (const QString &message : std::as_const(g_capturedMessages))
        QVERIFY2(!message.contains(kStderrSecret), qPrintable(message));
    QVERIFY(std::any_of(g_capturedMessages.cbegin(), g_capturedMessages.cend(),
                        [](const QString &message) {
                            return message.contains(QStringLiteral("stderr bytes"));
                        }));
}

void AiRuntimeClientTest::runtimeTempDirectoryIsRemovedOnShutdownDuringWork()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy exited(&client, &AiRuntime::exited);

    client.run(12, transcriptionRequest(QStringLiteral("slow")));
    QTRY_VERIFY_WITH_TIMEOUT(!client.runtimeTempPathForTest().isEmpty(), 5000);
    const QString path = client.runtimeTempPathForTest();
    QVERIFY(QFileInfo(path).isDir());

    client.shutdown();
    QVERIFY(exited.wait(15000));
    QVERIFY(!QFileInfo::exists(path));
}

void AiRuntimeClientTest::runtimeTempDirectoryIsRemovedAfterForcedStop()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy exited(&client, &AiRuntime::exited);

    client.run(13, transcriptionRequest(QStringLiteral("hang")));
    QTRY_VERIFY_WITH_TIMEOUT(!client.runtimeTempPathForTest().isEmpty(), 5000);
    const QString path = client.runtimeTempPathForTest();
    QVERIFY(QFileInfo(path).isDir());

    client.cancel(13);
    QVERIFY(exited.wait(15000));
    QVERIFY(!QFileInfo::exists(path));
}

void AiRuntimeClientTest::cancelThenSecondRunSettlesBoth()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy settled(&client, &AiRuntime::jobFinished);
    QHash<quint64, JobResult> results;
    connect(&client, &AiRuntime::jobFinished, &client,
            [&results](const JobResult &result) {
                results.insert(result.jobId, result);
            });

    client.run(20, transcriptionRequest(QStringLiteral("slow")));
    client.cancel(20);
    client.run(21, transcriptionRequest());
    QTRY_VERIFY_WITH_TIMEOUT(results.size() == 2, 20000);
    QCOMPARE(settled.count(), 2);
    QVERIFY(results.contains(20));
    QVERIFY(results.contains(21));
    QVERIFY(results.value(20).error == ErrorCode::Cancelled);
    const ErrorCode secondError = results.value(21).error;
    QVERIFY(secondError == ErrorCode::Busy || secondError == ErrorCode::None);
}

void AiRuntimeClientTest::cancelForAnotherJobDoesNotCancelTheActiveJob()
{
    QProcess process;
    process.setProgram(kMockRuntime);
    process.setProcessChannelMode(QProcess::SeparateChannels);
    process.start();
    QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));

    auto write = [&process](const QJsonObject &header) {
        process.write(lightning::ai::runtime::encodeFrame(header));
        return process.waitForBytesWritten(5000);
    };
    QVERIFY(write(QJsonObject{
        {QStringLiteral("op"), QStringLiteral("run")},
        {QStringLiteral("job"), 30},
        {QStringLiteral("capability"), QStringLiteral("transcription")},
        {QStringLiteral("params"),
         QJsonObject{{QStringLiteral("mock"), QStringLiteral("slow")}}},
        {QStringLiteral("payloadInfo"),
         QJsonObject{{QStringLiteral("kind"), QStringLiteral("pcm16")},
                     {QStringLiteral("sampleRate"), 16000}}}}));
    QVERIFY(write(QJsonObject{{QStringLiteral("op"), QStringLiteral("cancel")},
                              {QStringLiteral("job"), 31}}));

    lightning::ai::runtime::FrameReader reader;
    QElapsedTimer timer;
    timer.start();
    bool terminal = false;
    QJsonObject result;
    while (!terminal && timer.elapsed() < 15000) {
        if (process.bytesAvailable() > 0)
            reader.feed(process.readAllStandardOutput());
        else if (!process.waitForReadyRead(500)
                 && process.state() == QProcess::NotRunning)
            break;
        while (auto frame = reader.next()) {
            if (frame->header.value(QStringLiteral("job")).toInteger() == 30
                && frame->header.contains(QStringLiteral("segments"))) {
                result = frame->header;
                terminal = true;
            }
        }
    }
    QVERIFY(terminal);
    QCOMPARE(result.value(QStringLiteral("ok")).toBool(), true);

    QVERIFY(write(QJsonObject{{QStringLiteral("op"), QStringLiteral("shutdown")}}));
    QVERIFY(process.waitForFinished(10000));
}

void AiRuntimeClientTest::replacementStartedFromFailureCallbackKeepsItsStaging()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy exited(&client, &AiRuntime::exited);
    QHash<quint64, JobResult> results;
    QString replacementPath;
    bool startedReplacement = false;
    connect(&client, &AiRuntime::jobFinished, &client,
            [&](const JobResult &result) {
                results.insert(result.jobId, result);
                if (result.jobId == 40 && !startedReplacement) {
                    startedReplacement = true;
                    client.run(41, transcriptionRequest());
                    replacementPath = client.runtimeTempPathForTest();
                }
            });

    client.run(40, transcriptionRequest(QStringLiteral("crash")));
    QTRY_VERIFY_WITH_TIMEOUT(results.size() == 2, 20000);
    QVERIFY(results.value(40).error == ErrorCode::RuntimeCrashed);
    QVERIFY(results.value(41).error == ErrorCode::None);
    QVERIFY(!replacementPath.isEmpty());
    QVERIFY(QFileInfo(replacementPath).isDir());

    client.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(exited.count() >= 2, 10000);
    QVERIFY(!QFileInfo::exists(replacementPath));
}

void AiRuntimeClientTest::oldShutdownTimerDoesNotKillAReplacement()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy exited(&client, &AiRuntime::exited);
    QString replacementPath;
    bool startedReplacement = false;
    connect(&client, &AiRuntime::exited, &client, [&] {
        if (startedReplacement)
            return;
        startedReplacement = true;
        client.run(51, transcriptionRequest(QStringLiteral("hang")));
        replacementPath = client.runtimeTempPathForTest();
    });

    client.run(50, transcriptionRequest(QStringLiteral("slow")));
    client.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(startedReplacement, 10000);
    QVERIFY(!replacementPath.isEmpty());
    QVERIFY(QFileInfo(replacementPath).isDir());

    QTest::qWait(2600);
    QCOMPARE(exited.count(), 1);
    QVERIFY(QFileInfo(replacementPath).isDir());

    client.cancel(51);
    QTRY_VERIFY_WITH_TIMEOUT(exited.count() >= 2, 10000);
    QVERIFY(!QFileInfo::exists(replacementPath));
}

void AiRuntimeClientTest::childEnvironmentCarriesOnlyTheAllowlist()
{
    qputenv("LIGHTNING_AI_TEST_SECRET", "parent-only");
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(11, transcriptionRequest(QStringLiteral("env")));
    QVERIFY(finished.wait(15000));
    const JobResult result = takeResult(finished);
    qunsetenv("LIGHTNING_AI_TEST_SECRET");
    QVERIFY(result.error == ErrorCode::None);

    QStringList names;
    const QJsonArray array = result.extra.value(QStringLiteral("env")).toArray();
    for (const QJsonValue &value : array)
        names.append(value.toString());

    QVERIFY(!names.contains(QStringLiteral("LIGHTNING_AI_TEST_SECRET")));

    const QSet<QString> allowed{QStringLiteral("LANG"), QStringLiteral("LC_ALL"),
                                QStringLiteral("OMP_NUM_THREADS"),
                                QStringLiteral("LIGHTNING_AI_RUNTIME_TMPDIR"),
                                QStringLiteral("SystemRoot")};
    for (const QString &name : std::as_const(names))
        QVERIFY2(allowed.contains(name), qPrintable(name));
}

QTEST_GUILESS_MAIN(AiRuntimeClientTest)
#include "AiRuntimeClientTest.moc"
