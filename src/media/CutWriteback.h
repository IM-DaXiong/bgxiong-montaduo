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

// Detect hard cuts on an already-imported asset, persist candidates into the analysis
// table, and leave the timeline untouched (revision must not change).
nlohmann::json detectCutsForAsset(project::ProjectStore& store, const std::string& assetVersionId,
                                  double threshold = 0.35,
                                  const std::optional<std::filesystem::path>& mediaOverride = std::nullopt);

// Apply previously persisted candidate IDs as splitClip operations.
// mode is "preview" (no write) or "commit". Empty candidateIds means all candidates
// from the analysis row. Never auto-writes from detectCutsForAsset.
nlohmann::json applyPersistedCuts(project::ProjectStore& store, const std::string& analysisId,
                                  const std::string& mode, const std::string& sequenceId,
                                  const std::string& requestId, const std::vector<std::string>& candidateIds,
                                  int64_t expectedRevision = -1);

nlohmann::json analysisToJson(const project::AnalysisRecord& record);

}  // namespace montaduo::media
