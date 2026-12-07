#include <QtTest/QtTest>

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <memory>

#include "app/AppController.h"
#include "app/GuiStallTracer.h"
#include "auth/AuthManager.h"
#include "matrix/MockMatrixClient.h"
#include "models/TimelineModel.h"
#include "support/ThreadRunawayWatchdog.h"
#include "threads/ThreadController.h"

namespace {
constexpr int kSignalTimeoutMs = 5000;
constexpr int kStallLimitMs = 20000;
// Healthy first frames stall up to 2.8 s on the CI pool; a runaway stalls for 16 s or more.
constexpr qint64 kStallLimitInCaseMs = 8000;
constexpr qint64 kAnonGrowthLimitKb = 1500LL * 1024;
const QString kGeneral = QStringLiteral("!general:mock.local");
const QString kAlice = QStringLiteral("@alice:mock.local");
}

// A followed thread must come to rest, never stop the GUI thread and never grow
// memory without bound while replies arrive.
class ThreadRunawayStressQmlTest : public QObject
{
    Q_OBJECT

private:
    static bool login(AppController &controller)
    {
        QSignalSpy loginSpy(controller.auth(), &AuthManager::loginSucceeded);
        controller.auth()->login(QStringLiteral("https://mock.local"),
                                 QStringLiteral("alice"),
                                 QStringLiteral("unused"));
        return loginSpy.wait(kSignalTimeoutMs);
    }

    static TimelineEvent reply(const QString &id, int index, int kind)
    {
        TimelineEvent e;
        e.eventId = id;
        e.sender = kAlice;
        e.senderDisplayName = QStringLiteral("Alice");
        e.timestamp =
            QDateTime::currentDateTimeUtc().addSecs(-(100000 - index) * 10);
        e.status = TimelineEvent::Sent;
        switch (kind) {
        case 1: {
            // Built one pixel wide, grows once laid out.
            static const int sizes[][2] = {
                {1452, 2698}, {867, 2637}, {2670, 1188}, {1831, 2098}};
            e.type = TimelineEvent::Image;
            e.body = QStringLiteral("shot-%1.png").arg(index);
            e.mediaMxcUrl = QStringLiteral("mxc://mock.local/i%1").arg(index);
            e.mediaMimetype = QStringLiteral("image/png");
            e.mediaWidth = sizes[index % 4][0];
            e.mediaHeight = sizes[index % 4][1];
            break;
        }
        case 3:
            e.type = TimelineEvent::StateChange;
            e.stateKind = QStringLiteral("member");
            e.stateSentence = QStringLiteral("Someone joined");
            break;
        case 4:
            e.type = TimelineEvent::TextMessage;
            e.body = QStringLiteral("re %1").arg(index);
            e.replyToEventId = QStringLiteral("$mock-1:mock.local");
            e.replyToSender = QStringLiteral("Alice");
            e.replyToPreview = QStringLiteral("earlier message ").repeated(5);
            break;
        case 2:
            e.type = TimelineEvent::TextMessage;
            e.body = QString(7600, QLatin1Char('x'))
                         .replace(40, 1, QLatin1Char(' '))
                         .replace(2000, 1, QLatin1Char(' '))
                         .replace(5000, 1, QLatin1Char(' '));
            break;
        default:
            e.type = TimelineEvent::TextMessage;
            e.body = QStringLiteral("reply %1 with a little text").arg(index);
            break;
        }
        return e;
    }

    static int kindFor(int index)
    {
        if (index % 11 == 5 || index % 11 == 8)
            return 1;
        if (index == 17)
            return 2;
        if (index % 13 == 7)
            return 3;
        if (index % 10 == 9)
            return 4;
        return 0;
    }

    static QString rootFor(const QString &tag)
    {
        return QStringLiteral("$runaway-root-%1").arg(tag);
    }

    // The room timeline must hold the root before the thread opens; opening
    // rebuilds the thread timeline from the room, so the replies are loaded
    // afterwards, as ThreadPanelPaginationAnchorQmlTest does.
    QList<TimelineEvent> seedThread(MockMatrixClient &mock, const QString &tag,
                                    int replies)
    {
        TimelineEvent root = reply(rootFor(tag), 0, 0);
        root.body = QStringLiteral("thread %1").arg(tag);
        mock.appendEventForTest(kGeneral, root);

        QList<TimelineEvent> events;
        events.append(root);
        for (int i = 1; i <= replies; ++i) {
            TimelineEvent e = reply(
                QStringLiteral("$runaway-%1-%2").arg(tag).arg(i), i, kindFor(i));
            e.threadRootId = rootFor(tag);
            events.append(e);
        }
        return events;
    }


