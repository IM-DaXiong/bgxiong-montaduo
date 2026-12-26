#pragma once
#include "media/MediaProbe.h"
#include "common/PathUtf8.h"
#include "project/ProjectStore.h"

namespace manduo::project {

// Derived source facts. The content hash binds these to the exact bytes even
// after a project is moved. A missing tag must never become an implicit zero.
inline nlohmann::json sourceIdentity(const media::SourceInfo& info,const std::filesystem::path& file) {
    using J = nlohmann::json;
    const bool hasCode = info.timecodeFrame >= 0;
    return J{
        {"filename",pathToUtf8(file.filename())},{"streamIndex",info.streamIndex},
        {"fps",info.sourceRateKnown ? toJson(info.fps) : J(nullptr)},
        {"timeBase",toJson(info.timeBase)},{"streamStartPts",info.start},
        {"durationPts",info.duration},{"variable",info.variable},
        {"timecode",info.timecode.empty() ? J(nullptr) : J(info.timecode)},
        {"timecodeFrame",hasCode ? J(info.timecodeFrame) : J(nullptr)},
        {"timecodeRate",hasCode ? toJson(info.fps) : J(nullptr)},
        {"dropFrame",hasCode ? J(info.timecode.find(';')!=std::string::npos) : J(nullptr)},
        {"timecodeSource",info.timecodeSource},{"timecodeConflict",info.timecodeConflict},
        {"reel",info.reel.empty() ? J(nullptr) : J(info.reel)},{"reelConflict",info.reelConflict},
        {"width",info.width},{"height",info.height},{"channels",info.channels},
        {"sampleRate",info.sampleRate},{"rotation",info.rotation},{"pixelAspect",toJson(info.pixelAspect)}
    };
}

// Optional, reproducible cache. No alteration of the existing schema version,
// no writes while opening old projects or during exchange preflight.
inline void saveSourceIdentity(sqlite3* db,const AssetVersionRecord& rec) {
    if (!rec.sourceIdentity || !rec.sha256 || rec.sha256->size()!=64) return;
    check(sqlite3_exec(db,
        "CREATE TABLE IF NOT EXISTS source_identity ("
        "asset_version_id TEXT PRIMARY KEY REFERENCES asset_version(asset_version_id) ON DELETE CASCADE,"
        "sha256 TEXT NOT NULL, stream_index INTEGER NOT NULL, facts TEXT NOT NULL)",nullptr,nullptr,nullptr),
        db,"prepare source identity");
    auto stmt=prepare(db,
        "INSERT INTO source_identity(asset_version_id,sha256,stream_index,facts) VALUES(?,?,?,?) "
        "ON CONFLICT(asset_version_id) DO UPDATE SET sha256=excluded.sha256,stream_index=excluded.stream_index,"
        "facts=excluded.facts WHERE source_identity.sha256<>excluded.sha256");
    bindText(stmt.get(),1,rec.assetVersionId);
    bindText(stmt.get(),2,*rec.sha256);
    bindInt64(stmt.get(),3,rec.sourceIdentity->at("streamIndex").get<int>());
    bindText(stmt.get(),4,rec.sourceIdentity->dump(-1,' ',false,nlohmann::json::error_handler_t::replace));
    check(sqlite3_step(stmt.get()),db,"save source identity");
}

inline std::optional<nlohmann::json> readSourceIdentity(sqlite3* db,const Id& version,const std::string& hash) {
    if (sqlite3_table_column_metadata(db,nullptr,"source_identity","facts",nullptr,nullptr,nullptr,nullptr,nullptr)!=SQLITE_OK)
        return {};
    auto stmt=prepare(db,"SELECT facts FROM source_identity WHERE asset_version_id=? AND sha256=?");
    bindText(stmt.get(),1,version);
    bindText(stmt.get(),2,hash);
    const int rc=sqlite3_step(stmt.get());
    check(rc,db,"read source identity");
    if (rc==SQLITE_ROW) return nlohmann::json::parse(columnText(stmt.get(),0));
    return {};
}
}
