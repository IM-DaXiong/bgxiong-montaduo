#pragma once
#include "project/ProjectStore.h"
#include <atomic>

namespace manduo::application {
nlohmann::json multicamSchema();
nlohmann::json multicam(project::ProjectStore& store, const nlohmann::json& args,
                        const std::atomic_bool* cancel = nullptr);
}
