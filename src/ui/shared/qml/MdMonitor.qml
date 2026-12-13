import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

Item {
    id: root
    property string title: "监视器"
    property int playhead: 0
    property real frameRate: 24
    property bool program: false
    property int timelineEnd: -1
    property int sourceEnd: {
        void backend.selectedAssetId
        void backend.revision
        return Math.max(1, backend.sourceDurationFrames() - 1)
    }
    property int cycle: 0
    property bool silent: false
    property int lastVolume: 75
    function applyOptions() { backend.monitorOptions(program, cycle, Math.round(level.value), silent) }
    signal activated()

    function tc(frame) {
        var fps = Math.max(1, Math.round(root.frameRate))
        var f = Math.max(0, Math.floor(frame))
        var ff = f % fps
        var tot = Math.floor(f / fps)
        var ss = tot % 60
        var mm = Math.floor(tot / 60) % 60
        var hh = Math.floor(tot / 3600)
        function p(n) { return (n < 10 ? "0" : "") + n }
        return p(hh) + ":" + p(mm) + ":" + p(ss) + ":" + p(ff)
    }

    Rectangle {
        anchors.fill: parent
        color: "transparent"
        border.width: (backend.agentRunActive && backend.agentFollowLive && !root.program) ? 2 : 0
        border.color: backend.displaySkin.accentFill

        ColumnLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.topMargin: 6
            anchors.bottomMargin: 5
            spacing: 0

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.minimumHeight: 80
                color: backend.displaySkin.mediaMatte
                radius: 3
                Image {
                    id: frame
                    anchors.fill: parent
                    fillMode: Image.PreserveAspectFit
                    asynchronous: false
                    cache: false
                    visible: status === Image.Ready
                    source: root.program ? backend.programFrameUrl : backend.sourceFrameUrl
                }
                Text {
                    anchors.centerIn: parent
                    color: backend.displaySkin.mediaText
                    visible: !frame.visible
                    text: root.program ? "时间线监视器（等待 MLT 帧）" : "原素材监视器（等待 MLT 帧）"
                }
                MouseArea { anchors.fill: parent; onClicked: root.activated() }
            }

            Item {
                id: deckInfo
                objectName: "monitorDeckInfo"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                Layout.topMargin: 8
                readonly property int gap: width < 360 ? 2 : 6
                Text {
                    anchors.left: parent.left
                    anchors.right: transport.left
                    anchors.rightMargin: deckInfo.gap
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.title
                    color: backend.displaySkin.text
                    font.pixelSize: 14
                    font.weight: Font.Medium
                    elide: Text.ElideRight
                }
                Row {
                    id: transport
                    objectName: "monitorTransport"
                    anchors.verticalCenter: parent.verticalCenter
                    x: Math.max(0, Math.min(rightGroup.x - width - deckInfo.gap, (deckInfo.width - width) / 2))
                    spacing: deckInfo.width < 360 ? 2 : 5
                    height: 28
                    Item {
                        visible: !root.program
                        width: 28
                        height: 28
                        MdTransportButton {
                            anchors.fill: parent
                            visible: !root.program
                            kind: "in"
                            actionId: "source.markIn"
                            onClicked: { root.activated(); backend.invokeAction("source.markIn") }
                        }
                    }
                    MdTransportButton {
                        kind: "prev"
                        actionId: "play.stepBack"
                        onClicked: { root.activated(); backend.invokeAction("play.stepBack") }
                    }
                    MdTransportButton {
                        kind: "play"
                        paused: !(backend.playing && backend.activeMonitor === (root.program ? "program" : "source"))
                        actionId: "play.toggle"
                        onClicked: { root.activated(); backend.invokeAction("play.toggle") }
                    }
                    MdTransportButton {
                        kind: "next"
                        actionId: "play.stepForward"
                        onClicked: { root.activated(); backend.invokeAction("play.stepForward") }
                    }
                    Item {
                        visible: !root.program
                        width: 28
                        height: 28
                        MdTransportButton {
                            anchors.fill: parent
                            visible: !root.program
                            kind: "out"
                            actionId: "source.markOut"
                            onClicked: { root.activated(); backend.invokeAction("source.markOut") }
                        }
                    }
                }

                Row {
                    id: rightGroup
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    height: 28
                    spacing: deckInfo.gap
                    Text {
                        id: deckClock
                        anchors.verticalCenter: parent.verticalCenter
                        text: root.tc(root.playhead)
                        color: backend.displaySkin.accentInk
                        font.family: "Consolas"
                        font.pixelSize: 14
                        font.bold: true
                    }
                }
            }

            // Shared seek row (same height on both monitors). Source I/O marks
            // are drawn in the track, not as a second layout row.
            RowLayout {
                Layout.fillWidth: true
                spacing: 4
                MdButton {
                    text: ["循环关","整段循环","选区循环"][root.cycle]
                    pixelSize: 12
                    primary: root.cycle !== 0
                    onClicked: { root.cycle = (root.cycle + 1) % (root.program ? 2 : 3); root.applyOptions() }
                }
                MdButton {
                    text: root.silent ? "取消静音" : "静音"
                    primary: root.silent
                    pixelSize: 12
                    onClicked: { root.silent = !root.silent; if (!root.silent && !level.value) level.value=root.lastVolume; root.applyOptions() }
                }
                Slider {
                    id: level
                    Accessible.name: "监听音量"
                    Layout.fillWidth: true
                    Layout.minimumWidth: 42
                    from: 0; to: 100; value: 75
                    onMoved: { root.silent = Math.round(value) === 0; if (!root.silent) root.lastVolume=Math.round(value); root.applyOptions() }
                }
                Text { text: (root.silent ? 0 : Math.round(level.value)) + "%"; color: backend.displaySkin.text }
                MdButton {
                    visible: root.program
                    text: "试听"
                    actionId: "preview.audition"
                    pixelSize: 12
                    onClicked: { root.activated(); backend.invokeAction(actionId) }
                }
                MdButton { visible: !root.program; text: "清除标记"; pixelSize: 12; onClicked: backend.clearMarks() }
            }
            Item {
                id: seekRow
                objectName: "monitorSeek"
                Layout.fillWidth: true
                Layout.preferredHeight: 16
                Layout.topMargin: 4
                Layout.bottomMargin: 4

                Item {
                    id: sourceMarks
                    objectName: "sourceMarks"
                    anchors.fill: parent
                    z: 0
                    property int dur: Math.max(1, seek.to)
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: 4
                        radius: 2
                        color: backend.displaySkin.seekTrack
                    }
                    Rectangle {
                        visible: !root.program
                        anchors.verticalCenter: parent.verticalCenter
                        height: 4
                        radius: 2
                        width: Math.max(2, ((backend.markOut - 1 - backend.markIn) / Math.max(1, sourceMarks.dur)) * parent.width)
                        x: (backend.markIn / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                        opacity: 0.35
                    }
                    Rectangle {
                        visible: !root.program
                        width: 2
                        height: parent.height
                        x: (backend.markIn / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                    }
                    Rectangle {
                        visible: !root.program
                        width: 2
                        height: parent.height
                        x: (Math.max(0,backend.markOut-1) / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                    }
                }

                Slider {
                    id: seek
                    anchors.fill: parent
                    objectName: "monitorScrubber"
                    z: 1
                    from: 0
                    to: root.program ? Math.max(1, root.timelineEnd < 0 ? 24 : root.timelineEnd) : root.sourceEnd
                    value: root.playhead
                    background: Item { }
                    handle: Rectangle {
                        implicitWidth: 10
                        implicitHeight: 10
                        radius: 5
                        color: (seek.pressed || scrubMouse.pressed) ? backend.displaySkin.accentHover : backend.displaySkin.accentFill
                        scale: (seek.pressed || scrubMouse.pressed) ? 1.25 : 1
                        y: Math.round((seek.availableHeight - height) / 2)
                        x: seek.leftPadding + seek.visualPosition * (seek.availableWidth - width)
                    }
                    function scrubTo(frame, dragging) {
                        root.activated()
                        backend.scrubMonitor(root.program, Math.round(frame), dragging)
                    }
                    onMoved: scrubTo(value, false)
                    MouseArea {
                        id: scrubMouse
                        objectName: "monitorScrubMouse"
                        anchors.fill: parent
                        hoverEnabled: true
                        preventStealing: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

                        function scrubAt(x, dragging) {
                            const handleWidth = seek.handle.width
                            const span = Math.max(1, seek.availableWidth - handleWidth)
                            const ratio = Math.max(0, Math.min(1, (x - seek.leftPadding - handleWidth / 2) / span))
                            seek.scrubTo(seek.from + (seek.to - seek.from) * (seek.mirrored ? 1 - ratio : ratio), dragging)
                        }

                        property bool restorePlay: false
                        onPressed: function(mouse) {
                            restorePlay = backend.playing && backend.activeMonitor === (root.program ? "program" : "source")
                            seek.forceActiveFocus(Qt.MouseFocusReason)
                            scrubAt(mouse.x, true)
                        }
                        onPositionChanged: function(mouse) { if (pressed) scrubAt(mouse.x, true) }
                        onReleased: function(mouse) { scrubAt(mouse.x, false); if (restorePlay && !backend.playing) backend.togglePlay() }
                        onCanceled: backend.scrubMonitor(root.program, root.playhead)
                    }
                }
            }

        }
    }
}
