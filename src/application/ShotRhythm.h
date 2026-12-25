#pragma once
#include "media/SourceClock.h"
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace montaduo::application {

struct ShotSpan {
    std::string shotId;
    int64_t inFrame{0};
    int64_t outFrame{0};
    double inSec{0.0};
    double outSec{0.0};
};

// M06: Compute shot-length rhythm, per-track audio loudness/silence/VAD summary,
// cross-cut dialogue spans (preserving original full sentence ranges), and optional beat evidence.
nlohmann::json analyzeShotRhythm(const project::ProjectStore& store, const std::string& assetVersionId,
                                 const std::filesystem::path& media, const media::SourceClock& clock,
                                 const std::vector<ShotSpan>& shots, int audioTrackOrdinal = 0);

}  // namespace montaduo::application
