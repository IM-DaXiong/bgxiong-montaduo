#include "SpeedMap.h"
#include <algorithm>
#include <cmath>

namespace montaduo {

namespace {

bool isSegmentConstant(const SpeedCurve& curve, size_t i) {
    const auto& a = curve.keys[i];
    const auto& b = curve.keys[i + 1];
    if (a.preset == "hold") return true;
    if (a.preset == "linear" && std::abs(a.speed - b.speed) < 1e-12) return true;
    return false;
}

double effectivePositiveSpeed(const SpeedCurve& curve, size_t idx) {
    if (curve.keys[idx].speed >= kMinAllowedSpeed) {
        return std::clamp(curve.keys[idx].speed, kMinAllowedSpeed, kMaxAllowedSpeed);
    }
    for (size_t i = idx; i > 0; --i) {
        if (curve.keys[i - 1].speed >= kMinAllowedSpeed) {
            return std::clamp(curve.keys[i - 1].speed, kMinAllowedSpeed, kMaxAllowedSpeed);
        }
    }
    for (size_t i = idx + 1; i < curve.keys.size(); ++i) {
        if (curve.keys[i].speed >= kMinAllowedSpeed) {
            return std::clamp(curve.keys[i].speed, kMinAllowedSpeed, kMaxAllowedSpeed);
        }
    }
    return 1.0;
}

double evalSegmentSpeed(const SpeedCurve& curve, size_t idx, double u) {
    const auto& a = curve.keys[idx];
    const auto& b = curve.keys[idx + 1];
    const double va = effectivePositiveSpeed(curve, idx);
    const double vb = effectivePositiveSpeed(curve, idx + 1);
    if (u <= a.source) return va;
    if (u >= b.source) return vb;
    if (a.preset == "hold") return va;

    const double du = b.source - a.source;
    const double dv = vb - va;
    if (a.preset == "linear" || std::abs(dv) < 1e-12) {
        const double frac = (u - a.source) / du;
        return std::clamp(va + dv * frac, kMinAllowedSpeed, kMaxAllowedSpeed);
    }

    BezierHandle outH = a.outHandle;
    BezierHandle inH = b.inHandle;
    if (a.preset != "custom" || a.speed < kMinAllowedSpeed || b.speed < kMinAllowedSpeed) {
        computePresetHandles(du, dv, a.preset == "custom" ? "linear" : a.preset, outH, inH);
    }
    const double x1 = a.source + std::clamp(outH.du, 0.0, du);
    const double y1 = va + outH.dv;
    const double x2 = b.source + std::clamp(inH.du, -du, 0.0);
    const double y2 = vb + inH.dv;

    const auto res = evalCubicBezierAtX(a.source, va, x1, y1, x2, y2, b.source, vb, u);
    return std::clamp(res.y, kMinAllowedSpeed, kMaxAllowedSpeed);
}

}  // namespace

SpeedValidation validateSpeedCurve(const SpeedCurve& curve) {
    if (curve.durationMode != "ripple" && curve.durationMode != "keep") {
        return {false, "INVALID_DURATION_MODE", "durationMode must be 'ripple' or 'keep'"};
    }
    if (curve.durationMode == "keep" && curve.fixedDuration < 0) {
        return {false, "INVALID_FIXED_DURATION", "fixedDuration must be non-negative"};
    }
    for (size_t i = 0; i < curve.keys.size(); ++i) {
        const auto& k = curve.keys[i];
        if (!std::isfinite(k.source) || !std::isfinite(k.speed) || !std::isfinite(k.holdFrames)) {
            return {false, "INVALID_SPEED_KEY", "Speed key source, speed, and holdFrames must be finite numbers"};
        }
        if (k.holdFrames < 0.0 || k.holdFrames > 36000.0) {
            return {false, "INVALID_HOLD_DURATION", "定格时长 holdFrames 必须在 0 至 36000 帧之间"};
        }
        if (k.speed < 0.0) {
            return {false, "SPEED_OUT_OF_RANGE", "不支持负速度，请使用 0%（需指定定格时长）或 1% 至 200%"};
        }
        if (k.speed == 0.0) {
            if (k.holdFrames <= 0.0) {
                return {false, "ZERO_SPEED_UNSUPPORTED",
                        "0% 定格段必须指定大于 0 的定格时长（holdFrames）"};
            }
        } else if (k.speed < kMinAllowedSpeed || k.speed > kMaxAllowedSpeed) {
            return {false, "SPEED_OUT_OF_RANGE",
                    "速度必须在 1% 至 200%（0.01 至 2.0）之间，或 0% 配合 holdFrames > 0"};
        }
        if (!isValidCurvePreset(k.preset)) {
            return {false, "INVALID_CURVE_PRESET", "Unknown curve preset: " + k.preset};
        }
        if (!k.lastPreset.empty() && !isValidCurvePreset(k.lastPreset)) {
            return {false, "INVALID_CURVE_PRESET", "Unknown lastPreset: " + k.lastPreset};
        }
        if (!std::isfinite(k.outHandle.du) || !std::isfinite(k.outHandle.dv) ||
            !std::isfinite(k.inHandle.du) || !std::isfinite(k.inHandle.dv)) {
            return {false, "INVALID_HANDLE", "Bezier handles must be finite"};
        }
        if (i > 0 && k.source <= curve.keys[i - 1].source) {
            return {false, "NON_MONOTONIC_SPEED_KEYS", "Speed key source positions must strictly increase"};
        }
    }
    return {true, {}, {}};
}

double evalSpeedCurveAtSource(const SpeedCurve& curve, double u) {
    if (curve.keys.empty()) return 1.0;
    if (u <= curve.keys.front().source) {
        return effectivePositiveSpeed(curve, 0);
    }
    if (u >= curve.keys.back().source) {
        return effectivePositiveSpeed(curve, curve.keys.size() - 1);
    }
    auto it = std::upper_bound(curve.keys.begin(), curve.keys.end(), u,
                               [](double val, const SpeedKey& k) { return val < k.source; });
    const size_t idx = static_cast<size_t>(std::distance(curve.keys.begin(), it)) - 1;
    return evalSegmentSpeed(curve, idx, u);
}

std::pair<SpeedCurve, SpeedCurve> splitSpeedCurveAtSource(const SpeedCurve& curve, double uSplit) {
    SpeedCurve left = curve;
    SpeedCurve right = curve;
    left.keys.clear();
    right.keys.clear();
    if (curve.keys.empty()) return {left, right};

    const double eps = 1e-9;

    // Case 1: uSplit at or before first key
    if (uSplit <= curve.keys.front().source + eps) {
        if (uSplit < curve.keys.front().source - eps) {
            SpeedKey boundary = curve.keys.front();
            boundary.source = uSplit;
            boundary.preset = "linear";
            boundary.lastPreset = "linear";
            boundary.outHandle = {0.0, 0.0};
            boundary.inHandle = {0.0, 0.0};
            left.keys.push_back(boundary);
        } else {
            left.keys.push_back(curve.keys.front());
        }
        right.keys = curve.keys;
        return {left, right};
    }

    // Case 2: uSplit at or after last key
    if (uSplit >= curve.keys.back().source - eps) {
        left.keys = curve.keys;
        if (uSplit > curve.keys.back().source + eps) {
            SpeedKey boundary = curve.keys.back();
            boundary.source = uSplit;
            boundary.preset = "linear";
            boundary.lastPreset = "linear";
            boundary.outHandle = {0.0, 0.0};
            boundary.inHandle = {0.0, 0.0};
            right.keys.push_back(boundary);
        } else {
            right.keys.push_back(curve.keys.back());
        }
        return {left, right};
    }

    // Case 3: uSplit lands exactly on an existing key
    for (size_t i = 0; i < curve.keys.size(); ++i) {
        if (std::abs(curve.keys[i].source - uSplit) <= eps) {
            left.keys.assign(curve.keys.begin(), curve.keys.begin() + static_cast<ptrdiff_t>(i + 1));
            right.keys.assign(curve.keys.begin() + static_cast<ptrdiff_t>(i), curve.keys.end());
            return {left, right};
        }
    }

    // Case 4: uSplit strictly inside segment [idx -> idx+1]
    auto it = std::upper_bound(curve.keys.begin(), curve.keys.end(), uSplit,
                               [](double val, const SpeedKey& k) { return val < k.source; });
    const size_t idx = static_cast<size_t>(std::distance(curve.keys.begin(), it)) - 1;
    const SpeedKey& a = curve.keys[idx];
    const SpeedKey& b = curve.keys[idx + 1];

    left.keys.assign(curve.keys.begin(), curve.keys.begin() + static_cast<ptrdiff_t>(idx + 1));
    right.keys.assign(curve.keys.begin() + static_cast<ptrdiff_t>(idx + 1), curve.keys.end());

    if (a.preset == "hold") {
        SpeedKey midLeft = a;
        midLeft.source = uSplit;
        midLeft.speed = a.speed;
        midLeft.preset = "linear";
        midLeft.lastPreset = "linear";
        midLeft.outHandle = {0.0, 0.0};
        midLeft.inHandle = {0.0, 0.0};

        SpeedKey midRight = midLeft;
        midRight.preset = "hold";
        midRight.lastPreset = "hold";

        left.keys.push_back(midLeft);
        right.keys.insert(right.keys.begin(), midRight);
        return {left, right};
    }

    const double du = b.source - a.source;
    const double dv = b.speed - a.speed;
    BezierHandle outH = a.outHandle;
    BezierHandle inH = b.inHandle;
    if (a.preset != "custom") {
        computePresetHandles(du, dv, a.preset, outH, inH);
    }

    const double x0 = a.source, y0 = a.speed;
    const double x1 = a.source + std::clamp(outH.du, 0.0, du), y1 = a.speed + outH.dv;
    const double x2 = b.source + std::clamp(inH.du, -du, 0.0), y2 = b.speed + inH.dv;
    const double x3 = b.source, y3 = b.speed;

    const auto eval = evalCubicBezierAtX(x0, y0, x1, y1, x2, y2, x3, y3, uSplit);
    const double s = eval.s;
    const double u = 1.0 - s;

    // De Casteljau subdivision
    const double q0x = u * x0 + s * x1, q0y = u * y0 + s * y1;
    const double q1x = u * x1 + s * x2, q1y = u * y1 + s * y2;
    const double q2x = u * x2 + s * x3, q2y = u * y2 + s * y3;

    const double r0x = u * q0x + s * q1x, r0y = u * q0y + s * q1y;
    const double r1x = u * q1x + s * q2x, r1y = u * q1y + s * q2y;

    const double mx = u * r0x + s * r1x;
    const double my = std::clamp(u * r0y + s * r1y, kMinAllowedSpeed, kMaxAllowedSpeed);

    // Update left segment [a -> mid]
    left.keys.back().outHandle = {q0x - x0, q0y - y0};
    left.keys.back().preset = (a.preset == "linear") ? "linear" : "custom";
    if (left.keys.back().lastPreset.empty()) left.keys.back().lastPreset = a.lastPreset;

    SpeedKey midLeft;
    midLeft.source = mx;
    midLeft.speed = my;
    midLeft.preset = "linear";
    midLeft.lastPreset = "linear";
    midLeft.inHandle = {r0x - mx, r0y - my};
    left.keys.push_back(midLeft);

    // Update right segment [mid -> b]
    SpeedKey midRight;
    midRight.source = mx;
    midRight.speed = my;
    midRight.preset = (a.preset == "linear") ? "linear" : "custom";
    midRight.lastPreset = a.lastPreset.empty() ? "linear" : a.lastPreset;
    midRight.outHandle = {r1x - mx, r1y - my};

    right.keys.front().inHandle = {q2x - x3, q2y - y3};
    right.keys.insert(right.keys.begin(), midRight);

    return {left, right};
}

SpeedMap::SpeedMap(const std::optional<SpeedCurve>& curve, double sourceStartFrame, double sourceEndFrame)
    : sourceStart_(sourceStartFrame), sourceEnd_(std::max(sourceStartFrame, sourceEndFrame)) {
    if (!curve || curve->keys.empty()) {
        identity_ = true;
        totalTimeline_ = std::max(0.0, sourceEnd_ - sourceStart_);
        return;
    }
    identity_ = false;
    curve_ = *curve;
    buildTable(sourceEnd_);
    totalTimeline_ = samples_.empty() ? 0.0 : samples_.back().t;
}

void SpeedMap::appendInterval(double a, double b, double& accumT) {
    if (b <= a + 1e-12) return;

    // Check if interval [a, b] lies in a constant-speed region
    const double mid = 0.5 * (a + b);
    bool constant = false;
    if (mid <= curve_.keys.front().source || mid >= curve_.keys.back().source) {
        constant = true;
    } else {
        auto it = std::upper_bound(curve_.keys.begin(), curve_.keys.end(), mid,
                                   [](double val, const SpeedKey& k) { return val < k.source; });
        const size_t idx = static_cast<size_t>(std::distance(curve_.keys.begin(), it)) - 1;
        if (isSegmentConstant(curve_, idx)) constant = true;
    }

    if (constant) {
        const double v = evalSpeedCurveAtSource(curve_, mid);
        accumT += (b - a) / v;
        samples_.push_back({b, accumT});
        return;
    }

    // Smooth or linear-varying segment: adaptive Simpson integration
    const int n = std::clamp(static_cast<int>(std::ceil((b - a) * 2.0)), 64, 512);
    const double h = (b - a) / static_cast<double>(n);
    double u0 = a;
    double v0 = evalSpeedCurveAtSource(curve_, u0);
    for (int i = 0; i < n; ++i) {
        const double u1 = (i + 1 == n) ? b : (a + h * static_cast<double>(i + 1));
        const double um = 0.5 * (u0 + u1);
        const double vm = evalSpeedCurveAtSource(curve_, um);
        const double v1 = evalSpeedCurveAtSource(curve_, u1);
        accumT += ((u1 - u0) / 6.0) * (1.0 / v0 + 4.0 / vm + 1.0 / v1);
        samples_.push_back({u1, accumT});
        u0 = u1;
        v0 = v1;
    }
}

void SpeedMap::buildTable(double maxU) {
    samples_.clear();
    holds_.clear();
    samples_.push_back({sourceStart_, 0.0});
    if (maxU < sourceStart_) return;

    auto holdFramesAt = [&](double u) -> double {
        for (const auto& k : curve_.keys) {
            if (std::abs(k.source - u) <= 1e-9 && k.holdFrames > 0.0) return k.holdFrames;
        }
        return 0.0;
    };

    std::vector<double> breaks;
    breaks.push_back(sourceStart_);
    for (const auto& k : curve_.keys) {
        if (k.source > sourceStart_ + 1e-12 && k.source < maxU - 1e-12) {
            breaks.push_back(k.source);
        }
    }
    if (maxU > sourceStart_ + 1e-12) breaks.push_back(maxU);

    double accumT = 0.0;
    if (const double h0 = holdFramesAt(sourceStart_); h0 > 0.0) {
        holds_.push_back({accumT, accumT + h0, sourceStart_});
        accumT += h0;
        samples_.push_back({sourceStart_, accumT});
    }
    for (size_t i = 0; i + 1 < breaks.size(); ++i) {
        appendInterval(breaks[i], breaks[i + 1], accumT);
        if (const double hk = holdFramesAt(breaks[i + 1]); hk > 0.0) {
            holds_.push_back({accumT, accumT + hk, breaks[i + 1]});
            accumT += hk;
            samples_.push_back({breaks[i + 1], accumT});
        }
    }
}

double SpeedMap::speedAtSource(double u) const {
    if (identity_) return 1.0;
    return evalSpeedCurveAtSource(curve_, u);
}

bool SpeedMap::isHoldAtTimeline(double t) const {
    for (const auto& h : holds_) {
        if (t >= h.tBegin - 1e-9 && t < h.tEnd - 1e-9) return true;
    }
    return false;
}

double SpeedMap::speedAtTimeline(double t) const {
    if (identity_) return 1.0;
    if (isHoldAtTimeline(t)) return 0.0;
    return evalSpeedCurveAtSource(curve_, sourceAtTimeline(t));
}

double SpeedMap::timelineAtSource(double u) const {
    if (identity_) return u - sourceStart_;
    if (samples_.empty()) return 0.0;
    if (u <= samples_.front().u) {
        const double v = speedAtSource(samples_.front().u);
        return samples_.front().t + (u - samples_.front().u) / v;
    }
    if (u >= samples_.back().u) {
        const double v = speedAtSource(samples_.back().u);
        return samples_.back().t + (u - samples_.back().u) / v;
    }
    auto it = std::upper_bound(samples_.begin(), samples_.end(), u,
                               [](double val, const Sample& s) { return val < s.u; });
    const auto& s1 = *it;
    const auto& s0 = *std::prev(it);
    const double du = s1.u - s0.u;
    if (du <= 1e-12) return s0.t;
    const double frac = (u - s0.u) / du;
    return s0.t + (s1.t - s0.t) * frac;
}

double SpeedMap::sourceAtTimeline(double t) const {
    if (identity_) return sourceStart_ + t;
    if (samples_.empty()) return sourceStart_;
    if (t <= samples_.front().t) {
        const double v = speedAtSource(samples_.front().u);
        return samples_.front().u + (t - samples_.front().t) * v;
    }
    if (t >= samples_.back().t) {
        const double v = speedAtSource(samples_.back().u);
        return samples_.back().u + (t - samples_.back().t) * v;
    }
    auto it = std::upper_bound(samples_.begin(), samples_.end(), t,
                               [](double val, const Sample& s) { return val < s.t; });
    const auto& s1 = *it;
    const auto& s0 = *std::prev(it);
    const double dt = s1.t - s0.t;
    if (dt <= 1e-12) return s0.u;
    const double frac = (t - s0.t) / dt;
    return s0.u + (s1.u - s0.u) * frac;
}

int64_t SpeedMap::roundedDuration() const {
    return std::max<int64_t>(1, static_cast<int64_t>(std::llround(totalTimeline_)));
}

std::optional<double> SpeedMap::solveSourceEndForDuration(const std::optional<SpeedCurve>& curve,
                                                          double sourceStartFrame,
                                                          double fixedTimelineFrames,
                                                          double maxAssetSourceFrame) {
    if (fixedTimelineFrames <= 0.0 || maxAssetSourceFrame <= sourceStartFrame) return std::nullopt;
    SpeedMap fullMap(curve, sourceStartFrame, maxAssetSourceFrame);
    if (fullMap.totalTimelineFrames() + 1e-6 < fixedTimelineFrames) {
        return std::nullopt;
    }
    const double u = fullMap.sourceAtTimeline(fixedTimelineFrames);
    if (u > maxAssetSourceFrame + 1e-6) return std::nullopt;
    return std::clamp(u, sourceStartFrame, maxAssetSourceFrame);
}

}  // namespace montaduo
