#pragma once
#include "Session.h"
#include <nlohmann/json.hpp>
namespace manduo::application {
nlohmann::json attachSfx(Session& session,const nlohmann::json& args);
}
