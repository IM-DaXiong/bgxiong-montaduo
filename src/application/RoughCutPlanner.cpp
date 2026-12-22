#include "RoughCutPlanner.h"
#include <algorithm>
#include <cmath>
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
                                              const std::vector<std::pair<int64_t, int64_t>>& forbiddenRanges) {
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
        if (!arr[i].is_object()) continue;
        sorted.push_back({arr[i].value("order", int(i)), i, &arr[i]});
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
        return a.order != b.order ? a.order < b.order : a.idx < b.idx;
    });

    nlohmann::json ops = nlohmann::json::array();
    nlohmann::json bindings = nlohmann::json::array();
    nlohmann::json skipped = nlohmann::json::array();
    int64_t timeline = 0;
    int clipSeq = 0;

    for (const auto& e : sorted) {
        const auto& d = *e.obj;
        const auto decisionId = d.value("decisionId", "");
        const auto assetId = d.value("assetVersionId", "");
        const int64_t inPts = d.value("sourceInPts", int64_t{0});
        const int64_t outPts = d.value("sourceOutPts", int64_t{0});
        if (decisionId.empty() || assetId.empty() || outPts <= inPts ||
            !d.contains("timeBase") || !d["timeBase"].is_object()) {
            skipped.push_back({{"decisionId", decisionId}, {"reason", "missing_or_invalid_fields"}});
            continue;
        }
        const int64_t tbNum = d["timeBase"].value("num", int64_t{0});
        const int64_t tbDen = d["timeBase"].value("den", int64_t{0});
        if (tbNum <= 0 || tbDen <= 0) {
            skipped.push_back({{"decisionId", decisionId}, {"reason", "invalid_timeBase"}});
            continue;
        }
        bool blocked = false;
        for (const auto& [fb, fe] : forbiddenRanges) {
            if (inPts < fe && outPts > fb) { blocked = true; break; }
        }
        if (blocked) {
            skipped.push_back({{"decisionId", decisionId}, {"reason", "overlaps_forbidden_range"}});
            continue;
        }
        const int64_t deltaPts = outPts - inPts;
        const int64_t g1 = std::gcd(tbNum, sequenceFps.den);
        const int64_t g2 = std::gcd(tbDen, sequenceFps.num);
        const int64_t num = (tbNum / g1) * (sequenceFps.num / g2);
        const int64_t den = (tbDen / g2) * (sequenceFps.den / g1);
        const int64_t frames = std::max<int64_t>(1, mulDivRound(deltaPts, num, den));
        const int64_t begin = timeline;
        const int64_t end = timeline + frames;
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
