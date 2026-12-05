#include "application/Session.h"

#include "application/RoughCutRun.h"

#include "guide.h"

#include "project/JsonCodec.h"

#ifdef MONTADUO_HAS_MEDIA

#include "media/CutWriteback.h"

#endif

#include <nlohmann/json.hpp>

#include <iostream>

#include <memory>

#include <string>

#include <optional>



using Json = nlohmann::json;

using montaduo::application::Session;

using montaduo::application::SessionRegistry;

constexpr auto serverId = "bgxiong-montaduo";

constexpr auto statusTool = "montaduo_connection_status";

constexpr auto guideUri = "montaduo://docs/connect";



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

    return {{"name", name},

            {"description", desc},

            {"inputSchema", schema},

            {"annotations", {{"readOnlyHint", readOnly}}}};

}



Json emptyObjectSchema() {

    return {{"type", "object"}, {"properties", Json::object()}, {"additionalProperties", false}};

}



std::shared_ptr<Session>& requireSession(ServerState& state) {

    if (!state.session) throw std::runtime_error("open or create a project first");

    return state.session;

}



Json commitOut(const montaduo::CommitResult& result) {

    Json out = {{"ok", result.ok},

                {"revision", result.newRevision},

                {"receiptId", result.receiptId},

                {"undoToken", result.undoToken},

                {"newClipIds", result.newClipIds}};

    if (result.error)

        out["error"] = {{"index", result.error->index}, {"code", result.error->code}, {"message", result.error->message}};

    if (result.conflictCode) out["conflictCode"] = *result.conflictCode;

    return out;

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

        Json tools = Json::array();

        auto add = [&](const char* n, const char* d, const Json& schema, bool ro) {

            tools.push_back(toolDef(n, d, schema, ro));

        };

        add(statusTool, "Read the bgxiong-montaduo service identity and available connection scope.", emptyObjectSchema(), true);

        add("montaduo_create_project", "Create a project and attach this MCP session to it.",

            {{"type","object"},{"properties",{{"path",{{"type","string"}}},{"projectId",{{"type","string"}}},{"name",{{"type","string"}}}}},

             {"required",Json::array({"path","projectId"})},{"additionalProperties",false}}, false);

        add("montaduo_open_project", "Open an existing project in this MCP session.",

            {{"type","object"},{"properties",{{"path",{{"type","string"}}}}},{"required",Json::array({"path"})},{"additionalProperties",false}}, false);

        add("montaduo_project_status", "Read the open project's revision and sequences.", emptyObjectSchema(), true);

        add("montaduo_preview_edit", "Preview an edit batch without writing.",

            {{"type","object"},{"properties",{{"batch",{{"type","object"}}}}},{"required",Json::array({"batch"})},{"additionalProperties",true}}, true);

        add("montaduo_commit_edit", "Commit an edit batch through the same ProjectStore as the CLI.",

            {{"type","object"},{"properties",{{"batch",{{"type","object"}}}}},{"required",Json::array({"batch"})},{"additionalProperties",true}}, false);

        add("montaduo_undo", "Undo the last committed edit in this process.",

            {{"type","object"},{"properties",{{"undoToken",{{"type","string"}}},{"requestId",{{"type","string"}}}}},

             {"required",Json::array({"undoToken","requestId"})},{"additionalProperties",false}}, false);

        add("montaduo_redo", "Redo the last undone edit in this process.",

            {{"type","object"},{"properties",{{"undoToken",{{"type","string"}}},{"requestId",{{"type","string"}}}}},

             {"required",Json::array({"undoToken","requestId"})},{"additionalProperties",false}}, false);

        add("montaduo_dump_sequence", "Dump a sequence as JSON.",

            {{"type","object"},{"properties",{{"sequenceId",{{"type","string"}}}}},{"additionalProperties",false}}, true);

        add("montaduo_search", "Search the project media index.",

            {{"type","object"},{"properties",{{"text",{{"type","string"}}},{"scope",{{"type","string"}}},{"limit",{{"type","integer"}}}}},

             {"required",Json::array({"text"})},{"additionalProperties",false}}, true);

        add("montaduo_import_asset", "Register a media asset in the open project.",

            {{"type","object"},{"properties",{{"assetVersionId",{{"type","string"}}},{"alias",{{"type","string"}}},

              {"mediaPath",{{"type","string"}}},{"keywords",{{"type","string"}}}}},

             {"required",Json::array({"assetVersionId","alias","mediaPath"})},{"additionalProperties",true}}, false);
        add("montaduo_import_canvas", "Import a canvas/story media snapshot; merges by stable assetVersionId and reports missing files.",
            {{"type","object"},{"properties",{{"snapshot",{{"type","object"}}},{"refreshCurrent",{{"type","boolean"}}}}},
             {"required",Json::array({"snapshot"})},{"additionalProperties",true}}, false);

        add("montaduo_save_as", "Copy the consistent project to a new directory without writing in place.",

            {{"type","object"},{"properties",{{"path",{{"type","string"}}}}},{"required",Json::array({"path"})},{"additionalProperties",false}}, false);

        add("montaduo_capabilities", "List tool and media capabilities for agents.", emptyObjectSchema(), true);

#ifdef MONTADUO_HAS_MEDIA

        add("montaduo_detect_cuts", "Detect hard cuts on an imported asset and persist candidates. Does not write the timeline.",

            {{"type","object"},{"properties",{{"assetVersionId",{{"type","string"}}},{"threshold",{{"type","number"}}}}},

             {"required",Json::array({"assetVersionId"})},{"additionalProperties",false}}, false);

        add("montaduo_apply_cuts", "Preview or commit persisted cut candidates as splitClip operations.",

            {{"type","object"},{"properties",{{"analysisId",{{"type","string"}}},{"mode",{{"type","string"}}},

              {"sequenceId",{{"type","string"}}},{"requestId",{{"type","string"}}},

              {"candidateIds",{{"type","array"},{"items",{{"type","string"}}}}}}},

             {"required",Json::array({"analysisId","mode"})},{"additionalProperties",false}}, false);

        add("montaduo_list_analysis", "List persisted analysis rows, optionally filtered by asset and kind.",

            {{"type","object"},{"properties",{{"assetVersionId",{{"type","string"}}},{"kind",{{"type","string"}}}}},

             {"additionalProperties",false}}, true);

#endif

        add("montaduo_run_start", "Start a rough-cut run on an open project sequence.",

            {{"type","object"},{"properties",{{"sequenceId",{{"type","string"}}},

              {"skillId",{{"type","string"}}},{"skillVersion",{{"type","string"}}},{"skillDigest",{{"type","string"}}},

              {"hostTaskId",{{"type","string"}}}}},

             {"required",Json::array({"sequenceId","skillId","skillVersion","skillDigest"})},{"additionalProperties",false}}, false);

        add("montaduo_run_status", "Read rough-cut run status and events after a cursor.",

            {{"type","object"},{"properties",{{"runId",{{"type","string"}}},{"afterEventSeq",{{"type","integer"}}}}},

             {"required",Json::array({"runId"})},{"additionalProperties",false}}, true);

        add("montaduo_run_observe", "Record a non-writing observation step for a rough-cut run.",

            {{"type","object"},{"properties",{{"runId",{{"type","string"}}},{"observation",{{"type","object"}}}}},

             {"required",Json::array({"runId","observation"})},{"additionalProperties",false}}, false);

        add("montaduo_run_stop", "Stop a rough-cut run; retains committed edits.",

            {{"type","object"},{"properties",{{"runId",{{"type","string"}}}}},

             {"required",Json::array({"runId"})},{"additionalProperties",false}}, false);

        add("montaduo_run_finish", "Finish a rough-cut run as completed or failed.",

            {{"type","object"},{"properties",{{"runId",{{"type","string"}}},{"failed",{{"type","boolean"}}},{"error",{{"type","string"}}}}},

             {"required",Json::array({"runId"})},{"additionalProperties",false}}, false);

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

                }

                result = okCall(status);

            } else if (name == "montaduo_create_project") {

                state.session = SessionRegistry::instance().create(

                    arguments.at("path").get<std::string>(), arguments.at("projectId").get<std::string>(),

                    arguments.value("name", "Untitled"), montaduo::Rational{24, 1});

                result = okCall({{"ok", true}, {"projectId", state.session->projectId()},

                                 {"path", state.session->root().string()},

                                 {"revision", state.session->store().currentRevision()},

                                 {"sequences", state.session->store().sequenceIds()}});

            } else if (name == "montaduo_open_project") {

                state.session = SessionRegistry::instance().openExisting(arguments.at("path").get<std::string>());

                result = okCall({{"ok", true}, {"projectId", state.session->projectId()},

                                 {"path", state.session->root().string()},

                                 {"revision", state.session->store().currentRevision()}});

            } else if (name == "montaduo_project_status") {

                auto& session = requireSession(state);

                result = okCall({{"ok", true}, {"projectId", session->projectId()},

                                 {"path", session->root().string()},

                                 {"revision", session->store().currentRevision()},

                                 {"sequences", session->store().sequenceIds()}});

            } else if (name == "montaduo_preview_edit") {

                auto& store = requireSession(state)->store();

                const auto preview = store.preview(montaduo::batchFromJson(arguments.at("batch")));

                Json out = {{"ok", preview.ok}, {"revision", preview.unchangedRevision}};

                if (preview.error) out["error"] = {{"code", preview.error->code}, {"message", preview.error->message}};

                result = okCall(out);

            } else if (name == "montaduo_commit_edit") {

                auto& store = requireSession(state)->store();

                auto batchJson = arguments.at("batch");

                if (arguments.contains("runId")) batchJson["runId"] = arguments.at("runId");

                result = okCall(commitOut(store.commit(montaduo::batchFromJson(batchJson))));

            } else if (name == "montaduo_run_start") {

                auto& store = requireSession(state)->store();

                montaduo::application::RoughCutRun run(store);

                montaduo::application::RoughCutSkillRef skill;

                skill.skillId = arguments.at("skillId").get<std::string>();

                skill.version = arguments.at("skillVersion").get<std::string>();

                skill.digest = arguments.at("skillDigest").get<std::string>();

                std::optional<std::string> host;

                if (arguments.contains("hostTaskId")) host = arguments.at("hostTaskId").get<std::string>();

                result = okCall(run.start(arguments.at("sequenceId").get<std::string>(), skill, host));

            } else if (name == "montaduo_run_status") {

                auto& store = requireSession(state)->store();

                montaduo::application::RoughCutRun run(store);

                result = okCall(run.status(arguments.at("runId").get<std::string>(),

                                           arguments.value("afterEventSeq", 0)));

            } else if (name == "montaduo_run_observe") {

                auto& store = requireSession(state)->store();

                montaduo::application::RoughCutRun run(store);

                result = okCall(run.observe(arguments.at("runId").get<std::string>(), arguments.at("observation")));

            } else if (name == "montaduo_run_stop") {

                auto& store = requireSession(state)->store();

                montaduo::application::RoughCutRun run(store);

                result = okCall(run.stop(arguments.at("runId").get<std::string>()));

            } else if (name == "montaduo_run_finish") {

                auto& store = requireSession(state)->store();

                montaduo::application::RoughCutRun run(store);

                result = okCall(run.finish(arguments.at("runId").get<std::string>(),

                                           arguments.value("failed", false),

                                           arguments.value("error", "")));

            } else if (name == "montaduo_undo" || name == "montaduo_redo") {

                auto& store = requireSession(state)->store();

                const auto token = arguments.at("undoToken").get<std::string>();

                const auto requestId = arguments.at("requestId").get<std::string>();

                result = okCall(commitOut((name == "montaduo_undo") ? store.undo(token, requestId)

                                                                   : store.redo(token, requestId)));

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

                auto& store = requireSession(state)->store();

                montaduo::project::AssetVersionRecord rec;

                rec.assetVersionId = arguments.at("assetVersionId").get<std::string>();

                rec.alias = arguments.at("alias").get<std::string>();

                rec.originalPath = std::filesystem::absolute(arguments.at("mediaPath").get<std::string>()).string();

                rec.mediaObjectId = "media-" + rec.assetVersionId;

                if (arguments.contains("keywords")) rec.keywords = arguments["keywords"].get<std::string>();

                store.upsertAsset(rec);

                result = okCall({{"ok", true}, {"assetVersionId", rec.assetVersionId}});

            
            } else if (name == "montaduo_import_canvas") {
                auto& store = requireSession(state)->store();
                const bool refresh = arguments.value("refreshCurrent", false);
                result = okCall(store.importCanvasReport(arguments.at("snapshot"), refresh));
            } else if (name == "montaduo_save_as") {

                auto& store = requireSession(state)->store();

                const auto dest = arguments.at("path").get<std::string>();

                const auto original = store.root().string();

                const auto rev = store.currentRevision();

                store.saveAs(dest);

                result = okCall({{"ok", true}, {"originalPath", original}, {"originalRevision", rev},

                                 {"destination", std::filesystem::absolute(dest).string()}});

            } else if (name == "montaduo_capabilities") {

                result = okCall({{"ok", true}, {"serverId", serverId}, {"sameStoreAsCli", true},

                                 {"mediaEngine", "mlt-ffmpeg"},

                                 {"editCommands", Json::array({"split","ripple_delete","overwrite","insert","move","trim","slip","slide","disable","lock_track"})},

                                 {"observations", Json::array({"dump_sequence","search","status","detect_cuts","list_analysis","run_status"})},

                                 {"roughCut", Json::array({"run_start","run_status","run_observe","run_stop","run_finish"})},

                                 {"cutWriteback", Json::array({"detect_cuts","apply_cuts_preview","apply_cuts_commit"})}});

#ifdef MONTADUO_HAS_MEDIA

            } else if (name == "montaduo_detect_cuts") {

                auto& store = requireSession(state)->store();

                const double threshold = arguments.value("threshold", 0.35);

                result = okCall(montaduo::media::detectCutsForAsset(store, arguments.at("assetVersionId").get<std::string>(), threshold));

            } else if (name == "montaduo_apply_cuts") {

                auto& store = requireSession(state)->store();

                std::vector<std::string> ids;

                if (arguments.contains("candidateIds") && arguments["candidateIds"].is_array()) {

                    for (const auto& item : arguments["candidateIds"]) ids.push_back(item.get<std::string>());

                }

                result = okCall(montaduo::media::applyPersistedCuts(store,

                    arguments.at("analysisId").get<std::string>(),

                    arguments.at("mode").get<std::string>(),

                    arguments.value("sequenceId", "seq-1"),

                    arguments.value("requestId", ""),

                    ids));

            } else if (name == "montaduo_list_analysis") {

                auto& store = requireSession(state)->store();

                Json arr = Json::array();

                for (const auto& row : store.listAnalysis(arguments.value("assetVersionId", ""), arguments.value("kind", "")))

                    arr.push_back(montaduo::media::analysisToJson(row));

                result = okCall({{"ok", true}, {"rows", arr}});

#endif

            } else {

                return failure(id, -32602, "Unknown tool or unsupported arguments");

            }

        } catch (const std::exception& ex) {

            result = okCall({{"ok", false}, {"code", "exception"}, {"message", ex.what()}});

        }

    } else if (method == "resources/list") {

        result = {{"resources", Json::array({{{"uri", guideUri}, {"name", "bgxiong-montaduo MCP 接入说明"}, {"mimeType", "text/markdown"}}})}};

    } else if (method == "resources/read") {

        if (params.value("uri", "") != guideUri) return failure(id, -32002, "Resource not found");

        result = {{"contents", Json::array({{{"uri", guideUri}, {"mimeType", "text/markdown"}, {"text", connectionGuide}}})}};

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

            response = failure(request.is_object() ? request.value("id", Json(nullptr)) : Json(nullptr), -32602,

                               "Invalid parameters");

        }

        if (!response.is_null()) std::cout << response.dump() << '\n' << std::flush;

    }

}

