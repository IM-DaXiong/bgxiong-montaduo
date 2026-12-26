#include "application/MotionProjectClient.h"
#include "application/MotionMediaCatalog.h"
#include "application/MotionCards.h"
#include <QUrl>
#include "application/MotionReferences.h"
#include "common/PathUtf8.h"
#include "project/ProjectStore.h"
#include "project/Sha256.h"

#include <QDateTime>
#include <QFileInfo>
#include <QLockFile>
#include <QProcess>
#include <QSaveFile>
#include <set>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo {
namespace {
using Json = nlohmann::json;
using Store = project::ProjectStore;
using Client = MotionProjectClient;

Json failure(const std::string& code) {
    return {{"ok",false},{"code",code},{"timelineChanged",false}};
}

// The host supplies both absolute paths. Never infer a data domain from PATH, the
// open project, agent arguments, or another running user session.
Json creator(QStringList cmd, const std::string& input = {}) {
    const QFileInfo exe(qEnvironmentVariable("BGXIONG_CREATOR_CLI"));
    const QFileInfo root(qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT"));
    if (!exe.isAbsolute() || !exe.isFile() || !root.isAbsolute() || !root.isDir())
        return failure("motion_host_unbound");
    QProcess process;
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    process.setWorkingDirectory(exe.absolutePath());
    process.start(exe.absoluteFilePath(), QStringList{"--data-root", root.absoluteFilePath(), "--json"} + cmd);
    if (!process.waitForStarted(4000)) return failure("motion_host_unavailable");
    if (!input.empty()) process.write(input.data(), qint64(input.size()));
    process.closeWriteChannel();
    if (!process.waitForFinished(30000)) {
        process.kill();
        process.waitForFinished(2000);
        return failure("motion_outcome_unknown");
    }
    auto response = Json::parse(process.readAllStandardOutput().toStdString(), nullptr, false);
    if (response.is_object() && response.contains("structuredContent"))
        response = response.at("structuredContent").get<Json>();
    if (!response.is_object()) return failure("motion_host_invalid_reply");
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        response["ok"] = false;
        if (!response.contains("code")) response["code"] = "motion_host_call_failed";
    }
    return response;
}

Json media(Store& store, const Sequence& seq) {
    project::SearchQuery query;
    query.limit = -1;
    std::vector<MotionMediaItem> items;
    for (const auto& item : store.binPage(query,Json::object())) {
        const auto& a = item.asset;
        MotionMediaItem m;
        m.assetId = a.assetVersionId;
        m.externalMediaId = a.mediaObjectId.value_or("");
        m.mediaKind = a.kindName();
        m.sourceKind = "manduoLibrary";
        m.displayName = a.alias;
        m.contentDigest = a.sha256.value_or("");
        m.width = a.width.value_or(0);
        m.height = a.height.value_or(0);
        m.durationUnits = a.frames(seq.frameRate);
        m.hasAudio = a.hasAudio;
        m.readability = "ready";
        std::error_code ec;
        if (!a.originalPath || !std::filesystem::is_regular_file(pathFromUtf8(*a.originalPath),ec)) {
            m.readability = "excluded";
            m.excludeReason = "media_offline";
        }
        if (m.contentDigest == "unknown") m.contentDigest.clear();
        items.push_back(std::move(m));
    }
    return {{"items",MotionMediaCatalog::toJsonArray(MotionMediaCatalog::filterAuthorized(items))},
            {"fps",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}}};
}

std::string externalProjectId(Store& store) {
    auto* db = store.raw();
    auto table = project::prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='motion_instance'");
    int rc = sqlite3_step(table.get());
    project::check(rc,db,"read motion instance");
    if (rc == SQLITE_DONE) return store.projectId();
    auto id = project::prepare(db,"SELECT uid FROM motion_instance WHERE id=1");
    if (sqlite3_step(id.get()) != SQLITE_ROW) throw std::runtime_error("motion_missing_instance");
    return store.projectId() + "-" + project::columnText(id.get(),0);
}

