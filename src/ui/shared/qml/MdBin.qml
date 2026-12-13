import QtQuick
import QtQuick.Window
import QtQuick.Controls
import QtQuick.Layouts
import MontaDuo

Rectangle {
    id: root
    objectName: "mediaBin"
    color: backend.displaySkin.bgRaised
    border.color: (backend.agentRunActive && backend.agentFollowLive) ? backend.displaySkin.accentFill : backend.displaySkin.border
    border.width: (backend.agentRunActive && backend.agentFollowLive) ? 2 : 0
    property string scope: "current"
    property string viewMode: "list"
    property var hits: []
    property string mediaFilter: ""
    signal assetDragMoved(point scenePosition, string alias, int duration)
    signal assetDragFinished(point scenePosition, string assetId, string alias, int duration)
    signal assetDragCanceled()

    function refreshHits() {
        try { hits = JSON.parse(backend.binJson(root.scope, query.text || "") || "[]").filter(row => !root.mediaFilter || row.mediaKind === root.mediaFilter) } catch (e) { hits = [] }
    }

    component AssetDragArea: MouseArea {
        id: area
        required property Item tile
        property point pressPoint
        preventStealing: true
        hoverEnabled: true
        cursorShape: pressed ? Qt.ClosedHandCursor : Qt.OpenHandCursor

        onPressed: function(mouse) {
            pressPoint = area.mapToItem(ghost.parent, mouse.x, mouse.y)
            ghost.assetId = tile.assetId
            ghost.label = tile.modelData.alias || ""
        }
        onPositionChanged: function(mouse) {
            if (!pressed) return
            const point = area.mapToItem(ghost.parent, mouse.x, mouse.y)
            if (!ghost.shown && Math.abs(point.x - pressPoint.x) + Math.abs(point.y - pressPoint.y) < 6)
                return
            ghost.x = point.x
            ghost.y = point.y
            ghost.shown = true
            root.assetDragMoved(area.mapToItem(null, mouse.x, mouse.y), ghost.label, tile.modelData.durationFrames || 0)
        }
        onReleased: function(mouse) {
            if (!ghost.shown) {
                if (containsMouse) backend.selectAsset(tile.assetId)
                return
            }
            ghost.shown = false
            root.assetDragFinished(area.mapToItem(null, mouse.x, mouse.y), ghost.assetId, ghost.label, tile.modelData.durationFrames || 0)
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
        anchors.bottomMargin: 0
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
            onTextChanged: root.refreshHits()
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
            Text { text: "节点别名"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
            Item { Layout.fillWidth: true }
            Text { text: root.hits.length + " 项"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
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
            objectName: "binList"
            visible: root.viewMode !== "card"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.hits
            spacing: 2
            delegate: Rectangle {
                id: row
                required property var modelData
                required property int index
                objectName: "binAsset"
                property string assetId: modelData.assetVersionId || ""
                width: ListView.view.width
                height: 52
                color: backend.selectedAssetId === row.assetId ? backend.displaySkin.selectedRow : (index % 2 ? backend.displaySkin.bgTrack : backend.displaySkin.bgSunken)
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
                            source: modelData.thumbUrl || (row.assetId ? backend.assetThumbUrl(row.assetId) : "")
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
                            text: modelData.alias || modelData.assetVersionId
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
                        Text { text: (modelData.versionLabel || "") + "  " + (modelData.assetVersionId || "") + (modelData.mood ? (" · " + modelData.mood) : ""); color: backend.displaySkin.textMuted; font.pixelSize: 10; elide: Text.ElideRight; width: parent.width }
                    }
                }
                AssetDragArea {
                    anchors.fill: parent
                    tile: row
                    onDoubleClicked: {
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
                required property var modelData
                required property int index
                objectName: "binAsset"
                property string assetId: modelData.assetVersionId || ""
                width: cardView.cardWidth
                height: cardView.cellHeight - cardView.cardGap
                color: backend.selectedAssetId === card.assetId ? backend.displaySkin.clipVideo : backend.displaySkin.bgTrack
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
                            source: modelData.thumbUrl || (card.assetId ? backend.assetThumbUrl(card.assetId) : "")
                            fillMode: Image.PreserveAspectCrop
                            asynchronous: true
                            cache: true
                            visible: status === Image.Ready
                        }
                    }
                    Text { width: parent.width; elide: Text.ElideRight; text: modelData.alias || modelData.assetVersionId; color: backend.displaySkin.text; font.pixelSize: 11 }
                    Text { width: parent.width; text: modelData.versionLabel || ""; color: backend.displaySkin.textMuted; font.pixelSize: 10 }
                }
                AssetDragArea {
                    anchors.fill: parent
                    tile: card
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 36
            Layout.leftMargin: -16
            Layout.rightMargin: -16
            color: backend.displaySkin.bgRaised
            Rectangle { anchors.left: parent.left; anchors.right: parent.right; anchors.top: parent.top; height: 1; color: backend.displaySkin.border }
            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 13
                anchors.rightMargin: 13
                spacing: 8
                Item { Layout.fillWidth: true }
                MdButton { objectName: "mdButton"; actionId: "media.import"; text: backend.importing ? "取消导入" : "导入"; pixelSize: 12; implicitHeight: 22; onClicked: backend.importing ? backend.cancelImport() : backend.invokeAction("media.import") }
                MdButton { objectName: "mdButton"; actionId: "media.syncCanvas"; text: "同步画布"; pixelSize: 12; implicitHeight: 22; enabled: backend.canvasLinked && !backend.canvasBusy; onClicked: backend.syncCanvas() }
                MdButton { objectName: "arrangeByShotBtn"; actionId: "edit.arrangeByShot"; text: "按分镜铺轨"; pixelSize: 12; implicitHeight: 22; onClicked: backend.arrangeByShot() }
            }
        }
    }

    Component.onCompleted: {
        const s = backend.layoutValue("binScope", "current")
        const v = backend.layoutValue("binView", "list")
        if (s) root.scope = "" + s
        if (v) root.viewMode = ("" + v === "card" || "" + v === "cards") ? "card" : "list"
        refreshHits()
    }
    Connections { target: backend; function onProjectChanged() { root.refreshHits() } function onSelectionChanged() { } }
}
