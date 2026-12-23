#pragma once
#include "Curve.h"
#include "Rational.h"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace montaduo {

struct SpeedValidation {
    bool ok{true};
    std::string code;
    std::string message;
};

inline constexpr double kMinAllowedSpeed = 0.01;  // 1%; 0% freeze rejected until confirmed
inline constexpr double kMaxAllowedSpeed = 2.0;   // 200%

// Exact double-precision conversion between source ticks and project frame grid.
inline double ticksToProjectFrameDouble(int64_t ticks, const Rational& timeBase, const Rational& projectRate) {
    if (timeBase.num <= 0 || timeBase.den <= 0 || projectRate.num <= 0 || projectRate.den <= 0) return 0.0;
    return static_cast<double>(ticks) * (static_cast<double>(timeBase.num) / static_cast<double>(timeBase.den)) *
           (static_cast<double>(projectRate.num) / static_cast<double>(projectRate.den));
}

inline int64_t projectFrameDoubleToTicks(double frame, const Rational& timeBase, const Rational& projectRate) {
    if (timeBase.num <= 0 || timeBase.den <= 0 || projectRate.num <= 0 || projectRate.den <= 0) return 0;
    const double ticks = frame * (static_cast<double>(timeBase.den) / static_cast<double>(timeBase.num)) *
                         (static_cast<double>(projectRate.den) / static_cast<double>(projectRate.num));
    return static_cast<int64_t>(std::llround(ticks));
}

SpeedValidation validateSpeedCurve(const SpeedCurve& curve);

// Evaluates speed v(u) for a SpeedCurve at source position u (project frame grid).
double evalSpeedCurveAtSource(const SpeedCurve& curve, double u);

// Subdivides a SpeedCurve at source position uSplit using De Casteljau so both halves keep identical shape.
std::pair<SpeedCurve, SpeedCurve> splitSpeedCurveAtSource(const SpeedCurve& curve, double uSplit);

// Unified mapping between clip-relative timeline position t and absolute source position u (project frame grid).
class SpeedMap {
public:
    SpeedMap() = default;
    SpeedMap(const std::optional<SpeedCurve>& curve, double sourceStartFrame, double sourceEndFrame);

    bool isIdentity() const { return identity_; }
    double sourceStart() const { return sourceStart_; }
    double sourceEnd() const { return sourceEnd_; }

    double speedAtSource(double u) const;
    double speedAtTimeline(double t) const;
    bool isHoldAtTimeline(double t) const;
    double timelineAtSource(double u) const;
    double sourceAtTimeline(double t) const;

    double totalTimelineFrames() const { return totalTimeline_; }
    int64_t roundedDuration() const;

    // For "keep" durationMode: find sourceEnd >= sourceStart such that T(sourceEnd) == fixedTimelineFrames.
    // Returns std::nullopt if required sourceEnd exceeds maxAssetSourceFrame.
    static std::optional<double> solveSourceEndForDuration(const std::optional<SpeedCurve>& curve,
                                                           double sourceStartFrame,
                                                           double fixedTimelineFrames,
                                                           double maxAssetSourceFrame);

private:
    struct Sample {
        double u{0.0};
        double t{0.0};
    };
    struct HoldSpan {
        double tBegin{0.0};
        double tEnd{0.0};
        double source{0.0};
    };

    bool identity_{true};
    double sourceStart_{0.0};
    double sourceEnd_{0.0};
    double totalTimeline_{0.0};
    SpeedCurve curve_{};
    std::vector<Sample> samples_;
    std::vector<HoldSpan> holds_;

    void buildTable(double maxU);
    void appendInterval(double a, double b, double& accumT);
};

}  // namespace montaduo
