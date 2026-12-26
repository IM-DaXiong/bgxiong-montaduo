import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: dialog
    objectName: "multicamDialog"
    heading: "多机位剪辑"
    width: Math.min(860, Overlay.overlay.width - 32)
    height: Math.min(620, Overlay.overlay.height - 36)
    property string project: ""
    property string mode: "timecode"
    property string pending: ""
    property string message: ""
    property string audioId: ""
    property var assets: []
    property var rows: []
    property var groups: []
    property var draft: null
    property var preview: null
    property int revision: -1
    property bool choosing: false
    property bool reloadWhenIdle: false
    readonly property bool busy: pending !== ""
    readonly property var active: {
        for (let group of groups)
            for (let shot of group.segments)
                if (shot.begin <= backend.playhead && backend.playhead < shot.end)
                    return { group: group, shot: shot }
        return null
    }

    function resetPreview() {
        draft = null
        preview = null
        message = ""
    }
    function run(args) {
        if (busy) return
        if (project !== backend.projectPath) { close(); return }
        pending = args.action
        message = ""
        if (!backend.startMulticam(JSON.stringify(args))) {
            pending = ""
            message = backend.statusText || "请稍后重试"
        }
    }
    function newId() { return "mc-" + Date.now() + "-" + Math.floor(Math.random()*1e9) }
    function selected(asset) { return rows.some(r => r.assetVersionId === asset.assetVersionId) }
    function choose(asset) {
        let list = rows.slice()
        const i = list.findIndex(r => r.assetVersionId === asset.assetVersionId)
        if (i < 0) list.push({assetVersionId: asset.assetVersionId, label: asset.label,
                              cameraId: newId(), offset: 0, hasAudio: asset.hasAudio})
        else list.splice(i, 1)
        updateRows(list)
    }
    function updateRows(list) {
        rows = list
        if (!list.some(r => r.cameraId === audioId)) {
            const next = list.find(r => r.hasAudio)
            audioId = next ? next.cameraId : ""
        }
        resetPreview()
    }
    function lead(i) {
        let list = rows.slice()
        let front = list.filter(r => r.cameraId === list[i].cameraId)
        let order = front.concat(list.filter(r => r.cameraId !== list[i].cameraId))
        const shift = order[0].offset
        if (mode === "manual") order = order.map(r => Object.assign({}, r, {offset: r.offset-shift}))
        else order[0].offset = 0
        updateRows(order)
    }
    function groupRow(i) {
        let list = rows.slice()
        const item = list[i]
        item.cameraId = item.cameraId === list[i-1].cameraId ? newId() : list[i-1].cameraId
        updateRows(list)
    }
    function buildRequest() {
        let cams = []
        for (let row of rows) {
            let cam = cams.find(c => c.cameraId === row.cameraId)
            if (!cam) {
                cam = {cameraId: row.cameraId, parts: []}
                cams.push(cam)
            }
            let part = {assetVersionId: row.assetVersionId}
            if (mode === "manual") part.offsetMs = row.offset
            else part.adjustMs = row.offset
            cam.parts.push(part)
        }
        const points = cuts.text.trim() ? cuts.text.trim().split(/[\s,，]+/).map(Number) : []
        return {action: "preview", cutFrames: points, expectedRevision: revision, requestId: newId(), cameras: cams,
                alignMode: mode, audioCameraId: audioId, startFrame: backend.playhead}
    }
    function confirm() {
        if (preview) {
            run(Object.assign({}, draft, {action:"commit",previewRef:preview.previewRef,
                                          confirmReview:preview.reviewRequired}))
        } else {
            draft = buildRequest()
            run(draft)
        }
    }
    function labelFor(camera) {
        const item = active ? active.group.settings.cameras.find(c => c.cameraId === camera) : null
        if (!item) return camera
        const asset = assets.find(a => a.assetVersionId === item.parts[0].assetVersionId)
        return asset ? asset.label : camera
    }
    onOpened: {
        project = backend.projectPath
        mode = "timecode"
        rows = []
        assets = []
        groups = []
        choosing = false
        cuts.clear()
        audioId = ""
        resetPreview()
        reloadWhenIdle = busy
        if (!busy) run({action:"inspect"})
    }
    onClosed: if (busy) backend.cancelMulticam()
    Connections {
        target: backend
        function onMulticamFinished(text) {
            const op = dialog.pending
            if (!op) return
            dialog.pending = ""
            if (!dialog.visible || dialog.project !== backend.projectPath) return
            if (dialog.reloadWhenIdle) {
                dialog.reloadWhenIdle = false
                dialog.run({action:"inspect"})
                return
            }
            let result
            try { result = JSON.parse(text) } catch (e) { dialog.message = "无法读取多机位结果"; return }
            if (!result.ok) {
                dialog.resetPreview()
                dialog.message = result.message || "多机位操作未完成"
                if (result.code === "revision_conflict") dialog.revision = backend.revision
                return
            }
            if (op === "inspect") {
                dialog.groups = result.groups
                dialog.assets = result.assets
                dialog.revision = result.revision
                dialog.choosing = dialog.active !== null
                if (!dialog.assets.length) dialog.message = "请先导入视频或音频"
            } else if (op === "preview") {
                dialog.preview = result
                dialog.message = result.warnings.length ? result.warnings.join("，") :
                    result.segments.length + " 段，" + result.gaps.length + " 处机位缺口"
                apply.forceActiveFocus()
            } else dialog.close()
        }
        function onProjectChanged() {
            if (dialog.visible && dialog.project !== backend.projectPath) dialog.close()
        }
    }

    component ValueField: TextField {
        selectByMouse: true
        color: backend.displaySkin.text
        background: Rectangle {
            radius: 5
            border.color: backend.displaySkin.buttonBorder
            color: backend.displaySkin.bg
        }
        onTextEdited: dialog.resetPreview()
    }
    component Caption: Text {
        color: backend.displaySkin.text
        font.pixelSize: 14
        elide: Text.ElideMiddle
    }
    contentItem: ColumnLayout {
        spacing: 10
        RowLayout {
            visible: dialog.active !== null
            enabled: !dialog.busy
            MdButton { text: "当前切镜"; primary: dialog.choosing; onClicked: dialog.choosing = true }
            MdButton { text: "新建机位组"; primary: !dialog.choosing; onClicked: dialog.choosing = false }
        }
        ColumnLayout {
            visible: dialog.choosing && dialog.active !== null
            Layout.fillHeight: true
            Caption {
                text: dialog.active ? (dialog.active.shot.stale ? "机位片段已发生变化" :
                      "第 " + dialog.active.shot.begin + " – " + (dialog.active.shot.end-1) + " 帧") : ""
            }
            ListView {
                id: switching
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 6
                model: dialog.active ? dialog.active.shot.available : []
                delegate: MdButton {
                    required property string modelData
                    width: switching.width - 16
                    primary: !!dialog.active && dialog.active.shot.cameraId === modelData
                    text: dialog.labelFor(modelData)
                    enabled: !!dialog.active && !dialog.active.shot.stale && !dialog.busy && !primary
                    onClicked: dialog.run({action:"switch", groupId:dialog.active.group.groupId,
                                      cameraId:modelData, frame:backend.playhead, requestId:dialog.newId(),
                                      expectedRevision:dialog.revision})
                }
                ScrollBar.vertical: ScrollBar {}
            }
        }
        ColumnLayout {
            visible: !dialog.choosing
            enabled: !dialog.busy
            Layout.fillHeight: true
            Layout.fillWidth: true
            RowLayout {
                Repeater {
                    model: [{name:"时间码",value:"timecode"},{name:"声音",value:"audio"},{name:"手动",value:"manual"}]
                    MdButton {
                        required property var modelData
                        text: modelData.name
                        primary: dialog.mode === modelData.value
                        onClicked: {
                            if (!primary) {
                                dialog.mode = modelData.value
                                dialog.updateRows(dialog.rows.map(r => Object.assign({},r,{offset:0})))
                            }
                        }
                    }
                }
                Item { Layout.fillWidth: true }
                Caption { text: "起始帧 " + backend.playhead }
            }
            RowLayout {
                Caption { text: "切点帧号" }
                ValueField {
                    id: cuts
                    objectName: "multicamCuts"
                    Layout.fillWidth: true
                    validator: RegularExpressionValidator { regularExpression: /[\d\s,，]*/ }
                }
            }
            ListView {
                id: source
                objectName: "multicamAssets"
                Layout.fillHeight: true
                Layout.fillWidth: true
                clip: true
                spacing: 2
                model: dialog.assets
                delegate: MdButton {
                    required property var modelData
                    width: source.width - 16
                    textAlignment: Text.AlignLeft
                    flat: true
                    text: (dialog.selected(modelData) ? "✓   " : "＋   ") +
                          (modelData.folder ? modelData.folder + " / " : "") + modelData.label
                    onClicked: dialog.choose(modelData)
                }
                ScrollBar.vertical: ScrollBar {}
            }
            Caption {
                visible: dialog.rows.length > 0
                text: dialog.mode === "manual" ? "源偏移（毫秒）" : "对齐修正（毫秒）"
            }
            ListView {
                id: selected
                objectName: "multicamSelection"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                spacing: 5
                model: dialog.rows
                delegate: RowLayout {
                    id: row
                    required property int index
                    required property var modelData
                    readonly property var match: dialog.preview ? dialog.preview.alignments.find(a => a.assetVersionId === modelData.assetVersionId) : null
                    width: selected.width - 16
                    spacing: 5
                    Caption { text: row.modelData.label; Layout.fillWidth: true; Layout.minimumWidth: 32 }
                    Caption {
                        visible: !!row.match
                        text: row.match ? row.match.offsetMs + " ms" + (dialog.mode === "audio" ?
                              " · " + Math.round(row.match.confidence*100) + "%" : "") : ""
                    }
                    MdButton {
                        text: row.index && dialog.rows[row.index-1].cameraId === row.modelData.cameraId ? "拆开" : "并上"
                        visible: row.index > 0
                        onClicked: dialog.groupRow(row.index)
                    }
                    MdButton {
                        text: "主机"
                        primary: dialog.rows.length > 0 && row.modelData.cameraId === dialog.rows[0].cameraId
                        onClicked: dialog.lead(row.index)
                    }
                    MdButton {
                        text: "主音"
                        enabled: row.modelData.hasAudio
                        primary: dialog.audioId === row.modelData.cameraId
                        onClicked: { dialog.audioId = row.modelData.cameraId; dialog.resetPreview() }
                    }
                    ValueField {
                        enabled: row.index > 0
                        Layout.preferredWidth: 98
                        text: String(row.modelData.offset)
                        validator: IntValidator {}
                        onTextEdited: row.modelData.offset = Number(text)
                    }
                }
                ScrollBar.vertical: ScrollBar {}
            }
        }
        Caption {
            Layout.fillWidth: true
            visible: text.length > 0
            text: dialog.busy ? "正在处理…" : dialog.message
            wrapMode: Text.Wrap
            maximumLineCount: 3
        }
        RowLayout {
            Layout.alignment: Qt.AlignHCenter
            MdButton {
                text: dialog.busy ? "停止" : "取消"
                onClicked: { if (dialog.busy) backend.cancelMulticam(); else dialog.close() }
            }
            MdButton {
                id: apply
                objectName: "multicamApply"
                visible: !dialog.choosing
                primary: true
                enabled: !dialog.busy && dialog.rows.length >= 2 && dialog.audioId !== ""
                text: !dialog.preview ? "预演" : dialog.preview.reviewRequired ? "确认偏移并叠轨" : "确认叠轨"
                onEnabledChanged: if (enabled && dialog.visible) forceActiveFocus()
                onClicked: dialog.confirm()
            }
        }
    }
}
