import QtQuick
import QtQuick.Layouts
import Manduo

// Observe committed changes only. No business command depends on a frame, a target or a timer.
Item {
    id: root
    required property var bin
    required property var timeline
    required property Item sourceScreen
    required property Item progressScreen
    property string phase: ""
    property string stage: ""
    property string analysis: ""
    property int completed: 0
    property int total: 0
    property bool skipped: false
    property var batch: []
    property int pageStart: 0
    property int pageEnd: 0
    property var oldAssets: new Set()
    property string importName: ""
    property var deferred: []
    property var pending: new Map()
    property int revision: 0
    property string project: ""
    property var previous: null
    readonly property bool inPool: phase === "pool"
    readonly property string count: total > 0 ? completed + " / " + total : ""
    readonly property string summary: phase ? stage + "  " + count : ""
    readonly property bool presenting: phase !== "" && !skipped
    readonly property string operation: inPool ? "媒体池" : phase === "cut" ? "时间线" :
        phase === "analysis" ? "素材分析" : "导入素材"

    function waiting(area, id) {
        const changed = revision
        if (!presenting) return false
        if (area === "pool" && phase === "prepare") return !oldAssets.has(id)
        return pending.has(area + "/" + id)
    }
    function clear() {
        effect.stop()
        phase = ""
        completed = total = 0
        batch = []
        oldAssets = new Set()
        importName = ""
        pending = new Map()
        deferred = []
        ++revision
    }
    function skip() {
        const preparing = phase === "prepare" || phase === "analysis"
        effect.stop()
        skipped = preparing
        if (!preparing) clear()
    }
    function start(entries, area) {
        phase = area
        stage = area === "pool" ? "正在送入媒体池" : "正在放入时间线"
        completed = 0
        total = entries.length
        batch = entries
        for (const item of entries) pending.set(area + "/" + item.id, true)
        ++revision
        playPage(0)
    }
    function playPage(first) {
        pageStart = first
        pageEnd = batch.length
        if (inPool) {
            const page = Math.floor(batch[first].binIndex / 60)
            for (let i = first+1; i < batch.length; ++i) {
                if (Math.floor(batch[i].binIndex / 60) !== page) { pageEnd=i; break }
            }
            bin.refreshHits(page)
        }
        effect.play(batch.slice(first,pageEnd),batch.length)
    }
    function advance() {
        const next = deferred
        clear()
        if (next.length) start(next, "cut")
        else if (analysis) {
            phase = "analysis"
            stage = analysis
            effect.prepare(0)
        }
    }

    // A switch establishes a baseline. Reopening a saved project never replays its old edits.
    function sequenceChanged() {
        const path = backend.projectPath
        const seq = timeline.seq
        const baseline = previous
        previous = seq
        if (path !== project || !baseline) {
            project = path
            oldAssets = new Set()
            analysis = ""
            if (phase !== "prepare") clear()
            return
        }
        if (!path || skipped) return
        const old = new Map(), additions = []
        for (const track of (baseline.videoTracks || []).concat(baseline.audioTracks || []))
            for (const clip of track.clips || []) old.set(clip.clipId, clip.assetVersionId)
        for (const track of (seq.videoTracks || []).concat(seq.audioTracks || [])) {
            for (const clip of track.clips || []) {
                if (old.get(clip.clipId) === clip.assetVersionId) continue
                const kind = track.kind === "audio" ? "audio" : "video"
                additions.push({ id:"clip:" + clip.clipId, trackId:track.trackId, kind,
                    begin:clip.timeline.begin, end:clip.timeline.end,
                    thumbUrl:backend.existingThumbUrl(clip.assetVersionId),
                    label:backend.assetDisplayName(clip.assetVersionId) })
            }
        }
        const cues = new Set((baseline.captions || []).map(c => JSON.stringify([c.language,c.begin,c.end,c.text,c.title])))
        ;(seq.captions || []).forEach((c,i) => {
            if (!cues.has(JSON.stringify([c.language,c.begin,c.end,c.text,c.title])))
                additions.push({ id:"cue:" + i, index:i, kind:"caption", begin:c.begin, end:c.end, label:c.text })
        })
        if (!additions.length) return
        if (phase === "prepare" || batch.length) {
            for (const e of additions) pending.set("cut/" + e.id, true)
            deferred = deferred.concat(additions)
            ++revision
        } else start(additions, "cut")
    }
    Connections {
        target: root.timeline
        function onSeqChanged() { root.sequenceChanged() }
    }
    Component.onCompleted: sequenceChanged()
    Connections {
        target: backend
        function onPlayingChanged() {
            if (backend.playing && backend.activeMonitor === "source" && root.presenting) root.skip()
        }
        function onImportFlowStarted(message) {
            if (root.phase !== "prepare") {
                root.clear()
                root.oldAssets = new Set(root.bin.hits.map(row=>row.assetVersionId))
                root.skipped = false
            }
            root.importName = message
            root.phase = "prepare"
            root.stage = message
            if (!root.skipped && !effect.running) effect.prepare(0)
        }
        function onSyncProgressChanged() {
            if (root.phase === "prepare" && backend.syncProgress) root.stage = backend.syncProgress
        }
        function onImportThumbProgress(done, size) {
            if (root.phase !== "prepare") return
            root.stage = "正在准备缩略图"
            root.completed = done
            if (root.total !== size && !root.skipped) effect.prepare(size)
            root.total = size
        }
        function onImportThumbsPrepared(items) {
            if (root.skipped || !items.length) {
                root.skipped = false
                if (root.phase === "prepare") root.advance()
                return
            }
            root.start(items, "pool")
        }
        function onAgentAnalysisProgress(message, done, size) {
            root.analysis = message
            if (root.phase && root.phase !== "analysis") return
            if (!message) {
                root.skipped = false
                root.clear()
                return
            }
            if (!root.phase) effect.prepare(size)
            root.phase = "analysis"
            root.stage = message
            root.total = size
            root.completed = done
        }
    }

    MdMotionFlow {
        id: effect
        anchors.fill: parent
        sourceItem: root.sourceScreen
        targetFor: function(index) {
            const item = root.batch[root.pageStart + index]
            if (!item) return Qt.rect(0,0,0,0)
            return root.inPool ? root.bin.targetRect(item, effect) : root.timeline.flowRect(item, effect, false)
        }
        onLaunching: index => {
            const item = root.batch[root.pageStart + index]
            if (root.inPool) root.bin.followImport(item)
            else {
                root.stage = "正在放入" + ({video:"视频",audio:"音频",caption:"字幕"})[item.kind]
                root.timeline.flowRect(item, effect, true)
            }
        }
        onLanded: index => {
            root.pending.delete(root.phase + "/" + root.batch[root.pageStart + index].id)
            ++root.completed
            ++root.revision
        }
        onFinished: {
            if (root.pageEnd < root.batch.length && root.completed === root.pageEnd)
                root.playPage(root.pageEnd)
            else root.advance()
        }
    }

    Rectangle {
        id: panel
        parent: root.progressScreen
        anchors.fill: parent
        visible: root.presenting
        z: 50
        color: backend.displaySkin.mediaMatte
        MouseArea { anchors.fill: parent }
        ColumnLayout {
            anchors.centerIn: parent
            width: Math.max(0, parent.width - Math.min(68, parent.width * .14))
            spacing: Math.max(3, Math.min(15, (parent.height - 110) / 4))
            RowLayout {
                visible: panel.height > 130
                Layout.fillWidth: true
                Text { text: root.operation; font.pixelSize: 13; color: backend.displaySkin.accentInk }
                Text {
                    text: backend.projectName
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignRight
                    elide: Text.ElideMiddle
                    textFormat: Text.PlainText
                    font.pixelSize: 12
                    color: backend.displaySkin.textMuted
                }
            }
            Text {
                text: root.stage
                textFormat: Text.PlainText
                color: backend.displaySkin.text
                Layout.fillWidth: true
                font.pixelSize: panel.width > 320 && panel.height > 150 ? 20 : 15
                font.weight: Font.DemiBold
                wrapMode: Text.WrapAnywhere
                maximumLineCount: panel.height > 130 ? 2 : 1
                elide: Text.ElideRight
            }
            Text {
                Layout.fillWidth: true
                text: root.analysis && root.phase !== "analysis" ? root.analysis :
                      root.inPool && root.completed < root.batch.length ? (root.batch[root.completed].label || "") :
                      root.phase === "prepare" && root.importName !== root.stage ? root.importName : ""
                visible: text.length > 0 && panel.height > 170
                color: backend.displaySkin.textMuted
                textFormat: Text.PlainText
                font.pixelSize: 13
                elide: Text.ElideRight
            }
            Rectangle {
                Layout.fillWidth: true
                height: 4
                radius: 2
                clip: true
                color: backend.displaySkin.border
                Rectangle {
                    height: parent.height
                    radius: 2
                    color: backend.displaySkin.accentFill
                    width: parent.width * (root.total ? root.completed / root.total : .24)
                    x: root.total ? 0 : (parent.width - width) * sweep.value
                    QtObject {
                        id: sweep
                        property real value: 0
                        SequentialAnimation on value {
                            running: panel.visible && !root.total
                            loops: Animation.Infinite
                            NumberAnimation { from: 0; to: 1; duration: 690; easing.type: Easing.InOutSine }
                            NumberAnimation { from: 1; to: 0; duration: 690; easing.type: Easing.InOutSine }
                        }
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                Text { text: root.count; color: backend.displaySkin.text; font.pixelSize: 14; Layout.fillWidth: true }
                MdButton { objectName: "skipMotion"; text: "跳过动画"; pixelSize: 12; onClicked: root.skip() }
            }
        }
    }
}
