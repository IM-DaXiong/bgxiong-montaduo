import QtQuick
import QtQuick.Window

Item {
    id: root
    objectName: "mdTooltipTrigger"
    required property Item anchorItem
    required property string text
    required property bool interested
    required property bool pressed

    readonly property Window window: anchorItem.Window.window
    readonly property Item host: window && window.tooltipLayer ? window.tooltipLayer : null
    readonly property bool eligible: host && window.active && anchorItem.visible && interested && text.length > 0
    property bool suppressed: false
    property bool opened: false

    function dismiss() {
        delay.stop()
        if (opened && window && window.tooltipMotion) exitHold.restart()
        opened = false
    }

    onEligibleChanged: {
        dismiss()
        if (!eligible || pressed || suppressed) return
        if (host.owner && host.owner !== root) host.owner.dismiss()
        host.owner = root
        delay.restart()
    }
    onInterestedChanged: if (!interested) suppressed = false
    onPressedChanged: {
        if (pressed) {
            suppressed = true
            dismiss()
        }
    }

    Timer {
        id: delay
        interval: 400
        onTriggered: {
            if (!root.eligible || root.pressed || root.suppressed || root.host.owner !== root) return
            root.opened = true
        }
    }

    Timer { id: exitHold; interval: 100 }

    Loader {
        parent: root.host
        active: root.opened || exitHold.running
        sourceComponent: Item {
            id: bubble
            objectName: "mdTooltipBubble"
            enabled: false
            property bool ready: false
            readonly property bool showing: ready && root.opened && root.host && root.host.owner === root
            readonly property bool animate: root.window && root.window.tooltipMotion
            readonly property int inset: 6
            readonly property int arrowHeight: 5
            readonly property int gap: 3
            readonly property point anchorTop: {
                if (!root.host) return Qt.point(0, 0)
                void root.host.width
                void root.host.height
                void root.anchorItem.x
                void root.anchorItem.y
                return root.anchorItem.mapToItem(root.host, root.anchorItem.width / 2, 0)
            }
            readonly property bool below: anchorTop.y < height + gap + inset
            readonly property real arrowCenter: Math.max(10, Math.min(width - 10, anchorTop.x - x))
            readonly property color fill: backend.displaySkin.tooltipSurface
            property real travel: showing ? 0 : (below ? -4 : 4)
            x: root.host ? Math.round(Math.max(inset, Math.min(root.host.width - width - inset, anchorTop.x - width / 2))) : 0
            y: Math.round(below ? anchorTop.y + root.anchorItem.height + gap : anchorTop.y - gap - height)
            width: Math.min(root.host ? Math.max(36, root.host.width - 2 * inset) : 260,
                            Math.max(36, Math.min(260, label.implicitWidth + 22)))
            height: capsule.height + arrowHeight
            opacity: showing ? 1 : 0
            visible: root.host && root.host.owner === root && (showing || opacity > 0)
            transform: Translate { y: bubble.travel }
            Behavior on travel {
                enabled: bubble.animate
                NumberAnimation { duration: 120; easing.type: Easing.OutCubic }
            }
            Behavior on opacity {
                enabled: bubble.animate
                NumberAnimation {
                    duration: bubble.showing ? 120 : 80
                    easing.type: Easing.OutCubic
                }
            }

            Timer { interval: 0; running: true; onTriggered: bubble.ready = true }
            Rectangle {
                id: capsule
                y: bubble.below ? bubble.arrowHeight : 0
                width: bubble.width
                height: Math.max(24, label.implicitHeight + 8)
                radius: height / 2
                antialiasing: true
                color: bubble.fill
                border.color: backend.displaySkin.tooltipBorder

                Text {
                    id: label
                    objectName: "mdTooltipLabel"
                    width: parent.width - 22
                    anchors.centerIn: parent
                    text: root.text
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    horizontalAlignment: Text.AlignHCenter
                    font.family: "Segoe UI"
                    font.pixelSize: 12
                    color: backend.displaySkin.tooltipText
                }
            }

            Canvas {
                objectName: "mdTooltipArrow"
                width: 12
                height: bubble.arrowHeight + 2
                x: Math.round(bubble.arrowCenter - width / 2)
                y: bubble.below ? 0 : capsule.height - 2
                antialiasing: true
                property bool pointsUp: bubble.below
                property color fill: bubble.fill
                property color edge: backend.displaySkin.tooltipBorder
                onPointsUpChanged: requestPaint()
                onFillChanged: requestPaint()
                onEdgeChanged: requestPaint()
                onPaint: {
                    const ctx = getContext("2d")
                    ctx.clearRect(0, 0, width, height)
                    ctx.beginPath()
                    ctx.moveTo(0, pointsUp ? height : 0)
                    ctx.lineTo(width / 2, pointsUp ? 0.5 : height - 0.5)
                    ctx.lineTo(width, pointsUp ? height : 0)
                    ctx.fillStyle = fill
                    ctx.fill()
                    ctx.strokeStyle = edge
                    ctx.stroke()
                }
            }
        }
    }
}
