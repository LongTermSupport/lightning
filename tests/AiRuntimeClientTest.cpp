#include "ai/AiRuntimeClient.h"
#include "ai/AiTypes.h"
#include "ai/runtime/AiFrame.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QSignalSpy>
#include <QStringList>
#include <QtTest>

#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <utility>

using lightning::ai::AiRuntime;
using lightning::ai::AiRuntimeClient;
using lightning::ai::Capability;
using lightning::ai::ErrorCode;
using lightning::ai::JobRequest;
using lightning::ai::JobResult;

namespace {

const QString kMockRuntime = QString::fromUtf8(AI_MOCK_RUNTIME);
const QString kScriptedRuntime = QString::fromUtf8(AI_SCRIPTED_RUNTIME);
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
    void progressFloodKeepsASingleTerminalResult();
    void duplicateAndInvalidRequestIdsAreRejected();
    void cancelOfSlowIsCancelledAndProcessStaysUsable();
    void cancelOfHangKillsAndNextRunSpawnsAgain();
    void crashIsRuntimeCrashed();
    void watchdogTimeoutKills();
    void idleUnloadExitsOnItsOwn();
    void stderrContentNeverReachesTheLog();
    void childEnvironmentCarriesOnlyTheAllowlist();
    void loadTracksTheSelectedModel();
    void loadFailureLeavesNoLoadedModel();
    void loadTimeoutClearsLoadingAndNextJobWorks();
    void idleUnloadClearsTheLoadedModel();
    void latePartialAndSuccessAfterCancelAreFenced();
    void staleDuplicateTerminalCannotSettleAReusedJobId();
    void staleCancelDoesNotCancelTheRunningJob();
    void jobSubmittedDuringShutdownWaitsForTheNextProcess();
    void oldShutdownTimerCannotKillTheReplacement();
    void factoryReplacementKeepsTheOldRuntimeAlive();
    void replacingAStoppedRuntimeDeletesItImmediately();
    void overlappingRunsRejectTheSecondAndTheActiveJobCancels();
    void oversizedResultTerminatesImmediately();
    void secondRunWhileOneIsActiveIsBusy();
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
    QVERIFY(arguments.at(1).toBool());

    const QJsonObject info = arguments.at(2).toJsonObject();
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

void AiRuntimeClientTest::progressFloodKeepsASingleTerminalResult()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy progress(&client, &AiRuntime::jobProgress);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    QElapsedTimer elapsed;
    elapsed.start();
    client.run(81, transcriptionRequest(QStringLiteral("flood")));
    QVERIFY(finished.wait(15000));
    const qint64 runMs = elapsed.elapsed();

    QCOMPARE(finished.count(), 1);
    const JobResult result = takeResult(finished);
    QVERIFY(result.error == ErrorCode::None);
    QVERIFY(progress.count() >= 1);
    QVERIFY2(progress.count() <= int(runMs / 100) + 2,
             qPrintable(QStringLiteral("%1 updates in %2 ms")
                            .arg(progress.count())
                            .arg(runMs)));
}

