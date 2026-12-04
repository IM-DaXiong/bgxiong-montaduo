#pragma once
#include "Rational.h"
#include <algorithm>
#include <optional>

namespace montaduo {

// Half-open interval [begin, end) as required by the storage and command contracts.
struct HalfOpenRange {
    int64_t begin{0};
    int64_t end{0};

    int64_t duration() const { return end > begin ? end - begin : 0; }
    bool empty() const { return end <= begin; }
    bool valid() const { return end >= begin; }
    bool contains(int64_t x) const { return x >= begin && x < end; }
    bool containsRange(const HalfOpenRange& other) const {
        return !other.empty() && other.begin >= begin && other.end <= end;
    }
    bool overlaps(const HalfOpenRange& other) const { return begin < other.end && other.begin < end; }

    std::optional<HalfOpenRange> intersection(const HalfOpenRange& other) const {
        const auto b = std::max(begin, other.begin);
        const auto e = std::min(end, other.end);
        if (e <= b) return std::nullopt;
        return HalfOpenRange{b, e};
    }

    friend bool operator==(const HalfOpenRange&, const HalfOpenRange&) = default;
};

struct SourceTime {
    int64_t pts{0};
    Rational timeBase{1, 24000};
    friend bool operator==(const SourceTime&, const SourceTime&) = default;
};

}  // namespace montaduo
