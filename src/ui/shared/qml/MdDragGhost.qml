import QtQuick

Rectangle {
    id: root
    property bool shown: false
    property string label
    property bool allowed: true
    visible: opacity > 0
    opacity: shown ? 0.82 : 0
    radius: 4
    border.width: 1
    border.color: allowed ? backend.displaySkin.accentFill : backend.displaySkin.danger
    color: backend.displaySkin.clipVideo
    Behavior on opacity { NumberAnimation { duration: 120; easing.type: Easing.OutCubic } }

    Text {
        anchors.fill: parent
        anchors.margins: 4
        verticalAlignment: Text.AlignVCenter
        horizontalAlignment: Text.AlignHCenter
        text: root.label
        color: backend.displaySkin.text
        elide: Text.ElideRight
        font.pixelSize: 11
    }
}
