// Room tab strip: keyboard activation, focus survival across model
// replacement, accessible tab semantics and visibility gating. The real
// RoomTabBar against the mock backend, driven with real key events.

#include <QtTest/QtTest>

#include <QAccessible>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <memory>

#include "app/AppController.h"
#include "app/RoomTabsController.h"
#include "auth/AuthManager.h"
#include "matrix/MockMatrixClient.h"

namespace {

const char *kScene = R"QML(
import QtQuick
import MatrixClient

Window {
    width: 900
    height: 120
    visible: true
    property alias bar: tabBar
    RoomTabBar {
        id: tabBar
        width: 900
        height: 36
    }
}
)QML";

const QString kRoom = QStringLiteral("!general:mock.local");
const QString kDevs = QStringLiteral("!devs:mock.local");

} // namespace

class RoomTabBarQmlTest : public QObject
{
    Q_OBJECT

    std::unique_ptr<AppController> m_controller;
    std::unique_ptr<QQmlApplicationEngine> m_engine;
    std::unique_ptr<QObject> m_windowObject;
    QQuickWindow *m_quick = nullptr;
    QQuickItem *m_bar = nullptr;
    MockMatrixClient *m_mock = nullptr;
    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;

    RoomTabsController *tabs() const { return m_controller->roomTabs(); }

    static QQuickItem *findItem(QQuickItem *root, const QString &name)
    {
        if (!root)
            return nullptr;
        if (root->objectName() == name)
            return root;
        for (QQuickItem *child : root->childItems()) {
            if (QQuickItem *hit = findItem(child, name))
                return hit;
        }
        return nullptr;
    }

    QQuickItem *tab(int index) const
    {
        return findItem(m_quick->contentItem(),
                        QStringLiteral("roomTab_%1").arg(index));
    }

    bool focusTab(int index)
    {
        QQuickItem *item = tab(index);
        if (!item)
            return false;
        item->forceActiveFocus();
        return QTest::qWaitFor([item] { return item->hasActiveFocus(); }, 2000);
    }

