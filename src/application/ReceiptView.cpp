#include "ReceiptView.h"
#include <algorithm>
#include <vector>

namespace montaduo::application {

nlohmann::json projectReceiptSummary(const nlohmann::json& full,
                                     const std::string& receiptRef,
                                     const std::string& kind) {
    nlohmann::json out = nlohmann::json::object();
    out["view"] = "summary";
    out["kind"] = kind;
    if (!receiptRef.empty()) out["receiptRef"] = receiptRef;

    const std::vector<const char*> keepScalarKeys = {
        "ok",
        "status",
        "state",
        "code",
        "errorCode",
        "message",
        "errorMessage",
        "retryable",
        "sequenceId",
        "revision",
        "frozenRevision",
        "receiptId",
        "undoToken",
        "jobId",
        "planRef",
        "previewRef",
        "outputPath",
        "filePath",
        "frames",
        "totalFrames",
        "timelineEnd",
        "width",
        "height",
        "fps",
        "encoder",
        "hwAccel",
        "coverage",
        "mediaError",
        "reusedTempVerification",
        "cacheHit",
        "engineCacheHit",
        "totalCount",
        "succeededCount",
        "failedCount",
        "cancelledCount",
    };
    for (const char* k : keepScalarKeys) {
        if (full.contains(k)) out[k] = full[k];
    }
    if (full.contains("error") && (full["error"].is_string() || full["error"].is_object())) {
        out["error"] = full["error"];
    }
    if (full.contains("frameRate") && full["frameRate"].is_object()) {
        out["frameRate"] = full["frameRate"];
    }
    if (full.contains("counts") && full["counts"].is_object()) {
        out["counts"] = full["counts"];
    }

    // Preserve issue counts without embedding full per-frame / per-clip payloads.
    for (const char* arrKey : {"clips", "artifacts", "issues", "timelineIssues", "mediaIssues", "skipped", "decisionBindings", "items", "results"}) {
        if (full.contains(arrKey) && full[arrKey].is_array()) {
            out[std::string(arrKey) + "Count"] = full[arrKey].size();
        }
    }
    if (full.contains("unverified") && full["unverified"].is_array()) {
        out["unverified"] = full["unverified"];
    }
    return out;
}

nlohmann::json paginateReceiptSection(const nlohmann::json& full,
                                      const std::string& section,
                                      size_t offset,
                                      size_t limit) {
    if (!full.is_object() || !full.contains(section) || !full[section].is_array()) {
        return {
            {"ok", false},
            {"code", "section_not_found"},
            {"section", section},
        };
    }
    const auto& arr = full[section];
    const size_t total = arr.size();
    const size_t clampedLimit = std::clamp<size_t>(limit == 0 ? 50 : limit, 1, 200);
    const size_t start = std::min(offset, total);
    const size_t end = std::min(start + clampedLimit, total);
    nlohmann::json slice = nlohmann::json::array();
    for (size_t i = start; i < end; ++i) slice.push_back(arr[i]);
    return {
        {"ok", true},
        {"section", section},
        {"offset", start},
        {"limit", clampedLimit},
        {"totalCount", total},
        {"truncated", end < total},
        {"items", std::move(slice)},
    };
}

}  // namespace montaduo::application
