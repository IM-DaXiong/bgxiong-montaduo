import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: root
    objectName: "editReview"
    heading: "修改记录"
    width: Math.min(810, Overlay.overlay.width - 32)
    height: Math.min(560, Overlay.overlay.height - 32)
    property var rows: []
    property int offset: 0
    property int revision: -1
    signal locate(int frame)
    property var draft: null
    property var affected: []
    readonly property bool previewed: !!draft?.previewRef
    property string message: ""
    property string project: ""
    property string pending: ""
    readonly property bool busy: pending !== ""
    readonly property var selected: rows[steps.currentIndex] || null
    function run(tool, args) {
        if (busy || backend.projectPath !== project) return
        pending = tool
        if (!backend.runWorkspaceTool(tool, JSON.stringify(args))) {
            pending = ""
            message = "请稍后重试"
        }
    }
    function loadPage(skip) {
        offset = skip
        draft = null
        rows = []
        run("history", {offset:skip,limit:30})
    }
    function preview(scope) {
        affected = []
        draft = {mode:"preview", expectedRevision:revision,
                 requestId:"restore-" + Date.now() + "-" + Math.floor(Math.random()*1e9)}
        if (scope === "run") draft.targetRunId = selected.runId
        else draft.targetRequestId = selected.requestId
        if (scope === "step") draft.step = selected.step
        run("revert",draft)
    }
    function label(row) {
        const verbs = {insertClip:"插入", deleteClip:"删除", trimClip:"裁切", splitClip:"分割",
            moveClip:"移动", addTrack:"添加轨道", removeTrack:"移除轨道", revertEdit:"回退",
            setAudioParams:"调整声音", setClipEnabled:"启停片段", setClipMembership:"调整编组",
            setMarker:"修改标记", setCaptions:"修改字幕", editTrack:"编辑轨道",
            openSpace:"插入空白", closeGap:"关闭间隙", extractRange:"提取区间",
            overwriteClip:"覆盖片段", replaceClip:"替换片段", rippleDeleteClip:"波纹删除",
            setTransform:"调整画面", setSpeedCurve:"变速曲线", setTrackLock:"轨道锁定",
            setTrackMute:"轨道静音", setTrackGain:"轨道增益", unlinkClip:"解除音画关联"}
        return "#" + row.revision + " · " + (row.step+1) + "   " + (verbs[row.op] || "编辑时间线")
               + (row.runId ? "   " + row.runId : "")
    }
    function range(r) { return r ? r.trackId + "  [" + r.begin + ", " + r.end + ")" : "" }
    function describe(change) {
        const key = change.object
        const verb = ({add:"新增",modify:"修改",delete:"删除"})[change.action] || "变更"
        if (key.startsWith("marker/"))
            return verb+"标记　"+change.frame+" 帧　"+[change.beforeName, change.afterName].filter(Boolean).join(" → ")
        if (key.startsWith("track/")) return verb+"轨道　"+key.substring(6)
        if (key === "captions") return verb+"字幕"
        const spans = [range(change.before), range(change.after)].filter(Boolean)
        return verb+"片段　"+spans.join(" → ")+"　"+key.substring(5)
    }
    function jump(change) {
        const span = change.after || change.before
        const frame = change.frame ?? span?.begin
        if (frame === undefined) return
        backend.activateMonitor("program")
        backend.setPlayhead(frame)
        const clip = change.object.startsWith("clip/") ? change.object.substring(5) : ""
        const seq = JSON.parse(backend.sequenceJson || "{}")
        const present = clip && (seq.videoTracks || []).concat(seq.audioTracks || [])
            .some(track => track.clips.some(c => c.clipId === clip))
        backend.selectClip(present ? clip : "")
        locate(frame)
    }
    onOpened: { project = backend.projectPath; message = ""; if (!busy) loadPage(0) }
    onClosed: draft = null
    Connections {
        target: backend
        function onProjectChanged() { if (root.visible && root.project !== backend.projectPath) root.close() }
        function onWorkspaceToolFinished(tool, output) {
            if (tool !== root.pending) return
            root.pending = ""
            if (!root.visible) return
            const r = JSON.parse(output)
            if (!r.ok) {
                root.draft = null
                root.message = "无法回退，请刷新并检查冲突对象  " + (r.message || r.code)
            } else if (tool === "history") {
                root.rows = r.items
                root.revision = r.revision
                steps.currentIndex = r.items.length ? 0 : -1
                if (!r.items.length) root.message = "本页没有可精确回退的记录"
            } else if (r.previewRef && root.draft) {
                root.draft = Object.assign({}, root.draft, {mode:"commit", previewRef:r.previewRef})
                root.affected = r.affected
                root.message = "将回退 " + r.affected.length + " 项变更"
                confirm.forceActiveFocus()
            } else {
                root.message = "已回退，当前修订 " + r.revision
                root.loadPage(0)
            }
        }
    }
    component Line: Text {
        Layout.fillWidth: true
        color: backend.displaySkin.text
        textFormat: Text.PlainText
        elide: Text.ElideRight
    }
    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            MdButton { text:"上一页"; enabled:!root.busy && root.offset>0; onClicked:root.loadPage(root.offset-30) }
            MdButton { text:"下一页"; enabled:!root.busy && root.rows.length===30; onClicked:root.loadPage(root.offset+30) }
            Line { text:root.selected ? root.selected.requestId + "  " + root.selected.reason : "" }
            MdButton { text:"刷新"; enabled:!root.busy; onClicked:{root.message="";root.loadPage(0)} }
        }
        ListView {
            id: steps
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            enabled: !root.busy
            model: root.rows
            spacing: 2
            ScrollBar.vertical: ScrollBar {}
            delegate: MdButton {
                required property int index
                required property var modelData
                width: steps.width - 12
                textAlignment: Text.AlignLeft
                primary: steps.currentIndex === index
                text: root.label(modelData)
                onClicked: {
                    steps.currentIndex = index
                    root.draft = null
                    root.message = ""
                    const jumpTo = modelData.changes.find(c => c.frame !== undefined || c.action === "delete" && c.before)
                    if (jumpTo) root.jump(jumpTo)
                }
            }
        }
        Line { text: root.previewed ? "回退将影响" : "本步变更" }
        ListView {
            id: changes
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(110, root.height / 4)
            clip: true
            model: root.previewed ? root.affected : root.selected?.changes || []
            ScrollBar.vertical: ScrollBar {}
            delegate: MdButton {
                required property var modelData
                objectName: "reviewChange"
                width: changes.width - 12
                textAlignment: Text.AlignLeft
                text: root.describe(modelData)
                flat: true
                enabled: !root.busy && (modelData.frame !== undefined || !!(modelData.after || modelData.before))
                onClicked: { root.jump(modelData); root.close() }
            }
        }
        Line { text: root.busy ? "处理中…" : root.message }
        RowLayout {
            enabled: !root.busy && !!root.selected
            MdButton { text:"预演这一步"; onClicked:root.preview("step") }
            MdButton { text:"预演整批"; onClicked:root.preview("batch") }
            MdButton { text:"预演整次运行"; enabled:!!root.selected?.runId; onClicked:root.preview("run") }
            Item { Layout.fillWidth:true }
            MdButton { id:confirm; text:"确认回退"; primary:true; enabled:!!root.draft?.previewRef; onClicked:root.run("revert",root.draft) }
        }
    }
}