Json inventory(Store& store, const Sequence& seq, const std::string& scope) {
    std::vector<MotionReferenceRecord> refs;
    std::set<Id> found;
    bool complete = true;
    // Keep bin, removed items and undo history protected independently from
    // their visible clips. A failed read must not become an empty inventory.
    project::SearchQuery query;
    query.limit = -1;
    for (bool removed : {false,true}) {
        for (const auto& item : store.binPage(query,{{"removed",removed}})) {
            const auto& a = item.asset;
            if (!a.assetVersionId.starts_with("motion-")) continue;
            const auto origin = Json::parse(a.intent.value_or(""),nullptr,false);
            if (!origin.is_object() || !origin.contains("bundleId") || !origin["bundleId"].is_string()
                || origin["bundleId"].empty() || "motion-" + project::sha256Bytes(origin.dump()) != a.assetVersionId) {
                complete = false;
                continue;
            }
            found.insert(a.assetVersionId);
            MotionReferenceRecord r;
            r.holderKind = "manduoProject";
            r.holderId = scope + ":asset:" + a.assetVersionId;
            r.objectId = r.bundleId = origin.at("bundleId").get<std::string>();
            refs.push_back(r);
            for (const auto& track : seq.videoTracks) {
                for (const auto& clip : track.clips) {
                    if (clip.assetVersionId != a.assetVersionId) continue;
                    r.holderId = scope + ":clip:" + clip.clipId;
                    r.startFrame = clip.timeline.begin;
                    r.endFrame = clip.timeline.end;
                    refs.push_back(r);
                }
            }
        }
    }
    for (const auto& track : seq.videoTracks)
        for (const auto& clip : track.clips)
            if (clip.assetVersionId.starts_with("motion-") && !found.contains(clip.assetVersionId)) complete = false;
    auto payload = MotionReferences::toJson(MotionReferences::buildInventory(
        seq.sequenceId,refs,complete,QDateTime::currentMSecsSinceEpoch(),"manduo_incomplete_origin"));
    payload["endpointScopeId"] = scope;
    return payload;
}

// Persist only acknowledgement identity. The underlying project is the durable
// source of receipts. Rebuild from it after reconnect instead of replaying JSON,
// commands or media from a potentially stale project copy.
Json sync(Store& store, const Sequence& seq, int64_t revision, bool send, bool online) {
    const auto scope = externalProjectId(store) + ":" + seq.sequenceId;
    const auto key = project::sha256Bytes(scope + "\n" + qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT").toStdString());
    const auto ackPath = QString::fromStdString(pathToUtf8(store.root() / (".motion-" + key + ".ack")));
    QLockFile lock(ackPath + ".lock");
    if (send && !lock.tryLock(0)) return failure("motion_sync_busy");
    auto payload = inventory(store,seq,scope);
    auto stable = payload;
    stable.erase("capturedAtMs");
    const std::string id = project::sha256Bytes(key + stable.dump() + std::to_string(revision));
    QFile ack(ackPath);
    const bool confirmed = !QFileInfo(ackPath).isSymLink() && ack.open(QIODevice::ReadOnly)
                            && ack.read(65).toStdString() == id;
    ack.close();
    MotionProjectClient client;
    if (!confirmed && (!payload["references"].empty() || payload["state"] != "enumerated")) client.enqueueOfflineReceipt({id,"motion.referenceSync",payload,QDateTime::currentMSecsSinceEpoch()});
    const bool pending = !client.pendingReceipts().empty();
    Json out{{"ok",true},{"data",payload},{"receiptId",id},{"pending",pending},{"timelineChanged",false}};
    if (store.currentRevision() != revision) return failure("motion_revision_changed");
    if (!send) return out;
    if (!online) {
        out["ok"] = false;
        out["code"] = "motion_reconcile_unavailable";
        return out;
    }
    // Explicit reconciliation also checks for a host reset, even after a local ack.
    auto request = payload;
    // Keep the native receipt intact. Creator accepts only its declared envelope.
    request.erase("schemaVersion");
    request.erase("sequenceId");
    if (request.at("reason").is_null()) request.erase("reason");
    request["requestId"] = id;
    auto result = creator({"call","motion.storage.reconcile","--file","-"},request.dump());
    out["host"] = result;
    if (!result.value("ok",false) || !result.contains("data") || !result.at("data").contains("referenceRevision")
        || result["data"].value("released",0) != 0 || result["data"].value("markedUnknown",0) != 0
        || result["data"].value("addedOrRefreshed",size_t(0)) != payload["references"].size()
        || payload["state"] != "enumerated") {
        out["ok"] = false;
        out["code"] = "motion_reconcile_unconfirmed";
        return out;
    }
    if (store.currentRevision() != revision) return failure("motion_revision_changed");
    QSaveFile file(ackPath);
    if (QFileInfo(ackPath).isSymLink() || !file.open(QIODevice::WriteOnly) ||
        file.write(id.data(),qint64(id.size())) != qint64(id.size()) || !file.commit())
        return failure("motion_receipt_not_saved");
    out["pending"] = false;
    return out;
}
} // namespace

