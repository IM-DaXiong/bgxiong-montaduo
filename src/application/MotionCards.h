#pragma once
#include "project/ProjectStore.h"

namespace montaduo::application {
// Register a verified, project-owned render and prepare an ordinary edit. Only
// ProjectStore::commit may change the sequence or the undo stack.
nlohmann::json importMotionCard(project::ProjectStore& store, const nlohmann::json& request);
}
