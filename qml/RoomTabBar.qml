import QtQuick
import QtQuick.Controls
import MatrixClient

Rectangle {
    id: root

    readonly property var tabs: app.roomTabs
    visible: app.settings.roomTabsEnabled && tabs.length > 0
             && app.currentScreen === 1
    implicitHeight: visible ? AppTheme.scaled(34) : 0
    color: AppTheme.timelineBackground

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 1
        color: AppTheme.border
    }

    ListView {
        id: tabList
        objectName: "roomTabList"
        anchors.fill: parent
        orientation: ListView.Horizontal
        boundsBehavior: Flickable.StopAtBounds
        clip: true
        model: root.tabs

        delegate: FocusScope {
            id: tabItem
            required property int index
            required property var modelData

            readonly property bool current: modelData.active === true
            readonly property bool thread: modelData.rootEventId !== ""
            readonly property string roomTitle: {
                var room = app.roomList ? app.roomList.findRoom(modelData.roomId)
                                        : ({})
                return room.name || room.canonicalAlias || qsTr("Room")
            }
            readonly property string label: thread
                ? roomTitle + " · " + qsTr("Thread")
                : roomTitle

            objectName: "roomTab_" + index
            width: Math.max(AppTheme.scaled(120),
                            Math.min(AppTheme.scaled(220),
                                     labelText.implicitWidth + AppTheme.spacing24))
            height: tabList.height
            activeFocusOnTab: true
            Accessible.role: Accessible.PageTab
            Accessible.name: label
            Accessible.selected: current

            Keys.onReturnPressed: app.activateRoomTab(index)
            Keys.onEnterPressed: app.activateRoomTab(index)
            Keys.onSpacePressed: app.activateRoomTab(index)
            Keys.onPressed: (event) => {
                if (event.key === Qt.Key_Delete) {
                    app.closeRoomTab(index)
                    event.accepted = true
                }
            }

            Rectangle {
                anchors.fill: parent
                anchors.topMargin: AppTheme.spacing4
                anchors.bottomMargin: AppTheme.spacing4
                radius: AppTheme.radiusMd
                color: tabItem.current ? AppTheme.surface
                     : tabHover.hovered ? AppTheme.hover : "transparent"
                border.width: tabItem.activeFocus ? 1 : 0
                border.color: AppTheme.focusRing
            }

            HoverHandler {
                id: tabHover
                cursorShape: Qt.PointingHandCursor
            }

            TapHandler {
                acceptedButtons: Qt.LeftButton | Qt.MiddleButton
                onTapped: (eventPoint, button) => {
                    tabItem.forceActiveFocus(Qt.MouseFocusReason)
                    if (button === Qt.MiddleButton)
                        app.closeRoomTab(tabItem.index)
                    else
                        app.activateRoomTab(tabItem.index)
                }
            }

            Text {
                id: labelText
                anchors.left: parent.left
                anchors.leftMargin: AppTheme.spacing8
                anchors.right: closeButton.left
                anchors.rightMargin: AppTheme.spacing4
                anchors.verticalCenter: parent.verticalCenter
                text: tabItem.label
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: tabItem.current ? AppTheme.textPrimary
                                       : AppTheme.textSecondary
                font.pixelSize: AppTheme.textMeta
                font.weight: tabItem.current ? AppTheme.weightStrong
                                             : Font.Normal
            }

            IconButton {
                id: closeButton
                objectName: "roomTabClose_" + tabItem.index
                anchors.right: parent.right
                anchors.rightMargin: AppTheme.spacing4
                anchors.verticalCenter: parent.verticalCenter
                size: "sm"
                iconName: "close"
                iconSize: 12
                visible: tabItem.current || tabHover.hovered
                Accessible.name: qsTr("Close tab")
                ToolTip.text: Accessible.name
                ToolTip.visible: hovered
                onClicked: app.closeRoomTab(tabItem.index)
            }
        }
    }
}
