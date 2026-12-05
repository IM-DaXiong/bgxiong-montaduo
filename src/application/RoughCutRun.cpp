#include "application/RoughCutRun.h"
#include "project/Sqlite.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <thread>
#include <random>
#include <stdexcept>

namespace montaduo::application {
namespace {

void waitBarrier(const char* envName) {
    const char* path = std::getenv(envName);
    if (!path || !*path) return;
    for (int i = 0; i < 2000; ++i) {
        if (std::ifstream(path).good()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

using project::bindInt64;
using project::bindText;
using project::check;
using project::columnText;
using project::prepare;
using project::Transaction;

std::string nowIso() {
    using clock = std::chrono::system_clock;
    const auto t = clock::to_time_t(clock::now());
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

std::string newId(const char* prefix) {
    static thread_local std::mt19937_64 rng{std::random_device{}()};
    std::uniform_int_distribution<uint64_t> dist;
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(dist(rng)));
    return std::string(prefix) + hex;
}

nlohmann::json err(const std::string& code, const std::string& message) {
    return {{"ok", false}, {"error", {{"code", code}, {"message", message}}}};
}

}  // namespace

void ensureRoughCutSchema(sqlite3* db) {
    static constexpr const char* sql = R"SQL(
CREATE TABLE IF NOT EXISTS roughcut_run (
  run_id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL,
  sequence_id TEXT NOT NULL,
  status TEXT NOT NULL,
  revision INTEGER NOT NULL,
  last_step_id TEXT,
  event_cursor INTEGER NOT NULL DEFAULT 0,
  skill_id TEXT NOT NULL,
  skill_version TEXT NOT NULL,
  skill_digest TEXT NOT NULL,
  host_task_id TEXT,
  error TEXT,
  created_at TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE UNIQUE INDEX IF NOT EXISTS roughcut_run_one_writable
  ON roughcut_run(sequence_id)
  WHERE status IN ('running','waiting','stopping');
CREATE TABLE IF NOT EXISTS roughcut_step (
  step_id TEXT PRIMARY KEY,
  run_id TEXT NOT NULL,
  kind TEXT NOT NULL,
  request_id TEXT,
  body TEXT NOT NULL,
  created_at TEXT NOT NULL,
  FOREIGN KEY(run_id) REFERENCES roughcut_run(run_id)
);
CREATE TABLE IF NOT EXISTS roughcut_event (
  run_id TEXT NOT NULL,
  event_seq INTEGER NOT NULL,
  step_id TEXT,
  phase TEXT NOT NULL,
  target TEXT,
  revision INTEGER,
  receipt_id TEXT,
  created_at TEXT NOT NULL,
  PRIMARY KEY(run_id, event_seq),
  FOREIGN KEY(run_id) REFERENCES roughcut_run(run_id)
);
CREATE TABLE IF NOT EXISTS roughcut_subscription (
  window_id TEXT PRIMARY KEY,
  project_id TEXT NOT NULL,
  sequence_id TEXT NOT NULL,
  run_id TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS roughcut_music_link (
  run_id TEXT PRIMARY KEY,
  request_key TEXT NOT NULL,
  host_task_id TEXT,
  state TEXT NOT NULL,
  updated_at TEXT NOT NULL
);
)SQL";
    check(sqlite3_exec(db, sql, nullptr, nullptr, nullptr), db, "roughcut schema");
}

RoughCutRun::RoughCutRun(project::ProjectStore& store) : store_(store) {
    ensureRoughCutSchema(store_.raw());
}

bool RoughCutRun::isTerminal(const std::string& status) {
    return status == "stopped" || status == "completed" || status == "failed";
}

nlohmann::json RoughCutRun::toJson(const RoughCutRunSnapshot& snap) {
    nlohmann::json j = {{"runId", snap.runId},
                        {"projectId", snap.projectId},
                        {"sequenceId", snap.sequenceId},
                        {"status", snap.status},
                        {"revision", snap.revision},
                        {"eventCursor", snap.eventCursor},
                        {"skill",
                         {{"skillId", snap.skill.skillId},
                          {"version", snap.skill.version},
                          {"digest", snap.skill.digest}}}};
    if (snap.lastStepId) j["lastStepId"] = *snap.lastStepId;
    else j["lastStepId"] = nullptr;
    if (snap.hostTaskId) j["hostTaskId"] = *snap.hostTaskId;
    else j["hostTaskId"] = nullptr;
    if (snap.error) j["error"] = *snap.error;
    else j["error"] = nullptr;
    return j;
}

nlohmann::json RoughCutRun::toJson(const RoughCutEvent& ev) {
    nlohmann::json j = {{"runId", ev.runId},
                        {"projectId", ev.projectId},
                        {"sequenceId", ev.sequenceId},
                        {"eventSeq", ev.eventSeq},
                        {"phase", ev.phase},
                        {"target", ev.target.is_null() ? nullptr : ev.target}};
    if (ev.stepId) j["stepId"] = *ev.stepId;
    else j["stepId"] = nullptr;
    if (ev.revision) j["revision"] = *ev.revision;
    else j["revision"] = nullptr;
    if (ev.receiptId) j["receiptId"] = *ev.receiptId;
    else j["receiptId"] = nullptr;
    return j;
}

RoughCutRunSnapshot RoughCutRun::readRow(sqlite3_stmt* stmt) const {
    RoughCutRunSnapshot snap;
    snap.runId = columnText(stmt, 0);
    snap.projectId = columnText(stmt, 1);
    snap.sequenceId = columnText(stmt, 2);
    snap.status = columnText(stmt, 3);
    snap.revision = sqlite3_column_int64(stmt, 4);
    if (sqlite3_column_type(stmt, 5) != SQLITE_NULL) snap.lastStepId = columnText(stmt, 5);
    snap.eventCursor = sqlite3_column_int64(stmt, 6);
    snap.skill.skillId = columnText(stmt, 7);
    snap.skill.version = columnText(stmt, 8);
    snap.skill.digest = columnText(stmt, 9);
    if (sqlite3_column_type(stmt, 10) != SQLITE_NULL) snap.hostTaskId = columnText(stmt, 10);
    if (sqlite3_column_type(stmt, 11) != SQLITE_NULL) snap.error = columnText(stmt, 11);
    return snap;
}

std::optional<RoughCutRunSnapshot> RoughCutRun::load(const std::string& runId) const {
    auto stmt = prepare(store_.raw(),
                        "SELECT run_id,project_id,sequence_id,status,revision,last_step_id,event_cursor,"
                        "skill_id,skill_version,skill_digest,host_task_id,error FROM roughcut_run WHERE run_id=?");
    bindText(stmt.get(), 1, runId);
    const auto rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::nullopt;
    check(rc, store_.raw(), "load run");
    return readRow(stmt.get());
}

std::optional<RoughCutRunSnapshot> RoughCutRun::activeForSequence(const std::string& sequenceId) const {
    auto stmt = prepare(store_.raw(),
                        "SELECT run_id,project_id,sequence_id,status,revision,last_step_id,event_cursor,"
                        "skill_id,skill_version,skill_digest,host_task_id,error FROM roughcut_run "
                        "WHERE sequence_id=? AND status IN ('running','waiting','stopping') LIMIT 1");
    bindText(stmt.get(), 1, sequenceId);
    const auto rc = sqlite3_step(stmt.get());
    if (rc == SQLITE_DONE) return std::nullopt;
    check(rc, store_.raw(), "active run");
    return readRow(stmt.get());
}

bool RoughCutRun::isWritable(const std::string& runId) const {
    auto snap = load(runId);
    return snap && (snap->status == "running" || snap->status == "waiting");
}

void RoughCutRun::requireWritable(const std::string& runId) const {
    if (!isWritable(runId)) throw std::runtime_error("roughcut_run_not_writable");
}

int64_t RoughCutRun::appendEvent(sqlite3* db, const RoughCutEvent& ev) {
    auto seq = prepare(db, "SELECT COALESCE(MAX(event_seq),0)+1 FROM roughcut_event WHERE run_id=?");
    bindText(seq.get(), 1, ev.runId);
    check(sqlite3_step(seq.get()), db, "next event");
    const auto eventSeq = sqlite3_column_int64(seq.get(), 0);
    auto ins = prepare(db,
                       "INSERT INTO roughcut_event(run_id,event_seq,step_id,phase,target,revision,receipt_id,created_at) "
                       "VALUES(?,?,?,?,?,?,?,?)");
    bindText(ins.get(), 1, ev.runId);
    bindInt64(ins.get(), 2, eventSeq);
    if (ev.stepId) bindText(ins.get(), 3, *ev.stepId);
    else sqlite3_bind_null(ins.get(), 3);
    bindText(ins.get(), 4, ev.phase);
    const auto target = ev.target.is_null() ? std::string{} : ev.target.dump();
    if (ev.target.is_null()) sqlite3_bind_null(ins.get(), 5);
    else bindText(ins.get(), 5, target);
    if (ev.revision) bindInt64(ins.get(), 6, *ev.revision);
    else sqlite3_bind_null(ins.get(), 6);
    if (ev.receiptId) bindText(ins.get(), 7, *ev.receiptId);
    else sqlite3_bind_null(ins.get(), 7);
    bindText(ins.get(), 8, nowIso());
    check(sqlite3_step(ins.get()), db, "insert event");
    auto upd = prepare(db, "UPDATE roughcut_run SET event_cursor=?, updated_at=? WHERE run_id=?");
    bindInt64(upd.get(), 1, eventSeq);
    bindText(upd.get(), 2, nowIso());
    bindText(upd.get(), 3, ev.runId);
    check(sqlite3_step(upd.get()), db, "update cursor");
    return eventSeq;
}

nlohmann::json RoughCutRun::start(const std::string& sequenceId, const RoughCutSkillRef& skill,
                                  const std::optional<std::string>& hostTaskId) {
    if (skill.skillId.empty() || skill.version.empty() || skill.digest.empty()) {
        return err("invalid_skill", "skillId/version/digest are required");
    }
    if (sequenceId.empty()) return err("invalid_sequence", "sequenceId is required");
    // Ensure sequence exists.
    try {
        store_.loadSequence(sequenceId);
    } catch (const std::exception& ex) {
        return err("unknown_sequence", ex.what());
    }
    if (auto existing = activeForSequence(sequenceId)) {
        return err("run_conflict", "sequence already has writable run " + existing->runId);
    }
    Transaction tx(store_.raw());
    ensureRoughCutSchema(store_.raw());
    RoughCutRunSnapshot snap;
    snap.runId = newId("run-");
    snap.projectId = store_.projectId();
    snap.sequenceId = sequenceId;
    snap.status = "running";
    snap.revision = store_.currentRevision();
    snap.eventCursor = 0;
    snap.skill = skill;
    snap.hostTaskId = hostTaskId;
    auto ins = prepare(store_.raw(),
                       "INSERT INTO roughcut_run(run_id,project_id,sequence_id,status,revision,last_step_id,event_cursor,"
                       "skill_id,skill_version,skill_digest,host_task_id,error,created_at,updated_at) "
                       "VALUES(?,?,?,?,?,NULL,0,?,?,?,?,NULL,?,?)");
    bindText(ins.get(), 1, snap.runId);
    bindText(ins.get(), 2, snap.projectId);
    bindText(ins.get(), 3, snap.sequenceId);
    bindText(ins.get(), 4, snap.status);
    bindInt64(ins.get(), 5, snap.revision);
    bindText(ins.get(), 6, skill.skillId);
    bindText(ins.get(), 7, skill.version);
    bindText(ins.get(), 8, skill.digest);
    if (hostTaskId) bindText(ins.get(), 9, *hostTaskId);
    else sqlite3_bind_null(ins.get(), 9);
    const auto now = nowIso();
    bindText(ins.get(), 10, now);
    bindText(ins.get(), 11, now);
    const auto rc = sqlite3_step(ins.get());
    if (rc == SQLITE_CONSTRAINT) {
        return err("run_conflict", "sequence already has a writable roughcut run");
    }
    check(rc, store_.raw(), "insert run");
    RoughCutEvent ev;
    ev.runId = snap.runId;
    ev.projectId = snap.projectId;
    ev.sequenceId = snap.sequenceId;
    ev.phase = "ready";
    ev.revision = snap.revision;
    snap.eventCursor = appendEvent(store_.raw(), ev);
    tx.commit();
    return {{"ok", true}, {"run", toJson(snap)}};
}

nlohmann::json RoughCutRun::status(const std::string& runId, int64_t afterEventSeq) const {
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    nlohmann::json events = nlohmann::json::array();
    auto stmt = prepare(store_.raw(),
                        "SELECT event_seq,step_id,phase,target,revision,receipt_id FROM roughcut_event "
                        "WHERE run_id=? AND event_seq>? ORDER BY event_seq");
    bindText(stmt.get(), 1, runId);
    bindInt64(stmt.get(), 2, afterEventSeq);
    while (true) {
        const auto rc = sqlite3_step(stmt.get());
        if (rc == SQLITE_DONE) break;
        check(rc, store_.raw(), "list events");
        RoughCutEvent ev;
        ev.runId = snap->runId;
        ev.projectId = snap->projectId;
        ev.sequenceId = snap->sequenceId;
        ev.eventSeq = sqlite3_column_int64(stmt.get(), 0);
        if (sqlite3_column_type(stmt.get(), 1) != SQLITE_NULL) ev.stepId = columnText(stmt.get(), 1);
        ev.phase = columnText(stmt.get(), 2);
        if (sqlite3_column_type(stmt.get(), 3) != SQLITE_NULL) {
            ev.target = nlohmann::json::parse(columnText(stmt.get(), 3));
        }
        if (sqlite3_column_type(stmt.get(), 4) != SQLITE_NULL) ev.revision = sqlite3_column_int64(stmt.get(), 4);
        if (sqlite3_column_type(stmt.get(), 5) != SQLITE_NULL) ev.receiptId = columnText(stmt.get(), 5);
        events.push_back(toJson(ev));
    }
    nlohmann::json lastObservation = nullptr;
    auto obs = prepare(store_.raw(),
                       "SELECT step_id,event_seq FROM roughcut_event WHERE run_id=? AND phase='observe' "
                       "ORDER BY event_seq DESC LIMIT 1");
    bindText(obs.get(), 1, runId);
    if (sqlite3_step(obs.get()) == SQLITE_ROW) {
        lastObservation = {{"stepId", columnText(obs.get(), 0)}, {"eventSeq", sqlite3_column_int64(obs.get(), 1)}};
    }
    nlohmann::json lastCommit = nullptr;
    auto committed = prepare(store_.raw(),
                             "SELECT step_id,revision,receipt_id FROM roughcut_event WHERE run_id=? AND phase='committed' "
                             "ORDER BY event_seq DESC LIMIT 1");
    bindText(committed.get(), 1, runId);
    if (sqlite3_step(committed.get()) == SQLITE_ROW) {
        lastCommit = {{"requestId", columnText(committed.get(), 0)},
                      {"revision", sqlite3_column_int64(committed.get(), 1)}};
        if (sqlite3_column_type(committed.get(), 2) != SQLITE_NULL) {
            const auto receiptId = columnText(committed.get(), 2);
            lastCommit["receiptId"] = receiptId;
            auto body = prepare(store_.raw(), "SELECT body FROM receipt WHERE receipt_id=?");
            bindText(body.get(), 1, receiptId);
            if (sqlite3_step(body.get()) == SQLITE_ROW) {
                const auto parsed = nlohmann::json::parse(columnText(body.get(), 0), nullptr, false);
                if (!parsed.is_discarded() && parsed.contains("undoToken")) lastCommit["undoToken"] = parsed["undoToken"];
            }
        }
    }
    const bool humanEdit = (snap->status == "running" || snap->status == "waiting") &&
                           store_.currentRevision() != snap->revision;
    const bool canContinue = (snap->status == "running" || snap->status == "waiting") && !humanEdit;
    nlohmann::json subscriptions = nlohmann::json::array();
    auto sub = prepare(store_.raw(),
                       "SELECT window_id,sequence_id,run_id,updated_at FROM roughcut_subscription WHERE project_id=?");
    bindText(sub.get(), 1, snap->projectId);
    while (sqlite3_step(sub.get()) == SQLITE_ROW) {
        subscriptions.push_back({{"windowId", columnText(sub.get(), 0)},
                                 {"sequenceId", columnText(sub.get(), 1)},
                                 {"runId", columnText(sub.get(), 2)},
                                 {"updatedAt", columnText(sub.get(), 3)}});
    }
    nlohmann::json live = nlohmann::json::array();
    const auto cutoff = std::chrono::system_clock::now() - std::chrono::seconds(30);
    const auto cutoffTime = std::chrono::system_clock::to_time_t(cutoff);
    std::tm cutoffTm{};
#if defined(_WIN32)
    gmtime_s(&cutoffTm, &cutoffTime);
#else
    gmtime_r(&cutoffTime, &cutoffTm);
#endif
    char cutoffBuf[32];
    std::strftime(cutoffBuf, sizeof(cutoffBuf), "%Y-%m-%dT%H:%M:%SZ", &cutoffTm);
    for (const auto& row : subscriptions) {
        if (row.value("updatedAt", "") >= std::string(cutoffBuf)) live.push_back(row);
    }
    const auto visibility = live.empty() ? "unknown" : "live";
    return {{"ok", true},
            {"run", toJson(*snap)},
            {"events", events},
            {"lastObservation", lastObservation},
            {"lastCommit", lastCommit},
            {"canContinue", canContinue},
            {"humanEditSuperseded", humanEdit},
            {"resume", snap->status == "stopped" ? nlohmann::json("start_new_run") : nlohmann::json(nullptr)},
            {"subscriptions", live},
            {"visibility", visibility},
            {"headlessOk", true},
            {"recovery", live.empty() ? nlohmann::json("Open the project window to follow this run. Stdio without a window stays available.")
                                      : nlohmann::json(nullptr)}};
}

nlohmann::json RoughCutRun::observe(const std::string& runId, const nlohmann::json& observation) {
    if (!load(runId)) return err("unknown_run", "run not found");
    Transaction tx(store_.raw());
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (isTerminal(snap->status)) return err("run_terminal", "run is " + snap->status);
    if (snap->status == "stopping") return err("run_stopping", "run is stopping");
    const auto stepId = newId("step-");
    auto ins = prepare(store_.raw(),
                       "INSERT INTO roughcut_step(step_id,run_id,kind,request_id,body,created_at) VALUES(?,?,?,?,?,?)");
    bindText(ins.get(), 1, stepId);
    bindText(ins.get(), 2, runId);
    bindText(ins.get(), 3, "observe");
    sqlite3_bind_null(ins.get(), 4);
    bindText(ins.get(), 5, observation.dump());
    bindText(ins.get(), 6, nowIso());
    check(sqlite3_step(ins.get()), store_.raw(), "insert step");
    auto upd = prepare(store_.raw(), "UPDATE roughcut_run SET last_step_id=?, updated_at=? WHERE run_id=?");
    bindText(upd.get(), 1, stepId);
    bindText(upd.get(), 2, nowIso());
    bindText(upd.get(), 3, runId);
    check(sqlite3_step(upd.get()), store_.raw(), "update step");
    RoughCutEvent ev;
    ev.runId = runId;
    ev.projectId = snap->projectId;
    ev.sequenceId = snap->sequenceId;
    ev.stepId = stepId;
    ev.phase = "observe";
    ev.target = observation;
    ev.revision = snap->revision;  // observation does not bump revision
    const auto seq = appendEvent(store_.raw(), ev);
    tx.commit();
    snap = load(runId);
    return {{"ok", true},
            {"stepId", stepId},
            {"eventSeq", seq},
            {"revision", snap->revision},
            {"run", toJson(*snap)}};
}

nlohmann::json RoughCutRun::stop(const std::string& runId) {
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (isTerminal(snap->status)) {
        // Idempotent: same terminal snapshot.
        return {{"ok", true}, {"run", toJson(*snap)}, {"idempotent", true}};
    }
    waitBarrier("MONTADUO_ROUGHCUT_STOP_BARRIER");
    Transaction tx(store_.raw());
    auto mark = prepare(store_.raw(), "UPDATE roughcut_run SET status='stopping', updated_at=? WHERE run_id=? AND status IN ('running','waiting')");
    bindText(mark.get(), 1, nowIso());
    bindText(mark.get(), 2, runId);
    check(sqlite3_step(mark.get()), store_.raw(), "mark stopping");
    RoughCutEvent stopping;
    stopping.runId = runId;
    stopping.projectId = snap->projectId;
    stopping.sequenceId = snap->sequenceId;
    stopping.phase = "stopping";
    stopping.revision = store_.currentRevision();
    appendEvent(store_.raw(), stopping);
    auto done = prepare(store_.raw(), "UPDATE roughcut_run SET status='stopped', revision=?, updated_at=? WHERE run_id=?");
    bindInt64(done.get(), 1, store_.currentRevision());
    bindText(done.get(), 2, nowIso());
    bindText(done.get(), 3, runId);
    check(sqlite3_step(done.get()), store_.raw(), "mark stopped");
    RoughCutEvent stopped = stopping;
    stopped.phase = "stopped";
    appendEvent(store_.raw(), stopped);
    tx.commit();
    snap = load(runId);
    return {{"ok", true}, {"run", toJson(*snap)}};
}

nlohmann::json RoughCutRun::finish(const std::string& runId, bool failed, const std::string& error) {
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (isTerminal(snap->status)) {
        return {{"ok", true}, {"run", toJson(*snap)}, {"idempotent", true}};
    }
    const auto status = failed ? "failed" : "completed";
    const auto phase = status;
    Transaction tx(store_.raw());
    auto upd = prepare(store_.raw(),
                       "UPDATE roughcut_run SET status=?, revision=?, error=?, updated_at=? WHERE run_id=? "
                       "AND status IN ('running','waiting','stopping')");
    bindText(upd.get(), 1, status);
    bindInt64(upd.get(), 2, store_.currentRevision());
    if (failed && !error.empty()) bindText(upd.get(), 3, error);
    else sqlite3_bind_null(upd.get(), 3);
    bindText(upd.get(), 4, nowIso());
    bindText(upd.get(), 5, runId);
    check(sqlite3_step(upd.get()), store_.raw(), "finish run");
    RoughCutEvent ev;
    ev.runId = runId;
    ev.projectId = snap->projectId;
    ev.sequenceId = snap->sequenceId;
    ev.phase = phase;
    ev.revision = store_.currentRevision();
    appendEvent(store_.raw(), ev);
    tx.commit();
    snap = load(runId);
    return {{"ok", true}, {"run", toJson(*snap)}};
}

void RoughCutRun::touchSubscription(const std::string& windowId, const std::string& runId) {
    auto snap = load(runId);
    if (!snap || windowId.empty()) return;
    auto stmt = prepare(store_.raw(),
                        "INSERT INTO roughcut_subscription(window_id,project_id,sequence_id,run_id,updated_at) "
                        "VALUES(?,?,?,?,?) ON CONFLICT(window_id) DO UPDATE SET "
                        "project_id=excluded.project_id, sequence_id=excluded.sequence_id, "
                        "run_id=excluded.run_id, updated_at=excluded.updated_at");
    bindText(stmt.get(), 1, windowId);
    bindText(stmt.get(), 2, snap->projectId);
    bindText(stmt.get(), 3, snap->sequenceId);
    bindText(stmt.get(), 4, snap->runId);
    bindText(stmt.get(), 5, nowIso());
    check(sqlite3_step(stmt.get()), store_.raw(), "touch subscription");
}

void RoughCutRun::clearSubscription(const std::string& windowId) {
    if (windowId.empty()) return;
    auto stmt = prepare(store_.raw(), "DELETE FROM roughcut_subscription WHERE window_id=?");
    bindText(stmt.get(), 1, windowId);
    check(sqlite3_step(stmt.get()), store_.raw(), "clear subscription");
}

nlohmann::json RoughCutRun::rememberMusicIntent(const std::string& runId, const std::string& requestKey,
                                                const std::optional<std::string>& hostTaskId) {
    auto snap = load(runId);
    if (!snap) return err("unknown_run", "run not found");
    if (requestKey.empty()) return err("invalid_request_key", "requestKey is required");
    auto existing = prepare(store_.raw(), "SELECT request_key, host_task_id, state FROM roughcut_music_link WHERE run_id=?");
    bindText(existing.get(), 1, runId);
    if (sqlite3_step(existing.get()) == SQLITE_ROW) {
        const auto key = columnText(existing.get(), 0);
        if (key != requestKey) return err("request_key_conflict", "this run already has a different music request key");
        if (hostTaskId && sqlite3_column_type(existing.get(), 1) == SQLITE_NULL) {
            auto upd = prepare(store_.raw(), "UPDATE roughcut_music_link SET host_task_id=?, updated_at=? WHERE run_id=?");
            bindText(upd.get(), 1, *hostTaskId);
            bindText(upd.get(), 2, nowIso());
            bindText(upd.get(), 3, runId);
            check(sqlite3_step(upd.get()), store_.raw(), "fill music host task");
        }
        return musicLink(runId);
    }
    auto ins = prepare(store_.raw(),
                       "INSERT INTO roughcut_music_link(run_id,request_key,host_task_id,state,updated_at) VALUES(?,?,?,?,?)");
    bindText(ins.get(), 1, runId);
    bindText(ins.get(), 2, requestKey);
    if (hostTaskId) bindText(ins.get(), 3, *hostTaskId);
    else sqlite3_bind_null(ins.get(), 3);
    bindText(ins.get(), 4, "intent");
    bindText(ins.get(), 5, nowIso());
    check(sqlite3_step(ins.get()), store_.raw(), "insert music link");
    return musicLink(runId);
}

nlohmann::json RoughCutRun::musicLink(const std::string& runId) const {
    auto stmt = prepare(store_.raw(), "SELECT request_key, host_task_id, state FROM roughcut_music_link WHERE run_id=?");
    bindText(stmt.get(), 1, runId);
    if (sqlite3_step(stmt.get()) != SQLITE_ROW) return {{"ok", true}, {"link", nullptr}};
    nlohmann::json link = {{"runId", runId}, {"requestKey", columnText(stmt.get(), 0)}, {"state", columnText(stmt.get(), 2)}};
    if (sqlite3_column_type(stmt.get(), 1) != SQLITE_NULL) link["hostTaskId"] = columnText(stmt.get(), 1);
    else link["hostTaskId"] = nullptr;
    return {{"ok", true}, {"link", link}};
}

}  // namespace montaduo::application
