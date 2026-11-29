#include <QtTest/QtTest>

#include <QGuiApplication>
#include <QJSValue>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QVariantList>
#include <QVariantMap>

#include <memory>

#include "app/AppController.h"
#include "app/ConversationPane.h"
#include "app/PaneManager.h"
#include "app/SettingsManager.h"
#include "app/WorkspaceController.h"
#include "auth/AuthManager.h"
#include "models/MessageComposer.h"

namespace {

const QString kGeneral = QStringLiteral("!general:mock.local");
const QString kDevs = QStringLiteral("!devs:mock.local");

const char *kScene = R"QML(
import QtQuick
import QtQuick.Controls
import MatrixClient

ApplicationWindow {
    id: win
    width: 1280
    height: 800
    visible: true
    color: AppTheme.background
    LayoutMirroring.enabled: app.localization.rightToLeft
    LayoutMirroring.childrenInherit: true

    MainScreen {
        objectName: "mainScreen"
        anchors.fill: parent
    }
    AccountMenu {
        id: testAccountMenu
        objectName: "testAccountMenu"
    }
}
)QML";

QList<QVariant> asList(const QVariant &value)
{
    if (value.metaType().id() == qMetaTypeId<QJSValue>())
        return value.value<QJSValue>().toVariant().toList();
    return value.toList();
}

bool hasAction(const QVariant &actions, const QString &id)
{
    const QList<QVariant> rows = asList(actions);
    for (const QVariant &row : rows) {
        if (row.toMap().value(QStringLiteral("id")).toString() == id)
            return true;
    }
    return false;
}

}

class WorkspacePanesQmlTest : public QObject
{
    Q_OBJECT

private:
    AppController *m_controller = nullptr;
    QQmlEngine *m_engine = nullptr;
    QObject *m_root = nullptr;
    QQuickWindow *m_window = nullptr;

    static QQuickItem *findItem(QQuickItem *parent, const QString &name)
    {
        if (!parent)
            return nullptr;
        if (parent->objectName() == name)
            return parent;
        for (QQuickItem *child : parent->childItems()) {
            if (QQuickItem *hit = findItem(child, name))
                return hit;
        }
        return nullptr;
    }

    static void collectItems(QQuickItem *parent, const QString &name,
                             QList<QQuickItem *> &out)
    {
        if (!parent)
            return;
        if (parent->objectName() == name)
            out.append(parent);
        for (QQuickItem *child : parent->childItems())
            collectItems(child, name, out);
    }

    static QString className(QObject *object)
    {
        return object ? QString::fromLatin1(object->metaObject()->className())
                      : QString();
    }

    static QQuickItem *findMessageDelegate(QQuickItem *parent)
    {
        if (!parent)
            return nullptr;
        if (className(parent).contains(QStringLiteral("MessageDelegate"))
                && parent->isVisible()
                && !parent->property("actionKey").toString().isEmpty())
            return parent;
        for (QQuickItem *child : parent->childItems()) {
            if (QQuickItem *hit = findMessageDelegate(child))
                return hit;
        }
        return nullptr;
    }

    static QQuickItem *findPinnedFlickable(QQuickItem *parent)
    {
        if (!parent)
            return nullptr;
        if (parent->metaObject()->indexOfProperty("pinnedActionsKey") >= 0)
            return parent;
        for (QQuickItem *child : parent->childItems()) {
            if (QQuickItem *hit = findPinnedFlickable(child))
                return hit;
        }
        return nullptr;
    }

    static void collectPaneSlots(QQuickItem *parent, QList<QQuickItem *> &out)
    {
        if (!parent)
            return;
        if (parent->objectName().startsWith(QStringLiteral("paneSlot_")))
            out.append(parent);
        for (QQuickItem *child : parent->childItems())
            collectPaneSlots(child, out);
    }

