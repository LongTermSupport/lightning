import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MatrixClient

Dialog {
    id: root
    objectName: "forwardSelectionDialog"

    modal: true
    Overlay.modal: Rectangle { color: AppTheme.modalScrim }
    focus: true
    standardButtons: Dialog.NoButton
    closePolicy: sending ? Popup.NoAutoClose : Popup.CloseOnEscape
    property bool rangeSelection: false
    property bool submitted: false
    onOpened: filterField.forceActiveFocus()
    onClosed: {
        submitted = false
        if (rangeSelection) {
            app.forward.cancelSelecting()
            rangeSelection = false
        }
    }
    parent: Overlay.overlay
    anchors.centerIn: parent
    width: Math.min(520, parent ? parent.width - AppTheme.spacing24 * 2 : 520)
    height: Math.min(implicitHeight,
                     parent ? parent.height - AppTheme.spacing24 * 2
                            : implicitHeight)
    padding: AppTheme.spacing16

    property var targets: []
    property string filter: ""

    readonly property bool sending: app.forward.busy
    readonly property bool finished:
        app.forward.progressTotal > 0
        && app.forward.progressDone >= app.forward.progressTotal

    function openDialog() {
        targets = []
        filter = ""
        filterField.text = ""
        submitted = false
        pickerKeys.resetHighlight()
        app.forward.setForwardMode(app.settings?.forwardWithSenderByDefault === true
                                   ? "context" : "content")
        open()
    }

    function sendTo(destinations) {
        if (!root.visible || submitted || sending || finished
                || !app.forward.selectionActive || destinations.length === 0)
            return
        if (destinations.some(target => !destList.model.canForwardTo(target.roomId)))
            return
        submitted = true
        app.forward.sendSelection(destinations)
    }

    function dismiss() {
        if (sending)
            return
        if (finished)
            closeAfterResult()
        else
            root.close()
    }

    function closeAfterResult() {
        submitted = false
        if (!rangeSelection)
            app.forward.cancelSelecting()
        root.close()
    }

    Connections {
        target: app.forward
        ignoreUnknownSignals: true
        function onChanged() {
            if (root.visible && root.submitted
                    && app.settings?.autoCloseSuccessfulForward === true
                    && !app.forward.busy && app.forward.progressTotal > 0
                    && app.forward.progressDone === app.forward.progressTotal
                    && app.forward.failureCount === 0 && app.forward.unconfirmedCount === 0)
                root.closeAfterResult()
        }
    }

    ForwardRoomPickerKeys {
        id: pickerKeys
        parent: root.background
        list: destList
        searchField: filterField
        ready: root.visible && !root.submitted && !root.sending && !root.finished
        canToggle: true
        confirmWithoutHighlight: true
        handlesDismiss: root.visible
        onDismissRequested: root.dismiss()
        onToggleRequested: (roomId) => root.toggleTarget(roomId)
        onActivated: (roomId) => {
            if (root.targets.length > 0)
                root.sendTo(root.targets)
            else if (roomId !== "")
                root.sendTo([{ roomId: roomId, threadRootId: "" }])
        }
    }

    function isChosen(roomId) {
        for (var i = 0; i < targets.length; ++i) {
            if (targets[i].roomId === roomId)
                return true
        }
        return false
    }
    function toggleTarget(roomId) {
        var next = []
        var removed = false
        for (var i = 0; i < targets.length; ++i) {
            if (targets[i].roomId === roomId) {
                removed = true
                continue
            }
            next.push(targets[i])
        }
        if (!removed)
            next.push({ roomId: roomId, threadRootId: "" })
        targets = next
    }

    background: Rectangle {
        color: AppTheme.surface
        border.color: AppTheme.border
        radius: AppTheme.radiusLg
    }

    contentItem: ColumnLayout {
        Keys.onShortcutOverride: (event) => {
            if (pickerKeys.claims(event))
                event.accepted = true
        }
        Keys.onPressed: (event) => pickerKeys.handleDismiss(event)
        spacing: AppTheme.spacing12

        Label {
            Layout.fillWidth: true
            text: qsTr("Forward %n message(s)", "", app.forward.selectedCount)
            color: AppTheme.textPrimary
            font.pixelSize: AppTheme.textTitle
            font.weight: AppTheme.weightStrong
        }

        Label {
            Layout.fillWidth: true
            visible: root.rangeSelection && !app.forward.selectionActive
                     && app.forward.error.length > 0
            text: visible ? app.forward.error : ""
            textFormat: Text.PlainText
            wrapMode: Text.WordWrap
            color: AppTheme.danger
        }

        // ── Mode ──
        // Including context is an explicit choice that says what it discloses:
        // the sender and source room name go to recipients who may not be in
        // that room.
        ColumnLayout {
            Layout.fillWidth: true
            spacing: AppTheme.spacing4
            visible: !root.sending && !root.finished
            Flow {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: AppTheme.spacing8
                AppButton {
                    text: qsTr("Just the message")
                    kind: app.forward.forwardMode === "content" ? "secondary"
                                                                : "ghost"
                    size: "sm"
                    onClicked: app.forward.setForwardMode("content")
                }
                AppButton {
                    text: qsTr("With original sender")
                    kind: app.forward.forwardMode === "context" ? "secondary"
                                                                : "ghost"
                    size: "sm"
                    onClicked: app.forward.setForwardMode("context")
                }
            }
            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                text: app.forward.forwardMode === "context"
                      ? qsTr("Each copy will name the original sender, this "
                             + "room and the time — visible to everyone in "
                             + "the rooms you pick.")
                      : qsTr("A clean copy, with nothing identifying where it "
                             + "came from.")
                color: AppTheme.textMuted
                font.pixelSize: AppTheme.textMeta
            }
        }

        AppTextField {
            id: filterField
            objectName: "forwardDestinationSearchField"
            Keys.forwardTo: [pickerKeys]
            searchIcon: true
            clearButton: true
            Layout.fillWidth: true
            visible: !root.sending && !root.finished
            placeholderText: qsTr("Search rooms…")
            onTextChanged: root.filter = text
        }

        ListView {
            id: destList
            objectName: "forwardDestinationList"
            Layout.fillWidth: true
            Layout.preferredHeight: 240
            Layout.minimumHeight: 80
            Layout.fillHeight: true
            visible: !root.sending && !root.finished
            clip: true
            keyNavigationEnabled: false
            currentIndex: -1
            Keys.forwardTo: [pickerKeys]
            model: RoomPickerModel {
                sourceModel: app.allRooms
                query: root.filter
                onQueryChanged: pickerKeys.resetHighlight()
            }
            ScrollBar.vertical: AppScrollBar {}
            SmoothWheelArea {}
            delegate: ItemDelegate {
                required property int index
                required property string roomId
                required property string name
                required property bool isSpace
                required property string membership
                width: ListView.view.width
                height: 38
                activeFocusOnTab: visible
                Keys.forwardTo: [pickerKeys]
                highlighted: visualFocus || pickerKeys.highlightedRoomId === roomId
                onActiveFocusChanged: {
                    if (activeFocus) {
                        pickerKeys.highlight(index)
                        destList.positionViewAtIndex(index, ListView.Contain)
                    }
                }
                onClicked: root.toggleTarget(roomId)
                contentItem: RowLayout {
                    spacing: AppTheme.spacing8
                    CheckBox {
                        objectName: "forwardDestinationCheck"
                        checked: root.isChosen(roomId)
                        enabled: false
                        opacity: 1
                    }
                    Label {
                        Layout.fillWidth: true
                        textFormat: Text.PlainText
                        text: name
                        color: AppTheme.textPrimary
                        elide: Label.ElideRight
                    }
                }
            }
        }

        Label {
            objectName: "forwardNoMatchLabel"
            Layout.fillWidth: true
            horizontalAlignment: Text.AlignHCenter
            visible: !root.sending && !root.finished
                     && destList.contentHeight <= 0
                     && (root.filter !== "" || destList.count > 0)
            text: qsTr("No rooms match")
            color: AppTheme.textMuted
            font.pixelSize: AppTheme.textMeta
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: AppTheme.spacing4
            visible: root.sending || root.finished
            Label {
                Layout.fillWidth: true
                text: root.sending
                      ? qsTr("Sending %1 of %2…").arg(app.forward.progressDone)
                            .arg(app.forward.progressTotal)
                      : (app.forward.failureCount === 0
                         && app.forward.unconfirmedCount === 0
                         ? qsTr("Sent %n copy(ies).", "",
                                app.forward.progressTotal)
                         : app.forward.failureCount === 0
                         ? qsTr("%1 of %2 sent.")
                               .arg(app.forward.progressTotal
                                    - app.forward.unconfirmedCount)
                               .arg(app.forward.progressTotal)
                         : qsTr("%1 of %2 sent — %n failed.", "",
                                app.forward.failureCount)
                               .arg(app.forward.progressTotal
                                    - app.forward.failureCount
                                    - app.forward.unconfirmedCount)
                               .arg(app.forward.progressTotal))
                color: AppTheme.textPrimary
                wrapMode: Text.WordWrap
            }
            Label {
                objectName: "forwardUnconfirmedLabel"
                Layout.fillWidth: true
                visible: root.finished && app.forward.unconfirmedCount > 0
                text: qsTr("%n copy(ies) not confirmed — check the room before "
                           + "sending again.", "", app.forward.unconfirmedCount)
                color: AppTheme.textMuted
                font.pixelSize: AppTheme.textMeta
                wrapMode: Text.WordWrap
            }
            Repeater {
                model: app.forward.failures
                delegate: Label {
                    required property var modelData
                    Layout.fillWidth: true
                    wrapMode: Text.WordWrap
                    textFormat: Text.PlainText
                    text: "• " + modelData.message
                    color: AppTheme.danger
                    font.pixelSize: AppTheme.textMeta
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: !root.sending && !root.finished && root.targets.length > 0
            spacing: AppTheme.spacing8
            Label {
                objectName: "forwardChosenCount"
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                wrapMode: Text.Wrap
                text: qsTr("%n room(s) selected", "", root.targets.length)
                color: AppTheme.textMuted
                font.pixelSize: AppTheme.textMeta
            }
            AppButton {
                objectName: "forwardClearSelection"
                text: qsTr("Clear selection")
                kind: "ghost"
                onClicked: root.targets = []
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: AppTheme.spacing8
            Item { Layout.fillWidth: true }
            AppButton {
                text: root.finished ? qsTr("Done") : qsTr("Cancel")
                kind: "ghost"
                enabled: !root.sending
                onClicked: root.dismiss()
            }
            AppButton {
                visible: root.finished && app.forward.selectionActive
                         && app.forward.failureCount > 0
                text: qsTr("Retry failed")
                onClicked: app.forward.retryFailures()
            }
            AppButton {
                visible: !root.sending && !root.finished
                text: qsTr("Send")
                kind: "primary"
                enabled: root.targets.length > 0
                         && app.forward.selectedCount > 0
                onClicked: root.sendTo(root.targets)
            }
        }
    }
}
