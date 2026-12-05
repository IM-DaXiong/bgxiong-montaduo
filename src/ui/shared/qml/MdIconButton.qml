import QtQuick
import QtQuick.Controls

AbstractButton {
    id: root
    property string kind: "copyAgent"
    property string actionId: ""
    property bool primary: false
    property string tooltipText: ""

    implicitWidth: 32
    implicitHeight: 32
    hoverEnabled: true
    focusPolicy: Qt.StrongFocus
    Accessible.name: tooltipText
    opacity: enabled ? 1 : 0.4

    MdToolTip {
        anchorItem: root
        interested: root.hovered || root.visualFocus
        pressed: root.down
        text: root.tooltipText
    }

    background: Rectangle {
        radius: 5
        border.width: root.visualFocus ? 1 : 0
        border.color: backend.displaySkin.accent
        color: root.primary
               ? (root.down || root.hovered ? backend.displaySkin.accentHover : backend.displaySkin.accentFill)
               : (root.down || root.hovered ? backend.displaySkin.buttonHover : "transparent")
    }

    contentItem: Item {
        MdChromeIcon {
            anchors.centerIn: parent
            width: 17
            height: 17
            kind: root.kind
            ink: root.primary ? (root.down || root.hovered ? backend.displaySkin.accentHoverText : backend.displaySkin.accentText) : backend.displaySkin.text
        }
    }

    HoverHandler { cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor }
}
