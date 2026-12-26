#include "ProjectStore.h"
#include "SourceIdentity.h"
#include "SearchNormalize.h"
#include "Sha256.h"
#include "common/PathUtf8.h"
#include <algorithm>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace manduo::project {

namespace {

std::string utcNowIso() {
    const auto now = std::chrono::system_clock::now();
    const auto tt = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return oss.str();
}

void writeCanonicalJson(const nlohmann::json& v, std::string& out) {
    if (v.is_null()) {
        out += "null";
    } else if (v.is_boolean()) {
        out += v.get<bool>() ? "true" : "false";
    } else if (v.is_number_integer()) {
        out += std::to_string(v.get<int64_t>());
    } else if (v.is_number_unsigned()) {
        out += std::to_string(v.get<uint64_t>());
    } else if (v.is_number_float()) {
        out += v.dump();
    } else if (v.is_string()) {
        out += v.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    } else if (v.is_array()) {
        out.push_back('[');
        for (size_t i = 0; i < v.size(); ++i) {
            if (i > 0) out.push_back(',');
            writeCanonicalJson(v[i], out);
        }
        out.push_back(']');
    } else if (v.is_object()) {
        std::vector<std::string> keys;
        keys.reserve(v.size());
        for (auto it = v.begin(); it != v.end(); ++it) keys.push_back(it.key());
        std::sort(keys.begin(), keys.end());
        out.push_back('{');
        for (size_t i = 0; i < keys.size(); ++i) {
            if (i > 0) out.push_back(',');
            out += nlohmann::json(keys[i]).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
            out.push_back(':');
            writeCanonicalJson(v.at(keys[i]), out);
        }
        out.push_back('}');
    }
}

nlohmann::json parseJsonOr(const std::string& text, nlohmann::json fallback) {
    if (text.empty()) return fallback;
    try {
        return nlohmann::json::parse(text);
    } catch (...) {
        return fallback;
    }
}

std::string makeCursor(const std::string& projectId, const std::string& contextId, int revision,
                       const std::string& section, size_t offset, size_t limit) {
    nlohmann::json j = {
        {"p", projectId}, {"c", contextId}, {"r", revision},
        {"s", section}, {"o", offset}, {"l", limit}
    };
    const auto raw = j.dump();
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        hex.push_back(kHex[c >> 4]);
        hex.push_back(kHex[c & 0x0f]);
    }
    return hex;
}

std::optional<nlohmann::json> parseCursor(const std::string& cursor) {
    if (cursor.empty() || (cursor.size() % 2) != 0) return std::nullopt;
    std::string raw;
    raw.reserve(cursor.size() / 2);
    auto hexVal = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < cursor.size(); i += 2) {
        int hi = hexVal(cursor[i]), lo = hexVal(cursor[i + 1]);
        if (hi < 0 || lo < 0) return std::nullopt;
        raw.push_back(static_cast<char>((hi << 4) | lo));
    }
    try {
        auto j = nlohmann::json::parse(raw);
        if (!j.is_object()) return std::nullopt;
        return j;
    } catch (...) {
        return std::nullopt;
    }
}

// Slice UTF-8 text starting at byte offset with a budget of maxBytes, ending on a valid codepoint boundary.
std::pair<std::string, size_t> sliceUtf8ByBytes(const std::string& text, size_t offset, size_t maxBytes) {
    if (offset >= text.size()) return {"", text.size()};
    size_t end = std::min(text.size(), offset + maxBytes);
    if (end < text.size()) {
        // Walk back while pointing at a UTF-8 continuation byte (10xxxxxx).
        while (end > offset && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) {
            --end;
        }
        if (end == offset) {
            // Single codepoint exceeds maxBytes: advance past this full codepoint so we always make progress.
            end = offset + 1;
            while (end < text.size() && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) ++end;
        }
    }
    return {text.substr(offset, end - offset), end};
}

}  // namespace

