#include "EventSearch.h"
#include "common/PathUtf8.h"
#include "media/Engine.h"
#include "media/MediaProbe.h"
#include "media/SourceClock.h"
#include "project/SearchNormalize.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace montaduo::application {
namespace {

struct FrameMetrics {
    int64_t frame{0};
    int64_t relPts{0};
    double sec{0.0};
    double luma{0.0};
    double sharpness{0.0};
    double motionFromPrev{0.0};
    int colorBucket{0};
};

double computeLuma(const std::vector<uint8_t>& rgb) {
    if (rgb.size() < 3) return 0.0;
    double sum = 0.0;
    const size_t n = rgb.size() / 3;
    for (size_t i = 0; i < n; ++i) {
        sum += 0.299 * rgb[i * 3] + 0.587 * rgb[i * 3 + 1] + 0.114 * rgb[i * 3 + 2];
    }
    return sum / static_cast<double>(n);
}

double computeSharpness(const std::vector<uint8_t>& rgb, int w, int h) {
    if (w < 3 || h < 3 || rgb.size() < static_cast<size_t>(w * h * 3)) return 0.0;
    double grad = 0.0;
    int count = 0;
    for (int y = 1; y < h - 1; y += 2) {
        for (int x = 1; x < w - 1; x += 2) {
            const size_t c = static_cast<size_t>((y * w + x) * 3);
            const size_t r = static_cast<size_t>((y * w + x + 1) * 3);
            const size_t d = static_cast<size_t>(((y + 1) * w + x) * 3);
            grad += std::abs(int(rgb[c]) - int(rgb[r])) + std::abs(int(rgb[c]) - int(rgb[d]));
            ++count;
        }
    }
    return count > 0 ? grad / count : 0.0;
}

double computeMad(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    const size_t n = std::min(a.size(), b.size());
    if (n == 0) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) sum += std::abs(int(a[i]) - int(b[i]));
    return sum / static_cast<double>(n);
}

int computeColorBucket(const std::vector<uint8_t>& rgb) {
    if (rgb.size() < 3) return 0;
    double r = 0, g = 0, b = 0;
    const size_t n = rgb.size() / 3;
    for (size_t i = 0; i < n; ++i) {
        r += rgb[i * 3];
        g += rgb[i * 3 + 1];
        b += rgb[i * 3 + 2];
    }
    const int rb = static_cast<int>((r / n) / 64.0);
    const int gb = static_cast<int>((g / n) / 64.0);
    const int bb = static_cast<int>((b / n) / 64.0);
    return (rb << 4) | (gb << 2) | bb;
}

std::string mediaQuickDigest(const std::filesystem::path& file, const project::AssetVersionRecord& asset) {
    if (asset.sha256 && !asset.sha256->empty()) return *asset.sha256;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(file, ec);
    const auto mt = std::filesystem::last_write_time(file, ec).time_since_epoch().count();
    return project::sha256Bytes(file.string() + "|" + std::to_string(sz) + "|" + std::to_string(mt)).substr(0, 16);
}

}  // namespace

