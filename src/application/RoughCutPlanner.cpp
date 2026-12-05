#include "RoughCutPlanner.h"
#include <cmath>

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
        if (timeline >= fps * 30) break;  // ~30s trailer budget
    }
    return {{"ok", true}, {"operations", ops}, {"timelineEnd", timeline}, {"fps", fps}};
}

}  // namespace montaduo::application