void AiRuntimeClientTest::duplicateAndInvalidRequestIdsAreRejected()
{
    QProcess process;
    process.setProgram(kMockRuntime);
    process.start();
    QVERIFY(process.waitForStarted(5000));

    using lightning::ai::runtime::FrameReader;
    using lightning::ai::runtime::encodeFrame;

    auto sendHello = [&](const QJsonValue &requestId) {
        QJsonObject hello;
        hello.insert(QStringLiteral("op"), QStringLiteral("hello"));
        hello.insert(QStringLiteral("protocol"), 1);
        hello.insert(QStringLiteral("re"), requestId);
        QVERIFY(process.write(encodeFrame(hello)) > 0);
        QVERIFY(process.waitForBytesWritten(1000));
    };

    constexpr qint64 doubleExactLimit = qint64(1) << 53;
    constexpr qint64 maxRequestId = std::numeric_limits<qint64>::max();

    sendHello(3);
    sendHello(3);
    sendHello(0);
    sendHello(1e300);
    sendHello(doubleExactLimit);
    sendHello(doubleExactLimit + 1);
    sendHello(doubleExactLimit + 2);
    sendHello(maxRequestId);

    FrameReader reader;
    QList<QJsonObject> replies;
    QElapsedTimer elapsed;
    elapsed.start();
    while (replies.size() < 8 && elapsed.elapsed() < 10000) {
        if (!process.waitForReadyRead(500))
            continue;
        reader.feed(process.readAllStandardOutput());
        while (auto frame = reader.next())
            replies.append(frame->header);
    }

    process.kill();
    QVERIFY(process.waitForFinished(2000));
    QVERIFY(!reader.failed());
    QCOMPARE(replies.size(), 8);

    QCOMPARE(replies.at(0).value(QStringLiteral("re")).toInteger(), qint64(3));
    QVERIFY(!replies.at(0).contains(QStringLiteral("error")));
    QCOMPARE(replies.at(1).value(QStringLiteral("re")).toInteger(), qint64(3));
    QCOMPARE(replies.at(1).value(QStringLiteral("error")).toString(),
             QStringLiteral("duplicate_request"));
    QVERIFY(!replies.at(1).value(QStringLiteral("ok")).toBool(true));
    QCOMPARE(replies.at(2).value(QStringLiteral("re")).toInteger(), qint64(0));
    QCOMPARE(replies.at(2).value(QStringLiteral("error")).toString(),
             QStringLiteral("invalid_request"));
    QVERIFY(!replies.at(2).value(QStringLiteral("ok")).toBool(true));

    QCOMPARE(replies.at(3).value(QStringLiteral("re")).toDouble(), 1e300);
    QCOMPARE(replies.at(3).value(QStringLiteral("error")).toString(),
             QStringLiteral("invalid_request"));
    QVERIFY(!replies.at(3).value(QStringLiteral("ok")).toBool(true));

    QCOMPARE(replies.at(4).value(QStringLiteral("re")).toInteger(), doubleExactLimit);
    QVERIFY(!replies.at(4).contains(QStringLiteral("error")));
    QCOMPARE(replies.at(5).value(QStringLiteral("re")).toInteger(),
             doubleExactLimit + 1);
    QVERIFY(!replies.at(5).contains(QStringLiteral("error")));
    QCOMPARE(replies.at(6).value(QStringLiteral("re")).toInteger(),
             doubleExactLimit + 2);
    QVERIFY(!replies.at(6).contains(QStringLiteral("error")));
    QCOMPARE(replies.at(7).value(QStringLiteral("re")).toInteger(), maxRequestId);
    QVERIFY(!replies.at(7).contains(QStringLiteral("error")));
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
                                QStringLiteral("SystemRoot")};
    for (const QString &name : std::as_const(names))
        QVERIFY2(allowed.contains(name), qPrintable(name));
}


void AiRuntimeClientTest::loadTracksTheSelectedModel()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy loaded(&client, &AiRuntime::loadFinished);

    client.load(QStringLiteral("/models/mock.gguf"), Capability::Transcription, 0);
    QVERIFY(loaded.wait(15000));
    const QList<QVariant> arguments = loaded.takeFirst();
    QVERIFY(arguments.at(1).toBool());
    QCOMPARE(client.loadedModel(), QStringLiteral("/models/mock.gguf"));

    QSignalSpy finished(&client, &AiRuntime::jobFinished);
    client.run(60, transcriptionRequest());
    QVERIFY(finished.wait(15000));
    const JobResult result = takeResult(finished);
    QVERIFY(result.error == ErrorCode::None);
    const QJsonArray models = result.extra.value(QStringLiteral("loaded")).toArray();
    QCOMPARE(models.size(), 1);
    QCOMPARE(models.at(0).toString(), QStringLiteral("/models/mock.gguf"));
}

