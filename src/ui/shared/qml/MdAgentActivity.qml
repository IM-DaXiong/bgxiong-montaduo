import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

Rectangle {
    id: root
    signal reviewRequested()
    property bool active: backend.agentRunActive
    property string statusText: backend.agentRunStatus
    property string stepText: backend.agentRunStep
    property bool followLive: backend.agentFollowLive
    visible: active || statusText === "stopped" || statusText === "completed" || statusText === "failed"
    height: visible ? 34 : 0
    color: backend.displaySkin.bgRaised
    border.color: backend.displaySkin.border
    border.width: 1
    radius: 6

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: 10
        anchors.rightMargin: 8
        spacing: 10

        Rectangle {
            width: 8; height: 8; radius: 4
            color: root.active ? backend.displaySkin.accentFill : backend.displaySkin.textMuted
        }
        Text {
            text: root.active ? "智能体正在剪辑" : ("智能体 " + (statusText || ""))
            color: backend.displaySkin.text
            font.pixelSize: 13
            font.bold: true
        }
        Text {
            Layout.fillWidth: true
            text: stepText
            color: backend.displaySkin.textMuted
            font.pixelSize: 12
            elide: Text.ElideRight
        }
        Text { text: "实时反馈"; color: backend.displaySkin.textMuted; font.pixelSize: 12 }
        Switch {
            checked: followLive
            onToggled: backend.setAgentFollowLive(checked)
        }
        MdButton { text: "修改记录"; onClicked: root.reviewRequested() }
        MdButton {
            text: "终止本次剪辑"
            enabled: root.active
            onClicked: backend.stopAgentRun()
        }
    }
}
