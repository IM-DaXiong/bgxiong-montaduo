#pragma once
#include "media/SourceClock.h"
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace montaduo::application {

struct ShotFrameExportRequest {
    std::string assetVersionId;
    std::string analysisRef;
    int64_t analysisRevision{1};
    std::string shotId;
    int64_t shotInFrame{0};
    int64_t shotOutFrame{0};
    std::vector<std::string> roles;         // "first_stable", "sharp_subject", "last_stable", "peak_change", "representative"
    std::vector<int64_t> explicitFrames;    // optional explicit 0-based presentation frames
    std::vector<double> explicitTimesMs;    // optional explicit source timestamps in milliseconds (VFR display-interval query)
    std::string format{"png"};              // "png" or "jpeg"
    int maxWidth{1280};
};

// Export representative or explicitly requested source frames to atomic project export area with sha256 & scoped artifactRef.
nlohmann::json exportShotFrames(project::ProjectStore& store, const ShotFrameExportRequest& req);

// Select best representative frame indices for a shot [inFrame, outFrame) using decoded thumbnails.
nlohmann::json selectShotRepresentativeFrames(const std::filesystem::path& media, const media::SourceClock& clock,
                                              int64_t inFrame, int64_t outFrame);

}  // namespace montaduo::application
