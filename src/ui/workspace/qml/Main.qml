import QtQuick
import QtQuick.Window
import QtQml
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

ApplicationWindow {
    id: root
    objectName: "mainWindow"
    MdEditReview {
        id: reviewDialog
        parent: Overlay.overlay
        anchors.centerIn: parent
        onLocate: frame => timelineSurface.panTo(frame * timelineSurface.pixelsPerFrame
            - (timelineSurface.width - timelineSurface.nameWidth) * 0.2)
    }
    MdExchange { id: exchangeDialog; parent: Overlay.overlay; anchors.centerIn: parent }
    MdMulticam { id: multicamDialog; parent: Overlay.overlay; anchors.centerIn: parent }
    MdProjectLibrary { id: projectLibrary }
    MdMotionProject { id: motion; anchors.centerIn: parent; width: Math.min(root.width-32,700) }
    MdCaptions { id: subtitles; anchors.centerIn: parent; width: Math.min(root.width-32,930); height: Math.min(root.height-32,590) }
    MdDialog {
        id: syncDialog
        objectName: "firstSyncDialog"
        property string canvasName
        heading: "同步画布"
        anchors.centerIn: parent
        width: Math.min(460, root.width * 0.95)
        onOpened: syncOk.forceActiveFocus()
        onClosed: backend.answerSync(false)
        ColumnLayout {
            width: syncDialog.availableWidth
            spacing: 20
            Text {
                Layout.fillWidth: true
                text: "是否同步「" + syncDialog.canvasName + "」的画布内容？"
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                maximumLineCount: 4
                elide: Text.ElideRight
                color: backend.displaySkin.text
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                MdButton { text: "取消"; onClicked: syncDialog.close() }
                MdButton {
                    id: syncOk
                    text: "确定"
                    primary: true
                    onClicked: { backend.answerSync(true); syncDialog.close() }
                }
            }
        }
    }
    MdDialog {
        id: renderDialog
        objectName: "renderDialog"
        anchors.centerIn: parent
        heading: "导出"
        width: Math.min(root.width-48,570)
        property string format: "mp4"
        property bool marked: false
        property string warnings: ""
        property int sizeOption: 0
        property int fps: 0
        property int channels: 2
        property int rate: 48000
        property bool burn: true
        function settings() {
            const s={}
            if (format!=="wav") {
                s.captions=burn
                if (sizeOption>0) {
                    const sizes=[[0,0],[1280,720],[1920,1080],[720,1280],[1080,1920]]
                    s.width=sizes[sizeOption][0]
                    s.height=sizes[sizeOption][1]
                }
            }
            if (format!=="png") { s.rate=rate;s.channels=channels }
            if (format==="mp4") {s.fps=fps;s.kbps=Number(bitrate.text)||0}
            return s
        }
        onOpened: {
            addJob.forceActiveFocus()
            Qt.callLater(()=>{if (visible) warnings=backend.renderWarnings()})
        }
        contentItem: ColumnLayout {
            spacing: 10
            RowLayout {
                Repeater {
                    model: ["mp4","wav","png"]
                    MdButton {
                        required property string modelData
                        text: modelData==="mp4"?"MP4 · H.264 / AAC":modelData==="wav"?"WAV":"PNG · 当前帧"
                        flat: modelData!==renderDialog.format
                        onClicked: renderDialog.format=modelData
                    }
                }
            }
            RowLayout {
                visible: renderDialog.format!=="png"
                MdButton { text: "全片"; flat: renderDialog.marked; onClicked: renderDialog.marked=false }
                MdButton {
                    text: "时间线入出点"
                    flat: !renderDialog.marked
                    enabled: backend.programOut>backend.programIn
                    onClicked: renderDialog.marked=true
                }
                Text {
                    color: backend.displaySkin.text
                    text: renderDialog.marked?backend.programIn+" – "+(backend.programOut-1)+" 帧":""
                }
            }
            RowLayout {
                visible:renderDialog.format!=="wav"
                Repeater {
                    model:["工程画幅","横 720p","横 1080p","竖 720p","竖 1080p"]
                    MdButton {
                        required property int index
                        required property string modelData
                        text:modelData;flat:renderDialog.sizeOption!==index
                        onClicked:renderDialog.sizeOption=index
                    }
                }
            }
            RowLayout {
                visible:renderDialog.format==="mp4"
                Repeater {
                    model:[0,24,25,30,50,60]
                    MdButton {
                        required property int modelData
                        text:modelData?String(modelData):"工程帧率"
                        flat:renderDialog.fps!==modelData
                        implicitWidth:modelData?38:88
                        onClicked:renderDialog.fps=modelData
                    }
                }
                Text { text:"kbps"; color:backend.displaySkin.text }
                TextField {
                    id:bitrate
                    Layout.preferredWidth:88
                    selectByMouse:true
                    placeholderText:"自动"
                    validator:IntValidator {bottom:1;top:200000}
                    color:backend.displaySkin.text
                    background:Rectangle {color:backend.displaySkin.bgSunken;radius:3}
                }
            }
            RowLayout {
                visible:renderDialog.format!=="png"
                Repeater {
                    model:[44100,48000]
                    MdButton {
                        required property int modelData
                        text:(modelData/1000)+" kHz";flat:renderDialog.rate!==modelData
                        onClicked:renderDialog.rate=modelData
                    }
                }
                MdButton {text:"单声道";flat:renderDialog.channels!==1;onClicked:renderDialog.channels=1}
                MdButton {text:"立体声";flat:renderDialog.channels!==2;onClicked:renderDialog.channels=2}
            }
            RowLayout {
                visible:renderDialog.format!=="wav"
                MdButton {text:renderDialog.burn?"烧录可见文字":"不烧录文字";flat:!renderDialog.burn;onClicked:renderDialog.burn=!renderDialog.burn}
            }
            Text {
                Layout.fillWidth:true;wrapMode:Text.Wrap
                visible:text.length>0
                textFormat:Text.PlainText
                color:backend.displaySkin.text
                text:renderDialog.warnings
            }
            ListView {
                clip: true
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(140,contentHeight)
                model: backend.exportJobs
                delegate: RowLayout {
                    required property var modelData
                    width: ListView.view.width
                    height: 36
                    Text {
                        text: modelData.file+" · r"+modelData.revision
                        color: backend.displaySkin.text
                        elide: Text.ElideMiddle
                        Layout.fillWidth: true
                    }
                    Text {
                        color: backend.displaySkin.textMuted
                        text: ({queued:"排队中",running:modelData.percent+"%",failed:modelData.error||"失败",done:"完成",canceled:"已取消"})[modelData.state]
                    }
                    MdButton {
                        text: modelData.state==="done"?"打开目录":modelData.state==="running"||modelData.state==="queued"?"取消":"重试"
                        onClicked: backend.manageExport(modelData.id,modelData.state==="done"?"folder":modelData.state==="running"||modelData.state==="queued"?"cancel":"retry")
                    }
                }
            }
            RowLayout {
                Text { Layout.fillWidth: true; color: backend.displaySkin.textMuted; elide: Text.ElideRight; text: backend.statusText }
                MdButton {
                    id: addJob
                    text: "选择位置并导出"
                    enabled: (!renderDialog.marked || renderDialog.format==="png" || backend.programOut>backend.programIn) &&
                             (renderDialog.format!=="mp4" || !bitrate.text || bitrate.acceptableInput)
                    onClicked: backend.exportMediaPrompt(renderDialog.format,renderDialog.marked,renderDialog.settings())
                }
            }
        }
    }
    width: 1440
    height: 900
    visibility: Window.Windowed
    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowSystemMenuHint | Qt.WindowMinimizeButtonHint | Qt.WindowMaximizeButtonHint | Qt.WindowCloseButtonHint
    title: "漫朵剪辑台 — " + (backend.projectName || "未打开")
    color: backend.displaySkin.bg
    palette.window: backend.displaySkin.bgRaised
    palette.windowText: backend.displaySkin.text
    palette.base: backend.displaySkin.bgSunken
    palette.text: backend.displaySkin.text
    palette.button: backend.displaySkin.button
    palette.buttonText: backend.displaySkin.text
    palette.highlight: backend.displaySkin.accentFill
    palette.highlightedText: backend.displaySkin.accentText
    palette.toolTipBase: backend.displaySkin.bgRaised
    palette.toolTipText: backend.displaySkin.text
    font.family: "Segoe UI"
    font.pixelSize: 14
    property bool isMaximized: visibility === Window.Maximized
    function toggleMaximized() {
        if (root.visibility === Window.Maximized) root.showNormal()
        else root.showMaximized()
    }

    property alias tooltipLayer: tooltipLayer
    property bool tooltipMotion: {
        void active
        return backend.uiAnimationsEnabled()
    }
    Item {
        id: tooltipLayer
        anchors.fill: parent
        z: 10000
        property Item owner
    }

    readonly property bool shortcutOk: {
        var it = activeFocusItem
        return !(it && (it instanceof TextInput || it instanceof TextEdit || it instanceof TextField || it instanceof TextArea))
    }

    function tc(frame) {
        var fps = Math.max(1, Math.round(backend.sourceFps))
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
        id: workspaceFrame
        objectName: "workspaceFrame"
        anchors.fill: parent
        z: 10
        color: "transparent"
        border.width: 1
        border.color: backend.displaySkin.windowFrame
    }

    Instantiator {
        model: {
            try { return JSON.parse(backend.actionsJson || "{}").actions || [] }
            catch (e) { return [] }
        }
        Shortcut {
            required property var modelData
            context: Qt.ApplicationShortcut
            enabled: (!ripple || (backend.activeMonitor==="program" && !root.Overlay.overlay.visible &&
                     !timelineSurface.clipCaptured && !timelineSurface.pendingClipEdit &&
                     !assetBin.draggingAsset && !sourceView.draggingSource)) && root.shortcutOk && !canvasDialog.visible && !keysDialog.visible && !assetInfoDialog.visible
            readonly property bool ripple: modelData.id==="edit.timeline.leftRipple" || modelData.id==="edit.timeline.rightRipple"
            autoRepeat: !ripple
            sequences: modelData.sequences
            onActivated: backend.invokeAction(modelData.id)
        }
    }

    property real splitRatio: Number(backend.layoutValue("splitRatio", 0.5))
    property real binRatio: Number(backend.layoutValue("binRatio", 0.21))
    property bool episodeContextOpen: false
    property bool shotReviewOpen: false
    property bool tallMediaPool: Boolean(backend.layoutValue("tallMediaPool", false))
    property real tallBinRatio: Number(backend.layoutValue("tallBinRatio", 0.21))
    property real tallTimelineRatio: Number(backend.layoutValue("tallTimelineRatio", 0.5556))
    property real activeTimelineRatio: tallMediaPool ? tallTimelineRatio : previewTimelineRatio
    readonly property int headerHeight: 46
    property real previewTimelineRatio: Number(backend.layoutValue("previewTimelineRatio", 0.5556))

    ColumnLayout {
        id: rootLayout
        anchors.fill: parent
        spacing: 0

        Rectangle {
            id: workspaceHeader
            objectName: "workspaceHeader"
            Layout.fillWidth: true
            Layout.preferredHeight: root.headerHeight
            color: backend.displaySkin.bgRaised
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom; height: 1; color: backend.displaySkin.border }

            MouseArea {
                id: headerDrag
                objectName: "headerDrag"
                anchors.fill: parent
                acceptedButtons: Qt.LeftButton
                onPressed: root.startSystemMove()
                onDoubleClicked: root.toggleMaximized()
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: windowControls.width + 16
                spacing: 8
                z: 1
                clip: true

                Row {
                    id: headerBrand
                    objectName: "headerBrand"
                    spacing: 6
                    height: parent.height
                    Item {
                        width: 31; height: 29
                        anchors.verticalCenter: parent.verticalCenter
                        Image {
                            objectName: "manduoBrandIcon"
                            anchors.centerIn: parent
                            width: 28; height: 28
                            fillMode: Image.PreserveAspectFit
                            readonly property real pixels: 28 * Screen.devicePixelRatio
                            source: "qrc:/manduo-" + (pixels <= 28 ? 28 : pixels <= 40 ? 40 :
                                    pixels <= 48 ? 48 : pixels <= 64 ? 64 : 96) + ".png"
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: "Manduo"
                        color: backend.displaySkin.text
                        font.pixelSize: 18
                        font.bold: true
                    }
                }

                Rectangle { width: 1; height: 22; color: backend.displaySkin.border }

                Text {
                    id: projectCrumb
                    Layout.maximumWidth: Math.max(110, Math.min(310, root.width * 0.22))
                    elide: Text.ElideMiddle
                    text: "工程  /  " + backend.projectName
                    color: backend.displaySkin.textMuted
                    font.pixelSize: 14
                    MouseArea {
                        anchors.fill: parent
                        hoverEnabled: true
                        cursorShape: Qt.PointingHandCursor
                        onClicked: projectMenu.open()
                    }
                    MdMenu {
                        id: projectMenu
                        y: projectCrumb.height
                        width: 280
                        property var points: []
                        onAboutToShow: { backend.refreshRecentProjects(); points = backend.recoveryPoints() }
                        Action { text: "新建工程"; onTriggered: projectFormat.open() }
                        Action { text: "更改帧率并另存"; enabled: !backend.canvasBusy && backend.projectPath.length>0; onTriggered: rateDialog.open() }
                        Action { text: "打开工程"; onTriggered: backend.openProjectPrompt("") }
                        Action { text: "项目管理"; onTriggered: projectLibrary.open() }
                        Action { text: "导入目录…"; enabled: !backend.importing && !backend.canvasBusy; onTriggered: backend.importDirectoryPrompt() }
                        Action { text: "修改记录…"; enabled: backend.projectPath.length > 0; onTriggered: reviewDialog.open() }
                        Action { text: "多机位剪辑…"; enabled: backend.projectPath.length > 0; onTriggered: multicamDialog.open() }
                        Action { text: motion.label("动态模板…", "Motion templates…"); enabled: backend.projectPath.length > 0; onTriggered: motion.open() }
                        Action { text: "标题与字幕…"; enabled: backend.projectPath.length > 0; onTriggered: subtitles.editCue(-1) }
                        Action { text: "打包工程及原件"; enabled: !backend.canvasBusy && backend.projectPath.length > 0; onTriggered: backend.saveCopyPrompt(true) }
                        Action { text: "另存工程副本"; enabled: !backend.canvasBusy && backend.projectPath.length > 0; onTriggered: backend.saveCopyPrompt() }
                        Action { text: "重连离线素材"; enabled: !backend.canvasBusy && backend.projectPath.length > 0; onTriggered: backend.relinkPrompt() }
                        Action { text: "创建恢复点"; enabled: backend.projectPath.length>0; onTriggered: backend.saveRecoveryPoint() }
                        MdMenu {
                            title: "从恢复点另存"
                            enabled: projectMenu.points.length>0
                            Instantiator {
                                model: projectMenu.points
                                delegate: MenuItem {
                                    required property string modelData
                                    text: Qt.formatDateTime(new Date(Date.UTC(+modelData.slice(1,5),+modelData.slice(5,7)-1,
                                        +modelData.slice(7,9),+modelData.slice(9,11),+modelData.slice(11,13),
                                        +modelData.slice(13,15))),"yyyy-MM-dd hh:mm:ss")
                                    onTriggered: backend.recoverCopy(modelData)
                                }
                                onObjectAdded: function(index, object) { recoveryMenu.insertItem(index,object) }
                                onObjectRemoved: function(index, object) { recoveryMenu.removeItem(object) }
                            }
                            id: recoveryMenu
                        }
                        MenuSeparator { }
                        Instantiator {
                            id: recentInstantiator
                            model: backend.recentProjects
                            delegate: MenuItem {
                                text: (modelData.current ? "✓ " : "    ") + modelData.label + (modelData.missing ? "（失效）" : "")
                                enabled: !(modelData.current === true)
                                onTriggered: {
                                    if (modelData.missing) {
                                        removeRecentDialog.path = modelData.path
                                        removeRecentDialog.label = modelData.label
                                        removeRecentDialog.open()
                                    } else {
                                        backend.openRecentProject(modelData.path)
                                    }
                                }
                            }
                            onObjectAdded: function(index, object) { projectMenu.insertItem(15 + index, object) }
                            onObjectRemoved: function(index, object) { projectMenu.removeItem(object) }
                        }
                        MenuItem {
                            text: "无最近工程"
                            enabled: false
                            height: backend.recentProjects.length === 0 ? implicitHeight : 0
                            visible: backend.recentProjects.length === 0
                        }
                        MenuSeparator {}
                        MenuItem {
                            text: "时间线通栏"
                            checkable: true
                            checked: !root.tallMediaPool
                            onTriggered: { root.tallMediaPool = false; backend.setLayoutValue("tallMediaPool", false) }
                        }
                        MenuItem {
                            text: "媒体池贯穿到底"
                            checkable: true
                            checked: root.tallMediaPool
                            onTriggered: { root.tallMediaPool = true; backend.setLayoutValue("tallMediaPool", true) }
                        }
                    }
                }
                MdAgentActivity {
                    onReviewRequested: reviewDialog.open()
                    Layout.preferredWidth: Math.min(560, Math.max(280, parent.width * 0.42))
                    Layout.preferredHeight: 34
                    Layout.alignment: Qt.AlignVCenter
                }
                Item {
                    Layout.fillWidth: true
                    Layout.preferredWidth: 0
                    Layout.preferredHeight: 22
                    Text {
                        objectName: "workspaceStatus"
                        anchors.fill: parent
                        text: workspaceFlow.summary || backend.syncProgress || backend.statusText
                        textFormat: Text.PlainText
                        color: backend.displaySkin.textMuted
                        font.pixelSize: 12
                        horizontalAlignment: Text.AlignRight
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                        maximumLineCount: 1
                        wrapMode: Text.NoWrap
                        clip: true
                    }
                }
                MdButton { objectName: "projectLibraryButton"; text: "项目管理"; visible: root.width >= 1100; flat: true; pixelSize: 12; onClicked: projectLibrary.open() }
                MdIconButton { objectName: "headerAgent"; kind: "copyAgent"; tooltipText: "复制给智能体"; onClicked: backend.copyAgentHandoff() }
                MdIconButton {
                    objectName: "headerSave"
                    actionId: "project.saveCanvas"
                    kind: "saveProject"
                    tooltipText: "保存"
                    enabled: backend.canSaveCanvas && !backend.canvasBusy
                    onClicked: backend.saveCanvas()
                }
                MdIconButton {
                    objectName: "headerExport"
                    kind: "exportProject"
                    tooltipText: "导出工程"
                    onClicked: exportMenu.popup()
                    MdMenu {
                        id: exportMenu
                        objectName: "headerExportMenu"
                        MenuItem { text: "导出成片与队列"; onTriggered: renderDialog.open() }
                        MenuItem { text: "导出时间线…"; onTriggered: exchangeDialog.open() }
                        MenuItem { text: "导出交换 JSON"; onTriggered: backend.exportProjectPrompt() }
                    }
                }
            }

            Row {
                id: windowControls
                objectName: "windowControls"
                anchors.right: parent.right
                anchors.rightMargin: 8
                anchors.verticalCenter: parent.verticalCenter
                spacing: 0
                z: 2000
                Repeater {
                    model: [
                        { id: "winMin", icon: "winMin", tip: "最小化", danger: false, kind: "min" },
                        { id: "winMax", icon: root.isMaximized ? "winRestore" : "winMax", tip: root.isMaximized ? "还原" : "最大化", danger: false, kind: "max" },
                        { id: "winClose", icon: "winClose", tip: "关闭", danger: true, kind: "close" }
                    ]
                    delegate: Rectangle {
                        id: windowButton
                        required property var modelData
                        objectName: modelData.id
                        width: height
                        height: 32
                        radius: 4
                        color: closeHover.hovered && modelData.danger ? backend.displaySkin.bgLocked : (btnHover.hovered ? backend.displaySkin.buttonHover : "transparent")
                        MdChromeIcon {
                            objectName: "windowGlyph"
                            anchors.centerIn: parent
                            width: 12
                            height: 12
                            kind: modelData.icon
                            ink: closeHover.hovered && modelData.danger ? backend.displaySkin.danger : backend.displaySkin.textMuted
                        }
                        HoverHandler { id: btnHover }
                        HoverHandler { id: closeHover; enabled: modelData.danger }
                        MouseArea {
                            id: windowPress
                            anchors.fill: parent
                            acceptedButtons: Qt.LeftButton
                            hoverEnabled: false
                            z: 1
                            onClicked: {
                                if (modelData.kind === "min") backend.minimizeMainWindow()
                                else if (modelData.kind === "max") root.toggleMaximized()
                                else root.close()
                            }
                        }
                        MdToolTip {
                            anchorItem: windowButton
                            interested: btnHover.hovered || closeHover.hovered
                            pressed: windowPress.pressed
                            text: windowButton.modelData.tip
                        }
                    }
                }
            }
        }

        Item {
            id: workArea
            readonly property int actionBarHeight: 40
            Layout.fillWidth: true
            Layout.fillHeight: true

            MdSplit {
                anchors.fill: parent
                visible: root.tallMediaPool
                emphasized: true
                defaultRatio: 0.21
                minRatio: 0.12
                maxRatio: 0.45
                minFirst: 150
                minSecond: 500
                ratio: root.tallBinRatio
                onResizeFinished: {
                    root.tallBinRatio = ratio
                    backend.setLayoutValue("tallBinRatio", ratio)
                }
                leftItem: Item { id: tallBinSlot; anchors.fill: parent }
                rightItem: Item { id: tallEditorSlot; anchors.fill: parent }
            }

            MdSplit {
                id: previewTimelineSplit
                objectName: "previewTimelineSplit"
                parent: root.tallMediaPool ? tallEditorSlot : workArea
                anchors.fill: parent
                vertical: true
                emphasized: true
                defaultRatio: 0.5556
                minRatio: 0.28
                maxRatio: 0.82
                minFirst: 240
                minSecond: 165
                ratio: root.activeTimelineRatio
                Connections {
                    target: root
                    function onTallMediaPoolChanged() { previewTimelineSplit.ratio = root.activeTimelineRatio }
                }
                onResizeFinished: {
                    if (root.tallMediaPool) {
                        root.tallTimelineRatio = ratio
                        backend.setLayoutValue("tallTimelineRatio", ratio)
                    } else {
                        root.previewTimelineRatio = ratio
                        backend.setLayoutValue("previewTimelineRatio", ratio)
                    }
                }
                topItem: Item {
                    id: monitorTop
                    anchors.fill: parent
                    MdSplit {
                        id: binSplit
                        objectName: "binSplit"
                        anchors.fill: parent
                        visible: !root.tallMediaPool
                        emphasized: true
                        defaultRatio: 0.21
                        minRatio: 0.12
                        maxRatio: 0.45
                        minFirst: 150
                        minSecond: 500
                        ratio: root.binRatio
                        onResizeFinished: {
                            root.binRatio = ratio
                            backend.setLayoutValue("binRatio", ratio)
                        }
                        leftItem: Item { id: standardBinSlot; anchors.fill: parent }
                        rightItem: Item { id: monitorStandard; anchors.fill: parent }
                    }
                }
                bottomItem: MdTimeline { id: timelineSurface; presentation: workspaceFlow; onEditCaption: i => subtitles.editCue(i); anchors.fill: parent }
            }

            MdBin {
                id: assetBin
                presentation: workspaceFlow
                actionBarHeight: workArea.actionBarHeight
                onOpenEpisodeContext: root.episodeContextOpen = !root.episodeContextOpen
                parent: root.tallMediaPool ? tallBinSlot : standardBinSlot
                anchors.fill: parent
                onAssetDragMoved: (position, alias, duration, info) => timelineSurface.queueAssetDrag(position, alias, duration,info)
                onAssetDragFinished: (position, assetId, alias, duration,info) => timelineSurface.finishAssetDrag(position, assetId, alias, duration,info)
                onAssetDragCanceled: timelineSurface.cancelAssetDrag()
            }
            MdWorkspaceFlow {
                id: workspaceFlow
                objectName: "workspaceFlow"
                anchors.fill: parent
                z: 35
                bin: assetBin
                timeline: timelineSurface
                sourceScreen: sourceView.screenItem
                progressScreen: programView.screenItem
            }
            ShotReview {
                id: shotReviewDrawer
                visible: root.shotReviewOpen && !busy
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: Math.min(Math.max(320, workArea.width * 0.30), workArea.width - 24)
                z: 41
                onCloseRequested: root.shotReviewOpen = false
            }
            MdEpisodeContext {
                id: episodeContextDrawer
                visible: root.episodeContextOpen
                anchors.top: parent.top
                anchors.bottom: parent.bottom
                anchors.right: parent.right
                width: Math.min(Math.max(320, workArea.width * 0.30), workArea.width - 24)
                z: 40
                onCloseRequested: root.episodeContextOpen = false
            }
            Rectangle {
                parent: root.tallMediaPool ? monitorTop : monitorStandard
                anchors.fill: parent
                color: backend.displaySkin.bgScreens
                MdSplit {
                    id: monitorSplit
                    objectName: "monitorSplit"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.bottom: actionBar.top
                    // The window frame is painted above both monitor layouts.
                    anchors.rightMargin: workspaceFrame.border.width
                    defaultRatio: 0.5
                    minRatio: 0.22
                    maxRatio: 0.78
                    minFirst: 250
                    minSecond: 235
                    ratio: root.splitRatio
                    onRatioChanged: {
                        root.splitRatio = ratio
                        backend.setLayoutValue("splitRatio", ratio)
                    }
                    leftItem: MdMonitor {
                        id: sourceView
                        objectName: "sourceMonitor"
                        anchors.fill: parent
                        title: "原素材监视器"
                        playhead: backend.sourcePlayhead
                        frameRate: backend.sourceFps
                        program: false
                        onActivated: backend.activateMonitor("source")
                        onSourceDragging: (p,info) => timelineSurface.queueAssetDrag(p,info.label,info.duration,info)
                        onSourceReleased: (p,info) => timelineSurface.finishAssetDrag(p,info.id,info.label,info.duration,info)
                        onSourceCanceled: timelineSurface.cancelAssetDrag()
                    }
                    rightItem: MdMonitor {
                        id: programView
                        objectName: "programMonitor"
                        timelineEnd: timelineSurface.lastFrame - 1
                        frameRate: timelineSurface.frameRate
                        anchors.fill: parent
                        title: "时间线监视器"
                        playhead: backend.playhead
                        program: true
                        onActivated: backend.activateMonitor("program")
                    }
                }
                Rectangle {
                    id: actionBar
                    objectName: "actionBar"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: workArea.actionBarHeight
                    color: backend.displaySkin.bgScreens
                    Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 14
                        spacing: 6
                        Rectangle { width: 6; height: 6; radius: 3; color: backend.displaySkin.dot; Layout.alignment: Qt.AlignVCenter }
                        Text {
                            text: {
                                void backend.labelRevision
                                return backend.selectedAssetId ? backend.assetDisplayName(backend.selectedAssetId) : "未选素材"
                            }
                            Layout.maximumWidth: Math.max(38, actionBar.width / 4)
                            elide: Text.ElideRight
                            color: backend.displaySkin.text
                            font.pixelSize: 12
                        }
                        MdButton {
                            flat: true
                            text: "ⓘ"
                            tooltipText: "查看所选版本的素材信息"
                            onClicked: assetInfoDialog.open()
                        }
                        MdButton {
                            objectName: "analyzeShots"
                            flat: true
                            text: "分析镜头"
                            pixelSize: 12
                            enabled: !!backend.selectedAssetId && backend.selectedMediaKind === "video" &&
                                     !shotReviewDrawer.busy && !backend.canvasBusy && !backend.importing
                            onClicked: {
                                root.shotReviewOpen = true
                                shotReviewDrawer.startForAsset(backend.selectedAssetId)
                            }
                        }
                        Text {
                            text: "选区 " + root.tc(backend.markIn).slice(3) + " – " + root.tc(backend.markOut-1).slice(3)
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 12
                        }
                        Item { Layout.fillWidth: true }
                        MdButton {
                            objectName: "mdButton"
                            actionId: "edit.insert"
                            text: "＋ 加入主轨"
                            pixelSize: 12
                            onClicked: backend.invokeAction("edit.insert")
                        }
                        MdButton {
                            objectName: "mdButton"
                            actionId: "edit.replace"
                            text: "替换所选镜头"
                            pixelSize: 12
                            onClicked: backend.invokeAction("edit.replace")
                        }
                    }
                }
            }
        }

        Rectangle {
            id: footerBar
            objectName: "footerBar"
            Layout.fillWidth: true
            Layout.preferredHeight: 32
            color: backend.displaySkin.bgRaised
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 17
                anchors.rightMargin: 10
                spacing: 22
                Row {
                    spacing: 6
                    Layout.alignment: Qt.AlignVCenter
                    Rectangle { width: 6; height: 6; radius: 3; color: backend.displaySkin.dot; anchors.verticalCenter: parent.verticalCenter }
                    Text { text: backend.statusText || "就绪"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
                }
                Text { text: backend.formatSummary; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
                Item { Layout.fillWidth: true }
                MdButton {
                    id: footerKeys
                    objectName: "footerKeys"
                    flat: true
                    text: "⌨ 快捷键"
                    pixelSize: 12
                    font.pixelSize: 12
                    onClicked: keysDialog.open()
                }
            }
        }
    }

    MdDialog {
        id: keysDialog
        objectName: "keysDialog"
        heading: "快捷键"
        anchors.centerIn: parent
        width: Math.min(420, root.width * 0.95)
        Column {
            width: keysDialog.availableWidth
            spacing: 8
            Repeater {
                model: [
                    "滚轮　横向缩放时间线",
                    "Shift＋滚轮　调整指针下的单条轨道高度",
                    "拖动面板分界线调整布局，双击恢复默认。",
                    "空格　播放或暂停（最近激活的监视器）",
                    "← / →　逐帧　　J / K / L　倒放 / 停 / 正放（连按 1×/2×/4×）",
                    "I / O　标记原素材入点和出点",
                    "Ctrl+Shift+[ / ]　向前 / 向后波纹剪辑",
                    "Ctrl+B　在播放头分割　　S　同一分割动作",
                    "Backspace　普通删除　　Shift+Backspace　波纹删除",
                    "E 插入　 D 覆盖　 R 换条",
                    "Ctrl + Z / Ctrl + Shift + Z　撤销 / 重做",
                    "双击媒体池节点可编辑文件别名。拖动片段两端可修剪。"
                ]
                Text { text: modelData; color: backend.displaySkin.textMuted; font.pixelSize: 14; wrapMode: Text.Wrap; width: keysDialog.availableWidth }
            }
        }
    }

    // Keep the event loop alive for the save watcher. Never destroy the window
    // before the user has decided, or while a failed save may need recovery.
    property string closePhase: ""
    property int previousVisibility: Window.Windowed
    function hideForClose(phase) {
        if (visible) previousVisibility = visibility
        closePhase = phase
        hide()
    }
    function restoreAfterClose() {
        if (!closePhase) return
        closePhase = ""
        visibility = previousVisibility
        requestActivate()
    }
    function finishClose() {
        if (closePhase === "quit") return
        if (backend.exporting) {
            hideForClose("exporting")
            backend.pause()
            return
        }
        hideForClose("quit")
        Qt.callLater(function() { Qt.exit(0) })
    }
    function checkClose() {
        timelineSurface.flushPendingEdit()
        if (backend.canvasBusy) {
            hideForClose("waiting")
            backend.pause()
        } else if (backend.requestCanvasClose()) {
            finishClose()
        } else {
            restoreAfterClose()
        }
    }
    onClosing: function(event) {
        event.accepted = false
        if (!closePhase && !canvasDialog.visible) checkClose()
    }

    Connections {
        target: backend
        function onConfirmFirstSync(name) {
            syncDialog.canvasName = name
            syncDialog.open()
        }
        function onConfirmCanvasChange(name, purpose) {
            root.restoreAfterClose()
            canvasDialog.projectToSave = name
            canvasDialog.purpose = purpose || "switch"
            canvasDialog.open()
        }
        function onCloseSaveStarted() {
            root.hideForClose("saving")
            backend.pause()
        }
        function onExportChanged() {
            if (root.closePhase === "exporting" && !backend.exporting) root.finishClose()
        }
        function onCanvasCloseApproved() { root.finishClose() }
        function onCanvasWorkflowChanged() {
            if (!root.closePhase || backend.canvasBusy) return
            // Completion handlers publish idle before success, failure or a new job.
            Qt.callLater(function() {
                if (backend.canvasBusy) return
                if (root.closePhase === "waiting") root.checkClose()
                else if (root.closePhase === "saving") root.restoreAfterClose()
            })
        }
    }

    MdDialog {
        id:rateDialog
        objectName:"rateDialog"
        heading:"更改帧率并另存"
        anchors.centerIn:parent
        width:Math.min(root.width-32,610)
        property var report:({})
        property int choice:0
        function choose(index) {
            choice=index
            const fps=projectFormat.rates[index]
            report=backend.previewRate(fps[0],fps[1])
        }
        onAboutToShow:choose(4)
        contentItem:ColumnLayout {
            RowLayout {
                Repeater {
                    model:projectFormat.rates
                    MdButton {
                        required property int index
                        required property var modelData
                        text:String(Math.round(1000*modelData[0]/modelData[1])/1000)
                        primary:rateDialog.choice===index
                        onClicked:rateDialog.choose(index)
                    }
                }
            }
            Text {
                Layout.fillWidth:true
                text:rateDialog.report.error || rateDialog.report.summary || ""
                wrapMode:Text.Wrap
                color:backend.displaySkin.text
            }
            ListView {
                Layout.fillWidth:true
                Layout.preferredHeight:Math.min(220,count*26)
                clip:true
                model:rateDialog.report.changes || []
                ScrollBar.vertical:ScrollBar {}
                delegate:Text {
                    required property string modelData
                    height:26
                    text:modelData
                    textFormat:Text.PlainText
                    color:backend.displaySkin.text
                }
            }
            RowLayout {
                Layout.alignment:Qt.AlignRight
                MdButton {text:"取消";onClicked:rateDialog.close()}
                MdButton {
                    text:"另存副本"
                    enabled:rateDialog.report.revision===backend.revision && !backend.canvasBusy
                    onClicked:{
                        const fps=projectFormat.rates[rateDialog.choice]
                        if (backend.copyRate(fps[0],fps[1],rateDialog.report.revision)) rateDialog.close()
                    }
                }
            }
        }
    }
    MdDialog {
        id: projectFormat
        objectName: "projectFormatDialog"
        heading: "新建工程"
        width: Math.min(root.width-32,480)
        anchors.centerIn: parent
        property int format: 0
        property int rate: 2
        readonly property var formats: [[1920,1080],[1080,1920],[1080,1080],[1280,720],[3840,2160]]
        readonly property var rates: [[24000,1001],[24,1],[25,1],[30000,1001],[30,1],[50,1],[60,1]]
        onAboutToShow: { format=0; rate=2 }
        onOpened: createButton.forceActiveFocus()
        ColumnLayout {
            width: projectFormat.availableWidth
            spacing: 12
            Text { text: "画面尺寸"; color: backend.displaySkin.text }
            GridLayout {
                columns: 3
                Repeater {
                    model: projectFormat.formats
                    MdButton {
                        required property var modelData
                        required property int index
                        Layout.fillWidth: true
                        text: modelData[0]+" × "+modelData[1]
                        primary: index===projectFormat.format
                        onClicked: projectFormat.format=index
                    }
                }
            }
            Text { text: "帧率（默认 25 fps，常用 25 / 30）"; color: backend.displaySkin.text }
            GridLayout {
                columns: 4
                Repeater {
                    model: ["23.976","24","25","29.97","30","50","60"]
                    MdButton {
                        required property string modelData
                        required property int index
                        Layout.fillWidth: true
                        text: modelData
                        primary: index===projectFormat.rate
                        onClicked: projectFormat.rate=index
                    }
                }
            }
            RowLayout {
                Layout.fillWidth: true
                MdButton {
                    text: "跟随视频"
                    onClicked: { projectFormat.close(); backend.createFromVideo() }
                }
                Item { Layout.fillWidth: true }
                MdButton { text: "取消"; onClicked: projectFormat.close() }
                MdButton {
                    id: createButton
                    primary: true
                    text: "确定"
                    onClicked: {
                        const size=projectFormat.formats[projectFormat.format]
                        const fps=projectFormat.rates[projectFormat.rate]
                        projectFormat.close()
                        backend.createWithFormat(size[0],size[1],fps[0],fps[1])
                    }
                }
            }
        }
    }

    MdDialog {
        id: canvasDialog
        objectName: "canvasLeaveDialog"
        heading: "保存剪辑进度"
        anchors.centerIn: parent
        width: Math.min(480, root.width * 0.95)
        property string projectToSave
        property string purpose: "switch"
        property string choice: "cancel"
        readonly property string leaveVerb: purpose === "close" ? "关闭" : (purpose === "sync" ? "同步" : "切换")
        onAboutToShow: choice = "cancel"
        onOpened: saveProgress.forceActiveFocus()
        onClosed: backend.resolveCanvasChange(choice)

        ColumnLayout {
            width: canvasDialog.availableWidth
            spacing: 16
            Text {
                Layout.fillWidth: true
                text: "要保存「" + canvasDialog.projectToSave + "」的剪辑进度吗？"
                color: backend.displaySkin.text
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton { text: "取消"; onClicked: canvasDialog.close() }
                MdButton {
                    text: "放弃并" + canvasDialog.leaveVerb
                    onClicked: { canvasDialog.choice = "discard"; canvasDialog.close() }
                }
                MdButton {
                    id: saveProgress
                    primary: true
                    text: "保存并" + canvasDialog.leaveVerb
                    onClicked: { canvasDialog.choice = "save"; canvasDialog.close() }
                }
            }
        }
    }

    MdDialog {
        id: removeRecentDialog
        heading: "最近工程不可用"
        anchors.centerIn: parent
        width: Math.min(480, root.width * 0.95)
        property string path
        property string label
        ColumnLayout {
            width: removeRecentDialog.availableWidth
            spacing: 16
            Text {
                Layout.fillWidth: true
                text: "「" + removeRecentDialog.label + "」当前无法打开。可从最近列表移除该条（不删除磁盘文件）。"
                color: backend.displaySkin.text
                wrapMode: Text.Wrap
            }
            RowLayout {
                Layout.alignment: Qt.AlignRight
                MdButton { text: "取消"; onClicked: removeRecentDialog.close() }
                MdButton {
                    primary: true
                    text: "从最近移除"
                    onClicked: {
                        backend.removeRecentProject(removeRecentDialog.path)
                        removeRecentDialog.close()
                    }
                }
            }
        }
    }

    MdDialog {
        id: assetInfoDialog
        objectName: "assetInfoDialog"
        heading: "素材信息"
        anchors.centerIn: parent
        width: Math.min(420, root.width * 0.95)
        Text {
            width: assetInfoDialog.availableWidth
            text: backend.selectedAssetId ? ("别名　" + (backend.assetAlias(backend.selectedAssetId) || "—") + "\n版本　" + backend.selectedAssetId) : "未选择素材"
            color: backend.displaySkin.textMuted
            font.pixelSize: 14
            wrapMode: Text.Wrap
        }
    }


    MdCurveWindow {
        id: curveWindow
    }
    Connections {
        target: backend
        function onCurveWindowRequested(tab) { curveWindow.openOnTab(tab) }
    }

    // Frameless resize edges (hidden when maximized), following a custom title-bar window.
    Item {
        id: resizeBorders
        objectName: "resizeBorders"
        anchors.fill: parent
        visible: !root.isMaximized
        z: 1000
        enabled: visible
        property int grip: 6
        function edgeMove(edges) { root.startSystemResize(edges) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeFDiagCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge | Qt.TopEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.rightMargin: 150; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeBDiagCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge | Qt.TopEdge) }
        MouseArea { anchors.left: parent.left; anchors.bottom: parent.bottom; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeBDiagCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge | Qt.BottomEdge) }
        MouseArea { anchors.right: parent.right; anchors.bottom: parent.bottom; width: parent.grip; height: parent.grip; cursorShape: Qt.SizeFDiagCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge | Qt.BottomEdge) }
        MouseArea { anchors.left: parent.left; anchors.top: parent.top; anchors.topMargin: parent.grip; anchors.bottom: parent.bottom; anchors.bottomMargin: parent.grip; width: parent.grip; cursorShape: Qt.SizeHorCursor; onPressed: resizeBorders.edgeMove(Qt.LeftEdge) }
        MouseArea { anchors.right: parent.right; anchors.top: parent.top; anchors.topMargin: 60; anchors.bottom: parent.bottom; anchors.bottomMargin: parent.grip; width: parent.grip; cursorShape: Qt.SizeHorCursor; onPressed: resizeBorders.edgeMove(Qt.RightEdge) }
        MouseArea { anchors.top: parent.top; anchors.left: parent.left; anchors.leftMargin: parent.grip; anchors.right: parent.right; anchors.rightMargin: 150; height: parent.grip; cursorShape: Qt.SizeVerCursor; onPressed: resizeBorders.edgeMove(Qt.TopEdge) }
        MouseArea { anchors.bottom: parent.bottom; anchors.left: parent.left; anchors.leftMargin: parent.grip; anchors.right: parent.right; anchors.rightMargin: parent.grip; height: parent.grip; cursorShape: Qt.SizeVerCursor; onPressed: resizeBorders.edgeMove(Qt.BottomEdge) }
    }
}
