#include "ProjectStore.h"
#include "Schema.h"
#include "Sha256.h"
#include "common/PathUtf8.h"
#include "Sqlite.h"
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace montaduo::project {
namespace {

void copyTree(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (!std::filesystem::exists(from)) return;
    std::filesystem::create_directories(to);
    for (const auto& entry : std::filesystem::recursive_directory_iterator(from)) {
        const auto rel = std::filesystem::relative(entry.path(), from);
        const auto dest = to / rel;
        if (entry.is_directory()) {
            std::filesystem::create_directories(dest);
        } else if (entry.is_regular_file()) {
            std::filesystem::create_directories(dest.parent_path());
            std::filesystem::copy_file(entry.path(), dest, std::filesystem::copy_options::overwrite_existing);
        }
    }
}

std::string padIndex(int i, int width = 5) {
    std::ostringstream os;
    os << std::setw(width) << std::setfill('0') << i;
    return os.str();
}

}  // namespace

void ProjectStore::checkpoint() {
    std::lock_guard lock(*mutex_);
    sqlite3_wal_checkpoint_v2(db_.get(), nullptr, SQLITE_CHECKPOINT_FULL, nullptr, nullptr);
}

void ProjectStore::saveAs(const std::filesystem::path& destination) {
    const auto dest = std::filesystem::absolute(destination);
    if (std::filesystem::exists(dest) && std::filesystem::exists(root_) &&
        std::filesystem::equivalent(dest, root_)) {
        throw std::runtime_error("saveAs destination must differ from the open project");
    }
    std::filesystem::create_directories(dest / "media");
    std::filesystem::create_directories(dest / "exports");
    {
        std::lock_guard lock(*mutex_);
        sqlite3_wal_checkpoint_v2(db_.get(), nullptr, SQLITE_CHECKPOINT_FULL, nullptr, nullptr);
        const auto destDbPath = montaduo::pathToUtf8(dest / "project.montaduo");
        sqlite3* destDb = nullptr;
        check(sqlite3_open(destDbPath.c_str(), &destDb), destDb, "open saveAs destination");
        sqlite3_backup* bak = sqlite3_backup_init(destDb, "main", db_.get(), "main");
        if (!bak) {
            const std::string err = sqlite3_errmsg(destDb);
            sqlite3_close(destDb);
            throw std::runtime_error("sqlite backup init failed: " + err);
        }
        const int rc = sqlite3_backup_step(bak, -1);
        sqlite3_backup_finish(bak);
        sqlite3_close(destDb);
        if (rc != SQLITE_DONE && rc != SQLITE_OK) {
            throw SqliteError(rc, "sqlite backup failed");
        }
    }
    copyTree(root_ / "media", dest / "media");
}

int ProjectStore::collectMedia() {
    std::lock_guard lock(*mutex_);
    std::filesystem::create_directories(mediaDir());
    Transaction tx(db_.get());
    auto stmt = prepare(db_.get(),
                        "SELECT media_object_id, original_path, relative_path, sha256, collected, byte_size FROM media_object");
    int collected = 0;
    std::vector<std::tuple<std::string, std::string, std::string, std::string, int64_t>> updates;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        const auto id = columnText(stmt.get(), 0);
        const auto original = columnText(stmt.get(), 1);
        const auto relative = columnText(stmt.get(), 2);
        auto sha = columnText(stmt.get(), 3);
        const bool already = sqlite3_column_int(stmt.get(), 4) != 0;
        auto bytes = sqlite3_column_int64(stmt.get(), 5);
        std::filesystem::path src;
        if (!relative.empty()) {
            const auto cand = root_ / relative;
            if (std::filesystem::exists(cand)) src = cand;
        }
        if (src.empty() && !original.empty() && std::filesystem::exists(montaduo::pathFromUtf8(original))) src = montaduo::pathFromUtf8(original);
        if (src.empty()) continue;
        if (!already || sha.empty() || sha == "unknown") sha = sha256File(src);
        const auto destRel = already && !relative.empty()
            ? montaduo::pathFromUtf8(relative)
            : std::filesystem::path("media") / (sha + montaduo::pathToUtf8(src.extension()));
        const auto dest = root_ / destRel;
        if (!std::filesystem::exists(dest) || (!std::filesystem::equivalent(src, dest) && sha256File(dest) != sha)) {
            std::filesystem::create_directories(dest.parent_path());
            std::filesystem::copy_file(src, dest, std::filesystem::copy_options::overwrite_existing);
        }
        bytes = static_cast<int64_t>(std::filesystem::file_size(dest));
        updates.emplace_back(id, montaduo::pathToUtf8(destRel), sha, original, bytes);
        collected++;
    }
    stmt.reset();
    for (const auto& [id, rel, sha, original, bytes] : updates) {
        auto upd = prepare(db_.get(),
                           "UPDATE media_object SET relative_path=?, sha256=?, byte_size=?, collected=1, available=1 "
                           "WHERE media_object_id=?");
        bindText(upd.get(), 1, rel);
        bindText(upd.get(), 2, sha);
        bindInt64(upd.get(), 3, bytes);
        bindText(upd.get(), 4, id);
        check(sqlite3_step(upd.get()), db_.get(), "collect media");
    }
    tx.commit();
    return collected;
}