std::string canonicalJsonString(const nlohmann::json& value) {
    std::string out;
    out.reserve(512);
    writeCanonicalJson(value, out);
    return out;
}

std::string computeMetadataDigest(const nlohmann::json& snapshot) {
    nlohmann::json versions = nlohmann::json::array();
    if (snapshot.contains("versions") && snapshot["versions"].is_array()) {
        struct Entry {
            std::string id;
            nlohmann::json obj;
        };
        std::vector<Entry> sorted;
        for (const auto& item : snapshot["versions"]) {
            if (!item.is_object()) continue;
            const auto id = item.value("assetVersionId", std::string{});
            if (id.empty()) continue;
            nlohmann::json v = {{"assetVersionId", id}};
            for (const char* k : {"playOrder", "stage", "intentContext", "generationRecord", "draft"}) {
                if (item.contains(k)) v[k] = item[k];
            }
            sorted.push_back({id, std::move(v)});
        }
        std::sort(sorted.begin(), sorted.end(), [](const Entry& a, const Entry& b) {
            return a.id < b.id;
        });
        for (auto& e : sorted) versions.push_back(std::move(e.obj));
    }
    nlohmann::json doc = {
        {"contextSchemaVersion", snapshot.value("contextSchemaVersion", 1)},
        {"episodeContext", snapshot.contains("episodeContext") ? snapshot["episodeContext"] : nlohmann::json(nullptr)},
        {"versions", std::move(versions)}
    };
    return sha256Bytes(canonicalJsonString(doc));
}

std::string utf8PreviewCodePoints(const std::string& input, size_t maxCodePoints) {
    if (input.empty() || maxCodePoints == 0) return {};
    size_t count = 0;
    size_t i = 0;
    while (i < input.size() && count < maxCodePoints) {
        unsigned char c = static_cast<unsigned char>(input[i]);
        size_t len = 1;
        if ((c & 0x80) == 0) len = 1;
        else if ((c & 0xE0) == 0xC0) len = 2;
        else if ((c & 0xF0) == 0xE0) len = 3;
        else if ((c & 0xF8) == 0xF0) len = 4;
        if (i + len > input.size()) break;
        i += len;
        ++count;
    }
    return input.substr(0, i);
}