void AiRuntimeClientTest::loadFailureLeavesNoLoadedModel()
{
    AiRuntimeClient client(kMockRuntime);

    QSignalSpy firstLoad(&client, &AiRuntime::loadFinished);
    client.load(QStringLiteral("/models/a.gguf"), Capability::Transcription, 0);
    QVERIFY(firstLoad.wait(15000));
    QVERIFY(firstLoad.takeFirst().at(1).toBool());
    QCOMPARE(client.loadedModel(), QStringLiteral("/models/a.gguf"));

    QSignalSpy failedLoad(&client, &AiRuntime::loadFinished);
    client.load(QStringLiteral("/models/missing.gguf"), Capability::Transcription, 0);
    QVERIFY(failedLoad.wait(15000));
    const QList<QVariant> arguments = failedLoad.takeFirst();
    QVERIFY(!arguments.at(1).toBool());
    QCOMPARE(arguments.at(2).toString(), QStringLiteral("model_missing"));
    QVERIFY(client.loadedModel().isEmpty());

    QSignalSpy reload(&client, &AiRuntime::loadFinished);
    client.load(QStringLiteral("/models/a.gguf"), Capability::Transcription, 0);
    QVERIFY(reload.wait(15000));
    QVERIFY(reload.takeFirst().at(1).toBool());
    QCOMPARE(client.loadedModel(), QStringLiteral("/models/a.gguf"));
}

void AiRuntimeClientTest::loadTimeoutClearsLoadingAndNextJobWorks()
{
    AiRuntimeClient client(kMockRuntime);
    client.setWatchdogTimeoutForTest(300);
    QSignalSpy loaded(&client, &AiRuntime::loadFinished);

    client.load(QStringLiteral("/models/loadhang.gguf"), Capability::Transcription, 0);
    QVERIFY(loaded.wait(10000));
    const QList<QVariant> arguments = loaded.takeFirst();
    QVERIFY(!arguments.at(1).toBool());
    QCOMPARE(arguments.at(2).toString(), QStringLiteral("timeout"));
    QVERIFY(client.loadedModel().isEmpty());

    const int spawns = client.spawnCount();
    client.setWatchdogTimeoutForTest(0);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);
    client.run(70, transcriptionRequest());
    QVERIFY(finished.wait(15000));
    QVERIFY(takeResult(finished).error == ErrorCode::None);
    QCOMPARE(client.spawnCount(), spawns + 1);
}

void AiRuntimeClientTest::idleUnloadClearsTheLoadedModel()
{
    AiRuntimeClient client(kMockRuntime);
    client.setIdleTimeoutForTest(200);
    QSignalSpy loaded(&client, &AiRuntime::loadFinished);
    QSignalSpy exited(&client, &AiRuntime::exited);

    client.load(QStringLiteral("/models/mock.gguf"), Capability::Transcription, 0);
    QVERIFY(loaded.wait(15000));
    QCOMPARE(client.loadedModel(), QStringLiteral("/models/mock.gguf"));

    QTRY_VERIFY_WITH_TIMEOUT(exited.count() >= 1, 5000);
    QVERIFY(client.loadedModel().isEmpty());
}

void AiRuntimeClientTest::latePartialAndSuccessAfterCancelAreFenced()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy partial(&client, &AiRuntime::jobPartial);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(20, transcriptionRequest(QStringLiteral("late")));
    QTest::qWait(100);
    client.cancel(20);

    QVERIFY(finished.wait(8000));
    QVERIFY(takeResult(finished).error == ErrorCode::Cancelled);
    QCOMPARE(partial.count(), 0);
}

void AiRuntimeClientTest::staleDuplicateTerminalCannotSettleAReusedJobId()
{
    AiRuntimeClient client(kScriptedRuntime);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    JobRequest oldRequest = transcriptionRequest(QStringLiteral("stale"));
    oldRequest.source.accountId = QStringLiteral("@old:example.org");
    oldRequest.source.roomId = QStringLiteral("!old:example.org");
    client.run(42, oldRequest);
    QVERIFY(finished.wait(5000));
    QCOMPARE(takeResult(finished).text, QStringLiteral("first"));

    client.shutdown();
    JobRequest newRequest = transcriptionRequest(QStringLiteral("fresh"));
    newRequest.source.accountId = QStringLiteral("@new:example.org");
    newRequest.source.roomId = QStringLiteral("!new:example.org");
    client.run(42, newRequest);

    QTest::qWait(350);
    QCOMPARE(finished.count(), 0);

    QVERIFY(finished.wait(5000));
    QCOMPARE(finished.count(), 1);
    const JobResult result = takeResult(finished);
    QCOMPARE(result.text, QStringLiteral("fresh"));
    QCOMPARE(result.source.accountId, newRequest.source.accountId);
    QCOMPARE(result.source.roomId, newRequest.source.roomId);
}

