import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

Rectangle {
    id: panel
    property string analysisRef: ""
    property int currentRevision: 1
    property var shotsModel: []
    property string statusText: "选择素材并点击“分析镜头”开始拆镜"
    property bool busy: false
    signal closeRequested()

    color: backend.skinToken("bgElevated")
    border.width: 1
    border.color: backend.skinToken("border")

    function startForAsset(assetVersionId) {
        if (!assetVersionId || assetVersionId.length === 0) return;
        busy = true;
        statusText = "正在分析镜头...";
        var req = JSON.stringify({
            requestId: "ui-sa-" + Date.now(),
            items: [{ itemId: "S1", assetVersionId: assetVersionId, includeAudio: true }]
        });
        var raw = backend.startShotAnalysisJson(req);
        busy = false;
        try {
            var res = JSON.parse(raw);
            if (res.ok) {
                analysisRef = res.analysisRef || "";
                currentRevision = res.revision || 1;
                statusText = "分析完成：" + analysisRef + " (v" + currentRevision + ")";
                refreshShots();
            } else {
                statusText = "分析失败：" + (res.message || res.code || "unknown");
            }
        } catch (e) {
            statusText = "解析响应失败";
        }
    }

    function refreshShots() {
        if (!analysisRef) return;
        var raw = backend.readShotAnalysisJson(analysisRef, currentRevision, "shots", "", 200);
        try {
            var res = JSON.parse(raw);
            if (res.ok) {
                shotsModel = res.shots || [];
                statusText = "共 " + shotsModel.length + " 个镜头 · 修订 v" + currentRevision;
            } else {
                statusText = "读取失败：" + (res.message || res.code || "");
            }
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
        } catch (e) {}
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 10
        spacing: 8

        RowLayout {
            Layout.fillWidth: true
            Text {
                text: "镜头拆解与镜帧"
                color: backend.skinToken("textPrimary")
                font.pixelSize: 14
                font.bold: true
                Layout.fillWidth: true
            }
            Button {
                text: "刷新"
                enabled: !panel.busy && panel.analysisRef.length > 0
                onClicked: panel.refreshShots()
            }
            Button {
                text: "关闭"
                onClicked: panel.closeRequested()
            }
        }

        Text {
            Layout.fillWidth: true
            text: panel.statusText
            color: backend.skinToken("textSecondary")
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
                width: ListView.view.width
                height: 68
                radius: 4
                color: backend.skinToken("bgSurface")
                border.width: 1
                border.color: backend.skinToken("border")

                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 8
                    spacing: 8

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Text {
                            text: (modelData.shotId || "") + " · 帧 " + (modelData.inFrame || 0) + "–" + (modelData.outFrame || 0)
                            color: backend.skinToken("textPrimary")
                            font.pixelSize: 12
                            font.bold: true
                        }
                        Text {
                            text: "PTS: " + (modelData.inPts || "0") + "–" + (modelData.outPts || "0") + " · " + (modelData.review || "pending")
                            color: backend.skinToken("textSecondary")
                            font.pixelSize: 11
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }

                    Button {
                        text: modelData.review === "approved" ? "已确认" : "确认"
                        enabled: modelData.review !== "approved"
                        onClicked: panel.approveShot(modelData.shotId)
                    }
                }
            }
        }
    }
}
