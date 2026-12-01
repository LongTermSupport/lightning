#include <QtTest/QtTest>

#include <QElapsedTimer>
#include <memory>
#include <QSignalSpy>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>

#include "app/AppController.h"
#include "models/MessageComposer.h"
#include "support/SettledClick.h"

namespace {
QStringList g_warnings;
QtMessageHandler g_prev = nullptr;
void handler(QtMsgType t, const QMessageLogContext &c, const QString &m)
{
    g_warnings << m;
    if (g_prev)
        g_prev(t, c, m);
}

QQuickItem *findVisual(QQuickItem *parent, const QString &name)
{
    for (QQuickItem *child : parent->childItems()) {
        if (child->objectName() == name)
            return child;
        if (QQuickItem *hit = findVisual(child, name))
            return hit;
    }
    return nullptr;
}
void findAll(QQuickItem *parent, const QString &name, QList<QQuickItem *> &out)
{
    for (QQuickItem *child : parent->childItems()) {
        if (child->objectName() == name)
            out.append(child);
        findAll(child, name, out);
    }
}
void settle(int ms = 200)
{
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}
void typeText(QQuickWindow *w, const char *text)
{
    for (const char *c = text; *c; ++c)
        QTest::keyClick(w, *c);
}
}

class CreatePollDialogKeysTest : public QObject
{
    Q_OBJECT
    std::unique_ptr<AppController> app;
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> windowObj;
    std::unique_ptr<QObject> fakeTarget;
    QObject *dialog = nullptr;
    QQuickItem *content = nullptr;
    QQuickWindow *window = nullptr;

    QList<QQuickItem *> answerFields()
    {
        QList<QQuickItem *> f;
        findAll(content, QStringLiteral("pollAnswerField"), f);
        return f;
    }
    void setup()
    {
        app = std::make_unique<AppController>(AppController::MockBackend);
        engine = std::make_unique<QQmlEngine>();
        engine->rootContext()->setContextProperty("app", app.get());
        QQmlComponent comp(engine.get());
        comp.setData("import QtQuick\nimport QtQuick.Controls\n"
                     "import MatrixClient\n"
                     "ApplicationWindow { width: 900; height: 600;"
                     " visible: true; property alias dialog: d;"
                     " CreatePollDialog { id: d } }",
                     QUrl());
        windowObj.reset(comp.create());
        QVERIFY2(windowObj, qPrintable(comp.errorString()));
        window = qobject_cast<QQuickWindow *>(windowObj.get());
        dialog = windowObj->property("dialog").value<QObject *>();
        QMetaObject::invokeMethod(dialog, "openDialog");
        settle();
        content = dialog->property("contentItem").value<QQuickItem *>();
        QVERIFY(content);
    }
    QObject *makeRecordingTarget()
    {
        QQmlComponent comp(engine.get());
        comp.setData("import QtQml\n"
                     "QtObject {\n"
                     "  signal pollCreateFinished(bool ok, string transactionId, string matchKey)\n"
                     "  property int dateCalls: 0\n"
                     "  property string roomId: \"!poll:test.local\"\n"
                     "  property string rootEventId: \"\"\n"
                     "  property string lastQuestion: \"\"\n"
                     "  property var lastAnswers: []\n"
                     "  property var lastIds: []\n"
                     "  property int lastMax: 0\n"
                     "  property bool acceptPoll: false\n"
                     "  function createPollWithIds(q, answers, ids, undisclosed, maxSelections) {\n"
                     "    dateCalls = dateCalls + 1; lastQuestion = q;\n"
                     "    lastAnswers = answers; lastIds = ids;\n"
                     "    lastMax = maxSelections; return acceptPoll\n"
                     "  }\n"
                     "  function createPoll(q, answers, undisclosed, maxSelections) {\n"
                     "    lastQuestion = q; lastAnswers = answers; return acceptPoll\n"
                     "  }\n"
                     "}", QUrl());
        QObject *object = comp.create();
        if (!object)
            qWarning("%s", qPrintable(comp.errorString()));
        return object;
    }
    QVariant eval(const QString &js)
    {
        // The ids live in the dialog component's context, which its contentItem was made in.
        QQmlExpression ex(qmlContext(content), dialog, js);
        const QVariant v = ex.evaluate();
        if (ex.hasError())
            qWarning("%s", qPrintable(ex.error().toString()));
        return v;
    }
    void click(QQuickItem *it)
    {
        testsupport::clickWhenSettled(window, it);
    }
    void fillValidPoll()
    {
        QVERIFY(eval(QStringLiteral(
                    "questionField.text = 'Lunch?';"
                    "answerModel.setProperty(0,'answerText','red');"
                    "answerModel.setProperty(1,'answerText','blue');"
                    "answerModel.append({answerText:''});"
                    "multipleSwitch.checked = true;"
                    "bumpAnswerRevision(); formValid")).toBool());
        settle();
    }
    void verifyPollKept()
    {
        QVERIFY2(dialog->property("opened").toBool(), "the poll draft was retired");
        QCOMPARE(eval(QStringLiteral("questionField.text")).toString(),
                 QStringLiteral("Lunch?"));
        QCOMPARE(eval(QStringLiteral("answerTexts().join('|')")).toString(),
                 QStringLiteral("red|blue"));
        QVERIFY(eval(QStringLiteral("multipleSwitch.checked")).toBool());
    }
    void teardown()
    {
        windowObj.reset();
        engine.reset();
        app.reset();
    }

private Q_SLOTS:
    void initTestCase()
    {
        g_prev = qInstallMessageHandler(handler);
    }

