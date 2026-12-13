#include <QtTest/QtTest>

#include <memory>

#include <QAccessible>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QQmlProperty>
#include <QQmlApplicationEngine>
#include <QQmlExpression>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>

#include "app/AppController.h"
#include "app/DocumentVersionsModel.h"
#include "auth/AuthManager.h"
#include "matrix/MockMatrixClient.h"
#include "models/RoomListModel.h"

namespace {

const char *kFakeControllerQml = R"QML(
import QtQuick
QtObject {
    property string status: "shared"
    property string error: ""
    property bool canEdit: true
    property string text: ""
    property int selectionStart: 0
    property int selectionEnd: 0
    property var heads: []
    property var versions: []
    property int pendingLocalEdits: 0
    property int pendingBatches: 0
    property string accountId: "@me:example.org"
    property string roomId: "!room:example.org"
    property string documentId: "$root:example.org"
    property string docUuid: "0123456789abcdef0123456789abcdef"
    property int viewGeneration: 1
    property int localEditCalls: 0
    property int lastSpanStart: -1
    property int lastSpanDelete: -1
    property string lastSpanInsert: ""
    property int flushCalls: 0
    property int closeCalls: 0
    property bool hasRestorePreview: false
    property string restoreVersionId: ""
    property string restoreVersionLabel: ""
    property string restoreCurrentText: ""
    property string restoreVersionText: ""
    property var restoreExpectedHeads: []
    property bool restoreStale: false
    property string restoreError: ""
    property var versionTexts: ({})
    property string lastCheckpoint: ""
    signal changed()
    signal restoreChanged()
    function prepareRestore(id) {
        if (!canEdit) {
            restoreError = "unavailable"
            restoreChanged()
            return false
        }
        if (versionTexts[id] === undefined) {
            restoreError = "unknown_version"
            restoreChanged()
            return false
        }
        hasRestorePreview = true
        restoreVersionId = id
        restoreCurrentText = text
        restoreVersionText = versionTexts[id]
        restoreExpectedHeads = heads.slice()
        restoreStale = false
        restoreError = ""
        restoreChanged()
        return true
    }
    function remoteEdit(newText, newHeads) {
        text = newText
        heads = newHeads
        if (hasRestorePreview && String(newHeads) !== String(restoreExpectedHeads)) {
            restoreStale = true
            restoreCurrentText = newText
        }
        textChanged()
        changed()
        restoreChanged()
    }
    function confirmRestore(label) {
        lastCheckpoint = label || ""
        if (!hasRestorePreview) {
            restoreError = "no_preview"
            restoreChanged()
            return false
        }
        if (String(heads) !== String(restoreExpectedHeads)) {
            restoreExpectedHeads = heads.slice()
            restoreCurrentText = text
            restoreStale = true
            restoreError = "stale_heads"
            restoreChanged()
            return false
        }
        var target = restoreVersionText
        hasRestorePreview = false
        restoreVersionId = ""
        restoreCurrentText = ""
        restoreVersionText = ""
        restoreExpectedHeads = []
        restoreStale = false
        restoreError = ""
        restoreChanged()
        if (target !== text)
            applyLocalEdit(0, text.length, target)
        return true
    }
    function cancelRestore() {
        hasRestorePreview = false
        restoreVersionId = ""
        restoreCurrentText = ""
        restoreVersionText = ""
        restoreExpectedHeads = []
        restoreStale = false
        restoreError = ""
        restoreChanged()
    }
    function applyLocalEdit(s, d, i) {
        localEditCalls++
        lastSpanStart = s
        lastSpanDelete = d
        lastSpanInsert = i
        if (!canEdit)
            return false
        text = text.substring(0, s) + i + text.substring(s + d)
        selectionStart = s + i.length
        selectionEnd = selectionStart
        pendingLocalEdits++
        textChanged()
        changed()
        return true
    }
    property bool failFlush: false
    property int setSelectionCalls: 0
    function flush() {
        flushCalls++
        if (failFlush) {
            status = "failed"
            error = "queue_write_failed"
            changed()
            return
        }
        pendingLocalEdits = 0
        if (status === "failed") {
            status = "saved_locally"
            error = ""
        }
        changed()
    }
    function setSelection(s, e) {
        setSelectionCalls++
        var start = Math.max(0, Math.min(s, text.length))
        var end = Math.max(0, Math.min(e, text.length))
        if (start > end) {
            var t = start
            start = end
            end = t
        }
        if (start === selectionStart && end === selectionEnd)
            return
        selectionStart = start
        selectionEnd = end
        textChanged()
    }
    function remotePatchSelection(newText, s, e) {
        text = newText
        selectionStart = s
        selectionEnd = e
        status = "shared"
        canEdit = true
        textChanged()
        changed()
    }
    function close() {
        closeCalls++
        text = ""
        selectionStart = 0
        selectionEnd = 0
        pendingLocalEdits = 0
        pendingBatches = 0
        status = "unavailable"
        error = ""
        textChanged()
        changed()
    }
    function remotePatch(newText) {
        text = newText
        selectionStart = newText.length
        selectionEnd = newText.length
        status = "shared"
        canEdit = true
        textChanged()
        changed()
    }
    function retarget(newText) {
        accountId = "@second:example.org"
        roomId = "!second:example.org"
        documentId = "$second:example.org"
        docUuid = "fedcba9876543210fedcba9876543210"
        viewGeneration = 2
        text = newText
        selectionStart = newText.length
        selectionEnd = newText.length
        status = "saving"
        canEdit = true
        textChanged()
        changed()
    }
    function retargetSameRoom(newText) {
        documentId = "$second:example.org"
        docUuid = "fedcba9876543210fedcba9876543210"
        viewGeneration = 2
        text = newText
        selectionStart = newText.length
        selectionEnd = newText.length
        status = "saving"
        canEdit = true
        textChanged()
        changed()
    }
}
)QML";

const char *kFakeAppQml = R"QML(
import QtQuick
QtObject {
    property var document: null
    property var localization: null
    property string connectionStatus: "Connected"
}
)QML";

const char *kEditorWindowQml = R"QML(
import QtQuick
import QtQuick.Controls
import MatrixClient
ApplicationWindow {
    width: 900
    height: 700
    visible: true
    DocumentEditor { id: editor }
    property alias editor: editor
}
)QML";

const char *kSheetWindowQml = R"QML(
import QtQuick
import QtQuick.Controls
import MatrixClient
ApplicationWindow {
    width: 700
    height: 600
    visible: true
    DocumentsSheet { id: sheet }
    property alias sheet: sheet
}
)QML";

QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem *child : root->childItems()) {
        if (auto *found = findItem(child, name))
            return found;
    }
    return nullptr;
}

QList<QQuickItem *> findItems(QQuickItem *root, const QString &name)
{
    QList<QQuickItem *> out;
    if (!root)
        return out;
    if (root->objectName() == name)
        out.append(root);
    for (QQuickItem *child : root->childItems())
        out.append(findItems(child, name));
    return out;
}

bool sendInputMethod(QQuickItem *target, const QString &preedit,
                     const QString &commit)
{
    QList<QInputMethodEvent::Attribute> attributes;
    if (!preedit.isEmpty())
        attributes.append(QInputMethodEvent::Attribute(
            QInputMethodEvent::Cursor, preedit.length(), 1, QVariant()));
    QInputMethodEvent event(preedit, attributes);
    if (!commit.isEmpty())
        event.setCommitString(commit);
    QObject *focus = QGuiApplication::focusObject();
    if (focus != target)
        return false;
    QGuiApplication::sendEvent(focus, &event);
    return true;
}

QRectF sceneRect(QQuickItem *item)
{
    return QRectF(item->mapToScene(QPointF(0, 0)),
                  item->mapToScene(QPointF(item->width(), item->height())));
}

QStringList realWarnings(const QStringList &warnings)
{
    QStringList out;
    for (const QString &w : warnings) {
        if (w.contains(QLatin1String("QQuickImage: Host mock.local"))
            && w.contains(QLatin1String("not found"))) {
            continue;
        }
        out << w;
    }
    return out;
}

} // namespace

class DocumentEditorQmlTest : public QObject
{
    Q_OBJECT

private:
    struct Fixture {
        std::unique_ptr<QQmlApplicationEngine> engine;
        std::unique_ptr<QObject> appOwner;
        QObject *app = nullptr;
        QObject *controller = nullptr;
        std::unique_ptr<QObject> windowOwner;
        QQuickWindow *window = nullptr;
        QStringList warnings;

        ~Fixture()
        {
            windowOwner.reset();
            engine.reset();
            appOwner.reset();
        }

