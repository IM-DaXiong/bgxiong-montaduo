#include "RoughCutRules.h"
#include <sqlite3.h>
#include <fstream>
#include <sstream>
#include <stdexcept>

namespace montaduo::application {
namespace {

std::string slurp(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void checkSqlite(int rc, sqlite3* db, const char* what) {
    if (rc == SQLITE_OK || rc == SQLITE_DONE || rc == SQLITE_ROW) return;
    throw std::runtime_error(std::string(what) + ": " + (db ? sqlite3_errmsg(db) : "sqlite"));
}

}  // namespace

RoughCutRules::RoughCutRules(nlohmann::json defaults) : defaults_(std::move(defaults)) {}

RoughCutRules RoughCutRules::loadFromSkillDir(const std::filesystem::path& skillDir) {
    const auto defaultsPath = skillDir / "resources" / "defaults.json";
    auto defaults = nlohmann::json::parse(slurp(defaultsPath));
    RoughCutRules rules(std::move(defaults));
    std::string sqlRel = "resources/select-candidates.sql";
    if (rules.defaults_.contains("sql") && rules.defaults_["sql"].contains("file")) {
        sqlRel = rules.defaults_["sql"].value("file", sqlRel);
    }
    rules.sqlText_ = slurp(skillDir / sqlRel);
    return rules;
}

nlohmann::json RoughCutRules::rankCandidates(const std::vector<RoughCutCandidate>& candidates) const {
    if (sqlText_.empty()) throw std::runtime_error("sql text empty");
    sqlite3* db = nullptr;
    checkSqlite(sqlite3_open(":memory:", &db), db, "open");
    struct Closer {
        sqlite3* db;
        ~Closer() { if (db) sqlite3_close(db); }
    } closer{db};

    const char* ddl =
        "CREATE TABLE candidates("
        "candidate_id TEXT PRIMARY KEY,"
        "asset_version_id TEXT NOT NULL,"
        "source_node_id TEXT NOT NULL,"
        "duration_sec REAL NOT NULL,"
        "is_current INTEGER NOT NULL,"
        "available INTEGER NOT NULL,"
        "description TEXT,"
        "tags_json TEXT);";
    char* err = nullptr;
    checkSqlite(sqlite3_exec(db, ddl, nullptr, nullptr, &err), db, "ddl");

    sqlite3_stmt* ins = nullptr;
    checkSqlite(sqlite3_prepare_v2(db,
        "INSERT INTO candidates(candidate_id,asset_version_id,source_node_id,duration_sec,is_current,available,description,tags_json)"
        " VALUES(?,?,?,?,?,?,?,?)", -1, &ins, nullptr), db, "prepare insert");
    for (const auto& c : candidates) {
        sqlite3_reset(ins);
        sqlite3_clear_bindings(ins);
        sqlite3_bind_text(ins, 1, c.candidateId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, c.assetVersionId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, c.sourceNodeId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(ins, 4, c.durationSec);
        sqlite3_bind_int(ins, 5, c.isCurrent ? 1 : 0);
        sqlite3_bind_int(ins, 6, c.available ? 1 : 0);
        sqlite3_bind_text(ins, 7, c.description.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 8, c.tagsJson.c_str(), -1, SQLITE_TRANSIENT);
        checkSqlite(sqlite3_step(ins), db, "insert");
    }
    sqlite3_finalize(ins);

    const double target = defaults_.value("targetDurationSec", 30.0);
    const int limit = defaults_.value("sql", nlohmann::json::object()).value("maxRows", 64);
    sqlite3_stmt* stmt = nullptr;
    checkSqlite(sqlite3_prepare_v2(db, sqlText_.c_str(), -1, &stmt, nullptr), db, "prepare sql");
    const int n = sqlite3_bind_parameter_count(stmt);
    for (int i = 1; i <= n; ++i) {
        const char* name = sqlite3_bind_parameter_name(stmt, i);
        std::string key = name ? name : "";
        if (key == ":target_duration_sec") sqlite3_bind_double(stmt, i, target);
        else if (key == ":tolerance_sec") sqlite3_bind_double(stmt, i, defaults_.value("durationToleranceSec", 3.0));
        else if (key == ":limit") sqlite3_bind_int(stmt, i, limit);
        else sqlite3_bind_null(stmt, i);
    }

    nlohmann::json rows = nlohmann::json::array();
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        rows.push_back({
            {"candidateId", reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0))},
            {"assetVersionId", reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1))},
            {"sourceNodeId", reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2))},
            {"durationSec", sqlite3_column_double(stmt, 3)},
            {"rank", sqlite3_column_int64(stmt, 4)},
        });
    }
    sqlite3_finalize(stmt);
    return {{"ok", true},
            {"skillId", defaults_.value("skillId", "")},
            {"targetDurationSec", target},
            {"rows", rows}};
}

}  // namespace montaduo::application