    static void settle()
    {
        for (int i = 0; i < 8; ++i)
            QCoreApplication::processEvents();
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        QVERIFY(m_dataHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("room-tab-bar-qml-test"));

        m_controller = std::make_unique<AppController>(AppController::MockBackend);
        QSignalSpy spy(m_controller->auth(), &AuthManager::loginSucceeded);
        m_controller->auth()->login(QStringLiteral("https://mock.local"),
                                    QStringLiteral("alice"),
                                    QStringLiteral("unused"));
        QVERIFY(spy.wait(3000));
        m_mock = m_controller->findChild<MockMatrixClient *>();
        QVERIFY(m_mock);
        QTRY_COMPARE_WITH_TIMEOUT(int(m_controller->currentScreen()), 1, 3000);

        m_engine = std::make_unique<QQmlApplicationEngine>();
        m_engine->rootContext()->setContextProperty("app", m_controller.get());
        QQmlComponent component(m_engine.get());
        component.setData(QByteArray(kScene), QUrl(QStringLiteral("roomtabbar.qml")));
        QVERIFY2(component.errors().isEmpty(), qPrintable(component.errorString()));
        m_windowObject.reset(component.create());
        QVERIFY(m_windowObject);
        m_quick = qobject_cast<QQuickWindow *>(m_windowObject.get());
        QVERIFY(m_quick);
        m_bar = m_windowObject->property("bar").value<QQuickItem *>();
        QVERIFY(m_bar);
        m_quick->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(m_quick));
    }

    void init()
    {
        m_controller->settings()->setRoomTabsEnabled(false);
        m_controller->settings()->setRoomTabsEnabled(true);
        m_controller->openRoom(kRoom);
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kRoom, 5000);
        QVERIFY(m_controller->openRoomInNewTab(kDevs));
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kDevs, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(tabs()->count(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tab(0) && tab(1), 5000);
        settle();
    }

    void cleanupTestCase()
    {
        m_windowObject.reset();
        m_engine.reset();
    }

    void arrowKeysMoveActivationAndKeepFocus()
    {
        QVERIFY(focusTab(0));
        // Background-tab activation by Return after focusing without arrows.
        QTest::keyClick(m_quick, Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kDevs, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tab(1) && tab(1)->hasActiveFocus(), 5000);
        QCOMPARE(tabs()->activeIndex(), 1);

        QTest::keyClick(m_quick, Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kRoom, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tab(0) && tab(0)->hasActiveFocus(), 5000);
        QCOMPARE(tabs()->activeIndex(), 0);
    }

    void returnAndSpaceActivateTheFocusedTab()
    {
        QVERIFY(focusTab(0));
        QCOMPARE(tabs()->activeIndex(), 1);
        QTest::keyClick(m_quick, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kRoom, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tab(0) && tab(0)->hasActiveFocus(), 5000);

        QVERIFY(focusTab(1));
        QTest::keyClick(m_quick, Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kDevs, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tab(1) && tab(1)->hasActiveFocus(), 5000);
    }

    void deleteClosesTheFocusedTab()
    {
        QVERIFY(focusTab(1));
        QTest::keyClick(m_quick, Qt::Key_Delete);
        QTRY_COMPARE_WITH_TIMEOUT(tabs()->count(), 1, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(m_controller->currentRoomId(), kRoom, 5000);
    }

    void tabsExposePageTabSemantics()
    {
        QQuickItem *active = tab(1);
        QQuickItem *idle = tab(0);
        QVERIFY(active && idle);
        QAccessibleInterface *activeIface = QAccessible::queryAccessibleInterface(active);
        QAccessibleInterface *idleIface = QAccessible::queryAccessibleInterface(idle);
        QVERIFY(activeIface && idleIface);
        QCOMPARE(int(activeIface->role()), int(QAccessible::Role::PageTab));
        QCOMPARE(int(idleIface->role()), int(QAccessible::Role::PageTab));
        QVERIFY(activeIface->state().selected);
        QVERIFY(!idleIface->state().selected);
        const QString name = activeIface->text(QAccessible::Name);
        QVERIFY2(!name.isEmpty(), "the active tab has no accessible name");
        QVERIFY(findItem(m_quick->contentItem(),
                         QStringLiteral("roomTabAvatar_1")));
    }

    void stripIsHiddenWhileTabsAreOff()
    {
        QTRY_VERIFY(m_bar->isVisible());
        m_controller->settings()->setRoomTabsEnabled(false);
        QTRY_VERIFY_WITH_TIMEOUT(!m_bar->isVisible(), 5000);
    }

    void summaryRefreshEmitsOnlyWhenASummaryChanged()
    {
        QSignalSpy changed(tabs(), &RoomTabsController::tabsChanged);
        QVERIFY(changed.isValid());
        settle();
        changed.clear();
        tabs()->refreshSummaries();
        settle();
        QCOMPARE(changed.count(), 0);

        m_mock->setRoomNameForTest(kDevs, QStringLiteral("Renamed Devs"));
        QTRY_VERIFY_WITH_TIMEOUT(changed.count() >= 1, 5000);
    }

    void focusSurvivesARenameRefresh()
    {
        QVERIFY(focusTab(1));
        QQuickItem *before = tab(1);
        QVERIFY(before);
        m_mock->setRoomNameForTest(kDevs, QStringLiteral("Renamed Devs Again"));
        QTRY_VERIFY_WITH_TIMEOUT(
            tab(1) && tab(1) != before && tab(1)->hasActiveFocus(), 5000);
        QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(tab(1));
        QVERIFY(iface);
        QVERIFY2(iface->text(QAccessible::Name).contains(QStringLiteral("Renamed Devs Again")),
                 qPrintable(iface->text(QAccessible::Name)));
    }
};

QTEST_MAIN(RoomTabBarQmlTest)
#include "RoomTabBarQmlTest.moc"
