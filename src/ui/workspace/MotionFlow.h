#pragma once

#include <QQuickPaintedItem>
#include <QImage>
#include <QtQml/qqmlregistration.h>
#include <QVariantMap>
#include <vector>

// All coordinates live in the source monitor. No project, media or model access.
class MotionFlow : public QQuickPaintedItem {
    Q_OBJECT
    QML_ELEMENT
public:
    explicit MotionFlow(QQuickItem *parent = nullptr);
    Q_INVOKABLE QVariantMap configure(int count, const QColor &accent);
    Q_INVOKABLE void setAssetCount(int count);
    Q_INVOKABLE void advance(qreal milliseconds);
    Q_INVOKABLE QPointF pickAnchor();
    void paint(QPainter *painter) override;

private:
    struct Particle {
        qreal phase, speed, spread, radius;
    };
    QPointF position(const Particle &particle, qreal offset = 0) const;
    std::vector<Particle> particles_;
    QList<QPointF> anchors_;
    QVariantMap settings_;
    QColor accent_;
    QImage backdrop_;
    QColor matte_;
    qreal angle_ = 0;
};
