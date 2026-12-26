#pragma once
#include "domain/Rational.h"
#include "media/MediaProbe.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace manduo::media {

struct FrameTiming {
    int64_t frameIndex{0};
    int64_t inPts{0};      // relative to streamStartPts
    int64_t outPts{0};     // relative to streamStartPts, left-closed right-open [inPts, outPts)
    int64_t absInPts{0};   // streamStartPts + inPts
    int64_t absOutPts{0};  // streamStartPts + outPts
    bool estimated{false};
};

struct SourceClock {
    Rational timeBase{1, 24};
    Rational fps{24, 1};
    int64_t streamStartPts{0};
    int64_t durationPts{0};
    int streamIndex{0};
    int width{0};
    int height{0};
    int rotation{0};
    bool variable{false};
    bool hasExactPresentationTimes{false};
    std::string timestampQuality{"nominal_fallback"};  // "exact", "reconstructed", "nominal_fallback", "ambiguous"
    std::vector<int64_t> ptsTable;                     // size == frameCount + 1 when exact/reconstructed

    int64_t frameCount() const {
        if (ptsTable.size() >= 2) return static_cast<int64_t>(ptsTable.size() - 1);
        if (fps.num <= 0 || fps.den <= 0 || timeBase.num <= 0 || timeBase.den <= 0 || durationPts <= 0) return 0;
        return std::max<int64_t>(1, ticksToProjectFrame(durationPts, timeBase, fps));
    }

    int64_t nominalFrameDurationTicks() const {
        if (fps.num <= 0 || fps.den <= 0 || timeBase.num <= 0 || timeBase.den <= 0) return 1;
        // ticks per frame = (fps.den / fps.num) / (timeBase.num / timeBase.den) = (fps.den * timeBase.den) / (fps.num * timeBase.num)
        return std::max<int64_t>(1, mulDivRound(fps.den, timeBase.den, std::max<int64_t>(1, fps.num * timeBase.num)));
    }

    FrameTiming frameAt(int64_t idx) const {
        const int64_t total = frameCount();
        if (total <= 0) return FrameTiming{};
        const int64_t clamped = std::clamp<int64_t>(idx, 0, total - 1);
        if (ptsTable.size() >= 2) {
            const int64_t inP = ptsTable[static_cast<size_t>(clamped)];
            const int64_t outP = ptsTable[static_cast<size_t>(clamped + 1)];
            return FrameTiming{clamped, inP, outP, streamStartPts + inP, streamStartPts + outP,
                               timestampQuality != "exact"};
        }
        const int64_t step = nominalFrameDurationTicks();
        const int64_t inP = clamped * step;
        const int64_t outP = std::min(durationPts > 0 ? durationPts : (clamped + 1) * step, (clamped + 1) * step);
        return FrameTiming{clamped, inP, std::max(inP + 1, outP), streamStartPts + inP,
                           streamStartPts + std::max(inP + 1, outP), true};
    }

    // Display-interval query: find frame i such that [inPts, outPts) contains targetRelPts.
    FrameTiming frameAtRelPts(int64_t targetRelPts) const {
        const int64_t total = frameCount();
        if (total <= 0) return FrameTiming{};
        if (ptsTable.size() >= 2) {
            if (targetRelPts <= ptsTable.front()) return frameAt(0);
            if (targetRelPts >= ptsTable.back()) return frameAt(total - 1);
            // upper_bound finds first element > targetRelPts; frame index is (it - begin) - 1
            auto it = std::upper_bound(ptsTable.begin(), ptsTable.end() - 1, targetRelPts);
            int64_t idx = static_cast<int64_t>(std::distance(ptsTable.begin(), it)) - 1;
            idx = std::clamp<int64_t>(idx, 0, total - 1);
            return frameAt(idx);
        }
        const int64_t step = nominalFrameDurationTicks();
        const int64_t idx = std::clamp<int64_t>(targetRelPts / std::max<int64_t>(1, step), 0, total - 1);
        return frameAt(idx);
    }

    // Exact rational seconds -> relative PTS (floor toward -inf for non-negative seconds) -> display-interval frame.
    FrameTiming frameAtSeconds(const Rational& seconds) const {
        if (seconds.num <= 0 || timeBase.num <= 0 || timeBase.den <= 0) return frameAt(0);
        // targetRelPts = floor((seconds.num / seconds.den) / (timeBase.num / timeBase.den))
        //              = floor((seconds.num * timeBase.den) / (seconds.den * timeBase.num))
        const int64_t g1 = std::gcd(seconds.num, timeBase.num);
        const int64_t g2 = std::gcd(timeBase.den, seconds.den);
        const int64_t num = (seconds.num / g1) * (timeBase.den / g2);
        const int64_t den = (seconds.den / g2) * (timeBase.num / g1);
        const int64_t relPts = den > 0 ? (num / den) : 0;
        return frameAtRelPts(relPts);
    }

