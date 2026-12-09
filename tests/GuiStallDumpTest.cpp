#include <QtTest/QtTest>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJSValue>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QScopeGuard>
#include <QThread>
#include <QTimer>

#include <memory>
#include <mutex>
#include <vector>

#include "app/GuiStallDump.h"
#include "app/GuiStallTracer.h"

namespace {
std::mutex g_logMutex;
QStringList g_log;
QtMessageHandler g_previous = nullptr;

void capture(QtMsgType type, const QMessageLogContext &context, const QString &message)
{
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_log << message;
    }
    if (g_previous)
        g_previous(type, context, message);
}

QString logText()
{
    std::lock_guard<std::mutex> lock(g_logMutex);
    return g_log.join(QLatin1Char('\n'));
}
}

class GuiStallDumpTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { g_previous = qInstallMessageHandler(capture); }
    void cleanupTestCase() { qInstallMessageHandler(g_previous); }

    void init()
    {
        std::lock_guard<std::mutex> lock(g_logMutex);
        g_log.clear();
    }

    void cleanup()
    {
        stalltrace::shutdown();
        qunsetenv("LIGHTNING_GUI_STALL_DUMP");
        qunsetenv("LIGHTNING_GUI_STALL_DUMP_RSS_MB");
    }

    void switchUnsetStartsNothing()
    {
        qunsetenv("LIGHTNING_GUI_STALL_DUMP");
        QVERIFY(!stalltrace::dumpEnabled());
        stalltrace::install();
        QVERIFY(!stalltrace::running());
        QQmlEngine engine;
        stalltrace::watchEngine(&engine);
        const auto unwatch = qScopeGuard([&engine] { stalltrace::unwatchEngine(&engine); });
        QThread::msleep(1500);
        QCOMPARE(stalltrace::dumpCount(), 0);
        QVERIFY(!logText().contains(QLatin1String("STALL DUMP")));
    }

    void aJsLoopIsEndedByTheInterruptAndSaidSo()
    {
        qputenv("LIGHTNING_GUI_STALL_DUMP", "1");
        QVERIFY(stalltrace::dumpEnabled());
        stalltrace::install();
        QVERIFY(stalltrace::running());
        QTest::qWait(100);
        QQmlEngine engine;
        stalltrace::watchEngine(&engine);
        const auto unwatch = qScopeGuard([&engine] { stalltrace::unwatchEngine(&engine); });

        // Bounded, so an interrupt that is not honoured fails instead of hanging.
        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import QtQml\n"
                                            "QtObject {\n"
                                            "    function loop() {\n"
                                            "        var t = Date.now();\n"
                                            "        while (Date.now() - t < 8000) { }\n"
                                            "    }\n"
                                            "    Component.onCompleted: loop()\n"
                                            "}\n"),
                          QUrl(QStringLiteral("file:///dump-probe.qml")));
        QElapsedTimer elapsed;
        elapsed.start();
        std::unique_ptr<QObject> object(component.create());
        const qint64 loopMs = elapsed.elapsed();

        QVERIFY2(loopMs < 6000,
                 qPrintable(QStringLiteral("the loop ran %1 ms: not interrupted").arg(loopMs)));
        QTRY_VERIFY_WITH_TIMEOUT(stalltrace::dumpCount() == 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!stalltrace::interrupting(), 8000);
        const QString text = logText();
        QVERIFY2(text.contains(QLatin1String("STALL DUMP (gui thread silent)")),
                 qPrintable(text));
        QVERIFY2(text.contains(QLatin1String("anon rss")), qPrintable(text));
        QVERIFY2(text.contains(QLatin1String("so JavaScript was running")), qPrintable(text));
        QCOMPARE(engine.evaluate(QStringLiteral("1 + 1")).toInt(), 2);
    }

    void theFirstTurnAfterAnInterruptedLoopEvaluatesNormally()
    {
        qputenv("LIGHTNING_GUI_STALL_DUMP", "1");
        stalltrace::install();
        QTest::qWait(100);
        QQmlEngine engine;
        stalltrace::watchEngine(&engine);
        const auto unwatch = qScopeGuard([&engine] { stalltrace::unwatchEngine(&engine); });

        QQmlComponent component(&engine);
        component.setData(QByteArrayLiteral("import QtQml\n"
                                            "QtObject {\n"
                                            "    function loop() {\n"
                                            "        var t = Date.now();\n"
                                            "        while (Date.now() - t < 8000) { }\n"
                                            "    }\n"
                                            "    Component.onCompleted: loop()\n"
                                            "}\n"),
                          QUrl(QStringLiteral("file:///dump-probe2.qml")));
        std::unique_ptr<QObject> object(component.create());
        int firstTurn = 0;
        QTimer::singleShot(0, &engine, [&engine, &firstTurn] {
            firstTurn = engine.evaluate(QStringLiteral("1 + 1")).toInt();
        });
        QTRY_VERIFY_WITH_TIMEOUT(firstTurn != 0 || stalltrace::dumpCount() == 1, 3000);
        QTest::qWait(20);
        QCOMPARE(firstTurn, 2);
        QTRY_VERIFY_WITH_TIMEOUT(!stalltrace::interrupting(), 8000);
    }

    void aCppStallIsNotBlamedOnJavaScriptAndTheEngineSurvives()
    {
        qputenv("LIGHTNING_GUI_STALL_DUMP", "1");
        stalltrace::install();
        QTest::qWait(100);
        QQmlEngine engine;
        stalltrace::watchEngine(&engine);
        const auto unwatch = qScopeGuard([&engine] { stalltrace::unwatchEngine(&engine); });
        QThread::msleep(1800);
        QTRY_VERIFY_WITH_TIMEOUT(stalltrace::dumpCount() == 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!stalltrace::interrupting(), 8000);
        const QString text = logText();
        QVERIFY2(text.contains(QLatin1String("so it ended on its own and was not JavaScript")),
                 qPrintable(text));
        QVERIFY2(!text.contains(QLatin1String("so JavaScript was running")), qPrintable(text));
        QCOMPARE(engine.evaluate(QStringLiteral("1 + 1")).toInt(), 2);
    }

    void aHealthyLoopWithTheSwitchOnDumpsNothing()
    {
        qputenv("LIGHTNING_GUI_STALL_DUMP", "3");
        stalltrace::install();
        QQmlEngine engine;
        stalltrace::watchEngine(&engine);
        const auto unwatch = qScopeGuard([&engine] { stalltrace::unwatchEngine(&engine); });
        QTest::qWait(4000);
        QCOMPARE(stalltrace::dumpCount(), 0);
    }

    void memoryGrowthIsReported()
    {
        qputenv("LIGHTNING_GUI_STALL_DUMP", "30");
        qputenv("LIGHTNING_GUI_STALL_DUMP_RSS_MB", "32");
        stalltrace::install();
        QTest::qWait(1200);
        std::vector<std::vector<char>> blocks;
        for (int i = 0; i < 4; ++i) {
            blocks.emplace_back(20 * 1024 * 1024, char(1));
            QTest::qWait(1100);
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            logText().contains(QLatin1String("STALL DUMP (anonymous memory growth)")),
            4000);
    }
};

QTEST_MAIN(GuiStallDumpTest)
#include "GuiStallDumpTest.moc"