std::string ProjectStore::upsertEpisodeContext(const EpisodeContextRecord& ctx) {
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    const std::string cid = ctx.contextId.empty()
        ? ("ctx-" + sha256Bytes(ctx.sourceProjectId + "|" + ctx.canvasKind + "|" + ctx.canvasId + "|" + ctx.episodeId).substr(0, 24))
        : ctx.contextId;
    int rev = 1;
    std::string existingDigest;
    std::string existingId;
    {
        auto q = prepare(db_.get(),
                         "SELECT context_id, revision, metadata_digest FROM episode_context "
                         "WHERE source_project_id=? AND canvas_kind=? AND canvas_id=? AND episode_id=?");
        bindText(q.get(), 1, ctx.sourceProjectId);
        bindText(q.get(), 2, ctx.canvasKind);
        bindText(q.get(), 3, ctx.canvasId);
        bindText(q.get(), 4, ctx.episodeId);
        if (sqlite3_step(q.get()) == SQLITE_ROW) {
            existingId = columnText(q.get(), 0);
            rev = sqlite3_column_int(q.get(), 1);
            existingDigest = columnText(q.get(), 2);
        }
    }
    const std::string finalId = existingId.empty() ? cid : existingId;
    if (!existingId.empty() && existingDigest == ctx.metadataDigest) {
        tx.commit();
        return finalId;
    }
    if (!existingId.empty()) ++rev;
    auto up = prepare(db_.get(),
                      "INSERT INTO episode_context(context_id,source_project_id,canvas_kind,canvas_id,episode_id,story_id,"
                      "story_name,story_description,episode_title,episode_order,episode_summary,episode_script,script_source_digest,"
                      "scenes_json,characters_json,dialogue_json,episode_slots_json,redacted,revision,metadata_digest,updated_at) "
                      "VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
                      "ON CONFLICT(context_id) DO UPDATE SET story_id=excluded.story_id,story_name=excluded.story_name,"
                      "story_description=excluded.story_description,episode_title=excluded.episode_title,episode_order=excluded.episode_order,"
                      "episode_summary=excluded.episode_summary,episode_script=excluded.episode_script,script_source_digest=excluded.script_source_digest,"
                      "scenes_json=excluded.scenes_json,characters_json=excluded.characters_json,dialogue_json=excluded.dialogue_json,"
                      "episode_slots_json=excluded.episode_slots_json,redacted=excluded.redacted,revision=excluded.revision,"
                      "metadata_digest=excluded.metadata_digest,updated_at=excluded.updated_at");
    bindText(up.get(), 1, finalId);
    bindText(up.get(), 2, ctx.sourceProjectId);
    bindText(up.get(), 3, ctx.canvasKind);
    bindText(up.get(), 4, ctx.canvasId);
    bindText(up.get(), 5, ctx.episodeId);
    bindText(up.get(), 6, ctx.storyId);
    bindTextOrNull(up.get(), 7, ctx.storyName);
    bindTextOrNull(up.get(), 8, ctx.storyDescription);
    bindTextOrNull(up.get(), 9, ctx.episodeTitle);
    if (ctx.episodeOrder) bindInt64(up.get(), 10, *ctx.episodeOrder);
    else sqlite3_bind_null(up.get(), 10);
    bindTextOrNull(up.get(), 11, ctx.episodeSummary);
    bindTextOrNull(up.get(), 12, ctx.episodeScript);
    bindTextOrNull(up.get(), 13, ctx.scriptSourceDigest);
    bindText(up.get(), 14, ctx.scenes.dump());
    bindText(up.get(), 15, ctx.characters.dump());
    bindText(up.get(), 16, ctx.dialogue.dump());
    bindText(up.get(), 17, ctx.episodeSlots.dump());
    bindInt64(up.get(), 18, ctx.redacted ? 1 : 0);
    bindInt64(up.get(), 19, rev);
    bindText(up.get(), 20, ctx.metadataDigest);
    bindText(up.get(), 21, ctx.updatedAt.empty() ? utcNowIso() : ctx.updatedAt);
    check(sqlite3_step(up.get()), db_.get(), "upsert episode_context");
    tx.commit();
    return finalId;
}

std::optional<EpisodeContextRecord> ProjectStore::getEpisodeContext(const std::string& contextId) const {
    std::lock_guard lock(*mutex_);
    auto q = prepare(db_.get(),
                     "SELECT context_id,source_project_id,canvas_kind,canvas_id,episode_id,story_id,"
                     "story_name,story_description,episode_title,episode_order,episode_summary,episode_script,script_source_digest,"
                     "scenes_json,characters_json,dialogue_json,episode_slots_json,redacted,revision,metadata_digest,updated_at "
                     "FROM episode_context WHERE context_id=?");
    bindText(q.get(), 1, contextId);
    if (sqlite3_step(q.get()) != SQLITE_ROW) return std::nullopt;
    EpisodeContextRecord r;
    r.contextId = columnText(q.get(), 0);
    r.sourceProjectId = columnText(q.get(), 1);
    r.canvasKind = columnText(q.get(), 2);
    r.canvasId = columnText(q.get(), 3);
    r.episodeId = columnText(q.get(), 4);
    r.storyId = columnText(q.get(), 5);
    if (sqlite3_column_type(q.get(), 6) != SQLITE_NULL) r.storyName = columnText(q.get(), 6);
    if (sqlite3_column_type(q.get(), 7) != SQLITE_NULL) r.storyDescription = columnText(q.get(), 7);
    if (sqlite3_column_type(q.get(), 8) != SQLITE_NULL) r.episodeTitle = columnText(q.get(), 8);
    if (sqlite3_column_type(q.get(), 9) != SQLITE_NULL) r.episodeOrder = sqlite3_column_int(q.get(), 9);
    if (sqlite3_column_type(q.get(), 10) != SQLITE_NULL) r.episodeSummary = columnText(q.get(), 10);
    if (sqlite3_column_type(q.get(), 11) != SQLITE_NULL) r.episodeScript = columnText(q.get(), 11);
    if (sqlite3_column_type(q.get(), 12) != SQLITE_NULL) r.scriptSourceDigest = columnText(q.get(), 12);
    r.scenes = parseJsonOr(columnText(q.get(), 13), nlohmann::json::array());
    r.characters = parseJsonOr(columnText(q.get(), 14), nlohmann::json::array());
    r.dialogue = parseJsonOr(columnText(q.get(), 15), nlohmann::json::array());
    r.episodeSlots = parseJsonOr(columnText(q.get(), 16), nlohmann::json::array());
    r.redacted = sqlite3_column_int(q.get(), 17) != 0;
    r.revision = sqlite3_column_int(q.get(), 18);
    r.metadataDigest = columnText(q.get(), 19);
    r.updatedAt = columnText(q.get(), 20);
    return r;
}

