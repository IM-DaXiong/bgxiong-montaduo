import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

Item {
    id: root
    objectName: "inspector"
    property var clip: ({})
    property int frameW: 1920
    property int frameH: 1080
    property bool showDivider: true
    property bool audioOnly: hasClip() && !!(clip.trackId && String(clip.trackId).charAt(0) === "A")
    property bool videoOnly: hasClip() && !audioOnly

    function loadClip() {
        try { clip = JSON.parse(backend.selectedClipJson || "{}") } catch (e) { clip = {} }
        try {
            var seq = JSON.parse(backend.sequenceJson || "{}")
            if (seq.width) frameW = seq.width
            if (seq.height) frameH = seq.height
        } catch (e) {}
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
                    gainSl.value = 75
                    backend.setClipGain(root.dbFromPct(75))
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
