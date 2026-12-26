import QtQuick
import QtQuick.Shapes
import Manduo

// Presentation only. No timers, commands or writes on the editing backend.
Item {
    id: flow
    required property Item sourceItem
    required property var targetFor
    readonly property bool running: visible
    signal launching(int index)
    signal landed(int index)
    signal finished()

    visible: false
    property var settings: null
    property var queue: []
    property int next: 0
    property real launchIn: 0
    property real launchRate: 1
    property int runId: 0
    readonly property real cycleMs: settings ? settings.popMs + settings.beamMs + settings.shrinkMs : 0

    function stop() {
        ++runId
        visible = false
        queue = []
        next = 0
        launchIn = 0
        launchRate = 1
        for (let i = 0; i < cards.count; ++i) cards.itemAt(i).reset()
    }

    function prepare(count) {
        stop()
        settings = field.configure(count, backend.displaySkin.accentFill)
        visible = !!settings.beamMs
    }

    function play(items, totalCount) {
        const count = totalCount || items.length
        if (!visible || queue.length) prepare(count)
        if (!visible || !items.length) {
            stop()
            finished()
            return
        }
        field.setAssetCount(count)
        const span = settings.fastAtItems - settings.normalThroughItems
        const fraction = Math.max(0, Math.min(1, (count - settings.normalThroughItems) / span))
        // Large batches overlap more cards, never accelerate an individual flight.
        launchRate = 1 + fraction * (settings.maxPlaybackRate - 1)
        queue = items
        for (let i = 0; i < Math.min(items.length, cards.count); ++i)
            cards.itemAt(i).load(i)
    }

    function step(dt) {
        const bounds = sourceItem.mapToItem(flow, 0, 0, sourceItem.width, sourceItem.height)
        field.x = bounds.x
        field.y = bounds.y
        field.width = bounds.width
        field.height = bounds.height
        field.advance(dt)
        if (!queue.length) return
        const token = runId
        launchIn -= dt
        if (next < queue.length && launchIn <= 0) {
            const card = cards.itemAt(next % cards.count)
            if (card.indexInQueue === next && card.ready) {
                card.anchorPoint = field.pickAnchor()
                card.age = 0
                launchIn = Math.max(settings.intervalMs / launchRate, settings.beamMs / 4, cycleMs / (cards.count - 1))
                ++next
            }
        }
        let busy = false
        for (let i = 0; i < cards.count; ++i) {
            const card = cards.itemAt(i)
            if (card.age < 0) continue
            const index = card.indexInQueue
            const wasPopping = card.beamTime < 0
            const wasLanded = card.atTarget
            card.age += dt
            if (wasPopping && card.beamTime >= 0) {
                launching(index)
                if (runId !== token) return
            }
            if (card.age >= settings.popMs && card.age < settings.popMs + settings.beamMs)
                card.target = targetFor(index)
            if (!wasLanded && card.atTarget) {
                landed(index)
                if (runId !== token) return
            }
            if (card.age >= cycleMs) {
                card.reset()
                if (index + cards.count < queue.length) card.load(index + cards.count)
            } else busy = true
        }
        if (!busy && next === queue.length) {
            stop()
            finished()
        }
    }

    FrameAnimation {
        running: flow.visible
        onTriggered: flow.step(Math.min(frameTime * 1000, 50))
    }

    MotionFlow {
        id: field
        objectName: "motionParticles"
        fillColor: backend.displaySkin.mediaMatte
        clip: true
    }

    component Spark: Item {
        required property color ink
        Rectangle { anchors.centerIn: parent; width: 31; height: width; radius: 16; color: parent.ink; opacity: .15 }
        Rectangle { anchors.centerIn: parent; width: 17; height: width; radius: 9; color: parent.ink; opacity: .46 }
        Rectangle { anchors.centerIn: parent; width: 9; height: width; radius: 5; color: parent.ink }
        Rectangle { anchors.centerIn: parent; width: 5; height: width; radius: 3; color: "white" }
    }

    Repeater {
        id: cards
        // A fixed number of slots bounds image decoding and retained scene nodes.
        model: 8
        delegate: Item {
            id: burst
            objectName: "motionBurst"
            anchors.fill: parent
            property int indexInQueue: -1
            property var record: null
            property real age: -1
            property point anchorPoint
            property rect target
            readonly property bool ready: thumb.status !== Image.Loading
            readonly property string kind: record ? record.kind || "" : ""
            readonly property color ink: !record ? "transparent" :
                kind === "audio" ? flow.settings.audioColor :
                kind === "caption" ? flow.settings.captionColor :
                kind === "video" ? flow.settings.videoColor : backend.displaySkin.accentFill
            readonly property real birth: record ? Math.min(1, age / flow.settings.popMs) : 0
            readonly property real beamTime: record ? (age - flow.settings.popMs) / flow.settings.beamMs : -1
            readonly property real travel: .72
            readonly property bool atTarget: beamTime >= travel
            readonly property real tail: record ? Math.max(0, (age - flow.settings.popMs - flow.settings.beamMs) / flow.settings.shrinkMs) : 0
            readonly property real originX: field.x + anchorPoint.x * field.width
            readonly property real originY: field.y + anchorPoint.y * field.height
            visible: age >= 0 && anchorPoint.x > 0 && anchorPoint.y > 0

            function reset() {
                age = -1
                record = null
                indexInQueue = -1
                target = Qt.rect(0, 0, 0, 0)
            }

            function load(row) {
                indexInQueue = row
                record = flow.queue[row]
            }

            function ease(x) {
                return x * x * (3 - 2 * x)
            }

            Rectangle {
                id: card
                objectName: "motionCard"
                x: burst.originX - width / 2
                y: burst.originY - height / 2
                width: burst.record ? Math.min(field.width * flow.settings.cardWidthRatio, field.height * .42) : 0
                height: width * .5625
                color: backend.displaySkin.bgRaised
                radius: 4
                scale: {
                    if (!burst.visible) return 0
                    if (burst.birth < .66) return (1 + flow.settings.overshoot) * burst.ease(burst.birth / .66)
                    if (burst.birth < 1) return 1 + flow.settings.overshoot * (1 - burst.ease((burst.birth - .66) / .34))
                    return 1 - burst.ease(Math.min(1, burst.tail))
                }
                Image {
                    id: thumb
                    anchors.fill: parent
                    anchors.margins: 2
                    source: burst.record && burst.kind !== "caption" ? burst.record.thumbUrl || "" : ""
                    visible: status === Image.Ready
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                    sourceSize.width: 240
                    clip: true
                }
                Text {
                    anchors.fill: parent
                    anchors.margins: 4
                    visible: !thumb.visible
                    color: burst.ink
                    font.pixelSize: Math.min(14, Math.max(10, card.height / 4))
                    font.weight: Font.DemiBold
                    text: burst.record ? burst.record.label || "" : ""
                    textFormat: Text.PlainText
                    horizontalAlignment: Text.AlignHCenter
                    verticalAlignment: Text.AlignVCenter
                    wrapMode: Text.WrapAnywhere
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Rectangle {
                    anchors.fill: parent
                    color: "transparent"
                    radius: 4
                    border.width: 1.5
                    border.color: burst.ink
                }
            }

            // Draw only the prefix of the curve reached by the light. The card
            // and the launch spark share one origin until the whole beam fades.
            Item {
                id: beam
                parent: wires
                objectName: "motionBeam"
                anchors.fill: parent
                visible: burst.visible && burst.beamTime >= 0 && burst.beamTime < 1 &&
                         burst.target.width > 0 && burst.target.height > 0
                opacity: visible ? burst.ease(Math.min(1, burst.beamTime / .11, (1 - burst.beamTime) / .23)) : 0
                readonly property real t: burst.ease(Math.max(0, Math.min(1, burst.beamTime / burst.travel)))
                readonly property real dx: burst.target.x + burst.target.width / 2 - burst.originX
                readonly property real dy: burst.target.y + burst.target.height / 2 - burst.originY
                readonly property real bend: burst.record ? flow.settings.beamBend * (burst.indexInQueue % 2 ? -1 : 1) : 0
                readonly property real cx: burst.originX + t * (.5 * dx - bend * dy)
                readonly property real cy: burst.originY + t * (.5 * dy + bend * dx)
                readonly property real headX: burst.originX + t * dx - 2 * (1 - t) * t * bend * dy
                readonly property real headY: burst.originY + t * dy + 2 * (1 - t) * t * bend * dx

                Shape {
                    anchors.fill: parent
                    ShapePath {
                        fillColor: "transparent"
                        strokeColor: Qt.alpha(burst.ink, .23)
                        strokeWidth: burst.record ? flow.settings.beamWidth * 3.6 : 0
                        capStyle: ShapePath.RoundCap
                        startX: burst.originX
                        startY: burst.originY
                        PathQuad { x: beam.headX; y: beam.headY; controlX: beam.cx; controlY: beam.cy }
                    }
                    ShapePath {
                        fillColor: "transparent"
                        strokeColor: burst.ink
                        strokeWidth: burst.record ? flow.settings.beamWidth : 0
                        capStyle: ShapePath.RoundCap
                        startX: burst.originX
                        startY: burst.originY
                        PathQuad { x: beam.headX; y: beam.headY; controlX: beam.cx; controlY: beam.cy }
                    }
                }
                Spark { x: burst.originX; y: burst.originY; ink: burst.ink }
                Spark {
                    x: beam.headX; y: beam.headY; ink: burst.ink
                    scale: .8 + .65 * burst.ease(Math.max(0, Math.min(1, (burst.beamTime - .6) / .2)))
                }
                Rectangle {
                    visible: burst.atTarget
                    opacity: burst.ease(Math.max(0, Math.min(1, (burst.beamTime - burst.travel) / .08)))
                    x: burst.target.x
                    y: burst.target.y
                    width: burst.target.width
                    height: burst.target.height
                    radius: 4
                    border.color: burst.ink
                    border.width: 2
                    color: Qt.alpha(burst.ink, .22)
                }
            }
        }
    }
    Item {
        id: wires
        anchors.fill: parent
        z: 1
    }
}