        bool create()
        {
            engine = std::make_unique<QQmlApplicationEngine>();
            connect(engine.get(), &QQmlEngine::warnings, engine.get(),
                    [this](const QList<QQmlError> &errors) {
                        for (const auto &e : errors)
                            warnings << e.toString();
                    });
            QQmlComponent controllerComponent(engine.get());
            controllerComponent.setData(QByteArray(kFakeControllerQml), QUrl());
            controller = controllerComponent.create();
            if (!controller) {
                qWarning() << controllerComponent.errorString();
                return false;
            }
            controller->setParent(engine.get());
            QQmlComponent appComponent(engine.get());
            appComponent.setData(QByteArray(kFakeAppQml), QUrl());
            appOwner.reset(appComponent.create());
            app = appOwner.get();
            if (!app) {
                qWarning() << appComponent.errorString();
                return false;
            }
            app->setProperty("document",
                             QVariant::fromValue<QObject *>(controller));
            engine->rootContext()->setContextProperty("app", app);
            settle();
            return true;
        }

        void setController(const char *status, const char *error, bool canEdit,
                           const QString &text = QString(),
                           const QString &accountId = QStringLiteral("@me:example.org"),
                           const QString &roomId = QStringLiteral("!room:example.org"),
                           const QString &documentId = QStringLiteral("$root:example.org"),
                           int viewGeneration = 1,
                           const QString &docUuid = QStringLiteral("0123456789abcdef0123456789abcdef"))
        {
            controller->setProperty("status", QString::fromLatin1(status));
            controller->setProperty("error", QString::fromLatin1(error));
            controller->setProperty("canEdit", canEdit);
            controller->setProperty("text", text);
            controller->setProperty("selectionStart", int(text.size()));
            controller->setProperty("selectionEnd", int(text.size()));
            controller->setProperty("accountId", accountId);
            controller->setProperty("roomId", roomId);
            controller->setProperty("documentId", documentId);
            controller->setProperty("viewGeneration", viewGeneration);
            controller->setProperty("docUuid", docUuid);
            QMetaObject::invokeMethod(controller, "textChanged");
            QMetaObject::invokeMethod(controller, "changed");
            settle();
        }

        bool open(const char *qml)
        {
            QQmlComponent component(engine.get());
            component.setData(QByteArray(qml), QUrl());
            if (!component.errors().isEmpty()) {
                qWarning() << component.errorString();
                return false;
            }
            windowOwner.reset(component.create());
            window = qobject_cast<QQuickWindow *>(windowOwner.get());
            if (!window)
                return false;
            settle();
            return true;
        }

        QObject *editor() const
        {
            return window ? window->property("editor").value<QObject *>() : nullptr;
        }

        QObject *sheet() const
        {
            return window ? window->property("sheet").value<QObject *>() : nullptr;
        }

        QQuickItem *item(const QString &name) const
        {
            if (!window)
                return nullptr;
            if (auto *found = window->findChild<QQuickItem *>(name))
                return found;
            return findItem(window->contentItem(), name);
        }

        static void settle()
        {
            for (int i = 0; i < 8; ++i) {
                QCoreApplication::processEvents();
                QTest::qWait(20);
            }
        }
    };

