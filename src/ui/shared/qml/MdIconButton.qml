import QtQuick
import QtQuick.Controls

// Official header icon button (开发规范): icon only, no visible label, tooltip keeps the Chinese name.
Item {
    id: root
    property string kind: "copyAgent"
    property bool primary: false
    property string tooltipText: ""
    signal clicked()

    width: 32
    height: 32

    ToolTip.visible: hover.containsMouse && tooltipText.length > 0
    ToolTip.delay: 400
    ToolTip.text: tooltipText

    Rectangle {
        anchors.fill: parent
        radius: 5
        color: root.primary
               ? (hover.pressed || hover.containsMouse ? backend.displaySkin.accentHover : backend.displaySkin.accentFill)
               : (hover.pressed || hover.containsMouse ? backend.displaySkin.buttonHover : "transparent")
    }

    MdChromeIcon {
        anchors.centerIn: parent
        width: 17
        height: 17
        kind: root.kind
        ink: root.primary ? (hover.pressed || hover.containsMouse ? backend.displaySkin.accentHoverText : backend.displaySkin.accentText) : backend.displaySkin.text
    }

    MouseArea {
        id: hover
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: root.clicked()
    }
}
