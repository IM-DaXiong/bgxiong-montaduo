import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo
Rectangle {
    id: root
    objectName: "timeline"
    color: backend.displaySkin.bg
    border.width: (backend.agentRunActive && backend.agentFollowLive) ? 2 : 0
    border.color: backend.displaySkin.accentFill
    property var seq: ({})
    property real scale: Number(backend.layoutValue("timelineScale", 0.8))
    property int nameWidth: Number(backend.layoutValue("trackNameWidth", 132))
    property int trackHeight: Number(backend.layoutValue("trackHeight", 46))
    property int headerHeight: 28
    property int layoutTick: 0
    readonly property int lastFrame: tracks().reduce((end, track) =>
        (track.clips || []).reduce((trackEnd, clip) => Math.max(trackEnd, clip.timeline.end), end), 0)

    function reload() {
        try { seq = JSON.parse(backend.sequenceJson || "{}") } catch (e) { seq = {} }
    }
    function tracks() { return (seq.videoTracks || []).concat(seq.audioTracks || []) }
    function frameAt(x) { return Math.max(0, Math.round((x - nameWidth) / Math.max(0.05, scale))) }
    function xOf(frame) { return nameWidth + frame * scale }
    readonly property var trackHeights: {
        void root.layoutTick
        const heights = Object.create(null)
        for (const track of tracks()) {
            const height = Number(backend.layoutValue("trackHeight." + track.trackId, root.trackHeight))
            heights[track.trackId] = Math.max(18, Math.min(120, height || root.trackHeight))
        }
        return heights
    }
    function heightOf(trackId) { return trackHeights[trackId] ?? trackHeight }
    function yOfTrack(index) {
        var ts = tracks()
        var y = headerHeight
        for (var i = 0; i < index && i < ts.length; i++) y += heightOf(ts[i].trackId)
        return y
    }
    function trackIndexAt(y) {
        var ts = tracks()
        var acc = headerHeight
        for (var i = 0; i < ts.length; i++) {
            var h = heightOf(ts[i].trackId)
            if (y >= acc && y < acc + h) return i
            acc += h
        }
        return -1
    }

    function previewAssetDrag(scenePosition, alias) {
        const position = flick.mapFromItem(null, scenePosition.x, scenePosition.y)
        if (position.x < 0 || position.y < 0 || position.x >= flick.width || position.y >= flick.height) {
            cancelAssetDrag()
            return null
        }
        const content = flick.contentItem.mapFromItem(null, scenePosition.x, scenePosition.y)
        return flick.previewAsset(content.x, content.y, alias)
    }

    function finishAssetDrag(scenePosition, assetId, alias) {
        const target = previewAssetDrag(scenePosition, alias)
        cancelAssetDrag()
        if (target) Qt.callLater(function() {
            if (backend.dropOnTimeline(assetId, target.frame, target.trackId)) backend.activateMonitor("program")
        })
    }

    function cancelAssetDrag() { dragGhost.shown = false }

    Connections { target: backend; function onProjectChanged() { root.reload() } }
    Component.onCompleted: reload()

    Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 2; color: backend.displaySkin.border; z: 8 }

    Column {
        anchors.fill: parent
        anchors.margins: 0
        spacing: 0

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
                    MdButton { flat: true; text: "−"; pixelSize: 12; implicitWidth: 24; implicitHeight: 24; tooltipText: "缩小时间线"; onClicked: { root.scale = Math.max(0.65, root.scale - 0.15); backend.setLayoutValue("timelineScale", root.scale) } }
                    Slider {
                        id: zoom
                        width: 70
                        implicitWidth: 70
                        from: 0.65
                        to: 6
                        value: root.scale
                        anchors.verticalCenter: parent.verticalCenter
                        onMoved: { root.scale = value; backend.setLayoutValue("timelineScale", root.scale) }
                    }
                    MdButton { flat: true; text: "＋"; pixelSize: 12; implicitWidth: 24; implicitHeight: 24; tooltipText: "放大时间线"; onClicked: { root.scale = Math.min(6, root.scale + 0.15); backend.setLayoutValue("timelineScale", root.scale) } }
                }
            }
        }

        Flickable {
            id: flick
            width: parent.width
            height: parent.height - timelineHead.height
            clip: true
            contentWidth: Math.max(width, xOf(Math.max(200, root.lastFrame)))
            contentHeight: {
                var h = headerHeight + 8
                var ts = root.tracks()
                void(root.layoutTick)
                for (var i = 0; i < ts.length; i++) h += root.heightOf(ts[i].trackId)
                return h
            }
            boundsBehavior: Flickable.StopAtBounds
            flickableDirection: Flickable.HorizontalFlick

            function previewAsset(x, y, label) {
                const index = root.trackIndexAt(y)
                const track = root.tracks()[index]
                const frame = root.frameAt(x)
                dragGhost.x = root.xOf(frame)
                dragGhost.y = root.yOfTrack(Math.max(0, index))
                dragGhost.width = 100
                dragGhost.height = track ? root.heightOf(track.trackId) - 2 : 24
                dragGhost.allowed = x >= root.nameWidth && !!track && !track.locked
                dragGhost.label = label
                dragGhost.shown = true
                return dragGhost.allowed ? {frame: frame, trackId: track.trackId} : null
            }

            function previewClip(control, mouse, edge) {
                const point = control.mapToItem(flick.contentItem, mouse.x, mouse.y)
                const delta = root.frameAt(point.x) - control.pressFrame
                const clip = control.gestureClip
                const duration = clip.timeline.end - clip.timeline.begin
                const begin = edge === "out" ? clip.timeline.begin
                    : Math.max(0, Math.min(edge === "in" ? clip.timeline.end - 1 : Infinity, clip.timeline.begin + delta))
                const end = edge === "in" ? clip.timeline.end
                    : edge === "out" ? Math.max(begin + 1, clip.timeline.end + delta) : begin + duration
                const index = edge === "move" ? root.trackIndexAt(point.y)
                    : root.tracks().findIndex(track => track.trackId === clip.trackId)
                const track = root.tracks()[index]
                dragGhost.x = root.xOf(begin)
                dragGhost.y = root.yOfTrack(Math.max(0, index))
                dragGhost.width = Math.max(4, (end - begin) * root.scale)
                dragGhost.height = track ? root.heightOf(track.trackId) - 2 : 24
                dragGhost.allowed = !!track && !track.locked
                    && (edge !== "move" || (index < (root.seq.videoTracks || []).length) === control.videoTrack)
                dragGhost.label = control.dragLabel
                dragGhost.shown = true
                return { begin: begin, end: end, track: track, allowed: dragGhost.allowed }
            }

            component ClipDragArea: MouseArea {
                id: gesture
                property string edge: "move"
                required property var gestureClip
                required property bool videoTrack
                property int pressFrame
                property point pressPoint
                property bool hasMoved: false
                property string dragLabel
                hoverEnabled: true
                cursorShape: edge === "move" ? (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor) : Qt.SizeHorCursor
                preventStealing: true
                acceptedButtons: Qt.LeftButton
                onPressed: function(mouse) {
                    pressPoint = mapToItem(flick, mouse.x, mouse.y)
                    pressFrame = root.frameAt(mapToItem(flick.contentItem, mouse.x, mouse.y).x)
                    hasMoved = false
                    dragLabel = backend.assetAlias(gestureClip.assetVersionId)
                    backend.selectClip(gestureClip.clipId)
                    backend.activateMonitor("program")
                }
                onPositionChanged: function(mouse) {
                    if (!pressed) return
                    const point = mapToItem(flick, mouse.x, mouse.y)
                    hasMoved = hasMoved || Math.abs(point.x - pressPoint.x) >= 4 || Math.abs(point.y - pressPoint.y) >= 4
                    if (hasMoved) flick.previewClip(gesture, mouse, edge)
                }
                onReleased: function(mouse) {
                    if (!hasMoved) return
                    const target = flick.previewClip(gesture, mouse, edge)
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

            MdDragGhost { id: dragGhost; objectName: "timelineDragGhost"; z: 9 }

            Repeater {
                model: root.tracks()
                delegate: Rectangle {
                    id: trackRow
                    required property var modelData
                    required property int index
                    y: root.yOfTrack(index)
                    width: Math.max(flick.width, flick.contentWidth)
                    height: root.heightOf(modelData.trackId) - 2
                    color: modelData.locked ? backend.displaySkin.bgLocked : backend.displaySkin.bgTrack
                    Rectangle {
                        id: nameCol
                        width: root.nameWidth
                        height: parent.height
                        color: backend.displaySkin.bgTrackName
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            x: 6
                            color: backend.displaySkin.text
                            font.pixelSize: 11
                            text: (modelData.trackId || "") + (modelData.muted ? " M" : "") + (modelData.locked ? " L" : "")
                        }
                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.RightButton | Qt.LeftButton
                            onClicked: function(m) {
                                if (m.button === Qt.RightButton) backend.setTrackLocked(modelData.trackId, !modelData.locked)
                                else backend.setTrackMuted(modelData.trackId, !modelData.muted)
                            }
                        }
                    }
                    Repeater {
                        model: modelData.clips || []
                        delegate: Rectangle {
                            id: clipRect
                            required property var modelData
                            readonly property var clipData: modelData
                            x: root.xOf(clipRect.clipData.timeline.begin)
                            y: 3
                            width: Math.max(8, (clipRect.clipData.timeline.end - clipRect.clipData.timeline.begin) * root.scale)
                            height: trackRow.height - 6
                            readonly property bool selected: backend.selectedClipId === clipRect.clipData.clipId
                            readonly property bool audioClip: trackRow.modelData.kind === "audio"
                            color: selected ? backend.displaySkin.clipSelected : (audioClip ? backend.displaySkin.clipAudio : backend.displaySkin.clipVideo)
                            border.color: backend.displaySkin.clipBorder
                            border.width: backend.selectedClipId === clipRect.clipData.clipId ? 1 : 0
                            Image {
                                id: clipPreview
                                objectName: "clipPreview"
                                anchors.fill: parent
                                anchors.margins: 1
                                fillMode: Image.Stretch
                                asynchronous: true
                                cache: false
                                source: (width > 4 && height > 4) ? backend.clipPreviewUrl(clipRect.clipData.clipId, Math.round(width), Math.round(height)) : ""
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
                                videoTrack: !clipRect.audioClip
                            }
                            ClipDragArea {
                                width: 6
                                height: parent.height
                                anchors.left: parent.left
                                cursorShape: Qt.SizeHorCursor
                                edge: "in"
                                gestureClip: clipRect.clipData
                                videoTrack: !clipRect.audioClip
                            }
                            ClipDragArea {
                                width: 6
                                height: parent.height
                                anchors.right: parent.right
                                cursorShape: Qt.SizeHorCursor
                                edge: "out"
                                gestureClip: clipRect.clipData
                                videoTrack: !clipRect.audioClip
                            }
                        }
                    }
                }
            }

            Rectangle {
                width: 2
                height: flick.contentHeight
                color: backend.displaySkin.playhead
                x: root.xOf(backend.playhead)
                z: 5
            }

            Rectangle {
                id: ruler
                objectName: "timelineRuler"
                x: 0
                y: 0
                z: 6
                width: Math.max(flick.width, flick.contentWidth)
                height: root.headerHeight
                color: backend.displaySkin.bgRaised
                Canvas {
                    id: rulerCanvas
                    Connections { target: backend; function onSkinChanged() { rulerCanvas.requestPaint() } }
                    anchors.fill: parent
                    onPaint: {
                        var ctx = getContext("2d")
                        ctx.reset()
                        ctx.fillStyle = backend.displaySkin.bgRaised
                        ctx.fillRect(0, 0, width, height)
                        ctx.strokeStyle = backend.displaySkin.textMuted
                        ctx.fillStyle = backend.displaySkin.textMuted
                        ctx.font = "10px sans-serif"
                        var start = Math.max(0, Math.floor((-8) / Math.max(0.05, root.scale)))
                        var end = Math.ceil((width) / Math.max(0.05, root.scale))
                        var step = 24
                        if (root.scale < 0.4) step = 48
                        if (root.scale < 0.2) step = 96
                        for (var f = Math.floor(start / step) * step; f <= end; f += step) {
                            var x = root.xOf(f)
                            ctx.beginPath()
                            ctx.moveTo(x + 0.5, f % (step * 2) === 0 ? 0 : 8)
                            ctx.lineTo(x + 0.5, height)
                            ctx.stroke()
                            if (f % (step * 2) === 0) ctx.fillText(String(f), x + 3, 10)
                        }
                    }
                }
                Connections {
                    target: root
                    function onScaleChanged() { rulerCanvas.requestPaint() }
                    function onNameWidthChanged() { rulerCanvas.requestPaint() }
                }
                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    preventStealing: true
                    cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    onPressed: function(m) { backend.activateMonitor("program"); backend.scrubMonitor(true, root.frameAt(m.x)) }
                    onPositionChanged: function(m) { if (pressed) backend.scrubMonitor(true, root.frameAt(m.x)) }
                    onReleased: function(m) { backend.scrubMonitor(true, root.frameAt(m.x)) }
                }
            }
            MouseArea {
                anchors.fill: parent
                z: -1
                onClicked: function(m) { backend.activateMonitor("program"); backend.scrubMonitor(true, root.frameAt(m.x)) }
            }
            WheelHandler {
                acceptedModifiers: Qt.NoModifier
                onWheel: function(event) {
                    var anchor = root.frameAt(event.x)
                    var next = Math.max(0.15, Math.min(8, root.scale * (event.angleDelta.y > 0 ? 1.15 : 0.87)))
                    root.scale = next
                    backend.setLayoutValue("timelineScale", next); root.layoutTick++
                    flick.contentX = Math.max(0, root.xOf(anchor) - event.x)
                    event.accepted = true
                }
            }
            WheelHandler {
                acceptedModifiers: Qt.ShiftModifier
                onWheel: function(event) {
                    var i = root.trackIndexAt(event.y + flick.contentY)
                    var ts = root.tracks()
                    var key = "trackHeight"
                    var cur = root.trackHeight
                    if (i >= 0 && i < ts.length) {
                        key = "trackHeight." + (ts[i].trackId || "")
                        cur = root.heightOf(ts[i].trackId)
                    }
                    var h = Math.max(18, Math.min(120, cur + (event.angleDelta.y > 0 ? 4 : -4)))
                    if (i < 0) root.trackHeight = h
                    backend.setLayoutValue(key, h)
                    root.layoutTick++
                    event.accepted = true
                }
            }

            DropArea {
                id: timelineDrop
                objectName: "timelineDrop"
                anchors.fill: parent
                keys: ["text/uri-list"]
                onEntered: function(drop) { flick.previewAsset(drop.x, drop.y, "") }
                onPositionChanged: function(drop) { flick.previewAsset(drop.x, drop.y, "") }
                onExited: root.cancelAssetDrag()
                onDropped: function(drop) {
                    const target = flick.previewAsset(drop.x, drop.y, "")
                    root.cancelAssetDrag()
                    if (!target || !drop.hasUrls) return
                    const urls = Array.from(drop.urls)
                    drop.acceptProposedAction()
                    Qt.callLater(function() {
                        if (backend.importAndDropUrls(urls, target.frame, target.trackId)) backend.activateMonitor("program")
                    })
                }
            }

        }
    }

    MouseArea {
        id: nameResize
        objectName: "timelineNameResize"
        x: root.nameWidth + 4
        y: 24
        width: 6
        height: Math.max(20, parent.height - 28)
        cursorShape: Qt.SizeHorCursor
        z: 8
        onDoubleClicked: {
            root.nameWidth = 88
            backend.setLayoutValue("trackNameWidth", 88); root.layoutTick++
        }
        onPositionChanged: function(m) {
            if (!pressed) return
            var w = Math.max(56, Math.min(200, root.nameWidth + m.x))
            root.nameWidth = w
            backend.setLayoutValue("trackNameWidth", w); root.layoutTick++
        }
    }
}