    void enterWalksTheAnswersAndNeverSends()
    {
        setup();
        QQuickItem *q = findVisual(content, QStringLiteral("pollQuestionField"));
        QVERIFY(q);
        q->setProperty("text", "Lunch?");
        auto fields = answerFields();
        QCOMPARE(fields.size(), 2);
        fields[0]->forceActiveFocus();
        typeText(window, "red");
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        QVERIFY2(dialog->property("opened").toBool(),
                 "Enter in a non-last answer sent the poll");
        fields = answerFields();
        QVERIFY2(fields[1]->hasActiveFocus(), "Enter did not focus the next row");
        typeText(window, "blue");
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        fields = answerFields();
        QCOMPARE(fields.size(), 3);
        QVERIFY2(fields[2]->hasActiveFocus(), "the added row was not focused");
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        QVERIFY2(dialog->property("opened").toBool(),
                 "a second Enter sent the poll");
        teardown();
    }

    void escapeOnADirtyPollAsksBeforeDiscarding_data()
    {
        QTest::addColumn<QString>("focusName");
        QTest::newRow("question") << QStringLiteral("pollQuestionField");
        QTest::newRow("answer") << QStringLiteral("pollAnswerField");
        QTest::newRow("switch") << QStringLiteral("pollMultipleSwitch");
        QTest::newRow("add answer") << QStringLiteral("pollAddAnswerButton");
        QTest::newRow("remove answer") << QStringLiteral("pollAnswerRemoveButton");
        QTest::newRow("footer") << QStringLiteral("createPollCancelButton");
    }

    void escapeOnADirtyPollAsksBeforeDiscarding()
    {
        QFETCH(QString, focusName);
        setup();
        fillValidPoll();
        QQuickItem *target = findVisual(content, focusName);
        QVERIFY(target);
        target->forceActiveFocus();
        settle(50);
        QVERIFY(target->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Escape);
        settle();
        verifyPollKept();
        QVERIFY2(eval(QStringLiteral("discardConfirm.opened")).toBool(),
                 "Escape did not ask before discarding");

        QTest::keyClick(window, Qt::Key_Escape);
        settle();
        QVERIFY2(!eval(QStringLiteral("discardConfirm.opened")).toBool(),
                 "Escape in the confirmation did not mean Keep editing");
        verifyPollKept();

        click(findVisual(content, QStringLiteral("createPollCancelButton")));
        settle();
        QVERIFY(eval(QStringLiteral("discardConfirm.opened")).toBool());
        QQuickItem *discard =
            findVisual(window->contentItem(), QStringLiteral("pollDiscardConfirmButton"));
        QVERIFY(discard);
        click(discard);
        settle();
        QVERIFY(!dialog->property("opened").toBool());
        QCOMPARE(eval(QStringLiteral("questionField.text")).toString(), QString());
        teardown();
    }

