#include "application/EditRevert.h"
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <chrono>
#include <unordered_map>
#include "Sha256.h"
#include "common/PathUtf8.h"
#include <cstdlib>
#include <cstdio>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "ProjectStore.h"
#include "SourceIdentity.h"
#include "domain/SpeedMap.h"
#include "application/RoughCutRun.h"
#include "Schema.h"
#include "SearchNormalize.h"
#include <unordered_set>
#include <chrono>
#include <thread>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace manduo::project {
namespace {

void waitRoughCutBarrier(const char* envName) {
    const char* path = std::getenv(envName);
    if (!path || !*path) return;
    for (int i = 0; i < 2000; ++i) {
        if (std::ifstream(path).good()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

std::string nowIso() {
    const auto now = std::chrono::system_clock::now();
    const auto t = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    std::ostringstream os;
    os << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return os.str();
}

std::string defaultTracksSql(const std::string& sequenceId) {
    // Two video tracks (top-to-bottom) and three audio tracks: matches the P0 graph shape.
    return
        "INSERT INTO track(track_id,sequence_id,kind,track_index,locked,muted,gain_db) VALUES"
        "('V1','" + sequenceId + "','video',0,0,0,0),"
        "('V2','" + sequenceId + "','video',1,0,0,0),"
        "('A1','" + sequenceId + "','audio',0,0,0,0),"
        "('A2','" + sequenceId + "','audio',1,0,0,0),"
        "('A3','" + sequenceId + "','audio',2,0,0,0);";
}

nlohmann::json receiptJson(const CommitResult& result, const EditBatch& batch) {
    nlohmann::json changes = nlohmann::json::array();
    for (const auto& c : result.changes) changes.push_back(changeToJson(c));
    return {{"receiptId", result.receiptId},
            {"requestId", batch.requestId},
            {"projectId", batch.projectId},
            {"sequenceId", batch.sequenceId},
            {"revision", result.newRevision},
            {"undoToken", result.undoToken},
            {"newClipIds", result.newClipIds},
            {"changes", changes}};
}

}  // namespace


static void ensureBin(sqlite3* db) {
    check(sqlite3_exec(db, R"SQL(
        CREATE TABLE IF NOT EXISTS canvas_title(
            node_id TEXT PRIMARY KEY, title TEXT NOT NULL, normalized TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS canvas_import_alias(
            version_id TEXT PRIMARY KEY, original TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS canvas_local_alias(version_id TEXT PRIMARY KEY);
        CREATE INDEX IF NOT EXISTS ix_intent_asset ON intent(asset_version_id,revision);
        CREATE INDEX IF NOT EXISTS ix_generation_asset ON generation(asset_version_id);
        CREATE INDEX IF NOT EXISTS ix_token_asset ON short_token(asset_version_id);
        CREATE INDEX IF NOT EXISTS ix_clip_asset ON clip(asset_version_id);
        CREATE TABLE IF NOT EXISTS sequence_markers (
            sequence_id TEXT PRIMARY KEY REFERENCES sequence(sequence_id) ON DELETE CASCADE, markers TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS sequence_captions (
            sequence_id TEXT PRIMARY KEY REFERENCES sequence(sequence_id) ON DELETE CASCADE, cues TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS clip_visual (
            clip_id TEXT PRIMARY KEY REFERENCES clip(clip_id) ON DELETE CASCADE, params TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS clip_speed (
            clip_id TEXT PRIMARY KEY REFERENCES clip(clip_id) ON DELETE CASCADE, params TEXT NOT NULL);
        CREATE TABLE IF NOT EXISTS clip_balance (
           clip_id TEXT PRIMARY KEY REFERENCES clip(clip_id) ON DELETE CASCADE,pan REAL NOT NULL
        );
        CREATE TABLE IF NOT EXISTS track_balance (
           track_id TEXT PRIMARY KEY REFERENCES track(track_id) ON DELETE CASCADE,pan REAL NOT NULL
        );
        CREATE TABLE IF NOT EXISTS track_state (
           track_id TEXT PRIMARY KEY REFERENCES track(track_id) ON DELETE CASCADE,
           name TEXT NOT NULL,hidden INTEGER NOT NULL,solo INTEGER NOT NULL,target INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS clip_group (
           clip_id TEXT PRIMARY KEY REFERENCES clip(clip_id) ON DELETE CASCADE, group_id TEXT NOT NULL
        );
        CREATE TABLE IF NOT EXISTS bin_state (
            id TEXT PRIMARY KEY REFERENCES asset_version(asset_version_id) ON DELETE CASCADE,
            folder TEXT NOT NULL DEFAULT '', favorite INTEGER NOT NULL DEFAULT 0,
            removed INTEGER NOT NULL DEFAULT 0
        );
    )SQL", nullptr,nullptr,nullptr),db,"bin metadata");
}

// Save-as preserves the project ID, revision and edit receipts. Include the
// open database path so that copied receipts cannot edit a different instance.
Id historyToken(const ProjectStore& store, const char* action, int64_t revision, const Id& requestId) {
    const auto key = nlohmann::json::array({
        sqlite3_db_filename(store.raw(), "main"), store.projectId(), action, revision, requestId
    });
    // Old redo readers parse a decimal prefix after "undo-" with stoll.
    return std::string(action) + "-v2-" + sha256Bytes(key.dump());
}

void ensureHistory(sqlite3* db) {
    check(sqlite3_exec(db,
                       "CREATE TABLE IF NOT EXISTS history_stack ("
                       "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                       "kind TEXT NOT NULL,"
                       "revision INTEGER NOT NULL,"
                       "snapshot_json TEXT NOT NULL,"
                       "request_id TEXT);",
                       nullptr, nullptr, nullptr),
          db, "history_stack schema");
}

void persistHistory(sqlite3* db, const HistoryStack& undo, const HistoryStack& redo) {
    ensureHistory(db);
    check(sqlite3_exec(db, "DELETE FROM history_stack;", nullptr, nullptr, nullptr), db, "clear history_stack");
    auto insertAll = [&](const char* kind, const HistoryStack& items) {
        for (const auto& item : items) {
            const auto& state = *item;
            auto stmt = prepare(db, "INSERT INTO history_stack(kind,revision,snapshot_json,request_id) VALUES(?,?,?,?)");
            bindText(stmt.get(), 1, kind);
            bindInt64(stmt.get(), 2, state.revision);
            bindText(stmt.get(), 3, state.snapshotJson);
            bindText(stmt.get(), 4, state.requestId);
            check(sqlite3_step(stmt.get()), db, "insert history");
        }
    };
    insertAll("undo", undo);
    insertAll("redo", redo);
}

// The revision guard and transaction cover both the sequence and its history.
// A normal edit keeps the existing prefix. Rewriting up to 50 large snapshots
// on every pointer release makes a long editing session progressively slower.
void appendHistory(sqlite3* db, const HistoryStack& pending) {
    const auto& state = *pending.back();
    check(sqlite3_exec(db, "DELETE FROM history_stack WHERE kind='redo'", nullptr, nullptr, nullptr),
          db, "clear redo");
    auto stmt = prepare(db, "INSERT INTO history_stack(kind,revision,snapshot_json,request_id) VALUES('undo',?,?,?)");
    bindInt64(stmt.get(), 1, state.revision);
    bindText(stmt.get(), 2, state.snapshotJson);
    bindText(stmt.get(), 3, state.requestId);
    check(sqlite3_step(stmt.get()), db, "insert history");
    auto prune = prepare(db, "DELETE FROM history_stack WHERE id <= (SELECT id FROM history_stack "
                             "WHERE kind='undo' ORDER BY id DESC LIMIT 1 OFFSET ?)");
    bindInt64(prune.get(), 1, static_cast<int64_t>(pending.size()));
    check(sqlite3_step(prune.get()), db, "prune history");
}

void loadHistory(sqlite3* db, HistoryStack& undo, HistoryStack& redo) {
    ensureHistory(db);
    auto stmt = prepare(db, "SELECT kind,revision,snapshot_json,request_id FROM history_stack ORDER BY id");
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        UndoState state;
        state.revision = sqlite3_column_int64(stmt.get(), 1);
        state.snapshotJson = columnText(stmt.get(), 2);
        state.requestId = columnText(stmt.get(), 3);
        const auto kind = columnText(stmt.get(), 0);
        (kind == "redo" ? redo : undo).push_back(std::make_shared<const UndoState>(std::move(state)));
    }
}

ProjectStore ProjectStore::create(const std::filesystem::path& directory, const std::string& projectId,
                                  const std::string& name, Rational frameRate, int width, int height) {
    if (width<16 || height<16 || width>8192 || height>8192 || width%2 || height%2)
        throw std::invalid_argument("Unsupported project dimensions");
    std::error_code ec;
    if (std::filesystem::exists(directory / "project.montaduo"))
        throw std::runtime_error("此目录已有旧版工程，请选择新目录。");
    std::filesystem::create_directories(directory, ec);
    const auto dbPath = directory / "project.manduo";
    // Refuse any existing library file (including empty sentinels) or same-named directory before side dirs.
    if (std::filesystem::exists(dbPath)) {
        throw std::runtime_error("refusing to overwrite existing project at " + pathToUtf8(dbPath));
    }
    const auto lockPath = directory / "project.manduo.creating";
    FILE* lockFile = nullptr;
#if defined(_WIN32)
    if (_wfopen_s(&lockFile, lockPath.wstring().c_str(), L"wxb") != 0 || lockFile == nullptr) {
        throw std::runtime_error("project create already in progress at " + pathToUtf8(directory));
    }
#else
    lockFile = std::fopen(pathToUtf8(lockPath).c_str(), "wxb");
    if (!lockFile) {
        throw std::runtime_error("project create already in progress at " + pathToUtf8(directory));
    }
#endif
    struct LockGuard {
        FILE* f;
        std::filesystem::path path;
        ~LockGuard() {
            if (f) std::fclose(f);
            std::error_code ignore;
            std::filesystem::remove(path, ignore);
        }
    } lockGuard{lockFile, lockPath};
    std::fputs("creating\n", lockFile);
    std::fflush(lockFile);
    if (std::filesystem::exists(dbPath)) {
        throw std::runtime_error("refusing to overwrite existing project at " + pathToUtf8(dbPath));
    }
    std::filesystem::create_directories(directory / "media");
    std::filesystem::create_directories(directory / "exports");
    auto rate = frameRate.reduced();
    if (!isSupportedProjectRate(rate)) {
        // Still allowed if the caller records a custom rate, but first-release templates use the supported set.
    }
    ProjectStore store;
    store.root_ = std::filesystem::absolute(directory);
    store.projectId_ = projectId;
    store.db_ = openDb(pathToUtf8(dbPath));
    Transaction tx(store.db_.get());
    check(sqlite3_exec(store.db_.get(), std::string(kSchemaSql).c_str(), nullptr, nullptr, nullptr), store.db_.get(),
          "schema");
    auto stmt = prepare(store.db_.get(),
                        "INSERT INTO project(project_id,name,created_at,schema_version,frame_rate_num,frame_rate_den,width,"
                        "height,audio_sample_rate,audio_channels,color_space) VALUES(?,?,?,?,?,?,?,?,?,?,?)");
    bindText(stmt.get(), 1, projectId);
    bindText(stmt.get(), 2, name);
    bindText(stmt.get(), 3, nowIso());
    bindInt64(stmt.get(), 4, kSchemaVersion);
    bindInt64(stmt.get(), 5, rate.num);
    bindInt64(stmt.get(), 6, rate.den);
    bindInt64(stmt.get(), 7, width);
    bindInt64(stmt.get(), 8, height);
    bindInt64(stmt.get(), 9, 48000);
    bindInt64(stmt.get(), 10, 2);
    bindText(stmt.get(), 11, "Rec.709");
    check(sqlite3_step(stmt.get()), store.db_.get(), "insert project");
    check(sqlite3_exec(store.db_.get(), ("INSERT INTO schema_version(version) VALUES(" + std::to_string(kSchemaVersion) + ");").c_str(), nullptr, nullptr, nullptr),
          store.db_.get(), "schema_version");
    {
        auto r = prepare(store.db_.get(),
                         "INSERT INTO revision(revision,created_at,request_id,summary) VALUES(0,?,NULL,'create')");
        bindText(r.get(), 1, nowIso());
        check(sqlite3_step(r.get()), store.db_.get(), "revision0");
    }
    const std::string sequenceId = "seq-1";
    auto seq = prepare(store.db_.get(),
                       "INSERT INTO sequence(sequence_id,name,frame_rate_num,frame_rate_den,width,height,audio_sample_rate,"
                       "audio_channels,color_space) VALUES(?,?,?,?,?,?,?,?,?)");
    bindText(seq.get(), 1, sequenceId);
    bindText(seq.get(), 2, "Sequence 1");
    bindInt64(seq.get(), 3, rate.num);
    bindInt64(seq.get(), 4, rate.den);
    bindInt64(seq.get(), 5, width);
    bindInt64(seq.get(), 6, height);
    bindInt64(seq.get(), 7, 48000);
    bindInt64(seq.get(), 8, 2);
    bindText(seq.get(), 9, "Rec.709");
    check(sqlite3_step(seq.get()), store.db_.get(), "sequence");
    check(sqlite3_exec(store.db_.get(), defaultTracksSql(sequenceId).c_str(), nullptr, nullptr, nullptr), store.db_.get(),
          "tracks");
    ensureBin(store.db_.get());
    ensureHistory(store.db_.get());
    manduo::application::ensureRoughCutSchema(store.db_.get());
    tx.commit();
    return store;
}

ProjectStore ProjectStore::open(const std::filesystem::path& directory) {
    const auto dbPath = directory / "project.manduo";
    if (!std::filesystem::exists(dbPath)) throw std::runtime_error("missing project.manduo in " + directory.string());
    ProjectStore store;
    store.root_ = std::filesystem::absolute(directory);
    store.db_ = openDb(pathToUtf8(dbPath));
    auto stmt = prepare(store.db_.get(), "SELECT project_id, schema_version FROM project LIMIT 1");
    const auto rc = sqlite3_step(stmt.get());
    check(rc, store.db_.get(), "read project");
    if (rc != SQLITE_ROW) throw std::runtime_error("project table is empty");
    store.projectId_ = columnText(stmt.get(), 0);
    const auto version = sqlite3_column_int(stmt.get(), 1);
    if (version > kSchemaVersion) {
        throw std::runtime_error("unsupported schema_version " + std::to_string(version));
    }
    stmt.reset();
    if (version < 1) throw std::runtime_error("invalid schema_version");
    if (version < kSchemaVersion) {
        // SQLite produces a consistent standalone copy, including committed WAL data.
        auto backup = prepare(store.db_.get(), "VACUUM INTO ?");
        const auto suffix = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
        const auto safePath=pathToUtf8(directory / ("pre-v" + std::to_string(kSchemaVersion) + "-" + suffix + ".manduo"));
        bindText(backup.get(),1,safePath);
        check(sqlite3_step(backup.get()), store.db_.get(), "backup before schema migration");
        backup.reset();
        {
            sqlite3* raw=nullptr;
            const int opened=sqlite3_open_v2(safePath.c_str(),&raw,SQLITE_OPEN_READONLY,nullptr);
            DbPtr copy(raw);
            if (opened!=SQLITE_OK) throw std::runtime_error("无法重开升级备份，请检查磁盘和目录权限");
            auto integrity=prepare(raw,"PRAGMA quick_check");
            auto identity=prepare(raw,"SELECT project_id,schema_version FROM project LIMIT 1");
            if (sqlite3_step(integrity.get())!=SQLITE_ROW || columnText(integrity.get(),0)!="ok" ||
                sqlite3_step(identity.get())!=SQLITE_ROW || columnText(identity.get(),0)!=store.projectId_ ||
                sqlite3_column_int(identity.get(),1)!=version)
                throw std::runtime_error("升级备份校验未通过，原工程未升级");
        }
        Transaction migrateTx(store.db_.get());
        // Re-apply additive IF NOT EXISTS statements for the current schema.
        check(sqlite3_exec(store.db_.get(), std::string(kSchemaSql).c_str(), nullptr, nullptr, nullptr), store.db_.get(),
              "schema migrate");
        auto fields = prepare(store.db_.get(), "SELECT 1 FROM pragma_table_info('clip') WHERE name='picture_only'");
        const auto found = sqlite3_step(fields.get());
        check(found, store.db_.get(), "check clip schema");
        fields.reset();
        if (found == SQLITE_DONE)
            check(sqlite3_exec(store.db_.get(), "ALTER TABLE clip ADD COLUMN picture_only INTEGER NOT NULL DEFAULT 0",
                               nullptr, nullptr, nullptr), store.db_.get(), "add audio routing");
        auto ensureCol = [&](const char* table, const char* col, const char* ddl) {
            auto chk = prepare(store.db_.get(), std::string("SELECT 1 FROM pragma_table_info('") + table + "') WHERE name=?");
            bindText(chk.get(), 1, col);
            const auto st = sqlite3_step(chk.get());
            check(st, store.db_.get(), "check column");
            chk.reset();
            if (st == SQLITE_DONE) {
                check(sqlite3_exec(store.db_.get(), ddl, nullptr, nullptr, nullptr), store.db_.get(), ddl);
            }
        };
        ensureCol("asset_version", "context_id", "ALTER TABLE asset_version ADD COLUMN context_id TEXT");
        ensureCol("asset_version", "play_order", "ALTER TABLE asset_version ADD COLUMN play_order INTEGER");
        ensureCol("asset_version", "stage", "ALTER TABLE asset_version ADD COLUMN stage TEXT");
        ensureCol("asset_version", "draft_json", "ALTER TABLE asset_version ADD COLUMN draft_json TEXT");
        ensureCol("asset_version", "intent_source_json", "ALTER TABLE asset_version ADD COLUMN intent_source_json TEXT");
        ensureCol("intent", "plan_artifact_id", "ALTER TABLE intent ADD COLUMN plan_artifact_id TEXT");
        ensureCol("intent", "source_revision", "ALTER TABLE intent ADD COLUMN source_revision TEXT");
        ensureCol("intent", "source_digest", "ALTER TABLE intent ADD COLUMN source_digest TEXT");
        ensureCol("intent", "redacted", "ALTER TABLE intent ADD COLUMN redacted INTEGER NOT NULL DEFAULT 0");
        ensureCol("intent", "legacy_revision", "ALTER TABLE intent ADD COLUMN legacy_revision INTEGER");
        ensureCol("generation", "prompt_channels_json", "ALTER TABLE generation ADD COLUMN prompt_channels_json TEXT");
        ensureCol("generation", "evidence_source", "ALTER TABLE generation ADD COLUMN evidence_source TEXT NOT NULL DEFAULT 'legacy_snapshot'");
        ensureCol("generation", "redacted", "ALTER TABLE generation ADD COLUMN redacted INTEGER NOT NULL DEFAULT 0");
        ensureCol("generation", "revision", "ALTER TABLE generation ADD COLUMN revision INTEGER NOT NULL DEFAULT 1");

        if (version < 6) {
            // §5.3: Only strip editor_notes on legacy fixed-key import rows where it is provably
            // an exact duplicate of the sole generation.prompt for that version.
            check(sqlite3_exec(store.db_.get(),
                "UPDATE intent SET editor_notes = NULL "
                "WHERE intent_id LIKE 'intent-%' AND author_kind='import' "
                "AND (author IS NULL OR author='') AND revision=1 AND editor_notes IS NOT NULL "
                "AND (SELECT count(*) FROM generation g WHERE g.asset_version_id=intent.asset_version_id)=1 "
                "AND editor_notes = (SELECT g.prompt FROM generation g WHERE g.asset_version_id=intent.asset_version_id LIMIT 1);",
                nullptr, nullptr, nullptr), store.db_.get(), "clean legacy duplicate prompt in editor_notes");

            // Resolve any duplicate (asset_version_id, author_kind, revision) losslessly before creating unique index.
            {
                auto dups = prepare(store.db_.get(),
                    "SELECT asset_version_id, author_kind FROM intent GROUP BY asset_version_id, author_kind, revision HAVING count(*) > 1");
                std::vector<std::pair<std::string, std::string>> pairs;
                while (sqlite3_step(dups.get()) == SQLITE_ROW) {
                    pairs.emplace_back(columnText(dups.get(), 0), columnText(dups.get(), 1));
                }
                dups.reset();
                for (const auto& [av, ak] : pairs) {
                    auto rows = prepare(store.db_.get(),
                        "SELECT intent_id, revision FROM intent WHERE asset_version_id=? AND author_kind=? ORDER BY created_at ASC, intent_id ASC");
                    bindText(rows.get(), 1, av);
                    bindText(rows.get(), 2, ak);
                    std::vector<std::pair<std::string, int>> items;
                    while (sqlite3_step(rows.get()) == SQLITE_ROW) {
                        items.emplace_back(columnText(rows.get(), 0), sqlite3_column_int(rows.get(), 1));
                    }
                    rows.reset();
                    // First shift to negative temporary revisions to avoid collisions, then assign 1..N
                    int seq = 0;
                    for (const auto& [iid, oldRev] : items) {
                        ++seq;
                        auto u = prepare(store.db_.get(), "UPDATE intent SET legacy_revision=COALESCE(legacy_revision, ?), revision=? WHERE intent_id=?");
                        bindInt64(u.get(), 1, oldRev);
                        bindInt64(u.get(), 2, -seq);
                        bindText(u.get(), 3, iid);
                        check(sqlite3_step(u.get()), store.db_.get(), "temp shift intent rev");
                    }
                    seq = 0;
                    for (const auto& [iid, _] : items) {
                        ++seq;
                        auto u = prepare(store.db_.get(), "UPDATE intent SET revision=? WHERE intent_id=?");
                        bindInt64(u.get(), 1, seq);
                        bindText(u.get(), 2, iid);
                        check(sqlite3_step(u.get()), store.db_.get(), "normalize intent rev");
                    }
                }
            }
            check(sqlite3_exec(store.db_.get(),
                "CREATE UNIQUE INDEX IF NOT EXISTS idx_intent_version_layer_rev ON intent(asset_version_id, author_kind, revision);",
                nullptr, nullptr, nullptr), store.db_.get(), "create intent unique index");
        }

        manduo::application::ensureRoughCutSchema(store.db_.get());
        ensureBin(store.db_.get());
        // Rebuild FTS index using layered projection inside migration transaction
        check(sqlite3_exec(store.db_.get(), "DELETE FROM asset_fts; DELETE FROM short_token;", nullptr, nullptr, nullptr),
              store.db_.get(), "clear index on migrate");
        {
            auto ids = prepare(store.db_.get(), "SELECT asset_version_id FROM asset_version");
            std::vector<std::string> avIds;
            while (sqlite3_step(ids.get()) == SQLITE_ROW) avIds.push_back(columnText(ids.get(), 0));
            ids.reset();
            for (const auto& avId : avIds) {
                if (auto rec = store.getAssetUnlocked(avId)) store.indexAssetLocked(store.db_.get(), *rec, false);
            }
        }
        // Verify foreign keys before committing migration
        {
            auto fk = prepare(store.db_.get(), "PRAGMA foreign_key_check");
            if (sqlite3_step(fk.get()) == SQLITE_ROW) {
                throw std::runtime_error("schema migration foreign_key_check failed");
            }
        }
        auto bump = prepare(store.db_.get(), "UPDATE project SET schema_version=?");
        bindInt64(bump.get(), 1, kSchemaVersion);
        check(sqlite3_step(bump.get()), store.db_.get(), "bump project schema");
        auto bump2 = prepare(store.db_.get(), "UPDATE schema_version SET version=?");
        bindInt64(bump2.get(), 1, kSchemaVersion);
        check(sqlite3_step(bump2.get()), store.db_.get(), "bump schema_version");
        loadHistory(store.db_.get(), store.undo_, store.redo_);
        migrateTx.commit();
    } else {
        manduo::application::ensureRoughCutSchema(store.db_.get());
        ensureBin(store.db_.get());
        loadHistory(store.db_.get(), store.undo_, store.redo_);
    }
    return store;
}

std::string ProjectStore::readCanvasProjectName(const std::filesystem::path& directory) {
    const auto path = pathToUtf8(directory / "project.manduo");
    sqlite3* raw = nullptr;
    const auto rc = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    DbPtr db(raw);
    check(rc, db.get(), "open canvas project");
    auto stmt = prepare(db.get(),
        "SELECT name FROM project WHERE schema_version BETWEEN 1 AND ? AND EXISTS (SELECT 1 FROM asset_version)");
    bindInt64(stmt.get(), 1, kSchemaVersion);
    const auto row = sqlite3_step(stmt.get());
    check(row, db.get(), "read canvas project");
    return row == SQLITE_ROW ? columnText(stmt.get(), 0) : std::string{};
}

int64_t ProjectStore::currentRevision() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT MAX(revision) FROM revision");
    check(sqlite3_step(stmt.get()), db_.get(), "max revision");
    return sqlite3_column_int64(stmt.get(), 0);
}

std::vector<Id> ProjectStore::sequenceIds() const {
    std::lock_guard lock(*mutex_);
    std::vector<Id> ids;
    auto stmt = prepare(db_.get(), "SELECT sequence_id FROM sequence ORDER BY sequence_id");
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) ids.push_back(columnText(stmt.get(), 0));
    return ids;
}

Sequence ProjectStore::loadSequence(const Id& sequenceId) const {
    std::lock_guard lock(*mutex_);
    return readSequence(db_.get(), sequenceId);
}

Sequence ProjectStore::readSequence(sqlite3* db, const Id& sequenceId) const {
    Sequence seq;
    auto head = prepare(db,
                        "SELECT sequence_id,frame_rate_num,frame_rate_den,width,height,audio_sample_rate,audio_channels,"
                        "color_space FROM sequence WHERE sequence_id=?");
    bindText(head.get(), 1, sequenceId);
    if (sqlite3_step(head.get()) != SQLITE_ROW) throw std::runtime_error("sequence not found: " + sequenceId);
    seq.sequenceId = columnText(head.get(), 0);
    seq.frameRate = Rational::reduced(sqlite3_column_int64(head.get(), 1), sqlite3_column_int64(head.get(), 2));
    seq.width = sqlite3_column_int(head.get(), 3);
    seq.height = sqlite3_column_int(head.get(), 4);
    seq.audioSampleRate = sqlite3_column_int(head.get(), 5);
    seq.audioChannels = sqlite3_column_int(head.get(), 6);
    seq.colorSpace = columnText(head.get(), 7);
    auto rev = prepare(db, "SELECT MAX(revision) FROM revision");
    check(sqlite3_step(rev.get()), db, "revision");
    seq.revision = sqlite3_column_int64(rev.get(), 0);
    auto marks=prepare(db,"SELECT markers FROM sequence_markers WHERE sequence_id=?");
    bindText(marks.get(),1,sequenceId);
    if (sqlite3_step(marks.get())==SQLITE_ROW)
        seq.markers=nlohmann::json::parse(columnText(marks.get(),0)).get<std::vector<Marker>>();
    auto captions=prepare(db,"SELECT cues FROM sequence_captions WHERE sequence_id=?");
    bindText(captions.get(),1,sequenceId);
    if (sqlite3_step(captions.get())==SQLITE_ROW)
        seq.captions=nlohmann::json::parse(columnText(captions.get(),0)).get<std::vector<Cue>>();

    auto tracks = prepare(db,
                          "SELECT track_id,kind,track_index,locked,muted,gain_db,name,hidden,solo,target,pan FROM track LEFT JOIN track_state USING(track_id) LEFT JOIN track_balance USING(track_id) WHERE sequence_id=? "
                          "ORDER BY kind, track_index");
    bindText(tracks.get(), 1, sequenceId);
    while (sqlite3_step(tracks.get()) == SQLITE_ROW) {
        Track t;
        t.trackId = columnText(tracks.get(), 0);
        t.kind = columnText(tracks.get(), 1) == "audio" ? TrackKind::Audio : TrackKind::Video;
        t.index = sqlite3_column_int(tracks.get(), 2);
        t.locked = sqlite3_column_int(tracks.get(), 3) != 0;
        t.muted = sqlite3_column_int(tracks.get(), 4) != 0;
        t.name=columnText(tracks.get(),6);
        t.hidden=sqlite3_column_int(tracks.get(),7)!=0;
        t.solo=sqlite3_column_int(tracks.get(),8)!=0;
        t.target=sqlite3_column_int(tracks.get(),9)!=0;
        t.pan=sqlite3_column_double(tracks.get(),10);
        t.gainDb = sqlite3_column_double(tracks.get(), 5);
        auto clips = prepare(db,
                             "SELECT clip_id,asset_version_id,timeline_begin,timeline_end,source_start_pts,source_end_pts,"
                             "source_time_base_num,source_time_base_den,scale,rotation_deg,pos_x,pos_y,gain_db,fade_in,fade_out,"
                             "clip_muted,link_group_id,enabled,picture_only,(SELECT group_id FROM clip_group g WHERE g.clip_id=clip.clip_id),(SELECT pan FROM clip_balance b WHERE b.clip_id=clip.clip_id),(SELECT params FROM clip_visual v WHERE v.clip_id=clip.clip_id),(SELECT params FROM clip_speed s WHERE s.clip_id=clip.clip_id) FROM clip WHERE track_id=? ORDER BY timeline_begin");
        bindText(clips.get(), 1, t.trackId);
        while (sqlite3_step(clips.get()) == SQLITE_ROW) {
            Clip c;
            c.clipId = columnText(clips.get(), 0);
            c.assetVersionId = columnText(clips.get(), 1);
            c.trackId = t.trackId;
            c.timeline = {sqlite3_column_int64(clips.get(), 2), sqlite3_column_int64(clips.get(), 3)};
            c.sourceStart.pts = sqlite3_column_int64(clips.get(), 4);
            c.sourceEnd.pts = sqlite3_column_int64(clips.get(), 5);
            c.sourceStart.timeBase = Rational::reduced(sqlite3_column_int64(clips.get(), 6), sqlite3_column_int64(clips.get(), 7));
            c.sourceEnd.timeBase = c.sourceStart.timeBase;
            c.transform.scale = sqlite3_column_double(clips.get(), 8);
            c.transform.rotationDeg = sqlite3_column_double(clips.get(), 9);
            c.transform.x = sqlite3_column_double(clips.get(), 10);
            c.transform.y = sqlite3_column_double(clips.get(), 11);
            if (sqlite3_column_type(clips.get(),21)!=SQLITE_NULL)
                c.transform=nlohmann::json::parse(columnText(clips.get(),21)).get<Transform>();
            if (sqlite3_column_type(clips.get(),22)!=SQLITE_NULL)
                c.speed=nlohmann::json::parse(columnText(clips.get(),22)).get<SpeedCurve>();
            c.audio.gainDb = sqlite3_column_double(clips.get(), 12);
            c.audio.fadeInFrames = sqlite3_column_int64(clips.get(), 13);
            c.audio.fadeOutFrames = sqlite3_column_int64(clips.get(), 14);
            c.audio.muted = sqlite3_column_int(clips.get(), 15) != 0;
            if (sqlite3_column_type(clips.get(), 16) != SQLITE_NULL) c.linkGroupId = columnText(clips.get(), 16);
            c.pictureOnly = sqlite3_column_int(clips.get(), 18) != 0;
            c.audio.pan=sqlite3_column_double(clips.get(),20);
            if (sqlite3_column_type(clips.get(),19)!=SQLITE_NULL) c.groupId=columnText(clips.get(),19);
            c.enabled = sqlite3_column_int(clips.get(), 17) != 0;
            t.clips.push_back(std::move(c));
        }
        if (t.kind == TrackKind::Audio) seq.audioTracks.push_back(std::move(t));
        else seq.videoTracks.push_back(std::move(t));
    }
    return seq;
}

void ProjectStore::persistSequence(sqlite3* db, const Sequence& seq) {
    auto marks=prepare(db,"INSERT OR REPLACE INTO sequence_markers VALUES(?,?)");
    bindText(marks.get(),1,seq.sequenceId);
    bindText(marks.get(),2,nlohmann::json(seq.markers).dump());
    check(sqlite3_step(marks.get()),db,"save markers");
    auto captions=prepare(db,"INSERT OR REPLACE INTO sequence_captions VALUES(?,?)");
    bindText(captions.get(),1,seq.sequenceId);
    bindText(captions.get(),2,nlohmann::json(seq.captions).dump());
    check(sqlite3_step(captions.get()),db,"save captions");
    auto clear = prepare(db,
                         "DELETE FROM clip WHERE track_id IN (SELECT track_id FROM track WHERE sequence_id=?)");
    bindText(clear.get(), 1, seq.sequenceId);
    check(sqlite3_step(clear.get()), db, "clear clips");
    auto clearTracks = prepare(db, "DELETE FROM track WHERE sequence_id=?");
    bindText(clearTracks.get(), 1, seq.sequenceId);
    check(sqlite3_step(clearTracks.get()), db, "clear tracks");
    auto insTrack = prepare(db,
                            "INSERT INTO track(track_id,sequence_id,kind,track_index,locked,muted,gain_db) VALUES(?,?,?,?,?,?,?)");
    auto insClip = prepare(db,
                           "INSERT INTO clip(clip_id,track_id,asset_version_id,timeline_begin,timeline_end,source_start_pts,"
                           "source_end_pts,source_time_base_num,source_time_base_den,scale,rotation_deg,pos_x,pos_y,gain_db,"
                           "fade_in,fade_out,clip_muted,link_group_id,enabled,picture_only) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
    auto persistPan=[db](const Id& id,double pan,bool track) {
        if (pan==0) return;
        auto stmt=prepare(db,track?"INSERT INTO track_balance VALUES(?,?)":"INSERT INTO clip_balance VALUES(?,?)");
        bindText(stmt.get(),1,id);
        bindDouble(stmt.get(),2,pan);
        check(sqlite3_step(stmt.get()),db,"pan");
    };
    auto trackState=prepare(db,"INSERT INTO track_state(track_id,name,hidden,solo,target) VALUES(?,?,?,?,?)");
    auto group=prepare(db,"INSERT INTO clip_group(clip_id,group_id) VALUES(?,?)");
    auto writeTrack = [&](const Track& t) {
        sqlite3_reset(insTrack.get());
        sqlite3_clear_bindings(insTrack.get());
        bindText(insTrack.get(), 1, t.trackId);
        bindText(insTrack.get(), 2, seq.sequenceId);
        bindText(insTrack.get(), 3, t.kind == TrackKind::Audio ? "audio" : "video");
        bindInt64(insTrack.get(), 4, t.index);
        bindInt64(insTrack.get(), 5, t.locked ? 1 : 0);
        bindInt64(insTrack.get(), 6, t.muted ? 1 : 0);
        bindDouble(insTrack.get(), 7, t.gainDb);
        check(sqlite3_step(insTrack.get()), db, "insert track");
        persistPan(t.trackId,t.pan,true);
        sqlite3_reset(trackState.get());
        bindText(trackState.get(),1,t.trackId);
        bindText(trackState.get(),2,t.name);
        bindInt64(trackState.get(),3,t.hidden);
        bindInt64(trackState.get(),4,t.solo);
        bindInt64(trackState.get(),5,t.target);
        check(sqlite3_step(trackState.get()),db,"track state");
        for (const auto& c : t.clips) {
            sqlite3_reset(insClip.get());
            sqlite3_clear_bindings(insClip.get());
            bindText(insClip.get(), 1, c.clipId);
            bindText(insClip.get(), 2, t.trackId);
            bindText(insClip.get(), 3, c.assetVersionId);
            bindInt64(insClip.get(), 4, c.timeline.begin);
            bindInt64(insClip.get(), 5, c.timeline.end);
            bindInt64(insClip.get(), 6, c.sourceStart.pts);
            bindInt64(insClip.get(), 7, c.sourceEnd.pts);
            bindInt64(insClip.get(), 8, c.sourceStart.timeBase.num);
            bindInt64(insClip.get(), 9, c.sourceStart.timeBase.den);
            bindDouble(insClip.get(), 10, c.transform.scale);
            bindDouble(insClip.get(), 11, c.transform.rotationDeg);
            bindDouble(insClip.get(), 12, c.transform.x);
            bindDouble(insClip.get(), 13, c.transform.y);
            bindDouble(insClip.get(), 14, c.audio.gainDb);
            bindInt64(insClip.get(), 15, c.audio.fadeInFrames);
            bindInt64(insClip.get(), 16, c.audio.fadeOutFrames);
            bindInt64(insClip.get(), 17, c.audio.muted ? 1 : 0);
            bindTextOrNull(insClip.get(), 18, c.linkGroupId);
            bindInt64(insClip.get(), 20, c.pictureOnly ? 1 : 0);
            bindInt64(insClip.get(), 19, c.enabled ? 1 : 0);
            check(sqlite3_step(insClip.get()), db, "insert clip");
            persistPan(c.clipId,c.audio.pan,false);
            if (c.transform!=Transform{}) {
                auto fx=prepare(db,"INSERT INTO clip_visual VALUES(?,?)");
                bindText(fx.get(),1,c.clipId);
                bindText(fx.get(),2,toJson(c.transform).dump());
                check(sqlite3_step(fx.get()),db,"save visual settings");
            }
            if (c.speed && !c.speed->keys.empty()) {
                auto sp=prepare(db,"INSERT INTO clip_speed VALUES(?,?)");
                bindText(sp.get(),1,c.clipId);
                bindText(sp.get(),2,nlohmann::json(*c.speed).dump());
                check(sqlite3_step(sp.get()),db,"save speed curve");
            }
            if (c.groupId) {
                sqlite3_reset(group.get());
                bindText(group.get(),1,c.clipId);
                bindText(group.get(),2,*c.groupId);
                check(sqlite3_step(group.get()),db,"insert clip group");
            }
        }
    };
    for (const auto& t : seq.videoTracks) writeTrack(t);
    for (const auto& t : seq.audioTracks) writeTrack(t);
    auto upd = prepare(db,
                       "UPDATE sequence SET frame_rate_num=?, frame_rate_den=?, width=?, height=?, audio_sample_rate=?, "
                       "audio_channels=?, color_space=? WHERE sequence_id=?");
    bindInt64(upd.get(), 1, seq.frameRate.num);
    bindInt64(upd.get(), 2, seq.frameRate.den);
    bindInt64(upd.get(), 3, seq.width);
    bindInt64(upd.get(), 4, seq.height);
    bindInt64(upd.get(), 5, seq.audioSampleRate);
    bindInt64(upd.get(), 6, seq.audioChannels);
    bindText(upd.get(), 7, seq.colorSpace);
    bindText(upd.get(), 8, seq.sequenceId);
    check(sqlite3_step(upd.get()), db, "update sequence");
    // The transport and subtitle readers use the project clock. Change both
    // clocks in the same transaction, including when undo restores a snapshot.
    auto clock=prepare(db,"UPDATE project SET frame_rate_num=?1,frame_rate_den=?2 "
                          "WHERE (frame_rate_num<>?1 OR frame_rate_den<>?2) AND (SELECT COUNT(*) FROM sequence)=1");
    bindInt64(clock.get(),1,seq.frameRate.num);
    bindInt64(clock.get(),2,seq.frameRate.den);
    check(sqlite3_step(clock.get()),db,"update project clock");
}

std::optional<OperationError> ProjectStore::validateEdits(const Sequence& before,const Sequence& after, const SoundInsertion* sound) const {
    std::unordered_map<Id, const Clip*> originals;
    for (const auto* tracks : {&before.videoTracks, &before.audioTracks})
        for (const auto& track : *tracks) for (const auto& clip : track.clips)
            originals.emplace(clip.clipId, &clip);
    for (const auto* tracks : {&after.videoTracks, &after.audioTracks}) {
        for (const auto& track : *tracks) for (const auto& clip : track.clips) {
            const auto it = originals.find(clip.clipId);
            const auto* old = it == originals.end() ? nullptr : it->second;
            if (old && *old==clip && before.frameRate==after.frameRate) continue;
            const auto asset = sound && sound->asset.assetVersionId == clip.assetVersionId
                ? std::optional<AssetVersionRecord>{sound->asset} : getAssetUnlocked(clip.assetVersionId);
            if (!asset || !asset->kind) continue;
            const bool audio=track.kind==TrackKind::Audio;
            if ((asset->kind==MediaKind::Audio && !audio) ||
                (asset->kind==MediaKind::Image && (audio || clip.linkGroupId || (old && old->linkGroupId))) ||
                (asset->kind==MediaKind::Video && audio && !asset->hasAudio))
                return OperationError{-1,"media_kind_mismatch","素材与轨道不匹配，请检查轨道或解除音画关联"};
            if (asset->kind==MediaKind::Image) continue;
            const auto limit=asset->frames(after.frameRate);
            try {
                const auto start=ticksToProjectFrame(clip.sourceStart.pts,clip.sourceStart.timeBase,after.frameRate);
                const auto end=ticksToProjectFrame(clip.sourceEnd.pts,clip.sourceEnd.timeBase,after.frameRate);
                const auto& first = clip.sourceStart;
                const auto& last = clip.sourceEnd;
                if (first.timeBase == last.timeBase && first.pts >= 0 && last.pts > first.pts) {
                    const auto span = clip.timeline.duration();
                    if (clip.speed && !clip.speed->keys.empty()) {
                        const auto val = validateSpeedCurve(*clip.speed);
                        if (!val.ok) return OperationError{-1, val.code, val.message};
                        if (start < 0 || end > limit) {
                            if (clip.speed->durationMode == "keep")
                                return OperationError{-1, "source_range", "保持片段长度时素材不够，请改用推动后续片段或减小慢放范围"};
                            return OperationError{-1, "source_range", "素材时长不足，请缩短片段"};
                        }
                        const double uStart = ticksToProjectFrameDouble(first.pts, first.timeBase, after.frameRate);
                        const double uEnd = ticksToProjectFrameDouble(last.pts, last.timeBase, after.frameRate);
                        const auto expected = SpeedMap(clip.speed, uStart, uEnd).roundedDuration();
                        if (std::abs(span - expected) <= 1) continue;
                    } else {
                        const int64_t deltaTicks = last.pts - first.pts;
                        const auto g1 = std::gcd(first.timeBase.num, after.frameRate.den);
                        const auto g2 = std::gcd(first.timeBase.den, after.frameRate.num);
                        const auto num = mulDivRound(first.timeBase.num / g1, after.frameRate.num / g2, 1);
                        const auto den = mulDivRound(first.timeBase.den / g2, after.frameRate.den / g1, 1);
                        const auto floorFrames = mulDivChecked(deltaTicks, num, den, false);
                        const bool hasRem = (den > 0) && ((deltaTicks % (den / std::gcd(num, den))) != 0);
                        const auto ceilFrames = hasRem ? (floorFrames + 1) : floorFrames;
                        const bool withinSource = (asset->timeBase == first.timeBase) ? (last.pts <= asset->durationTicks) : (end <= limit);
                        if (start >= 0 && end <= limit && withinSource && span >= 1 && span <= limit - start &&
                            span >= std::max<int64_t>(1, floorFrames) && span <= ceilFrames + 1)
                            continue;
                    }
                }
            } catch (const std::exception&) {}
            return OperationError{-1,"source_range","素材时长不足，请缩短片段"};
        }
    }
    return std::nullopt;
}

Sequence ProjectStore::previewRate(Rational rate) const {
    std::lock_guard lock(*mutex_);
    const auto ids=sequenceIds();
    if (ids.size()!=1 || rate.num<=0 || rate.den<=0 || rate.num>1000000 || rate.den>1000000)
        throw std::runtime_error("请选择单时间线工程和有效帧率");
    const auto before=readSequence(db_.get(),ids.front());
    rate=rate.reduced();
    if (rate==before.frameRate) throw std::runtime_error("请选择不同的目标帧率");
    auto seq=before;
    seq.frameRate=rate;
    const auto num=mulDivChecked(rate.num,before.frameRate.den,1,false);
    const auto den=mulDivChecked(rate.den,before.frameRate.num,1,false);
    auto convert=[&](int64_t f) {
        auto result=mulDivRound(f,num,den);
        if (result<0 || result>INT32_MAX) throw std::runtime_error("换算后超过工程帧数限制");
        return result;
    };
    for (auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (auto& t:*tracks) for (auto& c:t.clips) {
        c.timeline={convert(c.timeline.begin),convert(c.timeline.end)};
        if (c.timeline.duration()<=0) throw std::runtime_error("有片段会缩为零帧，请先调整剪点");
        const auto len=c.timeline.duration();
        auto fade=[&](int64_t n){return std::min(len,convert(n));};
        c.audio.fadeInFrames=fade(c.audio.fadeInFrames);
        c.audio.fadeOutFrames=fade(c.audio.fadeOutFrames);
        c.transform.fadeIn=int(fade(c.transform.fadeIn));
        c.transform.fadeOut=int(fade(c.transform.fadeOut));
        int64_t prior=-1;
        for (auto& key:c.transform.keys) {
            key.frame=convert(key.frame);
            if (key.frame<=prior) throw std::runtime_error("有关键帧会重合，请先调整间隔");
            prior=key.frame;
        }
        if (c.speed && !c.speed->keys.empty()) {
            const double ratio = double(num) / double(den);
            double prevSrc = -1e18;
            for (auto& sk : c.speed->keys) {
                sk.source *= ratio;
                sk.outHandle.du *= ratio;
                sk.inHandle.du *= ratio;
                if (sk.source <= prevSrc + 1e-6) throw std::runtime_error("有速度关键帧会重合，请先调整间隔");
                prevSrc = sk.source;
            }
            if (c.speed->fixedDuration > 0) c.speed->fixedDuration = convert(c.speed->fixedDuration);
        }
    }
    for (auto& cue:seq.captions) {
        cue.begin=convert(cue.begin);
        cue.end=convert(cue.end);
        if (cue.end<=cue.begin) throw std::runtime_error("字幕长度不足一帧，请先调整时间");
    }
    std::unordered_set<int64_t> marks;
    for (auto& marker:seq.markers) {
        marker.frame=convert(marker.frame);
        if (!marks.insert(marker.frame).second) throw std::runtime_error("标记会重合，请先调整标记");
    }
    if (validateEdits(before,seq)) throw std::runtime_error("源区间与目标帧率无法无损对齐，请调整剪点或另选帧率");
    return seq;
}

void ProjectStore::saveRateCopy(const std::filesystem::path& destination,Rational rate,int64_t expectedRevision) {
    namespace fs=std::filesystem;
    if (fs::exists(destination)) throw std::runtime_error("目标已存在，请选择新目录");
    const auto stage=destination.parent_path()/(".rate-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(stage)) throw std::runtime_error("无法创建工程副本目录");
    try {
        saveAs(stage);
        {
            auto copy=ProjectStore::open(stage);
            auto seq=copy.previewRate(rate);
            if (seq.revision!=expectedRevision) throw std::runtime_error("工程已变化，请重新预览");
            auto* db=copy.db_.get();
            Transaction tx(db);
            const auto before=copy.readSequence(db,seq.sequenceId);
            const auto request="frame-rate-copy-"+std::to_string(++seq.revision);
            auto rev=prepare(db,"INSERT INTO revision(revision,created_at,request_id,summary) VALUES(?,?,?,?)");
            bindInt64(rev.get(),1,seq.revision);
            bindText(rev.get(),2,nowIso());
            bindText(rev.get(),3,request);
            bindText(rev.get(),4,"frame_rate_copy");
            check(sqlite3_step(rev.get()),db,"rate revision");
            copy.persistSequence(db,seq);
            stageUndo(copy.undo_,before.revision,before,request);
            copy.redo_.clear();
            persistHistory(db,copy.undo_,copy.redo_);
            tx.commit();
        }
        {
            auto checkCopy=ProjectStore::open(stage);
            auto checkSeq=checkCopy.loadSequence(checkCopy.sequenceIds().front());
            if (checkSeq.revision!=expectedRevision+1 || checkSeq.frameRate!=rate.reduced() ||
                checkCopy.frameRateNum()!=checkSeq.frameRate.num || checkCopy.frameRateDen()!=checkSeq.frameRate.den)
                throw std::runtime_error("副本重开校验未通过");
        }
        if (fs::exists(destination)) throw std::runtime_error("目标已存在，请另选目录");
        fs::rename(stage,destination);
    } catch (...) {
        std::error_code ec;
        fs::remove_all(stage,ec);
        throw;
    }
}

PreviewResult ProjectStore::preview(const EditBatch& batch) const { return preview(batch,nullptr); }

PreviewResult ProjectStore::preview(const EditBatch& batch, const SoundInsertion* sound,
                                    nlohmann::json* detail) const {
    PreviewResult result;
    std::lock_guard lock(*mutex_);
    const auto seq = readSequence(db_.get(),batch.sequenceId);
    result.unchangedRevision = seq.revision;
    if (batch.projectId != projectId_) {
        result.error = OperationError{-1, "project_mismatch", "batch targets a different project"};
        return result;
    }
    if (batch.expectedRevision != seq.revision) {
        result.error = OperationError{-1, "revision_conflict", "expected " + std::to_string(batch.expectedRevision) +
                                                                   " actual " + std::to_string(seq.revision)};
        result.error->expected = batch.expectedRevision;
        result.error->actual = seq.revision;
        return result;
    }
    const auto applied = application::applyForStore(db_.get(),seq,batch,detail);
    if (!applied.ok) {
        result.error = applied.error;
        return result;
    }
    if ((result.error=validateEdits(seq,applied.sequence,sound))) return result;
    result.ok = true;
    result.changes = applied.changes;
    return result;
}

// Keep the mouse gesture out of the project database transaction. The sidecar
// holds only a SQLite RESERVED lock. A crash releases it without a stale timer.
DbPtr ProjectStore::tryTimelineLease() const {
    sqlite3* raw = nullptr;
    const auto path = pathToUtf8(root_ / ".timeline-gesture");
    const int opened = sqlite3_open_v2(path.c_str(), &raw,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW, nullptr);
    DbPtr lease(raw);
    check(opened, raw, "open timeline lease");
    const int rc = sqlite3_exec(raw, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED) return {};
    check(rc, raw, "acquire timeline lease");
    return lease;
}

static CommitResult gestureBusy() {
    CommitResult result;
    result.conflictCode = "timeline_gesture_active";
    result.error = OperationError{-1, "timeline_gesture_active", "正在调整时间线，请在松手后按最新版本重试"};
    return result;
}

CommitResult ProjectStore::commit(const EditBatch& batch) { return commit(batch,nullptr); }

CommitResult ProjectStore::commit(const EditBatch& batch, const SoundInsertion* sound) {
    std::lock_guard lock(*mutex_);
    CommitResult result;
    // Idempotency: same requestId returns the original receipt.
    {
        auto existing = prepare(db_.get(), "SELECT status, receipt, payload FROM edit_batch WHERE request_id=?");
        bindText(existing.get(), 1, batch.requestId);
        if (sqlite3_step(existing.get()) == SQLITE_ROW) {
            const auto status = columnText(existing.get(), 0);
            const auto receipt = columnText(existing.get(), 1);
            const auto payload = columnText(existing.get(), 2);
            nlohmann::json ops = nlohmann::json::array();
            for (const auto& op : batch.operations) ops.push_back(commandToJson(op));
            nlohmann::json incoming = {{"projectId", batch.projectId},
                                       {"sequenceId", batch.sequenceId},
                                       {"expectedRevision", batch.expectedRevision},
                                       {"operations", ops}};
            if (batch.runId) incoming["runId"] = *batch.runId;
            if (batch.multicamJson) incoming["multicamJson"] = *batch.multicamJson;
            if (batch.reason) incoming["reason"] = *batch.reason;
            if (batch.revertTarget) incoming["revertTarget"] = *batch.revertTarget;
            if (sound) incoming["sfxProof"] = sound->proof;
            if (payload != incoming.dump()) {
                result.conflictCode = "request_payload_conflict";
                result.error = OperationError{-1, "request_payload_conflict",
                                              "same requestId was used with a different payload"};
                return result;
            }
            if (status == "committed" && !receipt.empty()) {
                auto body = nlohmann::json::parse(receipt);
                result.ok = true;
                result.newRevision = body.value("revision", 0);
                result.receiptId = body.value("receiptId", std::string{});
                result.undoToken = body.value("undoToken", std::string{});
                result.newClipIds = body.value("newClipIds", std::vector<Id>{});
                return result;
            }
        }
    }

    Sequence before;
    try {
        before = readSequence(db_.get(), batch.sequenceId);
    } catch (const std::exception& ex) {
        result.error = OperationError{-1, "sequence_not_found", ex.what()};
        return result;
    }
    if (batch.projectId != projectId_) {
        result.error = OperationError{-1, "project_mismatch", "batch targets a different project"};
        return result;
    }
    if (batch.expectedRevision != before.revision) {
        result.conflictCode = "revision_conflict";
        result.error = OperationError{-1, "revision_conflict", "expected " + std::to_string(batch.expectedRevision) +
                                                                   " actual " + std::to_string(before.revision)};
        result.error->expected = batch.expectedRevision;
        result.error->actual = before.revision;
        return result;
    }
    nlohmann::json detail=nlohmann::json::array();
    const auto applied = application::applyForStore(db_.get(),before,batch,&detail);
    if (!applied.ok) {
        result.error = applied.error;
        return result;
    }

    if ((result.error=validateEdits(before,applied.sequence,sound))) return result;
    waitRoughCutBarrier("MANDUO_ROUGHCUT_COMMIT_BARRIER");
    Transaction tx(db_.get());
    // Roll back only media created by this writer, while the transaction still excludes other writers.
    struct MediaGuard {
        const SoundInsertion* insertion;
        ~MediaGuard() { if (insertion && insertion->discardNewMedia) insertion->discardNewMedia(); }
    } guard{sound};
    const auto lease = tryTimelineLease();
    if (!lease) return gestureBusy();
    {
        auto existing = prepare(db_.get(), "SELECT status, receipt, payload FROM edit_batch WHERE request_id=?");
        bindText(existing.get(), 1, batch.requestId);
        if (sqlite3_step(existing.get()) == SQLITE_ROW) {
            const auto status = columnText(existing.get(), 0);
            const auto receipt = columnText(existing.get(), 1);
            const auto payload = columnText(existing.get(), 2);
            nlohmann::json ops = nlohmann::json::array();
            for (const auto& op : batch.operations) ops.push_back(commandToJson(op));
            nlohmann::json incoming = {{"projectId", batch.projectId},
                                       {"sequenceId", batch.sequenceId},
                                       {"expectedRevision", batch.expectedRevision},
                                       {"operations", ops}};
            if (batch.runId) incoming["runId"] = *batch.runId;
            if (batch.multicamJson) incoming["multicamJson"] = *batch.multicamJson;
            if (batch.reason) incoming["reason"] = *batch.reason;
            if (batch.revertTarget) incoming["revertTarget"] = *batch.revertTarget;
            if (sound) incoming["sfxProof"] = sound->proof;
            if (payload != incoming.dump()) {
                result.conflictCode = "request_payload_conflict";
                result.error = OperationError{-1, "request_payload_conflict",
                                              "same requestId was used with a different payload"};
                return result;
            }
            if (status == "committed" && !receipt.empty()) {
                auto body = nlohmann::json::parse(receipt);
                result.ok = true;
                result.newRevision = body.value("revision", 0);
                result.receiptId = body.value("receiptId", std::string{});
                result.undoToken = body.value("undoToken", std::string{});
                result.newClipIds = body.value("newClipIds", std::vector<Id>{});
                return result;
            }
        }
        auto revCheck = prepare(db_.get(), "SELECT COALESCE(MAX(revision), 0) FROM revision");
        check(sqlite3_step(revCheck.get()), db_.get(), "recheck revision");
        const auto liveRev = sqlite3_column_int64(revCheck.get(), 0);
        if (liveRev != batch.expectedRevision) {
            result.conflictCode = "revision_conflict";
            result.error = OperationError{-1, "revision_conflict", "expected " + std::to_string(batch.expectedRevision) +
                                                                   " actual " + std::to_string(liveRev)};
            result.error->expected = batch.expectedRevision;
            result.error->actual = liveRev;
            return result;
        }
    }
    if (batch.runId) {
        auto runStmt = prepare(db_.get(), "SELECT status FROM roughcut_run WHERE run_id=?");
        bindText(runStmt.get(), 1, *batch.runId);
        const auto runRc = sqlite3_step(runStmt.get());
        if (runRc == SQLITE_DONE) {
            result.error = OperationError{-1, "unknown_run", "roughcut run not found"};
            return result;
        }
        check(runRc, db_.get(), "load run for commit");
        const auto st = columnText(runStmt.get(), 0);
        if (st != "running" && st != "waiting") {
            result.error = OperationError{-1, "run_not_writable", "roughcut run status is " + st};
            return result;
        }
    }
    if (sound) {
        auto active = prepare(db_.get(), "SELECT run_id,status FROM roughcut_run WHERE sequence_id=? AND status IN ('running','waiting','stopping')");
        bindText(active.get(),1,batch.sequenceId);
        const auto rc = sqlite3_step(active.get());
        if ((rc == SQLITE_ROW && (!batch.runId || columnText(active.get(),0)!=*batch.runId ||
                                  columnText(active.get(),1)=="stopping")) ||
            (rc == SQLITE_DONE && batch.runId) || (rc != SQLITE_ROW && rc != SQLITE_DONE)) {
            result.error = OperationError{-1,"managed_write_refused","run changed or stopped"};
            return result;
        }
        sound->stage(db_.get());
        upsertAssetUnlocked(db_.get(),sound->asset);
    }
    auto next = before.revision + 1;
    auto seq = applied.sequence;
    seq.revision = next;
    persistSequence(db_.get(), seq);
    auto rev = prepare(db_.get(), "INSERT INTO revision(revision,created_at,request_id,summary) VALUES(?,?,?,?)");
    bindInt64(rev.get(), 1, next);
    bindText(rev.get(), 2, nowIso());
    bindText(rev.get(), 3, batch.requestId);
    bindText(rev.get(), 4, "edit_batch");
    const int revRc = sqlite3_step(rev.get());
    if (revRc == SQLITE_CONSTRAINT) {
        result.conflictCode = "revision_conflict";
        result.error = OperationError{-1, "revision_conflict",
                                      "another writer already committed revision " + std::to_string(next)};
        return result;
    }
    check(revRc, db_.get(), "insert revision");

    result.ok = true;
    result.newRevision = next;
    result.receiptId = "rcpt-" + batch.requestId;
    result.undoToken = historyToken(*this, "undo", next, batch.requestId);
    result.newClipIds = applied.newClipIds;
    result.changes = applied.changes;
    const auto receipt = receiptJson(result, batch);
    nlohmann::json ops = nlohmann::json::array();
    for (const auto& op : batch.operations) ops.push_back(commandToJson(op));
    nlohmann::json payload = {{"projectId", batch.projectId},
                              {"sequenceId", batch.sequenceId},
                              {"expectedRevision", batch.expectedRevision},
                              {"operations", ops}};
    if (batch.runId) payload["runId"] = *batch.runId;
    if (batch.multicamJson) payload["multicamJson"] = *batch.multicamJson;
    if (batch.reason) payload["reason"] = *batch.reason;
    if (batch.revertTarget) payload["revertTarget"] = *batch.revertTarget;
    if (sound) payload["sfxProof"] = sound->proof;
    auto rec = prepare(db_.get(),
                       "INSERT OR REPLACE INTO edit_batch(request_id,sequence_id,expected_revision,new_revision,status,"
                       "payload,receipt,created_at) VALUES(?,?,?,?,?,?,?,?)");
    bindText(rec.get(), 1, batch.requestId);
    bindText(rec.get(), 2, batch.sequenceId);
    bindInt64(rec.get(), 3, batch.expectedRevision);
    bindInt64(rec.get(), 4, next);
    bindText(rec.get(), 5, "committed");
    bindText(rec.get(), 6, payload.dump());
    bindText(rec.get(), 7, receipt.dump());
    bindText(rec.get(), 8, nowIso());
    check(sqlite3_step(rec.get()), db_.get(), "edit_batch");
    auto receiptRow = prepare(db_.get(), "INSERT OR REPLACE INTO receipt(receipt_id,request_id,job_id,kind,body,created_at) "
                                          "VALUES(?,?,NULL,'edit_batch',?,?)");
    bindText(receiptRow.get(), 1, result.receiptId);
    bindText(receiptRow.get(), 2, batch.requestId);
    bindText(receiptRow.get(), 3, receipt.dump());
    bindText(receiptRow.get(), 4, nowIso());
    check(sqlite3_step(receiptRow.get()), db_.get(), "receipt");
    if (batch.runId) {
        auto upd = prepare(db_.get(), "UPDATE roughcut_run SET revision=?, last_step_id=?, updated_at=? WHERE run_id=? AND status IN ('running','waiting')");
        bindInt64(upd.get(), 1, next);
        bindText(upd.get(), 2, batch.requestId);
        bindText(upd.get(), 3, nowIso());
        bindText(upd.get(), 4, *batch.runId);
        check(sqlite3_step(upd.get()), db_.get(), "update run revision");
        if (sqlite3_changes(db_.get()) != 1) {
            result.ok = false;
            result.error = OperationError{-1, "run_not_writable", "roughcut run lost writable status during commit"};
            return result;
        }
        auto seqEv = prepare(db_.get(), "SELECT COALESCE(MAX(event_seq),0)+1 FROM roughcut_event WHERE run_id=?");
        bindText(seqEv.get(), 1, *batch.runId);
        check(sqlite3_step(seqEv.get()), db_.get(), "next commit event");
        const auto eventSeq = sqlite3_column_int64(seqEv.get(), 0);
        auto insEv = prepare(db_.get(),
                             "INSERT INTO roughcut_event(run_id,event_seq,step_id,phase,target,revision,receipt_id,created_at) "
                             "VALUES(?,?,?, 'committed', NULL, ?, ?, ?)");
        bindText(insEv.get(), 1, *batch.runId);
        bindInt64(insEv.get(), 2, eventSeq);
        bindText(insEv.get(), 3, batch.requestId);
        bindInt64(insEv.get(), 4, next);
        bindText(insEv.get(), 5, result.receiptId);
        bindText(insEv.get(), 6, nowIso());
        check(sqlite3_step(insEv.get()), db_.get(), "insert committed event");
        auto cursor = prepare(db_.get(), "UPDATE roughcut_run SET event_cursor=? WHERE run_id=?");
        bindInt64(cursor.get(), 1, eventSeq);
        bindText(cursor.get(), 2, *batch.runId);
        check(sqlite3_step(cursor.get()), db_.get(), "update event cursor");
    }
    // §5.2: Record clip_intent_ref for newly added or version-swapped clips in this commit transaction.
    {
        std::unordered_map<Id, Id> prevAssetByClip;
        for (const auto* tracks : {&before.videoTracks, &before.audioTracks})
            for (const auto& tr : *tracks)
                for (const auto& c : tr.clips) prevAssetByClip.emplace(c.clipId, c.assetVersionId);
        auto refIns = prepare(db_.get(),
            "INSERT OR REPLACE INTO clip_intent_ref(sequence_id,project_revision,clip_id,asset_version_id,import_intent_revision,editor_intent_revision) "
            "VALUES(?,?,?,?,(SELECT MAX(revision) FROM intent WHERE asset_version_id=? AND author_kind='import'),"
            "(SELECT MAX(revision) FROM intent WHERE asset_version_id=? AND author_kind='editor'))");
        for (const auto* tracks : {&seq.videoTracks, &seq.audioTracks}) {
            for (const auto& tr : *tracks) {
                for (const auto& c : tr.clips) {
                    auto it = prevAssetByClip.find(c.clipId);
                    if (it == prevAssetByClip.end() || it->second != c.assetVersionId) {
                        sqlite3_reset(refIns.get());
                        sqlite3_clear_bindings(refIns.get());
                        bindText(refIns.get(), 1, seq.sequenceId);
                        bindInt64(refIns.get(), 2, seq.revision);
                        bindText(refIns.get(), 3, c.clipId);
                        bindText(refIns.get(), 4, c.assetVersionId);
                        bindText(refIns.get(), 5, c.assetVersionId);
                        bindText(refIns.get(), 6, c.assetVersionId);
                        check(sqlite3_step(refIns.get()), db_.get(), "clip_intent_ref");
                    }
                }
            }
        }
    }
    auto pending = undo_;
    stageUndo(pending, before.revision, before, batch.requestId);
    appendHistory(db_.get(), pending);
    application::recordEditDetail(db_.get(),batch,next,detail);
    if (const char* crash = std::getenv("MANDUO_TEST_CRASH")) {
        // Acceptance hook: abort without running Transaction::commit so WAL recovery
        // must restore the complete pre-transaction revision.
        if (std::string_view(crash) == "before_commit") {
#ifdef _WIN32
            ::_exit(99);
#else
            _exit(99);
#endif
        }
    }
    if (sound) sound->checkBeforeCommit();
    tx.commit();
    guard.insertion = nullptr;
    undo_.swap(pending);
    redo_.clear();
    return result;
}

void ProjectStore::stageUndo(HistoryStack& pending, int64_t revisionBefore, const Sequence& before, const Id& requestId,
                                 const nlohmann::json& extras) {
    UndoState state;
    state.revision = revisionBefore;
    auto snap = toJson(before);
    if (!extras.is_null() && !extras.empty()) snap["_extras"] = extras;
    state.snapshotJson = snap.dump();
    state.requestId = requestId;
    pending.push_back(std::make_shared<const UndoState>(std::move(state)));
    while (static_cast<int>(pending.size()) > kUndoLimit) pending.erase(pending.begin());
}

static nlohmann::json binState(sqlite3* db, const Id& id) {
    auto stmt=prepare(db,"SELECT a.alias,b.folder,b.favorite,b.removed,EXISTS(SELECT 1 FROM canvas_local_alias l WHERE l.version_id=a.asset_version_id) FROM asset_version a LEFT JOIN bin_state b "
                         "ON b.id=a.asset_version_id WHERE a.asset_version_id=?");
    bindText(stmt.get(),1,id);
    if (sqlite3_step(stmt.get())!=SQLITE_ROW) throw std::runtime_error("素材不存在");
    return {{"assetVersionId",id},{"alias",columnText(stmt.get(),0)},{"folder",columnText(stmt.get(),1)},
            {"favorite",sqlite3_column_int(stmt.get(),2)},{"removed",sqlite3_column_int(stmt.get(),3)},
            {"localAlias",sqlite3_column_int(stmt.get(),4)!=0}};
}

static void applyAliasExtrasLocked(sqlite3* db, const nlohmann::json& snap) {
    if (!snap.contains("_extras") || !snap["_extras"].contains("aliases")) return;
    for (const auto& item : snap["_extras"]["aliases"]) {
        const auto id=item.at("assetVersionId").get<Id>();
        const auto alias=item.at("alias").get<std::string>();
        if (item.contains("folder")) {
            auto stmt=prepare(db,"INSERT OR REPLACE INTO bin_state(id,folder,favorite,removed) VALUES(?,?,?,?)");
            bindText(stmt.get(),1,id);
            bindText(stmt.get(),2,item.at("folder").get<std::string>());
            bindInt64(stmt.get(),3,item.at("favorite").get<int>());
            bindInt64(stmt.get(),4,item.at("removed").get<int>());
            check(sqlite3_step(stmt.get()),db,"bin edit");
        }
        if (item.contains("localAlias")) {
            auto flag=prepare(db,item.at("localAlias").get<bool>()
                ?"INSERT OR IGNORE INTO canvas_local_alias VALUES(?)"
                :"DELETE FROM canvas_local_alias WHERE version_id=?");
            bindText(flag.get(),1,id);
            check(sqlite3_step(flag.get()),db,"local alias");
        }
        if (binState(db,id).at("alias")==alias) continue;
        for (auto sql:{"UPDATE asset_version SET alias=? WHERE asset_version_id=?",
                       "UPDATE source_node SET alias=? WHERE source_node_id=(SELECT source_node_id FROM asset_version WHERE asset_version_id=? AND is_current=1)",
                       "UPDATE asset_fts SET alias=? WHERE asset_version_id=?"}) {
            auto stmt=prepare(db,sql);
            bindText(stmt.get(),1,std::string_view(sql).starts_with("UPDATE asset_fts")?normalizeText(alias):alias);
            bindText(stmt.get(),2,id);
            check(sqlite3_step(stmt.get()),db,"rename");
        }
        auto del=prepare(db,"DELETE FROM short_token WHERE asset_version_id=? AND field='alias'");
        bindText(del.get(),1,id);
        check(sqlite3_step(del.get()),db,"remove alias tokens");
        auto ins=prepare(db,"INSERT OR IGNORE INTO short_token VALUES(?,?,'alias')");
        for (const auto& tok:shortTokens(normalizeText(alias))) {
            sqlite3_reset(ins.get());
            bindText(ins.get(),1,tok);
            bindText(ins.get(),2,id);
            check(sqlite3_step(ins.get()),db,"alias token");
        }
    }
}

static nlohmann::json currentAliasExtras(sqlite3* db, const nlohmann::json& snap) {
    nlohmann::json extras=nlohmann::json::object();
    if (snap.contains("_extras") && snap["_extras"].contains("aliases"))
        for (const auto& item:snap["_extras"]["aliases"])
            extras["aliases"].push_back(binState(db,item.at("assetVersionId").get<Id>()));
    return extras;
}

CommitResult ProjectStore::undo(const Id& undoToken, const Id& requestId) {
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    const auto lease = tryTimelineLease();
    if (!lease) return gestureBusy();
    undo_.clear();
    redo_.clear();
    loadHistory(db_.get(), undo_, redo_);
    CommitResult result;
    if (undo_.empty()) {
        result.error = OperationError{-1, "nothing_to_undo", "undo stack is empty"};
        return result;
    }
    // If later edits landed after this token's revision, refuse rather than drop them.
    const auto current = [&] {
        auto stmt = prepare(db_.get(), "SELECT MAX(revision) FROM revision");
        check(sqlite3_step(stmt.get()), db_.get(), "max revision");
        return sqlite3_column_int64(stmt.get(), 0);
    }();
    const auto& state = *undo_.back();
    if (!undoToken.empty() && undoToken != historyToken(*this, "undo", state.revision + 1, state.requestId)) {
        result.conflictCode = "undo_conflict";
        result.error = OperationError{-1, "undo_conflict", "undo target was superseded by a later edit"};
        return result;
    }
    auto before = nlohmann::json::parse(state.snapshotJson);
    // Restore by rewriting the sequence from the snapshot.
    auto restored = sequenceFromJson(before);
    restored.revision = current + 1;
    auto live = readSequence(db_.get(), restored.sequenceId);
    persistSequence(db_.get(), restored);
    auto rev = prepare(db_.get(), "INSERT INTO revision(revision,created_at,request_id,summary) VALUES(?,?,?,?)");
    bindInt64(rev.get(), 1, restored.revision);
    bindText(rev.get(), 2, nowIso());
    bindText(rev.get(), 3, requestId);
    bindText(rev.get(), 4, "undo");
    check(sqlite3_step(rev.get()), db_.get(), "undo revision");
    auto liveSnap = toJson(live);
    // The CLI can redo with the original commit token, even after several
    // consecutive undos and restarts. Preserve the exact edit, not a range.
    liveSnap["_undoSource"] = {{"revision", state.revision + 1}, {"requestId", state.requestId}};
    auto redoExtras = currentAliasExtras(db_.get(), before);
    if (!redoExtras.empty()) liveSnap["_extras"] = redoExtras;
    auto pending = redo_;
    auto remaining = undo_;
    pending.push_back(std::make_shared<const UndoState>(UndoState{current, liveSnap.dump(), requestId}));
    remaining.pop_back();
    persistHistory(db_.get(), remaining, pending);
    applyAliasExtrasLocked(db_.get(), before);
    tx.commit();
    redo_.swap(pending);
    undo_.swap(remaining);
    result.ok = true;
    result.newRevision = restored.revision;
    result.receiptId = "rcpt-" + requestId;
    result.undoToken = historyToken(*this, "redo", restored.revision, requestId);
    return result;
}

CommitResult ProjectStore::redo(const Id& undoToken, const Id& requestId) {
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    const auto lease = tryTimelineLease();
    if (!lease) return gestureBusy();
    undo_.clear();
    redo_.clear();
    loadHistory(db_.get(), undo_, redo_);
    CommitResult result;
    if (redo_.empty()) {
        result.error = OperationError{-1, "nothing_to_redo", "redo stack is empty"};
        return result;
    }
    const auto& top = *redo_.back();
    const auto snap = nlohmann::json::parse(top.snapshotJson);
    auto restored = sequenceFromJson(snap);
    auto cur = prepare(db_.get(), "SELECT MAX(revision) FROM revision");
    check(sqlite3_step(cur.get()), db_.get(), "max");
    const auto current = sqlite3_column_int64(cur.get(), 0);
    {
        auto sup = prepare(db_.get(), "SELECT COUNT(*) FROM revision WHERE revision > ? AND summary NOT IN ('undo','redo')");
        bindInt64(sup.get(), 1, top.revision);
        check(sqlite3_step(sup.get()), db_.get(), "check superseded");
        if (sqlite3_column_int64(sup.get(), 0) > 0) {
            result.conflictCode = "redo_conflict";
            result.error = OperationError{-1, "redo_conflict", "redo target was superseded by a later edit"};
            result.error->expected = top.revision + 1;
            result.error->actual = current;
            return result;
        }
    }
    if (!undoToken.empty()) {
        bool validToken = undoToken == historyToken(*this, "redo", top.revision + 1, top.requestId);
        if (!validToken && snap.contains("_undoSource")) {
            const auto& source = snap.at("_undoSource");
            validToken = undoToken == historyToken(*this, "undo", source.at("revision").get<int64_t>(),
                                                   source.at("requestId").get<Id>());
        }
        if (!validToken) {
            result.conflictCode = "redo_conflict";
            result.error = OperationError{-1, "redo_conflict", "redo token does not match current history revision"};
            return result;
        }
    }
    const auto live = readSequence(db_.get(), restored.sequenceId);
    restored.revision = current + 1;
    persistSequence(db_.get(), restored);
    auto rev = prepare(db_.get(), "INSERT INTO revision(revision,created_at,request_id,summary) VALUES(?,?,?,?)");
    bindInt64(rev.get(), 1, restored.revision);
    bindText(rev.get(), 2, nowIso());
    bindText(rev.get(), 3, requestId);
    bindText(rev.get(), 4, "redo");
    check(sqlite3_step(rev.get()), db_.get(), "redo revision");
    auto liveSnap = toJson(live);
    auto undoExtras = currentAliasExtras(db_.get(), snap);
    if (!undoExtras.empty()) liveSnap["_extras"] = undoExtras;
    auto pending = undo_;
    auto remaining = redo_;
    pending.push_back(std::make_shared<const UndoState>(UndoState{current, liveSnap.dump(), requestId}));
    remaining.pop_back();
    persistHistory(db_.get(), pending, remaining);
    applyAliasExtrasLocked(db_.get(), snap);
    tx.commit();
    undo_.swap(pending);
    redo_.swap(remaining);
    result.ok = true;
    result.newRevision = restored.revision;
    result.receiptId = "rcpt-" + requestId;
    result.undoToken = historyToken(*this, "undo", restored.revision, requestId);
    result.error = std::nullopt;
    return result;
}


CommitResult ProjectStore::commitAlias(const Id& assetVersionId, const std::string& alias, const Id& requestId) {
    return editBin({assetVersionId},"rename",alias,requestId);
}

CommitResult ProjectStore::editBin(const std::vector<Id>& selected,const std::string& action,
                                   const std::string& value,const Id& requestId) {
    std::lock_guard lock(*mutex_);
    CommitResult result;
    auto fail=[&](const std::string& code,const std::string& msg) {
        result.error=OperationError{-1,code,msg};
        return result;
    };
    const auto ids=sequenceIds();
    if (ids.empty() || selected.empty()) return fail("no_selection","请先选择素材");
    Transaction tx(db_.get());
    Sequence before=readSequence(db_.get(),ids.front());
    nlohmann::json extras, changes;
    std::unordered_set<Id> seen;
    for (const auto& id:selected) {
        if (!seen.insert(id).second) continue;
        if (!getAssetUnlocked(id)) return fail("asset_not_found",id);
        auto state=binState(db_.get(),id), old=state;
        if (action=="rename" && !value.empty()) {
            state["alias"]=selected.size()==1?value:value+"-"+std::to_string(seen.size());
            auto source=prepare(db_.get(),"SELECT 1 FROM canvas_import_alias WHERE version_id=?");
            bindText(source.get(),1,id);
            if (sqlite3_step(source.get())==SQLITE_ROW) state["localAlias"]=true;
        }
        else if (action=="folder") state["folder"]=value;
        else if (action=="favorite") state["favorite"]=value=="1"?1:0;
        else if (action=="restore") state["removed"]=0;
        else if (action=="remove") {
            auto used=prepare(db_.get(),"SELECT track_id,timeline_begin FROM clip WHERE asset_version_id=? ORDER BY timeline_begin");
            bindText(used.get(),1,id);
            std::string refs;
            while (sqlite3_step(used.get())==SQLITE_ROW)
                refs+=" "+columnText(used.get(),0)+"@"+std::to_string(sqlite3_column_int64(used.get(),1));
            if (!refs.empty()) return fail("asset_in_use",state.at("alias").get<std::string>()+" 已被引用"+refs);
            state["removed"]=1;
        } else return fail("invalid_action","请检查操作与名称");
        if (state==old) continue;
        extras["aliases"].push_back(old);
        changes["_extras"]["aliases"].push_back(state);
    }
    const auto next=before.revision+1;
    if (extras.empty()) {
        result.ok=true;
        result.newRevision=before.revision;
        return result;
    }
    applyAliasExtrasLocked(db_.get(),changes);
    auto rev = prepare(db_.get(), "INSERT INTO revision(revision,created_at,request_id,summary) VALUES(?,?,?,?)");
    bindInt64(rev.get(), 1, next);
    bindText(rev.get(), 2, nowIso());
    bindText(rev.get(), 3, requestId);
    bindText(rev.get(), 4, action=="rename"?"rename_asset":"bin_"+action);
    check(sqlite3_step(rev.get()), db_.get(), "alias revision");
    auto seq = before;
    seq.revision = next;
    persistSequence(db_.get(), seq);
    auto pending = undo_;
    stageUndo(pending, before.revision, before, requestId, extras);
    appendHistory(db_.get(), pending);
    tx.commit();
    undo_.swap(pending);
    redo_.clear();
    result.ok = true;
    result.newRevision = next;
    result.receiptId = "rcpt-" + requestId;
    result.undoToken = historyToken(*this, "undo", next, requestId);
    return result;
}

nlohmann::json ProjectStore::loadReceipt(const Id& requestId) const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT receipt FROM edit_batch WHERE request_id=?");
    bindText(stmt.get(), 1, requestId);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return nullptr;
    const auto text = columnText(stmt.get(), 0);
    return text.empty() ? nlohmann::json(nullptr) : nlohmann::json::parse(text);
}


static void prepareSource(AssetVersionRecord& rec) {
    if (!rec.mediaObjectId || !rec.originalPath || rec.originalPath->empty()) return;
    const auto path=pathFromUtf8(*rec.originalPath);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path,ec)) return;
    if (!rec.byteSize) rec.byteSize=static_cast<int64_t>(std::filesystem::file_size(path));
    if (!rec.sha256 || rec.sha256->empty() || *rec.sha256=="unknown") rec.sha256=sha256File(path);
#ifdef MANDUO_MEDIA_PROBE
    if (!rec.sourceIdentity) {
        const auto info=media::probeLocal(path);
        if (info.video || info.audio || info.still) rec.sourceIdentity=sourceIdentity(info,path);
    }
#endif
}

void ProjectStore::upsertAsset(const AssetVersionRecord& supplied) {
    auto record=supplied;
    prepareSource(record);
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    upsertAssetUnlocked(db_.get(), record);
    tx.commit();
}

void ProjectStore::upsertAssets(const std::vector<AssetVersionRecord>& supplied) {
    if (supplied.empty()) return;
    auto records=supplied;
    for (auto& record:records) prepareSource(record);
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    for (const auto& record : records) {
        upsertAssetUnlocked(db_.get(), record);
    }
    tx.commit();
}

void ProjectStore::upsertAssetUnlocked(sqlite3* db, const AssetVersionRecord& record) {
    auto existing=prepare(db,"SELECT 1 FROM asset_version WHERE asset_version_id=?");
    bindText(existing.get(),1,record.assetVersionId);
    const int state=sqlite3_step(existing.get());
    check(state,db,"lookup version before indexing");
    existing.reset();
    if (record.sourceNodeId) {
        auto node = prepare(db,
                            "INSERT INTO source_node(source_node_id,source_kind,host_project_id,canvas_id,episode_id,origin_id,alias,shot_index) "
                            "VALUES(?,?,NULL,?,?,NULL,?,?) ON CONFLICT(source_node_id) DO UPDATE SET alias=excluded.alias, "
                            "episode_id=excluded.episode_id, canvas_id=excluded.canvas_id, shot_index=excluded.shot_index");
        bindText(node.get(), 1, *record.sourceNodeId);
        bindText(node.get(), 2, record.canvasKind.empty() ? "local" : record.canvasKind);
        bindTextOrNull(node.get(), 3, record.canvasId);
        bindTextOrNull(node.get(), 4, record.episodeId);
        bindText(node.get(), 5, record.alias);
        if (record.shotIndex) bindInt64(node.get(), 6, *record.shotIndex);
        else sqlite3_bind_null(node.get(), 6);
        check(sqlite3_step(node.get()), db, "source_node");
    }
    AssetVersionRecord rec = record;
    if (rec.mediaObjectId && rec.originalPath && rec.originalPath->size()) {
        const auto mediaPath = manduo::pathFromUtf8(*rec.originalPath);
        if (std::filesystem::exists(mediaPath)) {
            if (!rec.byteSize) rec.byteSize = static_cast<int64_t>(std::filesystem::file_size(mediaPath));
            if (!rec.sha256 || rec.sha256->empty() || *rec.sha256 == "unknown") rec.sha256 = sha256File(mediaPath);
        }
    }
    if (rec.mediaObjectId) {
        const auto sha = rec.sha256.value_or("unknown");
        const int collected = (rec.relativePath && !rec.relativePath->empty()) ? 1 : 0;
        auto media = prepare(db,
                             "INSERT INTO media_object(media_object_id,sha256,byte_size,relative_path,original_path,collected,available) "
                             "VALUES(?,?,?,?,?,?,1) ON CONFLICT(media_object_id) DO UPDATE SET sha256=excluded.sha256, "
                             "byte_size=excluded.byte_size, relative_path=excluded.relative_path, original_path=excluded.original_path, "
                             "collected=excluded.collected, available=1");
        bindText(media.get(), 1, *rec.mediaObjectId);
        bindText(media.get(), 2, sha);
        bindInt64(media.get(), 3, rec.byteSize.value_or(0));
        bindTextOrNull(media.get(), 4, rec.relativePath);
        bindTextOrNull(media.get(), 5, rec.originalPath);
        bindInt64(media.get(), 6, collected);
        check(sqlite3_step(media.get()), db, "media_object");
    }
    auto stmt = prepare(db,
                        "INSERT INTO asset_version(asset_version_id,source_node_id,alias,is_current,duration_ticks,time_base_num,"
                        "time_base_den,width,height,media_object_id,created_at,context_id,play_order,stage,draft_json,intent_source_json) "
                        "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
                        "ON CONFLICT(asset_version_id) DO UPDATE SET alias=excluded.alias, is_current=excluded.is_current, "
                        "duration_ticks=excluded.duration_ticks, time_base_num=excluded.time_base_num, time_base_den=excluded.time_base_den, "
                        "width=excluded.width, height=excluded.height, media_object_id=excluded.media_object_id, "
                        "context_id=COALESCE(excluded.context_id, asset_version.context_id), "
                        "play_order=COALESCE(excluded.play_order, asset_version.play_order), "
                        "stage=COALESCE(excluded.stage, asset_version.stage), "
                        "draft_json=CASE WHEN excluded.draft_json IS NOT NULL THEN excluded.draft_json ELSE asset_version.draft_json END, "
                        "intent_source_json=COALESCE(excluded.intent_source_json, asset_version.intent_source_json)");
    bindText(stmt.get(), 1, record.assetVersionId);
    bindTextOrNull(stmt.get(), 2, record.sourceNodeId);
    bindText(stmt.get(), 3, record.alias);
    bindInt64(stmt.get(), 4, record.isCurrent ? 1 : 0);
    if (record.kind == MediaKind::Image) {
        for (int i=5; i<=7; ++i) sqlite3_bind_null(stmt.get(), i);
    } else {
        bindInt64(stmt.get(), 5, record.durationTicks);
        bindInt64(stmt.get(), 6, record.timeBase.num);
        bindInt64(stmt.get(), 7, record.timeBase.den);
    }
    if (record.width) bindInt64(stmt.get(), 8, *record.width);
    else sqlite3_bind_null(stmt.get(), 8);
    if (record.height) bindInt64(stmt.get(), 9, *record.height);
    else sqlite3_bind_null(stmt.get(), 9);
    bindTextOrNull(stmt.get(), 10, record.mediaObjectId);
    bindText(stmt.get(), 11, nowIso());
    bindTextOrNull(stmt.get(), 12, record.contextId);
    if (record.playOrder) bindInt64(stmt.get(), 13, *record.playOrder);
    else sqlite3_bind_null(stmt.get(), 13);
    bindTextOrNull(stmt.get(), 14, record.stage);
    bindTextOrNull(stmt.get(), 15, record.draftJson);
    bindTextOrNull(stmt.get(), 16, record.intentSourceJson);
    check(sqlite3_step(stmt.get()), db, "asset_version");
    saveSourceIdentity(db,rec);
    if (record.kind) {
        auto info = prepare(db, "INSERT OR REPLACE INTO asset_media_info VALUES(?,?,?,?,?)");
        bindText(info.get(), 1, record.assetVersionId);
        bindText(info.get(), 2, record.kindName());
        bindInt64(info.get(), 3, record.hasAudio);
        if (record.sampleRate) bindInt64(info.get(), 4, *record.sampleRate);
        if (record.channels) bindInt64(info.get(), 5, *record.channels);
        check(sqlite3_step(info.get()), db, "asset_media_info");
    }

    // Layered import intent: never touch author_kind='editor', never copy prompt to editor_notes, no-op on identical replay.
    const bool hasStructuredIntent = record.intentContextJson && record.intentContextJson->is_object();
    const bool hasFlatIntent = record.keywords || record.mood || record.characters || record.intent;
    if (hasStructuredIntent || hasFlatIntent) {
        auto optStr = [](const nlohmann::json& j, const char* k) -> std::optional<std::string> {
            if (!j.is_object() || !j.contains(k) || j[k].is_null()) return std::nullopt;
            if (j[k].is_string()) return j[k].get<std::string>();
            if (j[k].is_array()) {
                std::string joined;
                for (size_t i = 0; i < j[k].size(); ++i) {
                    if (i > 0) joined += ", ";
                    joined += j[k][i].is_string() ? j[k][i].get<std::string>() : j[k][i].dump();
                }
                return joined;
            }
            return j[k].dump();
        };
        const nlohmann::json ij = hasStructuredIntent ? *record.intentContextJson : nlohmann::json::object();
        const auto episode = optStr(ij, "episode");
        const auto scene = optStr(ij, "scene");
        const auto shot = optStr(ij, "shot");
        const auto synopsis = hasStructuredIntent ? optStr(ij, "synopsis") : record.intent;
        const auto characters = hasStructuredIntent ? optStr(ij, "characters") : record.characters;
        const auto location = optStr(ij, "location");
        const auto cameraMove = optStr(ij, "cameraMove");
        const auto keywords = hasStructuredIntent ? optStr(ij, "keywords") : record.keywords;
        const auto mood = hasStructuredIntent ? optStr(ij, "mood") : record.mood;
        const auto role = optStr(ij, "role");
        const auto rhythmNotes = optStr(ij, "rhythmNotes");
        const auto dialogueNotes = optStr(ij, "dialogueNotes");
        const auto planArtifactId = optStr(ij, "planArtifactId");
        const auto sourceRevision = optStr(ij, "sourceRevision");
        const auto sourceDigest = optStr(ij, "sourceDigest");
        const int redacted = ij.value("redacted", false) ? 1 : 0;

        int latestRev = 0;
        bool sameAsLatest = false;
        {
            auto q = prepare(db,
                "SELECT revision,episode,scene,shot,synopsis,characters,location,camera_move,keywords,mood,role,"
                "rhythm_notes,dialogue_notes,plan_artifact_id,source_revision,source_digest,redacted "
                "FROM intent WHERE asset_version_id=? AND author_kind='import' ORDER BY revision DESC, rowid DESC LIMIT 1");
            bindText(q.get(), 1, record.assetVersionId);
            if (sqlite3_step(q.get()) == SQLITE_ROW) {
                latestRev = sqlite3_column_int(q.get(), 0);
                auto eqCol = [&](int idx, const std::optional<std::string>& val) {
                    const bool isNull = sqlite3_column_type(q.get(), idx) == SQLITE_NULL;
                    if (!val) return isNull;
                    return !isNull && columnText(q.get(), idx) == *val;
                };
                sameAsLatest = eqCol(1, episode) && eqCol(2, scene) && eqCol(3, shot) && eqCol(4, synopsis) &&
                               eqCol(5, characters) && eqCol(6, location) && eqCol(7, cameraMove) &&
                               eqCol(8, keywords) && eqCol(9, mood) && eqCol(10, role) &&
                               eqCol(11, rhythmNotes) && eqCol(12, dialogueNotes) &&
                               eqCol(13, planArtifactId) && eqCol(14, sourceRevision) &&
                               eqCol(15, sourceDigest) && (sqlite3_column_int(q.get(), 16) == redacted);
            }
        }
        if (!sameAsLatest) {
            const int nextRev = latestRev + 1;
            auto intent = prepare(db,
                "INSERT INTO intent(intent_id,asset_version_id,revision,author_kind,author,created_at,episode,scene,shot,"
                "synopsis,characters,location,camera_move,keywords,mood,role,rhythm_notes,dialogue_notes,"
                "plan_artifact_id,source_revision,source_digest,redacted) "
                "VALUES(?,?,?,'import','host',?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
            bindText(intent.get(), 1, "intent-import-" + record.assetVersionId + "-r" + std::to_string(nextRev));
            bindText(intent.get(), 2, record.assetVersionId);
            bindInt64(intent.get(), 3, nextRev);
            bindText(intent.get(), 4, nowIso());
            bindTextOrNull(intent.get(), 5, episode);
            bindTextOrNull(intent.get(), 6, scene);
            bindTextOrNull(intent.get(), 7, shot);
            bindTextOrNull(intent.get(), 8, synopsis);
            bindTextOrNull(intent.get(), 9, characters);
            bindTextOrNull(intent.get(), 10, location);
            bindTextOrNull(intent.get(), 11, cameraMove);
            bindTextOrNull(intent.get(), 12, keywords);
            bindTextOrNull(intent.get(), 13, mood);
            bindTextOrNull(intent.get(), 14, role);
            bindTextOrNull(intent.get(), 15, rhythmNotes);
            bindTextOrNull(intent.get(), 16, dialogueNotes);
            bindTextOrNull(intent.get(), 17, planArtifactId);
            bindTextOrNull(intent.get(), 18, sourceRevision);
            bindTextOrNull(intent.get(), 19, sourceDigest);
            bindInt64(intent.get(), 20, redacted);
            check(sqlite3_step(intent.get()), db, "intent import");
        }
    }

    // Layered generation record: preserve verified_task evidence; reject conflicting verified_task; no-op on replay.
    const bool hasStructuredGen = record.generationRecordJson && record.generationRecordJson->is_object();
    if (hasStructuredGen || record.prompt) {
        const nlohmann::json gj = hasStructuredGen ? *record.generationRecordJson : nlohmann::json::object();
        auto optGStr = [&](const char* k) -> std::optional<std::string> {
            if (!gj.is_object() || !gj.contains(k) || gj[k].is_null()) return std::nullopt;
            if (gj[k].is_string()) return gj[k].get<std::string>();
            return gj[k].dump();
        };
        const auto taskId = optGStr("taskId");
        const auto provider = optGStr("provider");
        const auto model = optGStr("model");
        const auto workflow = optGStr("workflow");
        const auto workflowVersion = optGStr("workflowVersion");
        const auto seed = optGStr("seed");
        const auto disclosedParams = (gj.contains("disclosedParams") && !gj["disclosedParams"].is_null()) ? std::optional<std::string>(gj["disclosedParams"].dump()) : std::nullopt;
        const auto prompt = hasStructuredGen ? optGStr("prompt") : record.prompt;
        const auto negativePrompt = optGStr("negativePrompt");
        const auto referenceIds = (gj.contains("referenceIds") && !gj["referenceIds"].is_null()) ? std::optional<std::string>(gj["referenceIds"].dump()) : std::nullopt;
        const auto createdAt = optGStr("createdAt");
        const auto promptChannels = (gj.contains("promptChannels") && !gj["promptChannels"].is_null()) ? std::optional<std::string>(gj["promptChannels"].dump()) : std::nullopt;
        const std::string evidenceSource = hasStructuredGen ? gj.value("evidenceSource", std::string{"version_record"}) : std::string{"legacy_snapshot"};
        const int redacted = gj.value("redacted", false) ? 1 : 0;

        int latestRev = 0;
        bool skipWrite = false;
        {
            auto q = prepare(db,
                "SELECT revision,task_id,prompt,negative_prompt,prompt_channels_json,evidence_source,provider,model,seed,disclosed_params "
                "FROM generation WHERE asset_version_id=? ORDER BY revision DESC, rowid DESC LIMIT 1");
            bindText(q.get(), 1, record.assetVersionId);
            if (sqlite3_step(q.get()) == SQLITE_ROW) {
                latestRev = sqlite3_column_int(q.get(), 0);
                auto eqCol = [&](int idx, const std::optional<std::string>& val) {
                    const bool isNull = sqlite3_column_type(q.get(), idx) == SQLITE_NULL;
                    if (!val) return isNull;
                    return !isNull && columnText(q.get(), idx) == *val;
                };
                const std::string prevEv = columnText(q.get(), 5);
                const bool exactSame = eqCol(1, taskId) && eqCol(2, prompt) && eqCol(3, negativePrompt) &&
                                       eqCol(4, promptChannels) && (prevEv == evidenceSource) &&
                                       eqCol(6, provider) && eqCol(7, model) && eqCol(8, seed) && eqCol(9, disclosedParams);
                if (exactSame) {
                    skipWrite = true;
                } else if (prevEv == "verified_task") {
                    if (evidenceSource == "verified_task") {
                        // Contradictory verified_task submission for same assetVersionId -> reject!
                        throw std::runtime_error("generation_conflict: contradictory verified_task for " + record.assetVersionId);
                    }
                    // §4.2: Verified historical evidence is never overwritten/downgraded by upstream task cleanup.
                    skipWrite = true;
                }
            }
        }
        if (!skipWrite) {
            const int nextRev = latestRev + 1;
            auto gen = prepare(db,
                "INSERT INTO generation(generation_id,asset_version_id,task_id,provider,model,workflow,workflow_version,"
                "seed,disclosed_params,prompt,negative_prompt,reference_ids,created_at,prompt_channels_json,evidence_source,redacted,revision) "
                "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
            bindText(gen.get(), 1, "gen-" + record.assetVersionId + "-r" + std::to_string(nextRev));
            bindText(gen.get(), 2, record.assetVersionId);
            bindTextOrNull(gen.get(), 3, taskId);
            bindTextOrNull(gen.get(), 4, provider);
            bindTextOrNull(gen.get(), 5, model);
            bindTextOrNull(gen.get(), 6, workflow);
            bindTextOrNull(gen.get(), 7, workflowVersion);
            bindTextOrNull(gen.get(), 8, seed);
            bindTextOrNull(gen.get(), 9, disclosedParams);
            bindTextOrNull(gen.get(), 10, prompt);
            bindTextOrNull(gen.get(), 11, negativePrompt);
            bindTextOrNull(gen.get(), 12, referenceIds);
            bindTextOrNull(gen.get(), 13, createdAt);
            bindTextOrNull(gen.get(), 14, promptChannels);
            bindText(gen.get(), 15, evidenceSource);
            bindInt64(gen.get(), 16, redacted);
            bindInt64(gen.get(), 17, nextRev);
            check(sqlite3_step(gen.get()), db, "generation");
        }
    }
    if (auto refreshed = getAssetUnlocked(record.assetVersionId)) {
        indexAssetLocked(db, *refreshed, state == SQLITE_ROW);
    } else {
        indexAssetLocked(db, record, state == SQLITE_ROW);
    }
}

// Include unplaced, disabled and historical versions. Do not resolve every
// asset on disk here: some originals can live on disconnected network drives.
std::vector<std::string> ProjectStore::mediaPaths() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT original_path,relative_path FROM media_object");
    std::vector<std::string> paths;
    int rc;
    while ((rc = sqlite3_step(stmt.get())) == SQLITE_ROW) {
        const auto original = columnText(stmt.get(), 0);
        const auto relative = columnText(stmt.get(), 1);
        if (!original.empty()) paths.push_back(original);
        if (!relative.empty()) paths.push_back(pathToUtf8(root_ / pathFromUtf8(relative)));
    }
    check(rc, db_.get(), "read protected media paths");
    return paths;
}

std::optional<AssetVersionRecord> ProjectStore::getAsset(const Id& assetVersionId) const {
    std::lock_guard lock(*mutex_);
    return getAssetUnlocked(assetVersionId);
}

static AssetVersionRecord readBinAsset(const StmtPtr& stmt, const std::filesystem::path& root_) {
    AssetVersionRecord r;
    r.assetVersionId = columnText(stmt.get(), 0);
    if (sqlite3_column_type(stmt.get(), 1) != SQLITE_NULL) r.sourceNodeId = columnText(stmt.get(), 1);
    r.alias = columnText(stmt.get(), 2);
    r.isCurrent = sqlite3_column_int(stmt.get(), 3) != 0;
    if (sqlite3_column_type(stmt.get(), 4) != SQLITE_NULL) r.mediaObjectId = columnText(stmt.get(), 4);
    r.durationTicks = sqlite3_column_int64(stmt.get(), 5);
    if (sqlite3_column_type(stmt.get(), 14) != SQLITE_NULL) {
        const auto type = columnText(stmt.get(), 14);
        r.kind = type == "audio" ? MediaKind::Audio : type == "image" ? MediaKind::Image : MediaKind::Video;
        r.hasAudio = sqlite3_column_int(stmt.get(), 15) != 0;
        if (sqlite3_column_type(stmt.get(),16)!=SQLITE_NULL) r.sampleRate=sqlite3_column_int(stmt.get(),16);
        if (sqlite3_column_type(stmt.get(),17)!=SQLITE_NULL) r.channels=sqlite3_column_int(stmt.get(),17);
    }
    if (r.kind != MediaKind::Image) r.timeBase = Rational::reduced(sqlite3_column_int64(stmt.get(), 6), sqlite3_column_int64(stmt.get(), 7));
    if (sqlite3_column_type(stmt.get(), 8) != SQLITE_NULL) r.width = sqlite3_column_int(stmt.get(), 8);
    if (sqlite3_column_type(stmt.get(), 9) != SQLITE_NULL) r.height = sqlite3_column_int(stmt.get(), 9);
    if (sqlite3_column_type(stmt.get(), 10) != SQLITE_NULL) r.sha256 = columnText(stmt.get(), 10);
    if (sqlite3_column_type(stmt.get(), 11) != SQLITE_NULL) r.byteSize = sqlite3_column_int64(stmt.get(), 11);
    if (sqlite3_column_type(stmt.get(), 12) != SQLITE_NULL) r.relativePath = columnText(stmt.get(), 12);
    if (sqlite3_column_type(stmt.get(), 13) != SQLITE_NULL) r.originalPath = columnText(stmt.get(), 13);
    if (sqlite3_column_count(stmt.get())>18) {
        if (sqlite3_column_type(stmt.get(),18)!=SQLITE_NULL) r.keywords=columnText(stmt.get(),18);
        if (sqlite3_column_type(stmt.get(),19)!=SQLITE_NULL) r.mood=columnText(stmt.get(),19);
        if (sqlite3_column_type(stmt.get(),20)!=SQLITE_NULL) r.intent=columnText(stmt.get(),20);
        if (sqlite3_column_type(stmt.get(),21)!=SQLITE_NULL) r.shotIndex=sqlite3_column_int(stmt.get(),21);
    }
    if (sqlite3_column_count(stmt.get())>27) {
        if (sqlite3_column_type(stmt.get(),27)!=SQLITE_NULL) r.contextId=columnText(stmt.get(),27);
        if (sqlite3_column_type(stmt.get(),28)!=SQLITE_NULL) r.playOrder=sqlite3_column_int(stmt.get(),28);
        if (sqlite3_column_type(stmt.get(),29)!=SQLITE_NULL) r.stage=columnText(stmt.get(),29);
        if (sqlite3_column_type(stmt.get(),30)!=SQLITE_NULL) r.draftJson=columnText(stmt.get(),30);
        if (sqlite3_column_type(stmt.get(),31)!=SQLITE_NULL) r.characters=columnText(stmt.get(),31);
        if (sqlite3_column_type(stmt.get(),32)!=SQLITE_NULL) r.prompt=columnText(stmt.get(),32);
        if (sqlite3_column_type(stmt.get(),33)!=SQLITE_NULL) r.editorNotes=columnText(stmt.get(),33);
        if (sqlite3_column_type(stmt.get(),34)!=SQLITE_NULL) r.sceneSummary=columnText(stmt.get(),34);
        if (sqlite3_column_type(stmt.get(),35)!=SQLITE_NULL) r.roleSummary=columnText(stmt.get(),35);
        const bool hasDial = sqlite3_column_type(stmt.get(),36)!=SQLITE_NULL && !columnText(stmt.get(),36).empty();
        r.hasDialogue = hasDial;
        r.hasPrompt = r.prompt && !r.prompt->empty();
        if (r.hasPrompt) r.promptPreview = utf8PreviewCodePoints(*r.prompt, 80);
        r.moodSummary = r.mood.value_or("");
        if (sqlite3_column_count(stmt.get())>38) {
            r.importIntentRevision = sqlite3_column_int(stmt.get(), 37);
            r.editorIntentRevision = sqlite3_column_int(stmt.get(), 38);
        }
    }
    if (r.relativePath) {
        const auto retained = root_ / manduo::pathFromUtf8(*r.relativePath);
        std::error_code ec;
        if (std::filesystem::is_regular_file(retained,ec))
            r.originalPath = manduo::pathToUtf8(retained);
    }
    return r;
}

std::optional<AssetVersionRecord> ProjectStore::getAssetUnlocked(const Id& assetVersionId) const {
    auto stmt = prepare(db_.get(),
                        "SELECT a.asset_version_id,a.source_node_id,a.alias,a.is_current,a.media_object_id,a.duration_ticks,"
                        "a.time_base_num,a.time_base_den,a.width,a.height,m.sha256,m.byte_size,m.relative_path,m.original_path,"
                        "i.kind,i.has_audio,i.sample_rate,i.channels,ti.keywords,ti.mood,ti.synopsis,s.shot_index,"
                        "NULL,NULL,0,NULL,NULL,"
                        "a.context_id,a.play_order,a.stage,a.draft_json,ti.characters,g.prompt,te.editor_notes,"
                        "ti.scene,ti.role,ti.dialogue_notes,COALESCE(ti.revision,0),COALESCE(te.revision,0) "
                        "FROM asset_version a LEFT JOIN media_object m ON m.media_object_id=a.media_object_id "
                        "LEFT JOIN asset_media_info i ON i.asset_version_id=a.asset_version_id "
                        "LEFT JOIN source_node s ON s.source_node_id=a.source_node_id "
                        "LEFT JOIN intent ti ON ti.rowid=(SELECT rowid FROM intent x WHERE x.asset_version_id=a.asset_version_id AND x.author_kind='import' ORDER BY x.revision DESC,x.rowid DESC LIMIT 1) "
                        "LEFT JOIN intent te ON te.rowid=(SELECT rowid FROM intent x WHERE x.asset_version_id=a.asset_version_id AND x.author_kind='editor' ORDER BY x.revision DESC,x.rowid DESC LIMIT 1) "
                        "LEFT JOIN generation g ON g.rowid=(SELECT rowid FROM generation x WHERE x.asset_version_id=a.asset_version_id ORDER BY x.revision DESC,x.rowid DESC LIMIT 1) "
                        "WHERE a.asset_version_id=?");
    bindText(stmt.get(), 1, assetVersionId);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
    return readBinAsset(stmt,root_);
}

std::vector<ProjectStore::BinItem> ProjectStore::binPage(SearchQuery query,const nlohmann::json& filters) const {
    std::lock_guard lock(*mutex_);
    const auto limit=query.limit, offset=std::max(0,query.offset);
    const bool ranked=!normalizeText(query.text).empty();
    nlohmann::json matches=nlohmann::json::array();
    if (ranked) {
        query.limit=-1;
        query.offset=0;
        std::unordered_set<Id> matched;
        for (const auto& hit:search(query))
            if (matched.insert(hit.assetVersionId).second) matches.push_back(hit.assetVersionId);
        auto names=prepare(db_.get(),"SELECT a.asset_version_id FROM asset_version a "
            "JOIN canvas_title n ON n.node_id=a.source_node_id WHERE instr(n.normalized,?)>0 ORDER BY a.asset_version_id");
        bindText(names.get(),1,normalizeText(query.text));
        for (;;) {
            const int rc=sqlite3_step(names.get());
            check(rc,db_.get(),"find canvas title");
            if (rc==SQLITE_DONE) break;
            auto id=columnText(names.get(),0);
            if (matched.insert(id).second) matches.push_back(id);
        }
        if (matches.empty()) return {};
    }
    std::string sql=R"SQL(
        SELECT a.asset_version_id,a.source_node_id,a.alias,a.is_current,a.media_object_id,a.duration_ticks,
          a.time_base_num,a.time_base_den,a.width,a.height,m.sha256,m.byte_size,m.relative_path,m.original_path,
          i.kind,i.has_audio,i.sample_rate,i.channels,ti.keywords,ti.mood,ti.synopsis,s.shot_index,
          b.folder,b.favorite,(SELECT count(*) FROM clip c WHERE c.asset_version_id=a.asset_version_id) AS refs,
          n.title,CASE WHEN local.version_id IS NULL THEN orig.original END,
          a.context_id,a.play_order,a.stage,a.draft_json,ti.characters,g.prompt,te.editor_notes,
          ti.scene,ti.role,ti.dialogue_notes,COALESCE(ti.revision,0),COALESCE(te.revision,0)
        FROM asset_version a
        LEFT JOIN canvas_title n ON n.node_id=a.source_node_id
        LEFT JOIN canvas_import_alias orig ON orig.version_id=a.asset_version_id
        LEFT JOIN canvas_local_alias local ON local.version_id=a.asset_version_id
        LEFT JOIN media_object m USING(media_object_id)
        LEFT JOIN asset_media_info i USING(asset_version_id)
        LEFT JOIN source_node s USING(source_node_id)
        LEFT JOIN bin_state b ON b.id=a.asset_version_id
        LEFT JOIN intent ti ON ti.rowid=(SELECT rowid FROM intent x WHERE x.asset_version_id=a.asset_version_id
                                        AND x.author_kind='import' ORDER BY x.revision DESC,x.rowid DESC LIMIT 1)
        LEFT JOIN intent te ON te.rowid=(SELECT rowid FROM intent x WHERE x.asset_version_id=a.asset_version_id
                                        AND x.author_kind='editor' ORDER BY x.revision DESC,x.rowid DESC LIMIT 1)
        LEFT JOIN generation g ON g.rowid=(SELECT rowid FROM generation x WHERE x.asset_version_id=a.asset_version_id
                                          ORDER BY x.revision DESC,x.rowid DESC LIMIT 1)
    )SQL";
    if (ranked) sql+=" JOIN json_each(?1) r ON r.value=a.asset_version_id ";
    sql+=" WHERE COALESCE(b.removed,0)=?2 ";
    const auto version=filters.value("assetVersionId",std::string{});
    if (!version.empty()) sql+=" AND a.asset_version_id=?11 ";
    if (query.scope=="current") sql+=" AND a.is_current=1";
    if (query.scope=="history") sql+=" AND a.is_current=0";
    if (filters.value("favorite",false)) sql+=" AND b.favorite=1";
    if (filters.value("used",false)) sql+=" AND refs>0";
    sql+=R"SQL(
        AND (?3='' OR i.kind=?3)
        AND (?4='' OR b.folder=?4)
        AND (?5='' OR s.shot_index=CAST(?5 AS INTEGER))
        AND (?6='' OR instr(COALESCE(ti.keywords,''),?6)>0)
        AND (?7='' OR a.duration_ticks*1.0*a.time_base_num/a.time_base_den>=CAST(?7 AS REAL))
        AND (?8='' OR a.duration_ticks*1.0*a.time_base_num/a.time_base_den<=CAST(?8 AS REAL))
    )SQL";
    sql+=ranked ? " ORDER BY r.key" : " ORDER BY COALESCE(s.shot_index,100000),a.alias,a.asset_version_id";
    const bool offline=filters.value("offline",false);
    sql+=" LIMIT ?9 OFFSET ?10";
    auto stmt=prepare(db_.get(),sql);
    if (ranked) bindText(stmt.get(),1,matches.dump());
    bindInt64(stmt.get(),2,filters.value("removed",false));
    int param=3;
    for (auto key:{"kind","folder","shot","tag","min","max"})
        bindText(stmt.get(),param++,filters.value(key,std::string{}));
    bindInt64(stmt.get(),9,offline?-1:limit);
    bindInt64(stmt.get(),10,offline?0:offset);
    if (!version.empty()) bindText(stmt.get(),11,version);
    std::vector<BinItem> result;
    int skipped=0;
    while (limit<0 || int(result.size())<limit) {
        const int rc=sqlite3_step(stmt.get());
        check(rc,db_.get(),"bin page");
        if (rc==SQLITE_DONE) break;
        auto a=readBinAsset(stmt,root_);
        if (offline) {
            std::error_code ec;
            if (a.originalPath && std::filesystem::is_regular_file(pathFromUtf8(*a.originalPath),ec)) continue;
            if (skipped++<offset) continue;
        }
        result.push_back({std::move(a),columnText(stmt.get(),22),sqlite3_column_int(stmt.get(),23)!=0,
                          sqlite3_column_int(stmt.get(),24),columnText(stmt.get(),25),columnText(stmt.get(),26)});
    }
    return result;
}

void ProjectStore::indexAssetLocked(sqlite3* db, const AssetVersionRecord& record, bool replace) {
    if (replace) {
        auto del = prepare(db, "DELETE FROM asset_fts WHERE asset_version_id=?");
        bindText(del.get(), 1, record.assetVersionId);
        check(sqlite3_step(del.get()), db, "fts delete");
        auto clear = prepare(db, "DELETE FROM short_token WHERE asset_version_id=?");
        bindText(clear.get(), 1, record.assetVersionId);
        check(sqlite3_step(clear.get()), db, "short_token clear");
    }
    auto ins = prepare(db, "INSERT INTO asset_fts(asset_version_id,alias,keywords,mood,characters,intent,prompt) "
                           "VALUES(?,?,?,?,?,?,?)");
    bindText(ins.get(), 1, record.assetVersionId);
    bindText(ins.get(), 2, normalizeText(record.alias));
    bindText(ins.get(), 3, normalizeText(record.keywords.value_or("")));
    bindText(ins.get(), 4, normalizeText(record.mood.value_or("")));
    bindText(ins.get(), 5, normalizeText(record.characters.value_or("")));
    std::string intentCombined = record.intent.value_or("");
    if (record.editorNotes && !record.editorNotes->empty()) {
        if (!intentCombined.empty()) intentCombined += " ";
        intentCombined += *record.editorNotes;
    }
    bindText(ins.get(), 6, normalizeText(intentCombined));
    bindText(ins.get(), 7, normalizeText(record.prompt.value_or("")));
    check(sqlite3_step(ins.get()), db, "fts insert");
    auto tok = prepare(db, "INSERT OR IGNORE INTO short_token(token,asset_version_id,field) VALUES(?,?,?)");
    auto addField = [&](const std::string& field, const std::string& raw) {
        if (raw.empty()) return;
        const auto norm = normalizeText(raw);
        for (const auto& token : shortTokens(norm)) {
            if (token.empty()) continue;
            sqlite3_reset(tok.get());
            sqlite3_clear_bindings(tok.get());
            bindText(tok.get(), 1, token);
            bindText(tok.get(), 2, record.assetVersionId);
            bindText(tok.get(), 3, field);
            check(sqlite3_step(tok.get()), db, "short_token");
        }
    };
    addField("alias", record.alias);
    if (record.keywords) addField("keywords", *record.keywords);
    if (record.mood) addField("mood", *record.mood);
    if (record.characters) addField("characters", *record.characters);
    if (!intentCombined.empty()) addField("intent", intentCombined);
    if (record.prompt) addField("prompt", *record.prompt);
}

void ProjectStore::rebuildIndex() {
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    check(sqlite3_exec(db_.get(), "DELETE FROM asset_fts; DELETE FROM short_token;", nullptr, nullptr, nullptr), db_.get(),
          "clear index");
    auto stmt = prepare(db_.get(), "SELECT asset_version_id FROM asset_version ORDER BY asset_version_id");
    std::vector<std::string> ids;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) ids.push_back(columnText(stmt.get(), 0));
    stmt.reset();
    for (const auto& id : ids) {
        if (auto r = getAssetUnlocked(id)) indexAssetLocked(db_.get(), *r, false);
    }
    tx.commit();
}

std::vector<SearchHit> ProjectStore::search(const SearchQuery& query) const {
    std::lock_guard lock(*mutex_);
    std::vector<SearchHit> hits;
    const auto norm = normalizeText(query.text);
    if (norm.empty()) {
        std::string sql =
            "SELECT a.asset_version_id, a.alias, s.shot_index "
            "FROM asset_version a LEFT JOIN source_node s ON s.source_node_id=a.source_node_id";
        if (query.scope == "current") sql += " WHERE a.is_current=1";
        else if (query.scope == "history") sql += " WHERE a.is_current=0";
        sql += " ORDER BY COALESCE(s.shot_index, 100000), a.alias, a.asset_version_id LIMIT ? OFFSET ?";
        auto stmt = prepare(db_.get(), sql);
        sqlite3_bind_int64(stmt.get(), 1, query.limit);
        sqlite3_bind_int64(stmt.get(), 2, query.offset);
        while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
            SearchHit hit;
            hit.assetVersionId = columnText(stmt.get(), 0);
            hit.alias = columnText(stmt.get(), 1);
            if (sqlite3_column_type(stmt.get(), 2) != SQLITE_NULL) hit.shotIndex = sqlite3_column_int(stmt.get(), 2);
            hits.push_back(std::move(hit));
        }
        return hits;
    }
    // Split on spaces: default AND across terms. Terms shorter than 3 chars go through short_token
    // because FTS5 trigram cannot match substrings shorter than three Unicode characters.
    std::vector<std::string> terms;
    std::string cur;
    for (char ch : norm) {
        if (ch == ' ') {
            if (!cur.empty()) terms.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(ch);
        }
    }
    if (!cur.empty()) terms.push_back(cur);
    if (terms.empty()) return hits;

    std::string whereScope;
    if (query.scope == "current") whereScope = " AND a.is_current=1";
    else if (query.scope == "history") whereScope = " AND a.is_current=0";

    // Collect candidate ids that match every term (AND).
    std::optional<std::vector<std::string>> candidates;
    auto intersect = [&](const std::vector<std::string>& ids) {
        std::unordered_set<std::string> matches(ids.begin(),ids.end());
        if (!candidates) candidates.emplace(matches.begin(),matches.end());
        else std::erase_if(*candidates,[&](const auto& id){ return !matches.contains(id); });
    };

    for (const auto& term : terms) {
        std::vector<std::string> ids;
        if (unicodeLength(term) < 3) {
            auto stmt = prepare(db_.get(), "SELECT DISTINCT asset_version_id FROM short_token WHERE token=?");
            bindText(stmt.get(), 1, term);
            while (sqlite3_step(stmt.get()) == SQLITE_ROW) ids.push_back(columnText(stmt.get(), 0));
        } else {
            // Escape FTS5 special characters by wrapping as a phrase.
            std::string phrase = "\"";
            for (char ch : term) {
                if (ch == '"') phrase += "\"\"";
                else phrase.push_back(ch);
            }
            phrase += "\"";
            auto stmt = prepare(db_.get(), "SELECT asset_version_id FROM asset_fts WHERE asset_fts MATCH ?");
            bindText(stmt.get(), 1, phrase);
            while (sqlite3_step(stmt.get()) == SQLITE_ROW) ids.push_back(columnText(stmt.get(), 0));
            // Also include short-token exact hits (aliases / 2-char leftovers).
            auto shortStmt = prepare(db_.get(), "SELECT DISTINCT asset_version_id FROM short_token WHERE token=?");
            bindText(shortStmt.get(), 1, term);
            while (sqlite3_step(shortStmt.get()) == SQLITE_ROW) ids.push_back(columnText(shortStmt.get(), 0));
        }
        intersect(ids);
        if (candidates && candidates->empty()) return hits;
    }

    if (!candidates) return hits;
    auto stmt = prepare(db_.get(),
                            "SELECT a.alias, a.is_current, s.shot_index, i.keywords, i.mood, i.characters, i.synopsis, g.prompt "
                            "FROM asset_version a LEFT JOIN source_node s ON s.source_node_id=a.source_node_id "
                            "LEFT JOIN intent i ON i.asset_version_id=a.asset_version_id "
                            "LEFT JOIN generation g ON g.asset_version_id=a.asset_version_id "
                            "WHERE a.asset_version_id=?" + whereScope);
    for (const auto& id : *candidates) {
        sqlite3_reset(stmt.get());
        bindText(stmt.get(), 1, id);
        if (sqlite3_step(stmt.get()) != SQLITE_ROW) continue;
        SearchHit hit;
        hit.assetVersionId = id;
        hit.alias = columnText(stmt.get(), 0);
        if (sqlite3_column_type(stmt.get(), 2) != SQLITE_NULL) hit.shotIndex = sqlite3_column_int(stmt.get(), 2);
        auto maybeField = [&](int col, const char* name, const std::string& raw) {
            if (sqlite3_column_type(stmt.get(), col) == SQLITE_NULL) return;
            const auto n = normalizeText(raw);
            for (const auto& term : terms)
                if (n.find(term) != std::string::npos) hit.fields.emplace_back(name);
        };
        if (normalizeText(hit.alias).find(terms[0]) != std::string::npos) hit.fields.emplace_back("alias");
        maybeField(3, "keywords", columnText(stmt.get(), 3));
        maybeField(4, "mood", columnText(stmt.get(), 4));
        maybeField(5, "characters", columnText(stmt.get(), 5));
        maybeField(6, "intent", columnText(stmt.get(), 6));
        maybeField(7, "prompt", columnText(stmt.get(), 7));
        hits.push_back(std::move(hit));
    }
    auto rank = [&](const SearchHit& h) {
        const auto aliasNorm = normalizeText(h.alias);
        int score = 0;
        if (aliasNorm == norm) score += 1000;
        if (aliasNorm.find(norm) != std::string::npos) score += 700;
        for (const auto& f : h.fields) {
            if (f == "keywords") score += 500;
            else if (f == "mood" || f == "intent") score += 300;
            else if (f == "prompt") score += 100;
        }
        return score;
    };
    for (auto& hit:hits) hit.score=rank(hit);
    std::sort(hits.begin(), hits.end(), [](const SearchHit& a, const SearchHit& b) {
        const auto ra = a.score, rb = b.score;
        if (ra != rb) return ra > rb;
        if (a.shotIndex.value_or(INT_MAX)!=b.shotIndex.value_or(INT_MAX)) return a.shotIndex.value_or(INT_MAX)<b.shotIndex.value_or(INT_MAX);
        return a.assetVersionId < b.assetVersionId;
    });
    if (query.offset > 0 && query.offset < static_cast<int>(hits.size()))
        hits.erase(hits.begin(), hits.begin() + query.offset);
    else if (query.offset >= static_cast<int>(hits.size()))
        hits.clear();
    if (query.limit >= 0 && static_cast<int>(hits.size()) > query.limit) hits.resize(static_cast<size_t>(query.limit));
    return hits;
}


bool ProjectStore::upsertAnalysis(const AnalysisRecord& record, bool replaceExisting) {
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    auto stmt = prepare(db_.get(),
                        "INSERT INTO analysis(analysis_id,asset_version_id,kind,algorithm_version,confidence,"
                        "start_pts,end_pts,time_base_num,time_base_den,payload) VALUES(?,?,?,?,?,?,?,?,?,?) "
                        "ON CONFLICT(analysis_id) DO UPDATE SET asset_version_id=excluded.asset_version_id, "
                        "kind=excluded.kind, algorithm_version=excluded.algorithm_version, confidence=excluded.confidence, "
                        "start_pts=excluded.start_pts, end_pts=excluded.end_pts, time_base_num=excluded.time_base_num, "
                        "time_base_den=excluded.time_base_den, payload=excluded.payload WHERE ?");
    bindText(stmt.get(), 1, record.analysisId);
    bindText(stmt.get(), 2, record.assetVersionId);
    bindText(stmt.get(), 3, record.kind);
    bindText(stmt.get(), 4, record.algorithmVersion);
    bindDouble(stmt.get(), 5, record.confidence);
    bindInt64(stmt.get(), 6, record.startPts);
    bindInt64(stmt.get(), 7, record.endPts);
    bindInt64(stmt.get(), 8, record.timeBase.num);
    bindInt64(stmt.get(), 9, record.timeBase.den);
    bindText(stmt.get(), 10, record.payload);
    bindInt64(stmt.get(), 11, replaceExisting ? 1 : 0);
    check(sqlite3_step(stmt.get()), db_.get(), "analysis upsert");
    const bool written = sqlite3_changes(db_.get()) != 0;
    tx.commit();
    return written;
}

static AnalysisRecord readAnalysisRow(sqlite3_stmt* stmt) {
    AnalysisRecord r;
    r.analysisId = columnText(stmt, 0);
    r.assetVersionId = columnText(stmt, 1);
    r.kind = columnText(stmt, 2);
    r.algorithmVersion = columnText(stmt, 3);
    r.confidence = sqlite3_column_double(stmt, 4);
    r.startPts = sqlite3_column_int64(stmt, 5);
    r.endPts = sqlite3_column_int64(stmt, 6);
    r.timeBase = Rational::reduced(sqlite3_column_int64(stmt, 7), sqlite3_column_int64(stmt, 8));
    r.payload = columnText(stmt, 9);
    return r;
}

std::optional<AnalysisRecord> ProjectStore::getAnalysis(const Id& analysisId) const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(),
                        "SELECT analysis_id,asset_version_id,kind,algorithm_version,confidence,start_pts,end_pts,"
                        "time_base_num,time_base_den,payload FROM analysis WHERE analysis_id=?");
    bindText(stmt.get(), 1, analysisId);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
    return readAnalysisRow(stmt.get());
}

std::vector<AnalysisRecord> ProjectStore::listAnalysis(const Id& assetVersionId, const std::string& kind) const {
    std::lock_guard lock(*mutex_);
    std::string sql = "SELECT analysis_id,asset_version_id,kind,algorithm_version,confidence,start_pts,end_pts,"
                      "time_base_num,time_base_den,payload FROM analysis";
    std::vector<std::string> clauses;
    if (!assetVersionId.empty()) clauses.emplace_back("asset_version_id=?");
    if (!kind.empty()) clauses.emplace_back("kind=?");
    if (!clauses.empty()) {
        sql += " WHERE ";
        sql += clauses[0];
        for (size_t i = 1; i < clauses.size(); ++i) {
            sql += " AND ";
            sql += clauses[i];
        }
    }
    sql += " ORDER BY analysis_id";
    auto stmt = prepare(db_.get(), sql);
    int bind = 1;
    if (!assetVersionId.empty()) bindText(stmt.get(), bind++, assetVersionId);
    if (!kind.empty()) bindText(stmt.get(), bind++, kind);
    std::vector<AnalysisRecord> rows;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) rows.push_back(readAnalysisRow(stmt.get()));
    return rows;
}


std::string ProjectStore::projectName() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT name FROM project LIMIT 1");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        if (const auto* t = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0)))
            return t;
    }
    return projectId_;
}

int ProjectStore::frameRateNum() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT frame_rate_num FROM project LIMIT 1");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) return static_cast<int>(sqlite3_column_int64(stmt.get(), 0));
    return 24;
}

int ProjectStore::frameRateDen() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT frame_rate_den FROM project LIMIT 1");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) return static_cast<int>(sqlite3_column_int64(stmt.get(), 0));
    return 1;
}

int ProjectStore::pictureWidth() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT width FROM project LIMIT 1");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) return static_cast<int>(sqlite3_column_int64(stmt.get(), 0));
    return 1920;
}

int ProjectStore::pictureHeight() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT height FROM project LIMIT 1");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) return static_cast<int>(sqlite3_column_int64(stmt.get(), 0));
    return 1080;
}

int ProjectStore::audioChannels() const {
    std::lock_guard lock(*mutex_);
    auto stmt = prepare(db_.get(), "SELECT audio_channels FROM project LIMIT 1");
    if (sqlite3_step(stmt.get()) == SQLITE_ROW) return static_cast<int>(sqlite3_column_int64(stmt.get(), 0));
    return 2;
}

}  // namespace manduo::project