    struct Panel {
        AppController controller{AppController::MockBackend};
        MockMatrixClient *mock = nullptr;
        QQmlApplicationEngine engine;
        QQuickWindow window;
        QQuickItem *root = nullptr;
        QQuickItem *list = nullptr;
        QString tagA = QStringLiteral("va");
        QString tagB = QStringLiteral("vb");
        QString rootId;
        QString timeline;
    };

    static TimelineEvent threadRow(const QString &rootId, int i, int kind,
                                   int w = 0, int h = 0)
    {
        TimelineEvent e = reply(QStringLiteral("$var-%1").arg(i), i, kind);
        e.threadRootId = rootId;
        if (kind == 1) {
            e.mediaWidth = w;
            e.mediaHeight = h;
        }
        return e;
    }

    // Login, two thread roots, the thread panel in a 420x760 window.
    void setUpPanel(Panel &p)
    {
        QVERIFY(login(p.controller));
        p.mock = p.controller.findChild<MockMatrixClient *>();
        QVERIFY(p.mock != nullptr);
        for (const QString &tag : {p.tagA, p.tagB}) {
            TimelineEvent r = reply(rootFor(tag), 0, 0);
            r.body = QStringLiteral("thread %1").arg(tag);
            p.mock->appendEventForTest(kGeneral, r);
        }
        p.rootId = rootFor(p.tagB);
        p.timeline = MatrixClient::threadTimelineId(kGeneral, p.rootId);

        p.engine.rootContext()->setContextProperty("app", &p.controller);
        QSignalSpy createdSpy(&p.engine, &QQmlApplicationEngine::objectCreated);
        p.engine.loadFromModule(QStringLiteral("MatrixClient"),
                                QStringLiteral("ThreadPanel"));
        if (createdSpy.isEmpty())
            QVERIFY(createdSpy.wait(kSignalTimeoutMs));
        p.root = qobject_cast<QQuickItem *>(createdSpy.at(0).at(0).value<QObject *>());
        QVERIFY(p.root != nullptr);
        p.window.resize(420, 760);
        p.root->setParentItem(p.window.contentItem());
        p.root->setSize(QSizeF(p.window.width(), p.window.height()));
        p.window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&p.window));
        p.list = p.root->findChild<QQuickItem *>(QStringLiteral("threadReplyList"));
        QVERIFY(p.list != nullptr);
    }

    // Open A, close, open B, then load B empty, 3 rows, all rows.
    void openStaged(Panel &p, const QList<TimelineEvent> &rows)
    {
        p.controller.thread()->openThread(kGeneral, rootFor(p.tagA));
        QTRY_COMPARE_WITH_TIMEOUT(p.controller.thread()->state(),
                                  ThreadController::Ready, kSignalTimeoutMs);
        QTest::qWait(500);
        p.controller.thread()->close();
        p.controller.thread()->openThread(kGeneral, p.rootId);
        p.mock->resetTimelineForTest(p.timeline, {}, 0);
        QTRY_COMPARE_WITH_TIMEOUT(p.controller.thread()->state(),
                                  ThreadController::Ready, kSignalTimeoutMs);
        QTest::qWait(500);
        p.mock->resetTimelineForTest(p.timeline, rows.mid(0, 3), 0);
        QTest::qWait(250);
        p.mock->resetTimelineForTest(p.timeline, rows, 0);
        QTRY_COMPARE_WITH_TIMEOUT(p.list->property("count").toInt(),
                                  int(rows.size()), kSignalTimeoutMs);
        QTest::qWait(800);
    }

    // The thread comes to rest on its newest reply, nothing stalled, memory bounded.
    void expectRest(Panel &p, runaway::Watchdog &watchdog)
    {
        watchdog.phase("quiescence");
        QTest::qWait(1500);
        const int rowsBuilt = p.list->property("count").toInt();
        const auto y = [&p] { return p.list->property("contentY").toReal(); };
        qreal lowest = y();
        qreal highest = lowest;
        for (int i = 0; i < 30; ++i) {
            QTest::qWait(50);
            const qreal now = y();
            lowest = qMin(lowest, now);
            highest = qMax(highest, now);
            const qreal origin = p.list->property("originY").toReal();
            const qreal content = p.list->property("contentHeight").toReal();
            QVERIFY2(now >= origin - p.list->height() && now <= origin + content,
                     qPrintable(QStringLiteral(
                                    "the view left its content: contentY %1, "
                                    "origin %2, content height %3")
                                    .arg(now).arg(origin).arg(content)));
        }
        QVERIFY2(highest - lowest < 2,
                 qPrintable(QStringLiteral("a followed thread kept moving by "
                                           "itself: contentY %1 to %2 in 1.5 s")
                                .arg(lowest).arg(highest)));
        QCOMPARE(p.list->property("count").toInt(), rowsBuilt);
        QVERIFY(p.list->property("followLatest").toBool());
        QVariant atEnd;
        QVERIFY(QMetaObject::invokeMethod(p.list, "atBottomEdge",
                                          Q_RETURN_ARG(QVariant, atEnd)));
        QVERIFY2(atEnd.toBool(),
                 "a followed thread did not rest on its newest reply");
        QVERIFY2(stalltrace::maxStallMs() < kStallLimitInCaseMs,
                 qPrintable(QStringLiteral("a GUI stall of %1 ms")
                                .arg(stalltrace::maxStallMs())));
        QVERIFY2(watchdog.peakGrowthKb() < kAnonGrowthLimitKb,
                 qPrintable(QStringLiteral("anon growth peaked at %1 kB")
                                .arg(watchdog.peakGrowthKb())));
    }

    static QList<TimelineEvent> baseRows(const QString &rootId, int n)
    {
        QList<TimelineEvent> rows;
        for (int i = 0; i < n; ++i)
            rows.append(threadRow(rootId, i, 0));
        return rows;
    }

    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        QVERIFY(m_dataHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("thread-runaway-stress-qml-test"));
        QSettings().clear();
        stalltrace::install(1000);
    }

    void cleanupTestCase() { stalltrace::shutdown(); }

    void openCloseOpenThenStreamRepliesIntoAnOpenThread()
    {
        runaway::Watchdog watchdog(kStallLimitMs, kAnonGrowthLimitKb);
        QVERIFY2(watchdog.memoryMonitored(), "RssAnon is not readable");
        watchdog.phase("login");

        AppController controller(AppController::MockBackend);
        QVERIFY(login(controller));
        auto *mock = controller.findChild<MockMatrixClient *>();
        QVERIFY(mock != nullptr);

        watchdog.phase("seed");
        QHash<QString, QList<TimelineEvent>> seeded;
        seeded[QStringLiteral("a")] = seedThread(*mock, QStringLiteral("a"), 25);
        seeded[QStringLiteral("b")] = seedThread(*mock, QStringLiteral("b"), 33);
        seeded[QStringLiteral("c")] = seedThread(*mock, QStringLiteral("c"), 120);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&warnings](const QList<QQmlError> &errors) {
                    for (const auto &e : errors) {
                        const QString text = e.toString();
                        // The mock serves image rows an unresolvable host.
                        if (text.contains(QLatin1String("QQuickImage: Host mock.local"))
                            && text.contains(QLatin1String("not found")))
                            continue;
                        warnings << text;
                    }
                });
        engine.rootContext()->setContextProperty("app", &controller);
        QSignalSpy createdSpy(&engine, &QQmlApplicationEngine::objectCreated);
        engine.loadFromModule(QStringLiteral("MatrixClient"),
                              QStringLiteral("ThreadPanel"));
        if (createdSpy.isEmpty())
            QVERIFY(createdSpy.wait(kSignalTimeoutMs));
        auto *root = qobject_cast<QQuickItem *>(
            createdSpy.at(0).at(0).value<QObject *>());
        QVERIFY(root != nullptr);
        QQuickWindow window;
        window.resize(420, 760);
        root->setParentItem(window.contentItem());
        root->setSize(QSizeF(window.width(), window.height()));
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *replyList = root->findChild<QQuickItem *>(
            QStringLiteral("threadReplyList"));
        QVERIFY(replyList != nullptr);

        const struct {
            const char *tag;
            int expected;
        } sequence[] = {{"a", 26}, {"b", 34}, {"c", 121}};
        for (const auto &step : sequence) {
            watchdog.phase("open thread");
            controller.thread()->openThread(kGeneral,
                                            rootFor(QString::fromLatin1(step.tag)));
            QTRY_COMPARE_WITH_TIMEOUT(controller.thread()->state(),
                                      ThreadController::Ready, kSignalTimeoutMs);
            const QString tag = QString::fromLatin1(step.tag);
            const QString threadTimeline =
                MatrixClient::threadTimelineId(kGeneral, rootFor(tag));
            mock->resetTimelineForTest(threadTimeline, {}, 0);
            QTest::qWait(250);
            mock->resetTimelineForTest(threadTimeline,
                                       seeded.value(tag).mid(0, 3), 0);
            QTest::qWait(250);
            mock->resetTimelineForTest(threadTimeline, seeded.value(tag), 0);
            QTRY_VERIFY_WITH_TIMEOUT(
                controller.thread()->model()->rowCount() >= step.expected,
                kSignalTimeoutMs);
            QTRY_VERIFY_WITH_TIMEOUT(replyList->property("count").toInt() > 0,
                                     kSignalTimeoutMs);
            QTest::qWait(300);
            if (QLatin1String(step.tag) != QLatin1String("c")) {
                watchdog.phase("close thread");
                controller.thread()->close();
                QTest::qWait(100);
            }
        }

        watchdog.phase("stream replies");
        QTest::qWait(500);
        watchdog.rebaseline();
        stalltrace::resetMaxStall();
        const QString timelineId =
            MatrixClient::threadTimelineId(kGeneral, rootFor(QStringLiteral("c")));
        QVERIFY(replyList->property("followLatest").toBool());
        constexpr int kStreamed = 200;
        for (int i = 1; i <= kStreamed; ++i) {
            const int index = 1000 + i;
            TimelineEvent live =
                reply(QStringLiteral("$runaway-c-live-%1").arg(i), index,
                      i % 7 == 3 ? 1 : (i % 53 == 0 ? 2 : 0));
            live.threadRootId = rootFor(QStringLiteral("c"));
            mock->appendEventForTest(timelineId, live);
            if (i % 9 == 0) {
                TimelineEvent edited = reply(
                    QStringLiteral("$runaway-c-%1").arg(i % 100 + 1), i, 0);
                edited.body = QStringLiteral("edited %1").arg(i);
                edited.edited = true;
                edited.threadRootId = rootFor(QStringLiteral("c"));
                mock->replaceEventForTest(
                    timelineId, QStringLiteral("$runaway-c-%1").arg(i % 100 + 1),
                    edited);
            }
            if (i % 13 == 0)
                mock->setRoomThreadUnreadForTest(kGeneral, i % 3);
            QTest::qWait(15);
        }

        watchdog.phase("settle");
        QTRY_COMPARE_WITH_TIMEOUT(
            controller.thread()->model()->rowCount(), 121 + kStreamed,
            kSignalTimeoutMs);
        QTest::qWait(1500);

        // A runaway that returns to the event loop each pass shows no stall: the
        // thread must also come to rest on its newest built row.
        watchdog.phase("quiescence");
        const auto y = [replyList] {
            return replyList->property("contentY").toReal();
        };
        qreal lowest = y();
        qreal highest = lowest;
        for (int i = 0; i < 30; ++i) {
            QTest::qWait(50);
            const qreal now = y();
            lowest = qMin(lowest, now);
            highest = qMax(highest, now);
            const qreal origin = replyList->property("originY").toReal();
            const qreal content = replyList->property("contentHeight").toReal();
            QVERIFY2(now >= origin - replyList->height()
                         && now <= origin + content,
                     qPrintable(QStringLiteral(
                                    "the view left its content: contentY %1, "
                                    "origin %2, content height %3")
                                    .arg(now).arg(origin).arg(content)));
        }
        QVERIFY2(highest - lowest < 2,
                 qPrintable(QStringLiteral("a followed thread kept moving by "
                                           "itself: contentY %1 to %2 in 1.5 s")
                                .arg(lowest).arg(highest)));
        QVariant atEnd;
        QVERIFY(QMetaObject::invokeMethod(replyList, "atBottomEdge",
                                          Q_RETURN_ARG(QVariant, atEnd)));
        QVERIFY2(atEnd.toBool(),
                 "a followed thread did not rest on its newest reply");
        const int last = replyList->property("count").toInt() - 1;
        QQuickItem *lastItem = nullptr;
        QVERIFY(QMetaObject::invokeMethod(replyList, "itemAtIndex",
                                          Q_RETURN_ARG(QQuickItem *, lastItem),
                                          Q_ARG(int, last)));
        QVERIFY2(lastItem != nullptr, "the newest reply has no built row");
        QVERIFY(replyList->property("followLatest").toBool());

        QVERIFY2(stalltrace::maxStallMs() < kStallLimitInCaseMs,
                 qPrintable(QStringLiteral("a GUI stall of %1 ms while streaming")
                                .arg(stalltrace::maxStallMs())));
        QVERIFY2(watchdog.peakGrowthKb() < kAnonGrowthLimitKb,
                 qPrintable(QStringLiteral("anon growth peaked at %1 kB")
                                .arg(watchdog.peakGrowthKb())));
        QCOMPARE(warnings, QStringList{});
        qInfo().noquote()
            << QStringLiteral("runaway stress: peak anon growth %1 kB, stalls %2")
                   .arg(watchdog.peakGrowthKb())
                   .arg(stalltrace::stallCount());
    }

    // Ten rows (tall images early, a state row and a reply quote last), loaded
    // empty, then three, then all, into a 420x760 panel.
    void aFollowedThreadWithTallImageRowsComesToRest()
    {
        runaway::Watchdog watchdog(kStallLimitMs, kAnonGrowthLimitKb);
        QVERIFY2(watchdog.memoryMonitored(), "RssAnon is not readable");
        stalltrace::resetMaxStall();
        Panel p;
        setUpPanel(p);
        if (QTest::currentTestFailed())
            return;

        const auto row = [&p](int i) {
            TimelineEvent e;
            e.eventId = QStringLiteral("$tall-%1").arg(i);
            e.threadRootId = p.rootId;
            e.sender = i % 2 ? QStringLiteral("@bob:mock.local")
                             : QStringLiteral("@carol:mock.local");
            e.senderDisplayName = i % 2 ? QStringLiteral("Bob")
                                        : QStringLiteral("Carol");
            e.timestamp = QDateTime::currentDateTimeUtc().addSecs(-(860 - i * 20));
            e.type = TimelineEvent::TextMessage;
            e.status = TimelineEvent::Sent;
            const auto image = [&e, i](int w, int h) {
                e.type = TimelineEvent::Image;
                e.body = QStringLiteral("img%1.png").arg(i);
                e.mediaMxcUrl = QStringLiteral("mxc://mock.local/i%1").arg(i);
                e.mediaMimetype = QStringLiteral("image/png");
                e.mediaWidth = w;
                e.mediaHeight = h;
            };
            switch (i) {
            case 0: image(1452, 2698); break;
            case 1: e.body = QStringLiteral("reply 1008 xxxxxxxxxxxxxxxxxxxxx"); break;
            case 2: image(867, 2637); break;
            case 3: image(2670, 1188); break;
            case 4: image(1831, 2098); break;
            case 5: e.body = QStringLiteral("reply 1012 xxxxxxxxxxx"); break;
            case 6: e.body = QStringLiteral("reply 1013 xxxxxxxxxxxxxxxxxxx"); break;
            case 7:
                e.type = TimelineEvent::StateChange;
                e.stateKind = QStringLiteral("member");
                e.stateSentence = QStringLiteral("Someone joined");
                break;
            case 8:
                e.body = QStringLiteral("re 1015");
                e.replyToEventId = QStringLiteral("$mock-1:mock.local");
                e.replyToSender = QStringLiteral("Alice");
                e.replyToPreview = QStringLiteral("earlier message ").repeated(5);
                break;
            default: e.body = QStringLiteral("reply 1016 xxxxxxxxxxxx"); break;
            }
            return e;
        };
        QList<TimelineEvent> rows;
        for (int i = 0; i < 10; ++i)
            rows.append(row(i));
        openStaged(p, rows);
        if (QTest::currentTestFailed())
            return;
        expectRest(p, watchdog);
    }
};

QTEST_MAIN(ThreadRunawayStressQmlTest)
#include "ThreadRunawayStressQmlTest.moc"
