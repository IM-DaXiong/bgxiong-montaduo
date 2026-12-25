#include "CutDetector.h"
#include "SourceClock.h"
#include <algorithm>
#include <cmath>
#include <vector>

#if defined(__has_include)
#if __has_include(<mlt-7/framework/mlt.h>)
#include <mlt-7/framework/mlt.h>
#else
#include <framework/mlt.h>
#endif
#else
#include <framework/mlt.h>
#endif

namespace montaduo::media::detail {
bool detectBoundariesWithFfmpeg(const std::filesystem::path& media, const SourceClock& clock,
                                double threshold, CutReport& report);
}  // namespace montaduo::media::detail

namespace montaduo::media {

CutReport detectCuts(const std::filesystem::path& media, double threshold) {
    CutReport report;
    report.source = media;
    report.algorithm = "shot-boundary-v2";

    const auto clock = SourceClock::fromFile(media);
    report.timeBase = clock.timeBase;
    report.fps = clock.fps;
    report.streamStartPts = clock.streamStartPts;
    report.variableFrameRate = clock.variable;
    report.timestampQuality = clock.timestampQuality;

    if (detail::detectBoundariesWithFfmpeg(media, clock, threshold, report)) {
        return report;
    }

    // Fallback to MLT sequential RGB decode for exotic formats
    mlt_profile profile = mlt_profile_init("atsc_1080p_24");
    if (!profile) profile = mlt_profile_init(nullptr);
    if (!profile) return report;
    auto resource = media.lexically_normal().string();
    std::replace(resource.begin(), resource.end(), char(92), '/');
    mlt_producer probe = mlt_factory_producer(profile, "avformat", resource.c_str());
    if (probe) {
        mlt_profile_from_producer(profile, probe);
        profile->is_explicit = 1;
        mlt_producer_close(probe);
    }
    mlt_producer prod = mlt_factory_producer(profile, "avformat", resource.c_str());
    if (!prod) {
        mlt_profile_close(profile);
        return report;
    }
    const auto length = mlt_producer_get_playtime(prod);
    report.totalFrames = length;
    std::vector<double> prevLuma(16, 0), prevR(16, 0), prevG(16, 0), prevB(16, 0);
    bool havePrev = false;
    for (mlt_position i = 0; i < length; ++i) {
        mlt_producer_seek(prod, i);
        mlt_frame fr = nullptr;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(prod), &fr, 0);
        if (!fr) continue;
        uint8_t* image = nullptr;
        mlt_image_format fmt = mlt_image_rgb;
        int w = 0, h = 0;
        if (mlt_frame_get_image(fr, &image, &fmt, &w, &h, 0) != 0 || !image || w <= 0 || h <= 0) {
            mlt_frame_close(fr);
            continue;
        }
        std::vector<double> hl(16, 0), hr(16, 0), hg(16, 0), hb(16, 0);
        const int stride = w * 3;
        const int step = std::max(1, w / 64);
        int count = 0;
        for (int y = 0; y < h; y += step) {
            for (int x = 0; x < w; x += step) {
                const auto* px = image + y * stride + x * 3;
                const int luma = (px[0] * 3 + px[1] * 6 + px[2]) / 10;
                hl[static_cast<size_t>(std::min(15, luma >> 4))] += 1;
                hr[static_cast<size_t>(std::min(15, px[0] >> 4))] += 1;
                hg[static_cast<size_t>(std::min(15, px[1] >> 4))] += 1;
                hb[static_cast<size_t>(std::min(15, px[2] >> 4))] += 1;
                count++;
            }
        }
        if (count > 0) {
            for (size_t b = 0; b < 16; ++b) {
                hl[b] /= count; hr[b] /= count; hg[b] /= count; hb[b] /= count;
            }
        }
        if (havePrev) {
            double dl = 0, dr = 0, dg = 0, db = 0;
            for (size_t b = 0; b < 16; ++b) {
                dl += std::abs(hl[b] - prevLuma[b]);
                dr += std::abs(hr[b] - prevR[b]);
                dg += std::abs(hg[b] - prevG[b]);
                db += std::abs(hb[b] - prevB[b]);
            }
            const double dc = (dr + dg + db) / 3.0;
            const double diff = std::max(dl, dc * 0.90);
            if (diff >= threshold) {
                CutMark m;
                m.frame = static_cast<int64_t>(i);
                m.pts = clock.frameAt(i).inPts;
                m.prevFrame = static_cast<int64_t>(i - 1);
                m.prevPts = clock.frameAt(i - 1).inPts;
                m.confidence = diff;
                m.lumaDiff = dl;
                m.colorDiff = dc;
                m.type = "hard";
                report.cuts.push_back(m);
            }
        }
        prevLuma.swap(hl); prevR.swap(hr); prevG.swap(hg); prevB.swap(hb);
        havePrev = true;
        mlt_frame_close(fr);
    }
    mlt_producer_close(prod);
    mlt_profile_close(profile);
    return report;
}

}  // namespace montaduo::media
