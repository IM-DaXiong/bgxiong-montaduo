#pragma once
#include "project/ProjectStore.h"
namespace manduo::application {
// No external patch is accepted. The history and compensating edit are local to this project.
nlohmann::json editHistory(project::ProjectStore&, const nlohmann::json&);
nlohmann::json revertEdit(project::ProjectStore&, const nlohmann::json&);
nlohmann::json editHistorySchema();
nlohmann::json revertEditSchema();
ApplyOutcome applyForStore(sqlite3*,const Sequence&,const EditBatch&,nlohmann::json* detail=nullptr);
void recordEditDetail(sqlite3*,const EditBatch&,int64_t revision,const nlohmann::json&);
}
