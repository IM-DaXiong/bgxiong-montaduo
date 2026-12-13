#pragma once
#include <cstdint>
#include <limits>
#include <stdexcept>
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace montaduo {

inline uint64_t gcd64(uint64_t x, uint64_t y) {
    while (y) {
        const uint64_t t = x % y;
        x = y;
        y = t;
    }
    return x;
}

inline uint64_t abs64(int64_t v) {
    if (v >= 0) return static_cast<uint64_t>(v);
    if (v == std::numeric_limits<int64_t>::min()) return static_cast<uint64_t>(1) << 63;
    return static_cast<uint64_t>(-v);
}

// Portable (a * b) / den with half-away-from-zero rounding.
inline int64_t mulDivChecked(int64_t a, int64_t b, int64_t den, bool round) {
    if (den == 0) throw std::invalid_argument("division by zero");
    const bool negative = (a < 0) ^ (b < 0) ^ (den < 0);
    uint64_t ua = abs64(a);
    uint64_t ub = abs64(b);
    uint64_t ud = abs64(den);
    if (auto g = gcd64(ua, ud)) { ua /= g; ud /= g; }
    if (auto g = gcd64(ub, ud)) { ub /= g; ud /= g; }

#if defined(_MSC_VER)
    unsigned long long hi = 0;
    const unsigned long long lo = _umul128(ua, ub, &hi);
    const unsigned long long add = round ? ud / 2 : 0;
    const unsigned long long lo2 = lo + add;
    const unsigned long long hi2 = hi + (lo2 < lo ? 1ull : 0ull);
    if (hi2 >= ud) throw std::overflow_error("mulDivRound overflow");
    unsigned long long rem = 0;
    const unsigned long long q = (hi2 == 0) ? (lo2 / ud) : _udiv128(hi2, lo2, ud, &rem);
    if (q > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
        throw std::overflow_error("mulDivRound overflow");
    const int64_t signedQ = static_cast<int64_t>(q);
    return negative ? -signedQ : signedQ;
#else
    const unsigned __int128 prod = static_cast<unsigned __int128>(ua) * ub + (round ? ud / 2 : 0);
    const unsigned __int128 q = prod / ud;
    if (q > static_cast<unsigned __int128>(std::numeric_limits<int64_t>::max()))
        throw std::overflow_error("mulDivRound overflow");
    const int64_t signedQ = static_cast<int64_t>(q);
    return negative ? -signedQ : signedQ;
#endif
}

inline int64_t mulDivRound(int64_t a, int64_t b, int64_t den) {
    return mulDivChecked(a,b,den,true);
}

}  // namespace montaduo
