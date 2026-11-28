import QtQuick
import QtQuick.Controls.Basic
import MatrixClient

MenuSeparator {
    id: root
    // A hidden separator must take no space: QQuickMenu's ListView honours
    // each item's height, and MenuSeparator's height doesn't depend on
    // visibility. Same as AppMenuItem.
    implicitHeight: visible ? AppTheme.menuDividerVMargin * 2 + lineHeight : 0
    // Below a device pixel ratio of 1 (interface zoom under 100%) a 1px line is
    // less than one device pixel and vanishes at some offsets.
    readonly property real lineHeight:
        Math.max(1, 1 / Math.max(0.01, Screen.devicePixelRatio))
    topPadding: AppTheme.menuDividerVMargin
    bottomPadding: AppTheme.menuDividerVMargin
    leftPadding: AppTheme.menuDividerHMargin
    rightPadding: AppTheme.menuDividerHMargin
    contentItem: Rectangle {
        objectName: "menuSeparatorLine"
        implicitWidth: 200
        implicitHeight: root.lineHeight
        color: AppTheme.stormBorder
    }
}