int ProjectStore::relinkByHash(const std::filesystem::path& searchRoot) {
    std::lock_guard lock(*mutex_);
    if (!std::filesystem::exists(searchRoot)) return 0;
    std::unordered_map<std::string, std::filesystem::path> byHash;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(searchRoot)) {
        if (!entry.is_regular_file()) continue;
        const auto ext = entry.path().extension().string();
        std::string lower = ext;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower != ".mp4" && lower != ".mov" && lower != ".mkv" && lower != ".wav" && lower != ".mp3" && lower != ".aac" &&
            lower != ".m4a" && lower != ".png" && lower != ".jpg")
            continue;
        const auto sha = sha256File(entry.path());
        if (!sha.empty()) byHash[sha] = entry.path();
    }
    Transaction tx(db_.get());
    auto stmt = prepare(db_.get(), "SELECT media_object_id, sha256, original_path, relative_path, available FROM media_object");
    std::vector<std::pair<std::string, std::string>> updates;
    while (sqlite3_step(stmt.get()) == SQLITE_ROW) {
        const auto id = columnText(stmt.get(), 0);
        const auto sha = columnText(stmt.get(), 1);
        const auto original = columnText(stmt.get(), 2);
        const auto relative = columnText(stmt.get(), 3);
        bool missing = true;
        if (!relative.empty() && std::filesystem::exists(root_ / relative)) missing = false;
        if (!original.empty() && std::filesystem::exists(montaduo::pathFromUtf8(original))) missing = false;
        if (!missing) continue;
        auto it = byHash.find(sha);
        if (it == byHash.end()) continue;
        updates.emplace_back(id, montaduo::pathToUtf8(it->second));
    }
    stmt.reset();
    for (const auto& [id, path] : updates) {
        auto upd = prepare(db_.get(), "UPDATE media_object SET original_path=?, available=1 WHERE media_object_id=?");
        bindText(upd.get(), 1, path);
        bindText(upd.get(), 2, id);
        check(sqlite3_step(upd.get()), db_.get(), "relink");
    }
    tx.commit();
    return static_cast<int>(updates.size());
}

