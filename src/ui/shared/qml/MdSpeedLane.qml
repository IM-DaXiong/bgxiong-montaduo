import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: lane
    objectName: "timelineSpeedLane"
    required property real nameWidth
    required property real pixelsPerFrame
    required property real scrollX
    property string clipId: ""

    property real laneHeight: Math.max(48, Math.min(240, Number(backend.layoutValue("speedLaneHeight", 96))))
    height: laneHeight
    onVisibleChanged: { if (visible) { laneHeight = Math.max(48, Math.min(240, Number(backend.layoutValue("speedLaneHeight", laneHeight)))); reloadDraft() } }
    color: "#1a1d24"

    property var draft: ({})
    property int selectedKeyIdx: -1
    property int selectedSegIdx: 0
    property bool draggingKey: false
    property int dragHandleSide: 0 // 0=none, 1=outHandle of selectedSegIdx, 2=inHandle of selectedSegIdx+1
    property var dragBackupCurve: null
    property string dragStatusText: ""

    function reloadDraft() {
        if (!clipId || clipId.length === 0) { draft = ({}); canvas.requestPaint(); return }
        try {
            const txt = backend.speedCurveDraft(clipId)
            draft = txt && txt.length > 2 ? JSON.parse(txt) : ({})
        } catch (e) { draft = ({}) }
        if (draft.keys && draft.keys.length > 1) {
            if (selectedSegIdx < 0 || selectedSegIdx >= draft.keys.length - 1) selectedSegIdx = 0
        } else {
            selectedSegIdx = 0
        }
        canvas.requestPaint()
    }

    onClipIdChanged: reloadDraft()
    onPixelsPerFrameChanged: canvas.requestPaint()
    onScrollXChanged: canvas.requestPaint()
    onLaneHeightChanged: canvas.requestPaint()

    Connections {
        target: backend
        function onProjectChanged() { lane.reloadDraft() }
        function onSelectionChanged() { lane.reloadDraft() }
        function onPlayheadChanged() { canvas.requestPaint() }
        function onSpeedDraftChanged(cid, jsonText) {
            if (cid !== lane.clipId) return
            try { lane.draft = JSON.parse(jsonText) } catch (e) {}
            canvas.requestPaint()
        }
    }

    function speedToY(v) {
        const padT = 10, padB = 14
        const h = Math.max(10, canvas.height - padT - padB)
        const clamped = Math.max(0.0, Math.min(2.0, v))
        return padT + h * (1.0 - clamped / 2.0)
    }

    function yToSpeed(y) {
        const padT = 10, padB = 14
        const h = Math.max(10, canvas.height - padT - padB)
        const frac = 1.0 - (y - padT) / h
        return Math.max(0.01, Math.min(2.0, frac * 2.0))
    }

    function relFrameToX(t) {
        const begin = draft.timelineBegin || 0
        return (begin + t) * lane.pixelsPerFrame - lane.scrollX
    }

    function xToRelFrame(x) {
        const begin = draft.timelineBegin || 0
        return (x + lane.scrollX) / Math.max(0.001, lane.pixelsPerFrame) - begin
    }

    function cloneCurveForEdit() {
        const keys = (draft.keys || []).map(function(k) {
            return {
                source: Number(k.source),
                speed: Number(k.speed),
                preset: k.preset || "linear",
                lastPreset: k.lastPreset || "linear",
                outHandle: { du: Number((k.outHandle && k.outHandle.du) || 0), dv: Number((k.outHandle && k.outHandle.dv) || 0) },
                inHandle: { du: Number((k.inHandle && k.inHandle.du) || 0), dv: Number((k.inHandle && k.inHandle.dv) || 0) }
            }
        })
        return {
            keys: keys,
            durationMode: draft.durationMode || "ripple",
            preservePitch: false,
            fixedDuration: Number(draft.currentDurationFrames || 0)
        }
    }

    function applyPreset(presetName) {
        const curve = cloneCurveForEdit()
        if (curve.keys.length < 2) return
        const idx = Math.max(0, Math.min(curve.keys.length - 2, selectedSegIdx))
        const a = curve.keys[idx], b = curve.keys[idx + 1]
        const du = b.source - a.source, dv = b.speed - a.speed
        a.preset = presetName
        if (presetName !== "custom") {
            a.lastPreset = presetName
            const third = du / 3.0
            if (presetName === "easeIn") { a.outHandle = {du: third, dv: 0}; b.inHandle = {du: 0, dv: 0} }
            else if (presetName === "easeOut") { a.outHandle = {du: 0, dv: 0}; b.inHandle = {du: -third, dv: 0} }
            else if (presetName === "easeInOut") { a.outHandle = {du: third, dv: 0}; b.inHandle = {du: -third, dv: 0} }
            else if (presetName === "hold") { a.outHandle = {du: 0, dv: 0}; b.inHandle = {du: 0, dv: 0} }
            else { a.outHandle = {du: third, dv: dv / 3.0}; b.inHandle = {du: -third, dv: -dv / 3.0} }
        }
        backend.setSpeedCurve(clipId, JSON.stringify(curve), false)
    }

    // Left track header
    Rectangle {
        id: headerBox
        width: lane.nameWidth
        height: parent.height
        color: "#20242e"
        border.color: "#2f3542"
        border.width: 1

        Column {
            anchors.fill: parent
            anchors.margins: 6
            spacing: 4

            Text {
                text: "速度"
                color: "#f59e0b"
                font.pixelSize: 12
                font.bold: true
            }
            MdButton {
                objectName: "speedLanePopupBtn"
                text: "弹出曲线"
                pixelSize: 11
                implicitHeight: 22
                width: Math.min(parent.width, 76)
                onClicked: backend.openCurveWindow("speed")
            }
            Text {
                visible: lane.height >= 76
                text: "高度可拖"
                color: "#4ade80"
                font.pixelSize: 10
            }
        }
    }

    // Right curve area
    Item {
        id: plotArea
        x: lane.nameWidth
        width: Math.max(0, lane.width - lane.nameWidth)
        height: lane.height - 5
        clip: true

        Canvas {
            id: canvas
            anchors.fill: parent
            onPaint: {
                const ctx = getContext("2d")
                ctx.clearRect(0, 0, width, height)

                // Horizontal grid & speed labels
                const levels = [2.0, 1.5, 1.0, 0.5, 0.25, 0.0]
                ctx.font = "10px sans-serif"
                for (let i = 0; i < levels.length; ++i) {
                    const y = lane.speedToY(levels[i])
                    ctx.strokeStyle = (levels[i] === 1.0) ? "rgba(255,255,255,0.22)" : "rgba(255,255,255,0.08)"
                    ctx.lineWidth = 1
                    ctx.beginPath()
                    ctx.moveTo(0, y)
                    ctx.lineTo(width, y)
                    ctx.stroke()

                    if (lane.height >= 64 || levels[i] === 2.0 || levels[i] === 1.0 || levels[i] === 0.0) {
                        ctx.fillStyle = "rgba(203,213,225,0.65)"
                        ctx.fillText(Math.round(levels[i] * 100) + "%", 4, y - 2)
                    }
                }

                if (!draft || !draft.clipId) return

                const xStart = lane.relFrameToX(0)
                const xEnd = lane.relFrameToX(draft.currentDurationFrames || 1)
                ctx.fillStyle = "rgba(59,130,246,0.08)"
                ctx.fillRect(xStart, 0, Math.max(1, xEnd - xStart), height)

                // Curve polyline
                const samples = draft.samples || []
                if (samples.length > 1) {
                    ctx.strokeStyle = "#f59e0b"
                    ctx.lineWidth = 2
                    ctx.beginPath()
                    for (let i = 0; i < samples.length; ++i) {
                        const sx = lane.relFrameToX(samples[i].t)
                        const sy = lane.speedToY(samples[i].v)
                        if (i === 0) ctx.moveTo(sx, sy)
                        else ctx.lineTo(sx, sy)
                    }
                    ctx.stroke()
                } else {
                    const y100 = lane.speedToY(1.0)
                    ctx.strokeStyle = "#f59e0b"
                    ctx.lineWidth = 2
                    ctx.beginPath()
                    ctx.moveTo(xStart, y100)
                    ctx.lineTo(xEnd, y100)
                    ctx.stroke()
                }

                // Draw Bezier handles for selected segment
                const keys = draft.keys || []
                if (keys.length >= 2 && lane.selectedSegIdx >= 0 && lane.selectedSegIdx + 1 < keys.length) {
                    const ka = keys[lane.selectedSegIdx]
                    const kb = keys[lane.selectedSegIdx + 1]
                    const xa = lane.relFrameToX(ka.timeline), ya = lane.speedToY(ka.speed)
                    const xb = lane.relFrameToX(kb.timeline), yb = lane.speedToY(kb.speed)
                    const duSrc = Math.max(0.001, kb.source - ka.source)
                    const dxPix = xb - xa

                    const hx1 = xa + ((ka.outHandle ? ka.outHandle.du : 0) / duSrc) * dxPix
                    const hy1 = lane.speedToY(ka.speed + (ka.outHandle ? ka.outHandle.dv : 0))
                    const hx2 = xb + ((kb.inHandle ? kb.inHandle.du : 0) / duSrc) * dxPix
                    const hy2 = lane.speedToY(kb.speed + (kb.inHandle ? kb.inHandle.dv : 0))

                    ctx.strokeStyle = "rgba(255,255,255,0.55)"
                    ctx.lineWidth = 1
                    ctx.beginPath(); ctx.moveTo(xa, ya); ctx.lineTo(hx1, hy1); ctx.stroke()
                    ctx.beginPath(); ctx.moveTo(xb, yb); ctx.lineTo(hx2, hy2); ctx.stroke()

                    for (const pt of [[hx1, hy1], [hx2, hy2]]) {
                        ctx.fillStyle = "#ffffff"
                        ctx.strokeStyle = "#3b82f6"
                        ctx.lineWidth = 1.5
                        ctx.beginPath()
                        ctx.arc(pt[0], pt[1], 4, 0, Math.PI * 2)
                        ctx.fill()
                        ctx.stroke()
                    }
                }

                // Draw orange diamond keyframes
                for (let i = 0; i < keys.length; ++i) {
                    const kx = lane.relFrameToX(keys[i].timeline)
                    const ky = lane.speedToY(keys[i].speed)
                    const r = (i === lane.selectedKeyIdx) ? 6 : 5
                    ctx.fillStyle = (i === lane.selectedKeyIdx) ? "#fbbf24" : "#f59e0b"
                    ctx.strokeStyle = (i === lane.selectedKeyIdx) ? "#ffffff" : "#1f2937"
                    ctx.lineWidth = 1.5
                    ctx.beginPath()
                    ctx.moveTo(kx, ky - r)
                    ctx.lineTo(kx + r, ky)
                    ctx.lineTo(kx, ky + r)
                    ctx.lineTo(kx - r, ky)
                    ctx.closePath()
                    ctx.fill()
                    ctx.stroke()
                }
            }
        }

        // Drag tooltip
        Rectangle {
            visible: lane.dragStatusText.length > 0
            x: 8; y: 4
            width: dragTipText.implicitWidth + 12
            height: 20
            radius: 4
            color: "#111827"
            border.color: "#f59e0b"
            Text {
                id: dragTipText
                anchors.centerIn: parent
                text: lane.dragStatusText
                color: "#fef3c7"
                font.pixelSize: 11
            }
        }

        MouseArea {
            id: plotMouse
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.RightButton
            preventStealing: true

            function hitTest(mx, my) {
                const keys = draft.keys || []
                // 1. Check Bezier handles of selected segment
                if (keys.length >= 2 && lane.selectedSegIdx >= 0 && lane.selectedSegIdx + 1 < keys.length) {
                    const ka = keys[lane.selectedSegIdx], kb = keys[lane.selectedSegIdx + 1]
                    const xa = lane.relFrameToX(ka.timeline), xb = lane.relFrameToX(kb.timeline)
                    const duSrc = Math.max(0.001, kb.source - ka.source), dxPix = xb - xa
                    const hx1 = xa + ((ka.outHandle ? ka.outHandle.du : 0) / duSrc) * dxPix
                    const hy1 = lane.speedToY(ka.speed + (ka.outHandle ? ka.outHandle.dv : 0))
                    if (Math.hypot(mx - hx1, my - hy1) <= 9) return { type: "outHandle", seg: lane.selectedSegIdx }
                    const hx2 = xb + ((kb.inHandle ? kb.inHandle.du : 0) / duSrc) * dxPix
                    const hy2 = lane.speedToY(kb.speed + (kb.inHandle ? kb.inHandle.dv : 0))
                    if (Math.hypot(mx - hx2, my - hy2) <= 9) return { type: "inHandle", seg: lane.selectedSegIdx }
                }
                // 2. Check keyframe diamonds
                for (let i = 0; i < keys.length; ++i) {
                    const kx = lane.relFrameToX(keys[i].timeline)
                    const ky = lane.speedToY(keys[i].speed)
                    if (Math.hypot(mx - kx, my - ky) <= 10) return { type: "key", idx: i }
                }
                // 3. Check segment
                for (let i = 0; i + 1 < keys.length; ++i) {
                    const xa = lane.relFrameToX(keys[i].timeline), xb = lane.relFrameToX(keys[i + 1].timeline)
                    if (mx >= xa && mx <= xb) return { type: "seg", seg: i }
                }
                return { type: "none" }
            }

            onDoubleClicked: backend.openCurveWindow("speed")

            onPressed: function(mouse) {
                const hit = hitTest(mouse.x, mouse.y)
                if (mouse.button === Qt.RightButton) {
                    if (hit.type === "seg") lane.selectedSegIdx = hit.seg
                    else if (hit.type === "key") {
                        lane.selectedKeyIdx = hit.idx
                        if (hit.idx + 1 < (draft.keys || []).length) lane.selectedSegIdx = hit.idx
                        else if (hit.idx > 0) lane.selectedSegIdx = hit.idx - 1
                    }
                    canvas.requestPaint()
                    segMenu.popup()
                    return
                }
                lane.dragBackupCurve = cloneCurveForEdit()
                if (hit.type === "key") {
                    lane.selectedKeyIdx = hit.idx
                    if (hit.idx + 1 < (draft.keys || []).length) lane.selectedSegIdx = hit.idx
                    else if (hit.idx > 0) lane.selectedSegIdx = hit.idx - 1
                    lane.draggingKey = true
                    lane.dragHandleSide = 0
                } else if (hit.type === "outHandle") {
                    lane.draggingKey = false
                    lane.dragHandleSide = 1
                } else if (hit.type === "inHandle") {
                    lane.draggingKey = false
                    lane.dragHandleSide = 2
                } else if (hit.type === "seg") {
                    lane.selectedSegIdx = hit.seg
                    lane.draggingKey = false
                    lane.dragHandleSide = 0
                }
                canvas.requestPaint()
            }

            onPositionChanged: function(mouse) {
                if (!pressed) return
                const curve = cloneCurveForEdit()
                if (lane.draggingKey && lane.selectedKeyIdx >= 0 && lane.selectedKeyIdx < curve.keys.length) {
                    const k = curve.keys[lane.selectedKeyIdx]
                    const relT = lane.xToRelFrame(mouse.x)
                    let newSrc = backend.speedTimelineToSource(clipId, relT)
                    const minSrc = lane.selectedKeyIdx > 0 ? curve.keys[lane.selectedKeyIdx - 1].source + 0.5 : (draft.sourceStartFrame || 0)
                    const maxSrc = lane.selectedKeyIdx + 1 < curve.keys.length ? curve.keys[lane.selectedKeyIdx + 1].source - 0.5 : (draft.sourceEndFrame || 100)
                    k.source = Math.max(minSrc, Math.min(maxSrc, newSrc))
                    k.speed = Math.round(lane.yToSpeed(mouse.y) * 100) / 100.0
                    lane.dragStatusText = Math.round(k.speed * 100) + "% · 源帧 " + k.source.toFixed(1)
                    backend.setSpeedCurve(clipId, JSON.stringify(curve), true)
                } else if (lane.dragHandleSide > 0 && lane.selectedSegIdx + 1 < curve.keys.length) {
                    const ka = curve.keys[lane.selectedSegIdx], kb = curve.keys[lane.selectedSegIdx + 1]
                    const duSrc = Math.max(0.001, kb.source - ka.source)
                    const xa = lane.relFrameToX(draft.keys[lane.selectedSegIdx].timeline)
                    const xb = lane.relFrameToX(draft.keys[lane.selectedSegIdx + 1].timeline)
                    const dxPix = Math.max(1, xb - xa)
                    const vAt = lane.yToSpeed(mouse.y)
                    if (lane.dragHandleSide === 1) {
                        const fracX = Math.max(0, Math.min(1, (mouse.x - xa) / dxPix))
                        ka.outHandle = { du: fracX * duSrc, dv: vAt - ka.speed }
                    } else {
                        const fracX = Math.max(0, Math.min(1, (xb - mouse.x) / dxPix))
                        kb.inHandle = { du: -fracX * duSrc, dv: vAt - kb.speed }
                    }
                    ka.preset = "custom"
                    lane.dragStatusText = "自定义手柄 · " + Math.round(vAt * 100) + "%"
                    backend.setSpeedCurve(clipId, JSON.stringify(curve), true)
                }
            }

            onReleased: function(mouse) {
                if (lane.draggingKey || lane.dragHandleSide > 0) {
                    const curve = cloneCurveForEdit()
                    lane.draggingKey = false
                    lane.dragHandleSide = 0
                    lane.dragStatusText = ""
                    backend.setSpeedCurve(clipId, JSON.stringify(curve), false)
                }
            }
        }

        MdMenu {
            id: segMenu
            MenuItem { text: "线性"; onTriggered: lane.applyPreset("linear") }
            MenuItem { text: "缓入"; onTriggered: lane.applyPreset("easeIn") }
            MenuItem { text: "缓出"; onTriggered: lane.applyPreset("easeOut") }
            MenuItem { text: "缓入缓出"; onTriggered: lane.applyPreset("easeInOut") }
            MenuItem { text: "保持"; onTriggered: lane.applyPreset("hold") }
            MenuSeparator {}
            MenuItem { text: "恢复预设"; onTriggered: backend.restoreSpeedPreset(lane.clipId, lane.selectedSegIdx) }
            MenuSeparator {}
            MenuItem { text: "慢放模板：中间慢放"; onTriggered: backend.applySlowMoTemplate(lane.clipId, "middle") }
            MenuItem { text: "慢放模板：开头慢放"; onTriggered: backend.applySlowMoTemplate(lane.clipId, "start") }
            MenuItem { text: "慢放模板：结尾慢放"; onTriggered: backend.applySlowMoTemplate(lane.clipId, "end") }
            MenuSeparator {}
            MenuItem { text: "清除坡度变速（恢复 100%）"; onTriggered: backend.setSpeedCurve(lane.clipId, "null", false) }
        }
    }

    // Bottom draggable height resize bar (Diagram 1 item #1)
    Rectangle {
        id: resizeBar
        objectName: "speedLaneResizeHandle"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: 5
        color: resizeMouse.containsMouse || resizeMouse.pressed ? "#22c55e" : "#2f3542"

        MouseArea {
            id: resizeMouse
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.SizeVerCursor
            property real pressGlobalY: 0
            property real startH: 96
            onPressed: function(mouse) {
                pressGlobalY = mapToGlobal(mouse.x, mouse.y).y
                startH = lane.laneHeight
            }
            onPositionChanged: function(mouse) {
                if (!pressed) return
                const dy = mapToGlobal(mouse.x, mouse.y).y - pressGlobalY
                lane.laneHeight = Math.max(48, Math.min(240, Math.round(startH + dy)))
            }
            onReleased: backend.setLayoutValue("speedLaneHeight", lane.laneHeight)
            onCanceled: lane.laneHeight = startH
        }
    }
}