Json MotionProjectClient::request(Store& store, const Json& args) try {
    const auto requested = args.at("action").get<std::string>();
    const bool place = requested == "local.place";
    const std::string action = place ? "motion.packaging.preview" : requested;
    const auto revision = store.currentRevision();
    const auto ids = store.sequenceIds();
    if (ids.empty()) return failure("motion_missing_sequence");
    const auto seqId = args.value("sequenceId",ids.front());
    if (args.value("projectId",store.projectId()) != store.projectId()) return failure("motion_project_changed");
    if (args.value("expectedRevision",revision) != revision) return failure("motion_revision_changed");
    if (std::find(ids.begin(),ids.end(),seqId)==ids.end()) return failure("motion_sequence_changed");
    const auto seq = store.loadSequence(seqId);
    if (action == "local.media") return {{"ok",true},{"data",media(store,seq)}};
    if (action == "local.references") return sync(store,seq,revision,false,false);
    const bool readonly = qEnvironmentVariableIsSet("BGXIONG_CREATOR_READ_ONLY")
                          && qEnvironmentVariable("BGXIONG_CREATOR_READ_ONLY") != "0";
    if (action != "capabilities") {
        if (!isAllowedHostAction(action)) return failure("motion_action_denied");
        if (readonly && !readOnlyAction(action)) return failure("motion_read_only");
        if (!args.contains("projectId") || !args.contains("sequenceId") || !args.contains("expectedRevision")
            || !args.at("expectedRevision").is_number_integer()) return failure("motion_target_required");
    }
    auto catalog = creator({"tools","--domain","motion"});
    std::set<std::string> allowed;
    if (catalog.contains("tools") && catalog["tools"].is_array() && catalog.value("ok",true)) {
        for (const auto& tool : catalog["tools"]) {
            auto name = tool.at("toolId").get<std::string>();
            if (isAllowedHostAction(name) && (!readonly || (readOnlyAction(name) && !tool.value("mutates",true))))
                allowed.insert(name);
        }
    }
    if (allowed.contains("motion.packaging.media.index")) {
        bool freeze = false;
        for (const auto& tool : catalog["tools"])
            if (tool.at("toolId") == "motion.asset.freeze") freeze = true;
        if (!freeze) allowed.erase("motion.packaging.media.index");
    }
    if (action == "capabilities") {
        Json result{{"ok",true},{"projectId",store.projectId()},{"sequenceId",seqId},{"expectedRevision",revision},
                    {"readOnly",readonly},{"hostConnected",!allowed.empty()},{"actions",allowed}};
        if (allowed.empty()) result["code"] = catalog.value("code","motion_no_permitted_tools");
        return result;
    }
    auto params = args.value("params",Json::object());
    if (!params.is_object()) return failure("motion_invalid_params");
    if (store.currentRevision() != revision) return failure("motion_revision_changed");
    if (action == "motion.storage.reconcile") {
        if (!params.empty()) return failure("motion_local_inventory_only");
        return sync(store,seq,revision,true,allowed.contains(action));
    }
    if (!allowed.contains(action)) return failure("motion_tool_unavailable");
    if (action == "motion.project.open") {
        if (params.contains("identity") || params.contains("source")) return failure("motion_local_identity_only");
        params["identity"] = {{"hostKind","manduo"},{"libraryStableId","manduo"},
                              {"externalProjectUid",externalProjectId(store)},{"timelineUid",seqId}};
        params["source"] = {{"sourceKind","subtitle"},{"trackKey","captions"},
                            {"trackUid",seqId+":captions"},{"displayName","字幕"}};
    }
    if (action == "motion.packaging.plan.create" && params.value("manualPlan",Json{}).is_null())
        return failure("motion_manual_plan_required");
    if (action == "motion.packaging.media.index") {
        if (params.contains("manduoCatalog") || !params.contains("assetIds") || !params["assetIds"].is_array() || params["assetIds"].empty())
            return failure("motion_select_assets");
        const auto pid = params.at("motionProjectId").get<std::string>();
        if (!allowed.contains("motion.project.get")) return failure("motion_tool_unavailable");
        const auto current=creator({"call","motion.project.get","--file","-"},Json{{"motionProjectId",pid}}.dump());
        if (!current.value("ok",false)) return current;
        const auto& projectInfo=current.at("data").at("project");
        if (projectInfo.at("hostKind")!="manduo" || projectInfo.at("externalProjectUid")!=externalProjectId(store)
            || projectInfo.at("timelineUid")!=seqId) return failure("motion_project_changed");
        const auto local = media(store,seq);
        auto selected=Json::array();
        for (const auto& input:params["assetIds"]) {
            const auto id=input.get<std::string>();
            const auto& items=local["items"];
            const auto it=std::find_if(items.begin(),items.end(),[&](const auto& item){return item["assetId"]==id;});
            if (it==items.end() || it->at("readability")!="ready" || id.starts_with("motion-")) return failure("motion_asset_excluded");
            const auto asset=store.getAsset(id);
            if (!asset || !asset->originalPath || !asset->sha256) return failure("motion_asset_unavailable");
            if (store.currentRevision()!=revision) return failure("motion_revision_changed");
            const auto frozen=creator({"call","motion.asset.freeze","--file","-"},
                Json{{"kind",asset->kindName()},{"path",*asset->originalPath}}.dump());
            if (!frozen.value("ok",false)) return frozen;
            const auto& binding=frozen.at("data");
            if (binding.at("sha256")!=*asset->sha256) return failure("motion_asset_changed");
            Json item=*it;
            item["mediaRef"]=binding.at("mediaRef");
            selected.push_back(std::move(item));
        }
        if (!params.contains("requestId")) {
            params["requestId"]="manduo-"+project::sha256Bytes(
                Json::array({pid,seqId,revision,selected}).dump());
        }
        params["manduoCatalog"]={{"projectId",externalProjectId(store)},{"timelineId",seqId},{"items",selected}};
    }
    std::string confirmed;
    if (action == "motion.packaging.preview" || action == "motion.packaging.preflight") {
        if (params.contains("selection") || params.contains("target")) return failure("motion_local_target_only");
        int64_t end=0;
        for (const auto& track:seq.videoTracks)
            for (const auto& clip:track.clips) end=std::max(end,clip.timeline.end);
        params["target"]={{"width",seq.width},{"height",seq.height},{"timelineOriginFrame",0},{"durationFrames",end},
                          {"fps",{{"num",seq.frameRate.num},{"den",seq.frameRate.den}}},
                          {"snapshotRef",project::sha256Bytes(externalProjectId(store)+":"+seqId+":"+std::to_string(revision))}};
        if (place) {
            confirmed=params.at("confirmedBundleId").get<std::string>();
            if (confirmed.empty()) return failure("motion_confirmation_required");
            params.erase("confirmedBundleId");
        }
    }
    if (store.currentRevision()!=revision) return failure("motion_revision_changed");
    auto result = creator({"call",QString::fromStdString(action),"--file","-"},params.dump());
    if (!result.value("ok",false) || !result.contains("data"))
        return result.value("ok",false) ? failure("motion_host_invalid_reply") : result;
    if (store.currentRevision() != revision)
        return failure(readOnlyAction(action) ? "motion_revision_changed" : "motion_outcome_unknown");
    if (action == "motion.packaging.preview" && result["data"].value("status","")=="ready") {
        const auto& scenes=result["data"].at("scenes");
        if (!scenes.is_array() || scenes.empty()) return failure("motion_empty_preview");
        if (!place) {
            const auto& scene=scenes.front();
            const auto frame=scene.at("durationFrames").get<int>()/2;
            const auto path = QString::fromStdString(scene.at("framesDir").get<std::string>())
                              + QString("/frame_%1.png").arg(frame,6,10,QChar('0'));
            result["data"]["thumbnail"]=QUrl::fromLocalFile(path).toString().toStdString();
            return result;
        }
        if (confirmed!=result["data"].at("bundleId").get<std::string>()) return failure("motion_preview_changed");
        if (!allowed.contains("motion.packaging.preflight")) return failure("motion_tool_unavailable");
        params["mode"]="renderOnly";
        const auto check=creator({"call","motion.packaging.preflight","--file","-"},params.dump());
        if (!check.value("ok",false)) return check;
        if (check.at("data").value("blocked",true) || check.at("data").at("bundleId")!=confirmed)
            return failure("motion_preview_changed");
        Json ops=Json::array();
        bool added=false;
        for (const auto& scene:scenes) {
            const auto card=application::importMotionCard(store,{{"projectId",store.projectId()},
                {"sequenceId",seqId},{"expectedRevision",revision},{"bundleDir",result["data"].at("bundlePath")},
                {"sceneId",scene.at("sceneId")}});
            for (const auto& op:card.at("batch").at("operations")) {
                if (op.at("op")=="addTrack") {
                    if (added) continue;
                    added=true;
                }
                ops.push_back(op);
            }
        }
        const auto batch=batchFromJson({{"projectId",store.projectId()},{"sequenceId",seqId},{"expectedRevision",revision},
            {"requestId","motion-"+project::sha256Bytes(ops.dump()+std::to_string(revision))},{"operations",ops}});
        if (!store.preview(batch).ok) return failure("motion_preview_rejected");
        const auto edit=store.commit(batch);
        if (!edit.ok) return failure("motion_commit_rejected");
        result["timelineChanged"]=true;
        result["revision"]=edit.newRevision;
        result["undoToken"]=edit.undoToken;
        result["receiptId"]=edit.receiptId;
    } else if (place) return failure("motion_preview_pending");
    return result;
} catch (const std::exception& error) {
    if (std::string(error.what()).starts_with("motion_")) return failure(error.what());
    return failure("motion_invalid_request_or_response");
}
} // namespace manduo
