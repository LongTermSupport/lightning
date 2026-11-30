import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MatrixClient

// Ephemeral live captions for the current SFU call. Nothing here is stored,
// sent or exported; closing the call drops every segment.
Rectangle {
    id: root

    objectName: "callCaptionsPanel"
    Accessible.role: Accessible.StaticText
    Accessible.name: qsTr("Live captions")

    readonly property var captions: (typeof app !== "undefined" && app
                                     && typeof app.callCaptions !== "undefined")
                                    ? app.callCaptions : null
    readonly property string captionState: root.captions
                                           ? root.captions.state : "unavailable"
    readonly property var segments: root.captions
                                     ? root.captions.segments : null
    readonly property bool failed: root.captionState === "failed"
    readonly property int maxSegments: 3
    // Test hook: rows must use this rather than rich-text formatting.
    readonly property int plainTextFormat: Text.PlainText

    property var visibleSegments: []
    property string announcedText: ""
    property int _lastFinalSequence: -1
    property bool _announceCooling: false
    property string _pendingAnnouncement: ""
    property int _pendingSequence: -1

    implicitHeight: content.implicitHeight + AppTheme.spacing8 * 2
    color: AppTheme.stormInset
    radius: AppTheme.radiusSm
    border.width: 1
    border.color: AppTheme.stormBorder

    function textIsRtl(value) {
        return /[\u0590-\u08FF\uFB1D-\uFDFF\uFE70-\uFEFF]/.test(value || "")
    }

    function refreshRows() {
        if (!root.segments) {
            root.visibleSegments = []
            return
        }
        var count = root.segments.rowCount()
        var first = Math.max(0, count - root.maxSegments)
        var rows = []
        for (var i = first; i < count; ++i) {
            var entry = root.segments.get(i)
            rows.push({
                text: entry.text,
                final: entry.final === true,
                sequence: entry.sequence
            })
        }
        root.visibleSegments = rows
    }

    function announcePending() {
        if (root._pendingSequence > root._lastFinalSequence) {
            root.announcedText = root._pendingAnnouncement
            root._lastFinalSequence = root._pendingSequence
            root._pendingAnnouncement = ""
            root._pendingSequence = -1
            announceTimer.restart()
            return
        }
        root._announceCooling = false
    }

    function announceFinalSegments() {
        if (!root.segments)
            return
        var count = root.segments.rowCount()
        for (var i = count - 1; i >= 0; --i) {
            var row = root.segments.get(i)
            if (row.final !== true)
                continue
            if (row.sequence <= root._lastFinalSequence)
                return
            if (root._announceCooling) {
                if (row.sequence > root._pendingSequence) {
                    root._pendingAnnouncement = row.text
                    root._pendingSequence = row.sequence
                }
            } else {
                root.announcedText = row.text
                root._lastFinalSequence = row.sequence
                root._announceCooling = true
                announceTimer.restart()
            }
            return
        }
    }

    readonly property string stateText: {
        switch (root.captionState) {
        case "loading":
            return qsTr("Starting captions…")
        case "running":
            return root.visibleSegments.length === 0
                   ? qsTr("Listening for speech…")
                   : qsTr("Captions are on. Audio is processed on this device.")
        case "lagging":
            return qsTr("Captions are behind; some speech was skipped")
        case "failed":
            return qsTr("Captions stopped after an error.")
        case "model_missing":
            return qsTr("Captions need a speech model. Open Local AI settings to download one.")
        case "unavailable":
            return qsTr("Live captions need Local AI transcription. Turn it on in Settings › Labs › Local AI.")
        case "unsupported_language":
            return qsTr("The installed speech model doesn't support this language.")
        case "no_speech":
            return qsTr("Listening for speech…")
        case "stopped":
            return qsTr("Captions are off.")
        default:
            return qsTr("Captions are off.")
        }
    }

    Connections {
        target: root.segments
        function onDataChanged() {
            root.refreshRows()
            root.announceFinalSegments()
        }
        function onRowsInserted() {
            root.refreshRows()
            root.announceFinalSegments()
        }
        function onRowsRemoved() { root.refreshRows() }
        function onModelReset() { root.refreshRows() }
    }

    Component.onCompleted: root.refreshRows()

    Timer {
        id: announceTimer
        interval: 2000
        repeat: false
        onTriggered: root.announcePending()
    }

    ColumnLayout {
        id: content
        anchors.fill: parent
        anchors.margins: AppTheme.spacing8
        spacing: AppTheme.spacing4

        RowLayout {
            Layout.fillWidth: true
            spacing: AppTheme.spacing6

            Text {
                objectName: "callCaptionsStatus"
                Layout.fillWidth: true
                text: qsTr("Experimental · processed on this device")
                textFormat: Text.PlainText
                color: AppTheme.stormTextSecondary
                font.pixelSize: AppTheme.textMeta
                font.weight: AppTheme.weightMedium
                elide: Text.ElideRight
                Accessible.role: Accessible.StaticText
            }

            CallControlButton {
                objectName: "callCaptionsStop"
                diameter: 26
                glyphSize: 14
                iconName: "close"
                tooltip: qsTr("Stop live captions")
                Accessible.name: qsTr("Stop live captions")
                onClicked: if (root.captions)
                               root.captions.setEnabledForCall(false)
            }
        }

        Text {
            objectName: "callCaptionsStateText"
            Layout.fillWidth: true
            text: root.stateText
            textFormat: Text.PlainText
            color: root.failed ? AppTheme.stormDanger
                               : AppTheme.stormTextSecondary
            font.pixelSize: AppTheme.textMeta
            wrapMode: Text.WordWrap
            Accessible.role: Accessible.StaticText
        }

        Column {
            Layout.fillWidth: true
            spacing: 2

            Repeater {
                objectName: "callCaptionsRows"
                model: root.visibleSegments
                delegate: Text {
                    required property var modelData
                    required property int index
                    objectName: "callCaptionSegmentText" + index
                    width: parent.width
                    text: modelData.text
                    textFormat: root.plainTextFormat
                    color: modelData.final ? AppTheme.stormText
                                           : AppTheme.stormTextMuted
                    font.pixelSize: AppTheme.scaled(13)
                    font.italic: !modelData.final
                    wrapMode: Text.WordWrap
                    horizontalAlignment: LayoutMirroring.enabled
                                         ? Text.AlignRight : Text.AlignLeft
                    LayoutMirroring.enabled: root.textIsRtl(modelData.text)
                    LayoutMirroring.childrenInherit: true
                    Accessible.role: Accessible.StaticText
                }
            }
        }

        AppButton {
            objectName: "callCaptionsRetry"
            visible: root.failed
            text: qsTr("Retry")
            size: "sm"
            storm: true
            Accessible.name: qsTr("Retry captions")
            onClicked: if (root.captions)
                           root.captions.retry()
        }
    }

    // Announced once per finalized segment, never for a provisional revision;
    // the timer keeps the live region to at most one update every two seconds.
    Text {
        objectName: "callCaptionsAnnouncement"
        width: 1
        height: 1
        opacity: 0
        text: root.announcedText
        textFormat: Text.PlainText
        Accessible.role: Accessible.StaticText
        Accessible.name: root.announcedText
    }
}