    static bool clickItem(QQuickItem *item)
    {
        return item && QMetaObject::invokeMethod(item, "clicked");
    }

private Q_SLOTS:
    void absentHelperRendersUnavailableReadOnly()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("unavailable", "unsupported", false);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(f.editor());
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();

        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        auto *detail = f.item(QStringLiteral("documentDetailLabel"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        auto *versions = f.item(QStringLiteral("documentVersionsButton"));
        auto *closeButton = f.item(QStringLiteral("documentCloseButton"));
        QVERIFY(status && detail && area && versions && closeButton);
        QCOMPARE(status->property("text").toString(),
                 QStringLiteral("Unavailable"));
        QTRY_VERIFY(detail->property("text").toString()
                    == QStringLiteral("Documents are not available in this build."));
        QVERIFY(detail->isVisible());
        QVERIFY(area->property("readOnly").toBool());
        QCOMPARE(area->property("textFormat").toInt(), int(Qt::PlainText));
        QCOMPARE(f.editor()->property("undoBlocked").toBool(), true);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void statusLabelsDistinguishQueueStates()
    {
        Fixture f;
        QVERIFY(f.create());
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        QVERIFY(status);
        auto *detail = f.item(QStringLiteral("documentDetailLabel"));
        QVERIFY(detail);

        f.setController("saving", "", true, QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Saving…"));

        f.setController("saved_locally", "", true, QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Saved on this device"));

        f.app->setProperty("connectionStatus",
                           QStringLiteral("Offline — retrying"));
        Fixture::settle();
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Offline"));

        f.app->setProperty("connectionStatus", QStringLiteral("Connected"));
        f.setController("shared", "", true, QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Shared"));

        f.setController("failed", "change_too_large", true,
                        QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Incomplete"));

        f.setController("blocked", "forbidden", false,
                        QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Read-only"));
        QTRY_COMPARE(detail->property("text").toString(),
                     QStringLiteral("You do not have permission to edit this document, so it is read-only."));

        f.setController("blocked", "left", false,
                        QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Read-only"));
        QTRY_COMPARE(detail->property("text").toString(),
                     QStringLiteral("You are no longer a member of this room, so this document is read-only."));

        f.setController("blocked", "kicked", false,
                        QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Read-only"));
        QTRY_COMPARE(detail->property("text").toString(),
                     QStringLiteral("You are no longer a member of this room, so this document is read-only."));

        f.setController("blocked", "not_joined", false,
                        QStringLiteral("draft"));
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Read-only"));
        QTRY_COMPARE(detail->property("text").toString(),
                     QStringLiteral("You are no longer a member of this room, so this document is read-only."));

        f.setController("loading", "", false);
        QTRY_COMPARE(status->property("text").toString(),
                     QStringLiteral("Loading…"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void remotePatchNeverEchoesAndTypingSendsOnlySpan()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("loading", "", false);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);

        QVERIFY(QMetaObject::invokeMethod(f.controller, "remotePatch",
                                          Q_ARG(QVariant, QStringLiteral("hello"))));
        Fixture::settle();
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(QMetaObject::invokeMethod(f.controller, "remotePatch",
                                          Q_ARG(QVariant, QStringLiteral("hello world"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello world"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(area->setProperty("text", QStringLiteral("hello world!")));
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("lastSpanStart").toInt(), 11);
        QCOMPARE(f.controller->property("lastSpanDelete").toInt(), 0);
        QCOMPARE(f.controller->property("lastSpanInsert").toString(),
                 QStringLiteral("!"));
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("hello world!"));
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello world!"));

        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        QVERIFY(status);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void undoKeyCannotSendStaleReplacement()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        area->forceActiveFocus();
        f.window->requestActivate();
        Fixture::settle();

        QVERIFY(area->setProperty("text", QStringLiteral("abc")));
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("abc"));

        QTest::keyClick(f.window, Qt::Key_Z, Qt::ControlModifier);
        Fixture::settle();
        QCOMPARE(area->property("text").toString(), QStringLiteral("abc"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("abc"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void unsavedCloseNeedsExplicitChoice()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("saving", "", true, QStringLiteral("draft"));
        f.controller->setProperty("pendingLocalEdits", 1);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();

        auto *confirm = f.item(QStringLiteral("documentCloseConfirm"));
        auto *keep = f.item(QStringLiteral("documentKeepEditingButton"));
        auto *discard = f.item(QStringLiteral("documentDiscardButton"));
        auto *saveClose = f.item(QStringLiteral("documentSaveCloseButton"));
        QVERIFY(confirm && keep && discard && saveClose);
        QVERIFY(!confirm->isVisible());

        QVERIFY(clickItem(f.item(QStringLiteral("documentCloseButton"))));
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QTRY_VERIFY(confirm->isVisible());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);

        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_VERIFY2(keep->hasActiveFocus(),
                     "the close confirm did not focus Keep editing");
        QTest::keyClick(f.window, Qt::Key_Space);
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QVERIFY(!confirm->isVisible());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);
        QTRY_VERIFY2(area->hasActiveFocus(),
                     "Keep editing did not return focus to the text area");

        QVERIFY(clickItem(f.item(QStringLiteral("documentCloseButton"))));
        Fixture::settle();
        QTRY_VERIFY(confirm->isVisible());
        QVERIFY(clickItem(keep));
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QVERIFY(!confirm->isVisible());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);

        QVERIFY(clickItem(f.item(QStringLiteral("documentCloseButton"))));
        Fixture::settle();
        QTRY_VERIFY(confirm->isVisible());
        QVERIFY(clickItem(discard));
        Fixture::settle();
        QTRY_VERIFY(!f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 1);

        f.setController("shared", "", true, QStringLiteral("clean"));
        f.controller->setProperty("pendingLocalEdits", 0);
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        QVERIFY(clickItem(f.item(QStringLiteral("documentCloseButton"))));
        Fixture::settle();
        QTRY_VERIFY(!f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 2);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void saveAndCloseFlushFailureKeepsEditorOpen()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("saving", "", true, QStringLiteral("draft"));
        f.controller->setProperty("pendingLocalEdits", 1);
        f.controller->setProperty("failFlush", true);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();

        QVERIFY(clickItem(f.item(QStringLiteral("documentCloseButton"))));
        Fixture::settle();
        auto *confirm = f.item(QStringLiteral("documentCloseConfirm"));
        QVERIFY(confirm);
        QTRY_VERIFY(confirm->isVisible());

        QVERIFY(clickItem(
            f.item(QStringLiteral("documentSaveCloseButton"))));
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QVERIFY(confirm->isVisible());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);
        QCOMPARE(f.controller->property("flushCalls").toInt(), 1);
        QCOMPARE(f.controller->property("pendingLocalEdits").toInt(), 1);

        f.controller->setProperty("failFlush", false);
        QVERIFY(clickItem(
            f.item(QStringLiteral("documentSaveCloseButton"))));
        Fixture::settle();
        QTRY_VERIFY(!f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("flushCalls").toInt(), 2);
        QCOMPARE(f.controller->property("closeCalls").toInt(), 1);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void saveAndCloseFlushesOnceAndCloses()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("saving", "", true, QStringLiteral("draft"));
        f.controller->setProperty("pendingLocalEdits", 1);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();

        QVERIFY(clickItem(f.item(QStringLiteral("documentCloseButton"))));
        Fixture::settle();
        QTRY_VERIFY(f.item(QStringLiteral("documentCloseConfirm"))
                        ->isVisible());
        QVERIFY(clickItem(
            f.item(QStringLiteral("documentSaveCloseButton"))));
        Fixture::settle();
        QTRY_VERIFY(!f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("flushCalls").toInt(), 1);
        QCOMPARE(f.controller->property("closeCalls").toInt(), 1);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void remotePatchPreservesUserSelection()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("hello world"))));
        Fixture::settle();
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello world"));

        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 8)"));
        selectExpr.evaluate();
        QVERIFY2(!selectExpr.hasError(),
                 selectExpr.error().toString().toUtf8().constData());
        Fixture::settle();
        QCOMPARE(f.controller->property("selectionStart").toInt(), 5);
        QCOMPARE(f.controller->property("selectionEnd").toInt(), 8);
        QVERIFY(f.controller->property("setSelectionCalls").toInt() >= 1);

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatchSelection",
            Q_ARG(QVariant, QStringLiteral("say hello world")),
            Q_ARG(QVariant, 9), Q_ARG(QVariant, 12)));
        Fixture::settle();
        QTRY_COMPARE(area->property("selectionStart").toInt(), 9);
        QCOMPARE(area->property("selectionEnd").toInt(), 12);
        QCOMPARE(area->property("cursorPosition").toInt(), 12);
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("say hello world"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeCompositionRebasesOntoRemoteText()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true);
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("hello"))));
        Fixture::settle();
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello"));

        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);

        const auto sendIm = [](QQuickItem *target, const QString &preedit,
                               const QString &commit) {
            QList<QInputMethodEvent::Attribute> attributes;
            if (!preedit.isEmpty())
                attributes.append(QInputMethodEvent::Attribute(
                    QInputMethodEvent::Cursor, preedit.length(), 1,
                    QVariant()));
            QInputMethodEvent event(preedit, attributes);
            if (!commit.isEmpty())
                event.setCommitString(commit);
            QObject *focus = QGuiApplication::focusObject();
            if (focus != target)
                return false;
            QGuiApplication::sendEvent(focus, &event);
            return true;
        };

        const QString committed = QStringLiteral("e") + QChar(0x0301);
        QVERIFY(sendIm(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QCOMPARE(area->property("preeditText").toString(),
                 QStringLiteral("e"));
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> hello"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(sendIm(area, QString(), committed));
        Fixture::settle();
        const QString merged = QStringLiteral(">> hello") + committed;
        QTRY_COMPARE(f.controller->property("text").toString(), merged);
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("lastSpanStart").toInt(), 8);
        QCOMPARE(f.controller->property("lastSpanDelete").toInt(), 0);
        QCOMPARE(f.controller->property("lastSpanInsert").toString(),
                 committed);
        QTRY_COMPARE(area->property("text").toString(), merged);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsPanelListsAndSaveEmitsLabel()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("body"));
        f.controller->setProperty("heads",
                                  QVariantList{ QStringLiteral("h1") });
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));

        auto *editor = f.editor();
        const int signalIndex = editor->metaObject()->indexOfSignal(
            "saveVersionRequested(QString)");
        QVERIFY(signalIndex >= 0);
        QString captured;
        QMetaObject::connect(editor, editor->metaObject()->method(signalIndex),
                             this, [&captured](const QString &label) {
                                 captured = label;
                             });

        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();
        auto *empty = f.item(QStringLiteral("documentVersionsEmpty"));
        QVERIFY(empty && empty->isVisible());

        QVariantList versions;
        versions.append(QVariantMap{
            { QStringLiteral("label"), QStringLiteral("Before review") },
            { QStringLiteral("sender"), QStringLiteral("@me:example.org") },
        });
        QVERIFY(editor->setProperty("versions", versions));
        Fixture::settle();
        QTRY_VERIFY(!empty->isVisible());
        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                               QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *rowLabel = findItem(rows.first(),
                                  QStringLiteral("documentVersionLabel"));
        QVERIFY(rowLabel);
        QCOMPARE(rowLabel->property("text").toString(),
                 QStringLiteral("Before review"));

        auto *field = f.item(QStringLiteral("documentVersionLabelField"));
        auto *save = f.item(QStringLiteral("documentSaveVersionButton"));
        QVERIFY(field && save);
        QVERIFY(!save->property("enabled").toBool());
        QVERIFY(field->setProperty("text", QStringLiteral("Checkpoint 1")));
        Fixture::settle();
        QTRY_VERIFY(save->property("enabled").toBool());
        QVERIFY(clickItem(save));
        Fixture::settle();
        QCOMPARE(captured, QStringLiteral("Checkpoint 1"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetRestorePreviewStaleRefreshAndConfirm()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("current text"));
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));
        QVERIFY(f.controller->setProperty(
            "versionTexts",
            QVariantMap{ { QStringLiteral("$v1:example.org"),
                           QStringLiteral("old text") } }));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));

        QVariantList versions;
        versions.append(QVariantMap{
            { QStringLiteral("eventId"), QStringLiteral("$v1:example.org") },
            { QStringLiteral("label"), QStringLiteral("Old") },
            { QStringLiteral("sender"), QStringLiteral("@bob:example.org") },
        });
        QVERIFY(f.editor()->setProperty("versions", versions));
        Fixture::settle();

        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();
        auto *preview = f.item(QStringLiteral("documentRestorePreview"));
        auto *currentText = f.item(QStringLiteral("documentRestoreCurrentText"));
        auto *versionText = f.item(QStringLiteral("documentRestoreVersionText"));
        auto *staleWarning = f.item(QStringLiteral("documentRestoreStaleWarning"));
        auto *cancel = f.item(QStringLiteral("documentRestoreCancelButton"));
        auto *confirm = f.item(QStringLiteral("documentRestoreConfirmButton"));
        QVERIFY(preview && currentText && versionText && staleWarning && cancel
                && confirm);
        QVERIFY(!preview->isVisible());

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *restore = findItem(rows.first(),
                                 QStringLiteral("documentVersionRestoreButton"));
        QVERIFY(restore);
        QTRY_VERIFY(restore->property("enabled").toBool());
        QVERIFY(clickItem(restore));
        Fixture::settle();
        QTRY_VERIFY(preview->isVisible());
        QCOMPARE(currentText->property("text").toString(),
                 QStringLiteral("current text"));
        QCOMPARE(versionText->property("text").toString(),
                 QStringLiteral("old text"));
        QVERIFY(!staleWarning->isVisible());

        QVERIFY(clickItem(cancel));
        Fixture::settle();
        QTRY_VERIFY(!preview->isVisible());
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("current text"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(clickItem(restore));
        Fixture::settle();
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remoteEdit", Qt::DirectConnection,
            Q_ARG(QVariant, QStringLiteral("edited remotely")),
            Q_ARG(QVariant, QVariant(QStringList{ QStringLiteral("h2") }))));
        Fixture::settle();
        QTRY_VERIFY(staleWarning->isVisible());
        QCOMPARE(currentText->property("text").toString(),
                 QStringLiteral("edited remotely"));

        QVERIFY(clickItem(confirm));
        Fixture::settle();
        QTRY_VERIFY(preview->isVisible());
        QTRY_VERIFY(staleWarning->isVisible());
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("edited remotely"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QCOMPARE(currentText->property("text").toString(),
                 QStringLiteral("edited remotely"));

        auto *checkpointField =
            f.item(QStringLiteral("documentRestoreCheckpointField"));
        QVERIFY(checkpointField);
        QVERIFY(checkpointField->setProperty(
            "text", QStringLiteral("Restored checkpoint")));
        QVERIFY(clickItem(confirm));
        Fixture::settle();
        QCOMPARE(f.controller->property("lastCheckpoint").toString(),
                 QStringLiteral("Restored checkpoint"));
        QTRY_COMPARE(f.controller->property("text").toString(),
                     QStringLiteral("old text"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("lastSpanStart").toInt(), 0);
        QCOMPARE(f.controller->property("lastSpanDelete").toInt(), 15);
        QCOMPARE(f.controller->property("lastSpanInsert").toString(),
                 QStringLiteral("old text"));
        QTRY_VERIFY(!preview->isVisible());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetLongPreviewKeepsConfirmReachable()
    {
        Fixture f;
        QVERIFY(f.create());
        const QString longCurrent =
            QString(QStringLiteral("current line\n")).repeated(300);
        const QString longVersion =
            QString(QStringLiteral("saved line\n")).repeated(300);
        f.setController("shared", "", true, longCurrent);
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));
        QVERIFY(f.controller->setProperty(
            "versionTexts",
            QVariantMap{ { QStringLiteral("$v1:example.org"), longVersion } }));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));

        QVariantList versions;
        versions.append(QVariantMap{
            { QStringLiteral("eventId"), QStringLiteral("$v1:example.org") },
            { QStringLiteral("label"), QStringLiteral("Old") },
            { QStringLiteral("sender"), QStringLiteral("@bob:example.org") },
        });
        QVERIFY(f.editor()->setProperty("versions", versions));
        Fixture::settle();
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *restore = findItem(rows.first(),
                                 QStringLiteral("documentVersionRestoreButton"));
        QVERIFY(restore);
        QVERIFY(clickItem(restore));
        Fixture::settle();

        auto *flickable = f.item(QStringLiteral("documentVersionsFlickable"));
        auto *confirm = f.item(QStringLiteral("documentRestoreConfirmButton"));
        QVERIFY(flickable && confirm);
        QVERIFY(flickable->height() <= f.window->height());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QPointF mapped =
                    confirm->mapToItem(f.window->contentItem(), QPointF(0, 0));
                return mapped.y() >= 0 && mapped.y() < f.window->height();
            }(),
            3000);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetPrepareFailureShowsErrorOutsidePreview()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("body"));
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));

        QVariantList versions;
        versions.append(QVariantMap{
            { QStringLiteral("eventId"), QStringLiteral("$missing:example.org") },
            { QStringLiteral("label"), QStringLiteral("Gone") },
            { QStringLiteral("sender"), QStringLiteral("@bob:example.org") },
        });
        QVERIFY(f.editor()->setProperty("versions", versions));
        Fixture::settle();
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *restore = findItem(rows.first(),
                                 QStringLiteral("documentVersionRestoreButton"));
        QVERIFY(restore);
        QVERIFY(clickItem(restore));
        Fixture::settle();

        auto *error = f.item(QStringLiteral("documentRestoreError"));
        auto *preview = f.item(QStringLiteral("documentRestorePreview"));
        QVERIFY(error && preview);
        QTRY_VERIFY(error->isVisible());
        QCOMPARE(error->property("text").toString(),
                 QStringLiteral("That version is no longer available."));
        QVERIFY(!preview->isVisible());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetBindsControllerVersionsModel()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("current text"));
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));
        QVERIFY(f.controller->setProperty(
            "versionTexts",
            QVariantMap{ { QStringLiteral("$v1:example.org"),
                           QStringLiteral("old text") } }));

        QQmlComponent listComponent(f.engine.get());
        listComponent.setData(
            QByteArray("import QtQuick\n"
                       "ListModel {\n"
                       "    ListElement {\n"
                       "        eventId: \"$v1:example.org\"\n"
                       "        label: \"Old\"\n"
                       "        sender: \"@bob:example.org\"\n"
                       "    }\n"
                       "}\n"),
            QUrl());
        QVERIFY(!listComponent.isError());
        QObject *model = listComponent.create();
        QVERIFY(model);
        model->setParent(f.engine.get());
        QVERIFY(f.controller->setProperty(
            "versions", QVariant::fromValue<QObject *>(model)));

        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *rowLabel = findItem(rows.first(),
                                  QStringLiteral("documentVersionLabel"));
        auto *restore = findItem(rows.first(),
                                 QStringLiteral("documentVersionRestoreButton"));
        QVERIFY(rowLabel && restore);
        QCOMPARE(rowLabel->property("text").toString(), QStringLiteral("Old"));
        QTRY_VERIFY(restore->property("enabled").toBool());
        QVERIFY(clickItem(restore));
        Fixture::settle();
        auto *preview = f.item(QStringLiteral("documentRestorePreview"));
        QVERIFY(preview);
        QTRY_VERIFY(preview->isVisible());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetReflectsAppendedVersionRowWhileOpen()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("current text"));
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));

        QQmlComponent listComponent(f.engine.get());
        listComponent.setData(
            QByteArray("import QtQuick\n"
                       "ListModel {\n"
                       "    id: m\n"
                       "    ListElement {\n"
                       "        eventId: \"$v1:example.org\"\n"
                       "        label: \"Old\"\n"
                       "        sender: \"@bob:example.org\"\n"
                       "    }\n"
                       "    function addRow(eid, lbl, snd) {\n"
                       "        m.append({\"eventId\": eid, \"label\": lbl,"
                       " \"sender\": snd})\n"
                       "    }\n"
                       "}\n"),
            QUrl());
        QVERIFY(!listComponent.isError());
        QObject *model = listComponent.create();
        QVERIFY(model);
        model->setParent(f.engine.get());
        QVERIFY(f.controller->setProperty(
            "versions", QVariant::fromValue<QObject *>(model)));

        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);

        QVERIFY(QMetaObject::invokeMethod(
            model, "addRow", Qt::DirectConnection,
            Q_ARG(QVariant, QStringLiteral("$v2:example.org")),
            Q_ARG(QVariant, QStringLiteral("Newer")),
            Q_ARG(QVariant, QStringLiteral("@me:example.org"))));
        Fixture::settle();

        rows = findItems(f.window->contentItem(),
                         QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 2);
        auto *secondLabel = findItem(rows.at(1),
                                     QStringLiteral("documentVersionLabel"));
        QVERIFY(secondLabel);
        QCOMPARE(secondLabel->property("text").toString(),
                 QStringLiteral("Newer"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetBindsRealVersionsModelAndLiveAppend()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("current text"));
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));

        auto *model = new DocumentVersionsModel(f.engine.get());
        QVERIFY(model->addVersion(DocumentVersionEntry{
            QStringLiteral("$v1:example.org"), QStringLiteral("Old"),
            QStringLiteral("@bob:example.org"), -1, {}}));
        QVERIFY(f.controller->setProperty(
            "versions", QVariant::fromValue<QObject *>(model)));

        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *rowLabel = findItem(rows.first(),
                                  QStringLiteral("documentVersionLabel"));
        auto *restore = findItem(rows.first(),
                                 QStringLiteral("documentVersionRestoreButton"));
        QVERIFY(rowLabel && restore);
        QCOMPARE(rowLabel->property("text").toString(), QStringLiteral("Old"));
        QTRY_VERIFY(restore->property("enabled").toBool());

        QVERIFY(model->addVersion(DocumentVersionEntry{
            QStringLiteral("$v2:example.org"), QStringLiteral("Newer"),
            QStringLiteral("@me:example.org"), -1, {}}));
        Fixture::settle();

        rows = findItems(f.window->contentItem(),
                         QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 2);
        auto *secondLabel = findItem(rows.at(1),
                                     QStringLiteral("documentVersionLabel"));
        QVERIFY(secondLabel);
        QCOMPARE(secondLabel->property("text").toString(),
                 QStringLiteral("Newer"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void versionsSheetDismissalClearsPreviewAndCheckpointField()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("current text"));
        QVERIFY(f.controller->setProperty(
            "heads", QVariantList{ QStringLiteral("h1") }));
        QVERIFY(f.controller->setProperty(
            "versionTexts",
            QVariantMap{ { QStringLiteral("$v1:example.org"),
                           QStringLiteral("old text") } }));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));

        QVariantList versions;
        versions.append(QVariantMap{
            { QStringLiteral("eventId"), QStringLiteral("$v1:example.org") },
            { QStringLiteral("label"), QStringLiteral("Old") },
            { QStringLiteral("sender"), QStringLiteral("@bob:example.org") },
        });
        QVERIFY(f.editor()->setProperty("versions", versions));
        Fixture::settle();
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                                             QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 1);
        auto *restore = findItem(rows.first(),
                                 QStringLiteral("documentVersionRestoreButton"));
        QVERIFY(restore);
        QVERIFY(clickItem(restore));
        Fixture::settle();
        auto *preview = f.item(QStringLiteral("documentRestorePreview"));
        auto *checkpoint =
            f.item(QStringLiteral("documentRestoreCheckpointField"));
        QVERIFY(preview && checkpoint);
        QTRY_VERIFY(preview->isVisible());
        QVERIFY(checkpoint->setProperty("text",
                                        QStringLiteral("Draft checkpoint")));

        QVERIFY(clickItem(f.item(
            QStringLiteral("documentVersionsCloseButton"))));
        Fixture::settle();
        QVERIFY(!f.controller->property("hasRestorePreview").toBool());

        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();
        QTRY_VERIFY(!preview->isVisible());
        QCOMPARE(checkpoint->property("text").toString(), QString());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void editorEscapeClosesSheetNotEditor()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("body"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        QVERIFY(clickItem(f.item(QStringLiteral("documentVersionsButton"))));
        Fixture::settle();

        auto *sheetClose =
            f.item(QStringLiteral("documentVersionsCloseButton"));
        QVERIFY(sheetClose);
        QTRY_VERIFY(sheetClose->isVisible());
        QVERIFY(f.editor()->property("visible").toBool());

        QTest::keyClick(f.window, Qt::Key_Escape);
        Fixture::settle();
        QTRY_VERIFY(!sheetClose->isVisible());
        QVERIFY(f.editor()->property("visible").toBool());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void sheetEmptyCreateGatingAndSignal()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true);
        QVERIFY(f.open(kSheetWindowQml));
        auto *sheet = f.sheet();
        QVERIFY(sheet);
        QVERIFY(sheet->setProperty("canCreate", false));
        QVERIFY(QMetaObject::invokeMethod(sheet, "openSheet"));
        Fixture::settle();

        auto *empty = f.item(QStringLiteral("documentsEmptyLabel"));
        auto *field = f.item(QStringLiteral("documentTitleField"));
        auto *create = f.item(QStringLiteral("documentCreateButton"));
        QVERIFY(empty && field && create);
        QVERIFY(empty->isVisible());
        QVERIFY(!create->property("enabled").toBool());

        const int signalIndex = sheet->metaObject()->indexOfSignal(
            "newDocumentRequested(QString)");
        QVERIFY(signalIndex >= 0);
        QString captured;
        QMetaObject::connect(sheet, sheet->metaObject()->method(signalIndex),
                             this, [&captured](const QString &title) {
                                 captured = title;
                             });

        QVERIFY(sheet->setProperty("canCreate", true));
        Fixture::settle();
        QVERIFY(!create->property("enabled").toBool());
        QVERIFY(field->setProperty("text", QStringLiteral("  Meeting notes  ")));
        Fixture::settle();
        QTRY_VERIFY(create->property("enabled").toBool());
        QVERIFY(clickItem(create));
        Fixture::settle();
        QCOMPARE(captured, QStringLiteral("Meeting notes"));

        QVariantList docs;
        docs.append(QVariantMap{
            { QStringLiteral("title"), QStringLiteral("Roadmap") },
            { QStringLiteral("rootEventId"), QStringLiteral("$root:example.org") },
        });
        QVERIFY(sheet->setProperty("documents", docs));
        Fixture::settle();
        QTRY_VERIFY(!empty->isVisible());
        QList<QQuickItem *> rows = findItems(f.window->contentItem(),
                               QStringLiteral("documentRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentRow"));
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first()->property("text").toString(),
                 QStringLiteral("Roadmap"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void overflowOpensDocumentsSheet()
    {
        AppController controller(AppController::MockBackend);
        QSignalSpy loginSpy(controller.auth(), &AuthManager::loginSucceeded);
        controller.auth()->login(QStringLiteral("https://mock.local"),
                                 QStringLiteral("alice"),
                                 QStringLiteral("unused"));
        QVERIFY(loginSpy.wait(4000));
        for (int i = 0; i < 50 && controller.roomList()->rowCount() == 0; ++i)
            QTest::qWait(20);
        QVERIFY(controller.roomList()->rowCount() > 0);
        const QString roomId = controller.roomList()
            ->data(controller.roomList()->index(0, 0),
                   RoomListModel::RoomIdRole)
            .toString();
        QVERIFY(!roomId.isEmpty());
        controller.setCurrentRoomId(roomId);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, &engine,
                [&warnings](const QList<QQmlError> &errors) {
                    for (const auto &e : errors)
                        warnings << e.toString();
                });
        engine.rootContext()->setContextProperty("app", &controller);
        QSignalSpy createdSpy(&engine, &QQmlApplicationEngine::objectCreated);
        engine.loadFromModule(QStringLiteral("MatrixClient"),
                              QStringLiteral("TimelinePane"));
        if (createdSpy.isEmpty())
            QVERIFY(createdSpy.wait(4000));
        QVERIFY(!createdSpy.isEmpty());
        auto *root = qobject_cast<QQuickItem *>(
            createdSpy.at(0).at(0).value<QObject *>());
        QVERIFY(root != nullptr);
        QQuickWindow window;
        window.resize(1200, 700);
        root->setParentItem(window.contentItem());
        root->setSize(QSizeF(window.width(), window.height()));
        window.show();
        QTest::qWaitForWindowExposed(&window, 2000);
        QCoreApplication::processEvents();

        auto *menu = root->findChild<QObject *>(
            QStringLiteral("roomHeaderOverflowMenu"));
        QVERIFY(menu);
        QVERIFY(QMetaObject::invokeMethod(menu, "open"));
        QTRY_VERIFY(menu->property("opened").toBool());
        QCoreApplication::processEvents();

        auto *documentsRow = menu->findChild<QObject *>(
            QStringLiteral("overflowDocuments"));
        auto *newRow = menu->findChild<QObject *>(
            QStringLiteral("overflowNewDocument"));
        QVERIFY2(documentsRow, "the overflow menu has no Documents row");
        QVERIFY2(newRow, "the overflow menu has no New document row");
        QTRY_VERIFY2(documentsRow->property("visible").toBool(),
                     "the Documents row is hidden for a joined room");
        QCOMPARE(documentsRow->property("text").toString(),
                 QStringLiteral("Documents…"));

        auto *sheet = root->findChild<QObject *>(
            QStringLiteral("documentsSheetHost"));
        QVERIFY(sheet);
        QVERIFY(QMetaObject::invokeMethod(documentsRow, "triggered"));
        QTRY_VERIFY2(sheet->property("opened").toBool(),
                     "Documents… did not open the documents sheet");
        QMetaObject::invokeMethod(sheet, "close");
        QMetaObject::invokeMethod(menu, "close");
        QVERIFY2(realWarnings(warnings).isEmpty(),
                 qPrintable(realWarnings(warnings).join('\n')));
    }

    void permissionLossDisablesNewDocument()
    {
        AppController controller(AppController::MockBackend);
        QSignalSpy loginSpy(controller.auth(), &AuthManager::loginSucceeded);
        controller.auth()->login(QStringLiteral("https://mock.local"),
                                 QStringLiteral("alice"),
                                 QStringLiteral("unused"));
        QVERIFY(loginSpy.wait(4000));
        for (int i = 0; i < 50 && controller.roomList()->rowCount() == 0; ++i)
            QTest::qWait(20);
        QVERIFY(controller.roomList()->rowCount() > 0);
        const QString roomId = controller.roomList()
            ->data(controller.roomList()->index(0, 0),
                   RoomListModel::RoomIdRole)
            .toString();
        QVERIFY(!roomId.isEmpty());
        auto *mock = controller.findChild<MockMatrixClient *>();
        QVERIFY(mock);

        QVariantMap muted;
        muted.insert(QStringLiteral("ownMembership"),
                     QStringLiteral("joined"));
        muted.insert(QStringLiteral("canSendMessages"), false);
        mock->setOwnPermissionsForTest(roomId, muted);
        controller.setCurrentRoomId(roomId);
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.openRoomPermissions()->roomId() == roomId
                && !controller.openRoomPermissions()->canSendMessages(),
            4000);

        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, &engine,
                [&warnings](const QList<QQmlError> &errors) {
                    for (const auto &e : errors)
                        warnings << e.toString();
                });
        engine.rootContext()->setContextProperty("app", &controller);
        QSignalSpy createdSpy(&engine, &QQmlApplicationEngine::objectCreated);
        engine.loadFromModule(QStringLiteral("MatrixClient"),
                              QStringLiteral("TimelinePane"));
        if (createdSpy.isEmpty())
            QVERIFY(createdSpy.wait(4000));
        QVERIFY(!createdSpy.isEmpty());
        auto *root = qobject_cast<QQuickItem *>(
            createdSpy.at(0).at(0).value<QObject *>());
        QVERIFY(root != nullptr);
        QQuickWindow window;
        window.resize(1200, 700);
        root->setParentItem(window.contentItem());
        root->setSize(QSizeF(window.width(), window.height()));
        window.show();
        QTest::qWaitForWindowExposed(&window, 2000);
        QCoreApplication::processEvents();

        auto *menu = root->findChild<QObject *>(
            QStringLiteral("roomHeaderOverflowMenu"));
        QVERIFY(menu);
        QVERIFY(QMetaObject::invokeMethod(menu, "open"));
        QTRY_VERIFY(menu->property("opened").toBool());
        QCoreApplication::processEvents();

        auto *documentsRow = menu->findChild<QObject *>(
            QStringLiteral("overflowDocuments"));
        auto *newRow = menu->findChild<QObject *>(
            QStringLiteral("overflowNewDocument"));
        QVERIFY(documentsRow && newRow);
        QTRY_VERIFY(documentsRow->property("visible").toBool());
        QTRY_VERIFY2(!newRow->property("enabled").toBool(),
                     "New document stayed enabled without send permission");

        auto *sheet = root->findChild<QObject *>(
            QStringLiteral("documentsSheetHost"));
        QVERIFY(sheet);
        QVERIFY(QMetaObject::invokeMethod(documentsRow, "triggered"));
        QTRY_VERIFY(sheet->property("opened").toBool());
        QCOMPARE(root->property("documentsSheetRoomId").toString(), roomId);

        auto *create = root->findChild<QQuickItem *>(
            QStringLiteral("documentCreateButton"));
        auto *titleField = root->findChild<QQuickItem *>(
            QStringLiteral("documentTitleField"));
        QVERIFY(create && titleField);
        QVERIFY(!create->property("enabled").toBool());
        QVERIFY(titleField->setProperty("text",
                                        QStringLiteral("Notes")));
        Fixture::settle();
        QVERIFY(!create->property("enabled").toBool());

        mock->setOwnPermissionsForTest(roomId, QVariantMap());
        QTRY_VERIFY_WITH_TIMEOUT(
            controller.openRoomPermissions()->canSendMessages(), 4000);
        QTRY_VERIFY2(create->property("enabled").toBool(),
                     "the open sheet did not follow the permission grant");

        mock->setOwnPermissionsForTest(roomId, muted);
        QTRY_VERIFY_WITH_TIMEOUT(
            !controller.openRoomPermissions()->canSendMessages(), 4000);
        QTRY_VERIFY2(!create->property("enabled").toBool(),
                     "the open sheet did not follow the permission loss");

        QQmlExpression createCall(
            qmlContext(root), root,
            QStringLiteral("requestNewDocument(\"Nope\")"));
        createCall.evaluate();
        QVERIFY2(!createCall.hasError(),
                 createCall.error().toString().toUtf8().constData());
        QCoreApplication::processEvents();
        QCOMPARE(controller.document()->status(),
                 QStringLiteral("unavailable"));
        QVERIFY(controller.document()->error().isEmpty());
        auto *editor = root->findChild<QObject *>(
            QStringLiteral("documentEditorHost"));
        QVERIFY(editor);
        QVERIFY(!editor->property("opened").toBool());

        QMetaObject::invokeMethod(sheet, "close");
        QMetaObject::invokeMethod(menu, "close");
        mock->setOwnPermissionsForTest(roomId, QVariantMap());
        QVERIFY2(realWarnings(warnings).isEmpty(),
                 qPrintable(realWarnings(warnings).join('\n')));
    }

    void imeTwoDisjointRemotePatchesDuringCompositionBothPreserved()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true,
                        QStringLiteral("say hello world"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("say hello world"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(9, 9)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);

        QVERIFY(sendInputMethod(area, QStringLiteral("H"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QCOMPARE(area->property("preeditText").toString(),
                 QStringLiteral("H"));

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> say hello world"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("say hello world"));
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> say hello world!"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("say hello world"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(area->setProperty("text",
                                  QStringLiteral("say HELLO world")));
        Fixture::settle();
        QVERIFY(sendInputMethod(area, QString(), QString()));
        Fixture::settle();

        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("lastSpanStart").toInt(), 7);
        QCOMPARE(f.controller->property("lastSpanDelete").toInt(), 5);
        QCOMPARE(f.controller->property("lastSpanInsert").toString(),
                 QStringLiteral("HELLO"));
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral(">> say HELLO world!"));
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral(">> say HELLO world!"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeCommitStringAfterDisjointRemotePatchesMergesExactly()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true,
                        QStringLiteral("say hello world"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("say hello world"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(9, 9)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);

        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QCOMPARE(area->property("preeditText").toString(),
                 QStringLiteral("e"));

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> say hello world"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("say hello world"));
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> say hello world!"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("say hello world"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        const QString committed = QStringLiteral("e") + QChar(0x0301);
        QVERIFY(sendInputMethod(area, QString(), committed));
        Fixture::settle();
        const QString merged = QStringLiteral(">> say hello") + committed
            + QStringLiteral(" world!");
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("lastSpanStart").toInt(), 12);
        QCOMPARE(f.controller->property("lastSpanDelete").toInt(), 0);
        QCOMPARE(f.controller->property("lastSpanInsert").toString(),
                 committed);
        QCOMPARE(f.controller->property("text").toString(), merged);
        QTRY_COMPARE(area->property("text").toString(), merged);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeCancelAppliesRemotePatchWithoutLocalEdit()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello world"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello world"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();

        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> hello world"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello world"));

        QVERIFY(sendInputMethod(area, QString(), QString()));
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral(">> hello world"));
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral(">> hello world"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeCommitAfterPermissionLossInsertsNothing()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello world"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello world"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();

        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> hello world"))));
        Fixture::settle();
        const QString committed = QStringLiteral("e") + QChar(0x0301);
        QVERIFY(area->setProperty(
            "text", QStringLiteral("hello") + committed
                        + QStringLiteral(" world")));
        f.setController("unavailable", "left_room", false,
                        QStringLiteral(">> hello world"));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello") + committed
                     + QStringLiteral(" world"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(QMetaObject::invokeMethod(f.editor(), "finishComposition"));
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral(">> hello world"));
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral(">> hello world"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void escapeDuringCompositionDoesNotCloseEditor()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello"));
        area->forceActiveFocus();
        f.window->requestActivate();
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);
        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QVERIFY(f.editor()->property("visible").toBool());

        QTest::keyClick(f.window, Qt::Key_Escape);
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);

        QVERIFY(sendInputMethod(area, QString(), QString()));
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void escapeAfterPermissionLossDuringRealCompositionDoesNotCloseEditor()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello world"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello world"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);
        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QVERIFY(area->property("inputMethodComposing").toBool());

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> hello world"))));
        Fixture::settle();
        f.setController("unavailable", "left_room", false,
                        QStringLiteral(">> hello world"));
        Fixture::settle();
        QVERIFY(area->property("inputMethodComposing").toBool());

        QTest::keyClick(f.window, Qt::Key_Escape);
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);

        f.setController("shared", "", true,
                        QStringLiteral(">> hello world"));
        Fixture::settle();
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "finishComposition"));
        Fixture::settle();
        QCOMPARE(area->property("inputMethodComposing").toBool(), false);
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral(">> hello world"));
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral(">> hello world"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void programmaticCloseAndUnloadReleaseControllerOnce()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());

        QVERIFY(QMetaObject::invokeMethod(f.editor(), "close"));
        Fixture::settle();
        QVERIFY(!f.editor()->property("visible").toBool());
        QCOMPARE(f.controller->property("closeCalls").toInt(), 1);
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QString());

        f.setController("shared", "", true, QStringLiteral("again"));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        QVERIFY(f.editor()->property("visible").toBool());

        f.windowOwner.reset();
        Fixture::settle();
        QCOMPARE(f.controller->property("closeCalls").toInt(), 2);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void editorKeepsCapturedControllerWhenAppDocumentChanges()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("first"));
        QVariantList capturedVersions;
        capturedVersions.append(QVariantMap{
            { QStringLiteral("eventId"),
              QStringLiteral("$captured-version:example.org") },
            { QStringLiteral("label"), QStringLiteral("Kept") },
            { QStringLiteral("sender"),
              QStringLiteral("@me:example.org") },
        });
        QVERIFY(f.controller->setProperty("versions", capturedVersions));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        QVERIFY(area && status);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("first"));

        QVERIFY(f.app->setProperty(
            "document",
            QVariant::fromValue(static_cast<QObject *>(nullptr))));
        Fixture::settle();
        QCOMPARE(status->property("text").toString(), QStringLiteral("Shared"));
        QCOMPARE(f.editor()->property("versions").value<QVariantList>(),
                 capturedVersions);

        QVERIFY(area->setProperty("text", QStringLiteral("first!")));
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("first!"));
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("first!"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void editorIgnoresSameObjectRetargetAndDoesNotCloseSecondDocument()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("first text"),
                        QStringLiteral("@me:example.org"),
                        QStringLiteral("!room:example.org"),
                        QStringLiteral("$first:example.org"), 1);
        QVariantList secondVersions;
        secondVersions.append(QVariantMap{
            { QStringLiteral("eventId"),
              QStringLiteral("$second-version:example.org") },
            { QStringLiteral("label"), QStringLiteral("Second") },
            { QStringLiteral("sender"),
              QStringLiteral("@second:example.org") },
        });
        QVERIFY(f.controller->setProperty("versions", secondVersions));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        QVERIFY(area && status);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("first text"));

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("first text"))));
        Fixture::settle();
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QStringLiteral("Shared"));

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "retarget",
            Q_ARG(QVariant, QStringLiteral("second text"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("first text"));
        QCOMPARE(status->property("text").toString(),
                 QStringLiteral("Unavailable"));
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QStringLiteral("Shared"));

        QQuickItem *versionsButton = nullptr;
        QObject *sheetHost = nullptr;
        for (QObject *child : f.window->findChildren<QObject *>()) {
            if (child->objectName()
                == QStringLiteral("documentVersionsButton"))
                versionsButton = qobject_cast<QQuickItem *>(child);
            else if (child->objectName()
                     == QStringLiteral("documentVersionsSheetHost")
                     || child->objectName()
                            == QStringLiteral("documentVersionsSheet"))
                sheetHost = child;
        }
        QVERIFY(versionsButton);
        QVERIFY(sheetHost);
        QCOMPARE(versionsButton->property("enabled").toBool(), false);
        QCOMPARE(f.editor()->property("versions").value<QVariantList>(),
                 QVariantList());
        QVERIFY(QMetaObject::invokeMethod(sheetHost, "openSheet"));
        Fixture::settle();
        QList<QQuickItem *> rows = findItems(
            f.window->contentItem(), QStringLiteral("documentVersionRow"));
        if (rows.isEmpty())
            rows = f.window->findChildren<QQuickItem *>(
                QStringLiteral("documentVersionRow"));
        QCOMPARE(rows.size(), 0);
        QCOMPARE(f.controller->property("hasRestorePreview").toBool(), false);
        QCOMPARE(f.controller->property("lastCheckpoint").toString(),
                 QString());
        QVERIFY(QMetaObject::invokeMethod(sheetHost, "close"));
        Fixture::settle();

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("second edited"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("first text"));

        QVERIFY(area->setProperty("text", QStringLiteral("first text!")));
        Fixture::settle();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(0, 2)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QCOMPARE(f.controller->property("setSelectionCalls").toInt(), 0);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("second edited"));
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QStringLiteral("Shared"));

        QVERIFY(f.controller->setProperty("pendingLocalEdits", 1));
        Fixture::settle();
        QCOMPARE(f.editor()->property("hasUnsavedChanges").toBool(), false);

        QVERIFY(QMetaObject::invokeMethod(f.editor(), "requestClose"));
        Fixture::settle();
        QVERIFY(!f.editor()->property("visible").toBool());
        QCOMPARE(f.editor()->property("confirmCloseVisible").toBool(), false);
        QCOMPARE(f.controller->property("flushCalls").toInt(), 0);
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("second edited"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void editorIgnoresSameRoomRetargetWhileCreatePending()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("creating", "", false, QString(),
                        QStringLiteral("@me:example.org"),
                        QStringLiteral("!room:example.org"), QString(), 0,
                        QStringLiteral("0123456789abcdef0123456789abcdef"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QCOMPARE(area->property("text").toString(), QString());

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "retargetSameRoom",
            Q_ARG(QVariant, QStringLiteral("second text"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(), QString());
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("second text"));

        QVERIFY(QMetaObject::invokeMethod(f.editor(), "close"));
        Fixture::settle();
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void editorIgnoresRetargetAfterFailedOpenEmptyIdentity()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("unavailable", "unsupported", false, QString(),
                        QString(), QString(), QString(), 0, QString());
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        const QString before = area->property("text").toString();

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "retargetSameRoom",
            Q_ARG(QVariant, QStringLiteral("second text"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(), before);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("second text"));

        QVERIFY(QMetaObject::invokeMethod(f.editor(), "close"));
        Fixture::settle();
        QCOMPARE(f.controller->property("closeCalls").toInt(), 0);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void remotePatchKeepsFocusAndAnnouncesStatus()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("saving", "", true, QStringLiteral("hello"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        auto *versions = f.item(QStringLiteral("documentVersionsButton"));
        QVERIFY(status && versions);
        versions->forceActiveFocus();
        Fixture::settle();
        QTRY_VERIFY(versions->hasActiveFocus());

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("hello!"))));
        Fixture::settle();
        QVERIFY(versions->hasActiveFocus());
        QCOMPARE(status->property("text").toString(),
                 QStringLiteral("Shared"));
        QCOMPARE(QQmlProperty(status, QStringLiteral("Accessible.role"),
                              qmlContext(status)).read().toInt(),
                 int(QAccessible::StaticText));
        const QString name = QQmlProperty(
                                 status, QStringLiteral("Accessible.name"),
                                 qmlContext(status))
                                 .read()
                                 .toString();
        QVERIFY2(name.contains(QStringLiteral("Shared")),
                 qPrintable(name));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QStringLiteral("Shared"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void narrowLargeTextAndRtlLayoutKeepsControlsInBounds()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello"));
        QQmlComponent localizationComponent(f.engine.get());
        localizationComponent.setData(
            QByteArray("import QtQuick\n"
                       "QtObject { property bool rightToLeft: true }\n"),
            QUrl());
        QObject *localization = localizationComponent.create();
        QVERIFY(localization);
        localization->setParent(f.engine.get());
        QVERIFY(f.app->setProperty(
            "localization",
            QVariant::fromValue(static_cast<QObject *>(localization))));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        f.window->resize(320, 480);
        Fixture::settle();

        QQmlExpression setScale(qmlContext(f.editor()), f.editor(),
                                QStringLiteral("AppTheme.textScale = 1.8"));
        setScale.evaluate();
        QVERIFY2(!setScale.hasError(),
                 setScale.error().toString().toUtf8().constData());
        Fixture::settle();

        auto *editorItem = qobject_cast<QQuickItem *>(
            f.editor()->property("contentItem").value<QObject *>());
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        auto *title = f.item(QStringLiteral("documentEditorTitle"));
        auto *status = f.item(QStringLiteral("documentStatusLabel"));
        auto *versions = f.item(QStringLiteral("documentVersionsButton"));
        auto *closeButton = f.item(QStringLiteral("documentCloseButton"));
        QVERIFY(editorItem && area && title && status && versions
                && closeButton);
        const QRectF editorRect = sceneRect(editorItem);
        const QRectF versionsRect = sceneRect(versions);
        const QRectF closeRect = sceneRect(closeButton);
        const int alignment =
            area->property("effectiveHorizontalAlignment").toInt();
        const int titleAlignment =
            title->property("effectiveHorizontalAlignment").toInt();
        const int statusAlignment =
            status->property("effectiveHorizontalAlignment").toInt();
        const qreal areaWidth = area->width();
        QQmlExpression resetScale(qmlContext(f.editor()), f.editor(),
                                  QStringLiteral("AppTheme.textScale = 1.0"));
        resetScale.evaluate();
        Fixture::settle();

        QCOMPARE(alignment, int(Qt::AlignRight));
        QCOMPARE(titleAlignment, int(Qt::AlignRight));
        QCOMPARE(statusAlignment, int(Qt::AlignRight));
        QVERIFY2(versionsRect.left() > closeRect.left(),
                 "the status row did not mirror for RTL");
        QVERIFY(closeRect.right() <= editorRect.right() + 1);
        QVERIFY(versionsRect.right() <= editorRect.right() + 1);
        QVERIFY(editorRect.width() <= 320 - 48 + 1);
        QVERIFY(areaWidth > 0);
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void sheetNarrowLargeTextKeepsCreateRowInBounds()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true);
        QQmlComponent localizationComponent(f.engine.get());
        localizationComponent.setData(
            QByteArray("import QtQuick\n"
                       "QtObject { property bool rightToLeft: true }\n"),
            QUrl());
        QObject *localization = localizationComponent.create();
        QVERIFY(localization);
        localization->setParent(f.engine.get());
        QVERIFY(f.app->setProperty(
            "localization",
            QVariant::fromValue(static_cast<QObject *>(localization))));
        QVERIFY(f.open(kSheetWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.sheet(), "openSheet"));
        Fixture::settle();
        f.window->resize(320, 560);
        Fixture::settle();

        QQmlExpression setScale(qmlContext(f.sheet()), f.sheet(),
                                QStringLiteral("AppTheme.textScale = 1.6"));
        setScale.evaluate();
        QVERIFY2(!setScale.hasError(),
                 setScale.error().toString().toUtf8().constData());
        Fixture::settle();

        auto *sheetItem = qobject_cast<QQuickItem *>(
            f.sheet()->property("contentItem").value<QObject *>());
        auto *createButton = f.item(QStringLiteral("documentCreateButton"));
        auto *titleField = f.item(QStringLiteral("documentTitleField"));
        QVERIFY(sheetItem && createButton && titleField);
        const QRectF sheetRect = sceneRect(sheetItem);
        const QRectF createRect = sceneRect(createButton);
        const QRectF titleRect = sceneRect(titleField);
        const qreal titleWidth = titleField->width();
        QQmlExpression resetScale(qmlContext(f.sheet()), f.sheet(),
                                  QStringLiteral("AppTheme.textScale = 1.0"));
        resetScale.evaluate();
        Fixture::settle();

        QVERIFY(createRect.right() <= sheetRect.right() + 1);
        QVERIFY(titleWidth > 24);
        QVERIFY(createRect.width() > 0);
        QVERIFY(createRect.left() >= sheetRect.left() - 1);
        QVERIFY(titleRect.left() >= sheetRect.left() - 1);
        QVERIFY(titleRect.right() <= sheetRect.right() + 1);
        QVERIFY2(createRect.left() < titleRect.left(),
                 "the create row did not mirror for RTL");
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeOverflowKeepsRemoteTextAndClearsMessageAfterFinish()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        auto *detail = f.item(QStringLiteral("documentDetailLabel"));
        QVERIFY(area && detail);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);
        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QCOMPARE(area->property("preeditText").toString(),
                 QStringLiteral("e"));

        QString remote = QStringLiteral("hello");
        for (int i = 0; i < 65; ++i) {
            remote += QLatin1Char('x');
            QVERIFY(QMetaObject::invokeMethod(
                f.controller, "remotePatch", Q_ARG(QVariant, remote)));
        }
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QCOMPARE(detail->property("text").toString(),
                 QStringLiteral("Too many remote changes arrived while "
                                "composing, so the composed text was not "
                                "applied."));

        const QString committed = QStringLiteral("e") + QChar(0x0301);
        QVERIFY(sendInputMethod(area, QString(), committed));
        Fixture::settle();
        const QString expected = QStringLiteral("hello")
            + QString(65, QLatin1Char('x'));
        QCOMPARE(f.controller->property("text").toString(), expected);
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QTRY_COMPARE(area->property("text").toString(), expected);
        QTRY_COMPARE(detail->property("text").toString(), QString());
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QString());

        QQmlExpression selectEnd(qmlContext(area), area,
                                 QStringLiteral("select(length, length)"));
        selectEnd.evaluate();
        QVERIFY(!selectEnd.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);
        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QString remote2 = expected;
        for (int i = 0; i < 65; ++i) {
            remote2 += QLatin1Char('y');
            QVERIFY(QMetaObject::invokeMethod(
                f.controller, "remotePatch", Q_ARG(QVariant, remote2)));
        }
        Fixture::settle();
        QCOMPARE(detail->property("text").toString(),
                 QStringLiteral("Too many remote changes arrived while "
                                "composing, so the composed text was not "
                                "applied."));
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QStringLiteral("Shared. Too many remote changes arrived "
                                "while composing, so the composed text was "
                                "not applied."));
        QVERIFY(sendInputMethod(area, QString(), committed));
        Fixture::settle();
        const QString expected2 = expected + QString(65, QLatin1Char('y'));
        QCOMPARE(f.controller->property("text").toString(), expected2);
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);
        QTRY_COMPARE(area->property("text").toString(), expected2);
        QTRY_COMPARE(detail->property("text").toString(), QString());
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QString());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeOverflowClearsOnRetargetedFinish()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        auto *detail = f.item(QStringLiteral("documentDetailLabel"));
        QVERIFY(area && detail);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);
        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();

        QString remote = QStringLiteral("hello");
        for (int i = 0; i < 65; ++i) {
            remote += QLatin1Char('x');
            QVERIFY(QMetaObject::invokeMethod(
                f.controller, "remotePatch", Q_ARG(QVariant, remote)));
        }
        Fixture::settle();
        QCOMPARE(detail->property("text").toString(),
                 QStringLiteral("Too many remote changes arrived while "
                                "composing, so the composed text was not "
                                "applied."));

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "retarget",
            Q_ARG(QVariant, QStringLiteral("second text"))));
        Fixture::settle();
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "finishComposition"));
        Fixture::settle();
        QTRY_COMPARE(detail->property("text").toString(), QString());
        QCOMPARE(f.editor()->property("lastAnnouncement").toString(),
                 QString());
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void reopenAfterCloseMidCompositionShowsNewDocument()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true, QStringLiteral("hello"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(sendInputMethod(area, QStringLiteral("e"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral(">> hello"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello"));

        QVERIFY(QMetaObject::invokeMethod(f.editor(), "close"));
        Fixture::settle();
        QCOMPARE(f.controller->property("closeCalls").toInt(), 1);
        QInputMethodEvent endComposition{ QString(), {} };
        QGuiApplication::sendEvent(area, &endComposition);
        Fixture::settle();

        f.setController("shared", "", true, QStringLiteral("fresh"));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        Fixture::settle();
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("fresh"));

        QVERIFY(area->setProperty("text", QStringLiteral("fresh!")));
        Fixture::settle();
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("fresh!"));
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("fresh!"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }

    void imeOverlappingReplacementKeepsBothSides()
    {
        Fixture f;
        QVERIFY(f.create());
        f.setController("shared", "", true,
                        QStringLiteral("hello world"));
        QVERIFY(f.open(kEditorWindowQml));
        QVERIFY(QMetaObject::invokeMethod(f.editor(), "openEditor"));
        auto *area = f.item(QStringLiteral("documentEditorArea"));
        QVERIFY(area);
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hello world"));
        area->forceActiveFocus();
        f.window->requestActivate();
        QQmlExpression selectExpr(qmlContext(area), area,
                                  QStringLiteral("select(5, 5)"));
        selectExpr.evaluate();
        QVERIFY(!selectExpr.hasError());
        Fixture::settle();
        QVERIFY(QGuiApplication::focusObject() == area);
        QVERIFY(sendInputMethod(area, QStringLiteral("H"), QString()));
        QTest::qWait(50);
        QCoreApplication::processEvents();

        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("hi world"))));
        Fixture::settle();
        QVERIFY(QMetaObject::invokeMethod(
            f.controller, "remotePatch",
            Q_ARG(QVariant, QStringLiteral("hi world!"))));
        Fixture::settle();
        QCOMPARE(area->property("text").toString(),
                 QStringLiteral("hello world"));
        QCOMPARE(f.controller->property("localEditCalls").toInt(), 0);

        QVERIFY(area->setProperty("text",
                                  QStringLiteral("HELLO world")));
        Fixture::settle();
        QVERIFY(sendInputMethod(area, QString(), QString()));
        Fixture::settle();

        QCOMPARE(f.controller->property("localEditCalls").toInt(), 1);
        QCOMPARE(f.controller->property("lastSpanStart").toInt(), 2);
        QCOMPARE(f.controller->property("lastSpanDelete").toInt(), 0);
        QCOMPARE(f.controller->property("lastSpanInsert").toString(),
                 QStringLiteral("HELLO"));
        QCOMPARE(f.controller->property("text").toString(),
                 QStringLiteral("hiHELLO world!"));
        QTRY_COMPARE(area->property("text").toString(),
                     QStringLiteral("hiHELLO world!"));
        QVERIFY2(realWarnings(f.warnings).isEmpty(),
                 qPrintable(realWarnings(f.warnings).join('\n')));
    }
};

QTEST_MAIN(DocumentEditorQmlTest)
#include "DocumentEditorQmlTest.moc"
