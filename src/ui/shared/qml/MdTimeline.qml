import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Rectangle {
    id: root
    objectName: "timeline"
    color: backend.displaySkin.bg
    border.width: backend.agentRunActive && backend.agentFollowLive ? 2 : 0
    border.color: backend.displaySkin.accentFill

    signal editCaption(int index)
    property var seq: ({})
    property string sequenceText
    property string sequenceProject
    required property var presentation
    function flowRect(entry, layer, follow) {
        const isCue = entry.kind === "caption"
        const pane = isCue ? captionLanes : entry.kind === "audio" ? audioPane : videoPane
        const row = isCue ? captionLanes.contentItem : pane.trackItem(entry.trackId)
        if (!row || !pane.visible) return Qt.rect(0,0,0,0)
        const top = isCue ? 20 * (ruler.layoutRows.offsets[entry.index] ?? 0) : 3
        const h = isCue ? 19 : row.height - 6
        const widthPx = Math.max(isCue ? 1 : 8, (entry.end-entry.begin) * pixelsPerFrame)
        if (follow) {
            const y = row.mapToItem(pane,0,top).y
            if (y < 0 || y+h > pane.height)
                pane.contentY = Math.max(0, Math.min(pane.contentHeight-pane.height,pane.contentY+y-pane.height/2+h/2))
            if (xOf(entry.begin) >= pane.width-5 || xOf(entry.begin)+widthPx <= nameWidth)
                panTo(entry.begin*pixelsPerFrame-(pane.width-nameWidth)*.2)
        }
        const x = Math.max(nameWidth,xOf(entry.begin))
        const w = Math.min(pane.width,xOf(entry.begin)+widthPx)-x
        const y = row.mapToItem(pane,0,top).y
        if (w <= 0 || y+h <= 0 || y >= pane.height) return Qt.rect(0,0,0,0)
        return pane.mapToItem(layer,x,Math.max(y,0),w,Math.min(pane.height,y+h)-Math.max(0,y))
    }
    property real pixelsPerFrame: Number(backend.layoutValue("timelineScale", 0.8))
    property bool speedLaneOpen: Boolean(backend.layoutValue("speedLaneOpen", false))
    readonly property bool selectedClipOnVideo: {
        const cid = backend.selectedClipId
        if (!cid) return true
        for (const t of root.videoTracks) for (const c of (t.clips || [])) if (c.clipId === cid) return true
        return false
    }
    property int nameWidth: Number(backend.layoutValue("trackNameWidth", 132))
    property real scrollX: 0
    property bool snapEnabled: Boolean(backend.layoutValue("timelineSnap", true))
    MdDialog {
        id: marker
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "时间线标记"
        property int frame: 0
        function showAt(pos) {
            backend.pause()
            frame=pos
            markerName.text=(root.seq.markers||[]).find(m=>m.frame===pos)?.name || ("标记 "+pos)
            open()
            markerName.forceActiveFocus()
            markerName.selectAll()
        }
        contentItem: RowLayout {
            TextField {
                id: markerName
                Layout.fillWidth:true
                color:backend.displaySkin.text
                maximumLength:120
                background:Rectangle { color:backend.displaySkin.bgSunken;radius:3 }
                onAccepted: if (markerName.text.trim() && backend.setMarker(marker.frame,markerName.text)) marker.close()
            }
            MdButton { text:"移除";onClicked:if (backend.setMarker(marker.frame,"")) marker.close() }
            MdButton { text:"确定";enabled:!!markerName.text.trim();onClicked:if (backend.setMarker(marker.frame,markerName.text)) marker.close() }
        }
    }
    MdDialog {
        id: rangeDraft
        objectName:"rangeDraft"
        parent:Overlay.overlay
        anchors.centerIn:parent
        property var report:({})
        function present(action,label) {
            report=backend.previewRangeEdit(action)
            if (report.range) {heading=label+"  "+report.range+" · "+report.frames+" 帧";open()}
        }
        onClosed:backend.cancelRangeEdit()
        contentItem: ColumnLayout {
            ListView {
                Layout.preferredHeight:Math.min(265,count*26)
                Layout.fillWidth:true
                model:rangeDraft.report.changes||[]
                clip:true
                ScrollBar.vertical:ScrollBar {}
                delegate:Text {
                    required property string modelData
                    text:modelData
                    textFormat:Text.PlainText
                    height:26
                    color:backend.displaySkin.text
                }
            }
            RowLayout {
                Layout.alignment:Qt.AlignRight
                MdButton {text:"取消";onClicked:rangeDraft.close()}
                MdButton {text:"应用";onClicked:{backend.applyRangeEdit();rangeDraft.close()}}
            }
        }
    }
    MdDialog {
        id: roll
        objectName:"rollDialog"
        heading:"滚动修剪"
        anchors.centerIn:parent
        parent:Overlay.overlay
        width:Math.min(780,root.width-16)
        property var range:({})
        property int offset:0
        property int rendered:0
        property bool valid:false
        property bool busy:backend.trimState==="busy"
        function showCut() {
            if (busy) return
            range=backend.rollLimits()
            offset=0
            valid=false
            open()
            if (range.clip) preview()
        }
        function preview() {
            rendered=offset
            valid=backend.rollAt(range.clip,range.revision,offset,true)
        }
        Timer {id:debounce;interval:125;onTriggered:if (roll.visible && !roll.busy) roll.preview()}
        onBusyChanged:if (!busy && visible && rendered!==offset) debounce.restart()
        onOffsetChanged:if (visible && range.clip) {valid=false;debounce.restart()}
        contentItem:ColumnLayout {
            Text {
                Layout.fillWidth:true
                color:backend.displaySkin.text
                text:!roll.range.clip?"请选择有相邻片段的未锁定剪点":roll.busy?"正在读取剪点":
                    !roll.valid || backend.trimState==="error"?"请检查素材、轨道关联与可用余量":
                    "偏移 "+roll.offset+" 帧     可向前 "+roll.range.in+" 帧     向后 "+roll.range.out+" 帧"
            }
            RowLayout {
                visible:!!roll.range.clip
                Repeater {
                    model:2
                    ColumnLayout {
                        required property int index
                        Image {
                            Layout.fillWidth:true
                            Layout.preferredHeight:195
                            fillMode:Image.PreserveAspectFit
                            cache:false
                            source:roll.valid && !roll.busy && backend.trimState!=="error" ?
                                "image://monitor/cut/"+(parent.index?"right/":"left/")+backend.trimState:""
                        }
                        Text {
                            color:backend.displaySkin.text
                            text:(parent.index?"后段首帧 ":"前段尾帧 ")+((roll.range.cut||0)+roll.offset+parent.index-1)
                        }
                    }
                }
            }
            RowLayout {
                visible:!!roll.range.clip
                MdButton {text:"−1";enabled:roll.offset> -roll.range.in;onClicked:roll.offset--}
                Slider {
                    Layout.fillWidth:true
                    from:-(roll.range.in||0);to:roll.range.out||0
                    stepSize:1;value:roll.offset
                    onMoved:roll.offset=Math.round(value)
                }
                MdButton {text:"+1";enabled:roll.offset<roll.range.out;onClicked:roll.offset++}
                MdButton {text:"取消";onClicked:roll.close()}
                MdButton {
                    text:"应用"
                    enabled:roll.valid && !roll.busy && roll.offset!==0 && roll.offset===roll.rendered && backend.trimState!=="error"
                    onClicked:if (backend.rollAt(roll.range.clip,roll.range.revision,roll.offset,false)) roll.close()
                }
            }
        }
    }
    MdDialog {
        id: duck
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading:"配乐避让对白"
        property var points:[]
        property int rev:0
        property string music:""
        property string speech:""
        function run(commit) {
            points=backend.duckMusic(music,speech,Number(depth.text),Number(ramp.text),rev,commit)
            graph.requestPaint()
            if (commit && points.length) close()
        }
        onAboutToShow: {
            rev=backend.revision
            music=backend.selectedClipId
            points=[]
            speech=""
        }
        contentItem: ColumnLayout {
            RowLayout {
                MdButton {
                    text:duck.speech || "选择对白轨"
                    onClicked:dialogues.popup()
                    MdMenu {
                        id:dialogues
                        Repeater {
                            model:root.audioTracks
                            MenuItem {
                                required property var modelData
                                text:modelData.trackId+" "+(modelData.name||"")
                                enabled:!modelData.muted && !modelData.clips.some(c=>c.clipId===duck.music)
                                onTriggered:{duck.speech=modelData.trackId;duck.points=[]}
                            }
                        }
                    }
                }
                Text {text:"降低 dB";color:backend.displaySkin.text}
                TextField {
                    id:depth;text:"12";Layout.preferredWidth:48
                    color:backend.displaySkin.text
                    validator:IntValidator{bottom:1;top:48}
                    onTextEdited:duck.points=[]
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
                Text {text:"缓变帧";color:backend.displaySkin.text}
                TextField {
                    id:ramp;text:"6";Layout.preferredWidth:48
                    color:backend.displaySkin.text
                    validator:IntValidator{bottom:1;top:300}
                    onTextEdited:duck.points=[]
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
            }
            Canvas {
                id:graph
                Layout.fillWidth:true;Layout.preferredHeight:90
                visible:duck.points.length>0
                onVisibleChanged:if (visible) requestPaint()
                onPaint: {
                    const ctx=getContext("2d")
                    ctx.fillStyle=backend.displaySkin.bgSunken
                    ctx.fillRect(0,0,width,height)
                    ctx.strokeStyle=backend.displaySkin.accentFill
                    ctx.lineWidth=2
                    ctx.beginPath()
                    for (const point of duck.points) ctx.lineTo(point.x*width,5-point.db/48*(height-10))
                    ctx.stroke()
                }
            }
            Text {Layout.fillWidth:true;wrapMode:Text.Wrap;color:backend.displaySkin.text;text:duck.points.length?"":backend.statusText}
            RowLayout {
                MdButton {text:"取消";onClicked:duck.close()}
                MdButton {text:"预演包络";enabled:!!duck.speech && depth.acceptableInput && ramp.acceptableInput;onClicked:duck.run(false)}
                MdButton {text:"应用";enabled:duck.points.length>0;onClicked:duck.run(true)}
            }
        }
    }
    MdDialog {
        id: voice
        objectName: "voiceDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "录制旁白"
        property bool busy: !!backend.voiceState
        property var inputs: []
        property int device: 0
        onAboutToShow: {device=0;inputs=[""].concat(Array.from(backend.voiceDevices()))}
        onAboutToHide: if (busy) backend.endVoice(false)
        closePolicy: busy ? Popup.NoAutoClose : Popup.CloseOnEscape | Popup.CloseOnPressOutside
        contentItem: ColumnLayout {
            MdButton {
                Layout.fillWidth: true
                text: voice.inputs[voice.device] || "系统默认麦克风"
                enabled: !voice.busy
                onClicked: voiceMenu.popup()
                MdMenu {
                    id: voiceMenu
                    Repeater {
                        model:voice.inputs
                        MenuItem {
                            required property int index
                            required property string modelData
                            text:modelData || "系统默认麦克风"
                            onTriggered:voice.device=index
                        }
                    }
                }
            }
            RowLayout {
                enabled: !voice.busy
                Text {text:"倒数（秒）";color:backend.displaySkin.text}
                TextField {
                    id: count
                    text:"3"
                    Layout.preferredWidth:50
                    color:backend.displaySkin.text
                    validator:IntValidator {bottom:0;top:10}
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
                Text {text:"延迟补偿（毫秒）";color:backend.displaySkin.text}
                TextField {
                    id: delay
                    text:"0"
                    Layout.preferredWidth:60
                    color:backend.displaySkin.text
                    validator:IntValidator {bottom:0;top:2000}
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:4}
                }
            }
            Text {Layout.fillWidth:true;wrapMode:Text.Wrap;color:backend.displaySkin.text;text:backend.voiceState || backend.statusText}
            RowLayout {
                MdButton {text:"取消";onClicked:{if (voice.busy) backend.endVoice(false);voice.close()}}
                MdButton {
                    visible:!voice.busy
                    text:"重录并静音上一条"
                    enabled:count.acceptableInput && delay.acceptableInput
                    onClicked:backend.beginVoice(voice.inputs[voice.device],Number(count.text),Number(delay.text),true)
                }
                MdButton {
                    text:voice.busy?"停止并保存":"开始录音"
                    enabled:voice.busy ? backend.voiceState.startsWith("正在") : count.acceptableInput && delay.acceptableInput
                    onClicked: {
                        if (voice.busy) { if (backend.endVoice(true)) voice.close() }
                        else backend.beginVoice(voice.inputs[voice.device],Number(count.text),Number(delay.text),false)
                    }
                }
            }
        }
    }
    MdDialog {
        id: processingDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "处理片段"
        width: 475
        property bool pitch:true
        function run(op,value) {
            if (backend.processClip(op,value,pitch)) close()
        }
        component ValueBox: TextField {
            Layout.preferredWidth: 70
            selectByMouse: true
            color:backend.displaySkin.text
            background:Rectangle {color:backend.displaySkin.bgSunken;radius:4;border.color:backend.displaySkin.border}
        }
        contentItem:ColumnLayout {
            RowLayout {
                ValueBox { id:speedPercent;text:"100";validator:IntValidator{bottom:50;top:200} }
                Text {text:"%";color:backend.displaySkin.text}
                MdButton {text:"保持音调";flat:!processingDialog.pitch;onClicked:processingDialog.pitch=!processingDialog.pitch}
                MdButton {text:"变速";enabled:speedPercent.acceptableInput;onClicked:processingDialog.run("speed",Number(speedPercent.text)/100)}
            }
            RowLayout {
                MdButton {text:"倒放";onClicked:processingDialog.run("reverse",1)}
                MdButton {text:"定格播放头画面";onClicked:processingDialog.run("freeze",1)}
            }
            RowLayout {
                ValueBox {id:amount;text:"12";validator:IntValidator{bottom:1;top:97}}
                Text {text:"dB";color:backend.displaySkin.text}
                MdButton {text:"降噪";enabled:amount.acceptableInput;onClicked:processingDialog.run("denoise",Number(amount.text))}
            }
            RowLayout {
                ValueBox {id:loudness;text:"-16";validator:IntValidator{bottom:-36;top:-5}}
                Text {text:"LUFS";color:backend.displaySkin.text}
                MdButton {text:"响度归一";enabled:loudness.acceptableInput;onClicked:processingDialog.run("normalize",Number(loudness.text))}
            }
            Text {Layout.fillWidth:true;elide:Text.ElideRight;color:backend.displaySkin.text;text:backend.statusText}
        }
    }
    MdDialog {
        id: dissolve
        parent: Overlay.overlay
        anchors.centerIn:parent
        property int limit:0
        heading:"片尾叠化与交叉淡化"
        onOpened:{
            limit=backend.transitionFrames()
            blendFrames.text=String(Math.min(limit,12))
        }
        contentItem: ColumnLayout {
            Text {
                color:backend.displaySkin.text
                text:dissolve.limit?"可用余量 "+dissolve.limit+" 帧":"请检查相邻剪点、锁轨及下一片段的源入点"
            }
            RowLayout {
                TextField {
                    id:blendFrames
                    Layout.preferredWidth:80
                    color:backend.displaySkin.text
                    validator:IntValidator {bottom:1;top:dissolve.limit}
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:3}
                }
                Text {text:"帧";color:backend.displaySkin.text}
                MdButton {text:"取消";onClicked:dissolve.close()}
                MdButton {text:"确定";enabled:dissolve.limit>0 && blendFrames.acceptableInput;onClicked:if (backend.transitionFrames(Number(blendFrames.text))) dissolve.close()}
            }
        }
    }
    property bool autoFollow: Boolean(backend.layoutValue("autoFollow",true))
    Connections {
        target: backend
        function onPlayheadChanged() {
            if (!root.autoFollow || !backend.playing || backend.activeMonitor!=="program") return
            const x=root.xOf(backend.playhead)
            if (x>root.width-20 || x<root.nameWidth)
                root.panTo(backend.playhead*root.pixelsPerFrame-(root.width-root.nameWidth)*0.2)
        }
        function onTimelineCommand(command) {
            if (command==="timeline.leftRipple" || command==="timeline.rightRipple") {
                if (!root.pendingClipEdit && !dragGhost.shown && !rangeDraft.visible)
                    rangeDraft.present(command,command==="timeline.leftRipple"?"向前波纹剪辑":"向后波纹剪辑")
                return
            }
            if (command==="timeline.marker") {marker.showAt(backend.playhead);return}
            if (command==="timeline.follow") {
                root.autoFollow=!root.autoFollow
                backend.setLayoutValue("autoFollow",root.autoFollow)
            } else if (command==="timeline.fit" || command==="timeline.range") {
                let marked=command==="timeline.range" && backend.programOut>backend.programIn
                let a=marked?backend.programIn:0, b=marked?backend.programOut:root.lastFrame
                root.zoomAt((root.width-root.nameWidth-24)/Math.max(1,b-a),root.nameWidth)
                root.panTo(a*root.pixelsPerFrame-8)
            } else {
                const forward=command==="timeline.next" || command==="timeline.nextMark"
                let edges=command.endsWith("Mark") ? (root.seq.markers || []).slice() : root.snapEdges.slice()
                if (!forward) edges.reverse()
                let edge=edges.find(e=>forward?e.frame>backend.playhead:e.frame<backend.playhead)
                if (!edge) return
                backend.activateMonitor("program")
                backend.setPlayhead(Math.min(edge.frame,Math.max(0,root.lastFrame-1)))
                root.panTo(backend.playhead*root.pixelsPerFrame-(root.width-root.nameWidth)/2)
            }
        }
    }
    property int snapGuideFrame: -1
    property var pendingClipEdit: null
    property bool assetGesture: false
    MdDialog {
        id: conflict
        objectName: "timelineConflict"
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "时间线已更新"
        closePolicy: Popup.CloseOnEscape
        property var draft: null
        property var report: ({})
        property bool attempted: false
        function present(edit, result) {
            draft = edit
            report = result
            attempted = false
            open()
            review.forceActiveFocus()
        }
        function reviewDraft() {
            const preview = !report.ok
            const result = backend.finishTimelineGesture(draft, report.revision, preview)
            if (result.ok && !preview) { close(); return }
            report = result
            attempted = !result.conflict
        }
        onClosed: draft = null
        contentItem: ColumnLayout {
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                textFormat: Text.PlainText
                color: backend.displaySkin.text
                text: {
                    const d=conflict.draft, r=conflict.report
                    if (!d) return ""
                    const before=d.clipId ? "　"+d.originTrack+"  ["+d.originBegin+", "+d.originEnd+")" : ""
                    const now=d.clipId ? "　"+(r.range || "片段已删除或替换") : ""
                    return "拖动前 · 版本 "+d.revision+before+"\n当前 · 版本 "+r.revision+now
                            +"\n草稿　"+d.trackId+"  ["+d.begin+", "+d.end+")"
                }
            }
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                visible: conflict.attempted
                text: conflict.report.ok ? "预演通过，可应用草稿" : "无法应用，请检查素材、已选片段、轨道锁定和目标空位"
                color: backend.displaySkin.text
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton { text: "放弃草稿"; onClicked: conflict.close() }
                MdButton {
                    id: review
                    text: conflict.report.ok ? "应用草稿" : "重新预演"
                    enabled: !!conflict.report.available
                    onClicked: conflict.reviewDraft()
                }
            }
        }
    }
    property var editingTrack: ({})
    MdDialog {
        id: mix
        parent: Overlay.overlay
        anchors.centerIn: parent
        property bool trackMode: false
        property string key: ""
        heading: trackMode ? "轨道混音" : "片段混音"
        function load(item,track) {
            trackMode=track
            key=track ? item.trackId : item.clipId
            const values=track ? item : item.audio
            gain.text=String(Math.round(values.gainDb*100)/100)
            panInput.text=String(Math.round((values.pan||0)*100))
            muted.checked=!!values.muted
            fadeIn.text=String(values.fadeInFrames||0)
            fadeOut.text=String(values.fadeOutFrames||0)
            open()
        }
        onOpened: applyMix.forceActiveFocus()
        component NumberInput: TextField {
            Layout.preferredWidth: 80
            selectByMouse: true
            color: backend.displaySkin.text
            background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
        }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                Text { text: "增益 dB"; color: backend.displaySkin.text }
                NumberInput { id: gain; validator: DoubleValidator { bottom: -96; top: 24; decimals: 2; locale: "C" } }
                Text { text: "声像 %"; color: backend.displaySkin.text }
                NumberInput { id: panInput; validator: IntValidator { bottom: -100; top: 100 } }
            }
            RowLayout {
                visible: !mix.trackMode
                Text { text: "淡入帧数"; color: backend.displaySkin.text }
                NumberInput { id: fadeIn; validator: IntValidator { bottom: 0 } }
                Text { text: "淡出帧数"; color: backend.displaySkin.text }
                NumberInput { id: fadeOut; validator: IntValidator { bottom: 0 } }
            }
            RowLayout {
                MdButton { id: muted; checkable: true; text: checked?"取消静音":"静音"; flat: !checked }
                MdButton { text: "复位"; onClicked: { gain.text=panInput.text=fadeIn.text=fadeOut.text="0"; muted.checked=false } }
                Item { Layout.fillWidth: true }
                MdButton {
                    id: applyMix
                    text: "确定"
                    enabled: gain.acceptableInput && panInput.acceptableInput && fadeIn.acceptableInput && fadeOut.acceptableInput
                    onClicked: if (backend.setMix(mix.trackMode,mix.key,Number(gain.text),Number(panInput.text)/100,muted.checked,Number(fadeIn.text),Number(fadeOut.text))) mix.close()
                }
            }
        }
    }
    MdDialog {
        id: trackSettings
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "轨道 · " + (root.editingTrack.trackId || "")
        property var row: root.editingTrack
        function change(op,val) {
            const id = row.trackId
            close()
            backend.editTrack(id,op,String(val))
        }
        onOpened: { trackName.text = row.name || row.trackId; saveName.forceActiveFocus() }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                TextField {
                    id: trackName
                    Layout.fillWidth: true
                    color: backend.displaySkin.text
                    background: Rectangle { radius: 4; color: backend.displaySkin.bgSunken }
                }
                MdButton { id: saveName; text: "重命名"; onClicked: trackSettings.change("rename",trackName.text) }
            }
            RowLayout {
                MdButton { text: trackSettings.row.target?"取消目标":"设为目标"; onClicked: trackSettings.change("target",trackSettings.row.target?0:1) }
                MdButton { text: trackSettings.row.solo?"取消独听":"独听"; onClicked: trackSettings.change("solo",trackSettings.row.solo?0:1) }
                MdButton { visible: trackSettings.row.kind==="video"; text: trackSettings.row.hidden?"显示":"隐藏"; onClicked: trackSettings.change("hidden",trackSettings.row.hidden?0:1) }
                MdButton { text: trackSettings.row.locked?"解锁":"锁定"; onClicked: { backend.setTrackLocked(trackSettings.row.trackId,!trackSettings.row.locked); trackSettings.close() } }
            }
            RowLayout {
                MdButton { text: "混音"; onClicked: { trackSettings.close(); mix.load(root.editingTrack,true) } }
                MdButton { text: "上移"; onClicked: trackSettings.change("up","") }
                MdButton { text: "下移"; onClicked: trackSettings.change("down","") }
                MdButton { text: "添加同类轨"; onClicked: { backend.invokeAction(trackSettings.row.kind==="video"?"track.addVideo":"track.addAudio"); trackSettings.close() } }
                MdButton { text: "删除轨道"; enabled: !trackSettings.row.locked; onClicked: deleteTrack.open() }
            }
        }
    }
    MdDialog {
        id: deleteTrack
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "删除 " + (root.editingTrack.trackId||"") + " 及其中 " + (root.editingTrack.clips||[]).length + " 个片段？"
        contentItem: RowLayout {
            Item { Layout.fillWidth: true }
            MdButton { text: "取消"; onClicked: deleteTrack.close() }
            MdButton { text: "确定"; onClicked: { deleteTrack.close(); trackSettings.change("remove",root.editingTrack.clips.length) } }
        }
    }
    property bool dropFeedbackPresented: false
    readonly property var allTracks: videoTracks.concat(audioTracks)
    readonly property var snapEdges: {
        const edges = [{frame: 0}]
        for (const track of allTracks) {
            for (const clip of track.clips || []) {
                edges.push({frame: clip.timeline.begin, clip: clip})
                edges.push({frame: clip.timeline.end, clip: clip})
            }
        }
        return edges.sort((a, b) => a.frame - b.frame)
    }
    // A preview lives until commit has replaced the sequence or the gesture is cancelled.
    property var trimDraft: null
    property var trackHeights: ({})
    readonly property var videoTracks: (seq.videoTracks || []).slice().reverse()
    readonly property var audioTracks: seq.audioTracks || []
    readonly property real frameRate: seq.frameRate ? seq.frameRate.num / seq.frameRate.den : 24
    readonly property int lastFrame: videoTracks.concat(audioTracks).reduce((end, track) =>
        (track.clips || []).reduce((trackEnd, clip) => clip.enabled === false ? trackEnd : Math.max(trackEnd, clip.timeline.end), end), 0)
    readonly property real maxScroll: Math.max(200, lastFrame + Math.ceil(frameRate * 2)) * pixelsPerFrame

    function reload() {
        // Keep the pressed delegate alive if an earlier writer finishes mid-drag.
        if (clipCaptured && sequenceProject === backend.projectPath) { reloadDeferred=true; return }
        reloadDeferred=false
        if (sequenceProject !== backend.projectPath && conflict.visible) conflict.close()
        const next = backend.sequenceJson || "{}"
        if (next === sequenceText && sequenceProject === backend.projectPath) return
        sequenceProject = backend.projectPath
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
    property real stripScale: pixelsPerFrame
    function zoomAt(next, x) {
        if (!saveZoom.running) stripScale = pixelsPerFrame
        const frame = Math.max(0, (x - nameWidth + scrollX) / pixelsPerFrame)
        pixelsPerFrame = Math.max(0.001, Math.min(8, next))
        panTo(nameWidth + frame * pixelsPerFrame - x)
        saveZoom.restart()
    }
    onMaxScrollChanged: if (scrollX > maxScroll) panTo(scrollX)
    Timer {
        id: saveZoom
        interval: 160
        onTriggered: {
            root.stripScale = root.pixelsPerFrame
            backend.setLayoutValue("timelineScale", root.pixelsPerFrame)
        }
    }
    Connections { target: backend; function onProjectChanged() { root.reload() } }
    Component.onCompleted: reload()
    Component.onDestruction: if (saveZoom.running) backend.setLayoutValue("timelineScale", pixelsPerFrame)

    // Keep one viewport of overscan. Preserve the captured delegate during edge scroll.
    property bool clipCaptured: false
    property bool reloadDeferred: false
    onClipCapturedChanged: if (!clipCaptured && reloadDeferred) reload()
    property int heldPage: 0
    // A commit can destroy the delegate before the next event loop turn.
    Timer { id: releaseCapture; interval: 0; onTriggered: root.clipCaptured=false }
    readonly property int pageSize: Math.max(128,Math.floor(body.width/4))
    readonly property int viewportPage: clipCaptured ? heldPage : Math.floor(scrollX/pageSize)
    function viewportClips(clips) {
        if (clips.length<40) return clips
        const left=(viewportPage-1)*pageSize/pixelsPerFrame
        const right=((viewportPage+2)*pageSize+body.width)/pixelsPerFrame
        let first=0, end=clips.length
        while (first<end) {
            const m=(first+end)>>>1
            if (clips[m].timeline.end<=left) first=m+1
            else end=m
        }
        end=first
        while(end<clips.length && clips[end].timeline.begin<right) ++end
        return clips.slice(first,end)
    }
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
    function sameGroup(first, other) {
        return first && other && (first.clipId === other.clipId
            || (!!first.linkGroupId && first.linkGroupId === other.linkGroupId))
    }
    readonly property var links: {
        const index=new Map()
        for (const t of allTracks) for (const clip of t.clips || []) {
            if (!clip.linkGroupId) continue
            if (!index.has(clip.linkGroupId)) index.set(clip.linkGroupId,[])
            index.get(clip.linkGroupId).push({track:t,clip:clip})
        }
        return index
    }
    function overlaps(track, begin, end, clip) {
        if (track.locked) return true
        // Timeline tracks are sorted and non-overlapping. Skip everything left of this drop.
        const items=track.clips || []
        let lo=0, hi=items.length
        while (lo<hi) {
            const mid=(lo+hi)>>>1
            if (items[mid].timeline.end<=begin) lo=mid+1
            else hi=mid
        }
        for (let i=lo;i<items.length && items[i].timeline.begin<end;++i)
            if (!sameGroup(clip,items[i])) return true
        return false
    }
    function canSnapClip(track, clip, begin, end, edge) {
        if (begin < 0 || begin >= end || overlaps(track, begin, end, clip)) return false
        const delta = begin - clip.timeline.begin
        if (edge === "in" && clip.sourceStart && clip.sourceStart.timeBase) {
            const tb = clip.sourceStart.timeBase
            if (clip.sourceStart.pts * tb.num * frameRate / tb.den + delta < -0.5) return false
        }
        if (!clip.linkGroupId) return true
        return !(links.get(clip.linkGroupId)||[]).some(entry => {
            const otherTrack=entry.track, member=entry.clip
            if (member.clipId === clip.clipId || !sameGroup(clip, member)) return false
            const linkedBegin = member.timeline.begin + delta
            const duration = edge === "move" ? member.timeline.end - member.timeline.begin : end - begin
            return linkedBegin < 0 || overlaps(otherTrack, linkedBegin, linkedBegin + duration, clip)
                || (otherTrack === track && begin < linkedBegin + duration && end > linkedBegin)
        })
    }
    function snapOffset(positions, clip, valid) {
        snapGuideFrame = -1
        if (!snapEnabled) return 0
        const radius = 8 / pixelsPerFrame
        let best = null
        for (const position of positions) {
            function consider(frame) {
                const delta = frame - position
                const distance = Math.abs(delta)
                if (distance > radius || (best && (distance > best.distance
                        || (distance === best.distance && frame >= best.frame)))) return
                if (valid(delta)) best = {distance: distance, frame: frame, delta: delta}
            }
            consider(backend.playhead)
            let first = 0
            let end = snapEdges.length
            while (first < end) {
                const middle = Math.floor((first + end) / 2)
                if (snapEdges[middle].frame < position - radius) first = middle + 1
                else end = middle
            }
            for (let i = first; i < snapEdges.length && snapEdges[i].frame <= position + radius; ++i) {
                const target = snapEdges[i]
                if (!sameGroup(clip, target.clip)) consider(target.frame)
            }
        }
        if (!best) return 0
        snapGuideFrame = best.frame
        return best.delta
    }
    property var queuedAsset: null
    property var lastAssetPreview: null
    Timer {
        interval: 30
        repeat: true
        running: !!root.lastAssetPreview && !root.pendingClipEdit
        onTriggered: {
            const item=root.lastAssetPreview
            if (!item) return
            const point=body.mapFromItem(null,item.position.x,item.position.y)
            const dx=point.x>=body.width-24?12:point.x>=root.nameWidth && point.x<root.nameWidth+24?-12:0
            if (dx) {
                root.panTo(root.scrollX+dx)
                root.queuedAsset=item
            }
        }
    }
    function queueAssetDrag(position,label,duration,info) {
        if (pendingClipEdit || clipCaptured) return
        if (!assetGesture) assetGesture=backend.beginTimelineGesture()
        if (assetGesture) queuedAsset={position:position,label:label,duration:duration,info:info}
    }
    FrameAnimation {
        running: !!root.queuedAsset
        onTriggered: {
            const item=root.queuedAsset
            if (!item) return
            root.queuedAsset=null
            root.lastAssetPreview=item
            root.previewAssetDrag(item.position,item.label,item.duration,item.info)
        }
    }
    function previewAsset(x, y, label, duration, info) {
        const row = rowAt(y)
        if (pendingClipEdit) return null
        let frame = frameAt(x)
        let allowed = x >= nameWidth && !!row && !row.modelData.locked
        if (info && allowed) allowed = (row.modelData.kind==="audio")===info.audio
        snapGuideFrame = -1
        const length = Math.max(1, duration || 1)
        const paired=info && info.linked
        const explicit=paired ? audioTracks.filter(track=>track.target) : []
        function partner(start) {
            return (explicit.length?explicit:audioTracks).find(t=>!overlaps(t,start,start+length,null))
        }
        function fits(start) {
            return start>=0 && !overlaps(row.modelData,start,start+length,null) && (!paired || !!partner(start))
        }
        if (allowed) {
            if (!info || !info.noSnap) frame += snapOffset(duration > 0 ? [frame, frame + duration] : [frame], null,delta=>fits(frame+delta))
            allowed = fits(frame)
        }
        const audio=allowed && paired ? partner(frame) : null
        const second=audio ? audioPane.trackItem(audio.trackId) : null
        showGhost(row, frame, duration > 0 ? Math.max(4, duration * pixelsPerFrame) : 100, label, allowed)
        audioGhost.shown=!!second
        if (second) {
            audioGhost.y=second.mapToItem(body,0,0).y
            audioGhost.height=second.height-2
        }
        return allowed ? {frame: frame, trackId: row.modelData.trackId,partner:audio?audio.trackId:""} : null
    }
    function previewAssetDrag(scenePosition, alias, duration, info) {
        const point = body.mapFromItem(null, scenePosition.x, scenePosition.y)
        if (point.x < 0 || point.y < 0 || point.x >= body.width || point.y >= body.height) {
            cancelAssetDrag()
            return null
        }
        return previewAsset(point.x, point.y, alias, duration,info)
    }
    function finishAssetDrag(scenePosition, assetId, alias, duration,info) {
        lastAssetPreview=queuedAsset=null
        const target = previewAssetDrag(scenePosition, alias, duration,info)
        if (!target || !info) {cancelAssetDrag();return}
        dropFeedbackPresented=false
        pendingClipEdit={edge:"asset",asset:assetId,token:info.token||"",begin:target.frame,trackId:target.trackId,
            end:target.frame+Math.max(1,duration||1), path:sequenceProject,
            paired:target.partner,projectId:info.projectId??backend.projectId,revision:info.revision??seq.revision}
    }
    function cancelAssetDrag() {
        lastAssetPreview=queuedAsset=null
        if (pendingClipEdit) return
        if (assetGesture) {backend.endTimelineGesture();assetGesture=false}
        snapGuideFrame = -1
        trimDraft = null
        dragGhost.shown = audioGhost.shown = false
    }

    FrameAnimation {
        running: !!root.pendingClipEdit
        onTriggered: {
            if (!root.dropFeedbackPresented) {
                root.dropFeedbackPresented = true
                return
            }
            root.flushPendingEdit()
        }
    }
    function flushPendingEdit() {
        if (!pendingClipEdit) return
        const edit = root.pendingClipEdit
        const result=backend.finishTimelineGesture(edit,edit.revision,false)
        if (result.conflict) conflict.present(edit,result)
        root.pendingClipEdit = null
        root.cancelAssetDrag()
    }

    function previewClip(control, mouse, edge) {
        const point = control.mapToItem(body, mouse.x, mouse.y)
        const delta = frameAt(point.x) - control.pressFrame
        const clip = control.gestureClip
        const duration = clip.timeline.end - clip.timeline.begin
        let begin = edge === "out" ? clip.timeline.begin
            : Math.max(0, Math.min(edge === "in" ? clip.timeline.end - 1 : Infinity, clip.timeline.begin + delta))
        let end = edge === "in" ? clip.timeline.end
            : edge === "out" ? Math.max(begin + 1, clip.timeline.end + delta) : begin + duration
        const origin = control.originRow
        const row = edge === "move" ? rowAt(point.y) : origin
        const track = row ? row.modelData : null
        let allowed = point.x >= nameWidth && !!track && !track.locked && track.kind === origin.modelData.kind
        snapGuideFrame = -1
        if (allowed && !(mouse.modifiers & Qt.AltModifier)) {
            const positions = edge === "move" ? [begin, end] : [edge === "in" ? begin : end]
            const adjustment = snapOffset(positions, clip, delta =>
                canSnapClip(track, clip, begin + (edge === "out" ? 0 : delta),
                    end + (edge === "in" ? 0 : delta), edge))
            if (edge !== "out") begin += adjustment
            if (edge !== "in") end += adjustment
        }
        if (allowed && (edge !== "move" || backend.selectedClips.length<=1))
            allowed=canSnapClip(track,clip,begin,end,edge)
        let label = control.dragLabel
        if (edge !== "move") {
            const inSource = begin >= control.trimBounds.begin && end <= control.trimBounds.end
            allowed = allowed && inSource
            label = allowed ? begin + " – " + end + "   ·   " + (end-begin) + " 帧"
                            : !inSource ? "素材时长不足" : "请检查轨道锁定与相邻片段"
            trimDraft = allowed ? {clip:clip, shift:begin-clip.timeline.begin, duration:end-begin} : null
        }
        showGhost(row, begin, Math.max(4, (end - begin) * pixelsPerFrame), label, allowed)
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
        property string ownerId
        property string ownerPath
        property var trimBounds
        property int pressRevision
        property var pressSelection
        property bool updated: false
        property bool canceledDrag: false
        function abortMove() {
            backend.endTimelineGesture()
            root.clipCaptured=false
            canceledDrag=true
            updated=false
            root.cancelAssetDrag()
        }
        Shortcut {sequence:"Esc";enabled:gesture.pressed && gesture.hasMoved;onActivated:gesture.abortMove()}
        FrameAnimation {
            running:gesture.pressed && gesture.updated
            onTriggered:{
                if (!gesture.updated || gesture.canceledDrag) return
                gesture.updated=false
                const p=gesture.mapFromItem(body,gesture.dragPoint.x,gesture.dragPoint.y)
                root.previewClip(gesture,{x:p.x,y:p.y,modifiers:gesture.dragModifiers},gesture.edge)
            }
        }
        property point dragPoint
        property int dragModifiers
        Timer {
            interval: 30
            repeat: true
            running: gesture.pressed && gesture.hasMoved && !gesture.canceledDrag
            onTriggered: {
                const dx=gesture.dragPoint.x
                const delta=dx<body.width-24 ? (dx<root.nameWidth+24 ? -12 : 0) : 12
                if (!delta) return
                root.panTo(root.scrollX+delta)
                const pt=gesture.mapFromItem(body,dx,gesture.dragPoint.y)
                root.previewClip(gesture,{x:pt.x,y:pt.y,modifiers:gesture.dragModifiers},gesture.edge)
            }
        }
        property string dragLabel
        hoverEnabled: true
        cursorShape: edge === "move" ? (pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor) : Qt.SizeHorCursor
        preventStealing: true
        acceptedButtons: Qt.LeftButton
        onPressed: function(mouse) {
            if (root.pendingClipEdit || root.assetGesture || !backend.beginTimelineGesture()) {
                mouse.accepted = false
                return
            }
            pressPoint = mapToItem(body, mouse.x, mouse.y)
            releaseCapture.stop()
            root.heldPage=root.viewportPage
            root.clipCaptured=true
            ownerId=backend.projectId
            ownerPath=backend.projectPath
            pressRevision=root.seq.revision
            if (edge !== "move") trimBounds=backend.trimBounds(gestureClip.clipId)
            canceledDrag=false
            updated=false
            pressFrame = root.frameAt(pressPoint.x)
            hasMoved = false
            dragLabel = backend.assetDisplayName(gestureClip.assetVersionId)
            if (mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier) || !backend.selectedClips.includes(gestureClip.clipId))
                backend.chooseClip(gestureClip.clipId, !!(mouse.modifiers & Qt.ControlModifier), !!(mouse.modifiers & Qt.ShiftModifier))
            else if (backend.selectedClipId !== gestureClip.clipId)
                backend.focusSelectedClip(gestureClip.clipId)
            pressSelection=Array.from(backend.selectedClips)
            backend.activateMonitor("program")
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            const point = mapToItem(body, mouse.x, mouse.y)
            hasMoved = hasMoved || (edge==="move"
                ? Math.abs(point.x - pressPoint.x) >= 4 || Math.abs(point.y - pressPoint.y) >= 4
                : root.frameAt(point.x) !== pressFrame)
            dragPoint=point
            dragModifiers=mouse.modifiers
            if (hasMoved && !canceledDrag) updated=true
        }
        onReleased: function(mouse) {
            releaseCapture.restart()
            updated=false
            if (canceledDrag || ownerId!==backend.projectId || ownerPath!==backend.projectPath) {abortMove();return}
            if (!hasMoved) {
                backend.endTimelineGesture()
                if (!(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier)))
                    backend.chooseClip(gestureClip.clipId,false,false)
                return
            }
            const target = root.previewClip(gesture, mouse, edge)
            if (!target.allowed || (target.begin === gestureClip.timeline.begin
                    && target.end === gestureClip.timeline.end && target.track.trackId === gestureClip.trackId)) {
                backend.endTimelineGesture()
                root.cancelAssetDrag()
                return
            }
            root.dropFeedbackPresented = false
            root.pendingClipEdit = {clipId: gestureClip.clipId, begin: target.begin, end: target.end,
                originTrack:gestureClip.trackId, originBegin:gestureClip.timeline.begin, originEnd:gestureClip.timeline.end,
                asset:gestureClip.assetVersionId, selection:pressSelection,
                trackId: target.track.trackId, edge: edge, projectId: ownerId, path:ownerPath, revision:pressRevision}
        }
        onCanceled: abortMove()
        Connections {
            target:gesture.Window.window
            function onActiveChanged() {
                if (gesture.pressed && !gesture.Window.window.active) gesture.abortMove()
            }
        }
    }


    component TrackPane: Flickable {
        id: pane
        required property var tracks
        required property bool video
        anchors.fill: parent
        clip: true
        interactive: false
        contentWidth: width
        contentHeight: rows.height
        // Saved heights remain independent of the split. Only stretch to fill spare room.
        readonly property real preferredHeight: tracks.reduce(
            (total, t) => total + (root.trackHeights[t.trackId] ?? 46), 0)
        readonly property real fillScale: preferredHeight > 0 ? Math.max(1, height/preferredHeight) : 1
        readonly property real maxY: Math.max(0, contentHeight - height)

        function panTo(y) { contentY = Math.max(0, Math.min(maxY, y)) }
        onMaxYChanged: {
            if (video) contentY = maxY
            else panTo(contentY)
        }
        function trackItem(id) {
            for (const row of rows.children) if (row.modelData && row.modelData.trackId===id) return row
            return null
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
                model: pane.tracks.length
                delegate: Rectangle {
                    id: trackRow
                    required property int index
                    // Do not invalidate media previews on unchanged tracks.
                    property var modelData: ({trackId:"",clips:[]})
                    property string trackJson: ""
                    readonly property var incoming: pane.tracks[index]
                    function updateTrack() {
                        if (!incoming) return
                        const json=JSON.stringify(incoming)
                        if (trackJson!==json) {
                            trackJson=json
                            modelData=incoming
                        }
                    }
                    onIncomingChanged: updateTrack()
                    Component.onCompleted: updateTrack()
                    objectName: "timelineTrack." + modelData.trackId
                    width: rows.width
                    readonly property real preferred: root.trackHeights[modelData.trackId] ?? 46
                    height: preferred * pane.fillScale
                    color: modelData.locked ? backend.displaySkin.bgLocked : backend.displaySkin.bgTrack

                    Item {
                        x: root.nameWidth
                        width: Math.max(0, trackRow.width - x)
                        height: parent.height
                        clip: true
                        MouseArea {
                            anchors.fill: parent
                            hoverEnabled: true
                            property bool grabbing: false
                            property point start
                            property bool boxed: false
                            preventStealing: true
                            readonly property bool nearPlayhead: Math.abs(
                                mapToItem(body, mouseX, mouseY).x - root.xOf(backend.playhead)) <= 5
                            cursorShape: grabbing ? Qt.ClosedHandCursor : (nearPlayhead ? Qt.OpenHandCursor : Qt.ArrowCursor)
                            function seek(mouse, dragging) {
                                backend.scrubMonitor(true, root.frameAt(mapToItem(body, mouse.x, mouse.y).x), dragging)
                            }
                            onPressed: function(mouse) {
                                boxed = false
                                start = mapToItem(body,mouse.x,mouse.y)
                                grabbing = nearPlayhead
                                if (grabbing) { backend.activateMonitor("program"); seek(mouse, true) }
                            }
                            onPositionChanged: function(mouse) {
                                if (!pressed) return
                                if (grabbing) { seek(mouse,true); return }
                                const p = mapToItem(body,mouse.x,mouse.y)
                                if (!boxed && Math.abs(start.x-p.x)+Math.abs(start.y-p.y)<5) return
                                boxed = true
                                marquee.x = Math.min(start.x,p.x)
                                marquee.y = Math.min(start.y,p.y)
                                marquee.width = Math.abs(start.x-p.x)
                                marquee.height = Math.abs(start.y-p.y)
                                marquee.visible = true
                            }
                            onReleased: function(mouse) {
                                if (boxed) {
                                    marquee.visible = false
                                    const ids = []
                                    const bottom = Math.min(body.height,marquee.y+marquee.height)
                                    for (let y=Math.max(0,marquee.y);y<=bottom;y+=2) {
                                        const row = root.rowAt(y)
                                        if (row && !ids.includes(row.modelData.trackId)) ids.push(row.modelData.trackId)
                                    }
                                    if (ids.length) backend.selectRange(ids,root.frameAt(marquee.x),root.frameAt(marquee.x+marquee.width)+1,!!(mouse.modifiers & Qt.ControlModifier))
                                }
                                if (grabbing) seek(mouse, false)
                                grabbing = false
                            }
                            onCanceled: {
                                marquee.visible=false
                                if (grabbing) backend.scrubMonitor(true, backend.playhead)
                                grabbing = false
                            }
                            onClicked: function(mouse) {
                                if (boxed) return
                                backend.selectClip("")
                                backend.activateMonitor("program")
                                seek(mouse, false)
                            }
                        }
                        Item {
                            x: -root.scrollX
                            width: parent.width + root.scrollX
                            height: parent.height
                            Repeater {
                                id: visibleClips
                                readonly property var items: root.viewportClips(trackRow.modelData.clips || [])
                                model: items.length
                                delegate: Rectangle {
                                    id: clipRect
                                    opacity: root.presentation && root.presentation.waiting("cut", "clip:" + clipData.clipId) ? 0 : 1
                                    enabled: opacity > 0
                                    objectName: "timelineClip." + clipData.clipId
                                    required property int index
                                    readonly property var clipData: visibleClips.items[index] || {clipId:"",timeline:{begin:0,end:0},audio:{}}
                                    readonly property var draft: root.trimDraft && root.sameGroup(clipData, root.trimDraft.clip) ? root.trimDraft : null
                                    readonly property int duration: clipData.timeline.end - clipData.timeline.begin
                                    x: (clipData.timeline.begin + (draft ? draft.shift : 0)) * root.pixelsPerFrame
                                    y: 3
                                    width: Math.max(8, (draft ? draft.duration : duration) * root.pixelsPerFrame)
                                    height: trackRow.height - 6
                                    readonly property bool selected: backend.selectedClips.includes(clipRect.clipData.clipId) || backend.selectedClipId === clipRect.clipData.clipId
                                    readonly property bool audioClip: trackRow.modelData.kind === "audio"
                                    color: selected ? backend.displaySkin.clipSelected : (audioClip ? backend.displaySkin.clipAudio : backend.displaySkin.clipVideo)
                                    border.color: backend.displaySkin.clipBorder
                                    border.width: selected ? 1 : 0
                                    readonly property int previewWidth: {
                                        const width = duration * root.stripScale
                                        return width <= 96 ? 96 : width <= 192 ? 192 : width <= 384 ? 384 : 768
                                    }
                                    Image {
                                        id: clipPreview
                                        objectName: "clipPreview"
                                        anchors.fill: parent
                                        anchors.margins: 1
                                        fillMode: Image.Stretch
                                        asynchronous: true
                                        cache: false
                                        property int refreshStrip: 0
                                        source: {
                                            const generation=refreshStrip
                                            return backend.clipPreviewUrl(clipRect.clipData.clipId, clipRect.previewWidth, 42, true)
                                        }
                                        Connections {
                                            target: backend
                                            function onStripReady(id) {
                                                if (id===clipRect.clipData.clipId) ++clipPreview.refreshStrip
                                            }
                                        }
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
                                            text: {
                                                void backend.labelRevision
                                                const base = backend.assetDisplayName(clipRect.clipData.assetVersionId || "") || clipRect.clipData.clipId || ""
                                                const hasSpd = Boolean(clipRect.clipData.speed && clipRect.clipData.speed.keys && clipRect.clipData.speed.keys.length > 0)
                                                if (!clipRect.audioClip && clipRect.duration * root.stripScale >= 150) {
                                                    const sfps = backend.sourceFpsForClip(clipRect.clipData.clipId || "")
                                                    if (sfps > 0.5) return (hasSpd ? "◆ " : "") + base + "  源 " + Math.round(sfps) + " fps → 工程 " + Math.round(root.frameRate) + " fps"
                                                }
                                                return (hasSpd ? "◆ " : "") + base
                                            }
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
                                    Repeater {
                                        model:clipRect.selected && clipRect.audioClip && !trackRow.modelData.locked && clipRect.width>32 ? 2 : 0
                                        delegate:Rectangle {
                                            required property int index
                                            objectName:index?"fadeOutGrip":"fadeInGrip"
                                            readonly property var dataAudio:clipRect.clipData.audio
                                            readonly property int stored:index ? dataAudio.fadeOutFrames : dataAudio.fadeInFrames
                                            property int proposed:0
                                            readonly property real delta:(grip.pressed?proposed:stored)*root.pixelsPerFrame
                                            width:10;height:10;radius:5
                                            x:Math.max(0,Math.min(clipRect.width-width,index ? clipRect.width-width-delta : delta))
                                            y: index ? clipRect.height-height-1 : 1
                                            color:backend.displaySkin.accentInk
                                            ToolTip.visible:grip.pressed || grip.containsMouse
                                            ToolTip.text:(index?"淡出 ":"淡入 ")+(grip.pressed?proposed:stored)+" 帧"
                                            MouseArea {
                                                id:grip
                                                anchors.fill:parent
                                                cursorShape:Qt.SizeHorCursor
                                                hoverEnabled:true
                                                preventStealing:true
                                                property real startX:0
                                                property int startRev:0
                                                onPressed:mouse=>{
                                                    startRev=backend.revision
                                                    startX=mapToItem(clipRect,mouse.x,0).x
                                                    parent.proposed=parent.stored
                                                }
                                                onPositionChanged:mouse=>{
                                                    if (!pressed) return
                                                    let delta=(mapToItem(clipRect,mouse.x,0).x-startX)/root.pixelsPerFrame
                                                    let t=clipRect.clipData.timeline
                                                    parent.proposed=Math.max(0,Math.min(t.end-t.begin,Math.round(parent.stored+(parent.index?-delta:delta))))
                                                }
                                                onReleased:{
                                                    if (startRev!==backend.revision || parent.stored===parent.proposed) return
                                                    const a=parent.dataAudio
                                                    backend.setMix(false,clipRect.clipData.clipId,a.gainDb,a.pan,a.muted,
                                                        parent.index?a.fadeInFrames:parent.proposed,parent.index?parent.proposed:a.fadeOutFrames)
                                                }
                                            }
                                        }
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
                            width: parent.width - 9
                            elide: Text.ElideRight
                            text: (trackRow.modelData.target?"▶":"") + (trackRow.modelData.solo?"S ":"") + (trackRow.modelData.hidden?"◌ ":"") + (trackRow.modelData.muted?"M ":"") + (trackRow.modelData.locked?"L ":"") + (trackRow.modelData.name || trackRow.modelData.trackId)
                        }
                        MouseArea {
                            anchors.fill: parent
                            acceptedButtons: Qt.RightButton | Qt.LeftButton
                            onClicked: function(mouse) {
                                const track = trackRow.modelData
                                if (mouse.button === Qt.RightButton) { root.editingTrack=track; trackSettings.open() }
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
                                startHeight = trackRow.preferred
                            }
                            onPositionChanged: function(mouse) {
                                if (!pressed) return
                                const dy = mapToItem(body, 0, mouse.y).y - startY
                                root.resizeTrack(trackRow.modelData.trackId, startHeight + (pane.video ? -dy : dy))
                            }
                            onReleased: backend.setLayoutValue("trackHeight." + trackRow.modelData.trackId, trackRow.preferred)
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
            height: headWrap.singleRow ? Math.max(44, editCluster.height + 12) : headWrap.sideHeight + editCluster.height + 16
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

                property int gap: 8
                readonly property real sideHeight: Math.max(28, zoomCluster.height)
                readonly property bool singleRow: width >= editCluster.naturalWidth
                    + 2 * (Math.max(timelineTitle.width, zoomCluster.width) + gap)

                Text {
                    id: timelineTitle
                    text: "剪辑时间线"
                    color: backend.displaySkin.text
                    font.pixelSize: 16
                    font.bold: true
                    y: (headWrap.singleRow ? headWrap.height - height : headWrap.sideHeight - height) / 2
                        + (headWrap.singleRow ? 0 : 4)
                }

                Item {
                    id: editCluster
                    objectName: "timelineEditCluster"
                    readonly property real naturalWidth: editToolbar.width + propertiesCluster.width + headWrap.gap
                    readonly property bool wrapped: naturalWidth > headWrap.width
                    width: Math.min(headWrap.width, naturalWidth)
                    height: wrapped ? editToolbar.height + propertiesCluster.height + 4
                                    : Math.max(editToolbar.height, propertiesCluster.height)
                    x: (headWrap.width - width) / 2
                    y: headWrap.singleRow ? (headWrap.height - height) / 2 : headWrap.sideHeight + 8

                    Row {
                        id: editToolbar
                        objectName: "editToolbar"
                        spacing: 4
                        y: editCluster.wrapped ? 0 : (editCluster.height - height) / 2
                        x: editCluster.wrapped ? (editCluster.width - width) / 2 : 0
                        MdButton { objectName: "mdButton"; actionId: "edit.undo"; flat: true; text: "撤销"; pixelSize: 12; tooltipText: "撤销 Ctrl+Z"; onClicked: backend.invokeAction("edit.undo") }
                        MdButton { objectName: "mdButton"; actionId: "edit.redo"; flat: true; text: "重做"; pixelSize: 12; tooltipText: "重做 Ctrl+Shift+Z"; onClicked: backend.invokeAction("edit.redo") }
                        Rectangle { width: 1; height: 18; color: backend.displaySkin.border; anchors.verticalCenter: parent.verticalCenter }
                        MdButton {
                            text: "区间"
                            pixelSize: 12
                            flat: true
                            onClicked: rangeMenu.popup()
                            MdMenu {
                                id: rangeMenu
                                MenuItem {text:"滚动修剪双画面";enabled:!!backend.selectedClipId;onTriggered:roll.showCut()}
                                MenuItem {text:"配乐避让对白";enabled:!!backend.selectedClipId;onTriggered:duck.open()}
                                MenuItem {text:"录制旁白";onTriggered:voice.open()}
                                MenuItem {text:"片尾叠化与交叉淡化";enabled:!!backend.selectedClipId;onTriggered:dissolve.open()}
                                MenuItem {
                                    text:backend.processingClip?"取消处理":"变速、倒放、定格与声音处理"
                                    enabled:backend.processingClip || !!backend.selectedClipId
                                    onTriggered:backend.processingClip?backend.cancelProcessing():processingDialog.open()
                                }
                                MenuItem { text: "画面与关键帧"; enabled: !!backend.selectedClipId; onTriggered:clipProperties.openVisual() }
                                MdMenu {
                                    title: "精剪与导航"
                                    MenuItem {text:"编辑标记   M";onTriggered:marker.showAt(backend.playhead)}
                                    MenuItem {text:"上一标记   PgUp";onTriggered:backend.invokeAction("edit.timeline.prevMark")}
                                    MenuItem {text:"下一标记   PgDown";onTriggered:backend.invokeAction("edit.timeline.nextMark")}
                                    MenuItem { text: "滚动修剪 −1   Shift+Left"; onTriggered: backend.invokeAction("edit.rollBack") }
                                    MenuItem { text: "滚动修剪 +1   Shift+Right"; onTriggered: backend.invokeAction("edit.rollForward") }
                                    MenuItem { text: "向前波纹剪辑   Ctrl+Shift+["; onTriggered: backend.invokeAction("edit.timeline.leftRipple") }
                                    MenuItem { text: "向后波纹剪辑   Ctrl+Shift+]"; onTriggered: backend.invokeAction("edit.timeline.rightRipple") }
                                    MenuItem { text: "波纹修剪 −1   Ctrl+Shift+Left"; onTriggered: backend.invokeAction("edit.rippleBack") }
                                    MenuItem { text: "波纹修剪 +1   Ctrl+Shift+Right"; onTriggered: backend.invokeAction("edit.rippleForward") }
                                    MenuItem { text: "上一剪点   Up"; onTriggered: backend.invokeAction("edit.timeline.previous") }
                                    MenuItem { text: "下一剪点   Down"; onTriggered: backend.invokeAction("edit.timeline.next") }
                                    MenuItem { text: "全览   Shift+Z"; onTriggered: backend.invokeAction("edit.timeline.fit") }
                                    MenuItem { text: "选区缩放   Ctrl+Shift+Z"; onTriggered: backend.invokeAction("edit.timeline.range") }
                                    MenuItem { text: "播放跟随   Alt+F"; onTriggered: backend.invokeAction("edit.timeline.follow") }
                                    MenuItem { text: "滑移 −1   Alt+Left"; onTriggered: backend.invokeAction("edit.slipBack") }
                                    MenuItem { text: "滑移 +1   Alt+Right"; onTriggered: backend.invokeAction("edit.slipForward") }
                                    MenuItem { text: "滑动 −1   Ctrl+Left"; onTriggered: backend.invokeAction("edit.slideBack") }
                                    MenuItem { text: "滑动 +1   Ctrl+Right"; onTriggered: backend.invokeAction("edit.slideForward") }
                                }
                                MenuItem { text: "片段混音"; enabled: !!backend.selectedClipId; onTriggered: mix.load(JSON.parse(backend.selectedClipJson),false) }
                                MenuItem { text: "全选   Ctrl+A"; onTriggered: backend.invokeAction("edit.selectAll") }
                                MenuItem { text: "复制   Ctrl+C"; onTriggered: backend.invokeAction("edit.copy") }
                                MenuItem { text: "剪切   Ctrl+X"; onTriggered: backend.invokeAction("edit.cut") }
                                MenuItem { text: "粘贴到播放头   Ctrl+V"; onTriggered: backend.invokeAction("edit.paste") }
                                MenuItem { text: "复制副本   Ctrl+D"; onTriggered: backend.invokeAction("edit.duplicate") }
                                MenuItem { text: "编组   Ctrl+G"; onTriggered: backend.invokeAction("edit.group") }
                                MenuItem { text: "解组   Ctrl+Shift+G"; onTriggered: backend.invokeAction("edit.ungroup") }
                                MenuItem { text: "重新关联   Ctrl+Shift+U"; onTriggered: backend.invokeAction("edit.relink") }

                                MenuItem { text: "推移插入   Shift+E"; onTriggered: rangeDraft.present("push","推移插入") }
                                MenuItem { text: "提取选区   Ctrl+Shift+X"; onTriggered: rangeDraft.present("extract","提取选区") }
                                MenuItem { text: "删除空隙   Alt+G"; onTriggered: rangeDraft.present("gap","删除空隙") }
                            }
                        }
                        MdButton { objectName: "mdButton"; actionId: "edit.split"; flat: true; text: "分割"; pixelSize: 12; tooltipText: "在播放头分割 Ctrl+B"; onClicked: backend.invokeAction("edit.split") }
                        MdButton { objectName: "mdButton"; actionId: "edit.rippleDelete"; flat: true; text: "波纹删除"; pixelSize: 12; tooltipText: "波纹删除 Shift+Backspace"; onClicked: backend.invokeAction("edit.rippleDelete") }
                        MdButton { objectName: "mdButton"; actionId: "edit.unlink"; flat: true; text: "解绑"; pixelSize: 12; tooltipText: "解除音画关联 Ctrl+U"; onClicked: backend.invokeAction("edit.unlink") }
                        MdButton { objectName: "timelineAddKeyframeBtn"; flat: true; text: "关键帧 ◆"; pixelSize: 12; tooltipText: "在播放头处添加速度关键帧"; onClicked: { if (!root.speedLaneOpen) { root.speedLaneOpen = true; backend.setLayoutValue("speedLaneOpen", true) } backend.addSpeedKeyAtPlayhead(backend.selectedClipId) } }
                        MdButton { objectName: "timelineSpeedCurveBtn"; flat: !root.speedLaneOpen; primary: root.speedLaneOpen; text: "速度曲线"; pixelSize: 12; tooltipText: "展开/收起时间线下方速度轨道"; onClicked: { root.speedLaneOpen = !root.speedLaneOpen; backend.setLayoutValue("speedLaneOpen", root.speedLaneOpen) } }
                    }

                    Row {
                        id: propertiesCluster
                        x: editCluster.wrapped ? Math.max(0, (editCluster.width - width) / 2)
                                               : editToolbar.width + headWrap.gap
                        y: editCluster.wrapped ? editToolbar.height + 4 : (editCluster.height - height) / 2
                        spacing: 4

                        MdInspector {
                            id: clipProperties
                            width: Math.min(implicitWidth, headWrap.width - snapButton.width - 4)
                            height: implicitHeight
                            showDivider: !editCluster.wrapped
                        }
                        MdIconButton {
                            id: snapButton
                            objectName: "timelineSnapButton"
                            width: 28
                            height: 28
                            kind: "magnet"
                            checkable: true
                            checked: root.snapEnabled
                            primary: checked
                            anchors.verticalCenter: parent.verticalCenter
                            tooltipText: checked ? "磁吸已开启" : "磁吸已关闭"
                            onToggled: {
                                root.snapEnabled = checked
                                backend.setLayoutValue("timelineSnap", checked)
                            }
                        }
                    }
                }

                Row {
                    id: zoomCluster
                    objectName: "zoomCluster"
                    spacing: 4
                    anchors.right: parent.right
                    y: headWrap.singleRow ? (headWrap.height - height) / 2 : (headWrap.sideHeight - height) / 2 + 4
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
            Rectangle {
                id: marquee
                visible: false
                z: 200
                color: backend.displaySkin.accentFill
                opacity: 0.32
                border.color: backend.displaySkin.accentInk
            }
            width: parent.width
            height: Math.max(0, parent.height - timelineHead.height)
            clip: true

            MdSplit {
                id: trackSplit
                objectName: "timelineTrackSplit"
                anchors.fill: parent
                anchors.topMargin: ruler.height
                vertical: true
                showFirst: root.videoTracks.length > 0
                showSecond: root.audioTracks.length > 0
                minFirst: timelineSpeedLaneItem.visible ? Math.min(Math.max(48, height - 28), 52 + timelineSpeedLaneItem.laneHeight) : 18
                minSecond: 18
                ratio: Number(backend.layoutValue("timelineTrackSplit", defaultRatio))
                defaultRatio: 0.52
                handleColor: backend.displaySkin.border
                emphasized: true
                onResizeFinished: backend.setLayoutValue("timelineTrackSplit", ratio)
                topItem: Item {
                    anchors.fill: parent
                    TrackPane {
                        id: videoPane
                        anchors.fill: undefined
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.top: parent.top
                        anchors.bottom: timelineSpeedLaneItem.visible ? timelineSpeedLaneItem.top : parent.bottom
                        tracks: root.videoTracks
                        video: true
                    }
                    MdSpeedLane {
                        id: timelineSpeedLaneItem
                        visible: root.speedLaneOpen && Boolean(backend.selectedClipId)
                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.bottom: parent.bottom
                        height: Math.min(laneHeight, Math.max(48, parent.height - 48))
                        nameWidth: root.nameWidth
                        pixelsPerFrame: root.pixelsPerFrame
                        scrollX: root.scrollX
                        clipId: backend.selectedClipId
                    }
                }
                bottomItem: TrackPane { id: audioPane; tracks: root.audioTracks; video: false }
            }

            Rectangle {
                z: 3
                visible: root.snapGuideFrame >= 0 && x >= root.nameWidth && dragGhost.shown
                x: root.xOf(root.snapGuideFrame)
                y: ruler.height
                height: parent.height - y
                width: 1
                color: backend.displaySkin.accentInk
            }

            MdDragGhost {
                id: audioGhost
                objectName: "pairedAudioDrop"
                x: dragGhost.x
                width: dragGhost.width
                label: dragGhost.label
                z: 1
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
                readonly property var layoutRows: {
                    const labels=[], offsets=[], tracks=new Map(), titles=[]
                    const entries=(root.seq.captions || []).map((c,i)=>({c,i})).sort((a,b)=>a.c.begin-b.c.begin)
                    for (const {c,i} of entries) {
                        if (c.title) {
                            let lane=titles.find(t=>t.end<=c.begin)
                            if (!lane) {
                                lane={row:labels.length}
                                titles.push(lane)
                                labels.push("标题 "+titles.length)
                            }
                            lane.end=c.end
                            offsets[i]=lane.row
                        } else {
                            if (!tracks.has(c.language)) {
                                tracks.set(c.language,labels.length)
                                labels.push(c.language)
                            }
                            offsets[i]=tracks.get(c.language)
                        }
                    }
                    return {labels,offsets}
                }
                height: 14+20*Math.min(3,layoutRows.labels.length)
                color: backend.displaySkin.bgRaised
                z: 3
                Canvas {
                    id: ticks
                    objectName: "timelineTicks"
                    readonly property int frameStep: zoomScale >= 1 ? 1 : Math.ceil(2 / zoomScale)
                    anchors.fill: parent
                    anchors.bottomMargin: ruler.height-14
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
                        const step = frameStep
                        ctx.fillStyle = minorColor
                        for (let f = Math.ceil(first / step) * step; f <= last; f += step) {
                            const h = f % 2 === 0 ? 4 : 2
                            ctx.fillRect(Math.round(f * zoomScale - offset), height - h, 1, h)
                        }
                        ctx.fillStyle = majorColor
                        ctx.font = "10px Consolas"
                        const secondsStep = Math.max(1, Math.ceil(70 / (zoomScale * fps)))
                        const firstLabel = Math.floor(first / fps / secondsStep) * secondsStep
                        for (let second = firstLabel; second <= Math.ceil(last / fps); second += secondsStep) {
                            const frame = Math.round(second * fps)
                            const x = Math.round(frame * zoomScale - offset)
                            ctx.fillRect(x, 1, 1, height - 1)
                            ctx.fillText(String(frame), x+3, height-4)
                        }
                    }
                }
                Canvas {
                    id: pointer
                    objectName: "timelinePlayheadPointer"
                    property color ink: backend.displaySkin.playhead
                    width: 8
                    height: 5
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
                Repeater {
                    model: root.seq.markers || []
                    delegate: Rectangle {
                        required property var modelData
                        x: root.xOf(modelData.frame)-4
                        visible:x>=root.nameWidth
                        width:9; height:12; radius:2; color:backend.displaySkin.accentFill
                        MouseArea {
                            id: markHover
                            anchors.fill:parent;hoverEnabled:true
                            onClicked:backend.setPlayhead(parent.modelData.frame)
                            onDoubleClicked:marker.showAt(parent.modelData.frame)
                        }
                        ToolTip.visible:markHover.containsMouse
                        ToolTip.text:modelData.name
                    }
                }
                Flickable {
                    id: captionLanes
                    objectName: "captionLanes"
                    y: 14
                    width: parent.width
                    height: parent.height-y
                    contentWidth: width
                    contentHeight: ruler.layoutRows.labels.length*20
                    boundsBehavior: Flickable.StopAtBounds
                    clip:true
                    ScrollBar.vertical: ScrollBar {policy:ScrollBar.AsNeeded}
                    Repeater {
                        model:ruler.layoutRows.labels
                        Rectangle {
                            required property int index
                            required property string modelData
                            z:1
                            color:backend.displaySkin.bgRaised
                            width:root.nameWidth;height:20;y:index*20
                            Text {
                                anchors.fill:parent;anchors.leftMargin:6
                                color:backend.displaySkin.text
                                textFormat:Text.PlainText
                                elide:Text.ElideRight
                                text:parent.modelData
                            }
                        }
                    }
                    Repeater {
                        model: root.seq.captions || []
                        delegate: Rectangle {
                            required property int index
                            required property var modelData
                            x: root.xOf(modelData.begin)
                            y: 20*(ruler.layoutRows.offsets[index] ?? 0)
                            width: Math.max(1,(modelData.end-modelData.begin)*root.pixelsPerFrame-1)
                            height: 19
                            color: backend.displaySkin.border
                            opacity: root.presentation && root.presentation.waiting("cut", "cue:" + index) ? 0 : modelData.visible ? 1 : .5
                            enabled: opacity > 0
                            Text {
                                anchors.fill: parent; anchors.leftMargin: 3
                                text: modelData.text.split("\\n")[0]
                                textFormat: Text.PlainText; elide: Text.ElideRight; color: backend.displaySkin.text
                            }
                            MouseArea {
                                anchors.fill: parent
                                onClicked: backend.setPlayhead(parent.modelData.begin)
                                onDoubleClicked: root.editCaption(parent.index)
                            }
                        }
                    }
                }
            }

            DragHandler {
                id: pan
                objectName: "timelinePan"
                target: null
                acceptedButtons: Qt.MiddleButton
                cursorShape: Qt.ClosedHandCursor
                property real startX
                property real startY
                property Item pane
                onActiveChanged: {
                    if (!active) return
                    startX = root.scrollX
                    pane = centroid.pressPosition.y < audioPane.mapToItem(body, 0, 0).y ? videoPane : audioPane
                    startY = pane.contentY
                }
                onActiveTranslationChanged: {
                    if (!active || !pane) return
                    root.panTo(startX - activeTranslation.x)
                    pane.panTo(startY - activeTranslation.y)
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
                        root.resizeTrack(id, row.preferred + (event.angleDelta.y > 0 ? 4 : -4))
                        backend.setLayoutValue("trackHeight." + id, row.preferred)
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
                        backend.queueImport(urls, target.frame, target.trackId)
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
