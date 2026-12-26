#include "MotionFlow.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPainterPath>
#include <QRandomGenerator>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace {
constexpr auto tau = 2 * std::numbers::pi_v<qreal>;

QVariantMap loadSettings() {
    QFile file(QCoreApplication::applicationDirPath() + "/motion-flow.json");
    if (!file.open(QIODevice::ReadOnly) || file.size() > 16384) {
        qWarning() << "[motion-flow] Cannot read" << file.fileName() << file.errorString();
        return {};
    }
    const auto object = QJsonDocument::fromJson(file.readAll()).object();
    struct Limit { const char *name; qreal min; qreal max; };
    static constexpr Limit limits[] = {
        {"minParticles", 1, 4096}, {"maxParticles", 1, 4096}, {"particlesPerAsset", 1, 512},
        {"rotationRadiansPerSecond", .01, 12}, {"cardWidthRatio", .1, .35},
        {"overshoot", 0, .4}, {"intervalMs", 40, 3000}, {"popMs", 40, 3000},
        {"normalThroughItems", 1, 100000}, {"fastAtItems", 2, 100001}, {"maxPlaybackRate", 1, 3},
        {"beamMs", 60, 3000}, {"shrinkMs", 40, 3000}, {"beamWidth", .5, 10},
        {"beamBend", 0, .5},
    };
    for (const auto &[name, min, max] : limits) {
        const auto value = object.value(name);
        if (!value.isDouble() || value.toDouble() < min || value.toDouble() > max) {
            qWarning() << "[motion-flow] Invalid timing or geometry:" << name;
            return {};
        }
    }
    if (object["minParticles"].toDouble() > object["maxParticles"].toDouble()) {
        qWarning() << "[motion-flow] Particle bounds reversed";
        return {};
    }
    if (object["normalThroughItems"].toDouble() >= object["fastAtItems"].toDouble()) {
        qWarning() << "[motion-flow] Invalid batch speed range";
        return {};
    }
    for (auto key : {"videoColor", "audioColor", "captionColor"}) {
        if (!QColor::isValidColorName(object.value(key).toString())) {
            qWarning() << "[motion-flow] Invalid color:" << key;
            return {};
        }
    }
    return object.toVariantMap();
}

QColor withAlpha(QColor c, qreal alpha) {
    c.setAlphaF(static_cast<float>(alpha));
    return c;
}

void glow(QPainter &p, QPointF center, qreal radius, const QColor &color) {
    QRadialGradient gradient(center, radius);
    gradient.setColorAt(0, color);
    gradient.setColorAt(1, withAlpha(color, 0));
    p.setBrush(gradient);
    p.drawEllipse(center, radius, radius);
}

// Blend both dim halos before quantising. A stable sub-level threshold breaks
// up contours without changing the grain from frame to frame.
QImage makeBackdrop(QSize size, QColor matte, QColor warm, QColor cool) {
    QImage image(size, QImage::Format_RGB32);
    const float radius = std::min(size.width() * .38f, size.height() * .59f);
    const auto halo = [](float x, float y, float radius) {
        const float t = std::max(0.f, 1.f - std::sqrt(x*x + y*y) / radius);
        return .13f * t*t * (3.f - 2.f*t);
    };
    for (int y=0; y<size.height(); ++y) {
        auto *row = reinterpret_cast<QRgb*>(image.scanLine(y));
        const float dy = (y + .5f - size.height() * .5f) / radius;
        for (int x=0; x<size.width(); ++x) {
            const float dx = (x + .5f - size.width() * .5f) / radius;
            const float a = halo(dx,dy,1.48f);
            const float b = halo(dx+.5f,dy+.16f,.73f);
            const float seed = x*.06711056f + y*.00583715f;
            const float noise = 52.982f * (seed-std::floor(seed));
            const float threshold = noise-std::floor(noise);
            const auto blend = [=](int base, int first, int second) {
                const float mixed = base + a*(first-base);
                return std::clamp(int(mixed + b*(second-mixed) + threshold),0,255);
            };
            row[x] = qRgb(blend(matte.red(),warm.red(),cool.red()),
                          blend(matte.green(),warm.green(),cool.green()),
                          blend(matte.blue(),warm.blue(),cool.blue()));
        }
    }
    return image;
}
} // namespace

MotionFlow::MotionFlow(QQuickItem *parent) : QQuickPaintedItem(parent) {
    setOpaquePainting(true);
}

QVariantMap MotionFlow::configure(int count, const QColor &accent) {
    settings_ = loadSettings();
    backdrop_ = {};
    particles_.clear();
    anchors_.clear();
    accent_ = accent;
    angle_ = 0;
    setAssetCount(count);
    return settings_;
}

void MotionFlow::setAssetCount(int count) {
    if (settings_.isEmpty()) return;
    const auto amount = std::clamp(count * settings_.value("particlesPerAsset").toDouble(),
                                  settings_.value("minParticles").toDouble(),
                                  settings_.value("maxParticles").toDouble());
    auto random = [] { return QRandomGenerator::global()->generateDouble(); };
    particles_.resize(std::min(particles_.size(), static_cast<size_t>(amount)));
    while (particles_.size() < static_cast<size_t>(amount)) {
        const auto spread = (random() + random() + random() - 1.5) * (random() < .2 ? .46 : .18);
        particles_.push_back({random() * tau, .8 + random() * .4, spread, .38 + random() * 1.08});
    }
    update();
}