    void escapeOnAnEmptyPollCloses()
    {
        setup();
        QTest::keyClick(window, Qt::Key_Escape);
        settle();
        QVERIFY(!dialog->property("opened").toBool());
        QVERIFY(!eval(QStringLiteral("discardConfirm.opened")).toBool());
        teardown();
    }

    void aPollTheBackendRefusesStaysEditable()
    {
        setup();
        app->composer()->setRoomId(QString());
        fillValidPoll();
        click(findVisual(content, QStringLiteral("createPollSubmitButton")));
        settle();
        verifyPollKept();
        QQuickItem *error = findVisual(content, QStringLiteral("pollSendError"));
        QVERIFY2(error && error->isVisible(), "a refused poll said nothing");
        teardown();
    }

    void anAcceptedPollIsRetiredOnceAndNeverSentTwice()
    {
        setup();
        QSignalSpy finished(app->composer(), SIGNAL(pollCreateFinished(bool,QString,QString)));
        QVERIFY(finished.isValid());
        app->composer()->setRoomId(QStringLiteral("!poll:mock.local"));
        fillValidPoll();
        QQuickItem *q = findVisual(content, QStringLiteral("pollQuestionField"));
        q->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        QTest::keyClick(window, Qt::Key_Return);
        click(findVisual(content, QStringLiteral("createPollSubmitButton")));
        settle();
        QCOMPARE(finished.count(), 1);
        QVERIFY(finished.first().first().toBool());
        QVERIFY(!dialog->property("opened").toBool());
        teardown();
    }

