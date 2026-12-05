#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace montaduo::application {

/** Decide how to place a finished music file onto an independent audio track. */
nlohmann::json musicAttachPlan(const nlohmann::json& musicResult,
                               int timelineEndFrames,
                               int fps = 24,
                               const std::string& trackId = "A_music");

}  // namespace montaduo::application