nlohmann::json indexAssetEvents(project::ProjectStore& store, const EventIndexOptions& opts) {
    const auto asset = store.getAsset(opts.assetVersionId);
    if (!asset || !asset->originalPath || asset->originalPath->empty()) {
        return {{"ok", false}, {"code", "asset_not_found"}, {"message", "asset not found or offline"}};
    }
    const auto file = std::filesystem::path(pathFromUtf8(*asset->originalPath));
    if (!std::filesystem::exists(file)) {
        return {{"ok", false}, {"code", "media_offline"}, {"message", "media file missing on disk"}};
    }

    const auto clock = media::SourceClock::fromFile(file);
    const int64_t totalFrames = clock.frameCount();
    if (totalFrames <= 0) {
        return {{"ok", false}, {"code", "probe_failed"}, {"message", "cannot probe video media"}};
    }
    const double fps = clock.fps.num > 0 && clock.fps.den > 0 ? clock.fps.toDouble() : 24.0;
    const double totalDur = (clock.durationPts > 0 && clock.timeBase.den > 0)
                                ? (static_cast<double>(clock.durationPts) * clock.timeBase.toDouble())
                                : (static_cast<double>(totalFrames) / fps);
    const double s0 = std::clamp(opts.startSec, 0.0, totalDur);
    const double s1 = (opts.endSec > s0) ? std::min(opts.endSec, totalDur) : totalDur;
    const double sampleFps = std::clamp(opts.sampleFps, 0.5, 12.0);
    const std::string ver = opts.analyzerVersion.empty() ? "montaduo-event-v2" : opts.analyzerVersion;
    const std::string digest = mediaQuickDigest(file, *asset);

    std::ostringstream keyStream;
    keyStream << opts.assetVersionId << "|" << digest << "|" << clock.rotation << "|"
              << static_cast<int64_t>(std::llround(s0 * 1000.0)) << "|"
              << static_cast<int64_t>(std::llround(s1 * 1000.0)) << "|"
              << std::fixed << std::setprecision(3) << sampleFps << "|"
              << std::fixed << std::setprecision(3) << opts.motionThreshold << "|"
              << ver;
    const std::string analysisId = "evt-" + project::sha256Bytes(keyStream.str()).substr(0, 16);

    const std::string manualRowId = "evt-manual-" + opts.assetVersionId;
    if (opts.annotations.is_array() && !opts.annotations.empty()) {
        project::AnalysisRecord mrec;
        mrec.analysisId = manualRowId;
        mrec.assetVersionId = opts.assetVersionId;
        mrec.kind = "event_manual_annotations";
        mrec.algorithmVersion = "manual-overlay-v1";
        mrec.confidence = 1.0;
        mrec.timeBase = {1, 1000};
        mrec.payload = nlohmann::json{{"annotations", opts.annotations}}.dump();
        store.upsertAnalysis(mrec);
    }

    auto loadManualAnnotations = [&]() -> nlohmann::json {
        if (opts.annotations.is_array() && !opts.annotations.empty()) return opts.annotations;
        if (auto existingManual = store.getAnalysis(manualRowId)) {
            auto doc = nlohmann::json::parse(existingManual->payload, nullptr, false);
            if (!doc.is_discarded() && doc.contains("annotations") && doc["annotations"].is_array()) {
                return doc["annotations"];
            }
        }
        return nlohmann::json::array();
    };

    if (!opts.forceRecompute && opts.annotations.empty()) {
        if (auto existing = store.getAnalysis(analysisId)) {
            auto cached = nlohmann::json::parse(existing->payload, nullptr, false);
            if (!cached.is_discarded()) {
                cached["ok"] = true;
                cached["cacheHit"] = true;
                cached["manualAnnotations"] = loadManualAnnotations();
                return cached;
            }
        }
    }

    media::Engine engine;
    std::vector<FrameMetrics> samples;
    std::vector<uint8_t> prevRgb;
    const double step = 1.0 / sampleFps;
    for (double t = s0; t <= s1 + 1e-6; t += step) {
        const auto ms = static_cast<int64_t>(std::llround(t * 1000.0));
        const auto timing = clock.frameAtSeconds(Rational{ms, 1000});
        const int64_t f = timing.frameIndex;
        int w = 0, h = 0;
        std::vector<uint8_t> rgb;
        if (!engine.getMediaFrameRgb(file, f, w, h, rgb, 160, 160, clock.fps, true)) continue;
        FrameMetrics m;
        m.frame = f;
        m.relPts = timing.inPts;
        m.sec = static_cast<double>(timing.inPts) * clock.timeBase.toDouble();
        m.luma = computeLuma(rgb);
        m.sharpness = computeSharpness(rgb, w, h);
        m.motionFromPrev = prevRgb.empty() ? 0.0 : computeMad(prevRgb, rgb);
        m.colorBucket = computeColorBucket(rgb);
        samples.push_back(m);
        prevRgb = std::move(rgb);
    }

    nlohmann::json events = nlohmann::json::array();
    int evtCounter = 0;
    auto pushEvent = [&](const std::string& kind, const FrameMetrics& a, const FrameMetrics& b,
                         double conf, double peakVal, const std::string& summary) {
        events.push_back({
            {"eventId", analysisId + "-" + std::to_string(++evtCounter)},
            {"assetVersionId", opts.assetVersionId},
            {"kind", kind},
            {"beginFrame", a.frame},
            {"endFrame", std::max(a.frame + 1, b.frame)},
            {"beginPts", std::to_string(a.relPts)},
            {"endPts", std::to_string(b.relPts)},
            {"beginSec", a.sec},
            {"endSec", std::max(a.sec + step, b.sec)},
            {"confidence", std::clamp(conf, 0.0, 1.0)},
            {"similarityGroup", "color-" + std::to_string(a.colorBucket)},
            {"similarityHintOnly", true},
            {"summary", summary},
            {"needsReview", conf < 0.65},
            {"evidence", {{"peakMetric", peakVal}, {"meanLuma", (a.luma + b.luma) * 0.5},
                          {"meanSharpness", (a.sharpness + b.sharpness) * 0.5}}}
        });
    };

    size_t i = 0;
    while (i < samples.size()) {
        if (samples[i].motionFromPrev >= opts.motionThreshold) {
            const size_t start = (i > 0) ? i - 1 : i;
            double peak = samples[i].motionFromPrev;
            while (i + 1 < samples.size() && samples[i + 1].motionFromPrev >= opts.motionThreshold * 0.6) {
                ++i;
                peak = std::max(peak, samples[i].motionFromPrev);
            }
            const double conf = std::min(0.95, 0.55 + (peak / std::max(1.0, opts.motionThreshold * 3.0)) * 0.4);
            pushEvent("motion_peak", samples[start], samples[i], conf, peak,
                      "action/motion burst in continuous shot (peak MAD=" + std::to_string(static_cast<int>(peak)) + ")");
        }
        ++i;
    }

    i = 0;
    while (i < samples.size()) {
        if (samples[i].sharpness < 2.5 && samples[i].luma > 10.0) {
            const size_t start = i;
            double minSharp = samples[i].sharpness;
            while (i + 1 < samples.size() && samples[i + 1].sharpness < 2.5 && samples[i + 1].luma > 10.0) {
                ++i;
                minSharp = std::min(minSharp, samples[i].sharpness);
            }
            if (i - start >= 1) {
                pushEvent("low_detail_or_blur", samples[start], samples[i], 0.6, minSharp,
                          "low visual detail or motion blur segment");
            }
        }
        ++i;
    }

    const auto manualAnns = loadManualAnnotations();
    for (const auto& ann : manualAnns) {
        if (!ann.is_object()) continue;
        const double bSec = ann.value("beginSec", 0.0);
        const double eSec = ann.value("endSec", bSec + 1.0);
        const auto bt = clock.frameAtSeconds(Rational{static_cast<int64_t>(std::llround(bSec * 1000.0)), 1000});
        const auto et = clock.frameAtSeconds(Rational{static_cast<int64_t>(std::llround(eSec * 1000.0)), 1000});
        events.push_back({
            {"eventId", ann.value("eventId", analysisId + "-ann-" + std::to_string(++evtCounter))},
            {"assetVersionId", opts.assetVersionId},
            {"kind", ann.value("kind", "manual_annotation")},
            {"beginFrame", bt.frameIndex},
            {"endFrame", std::max(bt.frameIndex + 1, et.frameIndex)},
            {"beginPts", std::to_string(bt.inPts)},
            {"endPts", std::to_string(et.inPts)},
            {"beginSec", bSec},
            {"endSec", eSec},
            {"confidence", ann.value("confidence", 0.9)},
            {"similarityGroup", ann.value("similarityGroup", "annotated")},
            {"summary", ann.value("summary", ann.value("text", ""))},
            {"needsReview", ann.value("confidence", 0.9) < 0.65},
            {"evidence", ann.value("evidence", nlohmann::json{{"source", "external_annotation"}})}
        });
    }

    nlohmann::json payload = {
        {"analysisId", analysisId},
        {"assetVersionId", opts.assetVersionId},
        {"analyzerVersion", ver},
        {"mediaDigest", digest},
        {"params", {{"startSec", s0}, {"endSec", s1}, {"sampleFps", sampleFps}, {"motionThreshold", opts.motionThreshold}}},
        {"timeBase", {{"num", clock.timeBase.num}, {"den", clock.timeBase.den}}},
        {"startSec", s0},
        {"endSec", s1},
        {"fps", fps},
        {"sampledFrames", static_cast<int64_t>(samples.size())},
        {"eventCount", static_cast<int64_t>(events.size())},
        {"events", events},
        {"manualAnnotations", manualAnns}
    };

    project::AnalysisRecord rec;
    rec.analysisId = analysisId;
    rec.assetVersionId = opts.assetVersionId;
    rec.kind = "event_index";
    rec.algorithmVersion = ver;
    rec.confidence = 0.8;
    rec.timeBase = {1, 1000};
    rec.startPts = static_cast<int64_t>(s0 * 1000.0);
    rec.endPts = static_cast<int64_t>(s1 * 1000.0);
    rec.payload = payload.dump();
    store.upsertAnalysis(rec);

    payload["ok"] = true;
    payload["cacheHit"] = false;
    return payload;
}

