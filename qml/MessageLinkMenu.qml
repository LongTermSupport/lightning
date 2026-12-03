import QtQuick
import QtQuick.Controls.Basic
import MatrixClient
import "LinkMenuLogic.js" as LinkLogic

AppMenu {
    id: root
    objectName: "messageLinkMenu"

    property string link: ""
    property string linkText: ""
    signal openRequested(string link)
    signal copyRequested(string text)

    readonly property string target: LinkLogic.target(link)
    readonly property bool isEmail: LinkLogic.isEmail(target)

    AppMenuItem {
        objectName: "openLinkMenuItem"
        iconName: "open_in_new"
        text: qsTr("Open link")
        onTriggered: root.openRequested(root.link)
    }
    AppMenuItem {
        objectName: "openLinkInBrowserMenuItem"
        iconName: "language"
        text: qsTr("Open in browser")
        visible: LinkLogic.isMatrixToWeb(root.target)
        enabled: visible
        onTriggered: app.media.openWebUrl(root.target)
    }
    AppMenuItem {
        objectName: "copyLinkMenuItem"
        iconName: "content_copy"
        text: root.isEmail ? qsTr("Copy address") : qsTr("Copy link")
        onTriggered: root.copyRequested(
            root.isEmail ? root.target.substring(7) : root.target)
    }
    AppMenuItem {
        objectName: "copyLinkTextMenuItem"
        iconName: "content_copy"
        text: qsTr("Copy link text")
        visible: root.linkText.length > 0 && root.linkText !== root.target
        enabled: visible
        onTriggered: root.copyRequested(root.linkText)
    }
}