    // Convert a source PTS (relative to streamStartPts) into a project timeline frame
    // using exact rational arithmetic with half-up rounding, relative to a clip anchor.
    int64_t sourceRelPtsToProjectFrame(int64_t boundaryRelPts, int64_t clipSourceInPts,
                                       const Rational& clipSourceTimeBase, int64_t timelineBegin,
                                       const Rational& projectRate, double speed = 1.0) const {
        if (projectRate.num <= 0 || projectRate.den <= 0 || timeBase.num <= 0 || timeBase.den <= 0) {
            return timelineBegin;
        }
        const Rational tb = timeBase.reduced();
        const Rational clipTb = (clipSourceTimeBase.num > 0 && clipSourceTimeBase.den > 0)
                                    ? clipSourceTimeBase.reduced()
                                    : tb;
        // boundarySec = boundaryRelPts * tb.num / tb.den
        const int64_t gb = std::gcd(std::abs(boundaryRelPts), tb.den);
        const Rational boundarySec = Rational{(boundaryRelPts / gb) * tb.num, tb.den / gb}.reduced();
        // clipInSec = clipSourceInPts * clipTb.num / clipTb.den
        const int64_t gc = std::gcd(std::abs(clipSourceInPts), clipTb.den);
        const Rational clipInSec = Rational{(clipSourceInPts / gc) * clipTb.num, clipTb.den / gc}.reduced();
        // deltaSec = boundarySec - clipInSec
        const Rational negClipIn{-clipInSec.num, clipInSec.den};
        const Rational deltaSec = addRationals(boundarySec, negClipIn);
        if (deltaSec.num <= 0) {
            if (deltaSec.num == 0) return timelineBegin;
            const Rational posDelta{-deltaSec.num, deltaSec.den};
            const int64_t offset = secondsToProjectFrameHalfUp(posDelta, projectRate);
            return timelineBegin - offset;
        }
        if (std::abs(speed - 1.0) < 1e-6) {
            return timelineBegin + secondsToProjectFrameHalfUp(deltaSec, projectRate);
        }
        const double scaledSec = deltaSec.toDouble() / std::max(1e-6, std::abs(speed));
        return timelineBegin + static_cast<int64_t>(std::llround(scaledSec * projectRate.toDouble()));
    }

    // Build SourceClock from a media file using exact FFmpeg presentation timestamps when available.
    static SourceClock fromFile(const std::filesystem::path& file, Rational projectRate = {25, 1}) {
        SourceClock clock;
        const auto info = probeLocal(file, projectRate);
        clock.fps = (info.fps.num > 0 && info.fps.den > 0) ? info.fps.reduced() : Rational{24, 1};
        clock.timeBase = (info.timeBase.num > 0 && info.timeBase.den > 0) ? info.timeBase.reduced() : Rational{1, 24};
        clock.streamIndex = info.streamIndex;
        clock.streamStartPts = info.start;
        clock.durationPts = info.duration;
        clock.width = info.width;
        clock.height = info.height;
        clock.rotation = info.rotation;
        clock.variable = info.variable;

        auto probeInfo = info; if (probeInfo.video && probeInfo.duration > 0) probeInfo.variable = true; auto pts = presentationTimes(file, probeInfo);
        if (pts.size() >= 2) {
            clock.ptsTable = std::move(pts);
            clock.hasExactPresentationTimes = true;
            clock.timestampQuality = "exact";
            // Check actual frame interval variance beyond quantization jitter
            if (clock.ptsTable.size() >= 3) {
                int64_t minD = clock.ptsTable[1] - clock.ptsTable[0];
                int64_t maxD = minD;
                for (size_t i = 2; i < clock.ptsTable.size(); ++i) {
                    const int64_t d = clock.ptsTable[i] - clock.ptsTable[i - 1];
                    if (d < minD) minD = d;
                    if (d > maxD) maxD = d;
                }
                // Tolerance: max(2 ticks, 1.5ms in timeBase ticks)
                const int64_t msTicks = std::max<int64_t>(2, (clock.timeBase.den * 3) / std::max<int64_t>(1, clock.timeBase.num * 2000));
                if (maxD - minD > msTicks) {
                    clock.variable = true;
                }
            }
        } else if (info.frames > 0) {
            clock.hasExactPresentationTimes = false;
            clock.timestampQuality = "nominal_fallback";
            const int64_t step = clock.nominalFrameDurationTicks();
            clock.ptsTable.reserve(static_cast<size_t>(info.frames + 1));
            for (int i = 0; i <= info.frames; ++i) {
                clock.ptsTable.push_back(static_cast<int64_t>(i) * step);
            }
            if (clock.durationPts <= 0) clock.durationPts = clock.ptsTable.back();
        }
        return clock;
    }
};

}  // namespace manduo::media
