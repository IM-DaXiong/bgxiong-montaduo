import QtQuick
import QtQuick.Controls

Menu {
    id: root
    padding: 6
    overlap: 1
    background: Rectangle {
        implicitWidth: 168
        implicitHeight: 36
        color: backend.displaySkin.bgRaised
        border.color: backend.displaySkin.border
        border.width: 1
        radius: 6
    }
    delegate: MenuItem {
        id: menuItem
        implicitHeight: 32
        implicitWidth: 160
        padding: 0
        contentItem: Text {
            text: menuItem.text
            color: !menuItem.enabled
                   ? backend.displaySkin.textMuted
                   : (menuItem.highlighted ? backend.displaySkin.selectedRowText : backend.displaySkin.text)
            opacity: menuItem.enabled ? 1.0 : 0.55
            font.pixelSize: 14
            verticalAlignment: Text.AlignVCenter
            leftPadding: 12
            rightPadding: 12
        }
        background: Rectangle {
            color: menuItem.highlighted ? backend.displaySkin.selectedRow : "transparent"
            radius: 4
        }
    }
}
