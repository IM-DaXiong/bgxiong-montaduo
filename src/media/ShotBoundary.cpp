#include "CutDetector.h"
#include "SourceClock.h"
#include "common/PathUtf8.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixfmt.h>
}

namespace montaduo::media::detail {

struct FrameFeature {
    int64_t frameIndex{0};
    int64_t relPts{0};
    std::array<double, 16> lumaHist{};
    std::array<double, 16> rHist{};
    std::array<double, 16> gHist{};
    std::array<double, 16> bHist{};
    std::array<double, 48> gridRgb{};  // 4x4 grid * 3 channels normalized to [0, 1]
    double edgeEnergy{0.0};
    double meanLuma{0.0};
};

static inline uint8_t clampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline void yuvToRgb(int y, int u, int v, uint8_t& r, uint8_t& g, uint8_t& b) {
    const int c = y - 16;
    const int d = u - 128;
    const int e = v - 128;
    r = clampU8((298 * c + 409 * e + 128) >> 8);
    g = clampU8((298 * c - 100 * d - 208 * e + 128) >> 8);
    b = clampU8((298 * c + 516 * d + 128) >> 8);
}

static FrameFeature extractFeatureFromRgb(const uint8_t* rgb, int w, int h, int stride, int64_t idx, int64_t relPts) {
    FrameFeature f;
    f.frameIndex = idx;
    f.relPts = relPts;
    if (!rgb || w <= 0 || h <= 0) return f;

    constexpr int kTw = 64;
    constexpr int kTh = 36;
    std::array<uint8_t, kTw * kTh * 3> thumb{};
    for (int ty = 0; ty < kTh; ++ty) {
        const int sy = std::min(h - 1, (ty * h) / kTh);
        const uint8_t* row = rgb + sy * stride;
        for (int tx = 0; tx < kTw; ++tx) {
            const int sx = std::min(w - 1, (tx * w) / kTw);
            const uint8_t* px = row + sx * 3;
            const size_t o = static_cast<size_t>((ty * kTw + tx) * 3);
            thumb[o] = px[0];
            thumb[o + 1] = px[1];
            thumb[o + 2] = px[2];
        }
    }

    std::array<double, 16> gridCounts{};
    double lumaSum = 0.0;
    double edgeSum = 0.0;
    const int totalPx = kTw * kTh;
    for (int y = 0; y < kTh; ++y) {
        const int gy = (y * 4) / kTh;
        for (int x = 0; x < kTw; ++x) {
            const int gx = (x * 4) / kTw;
            const size_t o = static_cast<size_t>((y * kTw + x) * 3);
            const int r = thumb[o];
            const int g = thumb[o + 1];
            const int b = thumb[o + 2];
            const int luma = (r * 3 + g * 6 + b) / 10;
            lumaSum += luma;
            f.lumaHist[static_cast<size_t>(std::min(15, luma >> 4))] += 1.0;
            f.rHist[static_cast<size_t>(std::min(15, r >> 4))] += 1.0;
            f.gHist[static_cast<size_t>(std::min(15, g >> 4))] += 1.0;
            f.bHist[static_cast<size_t>(std::min(15, b >> 4))] += 1.0;
            const int cell = gy * 4 + gx;
            f.gridRgb[static_cast<size_t>(cell * 3 + 0)] += r / 255.0;
            f.gridRgb[static_cast<size_t>(cell * 3 + 1)] += g / 255.0;
            f.gridRgb[static_cast<size_t>(cell * 3 + 2)] += b / 255.0;
            gridCounts[static_cast<size_t>(cell)] += 1.0;
            if (x + 1 < kTw && y + 1 < kTh) {
                const size_t oright = static_cast<size_t>((y * kTw + (x + 1)) * 3);
                const size_t odown = static_cast<size_t>(((y + 1) * kTw + x) * 3);
                const int lRight = (thumb[oright] * 3 + thumb[oright + 1] * 6 + thumb[oright + 2]) / 10;
                const int lDown = (thumb[odown] * 3 + thumb[odown + 1] * 6 + thumb[odown + 2]) / 10;
                edgeSum += std::abs(luma - lRight) + std::abs(luma - lDown);
            }
        }
    }
    const double invTotal = 1.0 / static_cast<double>(totalPx);
    for (int i = 0; i < 16; ++i) {
        f.lumaHist[static_cast<size_t>(i)] *= invTotal;
        f.rHist[static_cast<size_t>(i)] *= invTotal;
        f.gHist[static_cast<size_t>(i)] *= invTotal;
        f.bHist[static_cast<size_t>(i)] *= invTotal;
        const double gc = std::max(1.0, gridCounts[static_cast<size_t>(i)]);
        f.gridRgb[static_cast<size_t>(i * 3 + 0)] /= gc;
        f.gridRgb[static_cast<size_t>(i * 3 + 1)] /= gc;
        f.gridRgb[static_cast<size_t>(i * 3 + 2)] /= gc;
    }
    f.meanLuma = lumaSum * invTotal;
    f.edgeEnergy = edgeSum / static_cast<double>((kTw - 1) * (kTh - 1));
    return f;
}

static bool extractAvFrameThumb(const AVFrame* fr, std::vector<uint8_t>& outRgb, int& outW, int& outH) {
    if (!fr || fr->width <= 0 || fr->height <= 0) return false;
    constexpr int kTw = 64;
    constexpr int kTh = 36;
    outW = kTw;
    outH = kTh;
    outRgb.assign(static_cast<size_t>(kTw * kTh * 3), 0);

    const int fmt = fr->format;
    const bool isYuv420 = (fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P);
    const bool isYuv422 = (fmt == AV_PIX_FMT_YUV422P || fmt == AV_PIX_FMT_YUVJ422P);
    const bool isYuv444 = (fmt == AV_PIX_FMT_YUV444P || fmt == AV_PIX_FMT_YUVJ444P);
    const bool isNv12 = (fmt == AV_PIX_FMT_NV12);
    const bool isRgb24 = (fmt == AV_PIX_FMT_RGB24);
    const bool isBgr24 = (fmt == AV_PIX_FMT_BGR24);

    if (!isYuv420 && !isYuv422 && !isYuv444 && !isNv12 && !isRgb24 && !isBgr24) return false;

    for (int ty = 0; ty < kTh; ++ty) {
        const int sy = std::min(fr->height - 1, (ty * fr->height) / kTh);
        for (int tx = 0; tx < kTw; ++tx) {
            const int sx = std::min(fr->width - 1, (tx * fr->width) / kTw);
            uint8_t r = 0, g = 0, b = 0;
            if (isRgb24) {
                const uint8_t* p = fr->data[0] + sy * fr->linesize[0] + sx * 3;
                r = p[0]; g = p[1]; b = p[2];
            } else if (isBgr24) {
                const uint8_t* p = fr->data[0] + sy * fr->linesize[0] + sx * 3;
                r = p[2]; g = p[1]; b = p[0];
            } else if (isNv12) {
                const int y = fr->data[0][sy * fr->linesize[0] + sx];
                const int uvIdx = (sy / 2) * fr->linesize[1] + (sx / 2) * 2;
                const int u = fr->data[1][uvIdx];
                const int v = fr->data[1][uvIdx + 1];
                yuvToRgb(y, u, v, r, g, b);
            } else {
                const int y = fr->data[0][sy * fr->linesize[0] + sx];
                const int cx = isYuv444 ? sx : (sx / 2);
                const int cy = isYuv420 ? (sy / 2) : sy;
                const int u = fr->data[1][cy * fr->linesize[1] + cx];
                const int v = fr->data[2][cy * fr->linesize[2] + cx];
                yuvToRgb(y, u, v, r, g, b);
            }
            const size_t o = static_cast<size_t>((ty * kTw + tx) * 3);
            outRgb[o] = r;
            outRgb[o + 1] = g;
            outRgb[o + 2] = b;
        }
    }
    return true;
}

struct PairDelta {
    double luma{0};
    double color{0};
    double structure{0};
    double edge{0};
    double combined{0};
};

static PairDelta compareFeatures(const FrameFeature& a, const FrameFeature& b) {
    PairDelta d;
    double rL1 = 0, gL1 = 0, bL1 = 0;
    for (size_t i = 0; i < 16; ++i) {
        d.luma += std::abs(a.lumaHist[i] - b.lumaHist[i]);
        rL1 += std::abs(a.rHist[i] - b.rHist[i]);
        gL1 += std::abs(a.gHist[i] - b.gHist[i]);
        bL1 += std::abs(a.bHist[i] - b.bHist[i]);
    }
    d.color = (rL1 + gL1 + bL1) / 3.0;
    double gridSum = 0.0;
    for (size_t i = 0; i < 48; ++i) {
        gridSum += std::abs(a.gridRgb[i] - b.gridRgb[i]);
    }
    d.structure = (gridSum / 48.0) * 2.0;
    d.edge = std::abs(a.edgeEnergy - b.edgeEnergy) / std::max(10.0, a.edgeEnergy + b.edgeEnergy);
    d.combined = std::max(d.luma, d.color * 0.90 + d.structure * 0.45 + d.edge * 0.20);
    return d;
}

bool decodeFeaturesWithFfmpeg(const std::filesystem::path& media, const SourceClock& clock,
                              std::vector<FrameFeature>& outFeatures) {
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    const int rc = avformat_open_input(&raw, pathToUtf8(media).c_str(), nullptr, &options);
    av_dict_free(&options);
    if (rc < 0 || !raw) return false;
    auto closeFmt = [](AVFormatContext* ctx) { avformat_close_input(&ctx); };
    std::unique_ptr<AVFormatContext, decltype(closeFmt)> fmtCtx(raw, closeFmt);
    if (avformat_find_stream_info(raw, nullptr) < 0) return false;

    const int vIdx = av_find_best_stream(raw, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (vIdx < 0) return false;
    const AVStream* st = raw->streams[vIdx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return false;
    auto closeDec = [](AVCodecContext* ctx) { avcodec_free_context(&ctx); };
    std::unique_ptr<AVCodecContext, decltype(closeDec)> dec(avcodec_alloc_context3(codec), closeDec);
    if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0 ||
        avcodec_open2(dec.get(), codec, nullptr) < 0) {
        return false;
    }

    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    auto freeFr = [](AVFrame* f) { av_frame_free(&f); };
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    std::unique_ptr<AVFrame, decltype(freeFr)> fr(av_frame_alloc(), freeFr);
    if (!pkt || !fr) return false;

    std::vector<uint8_t> thumbRgb;
    int tw = 0, th = 0;
    int64_t frameIndex = 0;
    const int64_t startPts = (st->start_time != AV_NOPTS_VALUE) ? st->start_time : clock.streamStartPts;
    bool formatUnsupported = false;

    auto drain = [&](AVPacket* input) {
        if (avcodec_send_packet(dec.get(), input) < 0) return false;
        for (;;) {
            const int r = avcodec_receive_frame(dec.get(), fr.get());
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
            if (r < 0) return false;
            if (!extractAvFrameThumb(fr.get(), thumbRgb, tw, th)) {
                formatUnsupported = true;
                av_frame_unref(fr.get());
                return false;
            }
            int64_t relPts = 0;
            if (fr->best_effort_timestamp != AV_NOPTS_VALUE) {
                relPts = fr->best_effort_timestamp - startPts;
            } else {
                relPts = clock.frameAt(frameIndex).inPts;
            }
            outFeatures.push_back(extractFeatureFromRgb(thumbRgb.data(), tw, th, tw * 3, frameIndex, relPts));
            ++frameIndex;
            av_frame_unref(fr.get());
        }
    };

    int readRc = 0;
    while ((readRc = av_read_frame(raw, pkt.get())) >= 0) {
        if (pkt->stream_index == vIdx) {
            if (!drain(pkt.get())) {
                av_packet_unref(pkt.get());
                return false;
            }
        }
        av_packet_unref(pkt.get());
    }
    if (readRc == AVERROR_EOF) drain(nullptr);
    return !formatUnsupported && !outFeatures.empty();
}

void classifyBoundaries(const std::vector<FrameFeature>& features, double threshold, CutReport& report) {
    const size_t n = features.size();
    report.totalFrames = static_cast<int64_t>(n);
    if (n < 2) return;

    std::vector<PairDelta> deltas(n);
    for (size_t i = 1; i < n; ++i) {
        deltas[i] = compareFeatures(features[i - 1], features[i]);
    }

    // Track frames consumed by flash or gradual transitions
    std::vector<bool> consumed(n, false);

    // 1. Hard cuts + short-flash check + adaptive neighborhood threshold
    for (size_t i = 1; i < n; ++i) {
        if (consumed[i]) continue;
        const auto& d = deltas[i];
        if (d.combined < threshold * 0.65) continue;

        // Compute local median in [i-5..i+5] excluding i
        std::vector<double> neigh;
        for (size_t j = (i > 5 ? i - 5 : 1); j <= std::min(n - 1, i + 5); ++j) {
            if (j == i) continue;
            neigh.push_back(deltas[j].combined);
        }
        double localMed = 0.0;
        if (!neigh.empty()) {
            std::sort(neigh.begin(), neigh.end());
            localMed = neigh[neigh.size() / 2];
        }

        // Check short flash (1 or 2 frames where scene returns to frame i-1)
        bool isFlash = false;
        if (i + 1 < n) {
            const auto ret1 = compareFeatures(features[i - 1], features[i + 1]);
            if (ret1.combined < std::min(0.25, threshold * 0.6)) isFlash = true;
        }
        if (!isFlash && i + 2 < n) {
            const auto ret2 = compareFeatures(features[i - 1], features[i + 2]);
            if (ret2.combined < std::min(0.22, threshold * 0.55) && deltas[i + 1].combined < threshold * 0.5) {
                isFlash = true;
            }
        }

        CutMark mark;
        mark.frame = features[i].frameIndex;
        mark.pts = features[i].relPts;
        mark.prevFrame = features[i - 1].frameIndex;
        mark.prevPts = features[i - 1].relPts;
        mark.confidence = d.combined;
        mark.lumaDiff = d.luma;
        mark.colorDiff = d.color;
        mark.structureDiff = d.structure;
        mark.edgeDiff = d.edge;

        if (isFlash) {
            mark.type = "flash_candidate";
            mark.transitionStartFrame = features[i].frameIndex;
            mark.transitionEndFrame = (i + 1 < n) ? features[i + 1].frameIndex : features[i].frameIndex;
            report.lowConfidenceCandidates.push_back(mark);
            consumed[i] = true;
            if (i + 1 < n) consumed[i + 1] = true;
            continue;
        }

        const bool adaptiveOk = (d.combined >= threshold) && (d.combined >= localMed * 2.2 + 0.10);
        if (adaptiveOk) {
            mark.type = "hard";
            report.cuts.push_back(mark);
            consumed[i] = true;
        } else if (d.combined >= threshold * 0.65) {
            mark.type = "hard";
            report.lowConfidenceCandidates.push_back(mark);
        }
    }

    // 2. Gradual transitions (dissolve / fade_black) on unconsumed spans
    size_t i = 1;
    while (i < n) {
        if (consumed[i] || deltas[i].combined < 0.04) {
            ++i;
            continue;
        }
        size_t start = i;
        double minLuma = features[i].meanLuma;
        while (i < n && !consumed[i] && deltas[i].combined >= 0.03) {
            minLuma = std::min(minLuma, features[i].meanLuma);
            ++i;
        }
        const size_t end = i - 1;
        if (end >= start + 3) {
            const auto spanDelta = compareFeatures(features[start - 1], features[end]);
            if (spanDelta.combined >= threshold * 0.85) {
                const size_t mid = (start + end) / 2;
                CutMark mark;
                mark.frame = features[mid].frameIndex;
                mark.pts = features[mid].relPts;
                mark.prevFrame = features[start - 1].frameIndex;
                mark.prevPts = features[start - 1].relPts;
                mark.confidence = spanDelta.combined;
                mark.lumaDiff = spanDelta.luma;
                mark.colorDiff = spanDelta.color;
                mark.structureDiff = spanDelta.structure;
                mark.edgeDiff = spanDelta.edge;
                mark.type = (minLuma < 16.0) ? "fade_black" : "dissolve";
                mark.transitionStartFrame = features[start].frameIndex;
                mark.transitionEndFrame = features[end].frameIndex;
                report.cuts.push_back(mark);
            }
        }
    }

    std::sort(report.cuts.begin(), report.cuts.end(),
              [](const CutMark& a, const CutMark& b) { return a.frame < b.frame; });
}


bool detectBoundariesWithFfmpeg(const std::filesystem::path& media, const SourceClock& clock,
                                double threshold, CutReport& report) {
    std::vector<FrameFeature> features;
    if (!decodeFeaturesWithFfmpeg(media, clock, features) || features.empty()) return false;
    classifyBoundaries(features, threshold, report);
    return true;
}

}  // namespace montaduo::media::detail

