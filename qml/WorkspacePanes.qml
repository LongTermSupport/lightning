import QtQuick
import QtQuick.Controls
import MatrixClient

// The workspace's pane row. With one pane it is a single TimelinePane in the
// shell's slot, with no pane chrome.
Item {
    id: root
    objectName: "workspacePanes"

    signal newConversationRequested(string mode, var options)
    signal searchAllRoomsRequested(string query)
    signal discoverRoomsRequested()
    signal discoverAddressRequested()

    readonly property int paneCount: app.panes ? app.panes.count : 0
    property int slotGeneration: 0
    readonly property Item focusedPaneItem: {
        const focusedId = app.panes.focusedPaneId
        if (slotGeneration < 0)
            return null
        for (var i = 0; i < paneRepeater.count; ++i) {
            var slot = paneRepeater.itemAt(i)
            if (slot && slot.paneId === focusedId)
                return slot.timeline
        }
        return null
    }
    readonly property bool composerShortcutAvailable:
        focusedPaneItem ? focusedPaneItem.composerShortcutAvailable : false
    readonly property bool selectionShortcutAvailable:
        focusedPaneItem ? focusedPaneItem.selectionShortcutAvailable : false
    readonly property var paneRegions: {
        var out = []
        if (slotGeneration < 0)
            return out
        for (var i = 0; i < paneRepeater.count; ++i) {
            var slot = paneRepeater.itemAt(i)
            if (slot && slot.visible && slot.width > 0 && slot.timeline)
                out.push(slot.timeline)
        }
        return out
    }

    function focusComposer() {
        return focusedPaneItem ? focusedPaneItem.focusComposer() : false
    }
    function focusComposerShortcut() {
        return focusedPaneItem ? focusedPaneItem.focusComposerShortcut() : false
    }
    function focusTimelineShortcut() {
        return focusedPaneItem ? focusedPaneItem.focusTimelineShortcut() : false
    }
    function resumeTimelineShortcut() {
        return focusedPaneItem ? focusedPaneItem.resumeTimelineShortcut() : false
    }
    function openThreadRootInRoom(eventId) {
        return focusedPaneItem
            ? focusedPaneItem.openThreadRootInRoom(eventId) : false
    }
    function paneSizes() {
        var out = []
        for (var i = 0; i < paneRepeater.count; ++i) {
            var slot = paneRepeater.itemAt(i)
            if (slot)
                out.push(slot.size)
        }
        return out
    }

    property bool mirrored: false
    function applyDirection() {
        const rtl = app.localization.rightToLeft
        if (mirrored === rtl)
            return
        for (var i = 1; i < paneSplit.count; ++i)
            paneSplit.moveItem(i, 0)
        mirrored = rtl
    }
    Component.onCompleted: applyDirection()
    Connections {
        target: app.localization
        function onLanguageChanged() { root.applyDirection() }
    }

    function savePaneSizes() {
        if (paneRepeater.count <= 1)
            return
        var total = 0
        var widths = []
        for (var i = 0; i < paneRepeater.count; ++i) {
            var slot = paneRepeater.itemAt(i)
            const width = slot ? slot.width : 0
            widths.push(width)
            total += width
        }
        if (total <= 0)
            return
        var sizes = []
        for (var j = 0; j < paneRepeater.count; ++j) {
            var paneSlot = paneRepeater.itemAt(j)
            if (paneSlot)
                sizes[paneSlot.index] = widths[j] / total
        }
        app.workspaces.setPaneSizes(sizes)
    }

    SplitView {
        id: paneSplit
        anchors.fill: parent
        orientation: Qt.Horizontal

        handle: Item {
            id: paneHandle
            objectName: "paneSplitHandle"
            implicitWidth: 1
            Accessible.role: Accessible.Separator
            Accessible.name: qsTr("Resize panes")
            containmentMask: Item {
                x: -4
                width: 9
                height: paneHandle.height
            }
            SplitHandleLine {
                anchors.fill: parent
                pressed: paneHandle.SplitHandle.pressed
                hovered: paneHandle.SplitHandle.hovered
            }
            SplitHandle.onPressedChanged: {
                if (!paneHandle.SplitHandle.pressed)
                    root.savePaneSizes()
            }
        }

        Repeater {
            id: paneRepeater
            model: app.panes
            onItemAdded: (index, item) => {
                if (root.mirrored && paneSplit.count > 1)
                    paneSplit.moveItem(paneSplit.count - 1, 0)
                root.slotGeneration++
            }
            onItemRemoved: (index, item) => { root.slotGeneration++ }
            onModelChanged: root.slotGeneration++

            delegate: FocusScope {
                id: slot
                required property var pane
                required property string paneId
                required property real size
                required property bool focused
                required property bool rendered
                required property int index
                objectName: "paneSlot_" + slot.paneId

                SplitView.fillWidth: slot.index === 0
                SplitView.minimumWidth: AppTheme.scaled(320)
                SplitView.preferredWidth:
                    Math.max(AppTheme.scaled(320),
                             size * Math.max(1, paneSplit.width))
                visible: rendered

                readonly property Item timeline: paneItem
                readonly property string paneTitle:
                    paneItem && paneItem.currentRoomTitle
                        ? paneItem.currentRoomTitle : qsTr("Room")

                onActiveFocusChanged: if (activeFocus)
                    app.panes.focusPane(slot.paneId)

                Accessible.role: Accessible.Pane
                Accessible.name: qsTr("%1, pane %2 of %3")
                    .arg(slot.paneTitle)
                    .arg(slot.index + 1)
                    .arg(root.paneCount)
                Accessible.focused: slot.focused

                TapHandler {
                    acceptedButtons: Qt.AllButtons
                    gesturePolicy: TapHandler.DragThreshold
                    grabPermissions: PointerHandler.ApprovesTakeOverByAnything
                    onTapped: app.panes.focusPane(slot.paneId)
                }

                TimelinePane {
                    id: paneItem
                    objectName: slot.focused ? "timelinePane" : ""
                    anchors.fill: parent
                    pane: slot.pane
                    onNewConversationRequested:
                        (mode, options) => root.newConversationRequested(mode, options)
                    onSearchAllRoomsRequested:
                        (query) => root.searchAllRoomsRequested(query)
                    onDiscoverRoomsRequested: root.discoverRoomsRequested()
                    onDiscoverAddressRequested: root.discoverAddressRequested()
                }

                Rectangle {
                    objectName: "paneFocusRing"
                    anchors.fill: parent
                    visible: root.paneCount > 1 && slot.focused
                    color: "transparent"
                    border.color: AppTheme.focusRing
                    border.width: AppTheme.scaled(2)
                    z: 10
                }
            }
        }
    }
}
