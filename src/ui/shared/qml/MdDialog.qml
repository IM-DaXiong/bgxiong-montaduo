import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

// Workbench modal: prototype dialog chrome (bg #232529, radius 9, 24px padding, no Fusion buttons).
Dialog {
    id: root
    modal: true
    dim: true
    focus: true
    padding: 24
    topPadding: 16
    spacing: 0
    margins: 0
    property string heading: ""
    property string closeLabel: "关闭" + heading
    title: heading
    standardButtons: Dialog.NoButton
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    implicitWidth: 420

    Overlay.modal: Rectangle { color: "#99000000" }

    background: Rectangle {
        implicitWidth: 420
        color: backend.displaySkin.bgRaised
        border.color: backend.displaySkin.border
        border.width: 1
        radius: 9
    }

    header: Item {
        implicitHeight: 56
        implicitWidth: 200
        MdButton {
            id: closeButton
            objectName: "dialogCloseButton"
            anchors.right: parent.right
            anchors.rightMargin: root.rightPadding
            anchors.bottom: parent.bottom
            width: 32
            height: 32
            flat: true
            padding: 0
            pixelSize: 20
            text: "×"
            Accessible.name: root.closeLabel
            onClicked: root.close()
        }
        Text {
            anchors.left: parent.left
            anchors.leftMargin: root.leftPadding
            anchors.right: closeButton.left
            anchors.rightMargin: 8
            anchors.verticalCenter: closeButton.verticalCenter
            text: root.heading
            color: backend.displaySkin.text
            font.pixelSize: 19
            font.letterSpacing: 0.6
            elide: Text.ElideRight
        }
    }
}
