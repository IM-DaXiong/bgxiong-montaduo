import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

Rectangle {
    id: root
    objectName: "timeline"
    color: backend.displaySkin.bg
    border.width: backend.agentRunActive && backend.agentFollowLive ? 2 : 0
    border.color: backend.displaySkin.accentFill

    property var seq: ({})
    property string sequenceText
    property real pixelsPerFrame: Number(backend.layoutValue("timelineScale", 0.8))
    property int nameWidth: Number(backend.layoutValue("trackNameWidth", 132))
    property real scrollX: 0
    property var trackHeights: ({})
    readonly property var videoTracks: (seq.videoTracks || []).slice().reverse()
    readonly property var audioTracks: seq.audioTracks || []
    readonly property real frameRate: seq.frameRate ? seq.frameRate.num / seq.frameRate.den : 24
    readonly property int lastFrame: videoTracks.concat(audioTracks).reduce((end, track) =>
        (track.clips || []).reduce((trackEnd, clip) => Math.max(trackEnd, clip.timeline.end), end), 0)
    readonly property real maxScroll: Math.max(200, lastFrame + Math.ceil(frameRate * 2)) * pixelsPerFrame

    function reload() {
        const next = backend.sequenceJson || "{}"
        if (next === sequenceText) return
        sequenceText = next
        seq = JSON.parse(next)
        const heights = {}
        const fallback = Number(backend.layoutValue("trackHeight", 46))
        for (const track of videoTracks.concat(audioTracks))
            heights[track.trackId] = boundedHeight(Number(backend.layoutValue("trackHeight." + track.trackId, fallback)))
        trackHeights = heights
    }
    function boundedHeight(height) { return Math.max(18, Math.min(120, Math.round(height))) }
    function resizeTrack(trackId, height) {
        const next = Object.assign({}, trackHeights)
        next[trackId] = boundedHeight(height)
        trackHeights = next
    }
    function frameAt(x) { return Math.max(0, Math.round((x - nameWidth + scrollX) / pixelsPerFrame)) }
    function xOf(frame) { return nameWidth + frame * pixelsPerFrame - scrollX }
    function panTo(x) { scrollX = Math.max(0, Math.min(maxScroll, x)) }
    function zoomAt(next, x) {
        const frame = Math.max(0, (x - nameWidth + scrollX) / pixelsPerFrame)
        pixelsPerFrame = Math.max(0.15, Math.min(8, next))
        panTo(nameWidth + frame * pixelsPerFrame - x)
        saveZoom.restart()
    }
    onMaxScrollChanged: if (scrollX > maxScroll) panTo(scrollX)
    Timer {
        id: saveZoom
        interval: 160
        onTriggered: backend.setLayoutValue("timelineScale", root.pixelsPerFrame)
    }
    Connections { target: backend; function onProjectChanged() { root.reload() } }
    Component.onCompleted: reload()
    Component.onDestruction: if (saveZoom.running) backend.setLayoutValue("timelineScale", pixelsPerFrame)

    function rowAt(y) {
        return videoPane.rowAt(y) || audioPane.rowAt(y)
    }
    function showGhost(row, begin, width, label, allowed) {
        dragGhost.x = root.xOf(begin)
        dragGhost.y = row ? row.mapToItem(body, 0, 0).y : ruler.height
        dragGhost.width = width
        dragGhost.height = row ? row.height - 2 : 24
        dragGhost.allowed = allowed
        dragGhost.label = label
        dragGhost.shown = true
    }
    function previewAsset(x, y, label) {
        const row = rowAt(y)
        const frame = frameAt(x)
        const allowed = x >= nameWidth && !!row && !row.modelData.locked
        showGhost(row, frame, 100, label, allowed)
        return allowed ? {frame: frame, trackId: row.modelData.trackId} : null
    }
    function previewAssetDrag(scenePosition, alias) {
        const point = body.mapFromItem(null, scenePosition.x, scenePosition.y)
        if (point.x < 0 || point.y < 0 || point.x >= body.width || point.y >= body.height) {
            cancelAssetDrag()
            return null
        }
        return previewAsset(point.x, point.y, alias)
    }
    function finishAssetDrag(scenePosition, assetId, alias) {
        const target = previewAssetDrag(scenePosition, alias)
        cancelAssetDrag()
        if (target) Qt.callLater(function() {
            if (backend.dropOnTimeline(assetId, target.frame, target.trackId)) backend.activateMonitor("program")
        })
    }
    function cancelAssetDrag() { dragGhost.shown = false }

    function previewClip(control, mouse, edge) {
        const point = control.mapToItem(body, mouse.x, mouse.y)
        const delta = frameAt(point.x) - control.pressFrame
        const clip = control.gestureClip
        const duration = clip.timeline.end - clip.timeline.begin
        const begin = edge === "out" ? clip.timeline.begin
            : Math.max(0, Math.min(edge === "in" ? clip.timeline.end - 1 : Infinity, clip.timeline.begin + delta))
        const end = edge === "in" ? clip.timeline.end
            : edge === "out" ? Math.max(begin + 1, clip.timeline.end + delta) : begin + duration
        const origin = control.originRow
        const row = edge === "move" ? rowAt(point.y) : origin
        const track = row ? row.modelData : null
        const allowed = point.x >= nameWidth && !!track && !track.locked && track.kind === origin.modelData.kind
        showGhost(row, begin, Math.max(4, (end - begin) * pixelsPerFrame), control.dragLabel, allowed)
        return {begin: begin, end: end, track: track, allowed: allowed}
    }

    component ClipDragArea: MouseArea {
        id: gesture
        property string edge: "move"
        required property var gestureClip
        required property Item originRow
        property int pressFrame
        property point pressPoint
        property bool hasMoved: false
        property string dragLabel
        hoverEnabled: true
        cursorShape: edge === "move" ? (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor) : Qt.SizeHorCursor
        preventStealing: true
        acceptedButtons: Qt.LeftButton
        onPressed: function(mouse) {
            pressPoint = mapToItem(body, mouse.x, mouse.y)
            pressFrame = root.frameAt(pressPoint.x)
            hasMoved = false
            dragLabel = backend.assetAlias(gestureClip.assetVersionId)
            backend.selectClip(gestureClip.clipId)
            backend.activateMonitor("program")
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            const point = mapToItem(body, mouse.x, mouse.y)
            hasMoved = hasMoved || Math.abs(point.x - pressPoint.x) >= 4 || Math.abs(point.y - pressPoint.y) >= 4
            if (hasMoved) root.previewClip(gesture, mouse, edge)
        }
        onReleased: function(mouse) {
            if (!hasMoved) return
            const target = root.previewClip(gesture, mouse, edge)
            dragGhost.shown = false
            if (!target.allowed) return
            const clipId = gestureClip.clipId
            if (edge === "move") {
                if (target.begin !== gestureClip.timeline.begin || target.track.trackId !== gestureClip.trackId) {
                    Qt.callLater(function() {
                        backend.selectClip(clipId)
                        backend.moveSelected(target.begin, target.track.trackId)
                    })
                }
            } else if (target.begin !== gestureClip.timeline.begin || target.end !== gestureClip.timeline.end) {
                Qt.callLater(function() {
                    backend.selectClip(clipId)
                    backend.trimSelected(target.begin, target.end)
                })
            }
        }
        onCanceled: dragGhost.shown = false
    }


    component TrackPane: Flickable {
        id: pane
        required property var tracks
        required property bool video
        anchors.fill: parent
        clip: true
        interactive: false
        contentWidth: width
        contentHeight: rows.y + rows.height
        readonly property real maxY: Math.max(0, contentHeight - height)

        function panTo(y) { contentY = Math.max(0, Math.min(maxY, y)) }
        onMaxYChanged: {
            if (video) contentY = maxY
            else panTo(contentY)
        }
        function rowAt(bodyY) {
            const position = mapFromItem(body, 0, bodyY)
            if (position.y < 0 || position.y >= height) return null
            const rowY = rows.mapFromItem(body, 0, bodyY).y
            return rows.childAt(1, rowY)
        }

        Column {
            id: rows
            width: pane.width
            y: pane.video ? Math.max(0, pane.height - height) : 0
            Repeater {
                model: pane.tracks
                delegate: Rectangle {
                    id: trackRow
                    required property var modelData
                    objectName: "timelineTrack." + modelData.trackId
                    width: rows.width
                    height: root.trackHeights[modelData.trackId] ?? 46
                    color: modelData.locked ? backend.displaySkin.bgLocked : backend.displaySkin.bgTrack

                    Item {
                        x: root.nameWidth
                        width: Math.max(0, trackRow.width - x)
                        height: parent.height
                        clip: true
                        MouseArea {
                            anchors.fill: parent
                            onClicked: function(mouse) {
                                backend.activateMonitor("program")
                                backend.scrubMonitor(true, root.frameAt(mapToItem(body, mouse.x, mouse.y).x))
                            }
                        }
                        Item {
                            x: -root.scrollX
                            width: parent.width + root.scrollX
                            height: parent.height
                            Repeater {
                                model: trackRow.modelData.clips || []
                                delegate: Rectangle {
                                    id: clipRect
                                    required property var modelData
                                    readonly property var clipData: modelData
                                    x: clipRect.clipData.timeline.begin * root.pixelsPerFrame
                                    y: 3
                                    width: Math.max(8, (clipRect.clipData.timeline.end - clipRect.clipData.timeline.begin) * root.pixelsPerFrame)
                                    height: trackRow.height - 6
                                    readonly property bool selected: backend.selectedClipId === clipRect.clipData.clipId
                                    readonly property bool audioClip: trackRow.modelData.kind === "audio"
                                    color: selected ? backend.displaySkin.clipSelected : (audioClip ? backend.displaySkin.clipAudio : backend.displaySkin.clipVideo)
                                    border.color: backend.displaySkin.clipBorder
                                    border.width: backend.selectedClipId === clipRect.clipData.clipId ? 1 : 0
                                    readonly property int previewWidth: Math.max(96, Math.min(480,
                                        (clipData.timeline.end - clipData.timeline.begin) * 2))
                                    Image {
                                        id: clipPreview
                                        objectName: "clipPreview"
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        fillMode: Image.Stretch
                                        asynchronous: true
                                        cache: false
                                        source: backend.clipPreviewUrl(clipRect.clipData.clipId, clipRect.previewWidth, 42)
                                    }
                                    Rectangle {
                                        anchors.centerIn: parent
                                        width: Math.min(parent.width - 2, clipLabel.implicitWidth + 8)
                                        height: clipLabel.implicitHeight + 2
                                        radius: 2
                                        color: clipRect.color
                                        clip: true
                                        Text {
                                            id: clipLabel
                                            anchors.fill: parent
                                            anchors.margins: 1
                                            horizontalAlignment: Text.AlignHCenter
                                            text: String((clipRect.clipData.assetVersionId ? backend.assetAlias(clipRect.clipData.assetVersionId) : "") || clipRect.clipData.clipId || "")
                                            color: clipRect.selected ? backend.displaySkin.clipSelectedText
                                                                       : (clipRect.audioClip ? backend.displaySkin.clipAudioText : backend.displaySkin.clipVideoText)
                                            font.pixelSize: 9
                                            elide: Text.ElideRight
                                        }
                                    }
                                    ClipDragArea {
                                        anchors.fill: parent
                                        anchors.leftMargin: 6
                                        anchors.rightMargin: 6
                                        gestureClip: clipRect.clipData
                                        originRow: trackRow
                                    }
                                    ClipDragArea {
                                        width: 6
                                        height: parent.height
                                        anchors.left: parent.left
                                        cursorShape: Qt.SizeHorCursor
                                        edge: "in"
                                        gestureClip: clipRect.clipData
                                        originRow: trackRow
                                    }
                                    ClipDragArea {
                                        width: 6
                                        height: parent.height
                                        anchors.right: parent.right
                                        cursorShape: Qt.SizeHorCursor
                                        edge: "out"
                                        gestureClip: clipRect.clipData
                                        originRow: trackRow
                                    }
                                }
                            }
                        }
                    }
                    Rectangle {
                        width: root.nameWidth
                        height: parent.height
                        color: backend.displaySkin.bgTrackName
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            x: 6
                            color: backend.displaySkin.text
                            font.pixelSize: 11
                            text: trackRow.modelData.trackId + (trackRow.modelData.muted ? " M" : "") + (trackRow.modelData.locked ? " L" : "")
                        }
                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.RightButton | Qt.LeftButton
                            onClicked: function(mouse) {
                                const track = trackRow.modelData
                                if (mouse.button === Qt.RightButton) backend.setTrackLocked(track.trackId, !track.locked)
                                else backend.setTrackMuted(track.trackId, !track.muted)
                            }
                        }
                    }
                    Rectangle {
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: pane.video ? parent.top : undefined
                        anchors.bottom: pane.video ? undefined : parent.bottom
                        height: 1
                        color: backend.displaySkin.border
                        MouseArea {
                            objectName: "timelineTrackResize." + trackRow.modelData.trackId
                            anchors.fill: parent
                            anchors.topMargin: pane.video ? 0 : -4
                            anchors.bottomMargin: pane.video ? -4 : 0
                            cursorShape: Qt.SizeVerCursor
                            property real startY
                            property real startHeight
                            onPressed: function(mouse) {
                                startY = mapToItem(body, 0, mouse.y).y
                                startHeight = trackRow.height
                            }
                            onPositionChanged: function(mouse) {
                                if (!pressed) return
                                const dy = mapToItem(body, 0, mouse.y).y - startY
                                root.resizeTrack(trackRow.modelData.trackId, startHeight + (pane.video ? -dy : dy))
                            }
                            onReleased: backend.setLayoutValue("trackHeight." + trackRow.modelData.trackId, trackRow.height)
                            onCanceled: root.resizeTrack(trackRow.modelData.trackId, startHeight)
                        }
                    }
                }
            }
        }
    }

    Column {
        anchors.fill: parent
        Item {
            id: timelineHead
            objectName: "timelineHead"
            width: parent.width
            height: headWrap.singleRow ? Math.max(44, Math.max(titleTools.height, Math.max(clipProperties.implicitHeight, zoomCluster.height)) + 14) : (Math.max(titleTools.height, zoomCluster.height) + clipProperties.implicitHeight + 22)
            Rectangle { anchors.fill: parent; color: backend.displaySkin.bgRaised }
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: backend.displaySkin.border }

            Item {
                id: headWrap
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.leftMargin: 12
                anchors.rightMargin: 12

                property int gap: 12
                property bool singleRow: width >= (titleTools.width + clipProperties.implicitWidth + zoomCluster.width + gap * 2 + 8)

                Row {
                    id: titleTools
                    spacing: 12
                    anchors.verticalCenter: headWrap.singleRow ? parent.verticalCenter : undefined
                    y: headWrap.singleRow ? 0 : Math.max(0, (Math.max(height, zoomCluster.height) - height) / 2)
                    Text {
                        text: "剪辑时间线"
                        color: backend.displaySkin.text
                        font.pixelSize: 16
                        font.bold: true
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Row {
                        id: editToolbar
                        objectName: "editToolbar"
                        spacing: 4
                        anchors.verticalCenter: parent.verticalCenter
                        MdButton { objectName: "mdButton"; actionId: "edit.undo"; flat: true; text: "撤销"; pixelSize: 12; tooltipText: "撤销 Ctrl+Z"; onClicked: backend.invokeAction("edit.undo") }
                        MdButton { objectName: "mdButton"; actionId: "edit.redo"; flat: true; text: "重做"; pixelSize: 12; tooltipText: "重做 Ctrl+Shift+Z"; onClicked: backend.invokeAction("edit.redo") }
                        Rectangle { width: 1; height: 18; color: backend.displaySkin.border; anchors.verticalCenter: parent.verticalCenter }
                        MdButton { objectName: "mdButton"; actionId: "edit.split"; flat: true; text: "分割"; pixelSize: 12; tooltipText: "在播放头分割 Ctrl+B"; onClicked: backend.invokeAction("edit.split") }
                        MdButton { objectName: "mdButton"; actionId: "edit.rippleDelete"; flat: true; text: "波纹删除"; pixelSize: 12; tooltipText: "波纹删除 Shift+Backspace"; onClicked: backend.invokeAction("edit.rippleDelete") }
                        MdButton { objectName: "mdButton"; actionId: "edit.unlink"; flat: true; text: "解绑"; pixelSize: 12; tooltipText: "解除音画关联 Ctrl+U"; onClicked: backend.invokeAction("edit.unlink") }
                    }
                }

                MdInspector {
                    id: clipProperties
                    objectName: "inspector"
                    showDivider: headWrap.singleRow
                    x: headWrap.singleRow ? (titleTools.width + headWrap.gap) : 0
                    y: headWrap.singleRow ? Math.max(0, (parent.height - implicitHeight) / 2) : (Math.max(titleTools.height, zoomCluster.height) + 4)
                    width: headWrap.singleRow ? Math.max(implicitWidth, Math.min(implicitWidth + 8, zoomCluster.x - x - 8)) : parent.width
                    height: implicitHeight
                }

                Row {
                    id: zoomCluster
                    objectName: "zoomCluster"
                    spacing: 4
                    anchors.right: parent.right
                    anchors.verticalCenter: headWrap.singleRow ? parent.verticalCenter : undefined
                    y: headWrap.singleRow ? 0 : Math.max(0, (Math.max(titleTools.height, height) - height) / 2)
                    MdButton { objectName: "mdButton"; actionId: "track.addVideo"; text: "＋ 轨道"; pixelSize: 12; implicitHeight: 24; tooltipText: "添加视频轨"; onClicked: backend.addVideoTrack() }
                    MdButton { objectName: "mdButton"; actionId: "track.addAudio"; flat: true; text: "＋ 音轨"; pixelSize: 12; implicitHeight: 24; onClicked: backend.addAudioTrack() }
                    MdButton { flat: true; text: "−"; pixelSize: 12; implicitWidth: 24; implicitHeight: 24; tooltipText: "缩小时间线"; onClicked: { root.zoomAt(root.pixelsPerFrame - 0.15, root.nameWidth) } }
                    Slider {
                        id: zoom
                        width: 70
                        implicitWidth: 70
                        from: 0.15
                        to: 8
                        value: root.pixelsPerFrame
                        anchors.verticalCenter: parent.verticalCenter
                        onMoved: { root.zoomAt(value, root.nameWidth) }
                    }
                    MdButton { flat: true; text: "＋"; pixelSize: 12; implicitWidth: 24; implicitHeight: 24; tooltipText: "放大时间线"; onClicked: { root.zoomAt(root.pixelsPerFrame + 0.15, root.nameWidth) } }
                }
            }
        }


        Item {
            id: body
            width: parent.width
            height: Math.max(0, parent.height - timelineHead.height)
            clip: true

            MdSplit {
                id: trackSplit
                objectName: "timelineTrackSplit"
                anchors.fill: parent
                anchors.topMargin: ruler.height
                vertical: true
                minFirst: 18
                minSecond: 18
                ratio: Number(backend.layoutValue("timelineTrackSplit", defaultRatio))
                defaultRatio: 0.52
                handleColor: backend.displaySkin.border
                onResizeFinished: backend.setLayoutValue("timelineTrackSplit", ratio)
                topItem: TrackPane { id: videoPane; tracks: root.videoTracks; video: true }
                bottomItem: TrackPane { id: audioPane; tracks: root.audioTracks; video: false }
            }

            MdDragGhost {
                id: dragGhost
                objectName: "timelineDragGhost"
                z: 1
            }
            Item {
                anchors.fill: parent
                anchors.leftMargin: root.nameWidth
                clip: true
                z: 2
                readonly property real playheadX: root.xOf(backend.playhead) - root.nameWidth
                Rectangle {
                    objectName: "timelinePlayhead"
                    x: Math.round(parent.playheadX) - width / 2
                    y: ruler.height - 2
                    width: 2
                    height: body.height - y
                    color: backend.displaySkin.playhead
                }
            }

            Rectangle {
                id: ruler
                objectName: "timelineRuler"
                width: parent.width
                height: 14
                color: backend.displaySkin.bgRaised
                z: 3
                Canvas {
                    id: ticks
                    anchors.fill: parent
                    anchors.leftMargin: root.nameWidth
                    property real offset: root.scrollX
                    property real zoomScale: root.pixelsPerFrame
                    property real fps: root.frameRate
                    property color minorColor: backend.displaySkin.border
                    property color majorColor: backend.displaySkin.textMuted
                    onOffsetChanged: requestPaint()
                    onZoomScaleChanged: requestPaint()
                    onFpsChanged: requestPaint()
                    onMinorColorChanged: requestPaint()
                    onMajorColorChanged: requestPaint()
                    onWidthChanged: requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        const first = Math.max(0, Math.floor(offset / zoomScale))
                        const last = Math.ceil((offset + width) / zoomScale)
                        const step = Math.max(1, Math.ceil(2 / zoomScale))
                        ctx.fillStyle = minorColor
                        for (let f = Math.ceil(first / step) * step; f <= last; f += step)
                            ctx.fillRect(Math.round(f * zoomScale - offset), height - 4, 1, 4)
                        ctx.fillStyle = majorColor
                        const secondsStep = Math.max(1, Math.ceil(5 / (zoomScale * fps)))
                        for (let second = Math.floor(first / fps / secondsStep) * secondsStep;
                             second <= Math.ceil(last / fps); second += secondsStep) {
                            const frame = Math.round(second * fps)
                            ctx.fillRect(Math.round(frame * zoomScale - offset), 1, 1, height - 1)
                        }
                    }
                }
                Canvas {
                    id: pointer
                    objectName: "timelinePlayheadPointer"
                    property color ink: backend.displaySkin.playhead
                    width: 12
                    height: ruler.height
                    x: Math.round(root.xOf(backend.playhead)) - width / 2
                    visible: x + width / 2 >= root.nameWidth && x + width / 2 < ruler.width
                    onInkChanged: requestPaint()
                    onVisibleChanged: if (visible) requestPaint()
                    onPaint: {
                        const ctx = getContext("2d")
                        ctx.clearRect(0, 0, width, height)
                        ctx.fillStyle = ink
                        ctx.beginPath()
                        ctx.moveTo(0, 0)
                        ctx.lineTo(width, 0)
                        ctx.lineTo(width / 2, height)
                        ctx.closePath()
                        ctx.fill()
                    }
                }
                MouseArea {
                    anchors.fill: parent
                    anchors.leftMargin: root.nameWidth
                    hoverEnabled: true
                    cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    function seek(mouse, dragging) { backend.scrubMonitor(true, root.frameAt(x + mouse.x), dragging) }
                    onPressed: function(mouse) { backend.activateMonitor("program"); seek(mouse, true) }
                    onPositionChanged: function(mouse) { if (pressed) seek(mouse, true) }
                    onReleased: function(mouse) { seek(mouse, false) }
                    onCanceled: backend.scrubMonitor(true, backend.playhead)
                }
            }

            MouseArea {
                id: pan
                objectName: "timelinePan"
                anchors.fill: parent
                z: 5
                acceptedButtons: Qt.MiddleButton
                onPressedChanged: { if (pressed) cursorShape = Qt.ClosedHandCursor; else cursorShape = undefined }
                property point start
                property real startX
                property real startY
                property Item pane
                onPressed: function(mouse) {
                    start = Qt.point(mouse.x, mouse.y)
                    startX = root.scrollX
                    pane = mouse.y < audioPane.mapToItem(body, 0, 0).y ? videoPane : audioPane
                    startY = pane.contentY
                }
                onPositionChanged: function(mouse) {
                    if (!pressed) return
                    root.panTo(startX + start.x - mouse.x)
                    pane.panTo(startY + start.y - mouse.y)
                }
            }

            WheelHandler {
                acceptedModifiers: Qt.NoModifier
                onWheel: function(event) {
                    root.zoomAt(root.pixelsPerFrame * (event.angleDelta.y > 0 ? 1.15 : 0.87), event.x)
                    event.accepted = true
                }
            }
            WheelHandler {
                acceptedModifiers: Qt.ShiftModifier
                onWheel: function(event) {
                    const row = root.rowAt(event.y)
                    if (row) {
                        const id = row.modelData.trackId
                        root.resizeTrack(id, row.height + (event.angleDelta.y > 0 ? 4 : -4))
                        backend.setLayoutValue("trackHeight." + id, row.height)
                    }
                    event.accepted = true
                }
            }

            DropArea {
                objectName: "timelineDrop"
                anchors.fill: parent
                keys: ["text/uri-list"]
                onEntered: function(drop) { root.previewAsset(drop.x, drop.y, "") }
                onPositionChanged: function(drop) { root.previewAsset(drop.x, drop.y, "") }
                onExited: root.cancelAssetDrag()
                onDropped: function(drop) {
                    const target = root.previewAsset(drop.x, drop.y, "")
                    root.cancelAssetDrag()
                    if (!target || !drop.hasUrls) return
                    const urls = Array.from(drop.urls)
                    drop.acceptProposedAction()
                    Qt.callLater(function() {
                        if (backend.importAndDropUrls(urls, target.frame, target.trackId)) backend.activateMonitor("program")
                    })
                }
            }

            MouseArea {
                id: nameResize
                objectName: "timelineNameResize"
                x: root.nameWidth - width
                width: 6
                height: body.height
                cursorShape: Qt.SizeHorCursor
                z: 4
                onDoubleClicked: {
                    root.nameWidth = 88
                    backend.setLayoutValue("trackNameWidth", 88)
                }
                onPositionChanged: function(mouse) {
                    if (pressed) root.nameWidth = Math.max(56, Math.min(200, Math.round(mapToItem(body, mouse.x, 0).x)))
                }
                onReleased: backend.setLayoutValue("trackNameWidth", root.nameWidth)
            }
        }
    }
}
