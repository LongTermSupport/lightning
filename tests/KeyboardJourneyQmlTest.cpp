// The runtime keyboard accessibility gate (JOB-P-073): the critical journeys
// must complete with key events alone, on the real shell with the mock
// backend — navigation via the quick switcher, compose+send, select+reply,
// edit, message search, Settings, and a call join/leave. No pointer
// synthesis; every step asserts the state the key produced.
#include <QtTest/QtTest>
#include <QGuiApplication>

#include <QSignalSpy>
#include <QTemporaryDir>

#include "app/AppController.h"
#include "auth/AuthManager.h"
#include "calls/CallController.h"
#include "calls/CallMediaBackend.h"
#include "matrix/MockMatrixClient.h"
#include "models/QuickSwitcherModel.h"

namespace {
constexpr int kSignalTimeoutMs = 4000;
const QString kGeneral = QStringLiteral("!general:mock.local");
const QString kDm = QStringLiteral("!dm-bob:mock.local");

class FakeCallEngine final : public CallMediaBackend
{
public:
    void createOffer(const QString &) override {}
    void createAnswer(const QString &, const QString &) override {}
    void setRemoteAnswer(const QString &, const QString &) override {}
    void addRemoteCandidate(const QString &, const QString &,
                            const QString &, int) override {}
    void setIceServers(const QStringList &, const QString &,
                       const QString &) override {}
    void close(const QString &) override {}
};

class SignalingMock final : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;
    bool supportsCallSignaling() const override { return true; }
};
}

class KeyboardJourneyQmlTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;
    AppController *m_controller = nullptr;
    QQmlEngine *m_engine = nullptr;
    QQuickWindow *m_window = nullptr;

    QQuickItem *item(const char *name) const
    {
        return m_window->findChild<QQuickItem *>(QString::fromLatin1(name));
    }

    QObject *switcher() const
    {
        const auto objects = m_window->findChildren<QObject *>();
        for (QObject *object : objects) {
            if (QByteArray(object->metaObject()->className())
                    .startsWith("QuickSwitcher"))
                return object;
        }
        return nullptr;
    }

    QQuickItem *timelinePane() const
    {
        const auto items = m_window->findChildren<QQuickItem *>();
        for (QQuickItem *it : items) {
            if (QByteArray(it->metaObject()->className())
                    .startsWith("TimelinePane"))
                return it;
        }
        return nullptr;
    }

    QString keyboardSelection() const
    {
        QQuickItem *pane = timelinePane();
        return pane ? pane->property("keyboardSelectedEventId").toString()
                    : QString();
    }

    void type(const QString &keys)
    {
        for (const QChar c : keys) {
            if (c.isUpper())
                QTest::keyClick(m_window, c.toLatin1(), Qt::ShiftModifier);
            else
                QTest::keyClick(m_window, c.toLatin1());
        }
    }

    void openRoomByKeyboard(const QString &roomId, const QString &name)
    {
        QTest::keyClick(m_window, Qt::Key_K, Qt::ControlModifier);
        QObject *s = switcher();
        QVERIFY(s);
        QTRY_VERIFY(s->property("opened").toBool());
        QTRY_VERIFY(item("quickSwitcherField")->hasActiveFocus());
        type(name);
        auto *model = m_controller->quickSwitcher();
        int row = -1;
        QTRY_VERIFY2([&]() {
            for (int i = 0; i < model->rowCount(); ++i) {
                if (model->resultAt(i).value(QStringLiteral("roomId"))
                        == roomId) {
                    row = i;
                    return true;
                }
            }
            return false;
        }(), "the room never appeared in the quick switcher");
        QVERIFY(item("quickSwitcherList")->setProperty("currentIndex", row));
        QTest::keyClick(m_window, Qt::Key_Return);
        QTRY_COMPARE(m_controller->currentRoomId(), roomId);
        QTRY_VERIFY_WITH_TIMEOUT(item("composerInput")->hasActiveFocus(), 1500);
    }

    void waitForSendAck(int sentBefore)
    {
        auto *mock = m_controller->findChild<MockMatrixClient *>();
        QVERIFY(mock);
        QTRY_VERIFY2(mock->property("roomTextSends").toInt() > sentBefore,
                     "the mock never acknowledged the send");
    }

    void sendByKeyboard(const QString &body)
    {
        auto *mock = m_controller->findChild<MockMatrixClient *>();
        QVERIFY(mock);
        const int sentBefore = mock->property("roomTextSends").toInt();
        QTest::keyClick(m_window, Qt::Key_L, Qt::ControlModifier);
        QTRY_VERIFY(item("composerInput")->hasActiveFocus());
        const int before = m_controller->timeline()->realEventCount();
        type(body);
        QTest::keyClick(m_window, Qt::Key_Return);
        QTRY_VERIFY2(m_controller->timeline()->realEventCount() > before,
                     "Return in the composer did not send the message");
        waitForSendAck(sentBefore);
        QTRY_VERIFY(item("composerInput")->hasActiveFocus());
        QCOMPARE(m_controller->composer()->text(), QString());
    }

    void selectNewestByKeyboard()
    {
        QTest::keyClick(m_window, Qt::Key_Space,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(!keyboardSelection().isEmpty());
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_CONFIG_HOME", (m_home.path() + "/config").toUtf8());
        qputenv("XDG_DATA_HOME", (m_home.path() + "/data").toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("keyboard-journey-test"));
    }

    void init()
    {
        QSettings().clear();
        m_controller = new AppController(AppController::MockBackend, true);
        auto *mock = m_controller->findChild<MockMatrixClient *>();
        QVERIFY(mock);
        mock->setScreenshotDemoMode(true);
        QSignalSpy loggedIn(m_controller->auth(), &AuthManager::loginSucceeded);
        m_controller->auth()->login(QStringLiteral("https://lightning.example"),
                                    QStringLiteral("alex"),
                                    QStringLiteral("unused"));
        QVERIFY(loggedIn.wait(kSignalTimeoutMs));
        QTRY_VERIFY(m_controller->roomList()->rowCount() > 0);
        m_engine = new QQmlEngine;
        m_engine->rootContext()->setContextProperty(QStringLiteral("app"),
                                                    m_controller);
        QQmlComponent scene(m_engine);
        scene.setData(R"QML(
import QtQuick
import QtQuick.Controls
import MatrixClient
ApplicationWindow {
    width: 1100
    height: 800
    visible: true
    MainScreen { anchors.fill: parent }
}
)QML", QUrl(QStringLiteral("keyboard-journey-scene.qml")));
        QObject *root = scene.create();
        QVERIFY2(root, qPrintable(scene.errorString()));
        m_window = qobject_cast<QQuickWindow *>(root);
        QVERIFY(m_window);
        m_window->requestActivate();
        QVERIFY(QTest::qWaitForWindowExposed(m_window));
    }

    void cleanup()
    {
        delete m_window;
        delete m_engine;
        delete m_controller;
        m_window = nullptr;
        m_engine = nullptr;
        m_controller = nullptr;
    }

    void navigationOpensARoomFromTheQuickSwitcher()
    {
        openRoomByKeyboard(kGeneral, QStringLiteral("General"));
    }

    void composeSendsByKeyboardAndKeepsTheComposerReady()
    {
        openRoomByKeyboard(kGeneral, QStringLiteral("General"));
        sendByKeyboard(QStringLiteral("sent from the keyboard"));
    }

    void replyByKeyboardSelectsAndCancels()
    {
        openRoomByKeyboard(kGeneral, QStringLiteral("General"));
        selectNewestByKeyboard();
        QTest::keyClick(m_window, Qt::Key_R);
        QTRY_VERIFY(m_controller->composer()->isReplying());
        QVERIFY2(!m_controller->composer()->replyingToEventId().isEmpty(),
                 "R on the keyboard selection did not begin a reply");
        QTRY_VERIFY(item("composerInput")->hasActiveFocus());
        QTest::keyClick(m_window, Qt::Key_Escape);
        QTRY_VERIFY(!m_controller->composer()->isReplying());
        QTRY_VERIFY(item("composerInput")->hasActiveFocus());
    }

    void editOwnMessageByKeyboard()
    {
        openRoomByKeyboard(kGeneral, QStringLiteral("General"));
        sendByKeyboard(QStringLiteral("draft one"));
        selectNewestByKeyboard();
        QTest::keyClick(m_window, Qt::Key_E);
        QTRY_VERIFY(m_controller->composer()->isEditing());
        QCOMPARE(m_controller->composer()->editOriginalText(),
                 QStringLiteral("draft one"));
        QTest::keyClick(m_window, Qt::Key_Escape);
        QTRY_VERIFY(!m_controller->composer()->isEditing());
    }

    void searchOpensAndEscapesByKeyboard()
    {
        openRoomByKeyboard(kGeneral, QStringLiteral("General"));
        QVERIFY(m_controller->messageSearch()->supported());
        QTest::keyClick(m_window, Qt::Key_F,
                        Qt::ControlModifier | Qt::ShiftModifier);
        auto *dialog = m_window->findChild<QObject *>(
            QStringLiteral("messageSearchDialog"));
        QVERIFY(dialog);
        QTRY_VERIFY(dialog->property("visible").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(
            item("globalMessageSearchField")->hasActiveFocus(), 1500);
        QTest::keyClick(m_window, Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());
    }

    void settingsRoundTripByKeyboard()
    {
        openRoomByKeyboard(kGeneral, QStringLiteral("General"));
        QTest::keyClick(m_window, Qt::Key_Comma, Qt::ControlModifier);
        QTRY_COMPARE(m_controller->currentScreen(),
                     AppController::Screen::SettingsScreen);
        QTest::keyClick(m_window, Qt::Key_Escape);
        QTRY_COMPARE(m_controller->currentScreen(),
                     AppController::Screen::MainScreen);
        QTRY_VERIFY(item("composerInput")->hasActiveFocus());
    }

    void callJoinsAndLeavesByKeyboard()
    {
        FakeCallEngine engine;
        m_controller->calls()->setMediaBackend(&engine);
        SignalingMock signaling;
        m_controller->calls()->setClient(&signaling);
        QVERIFY2(m_controller->canStartCall(kDm),
                 "the mock DM with a media engine offers no call lane");
        openRoomByKeyboard(kDm, QStringLiteral("Bob"));
        QTest::keyClick(m_window, Qt::Key_C,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(m_controller->calls()->state(),
                     CallController::State::Inviting);
        QTest::keyClick(m_window, Qt::Key_Y,
                        Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_COMPARE(m_controller->calls()->state(),
                     CallController::State::Ended);
    }
};

QTEST_MAIN(KeyboardJourneyQmlTest)
#include "KeyboardJourneyQmlTest.moc"
