#include "RoughCutPlanner.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace montaduo::application {

nlohmann::json RoughCutPlanner::planInserts(const nlohmann::json& rankedRows,
                                            const std::string& sequenceId,
                                            const std::string& trackId,
                                            int fps) {
    nlohmann::json ops = nlohmann::json::array();
    int timeline = 0;
    int index = 0;
    const auto rows = rankedRows.is_array() ? rankedRows : rankedRows.value("rows", nlohmann::json::array());
    for (const auto& row : rows) {
        const auto asset = row.value("assetVersionId", "");
        if (asset.empty()) continue;
        const double durSec = row.value("durationSec", 2.0);
        int frames = std::max(1, static_cast<int>(std::lround(durSec * fps)));
        if (row.contains("sourceIn") && row.contains("sourceOut")) {
            frames = std::max(1, row.value("sourceOut", 0) - row.value("sourceIn", 0));
        }
        const int begin = timeline;
        const int end = timeline + frames;
        ops.push_back({
            {"op", "insertClip"},
            {"clipId", "rc-" + std::to_string(++index)},
            {"trackId", trackId},
            {"assetVersionId", asset},
            {"timelineBegin", begin},
            {"timelineEnd", end},
            {"sourceStartPts", row.value("sourceIn", 0)},
            {"sequenceId", sequenceId},
        });
        timeline = end;
        if (timeline >= fps * 30) break;  // ~30s trailer budget (legacy v1)
    }
    return {{"ok", true}, {"operations", ops}, {"timelineEnd", timeline}, {"fps", fps}};
}

