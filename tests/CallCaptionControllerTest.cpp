#include <QtTest/QtTest>

#include <QVector>

#include <atomic>
#include <thread>
#include <vector>

#include "calls/captions/CallCaptionController.h"
#include "calls/captions/CallCaptionModel.h"
#include "calls/captions/CaptionAudioMixer.h"
#include "support/FakeCaptionRecognizer.h"

namespace {

QVector<qint16> constantSamples(int count, qint16 value)
{
    return QVector<qint16>(count, value);
}

CaptionSegment segmentFor(const CaptionStreamId &id, quint64 sequence,
                          const QString &text, bool final,
                          qint64 startMs = -1)
{
    CaptionSegment segment;
    segment.id = id;
    segment.sequence = sequence;
    segment.text = text;
    segment.final = final;
    segment.startMs = startMs;
    return segment;
}

struct CaptionFixture
{
    FakeCaptionRecognizer recognizer;
    CallCaptionController controller;

    void startReady(quint64 accountEpoch = 1, quint64 callGeneration = 1)
    {
        controller.setRecognizer(&recognizer);
        controller.setCallContext(accountEpoch, callGeneration, true);
        controller.setEnabledForCall(true);
    }

    void run()
    {
        recognizer.emitRunning(recognizer.startedId());
    }
};

}

class CallCaptionControllerTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void noRecognizerIsUnavailable()
    {
        CallCaptionController controller;
        QCOMPARE(controller.state(), QStringLiteral("unavailable"));
        QVERIFY(!controller.active());
        QVERIFY(!controller.wantsAudio());
    }

    void modelMissingStaysModelMissingAndNeverFeeds()
    {
        FakeCaptionRecognizer recognizer;
        recognizer.setAvailability(QStringLiteral("model_missing"));
        CallCaptionController controller;
        controller.setRecognizer(&recognizer);
        controller.setCallContext(4, 2, true);
        controller.setEnabledForCall(true);

        QCOMPARE(controller.state(), QStringLiteral("model_missing"));
        QCOMPARE(recognizer.startCount, 0);
        QTest::qWait(350);
        QCOMPARE(recognizer.feedCount, 0);
        QVERIFY(!controller.active());
    }

    void userActionLoadsThenRunsAndDisablingStopsOnce()
    {
        CaptionFixture fixture;
        fixture.startReady();
        QCOMPARE(fixture.controller.state(), QStringLiteral("loading"));
        QCOMPARE(fixture.recognizer.startCount, 1);
        QCOMPARE(fixture.recognizer.startedLanguage(), QStringLiteral("auto"));
        QVERIFY(fixture.controller.active());
        QVERIFY(fixture.controller.wantsAudio());

        fixture.run();
        QCOMPARE(fixture.controller.state(), QStringLiteral("running"));

        fixture.recognizer.emitSegment(
            segmentFor(fixture.recognizer.startedId(), 1,
                       QStringLiteral("hello"), true));
        auto *model = qobject_cast<CallCaptionModel *>(
            fixture.controller.segments());
        QVERIFY(model);
        QCOMPARE(model->rowCount(), 1);

        fixture.controller.setEnabledForCall(false);
        QCOMPARE(fixture.controller.state(), QStringLiteral("stopped"));
        QCOMPARE(fixture.recognizer.stopCount, 1);
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(!fixture.controller.active());
        QVERIFY(!fixture.controller.wantsAudio());

        fixture.controller.setEnabledForCall(false);
        QCOMPARE(fixture.recognizer.stopCount, 1);
    }

    void staleStreamsFromEveryGenerationAreDropped()
    {
        CaptionFixture fixture;
        fixture.startReady(9, 5);
        fixture.run();
        const CaptionStreamId current = fixture.recognizer.startedId();

        CaptionStreamId oldAccount = current;
        oldAccount.accountEpoch -= 1;
        CaptionStreamId oldCall = current;
        oldCall.callGeneration -= 1;
        CaptionStreamId oldSerial = current;
        oldSerial.requestSerial -= 1;

        auto *model = qobject_cast<CallCaptionModel *>(
            fixture.controller.segments());
        QVERIFY(model);
        fixture.recognizer.emitSegment(
            segmentFor(oldAccount, 1, QStringLiteral("old account"), true));
        fixture.recognizer.emitSegment(
            segmentFor(oldCall, 2, QStringLiteral("old call"), true));
        fixture.recognizer.emitSegment(
            segmentFor(oldSerial, 3, QStringLiteral("old request"), true));
        QCOMPARE(model->rowCount(), 0);

        fixture.recognizer.emitSegment(
            segmentFor(current, 4, QStringLiteral("current"), true));
        QCOMPARE(model->rowCount(), 1);

        fixture.controller.setCallContext(10, 5, true);
        QCOMPARE(model->rowCount(), 0);
        fixture.recognizer.emitSegment(
            segmentFor(current, 5, QStringLiteral("late"), true));
        QCOMPARE(model->rowCount(), 0);
    }

    void callEndClearsAudioAndARejoinDoesNotResume()
    {
        CaptionFixture fixture;
        fixture.startReady(3, 7);
        fixture.run();
        const CaptionStreamId current = fixture.recognizer.startedId();

        const QVector<qint16> frame = constantSamples(320, 1000);
        fixture.controller.mixer()->push(QStringLiteral("peer"), 1,
                                         frame.constData(), frame.size(), 0);
        QVERIFY(fixture.controller.mixer()->pendingUs() > 0);
        fixture.recognizer.emitSegment(
            segmentFor(current, 1, QStringLiteral("before"), true));
        auto *model = qobject_cast<CallCaptionModel *>(
            fixture.controller.segments());
        QVERIFY(model);
        QCOMPARE(model->rowCount(), 1);

        fixture.controller.setCallContext(3, 7, false);
        QCOMPARE(model->rowCount(), 0);
        QCOMPARE(fixture.controller.mixer()->pendingUs(), quint64(0));
        QCOMPARE(fixture.recognizer.stopCount, 1);
        QVERIFY(!fixture.controller.active());
        QCOMPARE(fixture.controller.state(), QStringLiteral("ready"));

        fixture.controller.setCallContext(3, 8, true);
        QCOMPARE(fixture.controller.state(), QStringLiteral("ready"));
        QVERIFY(!fixture.controller.active());
        QCOMPARE(fixture.recognizer.startCount, 1);
        QCOMPARE(model->rowCount(), 0);
    }

    void failedCanBeRetriedWithANewSerial()
    {
        CaptionFixture fixture;
        fixture.startReady(2, 6);
        fixture.run();
        const CaptionStreamId first = fixture.recognizer.startedId();
        fixture.recognizer.emitFailed(first, QStringLiteral("engine_failed"));
        QCOMPARE(fixture.controller.state(), QStringLiteral("failed"));
        QVERIFY(!fixture.controller.wantsAudio());

        fixture.controller.retry();
        QCOMPARE(fixture.controller.state(), QStringLiteral("loading"));
        QCOMPARE(fixture.recognizer.startCount, 2);
        const CaptionStreamId second = fixture.recognizer.startedId();
        QCOMPARE(second.accountEpoch, first.accountEpoch);
        QCOMPARE(second.callGeneration, first.callGeneration);
        QCOMPARE(second.requestSerial, first.requestSerial + 1);

        fixture.recognizer.emitRunning(second);
        QCOMPARE(fixture.controller.state(), QStringLiteral("running"));
    }

    void laggingIsShownAndRecovers()
    {
        CaptionFixture fixture;
        fixture.startReady();
        fixture.run();
        const CaptionStreamId current = fixture.recognizer.startedId();

        fixture.recognizer.emitLagging(current, true);
        QCOMPARE(fixture.controller.state(), QStringLiteral("lagging"));
        QVERIFY(fixture.controller.gap());
        QVERIFY(fixture.controller.wantsAudio());

        fixture.recognizer.emitLagging(current, false);
        QCOMPARE(fixture.controller.state(), QStringLiteral("running"));
    }

    void textIsPlainAndBounded()
    {
        CaptionFixture fixture;
        fixture.startReady();
        fixture.run();
        const CaptionStreamId current = fixture.recognizer.startedId();

        QString text = QStringLiteral("he") + QChar(ushort(0x01))
            + QStringLiteral("llo\nwor") + QChar(ushort(0x7f))
            + QStringLiteral("ld") + QString(600, QLatin1Char('x'));
        fixture.recognizer.emitSegment(
            segmentFor(current, 1, text, true));

        auto *model = qobject_cast<CallCaptionModel *>(
            fixture.controller.segments());
        QVERIFY(model);
        QCOMPARE(model->rowCount(), 1);
        const QString shown = model->segments().first().text;
        QVERIFY(!shown.contains(QChar(ushort(0x01))));
        QVERIFY(!shown.contains(QChar(ushort(0x7f))));
        QVERIFY(!shown.contains(QLatin1Char('\n')));
        QVERIFY(shown.startsWith(QStringLiteral("hello world")));
        QCOMPARE(shown.size(), 500);
    }

    void mixerOnlyFeedsWhileTheStreamIsWanted()
    {
        CaptionFixture fixture;
        fixture.controller.setRecognizer(&fixture.recognizer);
        fixture.controller.setCallContext(1, 1, true);

        const QVector<qint16> frame = constantSamples(320, 200);
        fixture.controller.mixer()->push(QStringLiteral("peer"), 1,
                                         frame.constData(), frame.size(), 0);
        QTest::qWait(350);
        QCOMPARE(fixture.recognizer.feedCount, 0);

        fixture.controller.setEnabledForCall(true);
        fixture.run();
        fixture.controller.mixer()->push(QStringLiteral("peer"), 1,
                                         frame.constData(), frame.size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(fixture.recognizer.feedCount > 0, 2000);
        QVERIFY(fixture.recognizer.lastChunk.id
                == fixture.recognizer.startedId());
        QCOMPARE(int(fixture.recognizer.lastChunk.pcm16.size()), 640);
    }

    void mixerSumsTracksWithSaturation()
    {
        CaptionAudioMixer mixer;
        const QVector<qint16> loud = constantSamples(320, 30000);
        mixer.push(QStringLiteral("a"), 1, loud.constData(), loud.size(), 0);
        mixer.push(QStringLiteral("b"), 1, loud.constData(), loud.size(), 0);

        const QList<CaptionPcmChunk> chunks =
            mixer.take(CaptionStreamId{ 1, 2, 3 }, 250000);
        QCOMPARE(chunks.size(), 1);
        QCOMPARE(int(chunks.first().pcm16.size()), 640);
        const auto *samples =
            reinterpret_cast<const qint16 *>(chunks.first().pcm16.constData());
        QCOMPARE(samples[0], qint16(32767));
        QCOMPARE(samples[319], qint16(32767));
    }

    void mixerKeepsFifteenSecondsAndFlagsTheGap()
    {
        CaptionAudioMixer mixer;
        const QVector<qint16> twentySeconds = constantSamples(20 * 16000, 1000);
        mixer.push(QStringLiteral("a"), 1, twentySeconds.constData(),
                   twentySeconds.size(), 0);

        QVERIFY(mixer.pendingUs() <= quint64(CaptionAudioMixer::kMaxPendingUs));
        QVERIFY(mixer.droppedUs() >= quint64(5 * 1000 * 1000));
        QVERIFY(mixer.gap());

        const QList<CaptionPcmChunk> chunks =
            mixer.take(CaptionStreamId{ 1, 1, 1 }, 20 * 1000 * 1000);
        QCOMPARE(chunks.size(), 1);
        QCOMPARE(int(chunks.first().pcm16.size()),
                 15 * 16000 * int(sizeof(qint16)));
        QCOMPARE(mixer.pendingUs(), quint64(0));
    }

    void mixerRemoveTrackDropsItsAudioAndTaints()
    {
        CaptionAudioMixer mixer;
        const QVector<qint16> a = constantSamples(640, 1000);
        const QVector<qint16> b = constantSamples(640, 500);
        mixer.push(QStringLiteral("a"), 1, a.constData(), a.size(), 0);
        mixer.push(QStringLiteral("b"), 1, b.constData(), b.size(), 0);

        mixer.removeTrack(QStringLiteral("a"));
        QVERIFY(mixer.takeTainted());
        QVERIFY(!mixer.takeTainted());
        QCOMPARE(mixer.trackCount(), 1);

        const QList<CaptionPcmChunk> chunks =
            mixer.take(CaptionStreamId{ 1, 1, 1 }, 250000);
        QCOMPARE(chunks.size(), 1);
        QVERIFY(chunks.first().gapBefore);
        QCOMPARE(int(chunks.first().pcm16.size()), 1280);
        const auto *samples =
            reinterpret_cast<const qint16 *>(chunks.first().pcm16.constData());
        QCOMPARE(samples[0], qint16(500));
        QCOMPARE(samples[639], qint16(500));
    }

    void mixerIsSafeUnderConcurrentPushAndDrain()
    {
        CaptionAudioMixer mixer;
        const CaptionStreamId id{ 5, 5, 5 };
        constexpr int kThreads = 4;
        constexpr int kFrames = 100;

        std::atomic<bool> done{ false };
        std::thread drainer([&mixer, &done, id] {
            while (!done.load()) {
                mixer.take(id, 250000);
                std::this_thread::yield();
            }
        });

        std::vector<std::thread> pushers;
        for (int thread = 0; thread < kThreads; ++thread) {
            pushers.emplace_back([&mixer, thread] {
                const QString key = QStringLiteral("track%1").arg(thread);
                const QVector<qint16> frame =
                    constantSamples(320, qint16(100 + thread));
                for (int frameIndex = 0; frameIndex < kFrames; ++frameIndex) {
                    mixer.push(key, 1, frame.constData(), frame.size(),
                               frameIndex * 20000);
                }
            });
        }
        for (std::thread &pusher : pushers)
            pusher.join();
        done = true;
        drainer.join();

        while (mixer.pendingUs() > 0) {
            if (mixer.take(id, 250000).isEmpty())
                break;
        }
        QCOMPARE(mixer.pendingSamples(), quint64(0));
        QCOMPARE(mixer.droppedUs(), quint64(0));
        QCOMPARE(mixer.consumedSamples(),
                 quint64(kThreads * kFrames * 320));
    }

    void modelKeepsTwoHundredSegments()
    {
        CallCaptionModel model;
        const CaptionStreamId id{ 1, 1, 1 };
        for (int index = 0; index < 250; ++index) {
            model.append(segmentFor(id, quint64(index),
                                    QString::number(index), true,
                                    qint64(index) * 100));
        }
        QCOMPARE(model.rowCount(), 200);
        QCOMPARE(model.segments().first().sequence, quint64(50));
        QCOMPARE(model.segments().last().sequence, quint64(249));
    }

    void modelEvictsBeyondTwoMinutes()
    {
        CallCaptionModel model;
        const CaptionStreamId id{ 1, 1, 1 };
        for (int index = 0; index < 14; ++index) {
            model.append(segmentFor(id, quint64(index),
                                    QString::number(index), true,
                                    qint64(index) * 10000));
        }
        QCOMPARE(model.rowCount(), 13);
        QCOMPARE(model.segments().first().startMs, qint64(10000));
        QCOMPARE(model.segments().last().startMs, qint64(130000));
    }

    void modelRevisesAProvisionalRowInPlace()
    {
        CallCaptionModel model;
        const CaptionStreamId id{ 1, 1, 1 };
        model.append(segmentFor(id, 1, QStringLiteral("first"), true, 0));

        model.append(segmentFor(id, 2, QStringLiteral("hel"), false, 1000));
        QCOMPARE(model.rowCount(), 2);

        model.append(segmentFor(id, 2, QStringLiteral("hello"), false, 1000));
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.segments().at(1).text, QStringLiteral("hello"));

        model.append(
            segmentFor(id, 2, QStringLiteral("hello world"), true, 1000));
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.segments().at(1).text, QStringLiteral("hello world"));
        QVERIFY(model.segments().at(1).final);
    }

    void modelClearRemovesEveryRow()
    {
        CallCaptionModel model;
        const CaptionStreamId id{ 1, 1, 1 };
        model.append(segmentFor(id, 1, QStringLiteral("one"), true, 0));
        model.clear();
        QCOMPARE(model.rowCount(), 0);
    }
};

QTEST_GUILESS_MAIN(CallCaptionControllerTest)
#include "CallCaptionControllerTest.moc"