nlohmann::json searchIndexedEvents(const project::ProjectStore& store, const EventSearchQuery& q) {
    const auto rows = store.listAnalysis(q.assetVersionId, "event_index");
    const std::string needle = project::normalizeText(q.query);
    nlohmann::json hits = nlohmann::json::array();

    for (const auto& r : rows) {
        auto doc = nlohmann::json::parse(r.payload, nullptr, false);
        if (doc.is_discarded() || !doc.contains("events") || !doc["events"].is_array()) continue;
        for (const auto& ev : doc["events"]) {
            if (!q.kind.empty() && ev.value("kind", "") != q.kind) continue;
            if (!q.similarityGroup.empty() && ev.value("similarityGroup", "") != q.similarityGroup) continue;
            const double conf = ev.value("confidence", 0.0);
            if (conf < q.minConfidence) continue;
            if (!needle.empty()) {
                const std::string hay = project::normalizeText(
                    ev.value("kind", "") + " " + ev.value("summary", "") + " " + ev.value("similarityGroup", ""));
                if (hay.find(needle) == std::string::npos) continue;
            }
            hits.push_back(ev);
        }
    }

    std::sort(hits.begin(), hits.end(), [](const nlohmann::json& a, const nlohmann::json& b) {
        const double ca = a.value("confidence", 0.0);
        const double cb = b.value("confidence", 0.0);
        if (ca != cb) return ca > cb;
        return a.value("beginSec", 0.0) < b.value("beginSec", 0.0);
    });
    if (q.limit > 0 && static_cast<int>(hits.size()) > q.limit) {
        hits.erase(hits.begin() + q.limit, hits.end());
    }
    return {{"ok", true}, {"count", static_cast<int64_t>(hits.size())}, {"hits", hits}};
}

}  // namespace montaduo::application