nlohmann::json RoughCutPlanner::planDecisions(const nlohmann::json& decisionsDoc,
                                              const std::string& projectId,
                                              const std::string& sequenceId,
                                              int64_t expectedRevision,
                                              const std::string& requestId,
                                              const std::string& trackId,
                                              Rational sequenceFps,
                                              const std::vector<std::pair<int64_t, int64_t>>& forbiddenRanges,
                                              bool strict) {
    if (!decisionsDoc.is_object() || !decisionsDoc.contains("decisions") || !decisionsDoc["decisions"].is_array()) {
        return {{"ok", false}, {"error", {{"code", "invalid_decisions"}, {"message", "decisions array is required"}}}};
    }
    if (sequenceFps.num <= 0 || sequenceFps.den <= 0) {
        return {{"ok", false}, {"error", {{"code", "invalid_fps"}, {"message", "sequenceFps must be positive"}}}};
    }

    struct Entry {
        int order{0};
        size_t idx{0};
        const nlohmann::json* obj{nullptr};
    };
    std::vector<Entry> sorted;
    const auto& arr = decisionsDoc["decisions"];
    sorted.reserve(arr.size());
    for (size_t i = 0; i < arr.size(); ++i) {
        if (!arr[i].is_object()) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "invalid_decision_item"}, {"message", "decision item at index " + std::to_string(i) + " must be an object"}}}};
            }
            continue;
        }
        sorted.push_back({arr[i].value("order", int(i)), i, &arr[i]});
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
        return a.order != b.order ? a.order < b.order : a.idx < b.idx;
    });

    nlohmann::json ops = nlohmann::json::array();
    nlohmann::json bindings = nlohmann::json::array();
    nlohmann::json skipped = nlohmann::json::array();
    std::vector<std::string> seenIds;
    int64_t timeline = 0;
    Rational accumSeconds{0, 1};
    int clipSeq = 0;

    for (const auto& e : sorted) {
        const auto& d = *e.obj;
        const auto decisionId = d.value("decisionId", "");
        const auto assetId = d.value("assetVersionId", "");
        const int64_t inPts = d.value("sourceInPts", int64_t{0});
        const int64_t outPts = d.value("sourceOutPts", int64_t{0});
        if (decisionId.empty() || assetId.empty() || inPts < 0 || outPts <= inPts ||
            !d.contains("timeBase") || !d["timeBase"].is_object()) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "invalid_decision_fields"}, {"decisionId", decisionId}, {"message", "decisionId, assetVersionId, 0 <= sourceInPts < sourceOutPts, and timeBase object are required"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "missing_or_invalid_fields"}});
            continue;
        }
        if (std::find(seenIds.begin(), seenIds.end(), decisionId) != seenIds.end()) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "duplicate_decision_id"}, {"decisionId", decisionId}, {"message", "duplicate decisionId"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "duplicate_decision_id"}});
            continue;
        }
        seenIds.push_back(decisionId);

        const int64_t tbNum = d["timeBase"].value("num", int64_t{0});
        const int64_t tbDen = d["timeBase"].value("den", int64_t{0});
        if (tbNum <= 0 || tbDen <= 0) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "invalid_timeBase"}, {"decisionId", decisionId}, {"message", "timeBase num/den must be positive"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "invalid_timeBase"}});
            continue;
        }
        bool blocked = false;
        for (const auto& [fb, fe] : forbiddenRanges) {
            if (inPts < fe && outPts > fb) { blocked = true; break; }
        }
        if (blocked) {
            if (strict) {
                return {{"ok", false}, {"error", {{"code", "overlaps_forbidden_range"}, {"decisionId", decisionId}, {"message", "decision overlaps forbidden range"}}}};
            }
            skipped.push_back({{"decisionId", decisionId}, {"reason", "overlaps_forbidden_range"}});
            continue;
        }
        const int64_t deltaPts = outPts - inPts;
        int64_t nextBoundary = 0;
        Rational nextAccum = accumSeconds;
        try {
            const int64_t g = std::gcd(deltaPts, tbDen);
            const int64_t secNum = mulDivRound(deltaPts / g, tbNum, 1);
            const int64_t secDen = tbDen / g;
            nextAccum = addRationals(accumSeconds, Rational{secNum, secDen});
            nextBoundary = secondsToProjectFrameHalfUp(nextAccum, sequenceFps);
        } catch (const std::exception&) {
            return {{"ok", false}, {"error", {{"code", "duration_overflow"}, {"decisionId", decisionId}, {"message", "rational frame conversion overflow"}}}};
        }
        const int64_t frames = nextBoundary - timeline;
        if (frames <= 0) {
            return {{"ok", false}, {"error", {{"code", "zero_frame_duration"}, {"decisionId", decisionId}, {"message", "decision quantized to zero timeline frames"}}}};
        }
        const int64_t begin = timeline;
        const int64_t end = nextBoundary;
        accumSeconds = nextAccum;
        const std::string clipId = "dec-" + std::to_string(++clipSeq) + "-" + decisionId;

        ops.push_back({
            {"op", "insertClip"},
            {"clipId", clipId},
            {"trackId", trackId},
            {"assetVersionId", assetId},
            {"sourceStart", {{"pts", inPts}, {"timeBase", {{"num", tbNum}, {"den", tbDen}}}}},
            {"sourceEnd", {{"pts", outPts}, {"timeBase", {{"num", tbNum}, {"den", tbDen}}}}},
            {"timeline", {{"begin", begin}, {"end", end}}}
        });
        bindings.push_back({
            {"decisionId", decisionId},
            {"clipId", clipId},
            {"assetVersionId", assetId},
            {"timeline", {{"begin", begin}, {"end", end}}},
            {"reason", d.contains("reason") ? d["reason"] : nlohmann::json(nullptr)},
            {"evidence", d.contains("evidence") ? d["evidence"] : nlohmann::json(nullptr)}
        });
        timeline = end;
    }

    return {
        {"ok", true},
        {"batch", {
            {"requestId", requestId},
            {"projectId", projectId},
            {"sequenceId", sequenceId},
            {"expectedRevision", expectedRevision},
            {"summary", "planned from roughcut decisions (" + std::to_string(ops.size()) + " clips)"},
            {"operations", ops}
        }},
        {"decisionBindings", bindings},
        {"skipped", skipped},
        {"timelineEnd", timeline},
        {"sequenceFps", {{"num", sequenceFps.num}, {"den", sequenceFps.den}}}
    };
}

}  // namespace montaduo::application
