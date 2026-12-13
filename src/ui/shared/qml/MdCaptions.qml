import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

MdDialog {
    id: dlg
    objectName: "captionsDialog"
    heading: "标题与字幕"
    property var rows: []
    property int selected: -1
    property int baseRevision: -1
    property string notice: ""
    onAboutToHide:if (backend.recognizing) backend.cancelRecognition()
    Connections {
        target:backend
        function onCaptionDraft(cues,message) {
            if (!dlg.visible) return
            dlg.notice=message
            if (!cues) return
            let start=dlg.rows.length
            dlg.rows=dlg.rows.concat(JSON.parse(cues))
            dlg.jump(start)
        }
    }
    readonly property var cue: rows[selected]
    readonly property color ink: backend.displaySkin.text
    function editCue(i) {
        baseRevision=backend.revision
        notice=""
        rows=JSON.parse(backend.captionData())
        selected=i>=0 ? i : (rows.length ? 0 : -1)
        if (cue) lang.text=cue.language
        open()
        if (selected>=0) list.positionViewAtIndex(selected,ListView.Contain)
    }
    function update(key,value) {
        if (!cue) return
        let copy=rows.slice()
        copy[selected]=Object.assign({},cue)
        copy[selected][key]=value
        rows=copy
    }
    function append(title) {
        let marked=backend.programOut>backend.programIn
        let f=marked ? backend.programIn : backend.playhead
        let rate=JSON.parse(backend.sequenceJson).frameRate
        rows=rows.concat([{begin:f,end:marked?backend.programOut:f+Math.round(2*rate.num/rate.den),
            language:lang.text||"zh",text:title?"标题":"字幕",title:title,background:!title,
            size:title?80:52,spacing:0,outline:2,y:title?50:88,font:"",visible:true}])
        selected=rows.length-1
        list.positionViewAtEnd()
        body.forceActiveFocus()
        body.selectAll()
    }
    function jump(i) {
        if (i<0 || i>=rows.length) return
        selected=i
        lang.text=cue.language
        backend.setPlayhead(cue.begin)
        list.positionViewAtIndex(i,ListView.Contain)
    }
    function alignAudio() {
        const tracks=JSON.parse(backend.sequenceJson).audioTracks
        const candidates=[]
        for (const t of tracks) {
            if (t.muted) continue
            for (const c of t.clips) {
                if (c.enabled===false || c.audio?.muted) continue
                if (c.timeline.begin<cue.end && c.timeline.end>cue.begin)
                    candidates.push(c)
            }
        }
        let match=candidates.find(c=>c.clipId===backend.selectedClipId)
        if (!match && candidates.length===1) match=candidates[0]
        if (!match) {notice=candidates.length?"请先在时间线上选中要对齐的音频片段":"当前字幕没有相交的音频片段";return}
        const copy=rows.slice()
        copy[selected]=Object.assign({},cue,{begin:match.timeline.begin,end:match.timeline.end})
        rows=copy
        notice=""
    }
    function exportTrack(format) {
        backend.exportCaptions(JSON.stringify(rows.filter(c=>c.language===lang.text)),format)
        notice=backend.statusText
    }
    readonly property string warning: {
        let ends=new Map()
        for (let c of rows.slice().sort((a,b)=>a.begin-b.begin)) {
            if (c.begin<0 || c.end<=c.begin || !c.text.trim() || !c.language.trim()) return "请检查起止帧、语言及正文"
            if (c.title) continue
            if (ends.get(c.language)>c.begin) return c.language+" 字幕有重叠"
            ends.set(c.language,c.end)
        }
        return ""
    }
    component Field: TextField {
        Layout.preferredWidth: 65
        selectByMouse: true
        color: dlg.ink
        background: Rectangle { color: backend.displaySkin.bgSunken; radius: 4; border.color: backend.displaySkin.border }
    }
    component LabelText: Text { color: dlg.ink }
    component Numeric: Field {
        required property string key
        text: String(dlg.cue?.[key] ?? "")
        validator: IntValidator { bottom: 0 }
        onTextEdited: if (acceptableInput) dlg.update(key,Number(text))
    }
    contentItem: ColumnLayout {
        spacing: 9
        RowLayout {
            MdButton { text:"加字幕"; onClicked: dlg.append(false) }
            MdButton { text:"加标题"; onClicked: dlg.append(true) }
            LabelText { text:"语言轨" }
            Field { id:lang; text:"zh" }
            MdButton {
                text:"仅显示此轨"
                enabled: dlg.rows.some(c=>!c.title && c.language===lang.text)
                onClicked: dlg.rows=dlg.rows.map(c=>c.title?c:Object.assign({},c,{visible:c.language===lang.text}))
            }
            MdButton {
                text:"导入"
                onClicked: {
                    let data=backend.importCaptions()
                    if (!data) { dlg.notice=backend.statusText; return }
                    let start=dlg.rows.length
                    let fresh=JSON.parse(data)
                    for (let c of fresh) c.language=lang.text
                    dlg.rows=dlg.rows.concat(fresh)
                    dlg.jump(start)
                }
            }
            MdButton { text:"导出 SRT"; onClicked: dlg.exportTrack("srt") }
            MdButton { text:"导出 VTT"; onClicked: dlg.exportTrack("vtt") }
        }
        RowLayout {
            Layout.fillHeight: true
            ListView {
                id: list
                clip: true
                Layout.fillHeight: true
                Layout.preferredWidth: 245
                model: dlg.rows
                ScrollBar.vertical: ScrollBar {}
                delegate: Rectangle {
                    required property var modelData
                    required property int index
                    width: list.width
                    height: 48
                    color: index===dlg.selected ? backend.displaySkin.border : backend.displaySkin.bgSunken
                    LabelText {
                        anchors.fill: parent; anchors.margins: 5
                        textFormat: Text.PlainText
                        elide: Text.ElideRight
                        text: (modelData.title?"标题":modelData.language)+"   "+modelData.begin+" – "+modelData.end+"\n"+modelData.text.split("\n")[0]
                    }
                    MouseArea { anchors.fill: parent; onClicked: dlg.jump(index) }
                }
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.fillHeight: true
                enabled: !!dlg.cue
                RowLayout {
                    LabelText { text:"起帧" }
                    Numeric { key:"begin"; Layout.preferredWidth: 84 }
                    LabelText { text:"止帧" }
                    Numeric { key:"end"; Layout.preferredWidth: 84 }
                    MdButton { text:"上一句"; onClicked: dlg.jump(dlg.selected-1) }
                    MdButton { text:"下一句"; onClicked: dlg.jump(dlg.selected+1) }
                    MdButton { text:"对齐音频"; onClicked: dlg.alignAudio() }
                }
                ScrollView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    TextArea {
                        id: body
                        color: dlg.ink
                        wrapMode: TextEdit.Wrap
                        selectByMouse: true
                        text: dlg.cue?.text ?? ""
                        onTextChanged: if (activeFocus && dlg.cue && dlg.cue.text!==text) dlg.update("text",text)
                        background: Rectangle { color: backend.displaySkin.bgSunken }
                    }
                }
                RowLayout {
                    LabelText { text:"字体" }
                    Field { Layout.fillWidth:true; text: dlg.cue?.font ?? ""; onTextEdited: dlg.update("font",text) }
                    LabelText { text:"字号" }
                    Numeric { key:"size" }
                    LabelText { text:"纵向 %" }
                    Numeric { key:"y" }
                }
                RowLayout {
                    LabelText { text:"描边" }
                    Numeric { key:"outline" }
                    LabelText { text:"字距" }
                    Numeric { key:"spacing" }
                    MdButton { text:"底色"; flat:!dlg.cue?.background; onClicked:dlg.update("background",!dlg.cue.background) }
                    MdButton { text:dlg.cue?.visible?"烧录":"不烧录"; onClicked:dlg.update("visible",!dlg.cue.visible) }
                }
                RowLayout {
                    MdButton {
                        text:"在播放头拆分"
                        enabled: !!dlg.cue && backend.playhead>dlg.cue.begin && backend.playhead<dlg.cue.end
                        onClicked: {
                            let copy=dlg.rows.slice()
                            copy.splice(dlg.selected,1,Object.assign({},dlg.cue,{end:backend.playhead}),Object.assign({},dlg.cue,{begin:backend.playhead}))
                            dlg.rows=copy
                        }
                    }
                    MdButton {
                        text:"合并下句"
                        enabled: !!dlg.cue && dlg.rows[dlg.selected+1]?.language===dlg.cue.language && dlg.rows[dlg.selected+1]?.title===dlg.cue.title
                        onClicked: {
                            let copy=dlg.rows.slice(), next=copy.splice(dlg.selected+1,1)[0]
                            copy[dlg.selected]=Object.assign({},dlg.cue,{begin:Math.min(dlg.cue.begin,next.begin),end:Math.max(dlg.cue.end,next.end),text:dlg.cue.text+"\n"+next.text})
                            dlg.rows=copy
                        }
                    }
                    MdButton { text:"删除"; onClicked: {
                        dlg.rows=dlg.rows.filter((c,i)=>i!==dlg.selected)
                        dlg.selected=Math.min(dlg.selected,dlg.rows.length-1)
                    } }
                }
            }
        }
        RowLayout {
            LabelText { text:"查找" }
            Field { id: find; Layout.fillWidth:true }
            LabelText { text:"替换为" }
            Field { id: replacement; Layout.fillWidth:true }
            MdButton {
                text:"替换本轨"; enabled:find.text.length>0
                onClicked: dlg.rows=dlg.rows.map(c=>c.language!==lang.text?c:Object.assign({},c,{text:c.text.split(find.text).join(replacement.text)}))
            }
            Field { id: offset; text:"0"; validator:IntValidator{} }
            MdButton {
                text:"本轨移帧"
                onClicked: dlg.rows=dlg.rows.map(c=>c.language!==lang.text?c:Object.assign({},c,{begin:c.begin+Number(offset.text),end:c.end+Number(offset.text)}))
            }
        }
        RowLayout {
            LabelText { Layout.fillWidth:true; elide:Text.ElideRight; text:dlg.warning || dlg.notice }
            MdButton {
                text:backend.recognizing?"停止等待":"识别所选片段"
                enabled:backend.recognizing || !!lang.text.trim()
                onClicked:{
                    if (backend.recognizing) {backend.cancelRecognition();dlg.notice="已停止等待，服务端任务可能仍在运行";return}
                    dlg.notice=backend.recognizeClip(lang.text.trim())?"正在转写":backend.statusText
                }
            }
            MdButton { text:"取消"; onClicked:dlg.close() }
            MdButton {
                text:"确定"
                enabled:!backend.recognizing
                onClicked: {
                    if (backend.saveCaptions(JSON.stringify(dlg.rows),dlg.baseRevision)) dlg.close()
                    else dlg.notice=backend.statusText
                }
            }
        }
    }
}
