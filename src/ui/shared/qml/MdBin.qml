import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Rectangle {
    id: root
    required property int actionBarHeight
    required property var presentation
    readonly property var activeList: viewMode === "card" ? cardView : listView
    NumberAnimation {
        id: followScroll
        target: root.activeList
        property: "contentY"
        duration: 100
        easing.type: Easing.OutCubic
    }
    function followImport(item) {
        const target = Math.floor(item.binIndex / 60)
        const moved = target !== page
        if (moved) refreshHits(target)
        const position = hits.findIndex(h => h.assetVersionId === item.id)
        if (position < 0) return
        const view = activeList
        followScroll.stop()
        view.forceLayout()
        const oldY = view.contentY
        view.positionViewAtIndex(position, ListView.Contain)
        const newY = view.contentY
        if (!moved && Math.abs(newY-oldY) > 1 && Math.abs(newY-oldY) < view.height) {
            followScroll.from = oldY
            followScroll.to = newY
            followScroll.start()
        }
    }
    function targetRect(item, layer) {
        const view = activeList
        const index = hits.findIndex(h => h.assetVersionId === item.id)
        const cell = index < 0 ? null : view.itemAtIndex(index)
        if (!cell || cell.y + cell.height < view.contentY || cell.y > view.contentY + view.height)
            return Qt.rect(0, 0, 0, 0)
        const target = cell.picture
        return target.mapToItem(layer, 0, 0, target.width, target.height)
    }
    readonly property bool draggingAsset: ghost.shown
    objectName: "mediaBin"
    color: backend.displaySkin.bgRaised
    border.color: (backend.agentRunActive && backend.agentFollowLive) ? backend.displaySkin.accentFill : backend.displaySkin.border
    border.width: (backend.agentRunActive && backend.agentFollowLive) ? 2 : 0
    property string scope: "current"
    property string viewMode: "list"
    property var hits: []
    property string mediaFilter: ""
    signal assetDragMoved(point scenePosition, string alias, int duration, var info)
    signal assetDragFinished(point scenePosition, string assetId, string alias, int duration, var info)
    signal assetDragCanceled()
    signal openEpisodeContext()

    property int page: 0
    property bool hasNext: false
    property var selected: []
    property var filters: ({})
    readonly property bool showBatch: presentation.inPool
    onShowBatchChanged: {
        if (!showBatch && (scope !== "current" || mediaFilter || query.text || Object.keys(filters).length))
            refreshHits()
    }
    function refreshHits(target = 0) {
        const opts = showBatch ? {} : Object.assign({}, filters, {kind: mediaFilter})
        const rows = JSON.parse(backend.binJson(showBatch ? "current" : scope, showBatch ? "" : query.text, 61, target*60, JSON.stringify(opts)))
        if (!rows.length && target > 0) { refreshHits(target-1); return }
        page = target
        hasNext = rows.length > 60
        hits = rows.slice(0,60)
        selected = selected.filter(id => hits.some(item => item.assetVersionId === id))
    }
    function choose(id, modifiers) {
        let ids = selected.slice()
        if ((modifiers & Qt.ShiftModifier) && ids.length) {
            let a = hits.findIndex(r => r.assetVersionId === ids[0])
            let b = hits.findIndex(r => r.assetVersionId === id)
            ids = hits.slice(Math.min(a,b),Math.max(a,b)+1).map(r => r.assetVersionId)
        } else if (modifiers & Qt.ControlModifier) {
            ids = ids.includes(id) ? ids.filter(k => k !== id) : ids.concat([id])
        } else ids = [id]
        selected = ids
        if (!ids.length) return
        const preview = !(modifiers & (Qt.ShiftModifier | Qt.ControlModifier))
        if (preview) {
            root.forceActiveFocus()
            backend.activateMonitor("source")
        }
        backend.selectAsset(ids.includes(id) ? id : ids[0])
        if (preview && (backend.selectedMediaKind === "video" || backend.selectedMediaKind === "audio"))
            backend.invokeAction("play.toggle")
    }
    function act(action, value = "") {
        if (backend.editBin(selected, action, value)) manage.close()
    }
    Timer { id: searchDelay; interval: 160; onTriggered: root.refreshHits() }
    component BinField: TextField {
        Layout.fillWidth: true
        color: backend.displaySkin.text
        placeholderTextColor: backend.displaySkin.textMuted
        background: Rectangle { radius: 4; color: backend.displaySkin.bgSunken; border.color: backend.displaySkin.border }
    }
    MdDialog {
        id: manage
        parent: Overlay.overlay
        anchors.centerIn: parent
        heading: "素材管理 · 已选 " + root.selected.length
        onOpened: apply.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 8
            RowLayout {
                MdButton { id: fav; text: "仅收藏"; checkable: true; flat: !checked }
                MdButton { id: used; text: "已用"; checkable: true; flat: !checked }
                MdButton { id: offline; text: "离线"; checkable: true; flat: !checked }
                MdButton { id: removed; text: "已移出"; checkable: true; flat: !checked }
            }
            RowLayout {
                BinField { id: folder; placeholderText: "分组" }
                BinField { id: tag; placeholderText: "标签" }
                BinField { id: shot; placeholderText: "镜号"; validator: IntValidator { bottom: 0 } }
            }
            RowLayout {
                BinField { id: minSec; placeholderText: "最短秒数"; validator: DoubleValidator { bottom: 0 } }
                BinField { id: maxSec; placeholderText: "最长秒数"; validator: DoubleValidator { bottom: 0 } }
                MdButton {
                    id: apply
                    text: "应用筛选"
                    onClicked: {
                        root.filters = { favorite:fav.checked, used:used.checked, offline:offline.checked, removed:removed.checked,
                            folder:folder.text.trim(), shot:shot.text, tag:tag.text.trim(), min:minSec.text, max:maxSec.text }
                        root.refreshHits()
                        manage.close()
                    }
                }
            }
            RowLayout {
                visible: root.selected.length > 0
                BinField { id: batchName; placeholderText: "别名或分组名称" }
                MdButton { text: "改别名"; enabled: batchName.text.trim().length>0; onClicked: root.act("rename",batchName.text) }
                MdButton { text: "设分组"; onClicked: root.act("folder",batchName.text) }
            }
            RowLayout {
                visible: root.selected.length > 0
                MdButton { text: "收藏"; onClicked: root.act("favorite","1") }
                MdButton { text: "取消收藏"; onClicked: root.act("favorite","0") }
                MdButton { text: "定位文件"; enabled: root.selected.length===1; onClicked: root.act("locate") }
                MdButton { text: "查找引用"; onClicked: { backend.editBin(root.selected,"refs",""); manage.close() } }
            }
            RowLayout {
                MdButton {
                    visible: root.selected.length > 0
                    text: root.filters.removed ? "恢复到素材箱" : "移出素材箱"
                    onClicked: { root.act(root.filters.removed?"restore":"remove"); manage.close() }
                }
                Item { Layout.fillWidth: true }
                MdButton {
                    text: "清除筛选"
                    onClicked: {
                        fav.checked = used.checked = offline.checked = removed.checked = false
                        folder.text = tag.text = shot.text = minSec.text = maxSec.text = query.text = ""
                        root.mediaFilter = ""
                        root.filters = {}
                        root.refreshHits()
                        manage.close()
                    }
                }
            }
        }
    }

    component AssetDragArea: MouseArea {
        id: area
        required property Item tile
        property point pressPoint
        property var info
        function abortDrag() {
            info=null
            ghost.shown=false
            root.assetDragCanceled()
        }
        Shortcut {sequence:"Esc";enabled:area.pressed && ghost.shown;onActivated:area.abortDrag()}
        Connections {
            target: area.Window.window
            function onActiveChanged() { if (area.pressed && !area.Window.window.active) area.abortDrag() }
        }
        preventStealing: true
        hoverEnabled: true
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

        onPressed: function(mouse) {
            pressPoint = area.mapToItem(ghost.parent, mouse.x, mouse.y)
            info={projectId:backend.projectId,revision:backend.revision,audio:tile.modelData.mediaKind==="audio",
                  duration:tile.modelData.durationFrames||0}
            ghost.assetId = tile.assetId
            ghost.label = tile.modelData.displayName || tile.modelData.alias || ""
        }
        onPositionChanged: function(mouse) {
            if (!pressed || !info) return
            const point = area.mapToItem(ghost.parent, mouse.x, mouse.y)
            if (!ghost.shown && Math.abs(point.x - pressPoint.x) + Math.abs(point.y - pressPoint.y) < 6)
                return
            ghost.x = point.x
            ghost.y = point.y
            ghost.shown = true
            info.noSnap=!!(mouse.modifiers & Qt.AltModifier)
            root.assetDragMoved(area.mapToItem(null, mouse.x, mouse.y), ghost.label, info.duration,info)
        }
        onReleased: function(mouse) {
            if (!info) return
            if (!ghost.shown) {
                if (containsMouse) root.choose(tile.assetId,mouse.modifiers)
                return
            }
            ghost.shown = false
            info.noSnap=!!(mouse.modifiers & Qt.AltModifier)
            root.assetDragFinished(area.mapToItem(null, mouse.x, mouse.y), ghost.assetId, ghost.label, info.duration,info)
        }
        onCanceled: {
            ghost.shown = false
            root.assetDragCanceled()
        }
    }

    MdDragGhost {
        id: ghost
        objectName: "binDragGhost"
        parent: root.Window.window ? root.Window.window.contentItem : root
        property string assetId
        width: 120
        height: 28
        z: 100

    }

    DropArea {
        id: binDrop
        objectName: "binDrop"
        anchors.fill: parent
        keys: ["text/uri-list"]
        onEntered: function(d) { d.accepted = d.hasUrls }
        onDropped: function(drop) {
            if (drop.hasUrls || (drop.urls && drop.urls.length)) backend.queueImport(drop.urls)
            drop.acceptProposedAction()
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.leftMargin: 16
        anchors.rightMargin: 16
        anchors.topMargin: 8
        anchors.bottomMargin: root.actionBarHeight
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            spacing: 18
            MdButton {
                id: tabCurrent
                objectName: "binTabCurrent"
                flat: true
                text: "当前素材"
                contentItem: Text {
                    text: tabCurrent.text
                    color: root.scope === "current" ? backend.displaySkin.accentInk : backend.displaySkin.textMuted
                    font.pixelSize: 14
                }
                background: Item {
                    Rectangle {
                        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                        height: 2
                        color: root.scope === "current" ? backend.displaySkin.accentInk : "transparent"
                    }
                }
                onClicked: { root.scope = "current"; backend.setLayoutValue("binScope", "current"); root.refreshHits() }
            }
            MdButton {
                id: tabHistory
                objectName: "binTabHistory"
                flat: true
                text: "历史版本"
                contentItem: Text {
                    text: tabHistory.text
                    color: root.scope === "history" ? backend.displaySkin.accentInk : backend.displaySkin.textMuted
                    font.pixelSize: 14
                }
                background: Item {
                    Rectangle {
                        anchors.left: parent.left; anchors.right: parent.right; anchors.bottom: parent.bottom
                        height: 2
                        color: root.scope === "history" ? backend.displaySkin.accentInk : "transparent"
                    }
                }
                onClicked: { root.scope = "history"; backend.setLayoutValue("binScope", "history"); root.refreshHits() }
            }
            Item { Layout.fillWidth: true }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 2
            Repeater {
                model: ["全部", "视频", "音频", "图片"]
                MdButton {
                    required property int index
                    required property string modelData
                    readonly property string kind: ["", "video", "audio", "image"][index]
                    Layout.fillWidth: true
                    text: modelData
                    flat: root.mediaFilter !== kind
                    onClicked: { root.mediaFilter = kind; root.refreshHits() }
                }
            }
        }
        TextField {
            id: query
            objectName: "binSearch"
            Layout.fillWidth: true
            Layout.topMargin: 9
            placeholderText: "搜索别名、关键词、提示词或情绪"
            placeholderTextColor: backend.displaySkin.textMuted
            color: backend.displaySkin.text
            font.pixelSize: 13
            onTextChanged: searchDelay.restart()
            background: Rectangle {
                color: backend.displaySkin.bgSunken
                radius: 5
                border.color: backend.displaySkin.border
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.topMargin: 8
            Layout.bottomMargin: 4
            MdButton { text: "剧本"; implicitWidth: 44; flat: true; onClicked: root.openEpisodeContext() }
            MdButton { text: "管理"; implicitWidth: 44; flat: true; onClicked: manage.open() }
            MdButton { text: "‹"; visible: root.page>0; implicitWidth: 22; onClicked: root.refreshHits(root.page-1) }
            Text { visible: root.page>0 || root.hasNext; text: (root.page+1).toString(); color: backend.displaySkin.textMuted }
            MdButton { text: "›"; visible: root.hasNext; implicitWidth: 22; onClicked: root.refreshHits(root.page+1) }
            Item { Layout.fillWidth: true }
            Text { text: (root.presentation && root.presentation.inPool ? root.presentation.completed : root.hits.length) + " 项"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
            MdButton {
                id: listViewBtn
                objectName: "binViewList"
                flat: true
                text: "☰"
                implicitWidth: 26
                implicitHeight: 22
                tooltipText: "列表视图"
                background: Rectangle { color: root.viewMode !== "card" ? backend.displaySkin.selectedRow : "transparent"; radius: 2 }
                contentItem: Text { text: listViewBtn.text; color: root.viewMode !== "card" ? backend.displaySkin.accentInk : backend.displaySkin.textMuted; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                onClicked: { root.viewMode = "list"; backend.setLayoutValue("binView", "list") }
            }
            MdButton {
                id: cardViewBtn
                objectName: "binViewCards"
                flat: true
                text: "▦"
                implicitWidth: 26
                implicitHeight: 22
                tooltipText: "卡片视图"
                background: Rectangle { color: root.viewMode === "card" ? backend.displaySkin.selectedRow : "transparent"; radius: 2 }
                contentItem: Text { text: cardViewBtn.text; color: root.viewMode === "card" ? backend.displaySkin.accentInk : backend.displaySkin.textMuted; horizontalAlignment: Text.AlignHCenter; verticalAlignment: Text.AlignVCenter }
                onClicked: { root.viewMode = "card"; backend.setLayoutValue("binView", "card") }
            }
        }

        // List view
        ListView {
            id: listView
            cacheBuffer:0
            objectName: "binList"
            visible: root.viewMode !== "card"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.hits
            spacing: 2
            delegate: Rectangle {
                id: row
                readonly property alias picture: thumb
                opacity: root.presentation && root.presentation.waiting("pool", assetId) ? 0 : 1
                enabled: opacity > 0
                required property var modelData
                required property int index
                objectName: "binAsset"
                property string assetId: modelData.assetVersionId || ""
                HoverHandler { id: nameHover }
                property string probedDetails: ""
                readonly property string description: [modelData.versionLabel, probedDetails || modelData.mediaDetails, modelData.mood]
                    .filter(value => !!value).join(" · ")
                MdToolTip { anchorItem: parent; text: (modelData.displayName || "") + "\n" + row.description; interested: nameHover.hovered && !ghost.visible; pressed: false }
                width: ListView.view.width
                height: Math.max(52, details.implicitHeight + 32)
                color: (root.selected.length ? root.selected.includes(row.assetId) : backend.selectedAssetId === row.assetId) ? backend.displaySkin.selectedRow : (index % 2 ? backend.displaySkin.bgTrack : backend.displaySkin.bgSunken)
                Row {
                    anchors.fill: parent
                    anchors.leftMargin: 7
                    anchors.rightMargin: 7
                    anchors.topMargin: 6
                    anchors.bottomMargin: 6
                    spacing: 10
                    Item {
                        width: 68; height: 39
                        anchors.verticalCenter: parent.verticalCenter
                        Rectangle { anchors.fill: parent; radius: 3; color: backend.displaySkin.mediaMatte }
                        Image {
                            objectName: "binThumb"
                            anchors.fill: parent
                            id: thumb
                            readonly property string key: row.assetId
                            source: modelData.thumbUrl || ""
                            readonly property string wanted: listView.visible && row.y+row.height>listView.contentY &&
                                row.y<listView.contentY+listView.height ? key : ""
                            property string requested:""
                            function updateDemand() {
                                if (wanted===requested || !backend) return
                                if (requested) {
                                    backend.requestThumb(requested,false)
                                    backend.requestBinInfo(requested,false)
                                }
                                requested=wanted
                                if (requested) {
                                    backend.requestThumb(requested,true)
                                    backend.requestBinInfo(requested,true)
                                }
                            }
                            Component.onCompleted:updateDemand()
                            onKeyChanged: row.probedDetails = ""
                            Timer { id: listDemand; interval: 0; onTriggered: thumb.updateDemand() }
                            onWantedChanged: listDemand.restart()
                            Component.onDestruction:if (backend && requested) {
                                backend.requestThumb(requested,false)
                                backend.requestBinInfo(requested,false)
                            }
                            Connections {
                                target: backend
                                function onBinInfoReady(id,info) { if (id===thumb.wanted) row.probedDetails=info }
                                function onThumbReady(id,url) { if (id===thumb.key) thumb.source=url }
                            }
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                            visible: status === Image.Ready
                        }
                        Text {
                            anchors.left: parent.left; anchors.bottom: parent.bottom
                            anchors.margins: 2
                            text: (modelData.shotIndex !== undefined && modelData.shotIndex !== null) ? ("#" + modelData.shotIndex) : ""
                            color: "#eff6f8"
                            font.pixelSize: 9
                            style: Text.Outline
                            styleColor: "#000000"
                        }
                    }
                    Column {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 78
                        Text {
                            id: aliasLabel
                            visible: !aliasEdit.visible
                            width: parent.width
                            elide: Text.ElideRight
                            text: modelData.displayName || modelData.alias || ""
                            color: backend.displaySkin.text
                            font.pixelSize: 14
                            font.weight: Font.DemiBold
                        }
                        TextInput {
                            id: aliasEdit
                            objectName: "aliasEdit"
                            visible: false
                            width: parent.width
                            color: backend.displaySkin.text
                            font.pixelSize: 12
                            text: modelData.alias || ""
                            selectByMouse: true
                            onAccepted: {
                                backend.renameAsset(row.assetId, text)
                                visible = false
                            }
                            Keys.onEscapePressed: { text = modelData.alias || ""; visible = false }
                            onFocusChanged: if (!focus) visible = false
                        }
                        Text {
                            id: details
                            objectName: "binMediaDetails"
                            width: parent.width
                            text: row.description.replace(/ · /g, "   ").replace(/ (fps|[Mk]b\/s)/g, "\u00a0$1")
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            wrapMode: Text.WordWrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                    }
                }
                AssetDragArea {
                    anchors.fill: parent
                    tile: row
                    onDoubleClicked: {
                        info = null
                        backend.selectAsset(row.assetId)
                        aliasEdit.text = row.modelData.alias || ""
                        aliasEdit.visible = true
                        aliasEdit.forceActiveFocus()
                        aliasEdit.selectAll()
                    }
                }
            }
        }

        // Card view
        GridView {
            id: cardView
            cacheBuffer:0
            objectName: "binCards"
            visible: root.viewMode === "card"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            readonly property int cardGap: 8
            readonly property int minimumCellWidth: 112
            readonly property int columns: Math.max(1, Math.floor(width / minimumCellWidth))
            readonly property real cardWidth: Math.max(0, cellWidth - cardGap)
            readonly property int thumbnailHeight: Math.round(Math.max(0, cardWidth - 12) * 9 / 16)
            // GridView includes a trailing gap in every cell. Place the last one outside the content inset.
            Layout.rightMargin: -cardGap
            cellWidth: Math.max(1, width / columns)
            cellHeight: thumbnailHeight + 56
            model: root.hits
            delegate: Rectangle {
                id: card
                readonly property alias picture: thumb
                opacity: root.presentation && root.presentation.waiting("pool", assetId) ? 0 : 1
                enabled: opacity > 0
                required property var modelData
                required property int index
                objectName: "binAsset"
                property string assetId: modelData.assetVersionId || ""
                HoverHandler { id: nameHover }
                MdToolTip { anchorItem: parent; text: modelData.displayName || ""; interested: nameHover.hovered && !ghost.visible; pressed: false }
                width: cardView.cardWidth
                height: cardView.cellHeight - cardView.cardGap
                color: (root.selected.length ? root.selected.includes(card.assetId) : backend.selectedAssetId === card.assetId) ? backend.displaySkin.clipVideo : backend.displaySkin.bgTrack
                border.color: backend.displaySkin.border
                radius: 4
                Column {
                    anchors.fill: parent
                    anchors.margins: 6
                    spacing: 4
                    Item {
                        width: parent.width
                        height: cardView.thumbnailHeight
                        Rectangle { anchors.fill: parent; radius: 3; color: backend.displaySkin.mediaMatte }
                        Image {
                            objectName: "binThumb"
                            anchors.fill: parent
                            id: thumb
                            readonly property string key: card.assetId
                            source: modelData.thumbUrl || ""
                            readonly property string wanted: cardView.visible && card.y+card.height>cardView.contentY &&
                                card.y<cardView.contentY+cardView.height ? key : ""
                            property string requested:""
                            function updateDemand() {
                                if (wanted===requested || !backend) return
                                if (requested) backend.requestThumb(requested,false)
                                requested=wanted
                                if (requested) backend.requestThumb(requested,true)
                            }
                            Component.onCompleted:updateDemand()
                            Timer { id: cardDemand; interval: 0; onTriggered: thumb.updateDemand() }
                            onWantedChanged: cardDemand.restart()
                            Component.onDestruction:if (backend && requested) backend.requestThumb(requested,false)
                            Connections {
                                target: backend
                                function onThumbReady(id,url) { if (id===thumb.key) thumb.source=url }
                            }
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                            visible: status === Image.Ready
                        }
                    }
                    Text { width: parent.width; elide: Text.ElideRight; text: modelData.displayName || modelData.alias || ""; color: backend.displaySkin.text; font.pixelSize: 11 }
                    Text { width: parent.width; text: modelData.versionLabel || ""; color: backend.displaySkin.textMuted; font.pixelSize: 10 }
                }
                AssetDragArea {
                    anchors.fill: parent
                    tile: card
                }
            }
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: root.actionBarHeight
        color: backend.displaySkin.bgRaised
        Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 13
            anchors.rightMargin: 13
            spacing: 8
            Item { Layout.fillWidth: true }
            MdButton { objectName: "importDirectory"; text: "目录"; visible: root.width >= 286; pixelSize: 12; implicitHeight: 22; enabled: !backend.importing && !backend.canvasBusy; onClicked: backend.importDirectoryPrompt() }
            MdButton { objectName: "mdButton"; actionId: "media.import"; text: backend.importing ? "取消导入" : "导入"; pixelSize: 12; implicitHeight: 22; onClicked: backend.importing ? backend.cancelImport() : backend.invokeAction("media.import") }
            MdButton { objectName: "mdButton"; actionId: "media.syncCanvas"; text: "同步画布"; pixelSize: 12; implicitHeight: 22; enabled: backend.canvasLinked && !backend.canvasBusy; onClicked: backend.syncCanvas() }
            MdButton { objectName: "arrangeByShotBtn"; actionId: "edit.arrangeByShot"; text: "按分镜铺轨"; pixelSize: 12; implicitHeight: 22; onClicked: backend.arrangeByShot() }
        }
    }

    Component.onCompleted: {
        const s = backend.layoutValue("binScope", "current")
        const v = backend.layoutValue("binView", "list")
        if (s) root.scope = "" + s
        if (v) root.viewMode = ("" + v === "card" || "" + v === "cards") ? "card" : "list"
        refreshHits()
    }
    Connections { target: backend; function onProjectChanged() { root.refreshHits(root.page) } function onSelectionChanged() { } }
}