void AiRuntimeClientTest::staleCancelDoesNotCancelTheRunningJob()
{
    QProcess process;
    process.setProgram(kMockRuntime);
    process.start();
    QVERIFY(process.waitForStarted(5000));

    using lightning::ai::runtime::FrameReader;
    using lightning::ai::runtime::encodeFrame;

    QJsonObject run;
    run.insert(QStringLiteral("op"), QStringLiteral("run"));
    run.insert(QStringLiteral("job"), 7);
    run.insert(QStringLiteral("capability"), QStringLiteral("transcription"));
    run.insert(QStringLiteral("params"),
               QJsonObject{{QStringLiteral("mock"), QStringLiteral("slow")}});
    run.insert(QStringLiteral("payloadInfo"),
               QJsonObject{{QStringLiteral("kind"), QStringLiteral("pcm16")}});
    QVERIFY(process.write(encodeFrame(run, QByteArray(64, '\0'))) > 0);
    QVERIFY(process.waitForBytesWritten(1000));
    QTest::qWait(250);

    QJsonObject cancel;
    cancel.insert(QStringLiteral("op"), QStringLiteral("cancel"));
    cancel.insert(QStringLiteral("job"), 8);
    QVERIFY(process.write(encodeFrame(cancel)) > 0);
    QVERIFY(process.waitForBytesWritten(1000));

    FrameReader reader;
    QByteArray pending;
    bool sawResult = false;
    bool resultOk = false;
    QElapsedTimer elapsed;
    elapsed.start();
    while (!sawResult && elapsed.elapsed() < 10000) {
        if (process.waitForReadyRead(500))
            pending += process.readAllStandardOutput();
        if (pending.isEmpty())
            continue;
        reader.feed(pending);
        pending.clear();
        while (auto frame = reader.next()) {
            if (frame->header.value(QStringLiteral("job")).toInteger() == 7
                && frame->header.contains(QStringLiteral("ok"))) {
                sawResult = true;
                resultOk = frame->header.value(QStringLiteral("ok")).toBool();
                break;
            }
        }
    }

    process.kill();
    QVERIFY(process.waitForFinished(2000));
    QVERIFY(!reader.failed());
    QVERIFY(sawResult);
    QVERIFY2(resultOk, "a cancel for another job must not cancel the running one");
}

void AiRuntimeClientTest::jobSubmittedDuringShutdownWaitsForTheNextProcess()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy first(&client, &AiRuntime::jobFinished);

    client.run(30, transcriptionRequest());
    QVERIFY(first.wait(15000));
    QVERIFY(takeResult(first).error == ErrorCode::None);

    const int spawns = client.spawnCount();
    client.shutdown();

    QSignalSpy second(&client, &AiRuntime::jobFinished);
    client.run(31, transcriptionRequest());
    QVERIFY(second.wait(15000));
    QVERIFY(takeResult(second).error == ErrorCode::None);
    QCOMPARE(client.spawnCount(), spawns + 1);
}

void AiRuntimeClientTest::oldShutdownTimerCannotKillTheReplacement()
{
    AiRuntimeClient client(kMockRuntime);
    client.setWatchdogTimeoutForTest(10000);
    QSignalSpy first(&client, &AiRuntime::jobFinished);

    client.run(40, transcriptionRequest());
    QVERIFY(first.wait(15000));
    QVERIFY(takeResult(first).error == ErrorCode::None);

    client.shutdown();

    JobRequest waitRequest = transcriptionRequest(QStringLiteral("wait"));
    waitRequest.params.insert(QStringLiteral("delayMs"), 2500);
    QSignalSpy second(&client, &AiRuntime::jobFinished);
    client.run(41, waitRequest);

    QVERIFY(second.wait(7000));
    QVERIFY(takeResult(second).error == ErrorCode::None);
}

