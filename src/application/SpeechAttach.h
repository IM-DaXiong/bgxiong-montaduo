#pragma once
#include <atomic>
#include <nlohmann/json.hpp>

namespace manduo::project { class ProjectStore; }
namespace manduo::application {
nlohmann::json speechSchema();
nlohmann::json speechAttach(project::ProjectStore&, const nlohmann::json&,const std::atomic<bool>&);
}
