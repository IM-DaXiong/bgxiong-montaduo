import QtQuick
Item {
    id: root
    property alias splitHandle: handle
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
    property bool emphasized: false
    property bool showFirst: true
    property bool showSecond: true
    readonly property bool divided: showFirst && showSecond
    property color handleColor: backend.displaySkin.bgDeep
    signal resizeFinished()
    readonly property real extent: vertical ? height : width
    readonly property real firstExtent: {
        if (!divided) return showFirst ? extent : 0
        const usable = Math.max(0, extent - 6)
        if (usable < minFirst + minSecond)
            return Math.round(usable * minFirst / Math.max(1, minFirst + minSecond))
        return Math.max(minFirst, Math.min(usable - minSecond, Math.round(extent * ratio - 3)))
    }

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
        visible: root.showFirst
        x: 0
        y: 0
        width: root.vertical ? root.width : root.firstExtent
        height: root.vertical ? root.firstExtent : root.height
    }
    Rectangle {
        id: handle
        objectName: "splitHandle"
        color: root.handleColor
        x: root.vertical ? 0 : firstSlot.width
        y: root.vertical ? firstSlot.height : 0
        visible: root.divided
        width: root.vertical ? root.width : root.divided ? 6 : 0
        height: root.vertical ? (root.divided ? 6 : 0) : root.height
        activeFocusOnTab: true
        Keys.onLeftPressed: function() { if (!root.vertical) { root.nudge(-1); root.resizeFinished() } }
        Keys.onRightPressed: function() { if (!root.vertical) { root.nudge(1); root.resizeFinished() } }
        Keys.onUpPressed: function() { if (root.vertical) { root.nudge(-1); root.resizeFinished() } }
        Keys.onDownPressed: function() { if (root.vertical) { root.nudge(1); root.resizeFinished() } }
        Rectangle {
            anchors.centerIn: parent
            width: root.vertical ? parent.width : 1
            height: root.vertical ? 1 : parent.height
            visible: root.emphasized
            color: grip.containsMouse || grip.pressed ? backend.displaySkin.accentInk : backend.displaySkin.splitLine
        }
        Rectangle {
            anchors.centerIn: parent
            visible: root.emphasized && !root.vertical
            width: 3
            height: Math.min(32, parent.height)
            radius: 1.5
            color: grip.containsMouse || grip.pressed ? backend.displaySkin.accentInk : backend.displaySkin.textMuted
        }
        MouseArea {
            id: grip
            anchors.fill: parent
            hoverEnabled: true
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
        visible: root.showSecond
        x: root.vertical ? 0 : firstSlot.width + handle.width
        y: root.vertical ? firstSlot.height + handle.height : 0
        width: root.vertical ? root.width : Math.max(0, root.width - firstSlot.width - handle.width)
        height: root.vertical ? Math.max(0, root.height - firstSlot.height - handle.height) : root.height
    }
}