void AiRuntimeClientTest::factoryReplacementKeepsTheOldRuntimeAlive()
{
    const QFileInfo mock(kMockRuntime);
    const QString alternatePath =
        mock.absolutePath() + QStringLiteral("/./") + mock.fileName();
    QVERIFY(alternatePath != kMockRuntime);

    lightning::ai::ProcessRuntimeFactory factory;
    AiRuntime *first = factory.runtimeFor(QStringLiteral("mock"), kMockRuntime);
    QVERIFY(first);

    QSignalSpy hello(first, &AiRuntime::helloFinished);
    QSignalSpy firstFinished(first, &AiRuntime::jobFinished);
    first->run(50, transcriptionRequest(QStringLiteral("slow")));
    QTest::qWait(200);
    QVERIFY(first->spawnCount() > 0);

    first->hello();
    AiRuntime *second = factory.runtimeFor(QStringLiteral("mock"), alternatePath);
    QVERIFY(second);
    QVERIFY(second != first);

    QVERIFY(hello.wait(8000));
    QVERIFY(firstFinished.wait(8000));
    QVERIFY(takeResult(firstFinished).error == ErrorCode::None);

    QSignalSpy secondFinished(second, &AiRuntime::jobFinished);
    second->run(51, transcriptionRequest());
    QVERIFY(secondFinished.wait(8000));
    QVERIFY(takeResult(secondFinished).error == ErrorCode::None);
}

void AiRuntimeClientTest::replacingAStoppedRuntimeDeletesItImmediately()
{
    const QFileInfo mock(kMockRuntime);
    const QString alternatePath =
        mock.absolutePath() + QStringLiteral("/./") + mock.fileName();
    QVERIFY(alternatePath != kMockRuntime);

    lightning::ai::ProcessRuntimeFactory factory;
    AiRuntime *first = factory.runtimeFor(QStringLiteral("mock"), kMockRuntime);
    QVERIFY(first);

    {
        QSignalSpy hello(first, &AiRuntime::helloFinished);
        first->hello();
        QVERIFY(hello.wait(10000));

        QSignalSpy exited(first, &AiRuntime::exited);
        first->shutdown();
        QVERIFY(exited.wait(5000));
    }

    QPointer<QObject> watcher(first);
    AiRuntime *second = factory.runtimeFor(QStringLiteral("mock"), alternatePath);
    QVERIFY(second);
    QVERIFY(watcher.isNull());
}

