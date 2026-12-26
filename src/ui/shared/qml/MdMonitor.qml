import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Item {
    id: root
    readonly property bool draggingSource: previewDrag.pressed && previewDrag.moved
    property string title: "监视器"
    property int playhead: 0
    property real frameRate: 24
    property bool program: false
    readonly property alias screenItem: viewer
    property int timelineEnd: -1
    property int sourceEnd: {
        void backend.selectedAssetId
        void backend.revision
        return backend.sourceDurationFrames() - 1
    }
    readonly property int endFrame: program ? timelineEnd : sourceEnd
    readonly property bool focusedDeck: backend.activeMonitor === (program ? "program" : "source")
    readonly property int rangeBegin: program ? backend.programIn : backend.markIn
    readonly property int rangeEnd: program ? backend.programOut : backend.markOut
    readonly property bool marked: (program || backend.hasSourceMarks) && rangeEnd > rangeBegin
    onMarkedChanged: if (!marked && cycle === 2) { cycle = 0; applyOptions() }
    function jump(position) {
        root.activated()
        backend.scrubMonitor(program, Math.min(Math.max(0,endFrame),Math.max(0,position)), false)
    }
    property int cycle: 0
    property bool silent: false
    property int lastVolume: 75
    function applyOptions() { backend.monitorOptions(program, cycle, Math.round(level.value), silent) }
    signal activated()
    signal sourceDragging(point position, var info)
    signal sourceReleased(point position, var info)
    signal sourceCanceled()

    function tc(frame) {
        var fps = Math.max(1, Math.round(root.frameRate))
        var f = Math.max(0, Math.floor(frame))
        var ff = f % fps
        var tot = Math.floor(f / fps)
        var ss = tot % 60
        var mm = Math.floor(tot / 60) % 60
        var hh = Math.floor(tot / 3600)
        function p(n) { return (n < 10 ? "0" : "") + n }
        return p(hh) + ":" + p(mm) + ":" + p(ss) + ":" + p(ff)
    }

    Rectangle {
        anchors.fill: parent
        color: "transparent"
        border.width: 1
        border.color: root.focusedDeck ? backend.displaySkin.accentFill : backend.displaySkin.border

        ColumnLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            anchors.topMargin: 6
            anchors.bottomMargin: 5
            spacing: 0

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                id: viewer
                Layout.minimumHeight: 80
                color: backend.displaySkin.mediaMatte
                radius: 3
                Image {
                    id: frame
                    anchors.fill: parent
                    fillMode: Image.PreserveAspectFit
                    asynchronous: false
                    cache: false
                    visible: status === Image.Ready
                    source: root.program ? backend.programFrameUrl : backend.sourceFrameUrl
                }
                Text {
                    anchors.centerIn: parent
                    color: backend.displaySkin.mediaText
                    visible: !frame.visible
                    text: root.program ? "时间线监视器（等待 MLT 帧）" : "原素材监视器（等待 MLT 帧）"
                }
                MouseArea {
                    id: previewDrag
                    objectName: root.program ? "programImage" : "sourceImage"
                    anchors.fill: parent
                    preventStealing: true
                    property string pressedAsset
                    property point origin
                    property bool moved: false
                    property var info: null
                    cursorShape: root.program ? Qt.ArrowCursor : moved ? Qt.ClosedHandCursor : Qt.OpenHandCursor
                    onPressed: mouse => {
                        pressedAsset=backend.selectedAssetId
                        origin=mapToItem(null,mouse.x,mouse.y)
                        moved=false
                        info=null
                    }
                    onPositionChanged: mouse => {
                        if (root.program || !pressed) return
                        const p=mapToItem(null,mouse.x,mouse.y)
                        if (!moved && Math.abs(p.x-origin.x)+Math.abs(p.y-origin.y)>=Qt.styleHints.startDragDistance) {
                            moved=true
                            if (pressedAsset===backend.selectedAssetId) info=backend.beginSourceDrag()
                        }
                        if (info && info.token) { info.noSnap=!!(mouse.modifiers & Qt.AltModifier); root.sourceDragging(p,info) }
                    }
                    onReleased: mouse => {
                        if (!moved) root.activated()
                        else if (info && info.token) { info.noSnap=!!(mouse.modifiers & Qt.AltModifier); root.sourceReleased(mapToItem(null,mouse.x,mouse.y),info) }
                        info=null
                        moved=false
                    }
                    function abortDrag() {
                        if (info) root.sourceCanceled()
                        info=null
                    }
                    onCanceled: abortDrag()
                    Shortcut {sequence:"Esc";enabled:root.draggingSource;onActivated:previewDrag.abortDrag()}
                    Connections {
                        target: previewDrag.Window.window
                        function onActiveChanged() { if (!previewDrag.Window.window.active) previewDrag.abortDrag() }
                    }
                }
                MdButton {
                    visible: !root.program && backend.selectedMediaKind==="video" && !(sound.expanded && viewer.height < 220)
                    anchors.right: parent.right; anchors.top: parent.top; anchors.margins: 6
                    pixelSize: 12
                    text: ({"proxy":"代理","original":"原片","paused":"代理已暂停","building":"生成代理中"})[backend.proxyState] || "原片"
                    onClicked: proxyMenu.popup()
                    MdMenu {
                        id: proxyMenu
                        property bool busy: ["paused","building"].includes(backend.proxyState)
                        MenuItem { text:"显示原片"; enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("original") }
                        MenuItem { text:"使用代理"; enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("use") }
                        MenuItem { text:"重建代理"; enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("build") }
                        MenuItem { text:backend.proxyState==="paused"?"继续生成":"暂停生成";enabled:proxyMenu.busy;onTriggered:backend.proxyAction(backend.proxyState==="paused"?"resume":"pause") }
                        MenuItem { text:"取消生成";enabled:proxyMenu.busy;onTriggered:backend.proxyAction("cancel") }
                        MenuItem { text:"清理本版本代理";enabled:!proxyMenu.busy;onTriggered:backend.proxyAction("clear") }
                    }
                }
                Rectangle {
                    id: sound
                    objectName: "monitorSound"
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 6
                    width: 38
                    height: expanded ? Math.min(174,viewer.height-12) : 32
                    radius: 8
                    color: Qt.alpha(backend.displaySkin.mediaMatte,0.86)
                    property bool expanded: false
                    function reveal() { expanded=true; hideSound.restart() }
                    HoverHandler {
                        id: soundHover
                        onHoveredChanged: if (hovered) sound.reveal(); else hideSound.restart()
                    }
                    Timer {
                        id: hideSound
                        interval: 1100
                        onTriggered: if (!soundHover.hovered && !level.pressed && !level.activeFocus) sound.expanded=false
                    }
                    MdTransportButton {
                        id: speaker
                        objectName: "muteControl"
                        floating: true
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: 2
                        width: 34
                        kind: root.silent ? "muted" : "speaker"
                        tooltipText: root.silent ? "取消静音" : "静音"
                        onHoveredChanged: if (hovered) sound.reveal()
                        onClicked: {
                            sound.reveal()
                            root.silent = !root.silent
                            if (!root.silent && !level.value) level.value=root.lastVolume
                            root.applyOptions()
                        }
                        Keys.onUpPressed: { sound.reveal(); level.increase(); level.moved() }
                        Keys.onDownPressed: { sound.reveal(); level.decrease(); level.moved() }
                    }
                    Text {
                        id: percent
                        visible: sound.expanded && sound.height>=110
                        anchors.top: parent.top; anchors.topMargin: 5
                        anchors.horizontalCenter: parent.horizontalCenter
                        text: (root.silent ? 0 : Math.round(level.value)) + "%"
                        color: backend.displaySkin.mediaText
                        font.pixelSize: 11
                    }
                    Slider {
                        id: level
                        objectName: "monitorVolumeControl"
                        visible: sound.expanded
                        anchors.horizontalCenter: parent.horizontalCenter
                        anchors.top: parent.top; anchors.topMargin: percent.visible ? 20 : 2
                        anchors.bottom: speaker.top; anchors.bottomMargin: 2
                        width: parent.width
                        padding: 6
                        orientation: Qt.Vertical
                        Accessible.name: "监听音量"
                        from: 0; to: 100; value: 75; stepSize: 1
                        focusPolicy: Qt.TabFocus
                        onActiveFocusChanged: if (!activeFocus) hideSound.restart()
                        onPressedChanged: if (!pressed) hideSound.restart()
                        onMoved: {
                            root.silent = Math.round(value) === 0
                            if (!root.silent) root.lastVolume=Math.round(value)
                            root.applyOptions()
                            hideSound.restart()
                        }
                        background: Rectangle {
                            x: (level.width-width)/2; y: level.topPadding
                            height: level.availableHeight; width: 4; radius: 2
                            color: backend.displaySkin.seekTrack
                            Rectangle {
                                width: parent.width; height: level.position * parent.height
                                anchors.bottom: parent.bottom; radius: 2
                                color: backend.displaySkin.accentFill
                            }
                        }
                        handle: Rectangle {
                            x: (level.width-width)/2
                            y: level.topPadding + level.visualPosition*(level.availableHeight-height)
                            width: 12; height: 12; radius: 6
                            color: backend.displaySkin.mediaText
                        }
                    }
                }
            }

            Item {
                id: deckInfo
                objectName: "monitorDeckInfo"
                Layout.fillWidth: true
                Layout.preferredHeight: 28
                Layout.topMargin: 4
                readonly property bool compact: width < 448
                Rectangle {
                    id: clockBox
                    width: deckInfo.compact ? 92 : 88
                    height: 22
                    radius: 4
                    x: deckInfo.compact ? 5 : 0
                    y: deckInfo.compact ? -32 : 3
                    color: deckInfo.compact ? Qt.alpha(backend.displaySkin.mediaMatte,.8) : "transparent"
                    TextInput {
                        id: deckClock
                        anchors.horizontalCenter: parent.horizontalCenter
                        objectName: "monitorClock"
                        Accessible.name: "定位时码"
                        selectByMouse: true
                        enabled: root.endFrame >= 0
                        maximumLength: 12
                        onActiveFocusChanged: if (activeFocus) { root.activated(); selectAll() }
                        onEditingFinished: {
                            let parts = text.split(":").map(Number)
                            const fps = Math.max(1, Math.round(root.frameRate))
                            if (parts.length === 4 && parts.every(v => Number.isInteger(v) && v >= 0)
                                    && parts[1]<60 && parts[2]<60 && parts[3]<fps)
                                root.jump(((parts[0]*60+parts[1])*60+parts[2])*fps+parts[3])
                            text = Qt.binding(function() { return root.tc(root.playhead) })
                            focus = false
                        }
                        Keys.onEscapePressed: { text = root.tc(root.playhead); focus = false }
                        anchors.verticalCenter: parent.verticalCenter
                        text: root.tc(root.playhead)
                        color: backend.displaySkin.accentInk
                        font.family: "Consolas"
                        font.pixelSize: 12
                        font.bold: true
                    }

                }
                Text {
                    visible: !deckInfo.compact
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.tc(root.endFrame+1)
                    font.family: "Consolas"; font.pixelSize: 12
                    color: backend.displaySkin.textMuted
                }
                Row {
                    id: transport
                    objectName: "monitorTransport"
                    anchors.centerIn: parent
                    height: 28
                    spacing: Math.max(0,Math.min(5,Math.floor((deckInfo.width-(deckInfo.compact?0:164)-(root.program?284:256))/(root.program?9:8))))
                    MdTransportButton {
                        kind: "first"; tooltipText: "首帧"
                        visible: deckInfo.width>=256
                        onClicked: root.jump(0)
                    }
                    MdTransportButton {
                        kind: "in"; actionId: "source.markIn"
                        visible: deckInfo.width>=200
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "prev"; actionId: "play.stepBack"
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "play"; actionId: "play.toggle"
                        paused: !(backend.playing && root.focusedDeck)
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "next"; actionId: "play.stepForward"
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "out"; actionId: "source.markOut"
                        visible: deckInfo.width>=200
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        kind: "last"; tooltipText: "尾帧"
                        visible: deckInfo.width>=256
                        onClicked: root.jump(root.endFrame)
                    }
                    MdTransportButton {
                        objectName: "loopModeControl"
                        kind: root.cycle===2 ? "loopRange" : "loop"
                        highlighted: root.cycle!==0
                        tooltipText: ["循环关","整段循环","选区循环"][root.cycle]
                        onClicked: { root.cycle=(root.cycle+1)%(root.marked?3:2); root.applyOptions() }
                    }
                    MdTransportButton {
                        visible: root.program && deckInfo.width>=284
                        kind: "audition"; actionId: "preview.audition"
                        onClicked: { root.activated(); backend.invokeAction(actionId) }
                    }
                    MdTransportButton {
                        objectName: "monitorMore"
                        kind: "more"; tooltipText: "更多播放选项"
                        onClicked: deckMenu.popup()
                        MdMenu {
                            id: deckMenu
                            MenuItem { text: "首帧"; onTriggered: root.jump(0) }
                            MenuItem { text: "尾帧  "+root.tc(Math.max(0,root.endFrame)); onTriggered: root.jump(root.endFrame) }
                            MenuItem { text: "设置入点"; onTriggered: {root.activated();backend.invokeAction("source.markIn")} }
                            MenuItem { text: "设置出点"; onTriggered: {root.activated();backend.invokeAction("source.markOut")} }
                            MenuItem { text: "到入点"; enabled:root.marked; onTriggered: root.jump(root.rangeBegin) }
                            MenuItem { text: "到出点"; enabled:root.marked; onTriggered: root.jump(root.rangeEnd-1) }
                            MenuItem { text: "清除标记"; enabled:root.marked; onTriggered: root.program ? backend.clearProgramMarks() : backend.clearMarks() }
                            MenuItem { text: "试听"; visible:root.program && deckInfo.width<284; onTriggered: {root.activated();backend.invokeAction("preview.audition")} }
                            MenuItem { text: "音频输出"; onTriggered: volumePopup.open() }
                        }
                    }
                }
                Popup {
                    id: volumePopup
                    y: -height
                    width: Math.min(root.width,320)
                    x: parent.width-width
                    property var devices: []
                    onAboutToShow: devices = [""].concat(Array.from(backend.outputDevices()))
                    background: Rectangle { color: backend.displaySkin.bgRaised; radius: 4 }
                    contentItem: ColumnLayout {
                        Text {
                            Layout.fillWidth: true
                            visible: root.focusedDeck && backend.playing
                            color: backend.busPeak>=1 ? backend.displaySkin.playhead : backend.displaySkin.text
                            wrapMode:Text.Wrap
                            text: "总线峰值 "+(backend.busPeak>0?(20*Math.log10(backend.busPeak)).toFixed(1):"−∞")+" dBFS  "+
                            (backend.busLufs> -150?backend.busLufs.toFixed(1):"—")+" LUFS-M"+(backend.busPeak>=1?"  削波风险":"")
                        }
                        Column {
                            Layout.fillWidth: true
                            spacing: 2
                            Repeater {
                                model: 2
                                Rectangle {
                                    required property int index
                                    width: parent.width
                                    height: 5
                                    color: backend.displaySkin.mediaMatte
                                    readonly property real amplitude: root.focusedDeck ? (index ? backend.rightPeak : backend.leftPeak) : 0
                                    Rectangle {
                                        height: parent.height
                                        width: parent.width * Math.min(1,Math.max(0,1+Math.log10(Math.max(0.001,parent.amplitude))/3))
                                        color: parent.amplitude>=1 ? backend.displaySkin.accentHover : backend.displaySkin.accentFill
                                    }
                                }
                            }
                        }
                        Repeater {
                            model: volumePopup.devices
                            MdButton {
                                required property string modelData
                                Layout.fillWidth: true
                                Layout.maximumWidth: volumePopup.availableWidth
                                text: modelData || "系统默认输出"
                                primary: backend.outputDevice === modelData
                                pixelSize: 11
                                onClicked: { backend.selectOutputDevice(modelData); volumePopup.close() }
                            }
                        }

                    }
                }
            }
            Item {
                id: seekRow
                objectName: "monitorSeek"
                Layout.fillWidth: true
                Layout.preferredHeight: 14
                Layout.topMargin: 1

                Item {
                    id: sourceMarks
                    objectName: "sourceMarks"
                    anchors.fill: parent
                    z: 0
                    property int dur: Math.max(1, seek.to)
                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width
                        height: 4
                        radius: 2
                        color: backend.displaySkin.seekTrack
                    }
                    Rectangle {
                        visible: root.marked
                        anchors.verticalCenter: parent.verticalCenter
                        height: 4
                        radius: 2
                        width: Math.max(2, ((root.rangeEnd - 1 - root.rangeBegin) / Math.max(1, sourceMarks.dur)) * parent.width)
                        x: (root.rangeBegin / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                        opacity: 0.35
                    }
                    Rectangle {
                        visible: root.marked
                        width: 2
                        height: parent.height
                        x: (root.rangeBegin / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                    }
                    Rectangle {
                        visible: root.marked
                        width: 2
                        height: parent.height
                        x: (Math.max(0,root.rangeEnd-1) / Math.max(1, sourceMarks.dur)) * parent.width
                        color: backend.displaySkin.accentFill
                    }
                }

                Slider {
                    id: seek
                    anchors.fill: parent
                    objectName: "monitorScrubber"
                    z: 1
                    from: 0
                    to: Math.max(0,root.endFrame)
                    enabled: root.endFrame > 0
                    value: root.playhead
                    background: Item { }
                    handle: Rectangle {
                        implicitWidth: 10
                        implicitHeight: 10
                        radius: 5
                        color: (seek.pressed || scrubMouse.pressed) ? backend.displaySkin.accentHover : backend.displaySkin.accentFill
                        scale: (seek.pressed || scrubMouse.pressed) ? 1.25 : 1
                        y: Math.round((seek.availableHeight - height) / 2)
                        x: seek.leftPadding + seek.visualPosition * (seek.availableWidth - width)
                    }
                    function scrubTo(frame, dragging) {
                        root.activated()
                        backend.scrubMonitor(root.program, Math.round(frame), dragging)
                    }
                    onMoved: scrubTo(value, false)
                    MouseArea {
                        id: scrubMouse
                        objectName: "monitorScrubMouse"
                        anchors.fill: parent
                        hoverEnabled: true
                        preventStealing: true
                        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

                        function scrubAt(x, dragging) {
                            const handleWidth = seek.handle.width
                            const span = Math.max(1, seek.availableWidth - handleWidth)
                            const ratio = Math.max(0, Math.min(1, (x - seek.leftPadding - handleWidth / 2) / span))
                            seek.scrubTo(seek.from + (seek.to - seek.from) * (seek.mirrored ? 1 - ratio : ratio), dragging)
                        }

                        property bool restorePlay: false
                        onPressed: function(mouse) {
                            restorePlay = backend.playing && backend.activeMonitor === (root.program ? "program" : "source")
                            seek.forceActiveFocus(Qt.MouseFocusReason)
                            scrubAt(mouse.x, true)
                        }
                        onPositionChanged: function(mouse) { if (pressed) scrubAt(mouse.x, true) }
                        onReleased: function(mouse) { scrubAt(mouse.x, false); if (restorePlay && !backend.playing) backend.togglePlay() }
                        onCanceled: backend.scrubMonitor(root.program, root.playhead)
                    }
                }
            }

        }
    }
}
