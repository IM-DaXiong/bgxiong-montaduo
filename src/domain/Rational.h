#pragma once
#include <cstdint>
#include <compare>
#include <numeric>
#include <stdexcept>
#include <vector>
#include <string>
#include "IntMath.h"

namespace montaduo {

struct Rational {
    int64_t num{1};
    int64_t den{1};

    static int64_t gcd(int64_t a, int64_t b) {
        if (a < 0) a = -a;
        if (b < 0) b = -b;
        return std::gcd(a, b);
    }

    static Rational reduced(int64_t n, int64_t d) {
        if (d == 0) throw std::invalid_argument("Rational denominator must not be 0");
        if (n == 0) return {0, 1};
        if (d < 0) {
            n = -n;
            d = -d;
        }
        const auto g = gcd(n, d);
        return {n / g, d / g};
    }

    Rational reduced() const { return reduced(num, den); }

    double toDouble() const { return den == 0 ? 0.0 : static_cast<double>(num) / static_cast<double>(den); }

    std::string toString() const { return std::to_string(num) + "/" + std::to_string(den); }

    friend bool operator==(const Rational& a, const Rational& b) {
        const auto ra = a.reduced();
        const auto rb = b.reduced();
        return ra.num == rb.num && ra.den == rb.den;
    }

    friend std::strong_ordering operator<=>(const Rational& a, const Rational& b) {
        const auto ra = a.reduced();
        const auto rb = b.reduced();
        const auto left = ra.num * rb.den;
        const auto right = rb.num * ra.den;
        if (left < right) return std::strong_ordering::less;
        if (left > right) return std::strong_ordering::greater;
        return std::strong_ordering::equal;
    }
};

// Canonical first-release rates listed in the storage spec.
inline bool isSupportedProjectRate(const Rational& rate) {
    const auto r = rate.reduced();
    return r == Rational{24, 1} || r == Rational{25, 1} || r == Rational{30, 1} ||
           r == Rational{24000, 1001} || r == Rational{30000, 1001};
}

// Convert a source tick in `timeBase` to an integer project frame by rounding half away from zero
// after mapping through exact rationals. Used only at the media adapter boundary.
inline int64_t ticksToProjectFrame(int64_t ticks, const Rational& timeBase, const Rational& projectRate) {
    if (timeBase.num <= 0 || timeBase.den <= 0 || projectRate.num <= 0 || projectRate.den <= 0)
        throw std::invalid_argument("Source time base and project rate must be positive");
    const auto crossNumerator = std::gcd(timeBase.num, projectRate.den);
    const auto crossDenominator = std::gcd(timeBase.den, projectRate.num);
    const auto numerator = mulDivRound(timeBase.num / crossNumerator, projectRate.num / crossDenominator, 1);
    const auto denominator = mulDivRound(timeBase.den / crossDenominator, projectRate.den / crossNumerator, 1);
    return mulDivRound(ticks, numerator, denominator);
}


inline constexpr Rational kDefaultProjectRate{25, 1};

// Exact non-negative rational addition with overflow guard (reduced).
inline Rational addRationals(const Rational& a, const Rational& b) {
    const auto ra = a.reduced();
    const auto rb = b.reduced();
    if (ra.den <= 0 || rb.den <= 0) throw std::invalid_argument("Rational denominator must be positive");
    const int64_t g = std::gcd(ra.den, rb.den);
    const int64_t leftScale = rb.den / g;
    const int64_t rightScale = ra.den / g;
    const int64_t termA = mulDivRound(ra.num, leftScale, 1);
    const int64_t termB = mulDivRound(rb.num, rightScale, 1);
    if ((termB > 0 && termA > std::numeric_limits<int64_t>::max() - termB) ||
        (termB < 0 && termA < std::numeric_limits<int64_t>::min() - termB)) {
        throw std::overflow_error("Rational addition overflow");
    }
    const int64_t den = mulDivRound(ra.den, leftScale, 1);
    return Rational{termA + termB, den}.reduced();
}

// Convert a positive rational duration in seconds to integer project frames (half-up).
inline int64_t secondsToProjectFrameHalfUp(const Rational& seconds, const Rational& projectRate) {
    if (seconds.num < 0 || seconds.den <= 0 || projectRate.num <= 0 || projectRate.den <= 0)
        throw std::invalid_argument("Seconds must be non-negative and project rate positive");
    if (seconds.num == 0) return 0;
    return ticksToProjectFrame(seconds.num, Rational{1, seconds.den}, projectRate);
}

// §3.1: Given contiguous segment durations (ticks, timeBase), compute exact cumulative boundary
// frames B[0..N] where B[0]=0 and B[i] = round(F * sum(duration[1..i])) (half-up).
inline std::vector<int64_t> cumulativeBoundaryFrames(
    const std::vector<std::pair<int64_t, Rational>>& segmentDurations,
    const Rational& projectRate) {
    if (projectRate.num <= 0 || projectRate.den <= 0)
        throw std::invalid_argument("Project rate must be positive");
    std::vector<int64_t> boundaries;
    boundaries.reserve(segmentDurations.size() + 1);
    boundaries.push_back(0);
    Rational accum{0, 1};
    for (const auto& [ticks, tb] : segmentDurations) {
        if (ticks < 0 || tb.num <= 0 || tb.den <= 0)
            throw std::invalid_argument("Segment duration must be non-negative with positive timeBase");
        const int64_t g = std::gcd(ticks, tb.den);
        const int64_t secNum = mulDivRound(ticks / g, tb.num, 1);
        const int64_t secDen = tb.den / g;
        accum = addRationals(accum, Rational{secNum, secDen});
        boundaries.push_back(secondsToProjectFrameHalfUp(accum, projectRate));
    }
    return boundaries;
}

// §3.1: Return per-segment frame lengths B[i] - B[i-1]. Throws if any segment quantizes to 0 frames.
inline std::vector<int64_t> cumulativeSegmentFrames(
    const std::vector<std::pair<int64_t, Rational>>& segmentDurations,
    const Rational& projectRate,
    bool allowZero = false) {
    const auto boundaries = cumulativeBoundaryFrames(segmentDurations, projectRate);
    std::vector<int64_t> lengths;
    lengths.reserve(segmentDurations.size());
    for (size_t i = 1; i < boundaries.size(); ++i) {
        const int64_t len = boundaries[i] - boundaries[i - 1];
        if (!allowZero && len <= 0) {
            throw std::invalid_argument("Segment quantized to zero frames at index " + std::to_string(i - 1));
        }
        lengths.push_back(len);
    }
    return lengths;
}

}  // namespace montaduo