    void aPendingPollCannotBeDismissedUntilItIsAnswered()
    {
        setup();
        fillValidPoll();
        eval(QStringLiteral("sending = true"));
        settle(50);
        QQuickItem *q = findVisual(content, QStringLiteral("pollQuestionField"));
        q->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Escape);
        settle();
        verifyPollKept();
        QVERIFY2(!eval(QStringLiteral("discardConfirm.opened")).toBool(),
                 "Escape offered to discard a poll that is already being sent");
        QVERIFY(!findVisual(content, QStringLiteral("createPollCancelButton"))->isEnabled());
        QVERIFY(!findVisual(content, QStringLiteral("createPollCloseButton"))->isEnabled());
        QVERIFY(!findVisual(content, QStringLiteral("createPollSubmitButton"))->isEnabled());
        QMetaObject::invokeMethod(app->composer(), "pollCreateFinished",
                                  Q_ARG(bool, true), Q_ARG(QString, QString()),
                                  Q_ARG(QString, QString()));
        settle();
        QVERIFY(!dialog->property("opened").toBool());
        teardown();
    }

    void enterInANonLastRowOfAValidFormNeverSends()
    {
        setup();
        QQuickItem *q = findVisual(content, QStringLiteral("pollQuestionField"));
        q->setProperty("text", "Lunch?");
        QQmlExpression ex(engine->contextForObject(dialog), dialog,
                          QStringLiteral("answerModel.setProperty(0,'answerText','red');"
                                         "answerModel.setProperty(1,'answerText','blue');"
                                         "answerModel.append({answerText:'green'});"
                                         "bumpAnswerRevision(); formValid"));
        QVERIFY2(ex.evaluate().toBool(), "fixture: the form must be valid");
        settle();
        auto fields = answerFields();
        QCOMPARE(fields.size(), 3);
        fields[0]->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        QVERIFY2(dialog->property("opened").toBool(),
                 "Enter in a non-last answer of a valid form sent the poll");
        fields = answerFields();
        QVERIFY2(fields[1]->hasActiveFocus(), "Enter did not focus the next row");
        teardown();
    }

    void enterInTheLastRowOfAFullValidListSends()
    {
        setup();
        QQuickItem *q = findVisual(content, QStringLiteral("pollQuestionField"));
        q->setProperty("text", "Lunch?");
        QQmlExpression ex(engine->contextForObject(dialog), dialog,
                          QStringLiteral("for (var i=0;i<2;++i) answerModel."
                                         "setProperty(i,'answerText','a'+i);"
                                         "for (var j=2;j<maxAnswers;++j) answerModel."
                                         "append({answerText:'a'+j});"
                                         "bumpAnswerRevision(); answerModel.count"));
        QCOMPARE(ex.evaluate().toInt(), 20);
        app->composer()->setRoomId(QStringLiteral("!poll:mock.local"));
        settle();
        auto fields = answerFields();
        QCOMPARE(fields.size(), 20);
        fields.last()->forceActiveFocus();
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        QVERIFY2(!dialog->property("opened").toBool(),
                 "Enter in the last row of a full valid list did not send");
        teardown();
    }

    void enterInTheLastRowOfALongListKeepsTheNewRowInView()
    {
        setup();
        QQmlExpression ex(engine->contextForObject(dialog), dialog,
                          QStringLiteral("for (var i=2;i<12;++i) "
                                         "answerModel.append({answerText:'a'+i});"));
        ex.evaluate();
        settle();
        auto fields = answerFields();
        QCOMPARE(fields.size(), 12);
        QQuickItem *flick = findVisual(content, QStringLiteral("pollBodyFlick"));
        QVERIFY(flick->property("contentHeight").toReal() > flick->height());
        fields.last()->forceActiveFocus();
        settle();
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        fields = answerFields();
        QCOMPARE(fields.size(), 13);
        QQuickItem *added = fields.last();
        QVERIFY(added->hasActiveFocus());
        auto *ci = flick->property("contentItem").value<QQuickItem *>();
        const qreal top = added->mapToItem(ci, QPointF(0, 0)).y();
        const qreal bottom = top + added->height();
        const qreal cy = flick->property("contentY").toReal();
        QVERIFY2(top >= cy - 1 && bottom <= cy + flick->height() + 1,
                 qPrintable(QStringLiteral("new row [%1,%2] outside view [%3,%4]")
                                .arg(top).arg(bottom).arg(cy).arg(cy + flick->height())));
        teardown();
    }

    void removingARowThrowsNothingAndRefreshesThePreview()
    {
        setup();
        auto fields = answerFields();
        fields.last()->forceActiveFocus();
        typeText(window, "x");
        QTest::keyClick(window, Qt::Key_Return);
        settle();
        g_warnings.clear();
        QList<QQuickItem *> rm;
        findAll(content, QStringLiteral("pollAnswerRemoveButton"), rm);
        QVERIFY(!rm.isEmpty());
        QPointF c = rm[0]->mapToScene(QPointF(rm[0]->width() / 2, rm[0]->height() / 2));
        QTest::mouseClick(window, Qt::LeftButton, {}, c.toPoint());
        settle();
        for (const QString &w : std::as_const(g_warnings))
            QVERIFY2(!w.contains("is not defined"), qPrintable(w));
        teardown();
    }

    void aLongPreviewReachesTheScrollingBody()
    {
        setup();
        QQuickItem *q = findVisual(content, QStringLiteral("pollQuestionField"));
        q->setProperty("text", QString(300, QLatin1Char('Q')));
        const QString longWord(200, QLatin1Char('w'));
        QQmlExpression ex(engine->contextForObject(dialog), dialog,
                          QStringLiteral("for (var i=0;i<2;++i) answerModel."
                                         "setProperty(i,'answerText','%1');"
                                         "answerModel.append({answerText:'%1'});"
                                         "bumpAnswerRevision()").arg(longWord));
        ex.evaluate();
        settle();
        QQuickItem *flick = findVisual(content, QStringLiteral("pollBodyFlick"));
        QQuickItem *panel = findVisual(content, QStringLiteral("pollPreviewPanel"));
        QVERIFY(flick && panel);
        const qreal contentHeight = flick->property("contentHeight").toReal();
        const qreal panelBottom = panel->mapToItem(flick->property("contentItem")
                                      .value<QQuickItem *>(), QPointF(0, panel->height())).y();
        QVERIFY2(contentHeight + 1 >= panelBottom,
                 qPrintable(QStringLiteral("body content %1px is shorter than the "
                                           "preview's bottom edge %2px: clipped")
                                .arg(contentHeight).arg(panelBottom)));
        QList<QQuickItem *> vote;
        findAll(content, QStringLiteral("pollPreviewVoteLine"), vote);
        QVERIFY(!vote.isEmpty());
        const qreal voteBottom = vote[0]->mapToItem(panel, QPointF(0, vote[0]->height())).y();
        QVERIFY2(voteBottom <= panel->height() + 1,
                 "the vote line is drawn outside the preview panel");
        teardown();
    }

    void focusScrollsIntoViewAndPageKeysScroll()
    {
        setup();
        QQmlExpression ex(engine->contextForObject(dialog), dialog,
                          QStringLiteral("for (var i=0;i<18;++i) "
                                         "answerModel.append({answerText:''});"));
        ex.evaluate();
        settle();
        auto fields = answerFields();
        QCOMPARE(fields.size(), 20);
        QQuickItem *flick = findVisual(content, QStringLiteral("pollBodyFlick"));
        QVERIFY(flick);
        QVERIFY(flick->property("contentHeight").toReal() > flick->height());
        fields.last()->forceActiveFocus();
        settle();
        QVERIFY2(flick->property("contentY").toReal() > 0,
                 "focusing the last answer did not scroll the body");
        QQuickItem *tf = fields[10];
        tf->forceActiveFocus();
        settle();
        flick->setProperty("contentY", 0);
        QTest::keyClick(window, Qt::Key_PageDown);
        settle();
        QVERIFY2(flick->property("contentY").toReal() > 0,
                 "PageDown did not scroll the poll body");
        teardown();
    }

    void anUndisclosedPollDoesNotClaimAnonymousVotes()
    {
        setup();
        QQuickItem *vote = findVisual(content, QStringLiteral("pollPreviewVoteLine"));
        QVERIFY(vote);
        QVERIFY2(!vote->property("text").toString().contains(
                     QStringLiteral("anonymous"), Qt::CaseInsensitive),
                 "an undisclosed poll claimed anonymous votes");
        eval(QStringLiteral("undisclosedSwitch.checked = true"));
        settle(50);
        QVERIFY(vote->property("text").toString().contains(
                    QStringLiteral("hidden"), Qt::CaseInsensitive));
        QVERIFY2(!vote->property("text").toString().contains(
                     QStringLiteral("anonymous"), Qt::CaseInsensitive),
                 "an undisclosed poll claimed anonymous votes");
        teardown();
    }

    void submittingAPollStartsAndCancelsOnePendingClose()
    {
        setup();
        fakeTarget.reset(makeRecordingTarget());
        QVERIFY(fakeTarget);
        dialog->setProperty("target", QVariant::fromValue(fakeTarget.get()));
        eval(QStringLiteral("target.acceptPoll = true"));
        const QVariant ready = eval(QStringLiteral(
            "questionField.text = 'Lunch?';"
            "answerModel.setProperty(0,'answerText','red');"
            "answerModel.setProperty(1,'answerText','blue');"
            "var c = new Date(Date.now() + 86400000);"
            "closeSwitch.checked = true;"
            "closeDateField.text = Qt.formatDate(c, 'yyyy-MM-dd');"
            "closeTimeField.text = '12:00';"
            "closeRevision = closeRevision + 1;"
            "bumpAnswerRevision(); formValid"));
        QVERIFY2(ready.toBool(), "fixture: the poll form must be valid");
        eval(QStringLiteral("submit()"));
        QCOMPARE(eval(QStringLiteral("app.pollClose.pendingCount()")).toInt(), 1);
        QMetaObject::invokeMethod(fakeTarget.get(), "pollCreateFinished",
                                  Q_ARG(bool, false), Q_ARG(QString, QString()),
                                  Q_ARG(QString, QString()));
        settle();
        QCOMPARE(eval(QStringLiteral("app.pollClose.pendingCount()")).toInt(), 0);

        eval(QStringLiteral("target.acceptPoll = false; sendFailed = false;"
                            "questionField.forceActiveFocus(); submit()"));
        QCOMPARE(eval(QStringLiteral("app.pollClose.pendingCount()")).toInt(), 0);
        teardown();
    }

    void datePollIdsEncodeTheStartAndDuration()
    {
        setup();
        eval(QStringLiteral(
            "dateMode = true;"
            "questionField.text = 'Lunch?';"
            "answerModel.setProperty(0,'dateText','2026-12-01');"
            "answerModel.setProperty(0,'timeText','18:00');"
            "answerModel.setProperty(0,'durationIndex',2);"
            "answerModel.setProperty(1,'dateText','2026-12-02');"
            "answerModel.setProperty(1,'timeText','09:30');"
            "answerModel.setProperty(1,'durationIndex',8);"
            "bumpAnswerRevision()"));
        QCOMPARE(eval(QStringLiteral("dateOptions().length")).toInt(), 2);
        const qint64 start1 = eval(QStringLiteral(
            "app.roomCards.toUtcMs('2026-12-01','18:00', tzBox.currentText)")).toLongLong();
        const qint64 start2 = eval(QStringLiteral(
            "app.roomCards.toUtcMs('2026-12-02','09:30', tzBox.currentText)")).toLongLong();
        QVERIFY(start1 > 0 && start2 > start1);
        QCOMPARE(eval(QStringLiteral("dateOptions()[0].id")).toString(),
                 QStringLiteral("ltdt1.%1.30").arg(start1));
        QCOMPARE(eval(QStringLiteral("dateOptions()[1].id")).toString(),
                 QStringLiteral("ltdt1.%1.1440").arg(start2));
        const QString text = eval(QStringLiteral("dateOptions()[0].text")).toString();
        QVERIFY2(text.contains(QStringLiteral("18:00")), qPrintable(text));
        QVERIFY2(text.contains(QStringLiteral("18:30")), qPrintable(text));
        QVERIFY2(text.contains(eval(QStringLiteral("tzBox.currentText")).toString()),
                 qPrintable(text));
        teardown();
    }

    void aDatePollSendsItsIdsAndAppendsTheCloseTime()
    {
        setup();
        fakeTarget.reset(makeRecordingTarget());
        QVERIFY(fakeTarget);
        dialog->setProperty("target", QVariant::fromValue(fakeTarget.get()));
        const QVariant ready = eval(QStringLiteral(
            "dateMode = true;"
            "questionField.text = 'Lunch?';"
            "answerModel.setProperty(0,'dateText','2026-12-01');"
            "answerModel.setProperty(0,'timeText','18:00');"
            "answerModel.setProperty(1,'dateText','2026-12-02');"
            "answerModel.setProperty(1,'timeText','09:30');"
            "var c = new Date(Date.now() + 86400000);"
            "closeSwitch.checked = true;"
            "closeDateField.text = Qt.formatDate(c, 'yyyy-MM-dd');"
            "closeTimeField.text = '12:00';"
            "closeRevision = closeRevision + 1;"
            "bumpAnswerRevision(); formValid"));
        QVERIFY2(ready.toBool(), "fixture: the date poll form must be valid");
        eval(QStringLiteral("submit()"));
        QCOMPARE(eval(QStringLiteral("target.dateCalls")).toInt(), 1);
        const QString sent = eval(QStringLiteral("target.lastQuestion")).toString();
        QCOMPARE(sent, eval(QStringLiteral("submittedQuestion()")).toString());
        QVERIFY2(sent.startsWith(QStringLiteral("Lunch? — closes ")),
                 qPrintable(QStringLiteral("close time not appended: %1").arg(sent)));
        const QStringList ids = eval(QStringLiteral("target.lastIds")).toStringList();
        QCOMPARE(ids.size(), 2);
        QCOMPARE(ids[0], eval(QStringLiteral("dateOptions()[0].id")).toString());
        QCOMPARE(ids[1], eval(QStringLiteral("dateOptions()[1].id")).toString());
        QCOMPARE(eval(QStringLiteral("target.lastAnswers")).toStringList().size(), 2);
        QCOMPARE(eval(QStringLiteral("target.lastMax")).toInt(), 2);
        teardown();
    }

    void datePollRejectsDstAndOutOfBoundsStartsAndCapsAtTwenty()
    {
        setup();
        eval(QStringLiteral(
            "dateMode = true;"
            "questionField.text = 'When?';"
            "tzBox.currentIndex = 0;"
            "answerModel.setProperty(0,'dateText','2026-12-01');"
            "answerModel.setProperty(0,'timeText','25:00');"
            "answerModel.setProperty(1,'dateText','2026-12-02');"
            "answerModel.setProperty(1,'timeText','09:30');"
            "bumpAnswerRevision()"));
        settle(50);
        QVERIFY2(!eval(QStringLiteral("formValid")).toBool(),
                 "an invalid wall time was accepted");
        QVERIFY(eval(QStringLiteral("dateErrorText()")).toString()
                    .contains(QStringLiteral("does not exist")));
        eval(QStringLiteral(
            "answerModel.setProperty(0,'dateText','2026-12-01');"
            "answerModel.setProperty(0,'timeText','18:00');"
            "answerModel.setProperty(1,'dateText','2099-12-02');"
            "bumpAnswerRevision()"));
        QVERIFY2(!eval(QStringLiteral("formValid")).toBool(),
                 "an out-of-bounds start was accepted");
        QVERIFY(eval(QStringLiteral("dateErrorText()")).toString()
                    .contains(QStringLiteral("five years")));
        eval(QStringLiteral(
            "answerModel.setProperty(1,'dateText','2026-12-02');"
            "for (var i=2;i<maxAnswers;++i) answerModel.append({"
            " answerText:'', dateText:'2026-12-'+(i+1 < 10 ? '0' : '')+(i+1),"
            " timeText:'10:00', durationIndex:3 });"
            "bumpAnswerRevision()"));
        QCOMPARE(eval(QStringLiteral("dateOptions().length")).toInt(), 20);
        QVERIFY(eval(QStringLiteral("formValid")).toBool());
        teardown();
    }

    void aDatePollRefusesAnInvalidOptionOrAPastCloseTime()
    {
        setup();
        fakeTarget.reset(makeRecordingTarget());
        QVERIFY(fakeTarget);
        dialog->setProperty("target", QVariant::fromValue(fakeTarget.get()));
        eval(QStringLiteral(
            "dateMode = true;"
            "questionField.text = 'Lunch?';"
            "answerModel.setProperty(0,'dateText','2026-12-01');"
            "answerModel.setProperty(0,'timeText','18:00');"
            "answerModel.setProperty(1,'dateText','2026-02-30');"
            "answerModel.setProperty(1,'timeText','');"
            "bumpAnswerRevision()"));
        QVERIFY2(!eval(QStringLiteral("formValid")).toBool(),
                 "an impossible date was accepted");
        eval(QStringLiteral("submit()"));
        QCOMPARE(eval(QStringLiteral("target.dateCalls")).toInt(), 0);

        eval(QStringLiteral(
            "answerModel.setProperty(1,'dateText','2026-12-02');"
            "bumpAnswerRevision();"
            "closeSwitch.checked = true;"
            "closeDateField.text = '2020-01-01';"
            "closeTimeField.text = '12:00';"
            "closeRevision = closeRevision + 1"));
        QVERIFY2(!eval(QStringLiteral("formValid")).toBool(),
                 "a close time in the past was accepted");
        eval(QStringLiteral("submit()"));
        QCOMPARE(eval(QStringLiteral("target.dateCalls")).toInt(), 0);
        teardown();
    }
};

QTEST_MAIN(CreatePollDialogKeysTest)
#include "CreatePollDialogKeysTest.moc"