int ProjectStore::importCanvas(const nlohmann::json& snapshot, bool refreshCurrent,
                                 const std::unordered_map<std::string, LiveMediaBinding>* liveMedia) {
    if (!snapshot.is_object() || !snapshot.contains("versions") || !snapshot["versions"].is_array()) {
        throw std::runtime_error("canvas snapshot must contain a versions array");
    }
    bool tokenPartial = false;
    if (snapshot.contains("nextPageToken") && snapshot["nextPageToken"].is_string()) {
        tokenPartial = !snapshot["nextPageToken"].get<std::string>().empty();
    }
    bool laterPage = false;
    if (snapshot.contains("page") && snapshot["page"].is_number_integer()) {
        laterPage = snapshot["page"].get<int>() > 0;
    }
    const bool partial = snapshot.value("partial", false) || tokenPartial || laterPage;
    if (refreshCurrent && partial) {
        throw std::runtime_error("partial_snapshot_cannot_refresh");
    }
    std::vector<AssetVersionRecord> records;
    records.reserve(snapshot["versions"].size());
    for (const auto& item : snapshot["versions"]) {
        AssetVersionRecord rec;
        rec.assetVersionId = item.value("assetVersionId", std::string{});
        if (rec.assetVersionId.empty()) rec.assetVersionId = item.value("id", std::string{});
        if (rec.assetVersionId.empty()) continue;
        if (item.contains("sourceNodeId")) rec.sourceNodeId = item["sourceNodeId"].get<std::string>();
        rec.alias = item.value("alias", rec.assetVersionId);
        rec.isCurrent = item.value("isCurrent", false);
        rec.shotIndex = item.contains("shotIndex") ? std::optional<int>(item["shotIndex"].get<int>()) : std::nullopt;
        if (item.contains("episodeId") && item["episodeId"].is_string()) rec.episodeId = item["episodeId"].get<std::string>();
        else if (snapshot.contains("episodeId") && snapshot["episodeId"].is_string()) rec.episodeId = snapshot["episodeId"].get<std::string>();
        if (item.contains("canvasId")) rec.canvasId = item["canvasId"].get<std::string>();
        else if (snapshot.contains("canvasId")) rec.canvasId = snapshot["canvasId"].get<std::string>();
        rec.canvasKind = snapshot.value("canvasKind", item.value("canvasKind", std::string{}));
        if (item.contains("keywords")) rec.keywords = item["keywords"].get<std::string>();
        if (item.contains("mood")) rec.mood = item["mood"].get<std::string>();
        if (item.contains("characters")) rec.characters = item["characters"].get<std::string>();
        if (item.contains("intent")) rec.intent = item["intent"].get<std::string>();
        if (item.contains("prompt")) rec.prompt = item["prompt"].get<std::string>();
        if (item.contains("mediaPath") && item["mediaPath"].is_string() && !item["mediaPath"].get<std::string>().empty()) {
            const auto mediaPath = item["mediaPath"].get<std::string>();
            const auto path = montaduo::pathFromUtf8(mediaPath);
            if (std::filesystem::exists(path) && std::filesystem::is_regular_file(path)) {
                rec.originalPath = mediaPath;
                rec.mediaObjectId = "media-" + rec.assetVersionId;
            }
        }
        records.push_back(std::move(rec));
    }
    std::vector<std::optional<AssetVersionRecord>> previousRows;
    previousRows.reserve(records.size());
    for (const auto& record : records) previousRows.push_back(getAsset(record.assetVersionId));

    {
        std::lock_guard lock(*mutex_);
        Transaction tx(db_.get());
        for (size_t i = 0; i < records.size(); ++i) {
            auto& record = records[i];
            const auto& previous = previousRows[i];
            const LiveMediaBinding* live = nullptr;
            if (liveMedia) {
                const auto it = liveMedia->find(record.assetVersionId);
                if (it != liveMedia->end()) live = &it->second;
            }
            if (previous) {
                record.alias = previous->alias;
                record.durationTicks = previous->durationTicks;
                record.timeBase = previous->timeBase;
            }
            if (live) {
                if (live->available && !live->relativePath.empty()) {
                    record.relativePath = live->relativePath;
                    if (!live->originalPath.empty()) record.originalPath = live->originalPath;
                    else if (previous && previous->originalPath) record.originalPath = previous->originalPath;
                    record.sha256 = live->sha256;
                    record.byteSize = live->byteSize;
                    record.mediaObjectId = "media-" + record.assetVersionId;
                } else if (previous && (previous->relativePath || previous->originalPath)) {
                    record.relativePath = previous->relativePath;
                    record.originalPath = previous->originalPath;
                    record.mediaObjectId = previous->mediaObjectId;
                    record.sha256 = previous->sha256;
                    record.byteSize = previous->byteSize;
                }
            } else if (previous) {
                if (previous->relativePath || !record.mediaObjectId) {
                    record.relativePath = previous->relativePath;
                    record.originalPath = previous->originalPath;
                    record.mediaObjectId = previous->mediaObjectId;
                    record.sha256 = previous->sha256;
                    record.byteSize = previous->byteSize;
                } else if (previous->originalPath == record.originalPath) {
                    record.sha256 = previous->sha256;
                    record.byteSize = previous->byteSize;
                }
            }
            upsertAssetUnlocked(db_.get(), record);
        }
        if (refreshCurrent) {
            std::unordered_set<Id> active;
            for (const auto& record : records) {
                if (record.isCurrent) active.insert(record.assetVersionId);
            }
            auto current = prepare(db_.get(),
                "SELECT a.asset_version_id FROM asset_version a JOIN source_node s ON a.source_node_id=s.source_node_id "
                "WHERE a.is_current=1 AND s.source_kind=? AND s.canvas_id=? AND s.episode_id IS ?");
            bindText(current.get(), 1, snapshot.at("canvasKind").get<std::string>());
            bindText(current.get(), 2, snapshot.at("canvasId").get<std::string>());
            if (snapshot.contains("episodeId") && snapshot["episodeId"].is_string())
                bindText(current.get(), 3, snapshot["episodeId"].get<std::string>());
            else sqlite3_bind_null(current.get(), 3);
            std::vector<Id> removed;
            while (sqlite3_step(current.get()) == SQLITE_ROW) {
                auto id = columnText(current.get(), 0);
                if (!active.contains(id)) removed.push_back(std::move(id));
            }
            auto demote = prepare(db_.get(), "UPDATE asset_version SET is_current=0 WHERE asset_version_id=?");
            for (const auto& id : removed) {
                bindText(demote.get(), 1, id);
                check(sqlite3_step(demote.get()), db_.get(), "update current canvas media");
                sqlite3_reset(demote.get());
            }
        }
        tx.commit();
    }
    return static_cast<int>(records.size());
}


