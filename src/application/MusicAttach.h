#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <string>

namespace montaduo::application {

/** Build codec operations for an independent music track. Does not write. */
nlohmann::json musicAttachPlan(const nlohmann::json& musicResult,
                               int timelineEndFrames,
                               int fps = 24,
                               const std::string& trackId = "A_music");

/** Register one audio version and commit it onto the run's sequence, or refuse. */
nlohmann::json attachMusic(project::ProjectStore& store, const nlohmann::json& args);

}  // namespace montaduo::application
