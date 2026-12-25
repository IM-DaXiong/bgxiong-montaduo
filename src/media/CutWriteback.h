#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace montaduo::media {

std::filesystem::path defaultMltPrefix();
bool ensureMediaEngine(std::string* error = nullptr);

// Detect shot boundaries on an already-imported asset, persist immutable analysis revision
// into the analysis table, and leave the timeline untouched (revision must not change).
nlohmann::json detectCutsForAsset(project::ProjectStore& store, const std::string& assetVersionId,
                                  double threshold = 0.35,
                                  const std::optional<std::filesystem::path>& mediaOverride = std::nullopt);

struct ApplyCutsOptions {
    std::string analysisId;
    std::string mode{"preview"};  // "preview" or "commit"
    std::string sequenceId{"seq-1"};
    std::string requestId;
    std::string targetClipId;     // optional: restrict splits to this clip instance & its right-hand chain
    std::string targetTrackId;    // optional: restrict to this track
    bool hasExplicitCandidateIds{false};  // when true and candidateIds.empty() -> explicit no-op
    std::vector<std::string> candidateIds;
    int64_t expectedRevision{-1};
    std::string previewDigest;    // optional: verified on commit to reject stale previews
};

// Apply previously persisted candidate IDs as splitClip operations with exact rational SourceClock mapping.
nlohmann::json applyPersistedCuts(project::ProjectStore& store, const ApplyCutsOptions& opts);

// Backward-compatible overload (legacy callers where empty candidateIds meant all candidates).
nlohmann::json applyPersistedCuts(project::ProjectStore& store, const std::string& analysisId,
                                  const std::string& mode, const std::string& sequenceId,
                                  const std::string& requestId, const std::vector<std::string>& candidateIds,
                                  int64_t expectedRevision = -1);

nlohmann::json analysisToJson(const project::AnalysisRecord& record);

}  // namespace montaduo::media