nlohmann::json ProjectStore::listEpisodeContexts() const {
    std::lock_guard lock(*mutex_);
    nlohmann::json items = nlohmann::json::array();
    auto q = prepare(db_.get(),
                     "SELECT context_id,story_id,story_name,episode_id,episode_title,episode_order,revision,metadata_digest,"
                     "length(COALESCE(episode_script,'')),updated_at FROM episode_context ORDER BY COALESCE(episode_order, 2147483647), context_id");
    while (sqlite3_step(q.get()) == SQLITE_ROW) {
        nlohmann::json row = {
            {"contextId", columnText(q.get(), 0)},
            {"storyId", columnText(q.get(), 1)},
            {"storyName", sqlite3_column_type(q.get(), 2) == SQLITE_NULL ? nlohmann::json(nullptr) : nlohmann::json(columnText(q.get(), 2))},
            {"episodeId", columnText(q.get(), 3)},
            {"episodeTitle", sqlite3_column_type(q.get(), 4) == SQLITE_NULL ? nlohmann::json(nullptr) : nlohmann::json(columnText(q.get(), 4))},
            {"episodeOrder", sqlite3_column_type(q.get(), 5) == SQLITE_NULL ? nlohmann::json(nullptr) : nlohmann::json(sqlite3_column_int(q.get(), 5))},
            {"revision", sqlite3_column_int(q.get(), 6)},
            {"metadataDigest", columnText(q.get(), 7)},
            {"scriptBytes", sqlite3_column_int64(q.get(), 8)},
            {"updatedAt", columnText(q.get(), 9)}
        };
        items.push_back(std::move(row));
    }
    return {{"ok", true}, {"section", "list"}, {"items", std::move(items)}, {"nextCursor", nullptr}};
}

