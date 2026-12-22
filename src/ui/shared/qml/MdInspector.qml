import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

Item {
    id: root
    objectName: "inspector"
    function openVisual() { visual.openPanel() }
    MdDialog {
        id: visual
        objectName: "visualDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "画面与关键帧"
        width: Math.min(parent.width-18,840)
        property var draft: ({})
        property var copied: null
        property int frame: 0
        property bool previewed: false
        property bool keyChanged: false
        property string error: ""
        function openPanel() {
            if (!root.hasClip()) return
            backend.pause()
            if (backend.playhead<root.clip.timeline.begin || backend.playhead>=root.clip.timeline.end)
                backend.setPlayhead(root.clip.timeline.begin)
            frame=backend.visualFrame()
            draft=JSON.parse(backend.visualDraft())
            error=""
            previewed=false
            keyChanged=false
            open()
        }
        function put(k,v) {
            let next=Object.assign({},draft)
            next[k]=v
            draft=next
            if (["scale","rotationDeg","x","y","opacity","gainDb","easing"].includes(k)) keyChanged=true
        }
        function mark(remove) {
            let keys=(draft.keys || []).filter(k=>k.frame!==frame)
            if (!remove) keys.push({frame:frame,scale:draft.scale,rotationDeg:draft.rotationDeg,x:draft.x,
                y:draft.y,opacity:draft.opacity,easing:draft.easing,gainDb:draft.gainDb})
            put("keys",keys.sort((a,b)=>a.frame-b.frame))
            keyChanged=false
        }
        function apply(preview) {
            if (keyChanged && ((draft.keys || []).length || draft.gainDb)) mark(false)
            if (!backend.setVisual(JSON.stringify(draft),preview)) {error=backend.statusText;return}
            previewed=preview
            error=""
            if (!preview) close()
        }
        onClosed: if (previewed) backend.discardVisualPreview()
        contentItem: ColumnLayout {
            RowLayout {
                Item {
                    Layout.preferredWidth: 268
                    Layout.preferredHeight: 170
                    Image {
                        id: visualImage
                        anchors.fill: parent
                        cache: false
                        source: visual.visible ? backend.programFrameUrl : ""
                        fillMode: Image.PreserveAspectFit
                    }
                    Rectangle { width: 1; height: visualImage.paintedHeight; anchors.centerIn: parent; color: "#88ffffff" }
                    Rectangle { height: 1; width: visualImage.paintedWidth; anchors.centerIn: parent; color: "#88ffffff" }
                }
                ColumnLayout {
                    RowLayout {
                        MdButton { text:"适应"; onClicked:{visual.put("fill",false);visual.put("scale",1)} }
                        MdButton { text:"填充"; onClicked:visual.put("fill",true) }
                        MdButton { text:"镜像"; flat:!visual.draft.mirror; onClicked:visual.put("mirror",!visual.draft.mirror) }
                        MdButton { text:"翻转"; flat:!visual.draft.flip; onClicked:visual.put("flip",!visual.draft.flip) }
                    }
                    RowLayout {
                        MdButton { text:"画中画"; onClicked:{visual.put("scale",.32);visual.put("x",root.frameW*.31);visual.put("y",root.frameH*.31)} }
                        MdButton { text:"背景"; onClicked:visual.put("background",visual.draft.background?"":"#000000") }
                        TextField {
                            Layout.preferredWidth: 96
                            color:backend.displaySkin.text
                            text: visual.draft.background || ""
                            onTextEdited: visual.put("background",text)
                            background: Rectangle { color:backend.displaySkin.bgSunken;radius:3 }
                        }
                    }
                    RowLayout {
                        MdButton { text:"复制属性"; onClicked:visual.copied=JSON.parse(JSON.stringify(visual.draft)) }
                        MdButton { text:"粘贴属性"; enabled:!!visual.copied; onClicked:visual.draft=JSON.parse(JSON.stringify(visual.copied)) }
                        MdButton { text:"复位全部"; onClicked:{visual.draft={scale:1,rotationDeg:0,x:0,y:0,opacity:1,contrast:1,saturation:1,anchorX:.5,anchorY:.5,easing:"linear",keys:[]};visual.keyChanged=false} }
                    }
                }
            }
            GridLayout {
                columns:4
                Layout.fillWidth:true
                Repeater {
                    model:[["缩放 %","scale",1,100],["旋转 °","rotationDeg",0],["X px","x",0],["Y px","y",0],
                           ["不透明 %","opacity",1,100],["锚点 X %","anchorX",.5,100],["锚点 Y %","anchorY",.5,100],["音量 dB","gainDb",0],
                           ["左裁 %","cropLeft",0,100],["右裁 %","cropRight",0,100],["上裁 %","cropTop",0,100],["下裁 %","cropBottom",0,100],
                           ["亮度 %","brightness",0,100],["对比 %","contrast",1,100],["饱和 %","saturation",1,100],["色温 %","temperature",0,100],
                           ["淡入帧","fadeIn",0],["淡出帧","fadeOut",0]]
                    delegate: RowLayout {
                        required property var modelData
                        Layout.fillWidth:true
                        spacing:2
                        Text { Layout.preferredWidth:62; text:modelData[0];color:backend.displaySkin.text }
                        TextField {
                            Layout.preferredWidth:68
                            color:backend.displaySkin.text
                            text:String(Math.round((modelData[3]||1)*(visual.draft[modelData[1]]??modelData[2])*100)/100)
                            validator:DoubleValidator { locale:"C"; decimals:2; notation:DoubleValidator.StandardNotation }
                            onEditingFinished: if (acceptableInput) visual.put(modelData[1],Number(text)/(modelData[3]||1))
                            background:Rectangle { color:backend.displaySkin.bgSunken;radius:3 }
                        }
                        MdButton { text:"↺"; implicitWidth:26;flat:true;onClicked:visual.put(modelData[1],modelData[2]) }
                    }
                }
            }
            RowLayout {
                Text { text:"源帧 "+visual.frame+" · "+(visual.draft.keys?.length||0)+" 个关键帧";color:backend.displaySkin.text }
                Repeater {
                    model:[["hold","保持"],["linear","线性"],["smooth","缓入缓出"]]
                    delegate: MdButton {
                        required property var modelData
                        text:modelData[1];flat:visual.draft.easing!==modelData[0]
                        onClicked:visual.put("easing",modelData[0])
                    }
                }
                MdButton { text:"写入此帧";onClicked:visual.mark(false) }
                MdButton { text:"移除此帧";onClicked:visual.mark(true) }
                MdButton { objectName: "inspectorOpenCurveBtn"; text:"打开曲线窗口"; onClicked: backend.openCurveWindow("scale") }
            }
            RowLayout {
                Text { Layout.fillWidth:true; elide:Text.ElideRight; text:visual.error;color:backend.displaySkin.text }
                MdButton { text:"预览"; onClicked:visual.apply(true) }
                MdButton { text:"取消"; onClicked:visual.close() }
                MdButton { text:"确定"; onClicked:visual.apply(false) }
            }
        }
    }
    property var clip: ({})
    property int frameW: 1920
    property int frameH: 1080
    property bool showDivider: true
    property bool audioOnly: hasClip() && !!(clip.trackId && String(clip.trackId).charAt(0) === "A")
    property bool videoOnly: hasClip() && !audioOnly

    function loadClip() {
        try { clip = JSON.parse(backend.selectedClipJson || "{}") } catch (e) { clip = {} }
        const size=backend.sequenceSize()
        frameW=size.width
        frameH=size.height
    }

    function hasClip() { return !!(clip && clip.clipId) }

    function scalePct() { return hasClip() && clip.transform ? Math.round((clip.transform.scale || 1) * 100) : 100 }
    function rotDeg() { return hasClip() && clip.transform ? Math.round(clip.transform.rotationDeg || 0) : 0 }
    function xPct() { return hasClip() && clip.transform ? Math.round(((clip.transform.x || 0) / Math.max(1, frameW)) * 100) : 0 }
    function yPct() { return hasClip() && clip.transform ? Math.round(((clip.transform.y || 0) / Math.max(1, frameH)) * 100) : 0 }
    function gainPct() {
        if (!hasClip() || !clip.audio) return 100
        var db = clip.audio.gainDb || 0
        if (clip.audio.muted) return 0
        var amp = Math.pow(10, db / 20)
        return Math.max(0, Math.min(100, Math.round(amp * 100)))
    }
    function dbFromPct(p) {
        if (p <= 0) return -60
        return 20 * Math.log(p / 100) / Math.log(10)
    }

    function currentT() {
        return {
            scale: scalePct() / 100,
            rotationDeg: rotDeg(),
            x: xPct() / 100 * frameW,
            y: yPct() / 100 * frameH
        }
    }

    function applyLive(scaleP, rot, xp, yp, doCommit) {
        var t = { scale: scaleP / 100, rotationDeg: rot, x: xp / 100 * frameW, y: yp / 100 * frameH }
        if (doCommit) backend.setClipTransform(t.scale, t.rotationDeg, t.x, t.y)
        else backend.previewClipTransform(t.scale, t.rotationDeg, t.x, t.y)
    }

    visible: true
    implicitHeight: Math.max(32, row.implicitHeight + 4)
    implicitWidth: row.children.reduce((sum, child) =>
        child.visible ? sum + child.width + row.spacing : sum, 16) - row.spacing

    Rectangle {
        visible: root.showDivider
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: 1
        color: backend.displaySkin.border
    }
    Flow {
        id: row
        anchors.verticalCenter: parent.verticalCenter
        anchors.left: parent.left
        anchors.leftMargin: 12
        anchors.right: parent.right
        anchors.rightMargin: 4
        spacing: 10
        opacity: root.hasClip() ? 1 : 0.35
        enabled: root.hasClip()

        Row {
            visible: !root.hasClip() || root.videoOnly
            spacing: 5
            Text { text: "缩放"; color: backend.displaySkin.text; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
            Slider {
                id: scaleSl
                width: 56; implicitWidth: 56; implicitHeight: 22; from: 10; to: 300; stepSize: 1
                value: root.scalePct()
                onMoved: if (pressed) root.applyLive(value, rotSl.value, xBox.value, yBox.value, false)
                onPressedChanged: if (!pressed) root.applyLive(value, rotSl.value, xBox.value, yBox.value, true)
            }
            Rectangle {
                width: 54; height: 22; radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border
                Row {
                    anchors.centerIn: parent; spacing: 1
                    TextInput {
                        id: scaleBox
                        width: 28; color: backend.displaySkin.text; font.family: "Consolas"; font.pixelSize: 12
                        text: Math.round(scaleSl.value)
                        horizontalAlignment: Text.AlignRight
                        onEditingFinished: { scaleSl.value = Math.max(10, Math.min(300, parseInt(text) || 100)); root.applyLive(scaleSl.value, rotSl.value, xBox.value, yBox.value, true) }
                    }
                    Text { text: "%"; color: backend.displaySkin.textMuted; font.family: "Consolas"; font.pixelSize: 12 }
                }
            }
        }

        Row {
            visible: !root.hasClip() || root.videoOnly
            spacing: 5
            Text { text: "旋转"; color: backend.displaySkin.text; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
            Slider {
                id: rotSl
                width: 56; implicitWidth: 56; implicitHeight: 22; from: -360; to: 360; stepSize: 1
                value: root.rotDeg()
                onMoved: if (pressed) root.applyLive(scaleSl.value, value, xBox.value, yBox.value, false)
                onPressedChanged: if (!pressed) root.applyLive(scaleSl.value, value, xBox.value, yBox.value, true)
            }
            Rectangle {
                width: 54; height: 22; radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border
                Row {
                    anchors.centerIn: parent; spacing: 1
                    TextInput {
                        id: rotBox
                        width: 28; color: backend.displaySkin.text; font.family: "Consolas"; font.pixelSize: 12
                        text: Math.round(rotSl.value)
                        horizontalAlignment: Text.AlignRight
                        onEditingFinished: { rotSl.value = Math.max(-360, Math.min(360, parseInt(text) || 0)); root.applyLive(scaleSl.value, rotSl.value, xBox.value, yBox.value, true) }
                    }
                    Text { text: "°"; color: backend.displaySkin.textMuted; font.family: "Consolas"; font.pixelSize: 12 }
                }
            }
        }

        Row {
            visible: !root.hasClip() || root.videoOnly
            spacing: 5
            Text { text: "X"; color: backend.displaySkin.text; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
            Rectangle {
                width: 54; height: 22; radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border
                Row {
                    anchors.centerIn: parent; spacing: 1
                    TextInput {
                        id: xBox
                        property int value: root.xPct()
                        width: 28; color: backend.displaySkin.text; font.family: "Consolas"; font.pixelSize: 12
                        text: value
                        horizontalAlignment: Text.AlignRight
                        onEditingFinished: { value = Math.max(-100, Math.min(100, parseInt(text) || 0)); root.applyLive(scaleSl.value, rotSl.value, value, yBox.value, true) }
                    }
                    Text { text: "%"; color: backend.displaySkin.textMuted; font.family: "Consolas"; font.pixelSize: 12 }
                }
            }
        }

        Row {
            visible: !root.hasClip() || root.videoOnly
            spacing: 5
            Text { text: "Y"; color: backend.displaySkin.text; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
            Rectangle {
                width: 54; height: 22; radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border
                Row {
                    anchors.centerIn: parent; spacing: 1
                    TextInput {
                        id: yBox
                        property int value: root.yPct()
                        width: 28; color: backend.displaySkin.text; font.family: "Consolas"; font.pixelSize: 12
                        text: value
                        horizontalAlignment: Text.AlignRight
                        onEditingFinished: { value = Math.max(-100, Math.min(100, parseInt(text) || 0)); root.applyLive(scaleSl.value, rotSl.value, xBox.value, value, true) }
                    }
                    Text { text: "%"; color: backend.displaySkin.textMuted; font.family: "Consolas"; font.pixelSize: 12 }
                }
            }
        }

        Row {
            visible: !root.hasClip() || root.audioOnly
            spacing: 5
            Text { text: "音量"; color: backend.displaySkin.text; font.pixelSize: 12; anchors.verticalCenter: parent.verticalCenter }
            Slider {
                id: gainSl
                width: 56; implicitWidth: 56; implicitHeight: 22; from: 0; to: 100; stepSize: 1
                value: root.gainPct()
                onMoved: if (pressed) backend.previewClipGain(root.dbFromPct(value))
                onPressedChanged: if (!pressed) backend.setClipGain(root.dbFromPct(value))
            }
            Rectangle {
                width: 54; height: 22; radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border
                Row {
                    anchors.centerIn: parent; spacing: 1
                    TextInput {
                        width: 28; color: backend.displaySkin.text; font.family: "Consolas"; font.pixelSize: 12
                        text: Math.round(gainSl.value)
                        horizontalAlignment: Text.AlignRight
                        onEditingFinished: { gainSl.value = Math.max(0, Math.min(100, parseInt(text) || 0)); backend.setClipGain(root.dbFromPct(gainSl.value)) }
                    }
                    Text { text: "%"; color: backend.displaySkin.textMuted; font.family: "Consolas"; font.pixelSize: 12 }
                }
            }
        }

        MdButton {
            id: resetProps
            objectName: "resetProps"
            text: "复位"
            pixelSize: 12
            implicitHeight: 24
            implicitWidth: 56
            onClicked: {
                if (root.audioOnly) {
                    gainSl.value = 100
                    backend.setClipGain(0)
                } else {
                    scaleSl.value = 100; rotSl.value = 0; xBox.value = 0; yBox.value = 0
                    backend.setClipTransform(1, 0, 0, 0)
                }
            }
        }
    }

    Connections { target: backend; function onSelectionChanged() { root.loadClip() } function onProjectChanged() { root.loadClip() } }
    Component.onCompleted: loadClip()
}
