import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Rectangle {
    id: panel
    objectName: "shotReviewDrawer"
    property string owner: ""
    property string analysisRef: ""
    property int currentRevision: 1
    property var shotsModel: []
    property string statusText: ""
    property bool busy: false
    signal closeRequested()

    color: backend.displaySkin.bgRaised
    border.width: 1
    border.color: backend.displaySkin.border

    function startForAsset(assetVersionId) {
        if (busy || !assetVersionId || assetVersionId.length === 0) return;
        owner = backend.projectPath;
        analysisRef = "";
        shotsModel = [];
        busy = true;
        statusText = "正在分析镜头...";
        var req = JSON.stringify({
            requestId: "ui-sa-" + Date.now(),
            items: [{ itemId: "S1", assetVersionId: assetVersionId, includeAudio: true }]
        });
        backend.startShotAnalysisAsync(req);
    }

    Connections {
        target: backend
        function onShotAnalysisFinished(result) {
            if (!panel.busy) return
            if (result && panel.owner === backend.projectPath) panel.finishAnalysis(result)
            else panel.closeRequested()
            panel.busy = false
        }
        function onProjectChanged() {
            if (!panel.owner || panel.owner === backend.projectPath) return
            panel.owner = ""
            panel.analysisRef = ""
            panel.shotsModel = []
            panel.closeRequested()
        }
    }

    function finishAnalysis(raw) {
        try {
            var res = JSON.parse(raw);
            if (res.ok && res.shotCount > 0) {
                analysisRef = res.analysisRef || "";
                currentRevision = res.revision || 1;
                refreshShots();
            } else {
                statusText = res.message || "没有可分析的镜头，请检查视频文件是否可读取";
            }
        } catch (e) {
            statusText = "解析响应失败";
        }
    }

    function refreshShots() {
        if (!analysisRef) return;
        try {
            let cursor = "", shots = []
            do {
                const res = JSON.parse(backend.readShotAnalysisJson(analysisRef, currentRevision, "shots", cursor, 200))
                if (!res.ok) {
                    statusText = res.message || "无法读取镜头，请重新分析"
                    return
                }
                shots = shots.concat(res.items)
                cursor = res.nextCursor
            } while (cursor)
            shotsModel = shots
            statusText = "共 " + shots.length + " 个镜头 · 修订 v" + currentRevision
        } catch (e) {
            statusText = "读取解析失败";
        }
    }

    function approveShot(shotId) {
        if (!analysisRef || !shotId) return;
        var req = JSON.stringify({
            analysisRef: analysisRef,
            baseRevision: currentRevision,
            requestId: "ui-rev-" + Date.now(),
            actions: [{ op: "set_label", shotId: shotId, review: "approved" }]
        });
        var raw = backend.reviseShotAnalysisJson(req);
        try {
            var res = JSON.parse(raw);
            if (res.ok) {
                currentRevision = res.revision || (currentRevision + 1);
                refreshShots();
            } else {
                statusText = "修订冲突或失败：" + (res.code || "");
            }
        } catch (e) { statusText = "无法确认镜头，请刷新后重试" }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            Text {
                text: "镜头拆解与镜帧"
                color: backend.displaySkin.text
                font.pixelSize: 14
                font.bold: true
                Layout.fillWidth: true
            }
            MdButton {
                text: "刷新"
                enabled: !panel.busy && panel.analysisRef.length > 0
                onClicked: panel.refreshShots()
            }
            MdButton {
                text: "关闭"
                onClicked: panel.closeRequested()
            }
        }

        Text {
            Layout.fillWidth: true
            text: panel.statusText
            color: backend.displaySkin.textMuted
            font.pixelSize: 12
            wrapMode: Text.Wrap
        }

        ListView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 6
            model: panel.shotsModel
            delegate: Rectangle {
                width: ListView.view ? ListView.view.width : 0
                height: 68
                radius: 4
                color: backend.displaySkin.bg
                border.width: 1
                border.color: backend.displaySkin.border

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 8

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Text {
                            text: (modelData.shotId || "") + " · 帧 " + (modelData.inFrame || 0) + "–" + (modelData.outFrame || 0)
                            color: backend.displaySkin.text
                            font.pixelSize: 12
                            font.bold: true
                        }
                        Text {
                            text: "PTS: " + (modelData.inPts || "0") + "–" + (modelData.outPts || "0") + " · " + (modelData.review || "pending")
                            color: backend.displaySkin.textMuted
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }

                    MdButton {
                        text: modelData.review === "approved" ? "已确认" : "确认"
                        enabled: modelData.review !== "approved"
                        onClicked: panel.approveShot(modelData.shotId)
                    }
                }
            }
        }
    }
}
