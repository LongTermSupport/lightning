import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MatrixClient

Dialog {
    id: root
    objectName: "widgetOpenSheet"
    modal: true
    Overlay.modal: Rectangle { color: AppTheme.modalScrim }
    focus: true
    standardButtons: Dialog.NoButton
    closePolicy: Popup.CloseOnEscape
    parent: Overlay.overlay
    width: Math.min(560, parent ? parent.width - AppTheme.spacing24 * 2 : 560)
    anchors.centerIn: parent
    padding: AppTheme.spacing16

    property var prepared: ({})
    property string ticket: ""
    property string notice: ""
    property Item returnFocusItem: null
    onClosed: {
        app.widgets.cancelOpen()
        Qt.callLater(function() {
            if (root.returnFocusItem && root.returnFocusItem.visible)
                root.returnFocusItem.forceActiveFocus(Qt.PopupFocusReason)
        })
    }
    readonly property string widgetName:
        prepared && prepared.name ? prepared.name : ""
    readonly property string widgetCreator:
        prepared && prepared.creator ? prepared.creator : ""
    readonly property string origin:
        prepared && prepared.origin ? prepared.origin : ""
    readonly property bool openable:
        prepared && prepared.openable === true
    readonly property var discloses:
        prepared && prepared.discloses ? prepared.discloses : []

    function review(snapshot) {
        prepared = snapshot || ({})
        ticket = prepared.ticket !== undefined ? String(prepared.ticket) : ""
    }

    function openFor(index) {
        notice = ""
        review(app.widgets.prepareOpen(index))
        open()
    }

    function submitOpen() {
        var outcome = app.widgets.confirmOpen(root.ticket)
        if (outcome === "opened") {
            root.close()
            return
        }
        root.notice = app.widgets.openOutcomeText(outcome)
        if (outcome === "changed") {
            root.review(app.widgets.reprepareOpen())
            return
        }
        root.ticket = ""
    }

    contentItem: ColumnLayout {
        spacing: AppTheme.spacing12

        Label {
            text: qsTr("Open this widget?")
            color: AppTheme.stormText
            font.family: AppTheme.uiFont
            font.pixelSize: AppTheme.textTitle
            font.weight: AppTheme.weightStrong
        }
        Label {
            Layout.fillWidth: true
            wrapMode: Text.WordWrap
            // Remote text: Label's AutoText would render tags, and an <img>
            // would beacon as soon as the sheet opened.
            textFormat: Text.PlainText
            text: qsTr("Lightning opens widgets in your browser rather than "
                       + "inside the app, so the page cannot reach your "
                       + "account, your keys, or your messages.")
            color: AppTheme.stormTextMuted
            font.pixelSize: AppTheme.textMeta
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: addressCol.implicitHeight + AppTheme.spacing12 * 2
            radius: AppTheme.radiusMd
            color: AppTheme.stormInset
            border.width: 1
            border.color: AppTheme.stormBorderStrong
            ColumnLayout {
                id: addressCol
                anchors.fill: parent
                anchors.margins: AppTheme.spacing12
                spacing: AppTheme.spacing4
                Label {
                    text: root.widgetName
                    textFormat: Text.PlainText
                    color: AppTheme.stormText
                    font.pixelSize: AppTheme.textBody
                    font.weight: AppTheme.weightStrong
                    elide: Label.ElideRight
                    Layout.fillWidth: true
                }
                Label {
                    objectName: "widgetSheetUrl"
                    Layout.fillWidth: true
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                    text: root.origin
                    color: AppTheme.stormTextSecondary
                    font.family: AppTheme.monoFont
                    font.pixelSize: AppTheme.textMeta
                }
                Label {
                    Layout.fillWidth: true
                    visible: root.widgetCreator.length > 0
                    wrapMode: Text.WordWrap
                    textFormat: Text.PlainText
                    text: qsTr("Added by %1").arg(root.widgetCreator)
                    color: AppTheme.stormTextMuted
                    font.pixelSize: AppTheme.textMeta
                }
            }
        }

        Label {
            text: qsTr("The site will receive:")
            color: AppTheme.stormText
            font.pixelSize: AppTheme.textMeta
            font.weight: AppTheme.weightStrong
        }
        Repeater {
            model: root.discloses
            Label {
                required property var modelData
                Layout.fillWidth: true
                Layout.leftMargin: AppTheme.spacing8
                wrapMode: Text.WordWrap
                textFormat: Text.PlainText
                text: "•  " + app.widgets.disclosureText(modelData)
                color: AppTheme.stormTextSecondary
                font.pixelSize: AppTheme.textMeta
            }
        }

        Label {
            objectName: "widgetSheetNotice"
            Layout.fillWidth: true
            visible: root.notice.length > 0
            wrapMode: Text.WordWrap
            textFormat: Text.PlainText
            text: root.notice
            color: AppTheme.danger
            font.pixelSize: AppTheme.textMeta
        }

        RowLayout {
            Layout.fillWidth: true
            Item { Layout.fillWidth: true }
            AppButton {
                text: qsTr("Cancel")
                kind: "ghost"
                onClicked: {
                    app.widgets.cancelOpen()
                    root.close()
                }
            }
            AppButton {
                objectName: "widgetSheetOpen"
                text: qsTr("Open in browser")
                kind: "primary"
                enabled: root.openable && root.ticket.length > 0
                onClicked: root.submitOpen()
            }
        }
    }
}
