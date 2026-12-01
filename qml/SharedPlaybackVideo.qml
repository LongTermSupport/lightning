import QtQuick
import QtMultimedia
import MatrixClient

// The session-owned shared player's picture surface. It never owns a player
// or an audio output; it lends its VideoOutput sink to the one joined
// SharedPlaybackPlayer, so scrolling the source row away or destroying this
// item only detaches that view.
Item {
    id: root
    objectName: "sharedPlaybackVideo"

    property var player: null
    property bool attached: true
    property var boundPlayer: null
    property bool ready: false


    function detachBound() {
        if (boundPlayer)
            boundPlayer.detachVideoSink(output)
        boundPlayer = null
    }
    function bindPlayer() {
        if (boundPlayer === player && attached)
            return
        detachBound()
        boundPlayer = player
        if (attached && boundPlayer)
            boundPlayer.attachVideoSink(output)
    }

    onPlayerChanged: if (ready) bindPlayer()
    onAttachedChanged: {
        if (!ready)
            return
        if (attached)
            bindPlayer()
        else
            detachBound()
    }
    Component.onCompleted: {
        ready = true
        bindPlayer()
    }
    Component.onDestruction: detachBound()

    VideoOutput {
        id: output
        objectName: "sharedPlaybackVideoOutput"
        anchors.fill: parent
        fillMode: VideoOutput.PreserveAspectFit
    }

    SoftwareVideoNotice {
        objectName: "sharedPlaybackSoftwareNotice"
        anchors.fill: output
        shown: root.attached && !!root.player
    }

    Text {
        objectName: "sharedPlaybackVideoFailure"
        anchors.centerIn: parent
        visible: !!root.player && root.player.fetchState === "failed"
        text: qsTr("This video cannot be played")
        color: AppTheme.scrimInkMuted
        font.pixelSize: AppTheme.textMeta
        wrapMode: Text.WordWrap
        horizontalAlignment: Text.AlignHCenter
        width: Math.max(80, root.width - AppTheme.spacing8 * 2)
    }
}
