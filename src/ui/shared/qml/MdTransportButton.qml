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
    property bool highlighted: false
    property bool floating: false
    readonly property bool hovered: hover.containsMouse
    readonly property string label: actionId !== "" ? backend.actionLabel(actionId) : tooltipText
    Accessible.role: Accessible.Button
    Accessible.name: label
    Accessible.onPressAction: clicked()
    activeFocusOnTab: true
    Keys.onSpacePressed: event => { clicked(); event.accepted = true }
    Keys.onReturnPressed: event => { clicked(); event.accepted = true }
    signal clicked()

    width: kind === "play" ? 32 : 28
    height: 28

    MdToolTip {
        anchorItem: root
        interested: !root.floating && hover.containsMouse
        pressed: hover.pressed
        text: root.label
    }

    Rectangle {
        anchors.fill: parent
        radius: 5
        color: root.highlighted ? backend.displaySkin.accentFill :
               hover.containsMouse || hover.pressed ? backend.displaySkin.buttonHover : "transparent"
        border.width: root.activeFocus ? 1 : 0
        border.color: backend.displaySkin.accentInk
    }

    MdChromeIcon {
        objectName: "transportGlyph"
        anchors.centerIn: parent
        width: 17
        height: 17
        kind: root.kind
        paused: root.paused
        ink: root.floating || root.highlighted ? backend.displaySkin.mediaText : backend.displaySkin.text
    }

    MouseArea {
        id: hover
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: root.clicked()
    }
}
