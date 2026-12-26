import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Manduo

MdDialog {
    id: library
    objectName: "projectLibrary"
    heading: "项目管理"
    anchors.centerIn: Overlay.overlay
    width: Math.min(820, Overlay.overlay.width - 36)
    height: Math.min(550, Overlay.overlay.height - 40)
    property bool busy: false
    property string message: ""
    property var entries: []
    property var target: ({})
    property bool deleting: false

    function reload() { entries = backend.projectLibrary() }
    function ask(entry, remove) {
        target = entry
        deleting = remove
        confirm.open()
    }
    onOpened: { message = ""; reload() }
    Connections {
        target: backend
        function onLibraryCleaned(message) {
            library.busy = false
            library.message = message
            library.reload()
        }
    }
    contentItem: ColumnLayout {
        spacing: 12
        ListView {
            id: projects
            objectName: "libraryProjects"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: library.entries
            spacing: 4
            ScrollBar.vertical: ScrollBar {}
            Text {
                anchors.centerIn: parent
                visible: !projects.count
                text: "暂无项目"
                color: backend.displaySkin.textMuted
            }
            delegate: Rectangle {
                required property var modelData
                width: projects.width - 12
                height: 64
                radius: 5
                color: modelData.current ? backend.displaySkin.buttonDown : backend.displaySkin.bg
                RowLayout {
                    anchors.fill: parent
                    anchors.margins: 10
                    spacing: 10
                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 2
                        Text {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            color: backend.displaySkin.text
                            font.pixelSize: 14
                            font.bold: true
                            text: modelData.name
                        }
                        Text {
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            font.pixelSize: 12
                            color: backend.displaySkin.textMuted
                            text: modelData.source
                        }
                    }
                    MdButton {
                        text: modelData.current ? "当前项目" : "打开"
                        enabled: !library.busy && !modelData.current
                        onClicked: {
                            if (backend.openLibraryProject(modelData.key)) library.close()
                            else library.message = backend.statusText
                        }
                    }
                    MdButton {
                        text: "清理缓存"
                        visible: modelData.managed
                        enabled: !library.busy && !modelData.current
                        onClicked: library.ask(modelData, false)
                    }
                    MdButton {
                        text: modelData.managed ? "删除项目" : "移除记录"
                        enabled: !library.busy && !modelData.current
                        onClicked: library.ask(modelData, true)
                    }
                }
            }
        }
        Text {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            color: backend.displaySkin.text
            text: library.busy ? "正在清理…" : library.message
            visible: text.length > 0
        }
    }
    MdDialog {
        id: confirm
        objectName: "libraryConfirm"
        parent: library.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(420, library.width - 8)
        heading: !library.target.managed ? "移除记录" : library.deleting ? "删除项目" : "清理缓存"
        onOpened: ok.forceActiveFocus()
        contentItem: ColumnLayout {
            spacing: 18
            Text {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                color: backend.displaySkin.text
                text: ("「" + (library.target.name || "") + "」") +
                    (!library.target.managed ? "将从列表移除，保留工程文件和原始素材。"
                      : library.deleting ? "的剪辑记录、项目副本和缓存将被删除。原始素材保持不变。"
                      : "的缩略图缓存将被清理，保留剪辑记录和原始素材。")
            }
            RowLayout {
                Layout.alignment: Qt.AlignHCenter
                MdButton { text: "取消"; onClicked: confirm.close() }
                MdButton {
                    id: ok
                    primary: true
                    text: "确定"
                    onClicked: {
                        confirm.close()
                        library.busy = true
                        if (!backend.cleanLibraryProject(library.target.key, library.deleting)) {
                            library.busy = false
                            library.message = "项目正在使用中，请稍后重试"
                        }
                    }
                }
            }
        }
    }
}