nlohmann::json ProjectStore::importCanvasReport(const nlohmann::json& snapshot, bool refreshCurrent,
                                          const std::unordered_map<std::string, LiveMediaBinding>* liveMedia) {
    nlohmann::json unavailable = nlohmann::json::array();
    int missingMedia = 0;
    if (snapshot.contains("versions") && snapshot["versions"].is_array()) {
        for (const auto& item : snapshot["versions"]) {
            const auto id = item.value("assetVersionId", item.value("id", std::string{}));
            bool hasPath = item.contains("mediaPath") && item["mediaPath"].is_string() && !item["mediaPath"].get<std::string>().empty();
            bool exists = false;
            if (hasPath) {
                exists = std::filesystem::exists(montaduo::pathFromUtf8(item["mediaPath"].get<std::string>()));
            }
            if (!hasPath || !exists) {
                ++missingMedia;
                nlohmann::json row = nlohmann::json::object();
                row["assetVersionId"] = id;
                row["reason"] = !hasPath ? "missing_media_path" : "media_file_missing";
                row["alias"] = item.value("alias", id);
                if (item.contains("sourceNodeId")) row["sourceNodeId"] = item["sourceNodeId"];
                if (hasPath) row["mediaPath"] = item["mediaPath"];
                unavailable.push_back(std::move(row));
            }
        }
    }
    if (snapshot.contains("unavailable") && snapshot["unavailable"].is_array()) {
        for (const auto& u : snapshot["unavailable"]) unavailable.push_back(u);
    }
    const int imported = importCanvas(snapshot, refreshCurrent, liveMedia);
    return {{"ok", true}, {"imported", imported}, {"unavailable", unavailable}, {"missingMedia", missingMedia}};
}

int ProjectStore::seedIndex(int count, const std::string& prefix) {
    const std::vector<std::string> moods = {"紧张", "温暖", "tense", "warm", "空镜", "night"};
    const std::vector<std::string> words = {"雨夜", "对白", "closeup", "跟拍", "insert", "逆光"};
    int added = 0;
    for (int i = 1; i <= count; ++i) {
        AssetVersionRecord rec;
        rec.assetVersionId = prefix + padIndex(i);
        rec.alias = "镜头 " + std::to_string(i);
        rec.isCurrent = (i % 7 != 0);
        rec.keywords = words[static_cast<size_t>(i) % words.size()] + " " + std::to_string(i);
        rec.mood = moods[static_cast<size_t>(i) % moods.size()];
        rec.characters = (i % 5 == 0) ? "女主" : "路人";
        rec.intent = (i % 11 == 0) ? "转场留白" : "叙事推进";
        rec.shotIndex = i;
        rec.episodeId = "ep-" + padIndex((i / 200) + 1, 2);
        rec.sourceNodeId = "sn-" + rec.assetVersionId;
        upsertAsset(rec);
        added++;
    }
    return added;
}

}  // namespace montaduo::project
