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
            if (k === "first" || k === "last") {
                if (k === "last") { ctx.translate(24,0); ctx.scale(-1,1) }
                ctx.moveTo(4,5); ctx.lineTo(4,19)
                ctx.moveTo(14,6); ctx.lineTo(8,12); ctx.lineTo(14,18)
                ctx.moveTo(20,6); ctx.lineTo(14,12); ctx.lineTo(20,18)
            } else if (k === "loop" || k === "loopRange") {
                ctx.moveTo(3,11); ctx.lineTo(3,9); ctx.quadraticCurveTo(3,6,6,6)
                ctx.lineTo(20,6); ctx.lineTo(17,3); ctx.moveTo(20,6); ctx.lineTo(17,9)
                ctx.moveTo(21,13); ctx.lineTo(21,15); ctx.quadraticCurveTo(21,18,18,18)
                ctx.lineTo(4,18); ctx.lineTo(7,15); ctx.moveTo(4,18); ctx.lineTo(7,21)
                if (k === "loopRange") {
                    ctx.moveTo(10,10);ctx.lineTo(10,14);ctx.moveTo(14,10);ctx.lineTo(14,14)
                }
            } else if (k === "speaker" || k === "muted") {
                ctx.moveTo(3,9);ctx.lineTo(7,9);ctx.lineTo(12,5);ctx.lineTo(12,19)
                ctx.lineTo(7,15);ctx.lineTo(3,15);ctx.closePath()
                if (k === "muted") {
                    ctx.moveTo(16,10);ctx.lineTo(21,15);ctx.moveTo(21,10);ctx.lineTo(16,15)
                } else {
                    ctx.moveTo(15,9);ctx.quadraticCurveTo(18,12,15,15)
                    ctx.moveTo(18,6);ctx.quadraticCurveTo(24,12,18,18)
                }
            } else if (k === "audition") {
                ctx.moveTo(3,15); ctx.lineTo(3,12)
                ctx.arc(12,12,9,Math.PI,2*Math.PI)
                ctx.lineTo(21,15)
                ctx.rect(3,13,5,7); ctx.rect(16,13,5,7)
            } else if (k === "more") {
                for (const x of [5,12,19]) {ctx.moveTo(x,12);ctx.lineTo(x+.1,12)}
                ctx.lineWidth=3
            } else if (k === "prev") {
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
                ctx.fillStyle=ink; ctx.fill(); return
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
