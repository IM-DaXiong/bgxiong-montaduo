#include "application/Session.h"
#include "application/RoughCutRun.h"
#include "application/MusicAttach.h"
#include "application/ProgramUpdate.h"
#include "guide.h"
#include "contracts.h"
#include "project/JsonCodec.h"
#ifdef MONTADUO_HAS_MEDIA
#include "media/CutWriteback.h"
#endif
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using Json = nlohmann::json;
using montaduo::application::Session;
using montaduo::application::SessionRegistry;

constexpr auto serverId = "bgxiong-montaduo";
constexpr auto statusTool = "montaduo_connection_status";
constexpr auto guideUri = "montaduo://docs/connect";
constexpr auto editBatchUri = "montaduo://contracts/roughcut/v1/edit-batch.schema.json";
constexpr auto observationUri = "montaduo://contracts/roughcut/v1/observation.schema.json";
constexpr auto canvasUri = "montaduo://contracts/roughcut/v1/canvas-snapshot.schema.json";

struct ServerState {
    bool initialized{false};
    std::shared_ptr<Session> session;
};

Json failure(const Json& id, int code, const std::string& message) {
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}};
}

Json okCall(const Json& body) {
    return {{"content", Json::array({{{"type", "text"}, {"text", body.dump()}}})}};
}

Json toolDef(const char* name, const char* desc, const Json& schema, bool readOnly) {
    return {{"name", name}, {"description", desc}, {"inputSchema", schema}, {"annotations", {{"readOnlyHint", readOnly}}}};
}

Json emptyObjectSchema() {
    return {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};
}

const Json& parsedSchema(const char* text) {
    static Json edit = Json::parse(editBatchSchemaText);
    static Json observation = Json::parse(observationSchemaText);
    static Json canvas = Json::parse(canvasSnapshotSchemaText);
    if (text == editBatchSchemaText) return edit;
    if (text == observationSchemaText) return observation;
    return canvas;
}

Json withNext(Json error) {
    const auto code = error.value("code", "");
    if (!error.contains("nextAction")) {
        if (code == "revision_conflict")
            error["nextAction"] = "Re-read project status and retry with expectedRevision set to actual.";
        else if (code == "request_payload_conflict")
            error["nextAction"] = "Use a new requestId. Do not reuse this requestId with different content.";
        else if (code == "run_not_writable" || code == "unknown_run" || code == "run_terminal")
            error["nextAction"] = "Read montaduo_run_status. A stopped run continues only by starting a new run.";
        else if (code == "managed_write_refused")
            error["nextAction"] = "Commit through the bound runId, or stop the run before an unbound write.";
        else if (code == "partial_snapshot_cannot_refresh")
            error["nextAction"] = "Import the partial page with refreshCurrent false. Refresh only a complete snapshot.";
    }
    return error;
}

Json commitOut(const montaduo::CommitResult& result) {
    Json out = {{"ok", result.ok},
                {"revision", result.newRevision},
                {"receiptId", result.receiptId},
                {"undoToken", result.undoToken},
                {"newClipIds", result.newClipIds}};
    if (result.error) {
        Json error = {{"index", result.error->index}, {"code", result.error->code}, {"message", result.error->message}};
        if (result.error->expected) error["expected"] = *result.error->expected;
        if (result.error->actual) error["actual"] = *result.error->actual;
        out["error"] = withNext(std::move(error));
    }
    if (result.conflictCode) out["conflictCode"] = *result.conflictCode;
    return out;
}

std::shared_ptr<Session>& requireSession(ServerState& state) {
    if (!state.session) throw std::runtime_error("open or create a project first");
    return state.session;
}

std::filesystem::path executableDirectory() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH];
    const auto n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::filesystem::path(buffer).parent_path();
#endif
    return std::filesystem::current_path();
}

Json managedBlock(Session& session, const std::string& runId, const std::string& sequenceId, bool allowMatchingCommit) {
    if (!session.boundRunId()) return nullptr;
    const bool sameRun = runId == *session.boundRunId();
    const bool sameSequence = !session.boundSequenceId() || sequenceId.empty() || sequenceId == *session.boundSequenceId();
    if (allowMatchingCommit && sameRun && sameSequence) return nullptr;
    return okCall(withNext({{"ok", false},
                            {"code", "managed_write_refused"},
                            {"message", "this session is bound to rough-cut run " + *session.boundRunId()}}));
}

