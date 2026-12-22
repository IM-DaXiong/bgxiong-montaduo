#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace montaduo::application {

struct EventIndexOptions {
    std::string assetVersionId;
    double startSec{0.0};
    double endSec{0.0};            // 0 = full asset duration
    double sampleFps{2.0};         // sampling rate for continuous-shot motion/quality detection
    double motionThreshold{12.0};  // mean absolute RGB delta threshold for action bursts
    std::string analyzerVersion{"montaduo-event-v1"};
    bool forceRecompute{false};
    nlohmann::json annotations = nlohmann::json::array(); // optional vision/human annotations to merge
};

/** T11 / A05: Index cross-shot and intra-shot continuous events (action bursts, holds,
    blur/exposure anomalies, similarity groups) with cache reuse by
    (assetVersionId, range, analyzerVersion) in ProjectStore::analysis. */
nlohmann::json indexAssetEvents(project::ProjectStore& store, const EventIndexOptions& opts);

struct EventSearchQuery {
    std::string query;
    std::string assetVersionId;
    std::string kind;
    std::string similarityGroup;
    double minConfidence{0.0};
    int limit{50};
};

/** Search indexed events across assets with ranked evidence and time ranges. */
nlohmann::json searchIndexedEvents(const project::ProjectStore& store, const EventSearchQuery& q);

}  // namespace montaduo::application