    QList<QQuickItem *> paneSlots() const
    {
        QList<QQuickItem *> out;
        QQuickItem *row = findItem(m_window->contentItem(),
                                   QStringLiteral("workspacePanes"));
        collectPaneSlots(row, out);
        return out;
    }

    QQuickItem *paneSlot(const QString &paneId) const
    {
        return findItem(m_window->contentItem(),
                        QStringLiteral("paneSlot_") + paneId);
    }

    QQuickItem *timelineForPane(const QString &paneId) const
    {
        QQuickItem *slot = paneSlot(paneId);
        return slot ? slot->property("timeline").value<QQuickItem *>()
                    : nullptr;
    }

    QObject *accountMenu()
    {
        return m_root->findChild<QObject *>(QStringLiteral("testAccountMenu"));
    }

    void openAccountMenu()
    {
        QObject *menu = accountMenu();
        QVERIFY(menu);
        QMetaObject::invokeMethod(menu, "open");
        QTRY_VERIFY(menu->property("opened").toBool());
        QTest::qWait(100);
    }

    void clickRow(const QString &name)
    {
        QObject *row = m_root->findChild<QObject *>(name);
        QVERIFY2(row, qPrintable(name));
        QMetaObject::invokeMethod(row, "click");
        QTest::qWait(120);
    }

    QObject *openPaneOverflowMenu(const QString &paneId)
    {
        QQuickItem *timeline = timelineForPane(paneId);
        if (!timeline)
            return nullptr;
        QObject *menu = timeline->findChild<QObject *>(
            QStringLiteral("roomHeaderOverflowMenu"));
        if (!menu)
            return nullptr;
        QMetaObject::invokeMethod(menu, "open");
        for (int i = 0; i < 40 && !menu->property("opened").toBool(); ++i)
            QTest::qWait(50);
        if (!menu->property("opened").toBool())
            return nullptr;
        QTest::qWait(80);
        return menu;
    }

    QString workspaceName(const QString &id) const
    {
        const QVariantList rows = m_controller->workspaces()->workspaces();
        for (const QVariant &row : rows) {
            const QVariantMap map = row.toMap();
            if (map.value(QStringLiteral("id")).toString() == id)
                return map.value(QStringLiteral("name")).toString();
        }
        return {};
    }

