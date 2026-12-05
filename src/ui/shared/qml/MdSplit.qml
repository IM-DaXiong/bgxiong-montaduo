import QtQuick
Item {
    id: root
    property alias leftItem: firstSlot.data
    property alias rightItem: secondSlot.data
    property alias topItem: firstSlot.data
    property alias bottomItem: secondSlot.data
    property real ratio: 0.55
    property real defaultRatio: 0.55
    property real minRatio: 0.18
    property real maxRatio: 0.82
    property int minFirst: 80
    property int minSecond: 80
    property bool vertical: false
    property color handleColor: backend.displaySkin.bgDeep
    signal resizeFinished()

    function reset() { ratio = defaultRatio }
    function nudge(steps) {
        ratio = Math.max(minRatio, Math.min(maxRatio, ratio + 0.02 * steps))
    }
    function applyPos(pos, extent) {
        var minR = Math.max(minRatio, minFirst / Math.max(1, extent))
        var maxR = Math.min(maxRatio, 1 - minSecond / Math.max(1, extent))
        if (maxR < minR) maxR = minR
        ratio = Math.max(minR, Math.min(maxR, pos / Math.max(1, extent)))
    }

    Item {
        id: firstSlot
        x: 0
        y: 0
        width: root.vertical ? root.width : Math.max(root.minFirst, root.width * root.ratio - 3)
        height: root.vertical ? Math.max(root.minFirst, root.height * root.ratio - 3) : root.height
    }
    Rectangle {
        id: handle
        objectName: "splitHandle"
        color: root.handleColor
        x: root.vertical ? 0 : firstSlot.width
        y: root.vertical ? firstSlot.height : 0
        width: root.vertical ? root.width : 6
        height: root.vertical ? 6 : root.height
        activeFocusOnTab: true
        Keys.onLeftPressed: function() { if (!root.vertical) { root.nudge(-1); root.resizeFinished() } }
        Keys.onRightPressed: function() { if (!root.vertical) { root.nudge(1); root.resizeFinished() } }
        Keys.onUpPressed: function() { if (root.vertical) { root.nudge(-1); root.resizeFinished() } }
        Keys.onDownPressed: function() { if (root.vertical) { root.nudge(1); root.resizeFinished() } }
        MouseArea {
            anchors.fill: parent
            anchors.margins: -2
            cursorShape: root.vertical ? Qt.SizeVerCursor : Qt.SizeHorCursor
            onPressed: handle.forceActiveFocus()
            onDoubleClicked: { root.reset(); root.resizeFinished() }
            onReleased: root.resizeFinished()
            onPositionChanged: function(m) {
                if (!pressed) return
                if (root.vertical) root.applyPos(handle.mapToItem(root, 0, m.y).y, root.height)
                else root.applyPos(handle.mapToItem(root, m.x, 0).x, root.width)
            }
        }
    }
    Item {
        id: secondSlot
        x: root.vertical ? 0 : firstSlot.width + handle.width
        y: root.vertical ? firstSlot.height + handle.height : 0
        width: root.vertical ? root.width : Math.max(root.minSecond, root.width - firstSlot.width - handle.width)
        height: root.vertical ? Math.max(root.minSecond, root.height - firstSlot.height - handle.height) : root.height
    }
}