nlohmann::json ProjectStore::readEpisodeContextSection(const std::string& contextId, const std::string& section,
                                                       const std::string& cursor, int limit) const {
    if (section == "list" && (contextId == "-" || contextId.empty())) {
        return listEpisodeContexts();
    }
    if (section != "summary" && section != "script" && section != "scenes" &&
        section != "characters" && section != "slots") {
        return {{"ok", false}, {"error", {{"code", "invalid_section"}, {"message", "Unsupported section: " + section}}}};
    }
    const auto ctxOpt = getEpisodeContext(contextId);
    if (!ctxOpt) {
        return {{"ok", false}, {"error", {{"code", "context_not_found"}, {"message", "Episode context not found"}}}};
    }
    const auto& ctx = *ctxOpt;
    size_t offset = 0;
    size_t pageSize = (section == "script")
        ? static_cast<size_t>(limit > 0 ? std::clamp(limit, 256, 65536) : 16384)
        : static_cast<size_t>(limit > 0 ? std::clamp(limit, 1, 100) : 20);

    if (!cursor.empty()) {
        const auto parsed = parseCursor(cursor);
        if (!parsed) {
            return {{"ok", false}, {"error", {{"code", "invalid_cursor"}, {"message", "Malformed cursor"}}}};
        }
        const auto& c = *parsed;
        if (c.value("p", std::string{}) != projectId_ ||
            c.value("c", std::string{}) != ctx.contextId ||
            c.value("s", std::string{}) != section) {
            return {{"ok", false}, {"error", {{"code", "invalid_cursor"}, {"message", "Cursor does not match project/context/section"}}}};
        }
        if (c.value("r", -1) != ctx.revision) {
            return {{"ok", false}, {"error", {{"code", "context_changed"}, {"message", "Episode context revision changed; re-read from first page"}, {"currentRevision", ctx.revision}}}};
        }
        const auto offVal = c.value("o", int64_t{-1});
        const auto limVal = c.value("l", int64_t{-1});
        if (offVal < 0 || limVal <= 0) {
            return {{"ok", false}, {"error", {{"code", "invalid_cursor"}, {"message", "Cursor offset/limit out of range"}}}};
        }
        offset = static_cast<size_t>(offVal);
        if (limit <= 0) pageSize = static_cast<size_t>(limVal);
    }

    nlohmann::json res = {
        {"ok", true},
        {"contextId", ctx.contextId},
        {"revision", ctx.revision},
        {"metadataDigest", ctx.metadataDigest},
        {"section", section}
    };

    if (section == "summary") {
        res["summary"] = {
            {"storyId", ctx.storyId},
            {"storyName", ctx.storyName ? nlohmann::json(*ctx.storyName) : nlohmann::json(nullptr)},
            {"storyDescription", ctx.storyDescription ? nlohmann::json(*ctx.storyDescription) : nlohmann::json(nullptr)},
            {"episodeId", ctx.episodeId},
            {"episodeTitle", ctx.episodeTitle ? nlohmann::json(*ctx.episodeTitle) : nlohmann::json(nullptr)},
            {"episodeOrder", ctx.episodeOrder ? nlohmann::json(*ctx.episodeOrder) : nlohmann::json(nullptr)},
            {"episodeSummary", ctx.episodeSummary ? nlohmann::json(*ctx.episodeSummary) : nlohmann::json(nullptr)},
            {"scriptSourceDigest", ctx.scriptSourceDigest ? nlohmann::json(*ctx.scriptSourceDigest) : nlohmann::json(nullptr)},
            {"scriptBytes", ctx.episodeScript ? ctx.episodeScript->size() : 0},
            {"sceneCount", ctx.scenes.size()},
            {"characterCount", ctx.characters.size()},
            {"dialogueCount", ctx.dialogue.size()},
            {"slotCount", ctx.episodeSlots.size()},
            {"redacted", ctx.redacted}
        };
        res["nextCursor"] = nullptr;
        return res;
    }

    if (section == "script") {
        const std::string full = ctx.episodeScript.value_or("");
        if (offset > full.size()) {
            return {{"ok", false}, {"error", {{"code", "invalid_cursor"}, {"message", "Cursor offset beyond script length"}}}};
        }
        const auto [chunk, nextOff] = sliceUtf8ByBytes(full, offset, pageSize);
        res["text"] = chunk;
        res["totalBytes"] = full.size();
        res["offsetBytes"] = offset;
        res["nextCursor"] = (nextOff < full.size())
            ? nlohmann::json(makeCursor(projectId_, ctx.contextId, ctx.revision, section, nextOff, pageSize))
            : nlohmann::json(nullptr);
        return res;
    }

    const nlohmann::json& arr = (section == "scenes") ? ctx.scenes
                              : (section == "characters") ? ctx.characters
                              : ctx.episodeSlots;
    if (offset > arr.size()) {
        return {{"ok", false}, {"error", {{"code", "invalid_cursor"}, {"message", "Cursor offset beyond items count"}}}};
    }
    nlohmann::json items = nlohmann::json::array();
    const size_t end = std::min(arr.size(), offset + pageSize);
    for (size_t i = offset; i < end; ++i) items.push_back(arr[i]);
    res["items"] = std::move(items);
    res["totalItems"] = arr.size();
    res["nextCursor"] = (end < arr.size())
        ? nlohmann::json(makeCursor(projectId_, ctx.contextId, ctx.revision, section, end, pageSize))
        : nlohmann::json(nullptr);
    return res;
}