    void openTwoPanes()
    {
        m_controller->workspaces()->openInNewPane(kDevs, QString());
        QTRY_COMPARE(m_controller->panes()->rowCount(), 2);
        QTest::qWait(200);
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("workspace-panes-qml-test"));
    }

    void init()
    {
        QSettings settings;
        settings.clear();
        settings.sync();

        m_controller = new AppController(AppController::MockBackend);
        QSignalSpy loginSpy(m_controller->auth(), &AuthManager::loginSucceeded);
        m_controller->auth()->login(QStringLiteral("https://mock.local"),
                                    QStringLiteral("alice"),
                                    QStringLiteral("unused"));
        QVERIFY2(loginSpy.wait(5000), "mock sign-in did not finish");
        m_engine = new QQmlEngine(this);
        m_engine->rootContext()->setContextProperty(QStringLiteral("app"),
                                                    m_controller);
        QQmlComponent component(m_engine);
        component.setData(QByteArray(kScene),
                          QUrl(QStringLiteral("workspacepanes.qml")));
        m_root = component.create();
        QVERIFY2(m_root, qPrintable(component.errorString()));
        component.setParent(m_root);
        m_window = qobject_cast<QQuickWindow *>(m_root);
        QVERIFY(m_window);
        QVERIFY(QTest::qWaitForWindowExposed(m_window));
        m_controller->setCurrentRoomId(kGeneral);
        QTest::qWait(250);
    }

    void cleanup()
    {
        delete m_root;
        m_root = nullptr;
        delete m_controller;
        m_controller = nullptr;
        m_engine = nullptr;
    }

    void onePaneLooksLikeToday()
    {
        QCOMPARE(m_controller->panes()->rowCount(), 1);
        QCOMPARE(paneSlots().size(), 1);
        QQuickItem *pane = findItem(m_window->contentItem(),
                                    QStringLiteral("timelinePane"));
        QVERIFY(pane);
        QCOMPARE(pane->parentItem()->objectName(),
                 QStringLiteral("paneSlot_p1"));

        auto *rail = findItem(m_window->contentItem(),
                              QStringLiteral("spacesRail"));
        auto *rooms = findItem(m_window->contentItem(),
                               QStringLiteral("roomsPanel"));
        QVERIFY(rail && rooms);
        const QRectF railRect = rail->mapRectToScene(
            QRectF(0, 0, rail->width(), rail->height()));
        const QRectF roomsRect = rooms->mapRectToScene(
            QRectF(0, 0, rooms->width(), rooms->height()));
        const QRectF paneRect = pane->mapRectToScene(
            QRectF(0, 0, pane->width(), pane->height()));
        const qreal baseX = railRect.right() + 1 + roomsRect.width() + 1;
        QCOMPARE(qRound(paneRect.x()), qRound(baseX));
        QCOMPARE(qRound(paneRect.width()), qRound(m_window->width() - baseX));
        qInfo() << "one-pane timeline x/width" << paneRect.x() << paneRect.width();

        QList<QQuickItem *> rings;
        collectItems(m_window->contentItem(), QStringLiteral("paneFocusRing"),
                     rings);
        QCOMPARE(rings.size(), 1);
        QVERIFY(!rings.first()->isVisible());

        QObject *menu = openPaneOverflowMenu(QStringLiteral("p1"));
        QVERIFY(menu);
        QObject *close = menu->findChild<QObject *>(
            QStringLiteral("overflowClosePane"));
        QObject *left = menu->findChild<QObject *>(
            QStringLiteral("overflowMovePaneLeft"));
        QObject *right = menu->findChild<QObject *>(
            QStringLiteral("overflowMovePaneRight"));
        QVERIFY(close && left && right);
        QVERIFY(!close->property("visible").toBool());
        QVERIFY(!left->property("visible").toBool());
        QVERIFY(!right->property("visible").toBool());
    }

    void openInNewPaneShowsTwoPanesWithTheirOwnRooms()
    {
        openTwoPanes();
        QCOMPARE(paneSlots().size(), 2);
        ConversationPane *p1 = m_controller->panes()->paneForId(
            QStringLiteral("p1"));
        ConversationPane *p2 = m_controller->panes()->paneForId(
            QStringLiteral("p2"));
        QVERIFY(p1 && p2);
        QCOMPARE(p1->roomId(), kGeneral);
        QCOMPARE(p2->roomId(), kDevs);
        QVERIFY(p1->roomId() != p2->roomId());
        QCOMPARE(m_controller->focusedPane(), p2);
        QQuickItem *focused = timelineForPane(p2->paneId());
        QVERIFY(focused);
        QCOMPARE(focused->objectName(), QStringLiteral("timelinePane"));
        QVERIFY(timelineForPane(p1->paneId())->objectName().isEmpty());
    }

    void clickingAMessageActionInAnUnfocusedPaneFocusesItAndStillRunsTheAction()
    {
        openTwoPanes();
        ConversationPane *p1 = m_controller->panes()->paneForId(
            QStringLiteral("p1"));
        ConversationPane *p2 = m_controller->panes()->paneForId(
            QStringLiteral("p2"));
        QVERIFY(p1 && p2);
        m_controller->panes()->focusPane(p1->paneId());
        QTRY_COMPARE(m_controller->focusedPane(), p1);

        QQuickItem *pane2 = timelineForPane(p2->paneId());
        QVERIFY(pane2);
        QQuickItem *flick = findPinnedFlickable(pane2);
        QVERIFY2(flick, "pane 2 timeline view not found");

        QQuickItem *reply = nullptr;
        QQuickItem *delegate = findMessageDelegate(pane2);
        QTRY_VERIFY_WITH_TIMEOUT((delegate = findMessageDelegate(pane2)),
                                 4000);
        QVERIFY(delegate);
        flick->setProperty("pinnedActionsKey",
                           delegate->property("actionKey").toString());
        QTRY_VERIFY_WITH_TIMEOUT(
            (reply = delegate->findChild<QQuickItem *>(
                 QStringLiteral("messageReplyButton"))) && reply->isVisible(),
            4000);
        QVERIFY(reply->isEnabled());

        const QPointF sceneCentre = reply->mapToScene(
            QPointF(reply->width() / 2, reply->height() / 2));
        QTest::mouseClick(m_window, Qt::LeftButton, Qt::NoModifier,
                          sceneCentre.toPoint());
        QTest::qWait(150);

        QCOMPARE(m_controller->focusedPane(), p2);
        QVERIFY2(!p2->composer()->replyingToEventId().isEmpty(),
                 "the reply action did not run in the unfocused pane");
        QVERIFY(p1->composer()->replyingToEventId().isEmpty());
    }

    void typingGoesToTheFocusedPane()
    {
        openTwoPanes();
        ConversationPane *p1 = m_controller->panes()->paneForId(
            QStringLiteral("p1"));
        ConversationPane *p2 = m_controller->panes()->paneForId(
            QStringLiteral("p2"));
        QVERIFY(p1 && p2);

        QQuickItem *pane2 = timelineForPane(p2->paneId());
        QVERIFY(pane2);
        QQuickItem *input = findItem(pane2, QStringLiteral("composerInput"));
        QVERIFY2(input, "pane 2 composer input not found");
        input->forceActiveFocus(Qt::MouseFocusReason);
        QTest::qWait(120);

        QCOMPARE(m_controller->focusedPane(), p2);
        QCOMPARE(m_controller->composer(), p2->composer());
        QVERIFY(m_controller->composer() != p1->composer());
    }

    void resizeIsSavedOnRelease()
    {
        openTwoPanes();
        QQuickItem *handle = findItem(m_window->contentItem(),
                                      QStringLiteral("paneSplitHandle"));
        QVERIFY(handle);

        QVariant sizesBefore;
        QMetaObject::invokeMethod(findItem(m_window->contentItem(),
                                           QStringLiteral("workspacePanes")),
                                  "paneSizes", Q_RETURN_ARG(QVariant, sizesBefore));
        const QList<QVariant> before = asList(sizesBefore);
        QCOMPARE(before.size(), 2);

        const QPointF centre = handle->mapToScene(
            QPointF(handle->width() / 2, handle->height() / 2));
        const QPoint start = centre.toPoint();
        QTest::mousePress(m_window, Qt::LeftButton, Qt::NoModifier, start);
        for (int step = 1; step <= 4; ++step) {
            QTest::mouseMove(m_window, start + QPoint(step * 30, 0));
            QTest::qWait(30);
        }
        QTest::mouseRelease(m_window, Qt::LeftButton, Qt::NoModifier,
                            start + QPoint(120, 0));
        QTest::qWait(250);

        QVariant sizesAfter;
        QMetaObject::invokeMethod(findItem(m_window->contentItem(),
                                           QStringLiteral("workspacePanes")),
                                  "paneSizes", Q_RETURN_ARG(QVariant, sizesAfter));
        const QList<QVariant> after = asList(sizesAfter);
        QCOMPARE(after.size(), 2);
        const double first = after.at(0).toDouble();
        const double second = after.at(1).toDouble();
        QVERIFY2(qAbs(first + second - 1.0) < 0.001,
                 qPrintable(QStringLiteral("sizes do not sum to 1: %1 + %2")
                                .arg(first).arg(second)));
        QVERIFY2(first > before.at(0).toDouble() + 0.02,
                 qPrintable(QStringLiteral("resize not saved: %1 -> %2")
                                .arg(before.at(0).toDouble()).arg(first)));
    }

    void moveLeftRightSwapsUnderRtl()
    {
        m_controller->localization()->setLanguage(QStringLiteral("ar"));
        QTRY_VERIFY(m_controller->localization()->rightToLeft());
        QTest::qWait(150);
        openTwoPanes();

        ConversationPane *p1 = m_controller->panes()->paneForId(
            QStringLiteral("p1"));
        QVERIFY(p1);
        m_controller->panes()->focusPane(p1->paneId());
        QTRY_COMPARE(m_controller->focusedPane(), p1);

        QObject *menu = openPaneOverflowMenu(p1->paneId());
        QVERIFY(menu);
        QObject *left = menu->findChild<QObject *>(
            QStringLiteral("overflowMovePaneLeft"));
        QVERIFY(left);
        QVERIFY2(left->property("enabled").toBool(),
                 "Move pane left is disabled at the visual end under RTL");
        QMetaObject::invokeMethod(left, "click");
        QTest::qWait(150);

        QCOMPARE(m_controller->panes()->paneIdAt(0), QStringLiteral("p2"));
        QCOMPARE(m_controller->panes()->paneIdAt(1), QStringLiteral("p1"));
    }

    void closePaneRemovesItAndFocusesTheNeighbour()
    {
        openTwoPanes();
        ConversationPane *p2 = m_controller->panes()->paneForId(
            QStringLiteral("p2"));
        QVERIFY(p2);
        QCOMPARE(m_controller->focusedPane(), p2);

        QObject *menu = openPaneOverflowMenu(p2->paneId());
        QVERIFY(menu);
        QObject *close = menu->findChild<QObject *>(
            QStringLiteral("overflowClosePane"));
        QVERIFY(close);
        QMetaObject::invokeMethod(close, "click");
        QTest::qWait(200);

        QCOMPARE(m_controller->panes()->rowCount(), 1);
        QCOMPARE(paneSlots().size(), 1);
        QCOMPARE(m_controller->panes()->focusedPaneId(), QStringLiteral("p1"));
        QCOMPARE(m_controller->focusedPane()->roomId(), kGeneral);
    }

    void f6CyclesThroughPanes()
    {
        openTwoPanes();
        ConversationPane *p1 = m_controller->panes()->paneForId(
            QStringLiteral("p1"));
        ConversationPane *p2 = m_controller->panes()->paneForId(
            QStringLiteral("p2"));
        QVERIFY(p1 && p2);

        QQuickItem *pane1 = timelineForPane(p1->paneId());
        QVERIFY(pane1);
        QQuickItem *input = findItem(pane1, QStringLiteral("composerInput"));
        QVERIFY(input);
        input->forceActiveFocus(Qt::MouseFocusReason);
        QTRY_COMPARE(m_controller->focusedPane(), p1);

        QTest::keyClick(m_window, Qt::Key_F6);
        QTRY_COMPARE(m_controller->focusedPane(), p2);
    }

    void accountMenuListsWorkspacesAndSwitches()
    {
        QCOMPARE(int(m_controller->workspaces()->workspaces().size()), 1);
        const QString second =
            m_controller->workspaces()->createWorkspace(QStringLiteral("Ops"));
        QVERIFY(!second.isEmpty());
        QTest::qWait(100);
        QCOMPARE(m_controller->workspaces()->activeWorkspaceId(), second);
        m_controller->setCurrentRoomId(kDevs);
        QTest::qWait(150);
        QCOMPARE(m_controller->panes()->paneForId(QStringLiteral("p1"))->roomId(),
                 kDevs);

        openAccountMenu();
        QObject *row1 = m_root->findChild<QObject *>(
            QStringLiteral("accountWorkspaceRow_w1"));
        QObject *row2 = m_root->findChild<QObject *>(
            QStringLiteral("accountWorkspaceRow_") + second);
        QVERIFY(row1 && row2);
        QVERIFY(!row1->property("checked").toBool());
        QVERIFY(row2->property("checked").toBool());

        QMetaObject::invokeMethod(row1, "click");
        QTest::qWait(200);
        QCOMPARE(m_controller->workspaces()->activeWorkspaceId(),
                 QStringLiteral("w1"));
        QCOMPARE(m_controller->panes()->paneForId(QStringLiteral("p1"))->roomId(),
                 kGeneral);
    }

    void renameDialogClampsTo64AndEscapeCancels()
    {
        openAccountMenu();
        clickRow(QStringLiteral("accountWorkspaceRename"));
        QObject *dialog = accountMenu()->findChild<QObject *>(
            QStringLiteral("workspaceNameDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QQuickItem *field = dialog->findChild<QQuickItem *>(
            QStringLiteral("workspaceNameField"));
        QVERIFY(field);
        QCOMPARE(field->property("maximumLength").toInt(), 64);

        field->setProperty("text", QString());
        field->forceActiveFocus(Qt::MouseFocusReason);
        QTest::keyClicks(m_window, QString(80, QLatin1Char('a')));
        QCOMPARE(int(field->property("text").toString().size()), 64);

        QTest::keyClick(m_window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("opened").toBool());
        QCOMPARE(workspaceName(QStringLiteral("w1")), QStringLiteral("Default"));

        QMetaObject::invokeMethod(dialog, "openFor",
                                  Q_ARG(QVariant, QStringLiteral("w1")),
                                  Q_ARG(QVariant, QStringLiteral("Default")));
        QTRY_VERIFY(dialog->property("opened").toBool());
        field->setProperty("text", QStringLiteral("Renamed"));
        field->forceActiveFocus(Qt::MouseFocusReason);
        QTest::keyClick(m_window, Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("opened").toBool());
        QTRY_COMPARE(workspaceName(QStringLiteral("w1")),
                     QStringLiteral("Renamed"));
    }

    void deleteIsDisabledForTheLastWorkspace()
    {
        QCOMPARE(int(m_controller->workspaces()->workspaces().size()), 1);
        openAccountMenu();
        QObject *remove = m_root->findChild<QObject *>(
            QStringLiteral("accountWorkspaceDelete"));
        QVERIFY(remove);
        QVERIFY(!remove->property("enabled").toBool());
    }

    void paletteHasWorkspaceAndPaneActions()
    {
        QObject *switcher = m_root->findChild<QObject *>(
            QStringLiteral("quickSwitcher"));
        QVERIFY(switcher);
        QVariant actions = switcher->property("commandActions");
        for (const char *id : { "workspace-new", "workspace-rename",
                                "workspace-duplicate", "workspace-delete",
                                "pane-open" }) {
            QVERIFY2(hasAction(actions, QString::fromLatin1(id)), id);
        }
        QVERIFY(!hasAction(actions, QStringLiteral("pane-close")));
        QVERIFY(!hasAction(actions, QStringLiteral("pane-focus-next")));
        QVERIFY(!hasAction(actions, QStringLiteral("pane-focus-prev")));

        const QString second =
            m_controller->workspaces()->createWorkspace(QStringLiteral("Ops"));
        QVERIFY(!second.isEmpty());
        QTest::qWait(120);
        actions = switcher->property("commandActions");
        QVERIFY(hasAction(actions,
                          QStringLiteral("switch-workspace-") + second));

        openTwoPanes();
        actions = switcher->property("commandActions");
        QVERIFY(hasAction(actions, QStringLiteral("pane-close")));
        QVERIFY(hasAction(actions, QStringLiteral("pane-focus-next")));
        QVERIFY(hasAction(actions, QStringLiteral("pane-focus-prev")));
    }

private:
    QTemporaryDir m_configHome;
};

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);
    WorkspacePanesQmlTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "WorkspacePanesQmlTest.moc"
