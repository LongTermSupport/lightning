import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MatrixClient

AppDialog {
    id: root

    property string spaceId: ""
    property string currentColour: ""

    objectName: "spaceColourDialog"
    title: qsTr("Space colour")
    standardButtons: Dialog.Close

    function openFor(spaceId, colour) {
        root.spaceId = spaceId
        root.currentColour = colour || ""
        open()
    }

    function hexOf(colour) {
        function two(value) {
            var text = Math.round(value * 255).toString(16).toUpperCase()
            return text.length < 2 ? "0" + text : text
        }
        return "#" + two(colour.r) + two(colour.g) + two(colour.b)
    }

    contentItem: ColumnLayout {
        spacing: AppTheme.spacing12

        GridLayout {
            columns: 4
            rowSpacing: AppTheme.spacing8
            columnSpacing: AppTheme.spacing8

            Repeater {
                model: AppTheme.spaceColourSwatches

                delegate: Rectangle {
                    id: swatch
                    required property var modelData
                    readonly property string hex: root.hexOf(modelData)
                    readonly property bool current:
                        root.currentColour.toUpperCase() === hex

                    objectName: "spaceColourSwatch"
                    implicitWidth: 44
                    implicitHeight: 44
                    radius: AppTheme.radiusMd
                    color: modelData
                    border.width: current || activeFocus || hover.hovered ? 2 : 1
                    border.color: current ? AppTheme.accent
                                : activeFocus || hover.hovered
                                  ? AppTheme.focusRing
                                  : AppTheme.borderStrong
                    activeFocusOnTab: true
                    Accessible.role: Accessible.Button
                    Accessible.name: qsTr("Use %1").arg(hex)
                    Keys.onPressed: (event) => {
                        if (event.key === Qt.Key_Return
                                || event.key === Qt.Key_Enter
                                || event.key === Qt.Key_Space) {
                            app.settings.setSpaceColour(root.spaceId, hex)
                            root.close()
                            event.accepted = true
                        }
                    }
                    HoverHandler { id: hover }
                    TapHandler {
                        onTapped: {
                            app.settings.setSpaceColour(root.spaceId, swatch.hex)
                            root.close()
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.maximumWidth: 280
            wrapMode: Text.WordWrap
            text: qsTr("The colour marks this Space's row in the room list.")
            color: AppTheme.textSecondary
            font.family: AppTheme.uiFont
            font.pixelSize: AppTheme.textMeta
        }
    }
}