nlohmann::json ProjectStore::getAssetDetail(const Id& assetVersionId, bool includeAnalysis) const {
    std::lock_guard lock(*mutex_);
    const auto assetOpt = getAssetUnlocked(assetVersionId);
    if (!assetOpt) {
        return {{"ok", false}, {"error", {{"code", "asset_not_found"}, {"message", "Asset version not found"}}}};
    }
    const auto& a = *assetOpt;
    nlohmann::json detail = {
        {"ok", true},
        {"assetVersionId", a.assetVersionId},
        {"sourceNodeId", a.sourceNodeId ? nlohmann::json(*a.sourceNodeId) : nlohmann::json(nullptr)},
        {"alias", a.alias},
        {"isCurrent", a.isCurrent},
        {"mediaKind", a.kindName()},
        {"hasAudio", a.hasAudio},
        {"durationTicks", a.durationTicks},
        {"timeBase", {{"num", a.timeBase.num}, {"den", a.timeBase.den}}},
        {"width", a.width ? nlohmann::json(*a.width) : nlohmann::json(nullptr)},
        {"height", a.height ? nlohmann::json(*a.height) : nlohmann::json(nullptr)},
        {"online", a.originalPath && !a.originalPath->empty() && std::filesystem::exists(manduo::pathFromUtf8(*a.originalPath))},
        {"contextId", a.contextId ? nlohmann::json(*a.contextId) : nlohmann::json(nullptr)},
        {"playOrder", a.playOrder ? nlohmann::json(*a.playOrder) : nlohmann::json(nullptr)},
        {"stage", a.stage ? nlohmann::json(*a.stage) : nlohmann::json(nullptr)},
        {"draft", a.draftJson ? parseJsonOr(*a.draftJson, nullptr) : nlohmann::json(nullptr)}
    };

    if (a.sha256) {
        if (auto facts=readSourceIdentity(db_.get(),assetVersionId,*a.sha256)) detail["sourceIdentity"]=*facts;
    }

    // Import intent layer (latest)
    {
        auto q = prepare(db_.get(),
                         "SELECT revision,author,created_at,episode,scene,shot,synopsis,characters,location,camera_move,"
                         "keywords,mood,role,rhythm_notes,dialogue_notes,plan_artifact_id,source_revision,source_digest,redacted "
                         "FROM intent WHERE asset_version_id=? AND author_kind='import' ORDER BY revision DESC, rowid DESC LIMIT 1");
        bindText(q.get(), 1, assetVersionId);
        if (sqlite3_step(q.get()) == SQLITE_ROW) {
            auto colOrNull = [&](int idx) -> nlohmann::json {
                return sqlite3_column_type(q.get(), idx) == SQLITE_NULL ? nlohmann::json(nullptr) : nlohmann::json(columnText(q.get(), idx));
            };
            detail["intentContext"] = {
                {"revision", sqlite3_column_int(q.get(), 0)},
                {"author", colOrNull(1)},
                {"createdAt", colOrNull(2)},
                {"episode", colOrNull(3)},
                {"scene", colOrNull(4)},
                {"shot", colOrNull(5)},
                {"synopsis", colOrNull(6)},
                {"characters", colOrNull(7)},
                {"location", colOrNull(8)},
                {"cameraMove", colOrNull(9)},
                {"keywords", colOrNull(10)},
                {"mood", colOrNull(11)},
                {"role", colOrNull(12)},
                {"rhythmNotes", colOrNull(13)},
                {"dialogueNotes", colOrNull(14)},
                {"planArtifactId", colOrNull(15)},
                {"sourceRevision", colOrNull(16)},
                {"sourceDigest", colOrNull(17)},
                {"redacted", sqlite3_column_int(q.get(), 18) != 0}
            };
        } else {
            detail["intentContext"] = nullptr;
        }
    }

    // Editor notes layer (latest)
    {
        auto q = prepare(db_.get(),
                         "SELECT revision,author,created_at,editor_notes FROM intent "
                         "WHERE asset_version_id=? AND author_kind='editor' ORDER BY revision DESC, rowid DESC LIMIT 1");
        bindText(q.get(), 1, assetVersionId);
        if (sqlite3_step(q.get()) == SQLITE_ROW) {
            detail["editor"] = {
                {"revision", sqlite3_column_int(q.get(), 0)},
                {"author", sqlite3_column_type(q.get(), 1) == SQLITE_NULL ? nlohmann::json(nullptr) : nlohmann::json(columnText(q.get(), 1))},
                {"createdAt", columnText(q.get(), 2)},
                {"editorNotes", sqlite3_column_type(q.get(), 3) == SQLITE_NULL ? nlohmann::json("") : nlohmann::json(columnText(q.get(), 3))}
            };
        } else {
            detail["editor"] = {{"revision", 0}, {"author", nullptr}, {"createdAt", nullptr}, {"editorNotes", ""}};
        }
    }

    // Generation record (latest)
    {
        auto q = prepare(db_.get(),
                         "SELECT revision,task_id,provider,model,workflow,workflow_version,seed,disclosed_params,"
                         "prompt,negative_prompt,reference_ids,created_at,prompt_channels_json,evidence_source,redacted "
                         "FROM generation WHERE asset_version_id=? ORDER BY revision DESC, rowid DESC LIMIT 1");
        bindText(q.get(), 1, assetVersionId);
        if (sqlite3_step(q.get()) == SQLITE_ROW) {
            auto colOrNull = [&](int idx) -> nlohmann::json {
                return sqlite3_column_type(q.get(), idx) == SQLITE_NULL ? nlohmann::json(nullptr) : nlohmann::json(columnText(q.get(), idx));
            };
            detail["generationRecord"] = {
                {"revision", sqlite3_column_int(q.get(), 0)},
                {"taskId", colOrNull(1)},
                {"provider", colOrNull(2)},
                {"model", colOrNull(3)},
                {"workflow", colOrNull(4)},
                {"workflowVersion", colOrNull(5)},
                {"seed", colOrNull(6)},
                {"disclosedParams", sqlite3_column_type(q.get(), 7) == SQLITE_NULL ? nlohmann::json(nullptr) : parseJsonOr(columnText(q.get(), 7), nullptr)},
                {"prompt", colOrNull(8)},
                {"negativePrompt", colOrNull(9)},
                {"referenceIds", sqlite3_column_type(q.get(), 10) == SQLITE_NULL ? nlohmann::json(nullptr) : parseJsonOr(columnText(q.get(), 10), nullptr)},
                {"createdAt", colOrNull(11)},
                {"promptChannels", sqlite3_column_type(q.get(), 12) == SQLITE_NULL ? nlohmann::json(nullptr) : parseJsonOr(columnText(q.get(), 12), nullptr)},
                {"evidenceSource", colOrNull(13)},
                {"redacted", sqlite3_column_int(q.get(), 14) != 0}
            };
        } else {
            detail["generationRecord"] = nullptr;
        }
    }

    if (includeAnalysis) {
        nlohmann::json list = nlohmann::json::array();
        auto q = prepare(db_.get(),
                         "SELECT analysis_id,kind,algorithm_version,confidence,start_pts,end_pts,time_base_num,time_base_den,payload "
                         "FROM analysis WHERE asset_version_id=? ORDER BY analysis_id");
        bindText(q.get(), 1, assetVersionId);
        while (sqlite3_step(q.get()) == SQLITE_ROW) {
            list.push_back({
                {"analysisId", columnText(q.get(), 0)},
                {"kind", columnText(q.get(), 1)},
                {"algorithmVersion", columnText(q.get(), 2)},
                {"confidence", sqlite3_column_double(q.get(), 3)},
                {"startPts", sqlite3_column_int64(q.get(), 4)},
                {"endPts", sqlite3_column_int64(q.get(), 5)},
                {"timeBase", {{"num", sqlite3_column_int64(q.get(), 6)}, {"den", sqlite3_column_int64(q.get(), 7)}}},
                {"payload", parseJsonOr(columnText(q.get(), 8), columnText(q.get(), 8))}
            });
        }
        detail["analysis"] = std::move(list);
    }
    return detail;
}

