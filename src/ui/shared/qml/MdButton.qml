import QtQuick
import QtQuick.Controls
Button {
    id: root
    objectName: "mdButton"
    property string actionId: ""
    property bool primary: false
    property string tooltipText: ""
    property int pixelSize: 14
    property int textAlignment: Text.AlignHCenter
    padding: pixelSize <= 12 ? (flat ? 4 : 4) : (flat ? 5 : 6)
    leftPadding: primary ? 11 : (pixelSize <= 12 ? (flat ? 6 : 8) : (flat ? 7 : 11))
    rightPadding: leftPadding
    implicitWidth: Math.max(flat ? 26 : 32, contentItem.implicitWidth + leftPadding + rightPadding)
    implicitHeight: Math.max(flat ? (pixelSize <= 12 ? 22 : 26) : (pixelSize <= 12 ? 24 : 28), contentItem.implicitHeight + (pixelSize <= 12 ? 8 : 10))
    hoverEnabled: true
    opacity: enabled ? 1 : 0.4
    HoverHandler { cursorShape: root.enabled ? Qt.PointingHandCursor : Qt.ArrowCursor }
    MdToolTip {
        anchorItem: root
        interested: root.hovered
        pressed: root.down
        text: root.actionId !== "" ? backend.actionLabel(root.actionId) : root.tooltipText
    }
    background: Rectangle {
        radius: root.flat ? 0 : 5
        color: root.primary ? (root.down || root.hovered ? backend.displaySkin.accentHover : backend.displaySkin.accentFill)
              : root.flat ? (root.down || root.hovered ? backend.displaySkin.buttonHover : "transparent")
              : (root.down ? backend.displaySkin.buttonDown : (root.hovered ? backend.displaySkin.buttonHover : backend.displaySkin.button))
        border.width: root.visualFocus ? 1 : ((root.primary || root.flat) ? 0 : 1)
        border.color: root.visualFocus
            ? (root.primary ? backend.displaySkin.accentText : backend.displaySkin.accentInk)
            : backend.displaySkin.buttonBorder
    }
    contentItem: Text {
        text: root.text
        color: root.primary ? (root.down || root.hovered ? backend.displaySkin.accentHoverText : backend.displaySkin.accentText) : backend.displaySkin.text
        font.pixelSize: root.pixelSize
        font.bold: root.primary
        horizontalAlignment: root.textAlignment
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
    }
}