void bindIfRequested(Session& session, const Json& arguments) {
    if (!arguments.contains("runId") || !arguments["runId"].is_string()) return;
    montaduo::application::RoughCutRun runs(session.store());
    auto snap = runs.load(arguments["runId"].get<std::string>());
    if (!snap || snap->projectId != session.projectId()) return;
    session.bindRun(snap->sequenceId, snap->runId);
}

Json handle(const Json& request, ServerState& state) {
    if (!request.is_object() || !request.contains("method") || !request["method"].is_string() ||
        request.value("jsonrpc", "") != "2.0")
        return failure(nullptr, -32600, "Invalid Request");
    if (!request.contains("id")) return nullptr;
    const auto& id = request["id"];
    const auto method = request["method"].get<std::string>();
    const auto params = request.value("params", Json::object());
    if (!params.is_object()) return failure(id, -32602, "Expected object params");
    Json result;
    if (method == "initialize") {
        const auto version = params.value("protocolVersion", "");
        result = {{"protocolVersion", version == "2025-06-18" ? version : "2025-11-25"},
                  {"capabilities", {{"resources", Json::object()}, {"tools", Json::object()}}},
                  {"serverInfo", {{"name", serverId}, {"version", "0.2.0"}}}};
        state.initialized = true;
    } else if (method == "ping") {
        result = Json::object();
    } else if (!state.initialized) {
        return failure(id, -32002, "Initialize first");
    } else if (method == "tools/list") {
        const auto& editSchema = parsedSchema(editBatchSchemaText);
        const auto& observationSchema = parsedSchema(observationSchemaText);
        const auto& canvasSchema = parsedSchema(canvasSnapshotSchemaText);
        Json tools = Json::array();
        auto add = [&](const char* n, const char* d, const Json& schema, bool ro) { tools.push_back(toolDef(n, d, schema, ro)); };
        add(statusTool, "Read the bgxiong-montaduo service identity and available connection scope.", emptyObjectSchema(), true);
        add("montaduo_create_project", "Create a project and attach this MCP session to it.",
            {{"type", "object"},
             {"properties", {{"path", {{"type", "string"}}}, {"projectId", {{"type", "string"}}}, {"name", {{"type", "string"}}}}},
             {"required", Json::array({"path", "projectId"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_open_project", "Open an existing project. Pass runId to bind an existing rough-cut run.",
            {{"type", "object"},
             {"properties", {{"path", {{"type", "string"}}}, {"runId", {{"type", "string"}}}}},
             {"required", Json::array({"path"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_project_status", "Read the open project's path, revision and sequences.", emptyObjectSchema(), true);
        add("montaduo_preview_edit", "Preview an edit batch without writing. Check advertised operations first. Frame ranges are half-open. setCaptions replaces all cues.",
            {{"type", "object"},
             {"properties", {{"batch", editSchema}}},
             {"required", Json::array({"batch"})},
             {"additionalProperties", true}},
            true);
        add("montaduo_commit_edit", "Commit an edit batch through the same ProjectStore as the CLI.",
            {{"type", "object"},
             {"properties", {{"batch", editSchema}, {"runId", {{"type", "string"}}}}},
             {"required", Json::array({"batch"})},
             {"additionalProperties", true}},
            false);
        add("montaduo_undo", "Undo the last committed edit in this process.",
            {{"type", "object"},
             {"properties", {{"undoToken", {{"type", "string"}}}, {"requestId", {{"type", "string"}}}}},
             {"required", Json::array({"undoToken", "requestId"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_redo", "Redo the last undone edit in this process.",
            {{"type", "object"},
             {"properties", {{"undoToken", {{"type", "string"}}}, {"requestId", {{"type", "string"}}}}},
             {"required", Json::array({"undoToken", "requestId"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_dump_sequence", "Dump a sequence as JSON.",
            {{"type", "object"}, {"properties", {{"sequenceId", {{"type", "string"}}}}}, {"additionalProperties", false}}, true);
        add("montaduo_search", "Search the project media index.",
            {{"type", "object"},
             {"properties", {{"text", {{"type", "string"}}}, {"scope", {{"type", "string"}}}, {"limit", {{"type", "integer"}}}}},
             {"required", Json::array({"text"})},
             {"additionalProperties", false}},
            true);
        add("montaduo_import_asset", "Register a media asset in the open project.",
            {{"type", "object"},
             {"properties",
              {{"assetVersionId", {{"type", "string"}}},
               {"alias", {{"type", "string"}}},
               {"mediaPath", {{"type", "string"}}},
               {"keywords", {{"type", "string"}}}}},
             {"required", Json::array({"assetVersionId", "alias", "mediaPath"})},
             {"additionalProperties", true}},
            false);
        add("montaduo_import_canvas", "Import a canvas snapshot. Partial pages cannot refresh the current set.",
            {{"type", "object"},
             {"properties", {{"snapshot", canvasSchema}, {"refreshCurrent", {{"type", "boolean"}}}}},
             {"required", Json::array({"snapshot"})},
             {"additionalProperties", true}},
            false);
        add("montaduo_save_as", "Copy the consistent project to a new directory without writing in place.",
            {{"type", "object"},
             {"properties", {{"path", {{"type", "string"}}}}},
             {"required", Json::array({"path"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_capabilities", "List compile-time and runtime capability separately.", emptyObjectSchema(), true);
#ifdef MONTADUO_HAS_MEDIA
        add("montaduo_detect_cuts", "Detect hard cuts on an imported asset and persist candidates. Does not write the timeline.",
            {{"type", "object"},
             {"properties", {{"assetVersionId", {{"type", "string"}}}, {"threshold", {{"type", "number"}}}}},
             {"required", Json::array({"assetVersionId"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_apply_cuts", "Preview or commit persisted cut candidates as splitClip operations.",
            {{"type", "object"},
             {"properties",
              {{"analysisId", {{"type", "string"}}},
               {"mode", {{"type", "string"}}},
               {"sequenceId", {{"type", "string"}}},
               {"requestId", {{"type", "string"}}},
               {"candidateIds", {{"type", "array"}, {"items", {{"type", "string"}}}}}}},
             {"required", Json::array({"analysisId", "mode"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_list_analysis", "List persisted analysis rows, optionally filtered by asset and kind.",
            {{"type", "object"},
             {"properties", {{"assetVersionId", {{"type", "string"}}}, {"kind", {{"type", "string"}}}}},
             {"additionalProperties", false}},
            true);
#endif
        add("montaduo_run_start", "Start a rough-cut run and bind this session to it.",
            {{"type", "object"},
             {"properties",
              {{"sequenceId", {{"type", "string"}}},
               {"skillId", {{"type", "string"}}},
               {"skillVersion", {{"type", "string"}}},
               {"skillDigest", {{"type", "string"}}},
               {"hostTaskId", {{"type", "string"}}}}},
             {"required", Json::array({"sequenceId", "skillId", "skillVersion", "skillDigest"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_run_status", "Read run status. Pass bind true to attach this session to an existing run.",
            {{"type", "object"},
             {"properties",
              {{"runId", {{"type", "string"}}}, {"afterEventSeq", {{"type", "integer"}}}, {"bind", {{"type", "boolean"}}}}},
             {"required", Json::array({"runId"})},
             {"additionalProperties", false}},
            true);
        add("montaduo_run_observe", "Record a non-writing observation. Does not increase the edit revision.",
            {{"type", "object"},
             {"properties", {{"runId", {{"type", "string"}}}, {"observation", observationSchema}}},
             {"required", Json::array({"runId", "observation"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_run_stop", "Stop a rough-cut run and keep committed edits.",
            {{"type", "object"},
             {"properties", {{"runId", {{"type", "string"}}}}},
             {"required", Json::array({"runId"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_run_finish", "Finish a rough-cut run as completed or failed.",
            {{"type", "object"},
             {"properties", {{"runId", {{"type", "string"}}}, {"failed", {{"type", "boolean"}}}, {"error", {{"type", "string"}}}}},
             {"required", Json::array({"runId"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_attach_music",
            "Place an already resolved audio file on the run's music track. Returns attached true only after the commit is stored.",
            {{"type", "object"},
             {"properties",
              {{"runId", {{"type", "string"}}},
               {"sequenceId", {{"type", "string"}}},
               {"requestId", {{"type", "string"}}},
               {"expectedRevision", {{"type", "integer"}}},
               {"mediaPath", {{"type", "string"}}},
               {"assetVersionId", {{"type", "string"}}},
               {"hostTaskId", {{"type", "string"}}},
               {"durationSec", {{"type", "number"}}},
               {"durationFrames", {{"type", "integer"}}},
               {"replaceClipId", {{"type", "string"}}},
               {"gainDb", {{"type", "number"}}},
               {"paid", {{"type", "boolean"}}},
               {"budgetCents", {{"type", "integer"}}},
               {"quoteCents", {{"type", "integer"}}}}},
             {"required", Json::array({"runId", "sequenceId", "requestId", "expectedRevision", "mediaPath"})},
             {"additionalProperties", false}},
            false);
        add("montaduo_update_status", "Read program and rule-pack update status. This tool does not install or switch anything.",
            {{"type", "object"},
             {"properties",
              {{"programManifest", {{"type", "string"}}},
               {"ruleActive", {{"type", "string"}}},
               {"currentVersion", {{"type", "string"}}},
               {"batch", {{"type", "string"}}},
               {"platform", {{"type", "string"}}}}},
             {"additionalProperties", false}},
            true);
        result = {{"tools", tools}};
    } else if (method == "tools/call") {
        const auto name = params.value("name", "");
        const auto arguments = params.value("arguments", Json::object());
        if (!arguments.is_object()) return failure(id, -32602, "Unknown tool or unsupported arguments");
        try {
            if (name == statusTool) {
                if (!arguments.empty()) return failure(id, -32602, "Unknown tool or unsupported arguments");
                Json status = {{"serverId", serverId}, {"transport", "stdio"}, {"scope", "connection-discovery"},
                               {"projectTools", true}, {"guideUri", guideUri}};
                if (state.session) {
                    status["projectId"] = state.session->projectId();
                    status["path"] = state.session->root().string();
                    status["revision"] = state.session->store().currentRevision();
                    if (state.session->boundRunId()) status["runId"] = *state.session->boundRunId();
                }
                result = okCall(status);
            } else if (name == "montaduo_create_project") {
                state.session = SessionRegistry::instance().create(
                    arguments.at("path").get<std::string>(), arguments.at("projectId").get<std::string>(),
                    arguments.value("name", "Untitled"), montaduo::Rational{24, 1});
                state.session->clearRunBinding();
                result = okCall({{"ok", true},
                                 {"projectId", state.session->projectId()},
                                 {"path", state.session->root().string()},
                                 {"revision", state.session->store().currentRevision()},
                                 {"sequences", state.session->store().sequenceIds()}});
            } else if (name == "montaduo_open_project") {
                state.session = SessionRegistry::instance().openExisting(arguments.at("path").get<std::string>());
                state.session->clearRunBinding();
                bindIfRequested(*state.session, arguments);
                result = okCall({{"ok", true},
                                 {"projectId", state.session->projectId()},
                                 {"path", state.session->root().string()},
                                 {"revision", state.session->store().currentRevision()},
                                 {"runId", state.session->boundRunId() ? Json(*state.session->boundRunId()) : Json(nullptr)}});
            } else if (name == "montaduo_project_status") {
                auto& session = requireSession(state);
                result = okCall({{"ok", true},
                                 {"projectId", session->projectId()},
                                 {"path", session->root().string()},
                                 {"revision", session->store().currentRevision()},
                                 {"sequences", session->store().sequenceIds()},
                                 {"runId", session->boundRunId() ? Json(*session->boundRunId()) : Json(nullptr)}});
            } else if (name == "montaduo_preview_edit") {
                auto& store = requireSession(state)->store();
                const auto preview = store.preview(montaduo::batchFromJson(arguments.at("batch")));
                Json out = {{"ok", preview.ok}, {"revision", preview.unchangedRevision}};
                if (preview.error) {
                    Json error = {{"code", preview.error->code}, {"message", preview.error->message}};
                    if (preview.error->expected) error["expected"] = *preview.error->expected;
                    if (preview.error->actual) error["actual"] = *preview.error->actual;
                    out["error"] = withNext(std::move(error));
                }
                result = okCall(out);
            } else if (name == "montaduo_commit_edit") {
                auto& session = requireSession(state);
                auto batchJson = arguments.at("batch");
                if (arguments.contains("runId")) batchJson["runId"] = arguments.at("runId");
                const auto runId = batchJson.value("runId", "");
                const auto sequenceId = batchJson.value("sequenceId", "");
                if (Json blocked = managedBlock(*session, runId, sequenceId, true); blocked.is_object()) {
                    result = blocked;
                } else {
                    result = okCall(commitOut(session->store().commit(montaduo::batchFromJson(batchJson))));
                }
            } else if (name == "montaduo_run_start") {
                auto& session = requireSession(state);
                montaduo::application::RoughCutRun run(session->store());
                montaduo::application::RoughCutSkillRef skill;
                skill.skillId = arguments.at("skillId").get<std::string>();
                skill.version = arguments.at("skillVersion").get<std::string>();
                skill.digest = arguments.at("skillDigest").get<std::string>();
                std::optional<std::string> host;
                if (arguments.contains("hostTaskId")) host = arguments.at("hostTaskId").get<std::string>();
                auto started = run.start(arguments.at("sequenceId").get<std::string>(), skill, host);
                if (started.value("ok", false) && started.contains("run"))
                    session->bindRun(started["run"].value("sequenceId", ""), started["run"].value("runId", ""));
                result = okCall(started);
            } else if (name == "montaduo_run_status") {
                auto& session = requireSession(state);
                montaduo::application::RoughCutRun run(session->store());
                auto status = run.status(arguments.at("runId").get<std::string>(), arguments.value("afterEventSeq", 0));
                if (arguments.value("bind", false) && status.value("ok", false)) {
                    const auto& snap = status.at("run");
                    if (snap.value("projectId", "") == session->projectId())
                        session->bindRun(snap.value("sequenceId", ""), snap.value("runId", ""));
                }
                result = okCall(status);
            } else if (name == "montaduo_run_observe") {
                auto& store = requireSession(state)->store();
                const auto before = store.currentRevision();
                montaduo::application::RoughCutRun run(store);
                auto observed = run.observe(arguments.at("runId").get<std::string>(), arguments.at("observation"));
                observed["revisionUnchanged"] = store.currentRevision() == before;
                result = okCall(observed);
            } else if (name == "montaduo_run_stop") {
                auto& store = requireSession(state)->store();
                montaduo::application::RoughCutRun run(store);
                result = okCall(run.stop(arguments.at("runId").get<std::string>()));
            } else if (name == "montaduo_run_finish") {
                auto& store = requireSession(state)->store();
                montaduo::application::RoughCutRun run(store);
                result = okCall(run.finish(arguments.at("runId").get<std::string>(), arguments.value("failed", false),
                                           arguments.value("error", "")));
            } else if (name == "montaduo_undo" || name == "montaduo_redo") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const auto token = arguments.at("undoToken").get<std::string>();
                    const auto requestId = arguments.at("requestId").get<std::string>();
                    result = okCall(commitOut((name == "montaduo_undo") ? session->store().undo(token, requestId)
                                                                       : session->store().redo(token, requestId)));
                }
            } else if (name == "montaduo_dump_sequence") {
                auto& store = requireSession(state)->store();
                result = okCall({{"ok", true}, {"sequence", montaduo::toJson(store.loadSequence(arguments.value("sequenceId", "seq-1")))}});
            } else if (name == "montaduo_search") {
                auto& store = requireSession(state)->store();
                montaduo::project::SearchQuery q;
                q.text = arguments.at("text").get<std::string>();
                if (arguments.contains("scope")) q.scope = arguments["scope"].get<std::string>();
                if (arguments.contains("limit")) q.limit = arguments["limit"].get<int>();
                Json hits = Json::array();
                for (const auto& hit : store.search(q))
                    hits.push_back({{"assetVersionId", hit.assetVersionId}, {"alias", hit.alias}, {"fields", hit.fields}});
                result = okCall({{"ok", true}, {"hits", hits}});
            } else if (name == "montaduo_import_asset") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    montaduo::project::AssetVersionRecord rec;
                    rec.assetVersionId = arguments.at("assetVersionId").get<std::string>();
                    rec.alias = arguments.at("alias").get<std::string>();
                    rec.originalPath = std::filesystem::absolute(arguments.at("mediaPath").get<std::string>()).string();
                    rec.mediaObjectId = "media-" + rec.assetVersionId;
                    if (arguments.contains("keywords")) rec.keywords = arguments["keywords"].get<std::string>();
                    session->store().upsertAsset(rec);
                    result = okCall({{"ok", true}, {"assetVersionId", rec.assetVersionId}});
                }
            } else if (name == "montaduo_import_canvas") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const auto snapshot = arguments.at("snapshot");
                    const bool refresh = arguments.value("refreshCurrent", false);
                    const bool partial = snapshot.value("partial", false) ||
                                         (snapshot.contains("nextPageToken") && snapshot["nextPageToken"].is_string() &&
                                          !snapshot["nextPageToken"].get<std::string>().empty()) ||
                                         (snapshot.contains("page") && snapshot["page"].is_number_integer() && snapshot["page"].get<int>() > 0);
                    if (refresh && partial) {
                        result = okCall(withNext({{"ok", false},
                                                  {"code", "partial_snapshot_cannot_refresh"},
                                                  {"message", "a partial story page cannot refresh the whole current set"}}));
                    } else {
                        result = okCall(session->store().importCanvasReport(snapshot, refresh));
                    }
                }
            } else if (name == "montaduo_save_as") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const auto dest = arguments.at("path").get<std::string>();
                    const auto original = session->store().root().string();
                    const auto rev = session->store().currentRevision();
                    session->store().saveAs(dest);
                    result = okCall({{"ok", true},
                                     {"originalPath", original},
                                     {"originalRevision", rev},
                                     {"destination", std::filesystem::absolute(dest).string()}});
                }
            } else if (name == "montaduo_capabilities") {
#ifdef MONTADUO_HAS_MEDIA
                const bool compiledMedia = true;
#else
                const bool compiledMedia = false;
#endif
                result = okCall({{"ok", true},
                                 {"serverId", serverId},
                                 {"sameStoreAsCli", true},
                                 {"compile", {{"media", compiledMedia}}},
                                 {"runtime", {{"media", compiledMedia ? "unknown" : "absent"}}},
                                 {"mediaEngine", compiledMedia ? "mlt-ffmpeg" : "absent"},
                                 {"editCommands", Json::array({"split", "ripple_delete", "overwrite", "insert", "move", "trim", "slip", "slide", "disable", "lock_track"})},
                                 {"observations", Json::array({"dump_sequence", "search", "status", "detect_cuts", "list_analysis", "run_status", "update_status"})},
                                 {"roughCut", Json::array({"run_start", "run_status", "run_observe", "run_stop", "run_finish", "attach_music"})},
                                 {"cutWriteback", compiledMedia ? Json::array({"detect_cuts", "apply_cuts_preview", "apply_cuts_commit"})
                                                                : Json::array()}});
#ifdef MONTADUO_HAS_MEDIA
            } else if (name == "montaduo_detect_cuts") {
                auto& session = requireSession(state);
                if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                    result = blocked;
                } else {
                    const double threshold = arguments.value("threshold", 0.35);
                    result = okCall(montaduo::media::detectCutsForAsset(session->store(), arguments.at("assetVersionId").get<std::string>(), threshold));
                }
            } else if (name == "montaduo_apply_cuts") {
                auto& session = requireSession(state);
                const auto mode = arguments.at("mode").get<std::string>();
                if (mode != "preview") {
                    if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                        result = blocked;
                    } else {
                        std::vector<std::string> ids;
                        if (arguments.contains("candidateIds") && arguments["candidateIds"].is_array()) {
                            for (const auto& item : arguments["candidateIds"]) ids.push_back(item.get<std::string>());
                        }
                        result = okCall(montaduo::media::applyPersistedCuts(session->store(), arguments.at("analysisId").get<std::string>(), mode,
                                                                            arguments.value("sequenceId", "seq-1"), arguments.value("requestId", ""), ids));
                    }
                } else {
                    std::vector<std::string> ids;
                    if (arguments.contains("candidateIds") && arguments["candidateIds"].is_array()) {
                        for (const auto& item : arguments["candidateIds"]) ids.push_back(item.get<std::string>());
                    }
                    result = okCall(montaduo::media::applyPersistedCuts(session->store(), arguments.at("analysisId").get<std::string>(), mode,
                                                                        arguments.value("sequenceId", "seq-1"), arguments.value("requestId", ""), ids));
                }
            } else if (name == "montaduo_list_analysis") {
                auto& store = requireSession(state)->store();
                Json arr = Json::array();
                for (const auto& row : store.listAnalysis(arguments.value("assetVersionId", ""), arguments.value("kind", "")))
                    arr.push_back(montaduo::media::analysisToJson(row));
                result = okCall({{"ok", true}, {"rows", arr}});
#endif
            } else if (name == "montaduo_attach_music") {
                auto& session = requireSession(state);
                const auto runId = arguments.value("runId", "");
                const auto sequenceId = arguments.value("sequenceId", "");
                if (session->boundRunId() && (runId != *session->boundRunId() ||
                                               (session->boundSequenceId() && sequenceId != *session->boundSequenceId()))) {
                    result = okCall(withNext({{"ok", false},
                                              {"attached", false},
                                              {"code", "managed_write_refused"},
                                              {"message", "music attach does not match the bound run"}}));
                } else {
                    auto attached = montaduo::application::attachMusic(session->store(), arguments);
                    if (arguments.contains("hostTaskId") && arguments["hostTaskId"].is_string()) {
                        montaduo::application::RoughCutRun runs(session->store());
                        runs.rememberMusicIntent(runId, arguments.value("requestId", ""), arguments["hostTaskId"].get<std::string>());
                    }
                    result = okCall(attached);
                }
            } else if (name == "montaduo_update_status") {
                auto query = arguments;
                if (!query.contains("currentVersion") || query.value("currentVersion", "").empty()) {
                    const auto receiptPath = executableDirectory() / "montaduo.build.json";
                    if (std::filesystem::exists(receiptPath)) {
                        std::ifstream in(receiptPath);
                        Json receipt = Json::parse(in, nullptr, false);
                        if (!receipt.is_discarded()) {
                            if (!query.contains("batch")) query["batch"] = receipt.value("sourceCommit", "");
                            query["buildReceipt"] = receiptPath.string();
                        }
                    }
                }
                auto status = montaduo::application::ProgramUpdate::queryStatus(query);
                result = okCall(status);
            } else {
                return failure(id, -32602, "Unknown tool or unsupported arguments");
            }
        } catch (const std::exception& ex) {
            const std::string message = ex.what();
            std::string code = "exception";
            if (message == "partial_snapshot_cannot_refresh") code = message;
            result = okCall(withNext({{"ok", false}, {"code", code}, {"message", message}}));
        }
    } else if (method == "resources/list") {
        result = {{"resources",
                   Json::array({{{"uri", guideUri}, {"name", "bgxiong-montaduo MCP connect guide"}, {"mimeType", "text/markdown"}},
                                {{"uri", editBatchUri}, {"name", "edit-batch.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", observationUri}, {"name", "observation.schema.json"}, {"mimeType", "application/schema+json"}},
                                {{"uri", canvasUri}, {"name", "canvas-snapshot.schema.json"}, {"mimeType", "application/schema+json"}}})}};
    } else if (method == "resources/read") {
        const auto uri = params.value("uri", "");
        if (uri == guideUri) {
            result = {{"contents", Json::array({{{"uri", guideUri}, {"mimeType", "text/markdown"}, {"text", connectionGuide}}})}};
        } else if (uri == editBatchUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", editBatchSchemaText}}})}};
        } else if (uri == observationUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", observationSchemaText}}})}};
        } else if (uri == canvasUri) {
            result = {{"contents", Json::array({{{"uri", uri}, {"mimeType", "application/schema+json"}, {"text", canvasSnapshotSchemaText}}})}};
        } else {
            return failure(id, -32002, "Resource not found");
        }
    } else if (method == "resources/templates/list") {
        result = {{"resourceTemplates", Json::array()}};
    } else {
        return failure(id, -32601, "Method not found");
    }
    return {{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
}

int main() {
    std::ios::sync_with_stdio(false);
    std::string line;
    ServerState state;
    while (std::getline(std::cin, line)) {
        auto request = Json::parse(line, nullptr, false);
        Json response;
        try {
            response = request.is_discarded() ? failure(nullptr, -32700, "Parse error") : handle(request, state);
        } catch (const Json::exception&) {
            response = failure(request.is_object() ? request.value("id", Json(nullptr)) : Json(nullptr), -32602, "Invalid parameters");
        }
        if (!response.is_null()) std::cout << response.dump() << '\n' << std::flush;
    }
}
