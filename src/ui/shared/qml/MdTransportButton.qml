import QtQuick
import QtQuick.Controls

// Official transport control (开发规范): fixed hit-box, vector icons, shared height.
// Do not size these from MdButton text glyph implicit widths.
Item {
    id: root
    objectName: "transportBtn"
    property string kind: "play"   // in, prev, play, next, out
    property bool paused: true
    property string actionId: ""
    property string tooltipText: ""
    signal clicked()

    width: kind === "play" ? 32 : 28
    height: 28

    MdToolTip {
        anchorItem: root
        interested: hover.containsMouse
        pressed: hover.pressed
        text: root.actionId !== "" ? backend.actionLabel(root.actionId) : root.tooltipText
    }

    Rectangle {
        anchors.fill: parent
        radius: 5
        color: hover.containsMouse || hover.pressed ? backend.displaySkin.buttonHover : "transparent"
        border.width: (root.kind === "in" || root.kind === "out") ? 1 : 0
        border.color: backend.displaySkin.border
    }

    MdChromeIcon {
        objectName: "transportGlyph"
        anchors.centerIn: parent
        width: 17
        height: 17
        kind: root.kind
        paused: root.paused
        ink: root.kind === "in" || root.kind === "out" ? backend.displaySkin.textMuted : backend.displaySkin.text
    }

    MouseArea {
        id: hover
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: root.clicked()
    }
}