void AiRuntimeClientTest::overlappingRunsRejectTheSecondAndTheActiveJobCancels()
{
    QProcess process;
    process.setProgram(kMockRuntime);
    process.start();
    QVERIFY(process.waitForStarted(5000));

    using lightning::ai::runtime::FrameReader;
    using lightning::ai::runtime::encodeFrame;

    FrameReader reader;
    QByteArray pending;
    auto send = [&](const QJsonObject &header, const QByteArray &payload = {}) {
        if (process.write(encodeFrame(header, payload)) <= 0)
            return false;
        return process.waitForBytesWritten(1000);
    };
    auto readMatching = [&](const std::function<bool(const QJsonObject &)> &match,
                            int timeoutMs) -> std::optional<QJsonObject> {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (!pending.isEmpty()) {
                reader.feed(pending);
                pending.clear();
            }
            while (auto frame = reader.next()) {
                if (match(frame->header))
                    return frame->header;
            }
            if (process.waitForReadyRead(50))
                pending += process.readAllStandardOutput();
        }
        return std::nullopt;
    };
    auto runFor = [](qint64 job, const QString &mode) {
        return QJsonObject{
            {QStringLiteral("op"), QStringLiteral("run")},
            {QStringLiteral("job"), QJsonValue(double(job))},
            {QStringLiteral("capability"), QStringLiteral("transcription")},
            {QStringLiteral("params"), QJsonObject{{QStringLiteral("mock"), mode}}},
            {QStringLiteral("payloadInfo"),
             QJsonObject{{QStringLiteral("kind"), QStringLiteral("pcm16")}}}};
    };

    QVERIFY(send(runFor(1, QStringLiteral("slow")), QByteArray(64, '\0')));
    QVERIFY(readMatching(
                [](const QJsonObject &header) {
                    return header.value(QStringLiteral("job")).toInteger() == 1
                        && header.contains(QStringLiteral("fraction"));
                },
                5000)
                .has_value());

    QVERIFY(send(runFor(2, QStringLiteral("slow")), QByteArray(64, '\0')));
    const auto rejected = readMatching(
        [](const QJsonObject &header) {
            return header.value(QStringLiteral("job")).toInteger() == 2
                && header.contains(QStringLiteral("ok"));
        },
        3000);
    QVERIFY(rejected.has_value());
    QVERIFY(!rejected->value(QStringLiteral("ok")).toBool());
    QCOMPARE(rejected->value(QStringLiteral("error")).toString(),
             QStringLiteral("busy"));

    QVERIFY(send(QJsonObject{{QStringLiteral("op"), QStringLiteral("cancel")},
                             {QStringLiteral("job"), QJsonValue(1)}}));
    const auto cancelled = readMatching(
        [](const QJsonObject &header) {
            return header.value(QStringLiteral("job")).toInteger() == 1
                && header.contains(QStringLiteral("ok"));
        },
        5000);
    QVERIFY(cancelled.has_value());
    QVERIFY(!cancelled->value(QStringLiteral("ok")).toBool());
    QCOMPARE(cancelled->value(QStringLiteral("error")).toString(),
             QStringLiteral("cancelled"));

    QVERIFY(send(runFor(3, {}), QByteArray(64, '\0')));
    const auto finishedRun = readMatching(
        [](const QJsonObject &header) {
            return header.value(QStringLiteral("job")).toInteger() == 3
                && header.contains(QStringLiteral("ok"));
        },
        5000);
    QVERIFY(finishedRun.has_value());
    QVERIFY(finishedRun->value(QStringLiteral("ok")).toBool());

    process.kill();
    QVERIFY(process.waitForFinished(2000));
}

void AiRuntimeClientTest::oversizedResultTerminatesImmediately()
{
    AiRuntimeClient client(kMockRuntime);
    client.setWatchdogTimeoutForTest(10000);
    QSignalSpy finished(&client, &AiRuntime::jobFinished);

    client.run(80, transcriptionRequest(QStringLiteral("big")));
    QVERIFY2(finished.wait(5000),
             "an unencodable result must complete before the watchdog");
    QCOMPARE(takeResult(finished).error, ErrorCode::InputTooLarge);
}

void AiRuntimeClientTest::secondRunWhileOneIsActiveIsBusy()
{
    AiRuntimeClient client(kMockRuntime);
    QSignalSpy progress(&client, &AiRuntime::jobProgress);

    client.run(90, transcriptionRequest(QStringLiteral("slow")));
    QTRY_VERIFY_WITH_TIMEOUT(progress.count() > 0, 5000);

    QSignalSpy second(&client, &AiRuntime::jobFinished);
    client.run(91, transcriptionRequest());
    QCOMPARE(second.count(), 1);
    QCOMPARE(takeResult(second).error, ErrorCode::Busy);

    QSignalSpy cancelled(&client, &AiRuntime::jobFinished);
    client.cancel(90);
    QVERIFY(cancelled.wait(5000));
    QCOMPARE(takeResult(cancelled).error, ErrorCode::Cancelled);

    QSignalSpy later(&client, &AiRuntime::jobFinished);
    client.run(92, transcriptionRequest());
    QVERIFY(later.wait(10000));
    QCOMPARE(takeResult(later).error, ErrorCode::None);
}

QTEST_GUILESS_MAIN(AiRuntimeClientTest)
#include "AiRuntimeClientTest.moc"