EditorNotesUpdateResult ProjectStore::updateAssetEditorNotes(const Id& assetVersionId, int expectedRevision,
                                                             const std::string& editorNotes,
                                                             const std::string& author) {
    std::lock_guard lock(*mutex_);
    EditorNotesUpdateResult res;
    if (expectedRevision < 0) {
        res.errorCode = "invalid_expected_revision";
        res.message = "expectedRevision must be >= 0";
        return res;
    }
    const auto assetOpt = getAssetUnlocked(assetVersionId);
    if (!assetOpt) {
        res.errorCode = "asset_not_found";
        res.message = "Asset version not found";
        return res;
    }
    Transaction tx(db_.get());
    int currentRev = 0;
    std::string currentNotes;
    {
        auto q = prepare(db_.get(),
                         "SELECT revision, COALESCE(editor_notes,'') FROM intent "
                         "WHERE asset_version_id=? AND author_kind='editor' ORDER BY revision DESC, rowid DESC LIMIT 1");
        bindText(q.get(), 1, assetVersionId);
        if (sqlite3_step(q.get()) == SQLITE_ROW) {
            currentRev = sqlite3_column_int(q.get(), 0);
            currentNotes = columnText(q.get(), 1);
        }
    }
    if (expectedRevision != currentRev) {
        res.conflict = true;
        res.revision = currentRev;
        res.editorNotes = currentNotes;
        res.errorCode = "revision_conflict";
        res.message = "Editor notes revision conflict; reload before saving";
        return res;
    }
    if (currentRev > 0 && currentNotes == editorNotes) {
        tx.commit();
        res.ok = true;
        res.changed = false;
        res.revision = currentRev;
        res.editorNotes = currentNotes;
        return res;
    }
    if (currentRev == 0 && editorNotes.empty()) {
        tx.commit();
        res.ok = true;
        res.changed = false;
        res.revision = 0;
        res.editorNotes = "";
        return res;
    }
    const int nextRev = currentRev + 1;
    const std::string intentId = "intent-editor-" + assetVersionId + "-r" + std::to_string(nextRev);
    auto ins = prepare(db_.get(),
                       "INSERT INTO intent(intent_id,asset_version_id,revision,author_kind,author,created_at,editor_notes) "
                       "VALUES(?,?,?,'editor',?,?,?)");
    bindText(ins.get(), 1, intentId);
    bindText(ins.get(), 2, assetVersionId);
    bindInt64(ins.get(), 3, nextRev);
    bindText(ins.get(), 4, author.empty() ? "user" : author);
    bindText(ins.get(), 5, utcNowIso());
    if (editorNotes.empty()) sqlite3_bind_null(ins.get(), 6);
    else bindText(ins.get(), 6, editorNotes);
    check(sqlite3_step(ins.get()), db_.get(), "insert editor notes");

    // Re-index this asset with updated editor notes inside the same transaction.
    auto refreshed = getAssetUnlocked(assetVersionId);
    if (refreshed) indexAssetLocked(db_.get(), *refreshed, true);
    tx.commit();

    res.ok = true;
    res.changed = true;
    res.revision = nextRev;
    res.editorNotes = editorNotes;
    return res;
}

}  // namespace manduo::project
