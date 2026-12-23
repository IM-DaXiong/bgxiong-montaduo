import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Window {
    id: win
    objectName: "curvePopupWindow"
    visible: false
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowSystemMenuHint | Qt.WindowCloseButtonHint
    width: Math.max(640, Number(backend.layoutValue("curveWindow.width", 780)))
    height: Math.max(440, Number(backend.layoutValue("curveWindow.height", 520)))
    minimumWidth: 600
    minimumHeight: 420
    color: backend.displaySkin.bg
    title: (activeTab === "speed" ? "速度曲线" : "关键帧曲线") + (draft.clipName ? (" · " + draft.clipName) : "")

    property string activeTab: "speed" // speed | scale | position | rotation | opacity | volume
    property var draft: ({})
    property var visualDraftObj: ({})
    property int selectedKeyIdx: 0
    property int selectedSegIdx: 0
    property bool draggingKey: false
    property int dragHandleSide: 0
    property bool draggingPlayhead: false

    function openOnTab(tabName) {
        if (tabName && tabName.length > 0) activeTab = tabName
        reloadAll()
        visible = true
        raise()
        requestActivate()
    }

    function reloadAll() {
        const cid = backend.selectedClipId
        if (!cid || cid.length === 0) {
            draft = ({})
            visualDraftObj = ({})
            curveCanvas.requestPaint()
            return
        }
        try {
            const sTxt = backend.speedCurveDraft(cid)
            draft = sTxt && sTxt.length > 2 ? JSON.parse(sTxt) : ({})
        } catch (e) { draft = ({}) }
        try {
            const vTxt = backend.visualDraft()
            visualDraftObj = vTxt && vTxt.length > 2 ? JSON.parse(vTxt) : ({})
        } catch (e) { visualDraftObj = ({}) }

        const keys = currentKeys()
        if (keys.length === 0) { selectedKeyIdx = -1; selectedSegIdx = 0 }
        else {
            if (selectedKeyIdx < 0 || selectedKeyIdx >= keys.length) selectedKeyIdx = 0
            if (selectedSegIdx < 0 || selectedSegIdx >= Math.max(1, keys.length - 1)) selectedSegIdx = 0
        }
        curveCanvas.requestPaint()
    }

    function currentKeys() {
        if (activeTab === "speed") return draft.keys || []
        return visualDraftObj.keys || []
    }

    function propRange() {
        if (activeTab === "speed") return { min: 0.0, max: 2.0, unit: "%", mul: 100 }
        if (activeTab === "scale") return { min: 0.1, max: 3.0, unit: "x", mul: 1 }
        if (activeTab === "position") return { min: -500, max: 500, unit: "px", mul: 1 }
        if (activeTab === "rotation") return { min: -180, max: 180, unit: "°", mul: 1 }
        if (activeTab === "opacity") return { min: 0.0, max: 1.0, unit: "%", mul: 100 }
        return { min: -48, max: 12, unit: "dB", mul: 1 } // volume
    }

    function keyPropValue(k) {
        if (!k) return 0
        if (activeTab === "speed") return Number(k.speed || 1.0)
        if (activeTab === "scale") return Number(k.scale !== undefined ? k.scale : 1.0)
        if (activeTab === "position") return Number(k.x || 0)
        if (activeTab === "rotation") return Number(k.rotationDeg || 0)
        if (activeTab === "opacity") return Number(k.opacity !== undefined ? k.opacity : 1.0)
        return Number(k.gainDb || 0)
    }

    function setKeyPropValue(k, val) {
        if (activeTab === "speed") {
            if (val <= 0.005 && Number(k.holdFrames || 0) > 0) k.speed = 0.0
            else k.speed = Math.max(0.01, Math.min(2.0, val))
        }
        else if (activeTab === "scale") k.scale = Math.max(0.01, Math.min(10.0, val))
        else if (activeTab === "position") k.x = val
        else if (activeTab === "rotation") k.rotationDeg = val
        else if (activeTab === "opacity") k.opacity = Math.max(0, Math.min(1, val))
        else k.gainDb = Math.max(-96, Math.min(24, val))
    }

    function formatTimecode(relFrames) {
        const fps = Math.max(1, Math.round(draft.projectFps || 25))
        const f = Math.max(0, Math.round(relFrames))
        const fr = f % fps
        const totalSec = Math.floor(f / fps)
        const ss = totalSec % 60
        const mm = Math.floor(totalSec / 60) % 60
        const hh = Math.floor(totalSec / 3600)
        const pad = n => (n < 10 ? "0" + n : "" + n)
        return pad(hh) + ":" + pad(mm) + ":" + pad(ss) + ":" + pad(fr)
    }

    function parseTimecode(str) {
        const fps = Math.max(1, Math.round(draft.projectFps || 25))
        const parts = str.trim().split(":").map(Number)
        if (parts.some(isNaN)) return -1
        if (parts.length === 4) return ((parts[0] * 3600 + parts[1] * 60 + parts[2]) * fps) + parts[3]
        if (parts.length === 2) return parts[0] * fps + parts[1]
        if (parts.length === 1) return parts[0]
        return -1
    }

    function cloneSpeedCurve() {
        return {
            keys: (draft.keys || []).map(k => ({
                source: Number(k.source),
                speed: Number(k.speed),
                preset: k.preset || "linear",
                lastPreset: k.lastPreset || "linear",
                outHandle: { du: Number((k.outHandle && k.outHandle.du) || 0), dv: Number((k.outHandle && k.outHandle.dv) || 0) },
                inHandle: { du: Number((k.inHandle && k.inHandle.du) || 0), dv: Number((k.inHandle && k.inHandle.dv) || 0) },
                holdFrames: Number(k.holdFrames || 0)
            })),
            durationMode: draft.durationMode || "ripple",
            preservePitch: draft.preservePitch !== undefined ? Boolean(draft.preservePitch) : true,
            fixedDuration: Number(draft.currentDurationFrames || 0)
        }
    }

    function commitSpeed(curve, preview) {
        backend.setSpeedCurve(draft.clipId, JSON.stringify(curve), !!preview)
    }

    function commitVisual(obj, preview) {
        backend.setVisual(JSON.stringify(obj), !!preview)
    }

    function applyPreset(presetName) {
        if (activeTab === "speed") {
            const curve = cloneSpeedCurve()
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
            commitSpeed(curve, false)
        } else {
            const obj = JSON.parse(JSON.stringify(visualDraftObj))
            const keys = obj.keys || []
            if (keys.length < 2) return
            const idx = Math.max(0, Math.min(keys.length - 2, selectedSegIdx))
            const a = keys[idx], b = keys[idx + 1]
            const du = Math.max(1, b.frame - a.frame)
            if (!a.propCurves) a.propCurves = ({})
            if (!b.propCurves) b.propCurves = ({})
            if (!a.propCurves[activeTab]) a.propCurves[activeTab] = ({ curve: "", lastPreset: "linear", outHandle: {du:0,dv:0}, inHandle: {du:0,dv:0} })
            if (!b.propCurves[activeTab]) b.propCurves[activeTab] = ({ curve: "", lastPreset: "linear", outHandle: {du:0,dv:0}, inHandle: {du:0,dv:0} })
            const pa = a.propCurves[activeTab], pb = b.propCurves[activeTab]
            pa.curve = presetName
            if (presetName !== "custom") {
                pa.lastPreset = presetName
                const third = du / 3.0
                if (presetName === "easeIn") { pa.outHandle = {du: third, dv: 0}; pb.inHandle = {du: 0, dv: 0} }
                else if (presetName === "easeOut") { pa.outHandle = {du: 0, dv: 0}; pb.inHandle = {du: -third, dv: 0} }
                else if (presetName === "easeInOut") { pa.outHandle = {du: third, dv: 0}; pb.inHandle = {du: -third, dv: 0} }
                else if (presetName === "hold") { pa.outHandle = {du: 0, dv: 0}; pb.inHandle = {du: 0, dv: 0} }
                else { pa.outHandle = {du: third, dv: 1/3}; pb.inHandle = {du: -third, dv: -1/3} }
            }
            commitVisual(obj, false)
        }
    }

    function restorePreset() {
        if (activeTab === "speed") {
            backend.restoreSpeedPreset(draft.clipId, selectedSegIdx)
        } else {
            const obj = JSON.parse(JSON.stringify(visualDraftObj))
            const keys = obj.keys || []
            if (selectedSegIdx < 0 || selectedSegIdx + 1 >= keys.length) return
            const pc = keys[selectedSegIdx].propCurves && keys[selectedSegIdx].propCurves[activeTab]
            const target = (pc && pc.lastPreset) || keys[selectedSegIdx].lastPreset || "linear"
            applyPreset(target)
        }
    }

    function setDurationMode(mode) {
        const curve = cloneSpeedCurve()
        curve.durationMode = mode
        if (curve.keys.length === 0) {
            curve.keys.push({ source: draft.sourceStartFrame || 0, speed: 1.0, preset: "linear", lastPreset: "linear", outHandle: {du:0,dv:0}, inHandle: {du:0,dv:0}, holdFrames: 0 })
        }
        commitSpeed(curve, false)
    }

    function togglePreservePitch() {
        const curve = cloneSpeedCurve()
        curve.preservePitch = !curve.preservePitch
        if (curve.keys.length === 0) {
            curve.keys.push({ source: draft.sourceStartFrame || 0, speed: 1.0, preset: "linear", lastPreset: "linear", outHandle: {du:0,dv:0}, inHandle: {du:0,dv:0}, holdFrames: 0 })
        }
        commitSpeed(curve, false)
    }

    function insertHoldSegment(holdSec) {
        const curve = cloneSpeedCurve()
        const fps = Math.max(1, Math.round(draft.projectFps || 25))
        const holdFrames = Math.max(1, Math.round((holdSec || 1.0) * fps))
        const u0 = Number(draft.sourceStartFrame || 0)
        const u1 = Number(draft.sourceEndFrame || (u0 + fps))
        const relT = Math.max(0, Math.min(draft.currentDurationFrames || fps, backend.playhead - (draft.timelineBegin || 0)))
        let uAt = backend.speedTimelineToSource(draft.clipId, relT)
        if (uAt < u0 || uAt > u1) uAt = 0.5 * (u0 + u1)
        const existing = curve.keys.find(k => Math.abs(k.source - uAt) < 0.5)
        if (existing) {
            existing.speed = 0.0
            existing.holdFrames = holdFrames
        } else {
            curve.keys.push({ source: uAt, speed: 0.0, preset: "linear", lastPreset: "linear", outHandle: {du:0,dv:0}, inHandle: {du:0,dv:0}, holdFrames: holdFrames })
            curve.keys.sort((a, b) => a.source - b.source)
        }
        commitSpeed(curve, false)
    }

    function deleteSelectedKey() {
        if (activeTab === "speed") {
            const curve = cloneSpeedCurve()
            if (selectedKeyIdx < 0 || selectedKeyIdx >= curve.keys.length) return
            curve.keys.splice(selectedKeyIdx, 1)
            commitSpeed(curve, false)
        } else {
            const obj = JSON.parse(JSON.stringify(visualDraftObj))
            if (!obj.keys || selectedKeyIdx < 0 || selectedKeyIdx >= obj.keys.length) return
            obj.keys.splice(selectedKeyIdx, 1)
            commitVisual(obj, false)
        }
    }

    function currentSegPreset() {
        const keys = currentKeys()
        if (selectedSegIdx < 0 || selectedSegIdx >= keys.length) return "linear"
        if (activeTab === "speed") return keys[selectedSegIdx].preset || "linear"
        const k = keys[selectedSegIdx]
        const pc = k.propCurves && k.propCurves[activeTab]
        if (pc && pc.curve && pc.curve.length > 0) return pc.curve
        if (k.curve && k.curve.length > 0) return k.curve
        return k.easing === "smooth" ? "easeInOut" : (k.easing || "linear")
    }

    onWidthChanged: if (visible) backend.setLayoutValue("curveWindow.width", width)
    onHeightChanged: if (visible) backend.setLayoutValue("curveWindow.height", height)

    Shortcut {
        sequence: "Escape"
        onActivated: win.visible = false
    }

    Connections {
        target: backend
        function onProjectChanged() { if (win.visible) win.reloadAll() }
        function onSelectionChanged() { if (win.visible) win.reloadAll() }
        function onPlayheadChanged() { if (win.visible) curveCanvas.requestPaint() }
        function onSpeedDraftChanged(cid, jsonText) {
            if (!win.visible || cid !== win.draft.clipId) return
            try { win.draft = JSON.parse(jsonText) } catch (e) {}
            curveCanvas.requestPaint()
        }
    }

    Rectangle {
        z: 999
        anchors.fill: parent
        color: "transparent"
        border.width: 1
        border.color: backend.displaySkin.windowFrame
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 1
        spacing: 0

        // Self-drawn frameless dark title bar (no Windows system title bar or white border)
        Rectangle {
            id: titleBar
            objectName: "curveWindowTitleBar"
            Layout.fillWidth: true
            Layout.preferredHeight: 38
            color: backend.displaySkin.bgRaised

            Rectangle {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                height: 1
                color: backend.displaySkin.border
            }

            MouseArea {
                id: headerDrag
                objectName: "curveWindowHeaderDrag"
                anchors.fill: parent
                anchors.rightMargin: 44
                acceptedButtons: Qt.LeftButton
                onPressed: win.startSystemMove()
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 14
                anchors.rightMargin: 6
                spacing: 8
                z: 1

                Text {
                    objectName: "curveWindowTitleText"
                    text: win.title
                    color: backend.displaySkin.text
                    font.pixelSize: 13
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Text {
                    text: "可拖动标题栏移动，可拖边角改变大小"
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 11
                }
                Rectangle {
                    id: closeBtn
                    objectName: "curveWindowCloseBtn"
                    Layout.preferredWidth: 32
                    Layout.preferredHeight: 32
                    radius: 4
                    color: closeHover.hovered ? backend.displaySkin.bgLocked : "transparent"
                    MdChromeIcon {
                        objectName: "windowGlyph"
                        anchors.centerIn: parent
                        width: 12
                        height: 12
                        kind: "winClose"
                        ink: closeHover.hovered ? backend.displaySkin.danger : backend.displaySkin.textMuted
                    }
                    HoverHandler { id: closeHover }
                    MouseArea {
                        id: closePress
                        anchors.fill: parent
                        acceptedButtons: Qt.LeftButton
                        hoverEnabled: false
                        onClicked: win.visible = false
                    }
                    MdToolTip { anchorItem: closeBtn; text: "关闭 (Esc)"; interested: closeHover.hovered; pressed: closePress.pressed }
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.margins: 12
            spacing: 8

        // Top tab bar
        RowLayout {
            id: tabRow
            objectName: "curveTabBar"
            Layout.fillWidth: true
            spacing: 6
            Repeater {
                model: [
                    ["speed", "速度"],
                    ["scale", "缩放"],
                    ["position", "X / Y"],
                    ["rotation", "旋转"],
                    ["opacity", "不透明度"],
                    ["volume", "音量"]
                ]
                MdButton {
                    text: modelData[1]
                    primary: win.activeTab === modelData[0]
                    pixelSize: 12
                    implicitHeight: 26
                    onClicked: { win.activeTab = modelData[0]; win.reloadAll() }
                }
            }
            Item { Layout.fillWidth: true }
        }

        // Empty state when no clip selected
        Rectangle {
            visible: !draft || !draft.clipId
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#11141a"
            radius: 6
            border.color: "#2a303c"
            Text {
                anchors.centerIn: parent
                text: "请在时间线上选择一个片段以编辑关键帧或速度曲线"
                color: "#94a3b8"
                font.pixelSize: 13
            }
        }

        // Main interactive curve plot (NO preview video inside!)
        Rectangle {
            visible: Boolean(draft && draft.clipId)
            Layout.fillWidth: true
            Layout.fillHeight: true
            color: "#11141a"
            radius: 6
            border.color: "#2a303c"

            Canvas {
                id: curveCanvas
                anchors.fill: parent
                anchors.margins: 4

                readonly property real padL: 44
                readonly property real padR: 16
                readonly property real padT: 14
                readonly property real padB: 24

                function tToX(relFrame) {
                    const dur = Math.max(1, draft.currentDurationFrames || 1)
                    const w = Math.max(10, width - padL - padR)
                    return padL + (relFrame / dur) * w
                }
                function xToT(x) {
                    const dur = Math.max(1, draft.currentDurationFrames || 1)
                    const w = Math.max(10, width - padL - padR)
                    return Math.max(0, Math.min(dur, ((x - padL) / w) * dur))
                }
                function vToY(val) {
                    const r = win.propRange()
                    const h = Math.max(10, height - padT - padB)
                    const frac = (val - r.min) / Math.max(0.0001, r.max - r.min)
                    return padT + h * (1.0 - Math.max(0, Math.min(1, frac)))
                }
                function yToV(y) {
                    const r = win.propRange()
                    const h = Math.max(10, height - padT - padB)
                    const frac = 1.0 - (y - padT) / h
                    return r.min + Math.max(0, Math.min(1, frac)) * (r.max - r.min)
                }

                onPaint: {
                    const ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    if (!draft || !draft.clipId) return

                    const r = win.propRange()
                    const w = width - padL - padR
                    const h = height - padT - padB

                    // Y grid
                    ctx.font = "11px sans-serif"
                    const yTicks = win.activeTab === "speed" ? [2.0, 1.5, 1.0, 0.5, 0.25, 0.0] : [r.max, (r.max + r.min) / 2, r.min]
                    for (const lv of yTicks) {
                        const y = vToY(lv)
                        ctx.strokeStyle = (win.activeTab === "speed" && lv === 1.0) ? "rgba(255,255,255,0.22)" : "rgba(255,255,255,0.08)"
                        ctx.lineWidth = 1
                        ctx.beginPath(); ctx.moveTo(padL, y); ctx.lineTo(width - padR, y); ctx.stroke()
                        ctx.fillStyle = "#94a3b8"
                        ctx.fillText(Math.round(lv * r.mul) + r.unit, 4, y + 4)
                    }

                    // X grid (seconds)
                    const fps = Math.max(1, draft.projectFps || 25)
                    const durSec = (draft.currentDurationFrames || fps) / fps
                    const stepSec = durSec <= 5 ? 0.5 : (durSec <= 15 ? 1 : (durSec <= 40 ? 2 : 5))
                    for (let s = 0; s <= durSec + 0.001; s += stepSec) {
                        const x = tToX(s * fps)
                        ctx.strokeStyle = "rgba(255,255,255,0.05)"
                        ctx.beginPath(); ctx.moveTo(x, padT); ctx.lineTo(x, height - padB); ctx.stroke()
                        ctx.fillStyle = "#64748b"
                        ctx.fillText(s.toFixed(stepSec < 1 ? 1 : 0) + "s", x - 8, height - 6)
                    }

                    // Draw curve
                    if (win.activeTab === "speed") {
                        const samples = draft.samples || []
                        if (samples.length > 1) {
                            ctx.strokeStyle = "#f59e0b"
                            ctx.lineWidth = 2.2
                            ctx.beginPath()
                            for (let i = 0; i < samples.length; ++i) {
                                const sx = tToX(samples[i].t), sy = vToY(samples[i].v)
                                if (i === 0) ctx.moveTo(sx, sy); else ctx.lineTo(sx, sy)
                            }
                            ctx.stroke()
                        }
                        // Handles for selected segment
                        const keys = draft.keys || []
                        if (keys.length >= 2 && win.selectedSegIdx >= 0 && win.selectedSegIdx + 1 < keys.length) {
                            const ka = keys[win.selectedSegIdx], kb = keys[win.selectedSegIdx + 1]
                            const xa = tToX(ka.timeline), ya = vToY(ka.speed)
                            const xb = tToX(kb.timeline), yb = vToY(kb.speed)
                            const duSrc = Math.max(0.001, kb.source - ka.source), dxPix = xb - xa
                            const hx1 = xa + ((ka.outHandle ? ka.outHandle.du : 0) / duSrc) * dxPix
                            const hy1 = vToY(ka.speed + (ka.outHandle ? ka.outHandle.dv : 0))
                            const hx2 = xb + ((kb.inHandle ? kb.inHandle.du : 0) / duSrc) * dxPix
                            const hy2 = vToY(kb.speed + (kb.inHandle ? kb.inHandle.dv : 0))

                            ctx.strokeStyle = "rgba(255,255,255,0.6)"
                            ctx.lineWidth = 1.2
                            ctx.beginPath(); ctx.moveTo(xa, ya); ctx.lineTo(hx1, hy1); ctx.stroke()
                            ctx.beginPath(); ctx.moveTo(xb, yb); ctx.lineTo(hx2, hy2); ctx.stroke()
                            for (const pt of [[hx1, hy1], [hx2, hy2]]) {
                                ctx.fillStyle = "#ffffff"; ctx.strokeStyle = "#3b82f6"; ctx.lineWidth = 1.8
                                ctx.beginPath(); ctx.arc(pt[0], pt[1], 5, 0, Math.PI * 2); ctx.fill(); ctx.stroke()
                            }
                        }
                        // Keyframe diamonds
                        for (let i = 0; i < keys.length; ++i) {
                            const kx = tToX(keys[i].timeline), ky = vToY(keys[i].speed)
                            const rad = (i === win.selectedKeyIdx) ? 7 : 5.5
                            ctx.fillStyle = (i === win.selectedKeyIdx) ? "#fbbf24" : "#f59e0b"
                            ctx.strokeStyle = (i === win.selectedKeyIdx) ? "#ffffff" : "#1f2937"
                            ctx.lineWidth = 1.6
                            ctx.beginPath()
                            ctx.moveTo(kx, ky - rad); ctx.lineTo(kx + rad, ky); ctx.lineTo(kx, ky + rad); ctx.lineTo(kx - rad, ky)
                            ctx.closePath(); ctx.fill(); ctx.stroke()
                        }
                    } else {
                        // Property keyframes polyline
                        const keys = win.currentKeys()
                        const u0 = draft.sourceStartFrame || 0
                        const u1 = Math.max(u0 + 1, draft.sourceEndFrame || (u0 + 1))
                        const dur = Math.max(1, draft.currentDurationFrames || 1)
                        if (keys.length > 0) {
                            ctx.strokeStyle = "#38bdf8"
                            ctx.lineWidth = 2
                            ctx.beginPath()
                            for (let i = 0; i < keys.length; ++i) {
                                const relT = ((keys[i].frame - u0) / (u1 - u0)) * dur
                                const kx = tToX(relT), ky = vToY(win.keyPropValue(keys[i]))
                                if (i === 0) ctx.moveTo(kx, ky); else ctx.lineTo(kx, ky)
                            }
                            ctx.stroke()
                            for (let i = 0; i < keys.length; ++i) {
                                const relT = ((keys[i].frame - u0) / (u1 - u0)) * dur
                                const kx = tToX(relT), ky = vToY(win.keyPropValue(keys[i]))
                                const rad = (i === win.selectedKeyIdx) ? 7 : 5.5
                                ctx.fillStyle = (i === win.selectedKeyIdx) ? "#7dd3fc" : "#38bdf8"
                                ctx.strokeStyle = "#ffffff"; ctx.lineWidth = 1.4
                                ctx.beginPath()
                                ctx.moveTo(kx, ky - rad); ctx.lineTo(kx + rad, ky); ctx.lineTo(kx, ky + rad); ctx.lineTo(kx - rad, ky)
                                ctx.closePath(); ctx.fill(); ctx.stroke()
                            }
                        }
                    }

                    // Red playhead line (synced with timeline!)
                    const relPh = backend.playhead - (draft.timelineBegin || 0)
                    if (relPh >= 0 && relPh <= (draft.currentDurationFrames || 0)) {
                        const px = tToX(relPh)
                        ctx.strokeStyle = "#ef4444"
                        ctx.lineWidth = 2
                        ctx.beginPath(); ctx.moveTo(px, padT); ctx.lineTo(px, height - padB); ctx.stroke()
                    }
                }

                MouseArea {
                    anchors.fill: parent
                    hoverEnabled: true
                    onPressed: function(mouse) {
                        if (!draft || !draft.clipId) return
                        const relPh = backend.playhead - (draft.timelineBegin || 0)
                        const px = curveCanvas.tToX(relPh)
                        if (Math.abs(mouse.x - px) <= 6) {
                            win.draggingPlayhead = true
                            return
                        }
                        if (win.activeTab === "speed") {
                            const keys = draft.keys || []
                            // Check handles first
                            if (keys.length >= 2 && win.selectedSegIdx >= 0 && win.selectedSegIdx + 1 < keys.length) {
                                const ka = keys[win.selectedSegIdx], kb = keys[win.selectedSegIdx + 1]
                                const xa = curveCanvas.tToX(ka.timeline), xb = curveCanvas.tToX(kb.timeline)
                                const duSrc = Math.max(0.001, kb.source - ka.source), dxPix = xb - xa
                                const hx1 = xa + ((ka.outHandle ? ka.outHandle.du : 0) / duSrc) * dxPix
                                const hy1 = curveCanvas.vToY(ka.speed + (ka.outHandle ? ka.outHandle.dv : 0))
                                if (Math.hypot(mouse.x - hx1, mouse.y - hy1) <= 10) { win.dragHandleSide = 1; return }
                                const hx2 = xb + ((kb.inHandle ? kb.inHandle.du : 0) / duSrc) * dxPix
                                const hy2 = curveCanvas.vToY(kb.speed + (kb.inHandle ? kb.inHandle.dv : 0))
                                if (Math.hypot(mouse.x - hx2, mouse.y - hy2) <= 10) { win.dragHandleSide = 2; return }
                            }
                            for (let i = 0; i < keys.length; ++i) {
                                const kx = curveCanvas.tToX(keys[i].timeline), ky = curveCanvas.vToY(keys[i].speed)
                                if (Math.hypot(mouse.x - kx, mouse.y - ky) <= 11) {
                                    win.selectedKeyIdx = i
                                    win.selectedSegIdx = (i + 1 < keys.length) ? i : Math.max(0, i - 1)
                                    win.draggingKey = true
                                    curveCanvas.requestPaint()
                                    return
                                }
                            }
                            // Click empty area moves playhead
                            win.draggingPlayhead = true
                            const relT = Math.round(curveCanvas.xToT(mouse.x))
                            backend.scrubMonitor(true, (draft.timelineBegin || 0) + relT, true)
                        } else {
                            win.draggingPlayhead = true
                            const relT = Math.round(curveCanvas.xToT(mouse.x))
                            backend.scrubMonitor(true, (draft.timelineBegin || 0) + relT, true)
                        }
                    }
                    onPositionChanged: function(mouse) {
                        if (!pressed) return
                        if (win.draggingPlayhead) {
                            const relT = Math.round(curveCanvas.xToT(mouse.x))
                            backend.scrubMonitor(true, (draft.timelineBegin || 0) + relT, true)
                            return
                        }
                        if (win.activeTab === "speed") {
                            const curve = win.cloneSpeedCurve()
                            if (win.draggingKey && win.selectedKeyIdx >= 0 && win.selectedKeyIdx < curve.keys.length) {
                                const k = curve.keys[win.selectedKeyIdx]
                                const relT = curveCanvas.xToT(mouse.x)
                                const newSrc = backend.speedTimelineToSource(draft.clipId, relT)
                                const minSrc = win.selectedKeyIdx > 0 ? curve.keys[win.selectedKeyIdx - 1].source + 0.5 : (draft.sourceStartFrame || 0)
                                const maxSrc = win.selectedKeyIdx + 1 < curve.keys.length ? curve.keys[win.selectedKeyIdx + 1].source - 0.5 : (draft.sourceEndFrame || 100)
                                k.source = Math.max(minSrc, Math.min(maxSrc, newSrc))
                                k.speed = Math.max(0.01, Math.min(2.0, Math.round(curveCanvas.yToV(mouse.y) * 100) / 100.0))
                                win.commitSpeed(curve, true)
                            } else if (win.dragHandleSide > 0 && win.selectedSegIdx + 1 < curve.keys.length) {
                                const ka = curve.keys[win.selectedSegIdx], kb = curve.keys[win.selectedSegIdx + 1]
                                const duSrc = Math.max(0.001, kb.source - ka.source)
                                const xa = curveCanvas.tToX(draft.keys[win.selectedSegIdx].timeline)
                                const xb = curveCanvas.tToX(draft.keys[win.selectedSegIdx + 1].timeline)
                                const dxPix = Math.max(1, xb - xa)
                                const vAt = Math.max(0.01, Math.min(2.0, curveCanvas.yToV(mouse.y)))
                                if (win.dragHandleSide === 1) {
                                    ka.outHandle = { du: Math.max(0, Math.min(1, (mouse.x - xa) / dxPix)) * duSrc, dv: vAt - ka.speed }
                                } else {
                                    kb.inHandle = { du: -Math.max(0, Math.min(1, (xb - mouse.x) / dxPix)) * duSrc, dv: vAt - kb.speed }
                                }
                                ka.preset = "custom"
                                win.commitSpeed(curve, true)
                            }
                        }
                    }
                    onReleased: function() {
                        if (win.draggingPlayhead) {
                            win.draggingPlayhead = false
                            backend.scrubMonitor(true, backend.playhead, false)
                            return
                        }
                        if (win.draggingKey || win.dragHandleSide > 0) {
                            const curve = win.cloneSpeedCurve()
                            win.draggingKey = false
                            win.dragHandleSide = 0
                            win.commitSpeed(curve, false)
                        }
                    }
                }
            }
        }

        // Selected keyframe editor row
        RowLayout {
            visible: Boolean(draft && draft.clipId)
            Layout.fillWidth: true
            spacing: 8
            Text { text: "选中关键帧"; color: "#94a3b8"; font.pixelSize: 12 }
            Text { text: "时间"; color: "#cbd5e1"; font.pixelSize: 12 }
            TextField {
                id: timeInput
                implicitWidth: 96
                implicitHeight: 26
                font.pixelSize: 12
                color: "#f8fafc"
                background: Rectangle { color: "#0f172a"; border.color: "#334155"; radius: 4 }
                text: {
                    const keys = win.currentKeys()
                    if (win.selectedKeyIdx < 0 || win.selectedKeyIdx >= keys.length) return "00:00:00:00"
                    if (win.activeTab === "speed") return win.formatTimecode(keys[win.selectedKeyIdx].timeline)
                    return win.formatTimecode(keys[win.selectedKeyIdx].frame - (draft.sourceStartFrame || 0))
                }
                onEditingFinished: {
                    const relF = win.parseTimecode(text)
                    if (relF < 0 || win.activeTab !== "speed") return
                    const curve = win.cloneSpeedCurve()
                    if (win.selectedKeyIdx < 0 || win.selectedKeyIdx >= curve.keys.length) return
                    const newSrc = backend.speedTimelineToSource(draft.clipId, relF)
                    const minSrc = win.selectedKeyIdx > 0 ? curve.keys[win.selectedKeyIdx - 1].source + 0.5 : (draft.sourceStartFrame || 0)
                    const maxSrc = win.selectedKeyIdx + 1 < curve.keys.length ? curve.keys[win.selectedKeyIdx + 1].source - 0.5 : (draft.sourceEndFrame || 100)
                    curve.keys[win.selectedKeyIdx].source = Math.max(minSrc, Math.min(maxSrc, newSrc))
                    win.commitSpeed(curve, false)
                }
            }
            Text { text: win.activeTab === "speed" ? "速度" : "数值"; color: "#cbd5e1"; font.pixelSize: 12 }
            TextField {
                id: valInput
                implicitWidth: 72
                implicitHeight: 26
                font.pixelSize: 12
                color: "#f8fafc"
                background: Rectangle { color: "#0f172a"; border.color: "#334155"; radius: 4 }
                text: {
                    const keys = win.currentKeys()
                    if (win.selectedKeyIdx < 0 || win.selectedKeyIdx >= keys.length) return "100%"
                    const r = win.propRange()
                    return (win.keyPropValue(keys[win.selectedKeyIdx]) * r.mul).toFixed(r.mul === 100 ? 0 : 2) + r.unit
                }
                onEditingFinished: {
                    const num = parseFloat(text)
                    if (isNaN(num)) return
                    const r = win.propRange()
                    const rawVal = num / r.mul
                    if (win.activeTab === "speed") {
                        const curve = win.cloneSpeedCurve()
                        if (win.selectedKeyIdx < 0 || win.selectedKeyIdx >= curve.keys.length) return
                        curve.keys[win.selectedKeyIdx].speed = Math.max(0.01, Math.min(2.0, rawVal))
                        win.commitSpeed(curve, false)
                    } else {
                        const obj = JSON.parse(JSON.stringify(win.visualDraftObj))
                        if (!obj.keys || win.selectedKeyIdx < 0 || win.selectedKeyIdx >= obj.keys.length) return
                        win.setKeyPropValue(obj.keys[win.selectedKeyIdx], rawVal)
                        win.commitVisual(obj, false)
                    }
                }
            }
            MdButton {
                text: "◀ 上一个"; pixelSize: 11; implicitHeight: 26
                onClicked: {
                    const keys = win.currentKeys()
                    if (keys.length === 0) return
                    win.selectedKeyIdx = Math.max(0, win.selectedKeyIdx - 1)
                    win.selectedSegIdx = Math.min(Math.max(0, keys.length - 2), win.selectedKeyIdx)
                    curveCanvas.requestPaint()
                }
            }
            MdButton {
                text: "下一个 ▶"; pixelSize: 11; implicitHeight: 26
                onClicked: {
                    const keys = win.currentKeys()
                    if (keys.length === 0) return
                    win.selectedKeyIdx = Math.min(keys.length - 1, win.selectedKeyIdx + 1)
                    win.selectedSegIdx = Math.min(Math.max(0, keys.length - 2), win.selectedKeyIdx)
                    curveCanvas.requestPaint()
                }
            }
            MdButton {
                text: "◆ 添加"; pixelSize: 11; implicitHeight: 26
                visible: win.activeTab === "speed"
                onClicked: backend.addSpeedKeyAtPlayhead(draft.clipId)
            }
            MdButton {
                text: "删除"; pixelSize: 11; implicitHeight: 26
                onClicked: win.deleteSelectedKey()
            }
            Item { Layout.fillWidth: true }
        }

        // Preset & Restore Preset & Slow-mo templates row
        RowLayout {
            visible: Boolean(draft && draft.clipId)
            Layout.fillWidth: true
            spacing: 6
            Text { text: "曲线预设"; color: "#94a3b8"; font.pixelSize: 12 }
            Repeater {
                model: [
                    ["linear", "线性"],
                    ["easeIn", "缓入"],
                    ["easeOut", "缓出"],
                    ["easeInOut", "缓入缓出"],
                    ["hold", "保持"],
                    ["custom", "自定义"]
                ]
                MdButton {
                    text: modelData[1]
                    primary: win.currentSegPreset() === modelData[0]
                    pixelSize: 11
                    implicitHeight: 26
                    onClicked: win.applyPreset(modelData[0])
                }
            }
            MdButton {
                objectName: "restorePresetBtn"
                text: "恢复预设"
                pixelSize: 11
                implicitHeight: 26
                onClicked: win.restorePreset()
            }
            Item { Layout.fillWidth: true }
            Repeater {
                model: win.activeTab === "speed" ? [["middle", "中间慢放"], ["start", "开头慢放"], ["end", "结尾慢放"]] : []
                MdButton {
                    text: modelData[1]
                    pixelSize: 11
                    implicitHeight: 26
                    onClicked: backend.applySlowMoTemplate(draft.clipId, modelData[0], draft.durationMode || "ripple")
                }
            }
        }

        // Bottom duration & mode row (NO 预览/取消/确定 buttons!)
        RowLayout {
            visible: Boolean(draft && draft.clipId && win.activeTab === "speed")
            Layout.fillWidth: true
            spacing: 10
            Text {
                text: {
                    const fps = Math.max(1, draft.projectFps || 25)
                    const orig = ((draft.originalDurationFrames || 0) / fps).toFixed(1)
                    const cur = ((draft.currentDurationFrames || 0) / fps).toFixed(1)
                    return "变速后时长  原 " + orig + " 秒 → 现在 " + cur + " 秒"
                }
                color: "#e2e8f0"
                font.pixelSize: 12
            }
            MdButton {
                objectName: "durationModeRippleBtn"
                text: "推动后续片段"
                primary: (draft.durationMode || "ripple") === "ripple"
                pixelSize: 11
                implicitHeight: 26
                onClicked: win.setDurationMode("ripple")
            }
            MdButton {
                objectName: "durationModeKeepBtn"
                text: "保持片段长度"
                primary: draft.durationMode === "keep"
                pixelSize: 11
                implicitHeight: 26
                onClicked: win.setDurationMode("keep")
            }
            MdButton {
                objectName: "preservePitchBtn"
                text: (draft.preservePitch !== false ? "✓ 保持音调" : "保持音调（关）")
                primary: draft.preservePitch !== false
                pixelSize: 11
                implicitHeight: 26
                onClicked: win.togglePreservePitch()
            }
            MdButton {
                objectName: "insertHoldBtn"
                text: "插入定格(1秒)"
                pixelSize: 11
                implicitHeight: 26
                onClicked: win.insertHoldSegment(1.0)
            }
            Item { Layout.fillWidth: true }
            Text {
                text: "修改立即生效 · 无确定按钮 · " + (draft.preservePitch !== false ? "音频保持音调" : "音频随速变调")
                color: "#4ade80"
                font.pixelSize: 11
            }
        }
            }
    }

    Item {
        id: resizeBorders
        anchors.fill: parent
        z: 1000
        readonly property int grip: 6
        function edgeMove(edges) { win.startSystemResize(edges) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeFDiagCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge | Qt.TopEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.rightMargin: 44; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeBDiagCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge | Qt.TopEdge) }
        MouseArea { anchors.left: parent.left; anchors.bottom: parent.bottom; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeBDiagCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge | Qt.BottomEdge) }
        MouseArea { anchors.right: parent.right; anchors.bottom: parent.bottom; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeFDiagCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge | Qt.BottomEdge) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; anchors.topMargin: parent.grip; anchors.bottom: parent.bottom; anchors.bottomMargin: parent.grip; width: parent.grip; cursorShape: Qt.SizeHorCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.topMargin: 40; anchors.bottom: parent.bottom; anchors.bottomMargin: parent.grip; width: parent.grip; cursorShape: Qt.SizeHorCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge) }
        MouseArea { anchors.top: parent.top; anchors.left: parent.left; anchors.leftMargin: parent.grip; anchors.right: parent.right; anchors.rightMargin: 44; height: parent.grip; cursorShape: Qt.SizeVerCursor; onPressed: resizeBorders.edgeMove(Qt.TopEdge) }
        MouseArea { anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.leftMargin: parent.grip; anchors.right: parent.right; anchors.rightMargin: parent.grip; height: parent.grip; cursorShape: Qt.SizeVerCursor; onPressed: resizeBorders.edgeMove(Qt.BottomEdge) }
    }
}
