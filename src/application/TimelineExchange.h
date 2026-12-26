#pragma once

#include "project/ProjectStore.h"
#include <atomic>
#include <nlohmann/json.hpp>

namespace manduo::application {
nlohmann::json timelineExchangeSchema();
nlohmann::json timelineExchange(project::ProjectStore& store, const nlohmann::json& args,
                                const std::atomic<bool>* cancel = nullptr);
}