void MotionFlow::advance(qreal milliseconds) {
    angle_ += milliseconds * settings_.value("rotationRadiansPerSecond").toDouble() / 1000;
    update();
}

// Render and spawn from exactly the same tilted, pulsing orbit.
QPointF MotionFlow::position(const Particle &particle, qreal offset) const {
    const qreal phase = particle.phase + angle_ * particle.speed + offset;
    const qreal distance = .85 + particle.spread + .092 * std::cos(phase * 2 - angle_ * 1.3);
    const qreal x = distance * std::cos(phase);
    const qreal y = distance * std::sin(phase) * (.55 + particle.spread * .25)
                  + .048 * std::cos(phase * 3 + angle_);
    return {.945 * x + .326 * y, -.326 * x + .945 * y};
}

QPointF MotionFlow::pickAnchor() {
    const qreal w = width(), h = height();
    const qreal r = std::min(w * .38, h * .59);
    if (particles_.empty() || r <= 0) return {};
    // Positions stay pinned throughout a burst, even as the field rotates.
    // Maximise clearance from the most recent cards, without quantised slots.
    const qreal span = std::min(w * settings_.value("cardWidthRatio").toDouble(), h * .42);
    const qreal padding = span * (1 + settings_.value("overshoot").toDouble()) * .54;
    QPointF best;
    qreal score = -1;
    for (int i = 0; i < 64; ++i) {
        const auto index = QRandomGenerator::global()->bounded(static_cast<int>(particles_.size()));
        const QPointF p = QPointF(w / 2, h / 2) + position(particles_[index]) * r;
        if (p.x() < padding || p.x() > w - padding || p.y() < padding * .58 || p.y() > h - padding * .58)
            continue;
        const QPointF normalized(p.x() / w, p.y() / h);
        qreal distance = 2 * span;
        for (const auto &recent : anchors_) {
            const auto gap = normalized - recent;
            distance = std::min(distance, std::hypot(gap.x() * w, gap.y() * h * 1.56));
        }
        if (distance > score) {
            score = distance;
            best = normalized;
        }
        if (score > span * 1.2) break;
    }
    if (score < 0) return {};
    anchors_.prepend(best);
    if (anchors_.size() > 5) anchors_.removeLast();
    return best;
}

void MotionFlow::paint(QPainter *p) {
    const qreal r = std::min(width() * .38, height() * .59);
    if (r <= 0 || particles_.empty()) return;
    const auto transform = p->deviceTransform();
    const QSize pixels(qCeil(width()*transform.m11()),qCeil(height()*transform.m22()));
    if (pixels.isEmpty()) return;
    if (backdrop_.size()!=pixels || matte_!=fillColor()) {
        matte_ = fillColor();
        backdrop_ = makeBackdrop(pixels,matte_,accent_,QColor(settings_.value("videoColor").toString()));
    }
    p->drawImage(boundingRect(),backdrop_);
    p->setRenderHint(QPainter::Antialiasing);
    p->translate(width() / 2, height() / 2);
    p->setPen(Qt::NoPen);

    const auto light = accent_.lighter(154);
    // Short, fine paths leave an orbital wake without a separate blur pass.
    p->setBrush(Qt::NoBrush);
    for (int j = 0; j < 6; ++j) {
        const Particle orbit{j * tau / 6, 1.18, .036 * (j - 2.5), 1};
        const auto head = position(orbit) * r;
        const auto end = position(orbit, -1.72) * r;
        QLinearGradient wake(head, end);
        wake.setColorAt(0, withAlpha(light, .55));
        wake.setColorAt(1, withAlpha(accent_, 0));
        p->setPen(QPen(QBrush(wake), .83));
        QPainterPath trail(head);
        for (int k = 1; k <= 48; ++k)
            trail.lineTo(position(orbit, -1.72 * k / 48) * r);
        p->drawPath(trail);
    }
    p->setPen(Qt::NoPen);
    int i = 0;
    for (const auto &star : particles_) {
        const auto point = position(star) * r;
        const qreal sparkle = .62 + .32 * std::sin(angle_ * 3 + star.phase * 6);
        const QColor color = withAlpha((i % 3) ? accent_ : light, sparkle);
        if (i % 8 == 0) {
            p->setPen(QPen(color, star.radius * .74, Qt::SolidLine, Qt::RoundCap));
            p->drawLine(point, position(star, -.015 - star.radius * .025) * r);
            p->setPen(Qt::NoPen);
        } else {
            if (i % 27 == 0) glow(*p, point, star.radius * 6.5, withAlpha(accent_, .46));
            p->setBrush(color);
            p->drawEllipse(point, star.radius, star.radius);
        }
        ++i;
    }
    for (int j = 0; j < 3; ++j) {
        const Particle spark{j * tau / 3, 1.32, 0, 2};
        const auto point = position(spark) * r;
        glow(*p, point, 23, withAlpha(accent_, .57));
        glow(*p, point, 7, light);
        p->setBrush(light);
        p->drawEllipse(point, 2, 2);
    }
}
