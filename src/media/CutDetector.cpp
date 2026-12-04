#include "CutDetector.h"
#include <algorithm>
#include <cmath>
#include <sstream>

#if defined(__has_include)
#if __has_include(<mlt-7/framework/mlt.h>)
#include <mlt-7/framework/mlt.h>
#else
#include <framework/mlt.h>
#endif
#else
#include <framework/mlt.h>
#endif

namespace montaduo::media {

CutReport detectCuts(const std::filesystem::path& media, double threshold) {
    CutReport report;
    report.source = media;
    // Default PAL 25 fps would map 24 fps source cuts to 25/50/75. Prefer an explicit 24 fps
    // profile, then refine from the producer so non-24 sources stay in their native frames.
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
    std::vector<double> prev(16, 0);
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
        std::vector<double> hist(16, 0);
        const int stride = w * 3;
        const int step = std::max(1, w / 64);
        int count = 0;
        for (int y = 0; y < h; y += step) {
            for (int x = 0; x < w; x += step) {
                const auto* px = image + y * stride + x * 3;
                const int luma = (px[0] * 3 + px[1] * 6 + px[2]) / 10;
                hist[std::min(15, luma * 16 / 256)] += 1;
                count++;
            }
        }
        if (count > 0) for (auto& v : hist) v /= count;
        if (havePrev) {
            double diff = 0;
            for (size_t b = 0; b < hist.size(); ++b) diff += std::abs(hist[b] - prev[b]);
            if (diff >= threshold) report.cuts.push_back(CutMark{static_cast<int64_t>(i), diff});
        }
        prev.swap(hist);
        havePrev = true;
        mlt_frame_close(fr);
    }
    mlt_producer_close(prod);
    mlt_profile_close(profile);
    return report;
}

}  // namespace montaduo::media
