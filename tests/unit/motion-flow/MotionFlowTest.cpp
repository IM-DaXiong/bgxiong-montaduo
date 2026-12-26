#include <QGuiApplication>
#include <QQuickItem>
#include <QLineF>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickWindow>
#include <QTimer>
#include <QElapsedTimer>
#include <QSet>

static QList<QQuickItem *> namedItems(QQuickItem *parent, const QString &name) {
    QList<QQuickItem *> result;
    for (auto *child : parent->childItems()) {
        if (child->objectName() == name) result.append(child);
        result.append(namedItems(child, name));
    }
    return result;
}

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QQmlApplicationEngine engine;
    const auto dir = QCoreApplication::applicationDirPath();
    engine.rootContext()->setContextProperty("backend", QVariantMap{
        {"displaySkin", QVariantMap{{"accentFill", "#ff9858"}, {"mediaMatte", "#090a0c"}, {"bgRaised", "#202124"}}}});
    QImage image(240, 135, QImage::Format_RGB32);
    image.fill(QColor("#486699"));
    if (!image.save(dir + "/thumb.png")) return 2;
    engine.rootContext()->setContextProperty("fixture", QUrl::fromLocalFile(dir + "/thumb.png").toString());
    const int total = argc > 1 ? app.arguments().at(1).toInt() : 12;
    engine.rootContext()->setContextProperty("batchTotal", total);
    engine.loadData(R"(
        import QtQuick
        import Manduo
        Window {
            width: 1040; height: 620; visible: true; color: "#191a1d"
            property int started: 0
            property int shown: 0
            property int ends: 0
            property real sampledRate: 0
            Rectangle { id: viewer; x: 310; y: 30; width: 540; height: 340; color: "#090a0c" }
            MdMotionFlow {
                anchors.fill: parent; id: flow
                sourceItem: viewer
                targetFor: i => i === 4 ? Qt.rect(0,0,0,0) : Qt.rect(30 + 130 * (i % 2), 40 + Math.floor(i/2) * 80, 120, 64)
                onLaunching: i => { if (i === started) ++started }
                onLanded: i => { if (i === shown) ++shown }
                onFinished: ++ends
            }
            Component.onCompleted: flow.prepare(12)
            function run() {
                const rows = []
                for(let i = 0; i < 12; ++i)
                    rows.push({kind: ["video","image","audio","caption"][i%4], thumbUrl: fixture, label: "Scene " + i})
                flow.play(rows, batchTotal)
                sampledRate = flow.launchRate
            }
            function cancel() { flow.prepare(2); run(); flow.stop() }
        }
    )");
    if (engine.rootObjects().isEmpty()) return 3;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
    const auto cards = namedItems(window->contentItem(), "motionBurst");
    const auto beams = namedItems(window->contentItem(), "motionBeam");
    if (cards.size() != 8 || beams.size() != 8) return 4;
    QTimer::singleShot(250, window, [window] { QMetaObject::invokeMethod(window, "run"); });
    QTimer::singleShot(15000, window, [] { QCoreApplication::exit(5); });
    int maxBeams = 0;
    QElapsedTimer elapsed;
    elapsed.start();
    qint64 popStart=-1, lineStart=-1, lineEnd=-1, shrinkEnd=-1;
    QSet<QPoint> starts;
    bool intact = true, sawPop = false, sawShrink = false;
    QTimer observe;
    QObject::connect(&observe, &QTimer::timeout, window, [&] {
        int links = 0;
        for (auto *beam : beams) {
            if (!beam->isVisible()) continue;
            ++links;
            auto *burst = qobject_cast<QQuickItem *>(beam->parent());
            if (!burst || burst->objectName() != "motionBurst") { intact = false; continue; }
            if (burst->property("indexInQueue").toInt()==0 && lineStart<0) lineStart=elapsed.elapsed();
            const auto origin = QPointF(burst->property("originX").toReal(), burst->property("originY").toReal());
            starts.insert(origin.toPoint());
            auto *card = namedItems(burst, "motionCard").first();
            const auto center = card->position() + QPointF(card->width(), card->height()) / 2;
            intact &= card->isVisible() && qFuzzyCompare(card->scale(), 1.) &&
                QLineF(origin, center).length() < .01 && burst->property("indexInQueue").toInt() != 4;
        }
        for (auto *burst : cards) {
            if (burst->property("indexInQueue").toInt()==0 && burst->isVisible()) {
                if (popStart<0) popStart=elapsed.elapsed();
                if (burst->property("tail").toReal()>0 && lineEnd<0) lineEnd=elapsed.elapsed();
            }
            if (!burst->isVisible()) continue;
            const auto scale = namedItems(burst, "motionCard").first()->scale();
            sawPop |= scale > 1.04;
            sawShrink |= burst->property("tail").toReal() > 0 && scale < .99;
        }
        if (lineEnd>=0 && shrinkEnd<0 && cards.first()->property("indexInQueue").toInt()!=0)
            shrinkEnd=elapsed.elapsed();
        if (links > maxBeams) {
            maxBeams = links;
            window->grabWindow().save(dir + "/active.png");
        }
        if (window->property("ends").toInt() == 0) return;
        observe.stop();
        const auto rate = window->property("sampledRate").toReal();
        const bool ok = (total > 20 ? rate > 1. : rate == 1.) &&
                        window->property("started").toInt() == 12 && window->property("shown").toInt() == 12 &&
                        window->property("ends").toInt() == 1 && maxBeams >= 3 && maxBeams <= 4 && intact &&
                        lineStart-popStart >= 340 && lineEnd-lineStart >= 730 && shrinkEnd-lineEnd >= 180 &&
                        starts.size() == 11 && sawPop && sawShrink;
        qInfo() << "started" << window->property("started") << "landed" << window->property("shown")
                << "ends" << window->property("ends") << "links" << maxBeams << "origins" << starts.size()
                << "pinned" << intact << "pop" << sawPop << "shrink" << sawShrink << "rate" << rate
                << "pop/beam/shrink ms" << lineStart-popStart << lineEnd-lineStart << shrinkEnd-lineEnd;
        QMetaObject::invokeMethod(window, "cancel");
        QTimer::singleShot(600, window, [window,ok] {
            QCoreApplication::exit(ok && window->property("ends").toInt() == 1 ? 0 : 1);
        });
    });
    observe.start(12);
    return app.exec();
}
