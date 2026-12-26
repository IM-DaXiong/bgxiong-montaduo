#pragma once
#include "Session.h"
#include <nlohmann/json.hpp>
namespace manduo::application {
nlohmann::json pendingSfxReviews(project::ProjectStore& store,const Sequence& seq);
nlohmann::json sfxAlignment(project::ProjectStore& store,const Sequence& seq,const nlohmann::json& args);
nlohmann::json attachSfx(Session& session,const nlohmann::json& args);
}
