import QtQuick

// Shared workbench stroke icons (开发规范). ViewBox 24 (chrome) or 12 (window).
// Do not substitute typographic glyphs for these drawings.
Item {
    id: root
    property string kind: "play"
    property bool paused: true
    property color ink: backend.displaySkin.text
    width: kind.indexOf("win") === 0 ? 12 : 17
    height: width

    Canvas {
        id: canvas
        anchors.fill: parent
        antialiasing: true
        property string kind: root.kind
        property bool paused: root.paused
        property color ink: root.ink
        onKindChanged: requestPaint()
        onPausedChanged: requestPaint()
        onInkChanged: requestPaint()
        onWidthChanged: requestPaint()
        onHeightChanged: requestPaint()
        onVisibleChanged: if (visible) requestPaint()
        Component.onCompleted: requestPaint()
        onPaint: {
            var ctx = getContext("2d")
            ctx.reset()
            var k = kind
            if (k === "play" && !paused)
                k = "pause"
            if (k.indexOf("win") === 0) {
                var sw = width / 12
                ctx.scale(sw, sw)
                ctx.strokeStyle = ink
                ctx.lineWidth = 1.25
                ctx.lineCap = "round"
                ctx.lineJoin = "round"
                ctx.beginPath()
                if (k === "winMin") {
                    ctx.moveTo(2.5, 6)
                    ctx.lineTo(9.5, 6)
                } else if (k === "winMax") {
                    ctx.rect(2.75, 2.75, 6.5, 6.5)
                } else if (k === "winRestore") {
                    ctx.rect(4.25, 2.5, 5.25, 5.25)
                    ctx.stroke()
                    ctx.beginPath()
                    ctx.rect(2.5, 4.25, 5.25, 5.25)
                } else if (k === "winClose") {
                    ctx.moveTo(3, 3)
                    ctx.lineTo(9, 9)
                    ctx.moveTo(9, 3)
                    ctx.lineTo(3, 9)
                }
                ctx.stroke()
                return
            }
            var s = width / 24
            ctx.scale(s, s)
            ctx.strokeStyle = ink
            ctx.lineWidth = 1.8
            ctx.lineCap = "round"
            ctx.lineJoin = "round"
            ctx.beginPath()
            if (k === "prev") {
                ctx.moveTo(16, 5)
                ctx.lineTo(8, 12)
                ctx.lineTo(16, 19)
                ctx.moveTo(5, 5)
                ctx.lineTo(5, 19)
            } else if (k === "next") {
                ctx.moveTo(8, 5)
                ctx.lineTo(16, 12)
                ctx.lineTo(8, 19)
                ctx.moveTo(19, 5)
                ctx.lineTo(19, 19)
            } else if (k === "play") {
                ctx.moveTo(8, 5)
                ctx.lineTo(19, 12)
                ctx.lineTo(8, 19)
                ctx.closePath()
            } else if (k === "pause") {
                ctx.moveTo(8, 5)
                ctx.lineTo(8, 19)
                ctx.moveTo(16, 5)
                ctx.lineTo(16, 19)
            } else if (k === "in") {
                ctx.moveTo(8, 5)
                ctx.lineTo(16, 5)
                ctx.moveTo(12, 5)
                ctx.lineTo(12, 19)
                ctx.moveTo(8, 19)
                ctx.lineTo(16, 19)
            } else if (k === "out") {
                ctx.arc(12, 12, 7, 0, Math.PI * 2)
            } else if (k === "copyAgent") {
                ctx.rect(8, 4, 10, 13)
                ctx.stroke()
                ctx.beginPath()
                ctx.rect(5, 7, 10, 13)
            } else if (k === "switchCanvas") {
                ctx.rect(4, 7, 13, 10)
                ctx.stroke()
                ctx.beginPath()
                ctx.rect(7, 4, 13, 10)
            } else if (k === "magnet") {
                ctx.moveTo(4, 4)
                ctx.lineTo(4, 13)
                ctx.arc(12, 13, 8, Math.PI, 0, true)
                ctx.lineTo(20, 4)
                ctx.lineTo(16, 4)
                ctx.lineTo(16, 13)
                ctx.arc(12, 13, 4, 0, Math.PI)
                ctx.lineTo(8, 4)
                ctx.closePath()
                ctx.moveTo(4, 8)
                ctx.lineTo(8, 8)
                ctx.moveTo(16, 8)
                ctx.lineTo(20, 8)
            } else if (k === "saveProject") {
                ctx.moveTo(5, 3)
                ctx.lineTo(16, 3)
                ctx.lineTo(20, 7)
                ctx.lineTo(20, 21)
                ctx.lineTo(4, 21)
                ctx.lineTo(4, 3)
                ctx.closePath()
                ctx.rect(8, 13, 8, 8)
                ctx.moveTo(8, 3)
                ctx.lineTo(8, 8)
                ctx.lineTo(15, 8)
                ctx.lineTo(15, 3)
            } else if (k === "exportProject") {
                ctx.moveTo(12, 4)
                ctx.lineTo(12, 14)
                ctx.moveTo(8, 8)
                ctx.lineTo(12, 4)
                ctx.lineTo(16, 8)
                ctx.moveTo(5, 16)
                ctx.lineTo(5, 19)
                ctx.lineTo(19, 19)
                ctx.lineTo(19, 16)
            }
            ctx.stroke()
        }
    }
}
