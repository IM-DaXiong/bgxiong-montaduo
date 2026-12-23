#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace montaduo {

struct BezierHandle {
    double du{0.0};  // Horizontal offset relative to keyframe (project frame grid)
    double dv{0.0};  // Vertical offset (speed multiplier or property units)
    friend bool operator==(const BezierHandle&, const BezierHandle&) = default;
};

enum class CurvePreset { Linear, EaseIn, EaseOut, EaseInOut, Hold, Custom };

inline std::string curvePresetToString(CurvePreset p) {
    switch (p) {
        case CurvePreset::Linear: return "linear";
        case CurvePreset::EaseIn: return "easeIn";
        case CurvePreset::EaseOut: return "easeOut";
        case CurvePreset::EaseInOut: return "easeInOut";
        case CurvePreset::Hold: return "hold";
        case CurvePreset::Custom: return "custom";
    }
    return "linear";
}

inline bool isValidCurvePreset(const std::string& s) {
    return s == "linear" || s == "easeIn" || s == "easeOut" ||
           s == "easeInOut" || s == "hold" || s == "custom";
}

inline CurvePreset curvePresetFromString(const std::string& s) {
    if (s == "easeIn") return CurvePreset::EaseIn;
    if (s == "easeOut") return CurvePreset::EaseOut;
    if (s == "easeInOut" || s == "smooth") return CurvePreset::EaseInOut;
    if (s == "hold") return CurvePreset::Hold;
    if (s == "custom") return CurvePreset::Custom;
    return CurvePreset::Linear;
}

inline void computePresetHandles(double du, double dv, const std::string& preset,
                                 BezierHandle& outHandle, BezierHandle& inHandle) {
    if (du <= 0.0) {
        outHandle = {0.0, 0.0};
        inHandle = {0.0, 0.0};
        return;
    }
    const double third = du / 3.0;
    if (preset == "easeIn") {
        outHandle = {third, 0.0};
        inHandle = {0.0, 0.0};
    } else if (preset == "easeOut") {
        outHandle = {0.0, 0.0};
        inHandle = {-third, 0.0};
    } else if (preset == "easeInOut") {
        outHandle = {third, 0.0};
        inHandle = {-third, 0.0};
    } else if (preset == "hold") {
        outHandle = {0.0, 0.0};
        inHandle = {0.0, 0.0};
    } else {
        // linear (or default)
        outHandle = {third, dv / 3.0};
        inHandle = {-third, -dv / 3.0};
    }
}

struct CubicEvalResult {
    double s{0.0};
    double y{0.0};
};

// Evaluates a 2D cubic Bezier (x0,y0)-(x1,y1)-(x2,y2)-(x3,y3) at given x in [x0, x3].
// Control points x1, x2 are clamped into [x0, x3] so x(s) is monotonically non-decreasing.
inline CubicEvalResult evalCubicBezierAtX(double x0, double y0,
                                          double x1, double y1,
                                          double x2, double y2,
                                          double x3, double y3,
                                          double x) {
    const double dx = x3 - x0;
    if (dx <= 1e-12 || x <= x0) return {0.0, y0};
    if (x >= x3) return {1.0, y3};

    const double xn = (x - x0) / dx;
    const double cx1 = std::clamp((x1 - x0) / dx, 0.0, 1.0);
    const double cx2 = std::clamp((x2 - x0) / dx, 0.0, 1.0);

    auto evalX = [cx1, cx2](double s) {
        const double u = 1.0 - s;
        return 3.0 * u * u * s * cx1 + 3.0 * u * s * s * cx2 + s * s * s;
    };
    auto evalDX = [cx1, cx2](double s) {
        const double u = 1.0 - s;
        return 3.0 * u * u * cx1 + 6.0 * u * s * (cx2 - cx1) + 3.0 * s * s * (1.0 - cx2);
    };

    double lo = 0.0, hi = 1.0;
    double s = xn;
    for (int iter = 0; iter < 24; ++iter) {
        const double fx = evalX(s) - xn;
        if (std::abs(fx) < 1e-12) break;
        if (fx < 0.0) lo = s;
        else hi = s;
        const double dfx = evalDX(s);
        double next = (std::abs(dfx) > 1e-12) ? (s - fx / dfx) : 0.5 * (lo + hi);
        if (next <= lo || next >= hi) next = 0.5 * (lo + hi);
        if (std::abs(next - s) < 1e-13) {
            s = next;
            break;
        }
        s = next;
    }

    const double u = 1.0 - s;
    const double y = u * u * u * y0 + 3.0 * u * u * s * y1 + 3.0 * u * s * s * y2 + s * s * s * y3;
    return {s, y};
}

