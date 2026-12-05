#include "MusicAttach.h"
#include <algorithm>
#include <cmath>

namespace montaduo::application {

nlohmann::json musicAttachPlan(const nlohmann::json& musicResult,
                               int timelineEndFrames,
                               int fps,
                               const std::string& trackId) {
    if (!musicResult.value("ok", false)) {
        return {{"ok", false}, {"error", {{"code", "music_failed"}, {"message", musicResult.value("error", "music failed")}}}};
    }
    if (musicResult.value("cancelled", false) || musicResult.value("stopped", false)) {
        return {{"ok", true}, {"attached", false}, {"reason", "run_stopped_keep_host_history"}};
    }
    const auto path = musicResult.value("mediaPath", "");
    const auto assetId = musicResult.value("assetVersionId", musicResult.value("historyId", "music-1"));
    if (path.empty()) {
        return {{"ok", false}, {"error", {{"code", "music_missing_file"}, {"message", "no mediaPath"}}}};
    }
    double durSec = musicResult.value("durationSec", 0.0);
    int frames = durSec > 0 ? static_cast<int>(std::lround(durSec * fps)) : timelineEndFrames;
    if (frames > timelineEndFrames && timelineEndFrames > 0) frames = timelineEndFrames;  // trim long
    nlohmann::json ops = nlohmann::json::array();
    ops.push_back({{"op", "addTrack"}, {"trackId", trackId}, {"kind", "audio"}});
    ops.push_back({
        {"op", "insertClip"},
        {"clipId", "music-clip-1"},
        {"trackId", trackId},
        {"assetVersionId", assetId},
        {"timelineBegin", 0},
        {"timelineEnd", std::max(1, frames)},
    });
    ops.push_back({{"op", "setAudioParams"}, {"clipId", "music-clip-1"}, {"gainDb", -6.0}});
    return {{"ok", true}, {"attached", true}, {"operations", ops}, {"frames", frames}};
}

}  // namespace montaduo::application
