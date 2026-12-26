#include "ProjectStore.h"
#include "SourceIdentity.h"
#include "media/MediaProbe.h"
#include "Schema.h"
#include "SearchNormalize.h"
#include "Sha256.h"
#include "common/PathUtf8.h"
#include "Sqlite.h"
#include <algorithm>
#include <cctype>
#include <iomanip>
#include <fstream>
#include <chrono>
#include <sstream>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace manduo::project {
namespace {

void copyTree(const std::filesystem::path& from, const std::filesystem::path& to) {
    if (!std::filesystem::exists(from)) return;
    std::filesystem::create_directories(to);
    for (const auto& entry : std::filesystem::recursive_directory_iterator(from)) {
        if (entry.is_symlink()) throw std::runtime_error("Cannot copy linked media directory entries");
        const auto rel = entry.path().lexically_relative(from);
        const auto dest = to / rel;
        if (entry.is_directory()) {
            std::filesystem::create_directories(dest);
        } else if (entry.is_regular_file()) {
            std::filesystem::create_directories(dest.parent_path());
            std::filesystem::copy_file(entry.path(), dest);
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

static void copySnapshot(const std::filesystem::path& root_, const std::filesystem::path& source,
                         const std::filesystem::path& destination, bool media) {
    const auto dest = std::filesystem::absolute(destination);
    if (std::filesystem::exists(dest) && std::filesystem::exists(root_) &&
        std::filesystem::equivalent(dest, root_)) {
        throw std::runtime_error("saveAs destination must differ from the open project");
    }
    const auto target = dest / "project.manduo";
    const auto relative = std::filesystem::weakly_canonical(dest).lexically_relative(
        std::filesystem::weakly_canonical(root_ / "media"));
    if (!relative.empty() && *relative.begin() != "..")
        throw std::runtime_error("Cannot save inside the source media directory");
    if (media) {
        const auto cards=std::filesystem::weakly_canonical(root_/"motion-cards");
        const auto overlap=std::filesystem::weakly_canonical(dest).lexically_relative(cards);
        if ((!overlap.empty() && *overlap.begin()!="..") || std::filesystem::exists(dest/"motion-cards")
            || std::filesystem::is_symlink(root_/"motion-cards"))
            throw std::runtime_error("Cannot copy linked or overlapping motion media");
    }
    if (std::filesystem::exists(target) ||
        (std::filesystem::exists(dest / "media") && !std::filesystem::is_empty(dest / "media")))
        throw std::runtime_error("Destination already contains a project or media");
    std::filesystem::create_directories(dest);
    if (media) {
        std::filesystem::create_directories(dest / "media");
        std::filesystem::create_directories(dest / "exports");
    }
    // A private WAL reader pins a single revision. The application connection
    // and the writer mutex remain available throughout the backup.
    sqlite3* raw = nullptr;
    const int opened = sqlite3_open_v2(pathToUtf8(source).c_str(),
        &raw, SQLITE_OPEN_READONLY | SQLITE_OPEN_FULLMUTEX, nullptr);
    DbPtr reader(raw);
    check(opened,reader.get(),"open project snapshot");
    check(sqlite3_exec(reader.get(),"BEGIN; SELECT 1 FROM project LIMIT 1",nullptr,nullptr,nullptr),
          reader.get(),"pin project snapshot");
    const auto pending = dest / "project.manduo.saving";
    if (!std::filesystem::create_directory(pending))
        throw std::runtime_error("Destination has an unfinished project copy");
    const auto copy = pending / "project.manduo";
    try {
        auto output = openDb(pathToUtf8(copy));
        auto* backup = sqlite3_backup_init(output.get(),"main",reader.get(),"main");
        if (!backup) throw std::runtime_error(sqlite3_errmsg(output.get()));
        int rc;
        do { rc = sqlite3_backup_step(backup,256); } while (rc==SQLITE_OK);
        const int finished = sqlite3_backup_finish(backup);
        check(rc,output.get(),"copy project snapshot");
        check(finished,output.get(),"finish project snapshot");
        reader.reset();
        // Save-as keeps the Manduo edit history and projectId, but its motion
        // draft and reference scope must never overwrite the original's.
        if (media) {
            check(sqlite3_exec(output.get(),
                "CREATE TABLE IF NOT EXISTS motion_instance(id INTEGER PRIMARY KEY, uid TEXT NOT NULL);"
                "INSERT OR REPLACE INTO motion_instance VALUES(1,lower(hex(randomblob(16))))",
                nullptr,nullptr,nullptr),output.get(),"bind copied motion workspace");
        }
        auto verify = prepare(output.get(),"PRAGMA quick_check");
        if (sqlite3_step(verify.get())!=SQLITE_ROW || columnText(verify.get(),0)!="ok")
            throw std::runtime_error("Copied project failed integrity check");
        verify.reset();
        check(sqlite3_wal_checkpoint_v2(output.get(),nullptr,SQLITE_CHECKPOINT_TRUNCATE,nullptr,nullptr),
              output.get(),"flush project copy");
        if (!media)
            check(sqlite3_exec(output.get(),"PRAGMA journal_mode=DELETE",nullptr,nullptr,nullptr),
                  output.get(),"finalize recovery database");
        output.reset();
        if (media) {
            copyTree(root_ / "media",dest / "media");
            copyTree(root_ / "motion-cards",dest / "motion-cards");
        }
        if (std::filesystem::exists(target)) throw std::runtime_error("Project destination changed");
        std::filesystem::rename(copy,target);
    } catch (...) {
        std::error_code ec;
        std::filesystem::remove(copy,ec);
        std::filesystem::remove(pending,ec);
        throw;
    }
    std::error_code cleanup;
    std::filesystem::remove(pending,cleanup);
}

void ProjectStore::saveAs(const std::filesystem::path& destination) {
    copySnapshot(root_,root_/"project.manduo",destination,true);
}

void ProjectStore::saveRecovery(const std::filesystem::path& destination) {
    copySnapshot(root_,root_/"project.manduo",destination,false);
}

void ProjectStore::restoreRecovery(const std::filesystem::path& source, const std::filesystem::path& destination) {
    if (!std::filesystem::equivalent(source.parent_path().parent_path(),root_/".recovery") ||
        source.filename()!="project.manduo" || std::filesystem::is_symlink(source))
        throw std::runtime_error("Invalid recovery point");
    copySnapshot(root_,source,destination,true);
}

int ProjectStore::package(const std::filesystem::path& destination) {
    namespace fs = std::filesystem;
    const auto dest = fs::absolute(destination);
    if (fs::exists(dest)) throw std::runtime_error("Refusing to overwrite package");
    fs::create_directories(dest.parent_path());
    auto stage = dest.parent_path() / (".manduo-packing-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(stage)) throw std::runtime_error("Package already in progress");
    try {
        copySnapshot(root_,root_/"project.manduo",stage,false);
        fs::create_directory(stage/"media");
        fs::create_directory(stage/"exports");
        std::unordered_map<std::string,std::string> paths;
        nlohmann::json entries = nlohmann::json::array();
        {
            auto db = openDb(pathToUtf8(stage/"project.manduo"));
            Transaction tx(db.get());
            auto rows = prepare(db.get(),"SELECT media_object_id,relative_path,original_path,sha256 FROM media_object ORDER BY media_object_id");
            int rc;
            while ((rc=sqlite3_step(rows.get()))==SQLITE_ROW) {
                const auto id = columnText(rows.get(),0);
                const auto rel = pathFromUtf8(columnText(rows.get(),1));
                auto source = pathFromUtf8(columnText(rows.get(),2));
                const auto expected = columnText(rows.get(),3);
                if (!rel.empty() && !rel.has_root_path() && *rel.lexically_normal().begin()!=".." &&
                    fs::is_regular_file(root_/rel)) source=root_/rel;
                if (!fs::is_regular_file(source)) throw std::runtime_error("Package missing media: "+id);
                const auto hash = sha256File(source);
                if (expected.size()==64 && hash!=expected) throw std::runtime_error("Package changed media: "+id);
                auto [entry,added] = paths.emplace(hash,"media/"+hash+pathToUtf8(source.extension()));
                const auto& name = entry->second;
                const auto target = stage/pathFromUtf8(name);
                if (added) {
                    fs::copy_file(source,target);
                    if (sha256File(target)!=hash) throw std::runtime_error("Package changed media: "+id);
                }
                const auto bytes = static_cast<int64_t>(fs::file_size(target));
                entries.push_back({{"id",id},{"path",name},{"sha256",hash},{"bytes",bytes}});
            }
            check(rc,db.get(),"read package media");
            rows.reset();
            for (const auto& row : entries) {
                auto update=prepare(db.get(),"UPDATE media_object SET relative_path=?,original_path=NULL,sha256=?,byte_size=?,collected=1,available=1 WHERE media_object_id=?");
                bindText(update.get(),1,row.at("path").get<std::string>());
                bindText(update.get(),2,row.at("sha256").get<std::string>());
                bindInt64(update.get(),3,row.at("bytes").get<int64_t>());
                bindText(update.get(),4,row.at("id").get<std::string>());
                check(sqlite3_step(update.get()),db.get(),"package media");
            }
            tx.commit();
        }
        std::ofstream out;
        out.exceptions(std::ios::badbit | std::ios::failbit);
        out.open(stage/"manifest.json",std::ios::binary);
        out << nlohmann::json{{"format","manduo-package-1"},{"media",entries},
            {"projectSha256",sha256File(stage/"project.manduo")}}.dump(2);
        out.close();
        if (fs::exists(dest)) throw std::runtime_error("Refusing to overwrite package");
        fs::rename(stage,dest);
        return static_cast<int>(paths.size());
    } catch (...) {
        std::error_code ec;
        fs::remove_all(stage,ec);
        throw;
    }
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
        if (src.empty() && !original.empty() && std::filesystem::exists(manduo::pathFromUtf8(original))) src = manduo::pathFromUtf8(original);
        if (src.empty()) continue;
        if (!already || sha.empty() || sha == "unknown") sha = sha256File(src);
        const auto destRel = already && !relative.empty()
            ? manduo::pathFromUtf8(relative)
            : std::filesystem::path("media") / (sha + manduo::pathToUtf8(src.extension()));
        const auto dest = root_ / destRel;
        if (!std::filesystem::exists(dest) || (!std::filesystem::equivalent(src, dest) && sha256File(dest) != sha)) {
            std::filesystem::create_directories(dest.parent_path());
            std::filesystem::copy_file(src, dest, std::filesystem::copy_options::overwrite_existing);
        }
        bytes = static_cast<int64_t>(std::filesystem::file_size(dest));
        updates.emplace_back(id, manduo::pathToUtf8(destRel), sha, original, bytes);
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
    if (!std::filesystem::is_directory(searchRoot)) return 0;
    struct Offline { std::string id, hash, original, relative; int64_t size; };
    std::vector<Offline> records;
    {
        std::lock_guard lock(*mutex_);
        auto rows=prepare(db_.get(),"SELECT media_object_id,sha256,original_path,relative_path,byte_size FROM media_object WHERE length(sha256)=64");
        while (sqlite3_step(rows.get())==SQLITE_ROW)
            records.push_back({columnText(rows.get(),0),columnText(rows.get(),1),columnText(rows.get(),2),
                               columnText(rows.get(),3),sqlite3_column_int64(rows.get(),4)});
    }
    auto offline=[&](const Offline& r) {
        return (r.original.empty() || !std::filesystem::is_regular_file(pathFromUtf8(r.original))) &&
            (r.relative.empty() || !std::filesystem::is_regular_file(root_/pathFromUtf8(r.relative)));
    };
    std::erase_if(records,[&](const auto& record){return !offline(record);});
    if (records.empty()) return 0;
    std::unordered_set<int64_t> sizes;
    std::unordered_set<std::string> hashes;
    for (const auto& r:records) { sizes.insert(r.size); hashes.insert(r.hash); }
    std::unordered_map<std::string,std::filesystem::path> candidates;
    for (const auto& entry:std::filesystem::recursive_directory_iterator(searchRoot,
            std::filesystem::directory_options::skip_permission_denied)) {
        if (entry.is_symlink() || !entry.is_regular_file()) continue;
        if (!sizes.contains(0) && !sizes.contains(int64_t(entry.file_size()))) continue;
        auto hash=sha256File(entry.path());
        if (!hashes.contains(hash)) continue;
        auto& path=candidates[hash];
        if (path.empty() || entry.path()<path) path=std::filesystem::absolute(entry.path());
    }
    // Never relink on a file name alone. Identical content also preserves stream identity.
    std::vector<Offline> confirmed;
    for (const auto& r:records) {
        auto it=candidates.find(r.hash);
        if (it==candidates.end() || !offline(r) || sha256File(it->second)!=r.hash) continue;
        confirmed.push_back(r);
    }
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
    int count=0;
    for (const auto& r:confirmed) {
        auto upd=prepare(db_.get(),"UPDATE media_object SET original_path=?,available=1 WHERE media_object_id=? AND sha256=? "
            "AND coalesce(original_path,'')=? AND coalesce(relative_path,'')=?");
        bindText(upd.get(),1,pathToUtf8(candidates.at(r.hash)));
        bindText(upd.get(),2,r.id);
        bindText(upd.get(),3,r.hash);
        bindText(upd.get(),4,r.original);
        bindText(upd.get(),5,r.relative);
        check(sqlite3_step(upd.get()),db_.get(),"relink");
        count+=sqlite3_changes(db_.get());
    }
    tx.commit();
    return count;
}

namespace {

bool isHex64Lower(const std::string& s) {
    if (s.size() != 64) return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool containsSensitiveSecret(const std::string& s) {
    if (s.empty()) return false;
    static const char* kPatterns[] = {
        "Bearer ", "Authorization:", "-----BEGIN ", "sk-proj-", "ghp_", "xoxb-", "AKIA"
    };
    for (const char* pat : kPatterns) {
        if (s.find(pat) != std::string::npos) return true;
    }
    // Reject Windows/POSIX raw absolute disk paths inside metadata strings
    if (s.size() >= 3 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':' && (s[2] == '\\' || s[2] == '/'))
        return true;
    if (s.find("C:\\Users\\") != std::string::npos || s.find("D:\\00Dev\\") != std::string::npos ||
        s.find("/Users/") != std::string::npos || s.find("/home/") != std::string::npos)
        return true;
    return false;
}

void rejectSensitiveJson(const nlohmann::json& v, const std::string& path) {
    if (v.is_string()) {
        if (containsSensitiveSecret(v.get_ref<const std::string&>())) {
            throw std::runtime_error("metadata_disclosure_violation at " + path);
        }
    } else if (v.is_array()) {
        for (size_t i = 0; i < v.size(); ++i) rejectSensitiveJson(v[i], path + "[" + std::to_string(i) + "]");
    } else if (v.is_object()) {
        for (auto it = v.begin(); it != v.end(); ++it) {
            rejectSensitiveJson(it.value(), path + "." + it.key());
        }
    }
}

void checkClosedKeys(const nlohmann::json& obj, const std::unordered_set<std::string>& allowed, const std::string& name) {
    if (!obj.is_object()) throw std::runtime_error(name + " must be an object");
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!allowed.count(it.key())) {
            throw std::runtime_error("unknown field '" + it.key() + "' in " + name);
        }
    }
}

void validateContextBlocks(const nlohmann::json& s) {
    bool hasNewBlock = s.contains("episodeContext") && !s["episodeContext"].is_null();
    if (s.contains("versions") && s["versions"].is_array()) {
        for (const auto& v : s["versions"]) {
            if (!v.is_object()) continue;
            if ((v.contains("intentContext") && !v["intentContext"].is_null()) ||
                (v.contains("generationRecord") && !v["generationRecord"].is_null()) ||
                (v.contains("draft") && !v["draft"].is_null())) {
                hasNewBlock = true;
                break;
            }
        }
    }
    const bool hasCtxVer = s.contains("contextSchemaVersion") && !s["contextSchemaVersion"].is_null();
    if (!hasNewBlock && !hasCtxVer) return;
    if (!hasCtxVer || !s["contextSchemaVersion"].is_number_integer() || s["contextSchemaVersion"].get<int>() != 1) {
        throw std::runtime_error("invalid_context_schema_version: contextSchemaVersion must be 1");
    }
    if (!s.contains("metadataDigest") || !s["metadataDigest"].is_string() ||
        !isHex64Lower(s["metadataDigest"].get<std::string>())) {
        throw std::runtime_error("invalid_metadata_digest: 64-char lowercase hex metadataDigest required");
    }
    if (s.contains("episodeContext") && !s["episodeContext"].is_null()) {
        static const std::unordered_set<std::string> kEpKeys = {
            "storyId","storyName","storyDescription","episodeId","episodeTitle","episodeOrder",
            "episodeSummary","episodeScript","scriptSourceDigest","scenes","characters","dialogue",
            "episodeSlots","redacted"
        };
        const auto& ep = s["episodeContext"];
        checkClosedKeys(ep, kEpKeys, "episodeContext");
        if (!ep.contains("storyId") || !ep["storyId"].is_string() || ep["storyId"].get<std::string>().empty() ||
            !ep.contains("episodeId") || !ep["episodeId"].is_string() || ep["episodeId"].get<std::string>().empty()) {
            throw std::runtime_error("episodeContext requires non-empty storyId and episodeId");
        }
        if (s.contains("episodeId") && s["episodeId"].is_string() && !s["episodeId"].get<std::string>().empty() &&
            s["episodeId"].get<std::string>() != ep["episodeId"].get<std::string>()) {
            throw std::runtime_error("episodeContext.episodeId does not match snapshot episodeId");
        }
        rejectSensitiveJson(ep, "episodeContext");
    }
    static const std::unordered_set<std::string> kIntentKeys = {
        "planArtifactId","sourceRevision","sourceDigest","episode","scene","shot","synopsis",
        "characters","location","cameraMove","keywords","mood","role","rhythmNotes","dialogueNotes","redacted"
    };
    static const std::unordered_set<std::string> kGenKeys = {
        "taskId","provider","model","workflow","workflowVersion","seed","prompt","negativePrompt",
        "promptChannels","referenceIds","disclosedParams","createdAt","evidenceSource","redacted"
    };
    static const std::unordered_set<std::string> kDraftKeys = {
        "prompt","negativePrompt","promptChannels","source","redacted"
    };
    if (s.contains("versions") && s["versions"].is_array()) {
        for (const auto& v : s["versions"]) {
            if (!v.is_object()) continue;
            if (v.contains("intentContext") && !v["intentContext"].is_null()) {
                checkClosedKeys(v["intentContext"], kIntentKeys, "intentContext");
                rejectSensitiveJson(v["intentContext"], "versions.intentContext");
            }
            if (v.contains("generationRecord") && !v["generationRecord"].is_null()) {
                checkClosedKeys(v["generationRecord"], kGenKeys, "generationRecord");
                rejectSensitiveJson(v["generationRecord"], "versions.generationRecord");
            }
            if (v.contains("draft") && !v["draft"].is_null()) {
                checkClosedKeys(v["draft"], kDraftKeys, "draft");
                rejectSensitiveJson(v["draft"], "versions.draft");
            }
        }
    }
    const auto expected = computeMetadataDigest(s);
    if (expected != s["metadataDigest"].get<std::string>()) {
        throw std::runtime_error("metadata_digest_mismatch");
    }
}

}  // namespace

void validateCanvas(const nlohmann::json& s, bool live) {
    validateContextBlocks(s);
    using Json = nlohmann::json;
    auto require=[](bool ok){ if (!ok) throw std::runtime_error("invalid_canvas_snapshot"); };
    auto text=[&](const Json& v){
        require(v.is_string());
        auto value=v.get<std::string>();
        require(value.find_first_not_of(" \t\r\n")!=std::string::npos && value.find('\0')==std::string::npos);
        return value;
    };
    auto positive=[&](const Json& v, int64_t limit=9007199254740991LL){
        require(v.is_number_integer() && v>0 && v<=limit);
    };
    require(s.is_object() && s.at("versions").is_array());
    if (s.contains("schemaVersion")) require(s.at("schemaVersion").is_number_integer());
    else require(!live);
    const int version=s.value("schemaVersion",1);
    require(version==1 || version==2);
    if (version==1) {
        for (auto key:{"versions","unavailable"}) if (s.contains(key))
            for (const auto& v:s.at(key)) require(!v.contains("mediaKind"));
        return;
    }
    const auto project=text(s.at("projectId"));
    require(project.size()==64 && project.find_first_not_of("0123456789abcdef")==std::string::npos);
    text(s.at("name")); text(s.at("canvasId"));
    if (s.at("canvasKind")=="segment") text(s.at("episodeId"));
    else require(s.at("canvasKind")=="free" && s.at("episodeId").is_null());
    if (live) require(s.at("partial")==false && (!s.contains("page") || s.at("page")==0)
        && (!s.contains("nextPageToken") || s.at("nextPageToken").is_null() || s.at("nextPageToken")==""));
    std::unordered_set<std::string> ids,current;
    for (const std::string group:{"versions","unavailable"}) {
        require(s.at(group).is_array());
        for (const auto& row:s.at(group)) {
            auto id=text(row.at("assetVersionId"));
            require(id.size()<=128 && id.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-")==std::string::npos && ids.insert(id).second);
            auto node=text(row.at("sourceNodeId"));
            require(row.at("alias").is_string() && row.at("isCurrent").is_boolean());
            if (row.at("isCurrent")==true) require(current.insert(node).second);
            const auto kind=text(row.at("mediaKind"));
            require(kind=="audio" || kind=="video" || kind=="image");
            for (auto key:{"canvasKind","canvasId","episodeId"})
                if (row.contains(key)) require(row.at(key)==s.at(key));
            if (group=="unavailable") { text(row.at("reason")); continue; }
            require(!row.contains("available") || row.at("available")==true);
            const auto path=text(row.at("mediaPath"));
            require(path.rfind("\\\\",0)!=0 && path.rfind("//",0)!=0 && path.find("://")==std::string::npos
                && manduo::pathFromUtf8(path).is_absolute());
            require(row.at("hasAudio").is_boolean());
            if (kind=="image") require(row.at("durationPts").is_null() && row.at("timeBase").is_null() && row.at("hasAudio")==false);
            else {
                positive(row.at("durationPts"));
                const auto& tb=row.at("timeBase");
                require(tb.is_object() && tb.size()==2);
                positive(tb.at("num")); positive(tb.at("den"));
            }
            if (kind=="audio") require(row.at("width").is_null() && row.at("height").is_null() && row.at("hasAudio")==true);
            else {positive(row.at("width"),INT_MAX);positive(row.at("height"),INT_MAX);}
            for (auto key:{"audioSampleRate","audioChannels"}) {
                if (kind=="image") require(!row.contains(key));
                if (kind=="audio" || row.contains(key)) positive(row.at(key),INT_MAX);
            }
        }
    }
}

int ProjectStore::importCanvas(const nlohmann::json& snapshot, bool refreshCurrent,
        const std::unordered_map<std::string, LiveMediaBinding>* liveMedia, CanvasImportResult* result) {
    return importCanvas(snapshot, refreshCurrent, liveMedia, result, false);
}

nlohmann::json ProjectStore::importCanvasReport(const nlohmann::json& snapshot, bool refreshCurrent,
        const std::unordered_map<std::string, LiveMediaBinding>* liveMedia) {
    return importCanvasReport(snapshot, refreshCurrent, liveMedia, false);
}

int ProjectStore::importCanvas(const nlohmann::json& snapshot, bool refreshCurrent,
                                 const std::unordered_map<std::string, LiveMediaBinding>* liveMedia, CanvasImportResult* result,
                                 bool boundProjectMedia) {
    if (boundProjectMedia && (!liveMedia || refreshCurrent || !snapshot.contains("schemaVersion")))
        throw std::runtime_error("invalid_project_media_binding");
    validateCanvas(snapshot, liveMedia != nullptr && !boundProjectMedia);
    const bool mixed=snapshot.value("schemaVersion",1)==2;
    const auto hostProject=snapshot.value("projectId",std::string{});
    CanvasImportResult stats;
    std::unordered_set<Id> protectedNodes;
    if (mixed) for (const auto& row:snapshot.at("unavailable")) {
        if (row.at("isCurrent")==true) protectedNodes.insert(row.at("sourceNodeId").get<Id>());
        stats.issue(row.at("assetVersionId"),row.at("mediaKind"),row.at("reason"));
    }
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
        if (item.contains("playOrder") && item["playOrder"].is_number_integer()) rec.playOrder = item["playOrder"].get<int>();
        if (item.contains("stage") && item["stage"].is_string()) rec.stage = item["stage"].get<std::string>();
        if (item.contains("intentContext") && item["intentContext"].is_object()) rec.intentContextJson = item["intentContext"];
        if (item.contains("generationRecord") && item["generationRecord"].is_object()) rec.generationRecordJson = item["generationRecord"];
        if (item.contains("draft") && item["draft"].is_object()) rec.draftJson = item["draft"].dump();
        if (rec.sourceNodeId) {
            // The V1 contract only carries videos. Never expose a version key as a title.
            const auto begin=rec.alias.find_first_not_of(" \t\r\n");
            if (begin==std::string::npos || rec.alias==rec.assetVersionId) {
                const auto type=item.value("mediaKind",std::string{"video"});
                rec.alias=type=="image" ? "图片" : type=="audio" ? "音频" : "视频";
            } else rec.alias=rec.alias.substr(begin,rec.alias.find_last_not_of(" \t\r\n")-begin+1);
        }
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
            const auto path = manduo::pathFromUtf8(mediaPath);
            if (std::filesystem::exists(path) && std::filesystem::is_regular_file(path)) {
                rec.originalPath = mediaPath;
                rec.mediaObjectId = "media-" + rec.assetVersionId;
            }
        }
        if (mixed) {
            auto type=item.at("mediaKind").get<std::string>();
            rec.kind=type=="audio" ? MediaKind::Audio : type=="image" ? MediaKind::Image : MediaKind::Video;
            rec.hasAudio=item.at("hasAudio").get<bool>();
            if (rec.kind!=MediaKind::Image) {
                rec.durationTicks=item.at("durationPts").get<int64_t>();
                rec.timeBase=Rational::reduced(item.at("timeBase").at("num").get<int64_t>(),item.at("timeBase").at("den").get<int64_t>());
            }
            if (rec.kind!=MediaKind::Audio) {rec.width=item.at("width").get<int>();rec.height=item.at("height").get<int>();}
            if (item.contains("audioSampleRate")) rec.sampleRate=item.at("audioSampleRate").get<int>();
            if (item.contains("audioChannels")) rec.channels=item.at("audioChannels").get<int>();
            if (!rec.originalPath || (liveMedia && (!liveMedia->count(rec.assetVersionId) || !liveMedia->at(rec.assetVersionId).available))) {
                stats.issue(rec.assetVersionId,type,"media_file_missing");
                if (rec.isCurrent) protectedNodes.insert(*rec.sourceNodeId);
                continue;
            }
            const auto path=manduo::pathFromUtf8(*rec.originalPath);
            const auto knownPre = getAsset(rec.assetVersionId);
            if (liveMedia && knownPre && knownPre->sha256 && !liveMedia->at(rec.assetVersionId).sha256.empty() &&
                *knownPre->sha256 == liveMedia->at(rec.assetVersionId).sha256 &&
                knownPre->byteSize && *knownPre->byteSize == liveMedia->at(rec.assetVersionId).byteSize) {
                rec.sha256 = liveMedia->at(rec.assetVersionId).sha256;
            } else {
                rec.sha256 = sha256File(path);
            }
            if (rec.sha256->empty() || (liveMedia && *rec.sha256!=liveMedia->at(rec.assetVersionId).sha256)) {
                stats.issue(rec.assetVersionId,type,"source_changed");
                if (rec.isCurrent) protectedNodes.insert(*rec.sourceNodeId);
                continue;
            }
            // A title-only replay has the same verified bytes and kind. Scope and
            // version conflicts are still checked inside the write transaction.
            const auto known=getAsset(rec.assetVersionId);
            if (known && known->sourceNodeId==rec.sourceNodeId && known->kind==rec.kind && known->sha256==rec.sha256) {
                records.push_back(std::move(rec));
                continue;
            }
#ifdef MANDUO_MEDIA_PROBE
            const auto info = media::probeLocal(path);
            rec.sourceIdentity=sourceIdentity(info,path);
            const bool picture = info.still, audio = info.audio && !info.video, video = info.video;
            const bool readable = info.frames>0;
#else
            std::ifstream file(path,std::ios::binary);
            const bool readable = bool(file);
            char header[16]{};
            file.read(header,sizeof(header));
            const std::string_view h(header,sizeof(header));
            const bool picture=h.starts_with("\x89PNG\r\n\x1a\n") || h.starts_with("\xff\xd8\xff");
            const bool audio=(h.starts_with("RIFF") && h.substr(8,4)=="WAVE") || h.starts_with("ID3")
                || (static_cast<unsigned char>(header[0])==255 && (header[1]&0xe0)==0xe0 && !picture);
            const bool video=h.substr(4,4)=="ftyp" || h.starts_with("\x1a\x45\xdf\xa3") || h.substr(8,4)=="AVI ";
#endif
            if (!readable || !(picture || audio || video) || picture!=(type=="image") || audio!=(type=="audio")) {
                stats.issue(rec.assetVersionId,type,!(picture||audio||video) ? "probe_failed" : "media_kind_mismatch");
                if (rec.isCurrent) protectedNodes.insert(*rec.sourceNodeId);
                continue;
            }
        }
#ifdef MANDUO_MEDIA_PROBE
        if (!mixed && rec.originalPath) {
            const auto info = media::probeLocal(pathFromUtf8(*rec.originalPath));
            if (info.frames>0) {
                rec.sourceIdentity=sourceIdentity(info,pathFromUtf8(*rec.originalPath));
                rec.sha256=sha256File(pathFromUtf8(*rec.originalPath));
                rec.kind = info.still ? MediaKind::Image : info.video ? MediaKind::Video : MediaKind::Audio;
                rec.durationTicks = info.duration;
                rec.timeBase = info.timeBase;
                rec.hasAudio = info.audio;
                if (info.audio) { rec.channels=info.channels; rec.sampleRate=info.sampleRate; }
                if (info.width>0) { rec.width=info.width; rec.height=info.height; }
            }
        }
#endif
        records.push_back(std::move(rec));
    }
    int accepted=0;
    if (snapshot.contains("contextSchemaVersion") && snapshot["contextSchemaVersion"].is_number_integer()) {
        stats.contextSchemaVersion = snapshot["contextSchemaVersion"].get<int>();
    }
    if (snapshot.contains("metadataDigest") && snapshot["metadataDigest"].is_string()) {
        stats.metadataDigest = snapshot["metadataDigest"].get<std::string>();
    }
    if (snapshot.contains("episodeContext") && snapshot["episodeContext"].is_object()) {
        const auto& ep = snapshot["episodeContext"];
        EpisodeContextRecord ctx;
        ctx.sourceProjectId = snapshot.value("projectId", projectId_);
        ctx.canvasKind = snapshot.value("canvasKind", std::string{"segment"});
        ctx.canvasId = snapshot.value("canvasId", std::string{"default"});
        ctx.episodeId = ep.value("episodeId", std::string{});
        ctx.storyId = ep.value("storyId", std::string{});
        auto optS = [&](const char* k) -> std::optional<std::string> {
            if (ep.contains(k) && ep[k].is_string()) return ep[k].get<std::string>();
            return std::nullopt;
        };
        ctx.storyName = optS("storyName");
        ctx.storyDescription = optS("storyDescription");
        ctx.episodeTitle = optS("episodeTitle");
        if (ep.contains("episodeOrder") && ep["episodeOrder"].is_number_integer()) ctx.episodeOrder = ep["episodeOrder"].get<int>();
        ctx.episodeSummary = optS("episodeSummary");
        ctx.episodeScript = optS("episodeScript");
        ctx.scriptSourceDigest = optS("scriptSourceDigest");
        if (ep.contains("scenes") && ep["scenes"].is_array()) ctx.scenes = ep["scenes"];
        if (ep.contains("characters") && ep["characters"].is_array()) ctx.characters = ep["characters"];
        if (ep.contains("dialogue") && ep["dialogue"].is_array()) ctx.dialogue = ep["dialogue"];
        if (ep.contains("episodeSlots") && ep["episodeSlots"].is_array()) ctx.episodeSlots = ep["episodeSlots"];
        ctx.redacted = ep.value("redacted", false);
        ctx.metadataDigest = stats.metadataDigest.empty() ? computeMetadataDigest(snapshot) : stats.metadataDigest;
        stats.contextId = upsertEpisodeContext(ctx);
        for (auto& r : records) r.contextId = stats.contextId;
    }
    {
        std::lock_guard lock(*mutex_);
        Transaction tx(db_.get());
        std::vector<std::optional<AssetVersionRecord>> previousRows;
        std::unordered_set<Id> skip;
        std::unordered_set<Id> replace;
        for (const auto& r:records) {
            previousRows.push_back(getAssetUnlocked(r.assetVersionId));
            const auto& old=previousRows.back();
            if (old && old->sourceNodeId!=r.sourceNodeId) throw std::runtime_error("canvas_scope_conflict");
            if (r.sourceNodeId) {
                auto owner=prepare(db_.get(),"SELECT 1 FROM source_node WHERE source_node_id=? AND NOT "
                    "(source_kind IS ? AND canvas_id IS ? AND episode_id IS ? AND (host_project_id IS NULL OR host_project_id=?))");
                bindText(owner.get(),1,*r.sourceNodeId);
                bindText(owner.get(),2,r.canvasKind.empty() ? "local" : r.canvasKind);
                bindTextOrNull(owner.get(),3,r.canvasId);bindTextOrNull(owner.get(),4,r.episodeId);
                bindText(owner.get(),5,hostProject);
                const auto rc=sqlite3_step(owner.get());
                check(rc,db_.get(),"check canvas scope");
                if (rc==SQLITE_ROW) throw std::runtime_error("canvas_scope_conflict");
            }
            if (!old) continue;
            const auto* live=liveMedia && liveMedia->count(r.assetVersionId)?&liveMedia->at(r.assetVersionId):nullptr;
            const bool managed=live && live->replaceUnreferenced;
            const bool conflict=mixed ? (old->kind && old->kind!=r.kind) || old->sha256!=r.sha256
                : (old->kind && old->kind!=MediaKind::Video) || (managed && old->sha256!=live->sha256);
            if (conflict) {
                // Only managed live sync may refresh changed source bytes in place.
                // Edited versions and analysis remain bound to the original media.
                if (managed && old->kind==r.kind && (mixed || r.kind==MediaKind::Video)) {
                    auto refs=prepare(db_.get(),"SELECT 1 FROM clip WHERE asset_version_id=?1 "
                        "UNION ALL SELECT 1 FROM analysis WHERE asset_version_id=?1 LIMIT 1");
                    bindText(refs.get(),1,r.assetVersionId);
                    const auto rc=sqlite3_step(refs.get());
                    check(rc,db_.get(),"check media references");
                    if (rc==SQLITE_DONE) {
                        replace.insert(r.assetVersionId);
                        continue;
                    }
                }
                stats.issue(r.assetVersionId,r.kindName(),"version_content_conflict");
                skip.insert(r.assetVersionId);
                if (r.isCurrent && r.sourceNodeId) protectedNodes.insert(*r.sourceNodeId);
            }
        }
        for (size_t i = 0; i < records.size(); ++i) {
            auto& record = records[i];
            const auto& previous = previousRows[i];
            if (skip.count(record.assetVersionId)) {record.isCurrent=false;continue;}
            if (partial || (record.sourceNodeId && protectedNodes.count(*record.sourceNodeId)))
                record.isCurrent=previous && previous->isCurrent;
            // Capture the host title before preserving the editable alias. Current wins over history.
            if (!partial && record.sourceNodeId && !protectedNodes.count(*record.sourceNodeId)) {
                auto title=prepare(db_.get(),"INSERT INTO canvas_title(node_id,title,normalized) VALUES(?,?,?) "
                    "ON CONFLICT(node_id) DO UPDATE SET title=excluded.title,normalized=excluded.normalized "
                    "WHERE ? AND title<>excluded.title");
                bindText(title.get(),1,*record.sourceNodeId);
                bindText(title.get(),2,record.alias);
                bindText(title.get(),3,normalizeText(record.alias));
                bindInt64(title.get(),4,record.isCurrent);
                check(sqlite3_step(title.get()),db_.get(),"sync canvas title");
                auto origin=prepare(db_.get(),"INSERT OR IGNORE INTO canvas_import_alias(version_id,original) VALUES(?,?)");
                bindText(origin.get(),1,record.assetVersionId);
                bindText(origin.get(),2,record.alias);
                check(sqlite3_step(origin.get()),db_.get(),"remember imported alias");
            }
            ++accepted;
            stats.acceptedVersionIds.push_back(record.assetVersionId);
            if (previous) {
                ++stats.unchanged;
                if (record.isCurrent!=previous->isCurrent) ++stats.availabilityChanges;
            } else ++stats.added;
            const LiveMediaBinding* live = nullptr;
            if (liveMedia) {
                const auto it = liveMedia->find(record.assetVersionId);
                if (it != liveMedia->end()) live = &it->second;
            }
            if (previous) {
                record.alias = previous->alias;
                if (!mixed) {
                    if (!record.kind) {
                        record.durationTicks = previous->durationTicks;
                        record.timeBase = previous->timeBase;
                        record.width=previous->width; record.height=previous->height;
                    }
                    if (previous->kind && !replace.count(record.assetVersionId)) {
                        auto keep=prepare(db_.get(),"UPDATE asset_version SET is_current=? WHERE asset_version_id=?");
                        bindInt64(keep.get(),1,record.isCurrent);bindText(keep.get(),2,record.assetVersionId);
                        check(sqlite3_step(keep.get()),db_.get(),"legacy current");
                        continue;
                    }
                }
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
        if (!hostProject.empty()) {
            auto claim=prepare(db_.get(),"UPDATE source_node SET host_project_id=? WHERE source_node_id=? AND host_project_id IS NULL");
            for (const auto& record:records) {
                if (!record.sourceNodeId || skip.count(record.assetVersionId)) continue;
                bindText(claim.get(),1,hostProject);
                bindText(claim.get(),2,*record.sourceNodeId);
                check(sqlite3_step(claim.get()),db_.get(),"bind canvas project");
                sqlite3_reset(claim.get());
            }
        }
        if (refreshCurrent) {
            std::unordered_set<Id> active;
            for (const auto& record : records) {
                if (record.isCurrent) active.insert(record.assetVersionId);
            }
            auto current = prepare(db_.get(),
                "SELECT a.asset_version_id,a.source_node_id,i.kind FROM asset_version a JOIN source_node s ON a.source_node_id=s.source_node_id "
                "LEFT JOIN asset_media_info i ON i.asset_version_id=a.asset_version_id "
                "WHERE a.is_current=1 AND s.source_kind=? AND s.canvas_id=? AND s.episode_id IS ? "
                "AND (s.host_project_id IS NULL OR s.host_project_id=?)");
            bindText(current.get(), 1, snapshot.at("canvasKind").get<std::string>());
            bindText(current.get(), 2, snapshot.at("canvasId").get<std::string>());
            if (snapshot.contains("episodeId") && snapshot["episodeId"].is_string())
                bindText(current.get(), 3, snapshot["episodeId"].get<std::string>());
            else sqlite3_bind_null(current.get(), 3);
            bindText(current.get(), 4, hostProject);
            std::vector<Id> removed;
            while (sqlite3_step(current.get()) == SQLITE_ROW) {
                auto id = columnText(current.get(), 0);
                if (protectedNodes.count(columnText(current.get(),1))) continue;
                if (!mixed && sqlite3_column_type(current.get(),2)!=SQLITE_NULL && columnText(current.get(),2)!="video") continue;
                if (!active.contains(id)) removed.push_back(std::move(id));
            }
            auto demote = prepare(db_.get(), "UPDATE asset_version SET is_current=0 WHERE asset_version_id=?");
            stats.availabilityChanges+=static_cast<int>(removed.size());
            for (const auto& id : removed) {
                bindText(demote.get(), 1, id);
                check(sqlite3_step(demote.get()), db_.get(), "update current canvas media");
                sqlite3_reset(demote.get());
            }
        }
        tx.commit();
    }
    if (result) *result=std::move(stats);
    return accepted;
}


nlohmann::json ProjectStore::importCanvasReport(const nlohmann::json& snapshot, bool refreshCurrent,
                                          const std::unordered_map<std::string, LiveMediaBinding>* liveMedia,
                                          bool boundProjectMedia) {
    if (boundProjectMedia && (!liveMedia || refreshCurrent || !snapshot.contains("schemaVersion")))
        throw std::runtime_error("invalid_project_media_binding");
    validateCanvas(snapshot, liveMedia != nullptr && !boundProjectMedia);
    nlohmann::json unavailable = nlohmann::json::array();
    int missingMedia = 0;
    if (snapshot.contains("versions") && snapshot["versions"].is_array()) {
        for (const auto& item : snapshot["versions"]) {
            const auto id = item.value("assetVersionId", item.value("id", std::string{}));
            bool hasPath = item.contains("mediaPath") && item["mediaPath"].is_string() && !item["mediaPath"].get<std::string>().empty();
            bool exists = false;
            if (hasPath) {
                exists = std::filesystem::exists(manduo::pathFromUtf8(item["mediaPath"].get<std::string>()));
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
    CanvasImportResult stats;
    const int imported = importCanvas(snapshot, refreshCurrent, liveMedia, &stats, boundProjectMedia);
    nlohmann::json out = {{"ok", true}, {"imported", imported}, {"unavailable", unavailable}, {"missingMedia", missingMedia},
        {"added",stats.added},{"unchanged",stats.unchanged},{"availabilityChanges",stats.availabilityChanges},{"issues",stats.issues},
        {"acceptedVersionIds", stats.acceptedVersionIds}};
    if (stats.contextSchemaVersion > 0) out["contextSchemaVersion"] = stats.contextSchemaVersion;
    if (!stats.metadataDigest.empty()) out["metadataDigest"] = stats.metadataDigest;
    if (!stats.contextId.empty()) out["contextId"] = stats.contextId;
    return out;
}

int ProjectStore::seedIndex(int count, const std::string& prefix) {
    const std::vector<std::string> moods = {"紧张", "温暖", "tense", "warm", "空镜", "night"};
    const std::vector<std::string> words = {"雨夜", "对白", "closeup", "跟拍", "insert", "逆光"};
    int added = 0;
    std::lock_guard lock(*mutex_);
    Transaction tx(db_.get());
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
        upsertAssetUnlocked(db_.get(),rec);
        added++;
    }
    tx.commit();
    return added;
}

}  // namespace manduo::project