struct SpeedKey {
    double source{0.0};               // Source position on project frame grid
    double speed{1.0};                // Multiplier, 1.0 = 100%; 0.0 = freeze/hold when holdFrames > 0
    std::string preset{"linear"};     // Segment preset (this key -> next key)
    std::string lastPreset{"linear"}; // Last selected non-custom preset for "restore preset"
    BezierHandle outHandle{};         // Outgoing handle of this key
    BezierHandle inHandle{};          // Incoming handle of this key (from previous segment)
    double holdFrames{0.0};           // Explicit freeze duration in project frames when speed == 0
    friend bool operator==(const SpeedKey&, const SpeedKey&) = default;
};

struct SpeedCurve {
    std::vector<SpeedKey> keys;           // Strictly increasing in source
    std::string durationMode{"ripple"};   // "ripple" | "keep"
    bool preservePitch{true};             // User-selectable pitch preservation (default true)
    int64_t fixedDuration{0};             // Used when durationMode == "keep"
    friend bool operator==(const SpeedCurve&, const SpeedCurve&) = default;
};

// Apply a preset to segment [segIndex -> segIndex+1], updating preset, lastPreset, and handles.
inline bool applySegmentPreset(SpeedCurve& curve, size_t segIndex, const std::string& preset) {
    if (segIndex + 1 >= curve.keys.size() || !isValidCurvePreset(preset)) return false;
    auto& a = curve.keys[segIndex];
    auto& b = curve.keys[segIndex + 1];
    const double du = b.source - a.source;
    const double dv = b.speed - a.speed;
    a.preset = preset;
    if (preset != "custom") {
        a.lastPreset = preset;
        computePresetHandles(du, dv, preset, a.outHandle, b.inHandle);
    }
    return true;
}

// Restore segment [segIndex -> segIndex+1] back to its lastPreset without changing key positions or speeds.
inline bool restoreSegmentPreset(SpeedCurve& curve, size_t segIndex) {
    if (segIndex + 1 >= curve.keys.size()) return false;
    auto& a = curve.keys[segIndex];
    auto& b = curve.keys[segIndex + 1];
    const std::string target = (a.lastPreset.empty() || a.lastPreset == "custom" || !isValidCurvePreset(a.lastPreset))
                                   ? "linear"
                                   : a.lastPreset;
    a.preset = target;
    a.lastPreset = target;
    computePresetHandles(b.source - a.source, b.speed - a.speed, target, a.outHandle, b.inHandle);
    return true;
}

// Build slow-motion template curves ("middle", "start", "end") over [sourceStart, sourceEnd].
inline SpeedCurve makeSlowMoTemplate(double sourceStart, double sourceEnd,
                                     double slowSpeed, const std::string& kind,
                                     const std::string& durationMode = "ripple",
                                     bool preservePitch = true) {
    SpeedCurve curve;
    curve.durationMode = (durationMode == "keep") ? "keep" : "ripple";
    curve.preservePitch = preservePitch;
    const double span = std::max(1.0, sourceEnd - sourceStart);
    const double vSlow = std::clamp(slowSpeed, 0.05, 1.0);

    auto addKey = [&](double frac, double spd, const std::string& preset) {
        SpeedKey k;
        k.source = sourceStart + span * frac;
        k.speed = spd;
        k.preset = preset;
        k.lastPreset = (preset == "custom") ? "linear" : preset;
        curve.keys.push_back(k);
    };

    if (kind == "start") {
        // Start slow, ramp back to 100%
        addKey(0.0, vSlow, "linear");
        addKey(0.30, vSlow, "easeInOut");
        addKey(0.45, 1.0, "linear");
    } else if (kind == "end") {
        // Stay 100%, ramp down to slow near end
        addKey(0.55, 1.0, "easeInOut");
        addKey(0.70, vSlow, "linear");
        addKey(1.0, vSlow, "linear");
    } else {
        // "middle": 4 keyframes (start decel, enter slow, end slow, restore 100%)
        addKey(0.20, 1.0, "easeInOut");
        addKey(0.30, vSlow, "linear");
        addKey(0.70, vSlow, "easeInOut");
        addKey(0.80, 1.0, "linear");
    }

    for (size_t i = 0; i + 1 < curve.keys.size(); ++i) {
        applySegmentPreset(curve, i, curve.keys[i].preset);
    }
    return curve;
}

}  // namespace montaduo
