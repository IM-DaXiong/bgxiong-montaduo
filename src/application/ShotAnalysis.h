#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <functional>
#include <string>
#include <vector>

namespace manduo::application {

struct ShotAnalysisItemInput {
    std::string itemId;
    std::string assetVersionId;
    int64_t sourceInFrame{-1};
    int64_t sourceOutFrame{-1};
    double threshold{0.35};
    int audioTrack{0};
    bool includeAudio{true};
    bool includeEvents{false};
};

struct ShotAnalysisStartRequest {
    std::string requestId;
    std::vector<ShotAnalysisItemInput> items;
    std::function<void(size_t)> onProgress;
};

struct ShotAnalysisReadRequest {
    std::string analysisRef;
    int64_t revision{0};            // 0 = latest
    std::string view{"summary"};    // "summary" | "shots" | "events" | "audio" | "missing"
    std::string cursor;
    int limit{50};
};

struct ShotAnalysisReviseRequest {
    std::string analysisRef;
    int64_t baseRevision{1};
    std::string requestId;
    nlohmann::json actions = nlohmann::json::array();
};

struct ShotAnalysisExportFramesRequest {
    std::string analysisRef;
    int64_t revision{0};            // 0 = latest
    std::vector<std::string> shotIds;
    std::string itemId;             // optional for explicitTimesMs/explicitFrames
    std::vector<std::string> roles;
    std::vector<int64_t> explicitFrames;
    std::vector<double> explicitTimesMs;
    std::string format{"png"};
    int maxWidth{1280};
};

nlohmann::json startShotAnalysis(project::ProjectStore& store, const ShotAnalysisStartRequest& req);
nlohmann::json readShotAnalysis(const project::ProjectStore& store, const ShotAnalysisReadRequest& req);
nlohmann::json reviseShotAnalysis(project::ProjectStore& store, const ShotAnalysisReviseRequest& req);
nlohmann::json exportShotAnalysisFrames(project::ProjectStore& store, const ShotAnalysisExportFramesRequest& req);

}  // namespace manduo::application
