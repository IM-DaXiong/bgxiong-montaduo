#pragma once
#include <cstdint>
#include <compare>
#include <numeric>
#include <stdexcept>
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

}  // namespace montaduo
