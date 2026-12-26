#include "EditRevert.h"
#include "project/Sha256.h"
#include "common/PathUtf8.h"
#include <map>
#include <set>

namespace manduo::application {
using J=nlohmann::json;
using namespace project;
namespace {
bool available(sqlite3* db) {
    auto stmt=prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='edit_detail'");
    const int rc=sqlite3_step(stmt.get());
    check(rc,db,"read edit history");
    return rc==SQLITE_ROW;
}

// Stable identities instead of array indices allow unrelated later clips to survive.
J flatten(const Sequence& seq) {
    J doc=toJson(seq), out=J::object();
    for(auto kind:{"videoTracks","audioTracks"}) for(auto& track:doc.at(kind)) {
        for(auto& clip:track.at("clips")) {
            auto id=clip.at("clipId").get<Id>();
            out["clip/"+id]=std::move(clip);
        }
        track.erase("clips");
        auto id=track.at("trackId").get<Id>();
        out["track/"+id]=std::move(track);
    }
    out["captions"]=doc.at("captions");
    for(const auto& m:seq.markers) out["marker/"+std::to_string(m.frame)]=m.name;
    return out;
}

J difference(const J& before,const J& after) {
    J deltas=J::array();
    for(const auto& [k,v]:before.items()) {
        auto i=after.find(k);
        if(i==after.end() || v!=*i) deltas.push_back({{"key",k},{"before",v},{"after",i==after.end()?J(nullptr):*i}});
    }
    for(const auto& [k,v]:after.items()) if(!before.contains(k))
        deltas.push_back({{"key",k},{"before",nullptr},{"after",v}});
    return deltas;
}

// Store only changed clips. Serializing every unchanged transform for every
// insert becomes prohibitive on a long sequence.
J operationDelta(const Sequence& before,const Sequence& after) {
    std::map<Id,const Clip*> old;
    auto metadata=[](const Sequence& seq) {
        Sequence copy=seq;
        for(auto* tracks:{&copy.videoTracks,&copy.audioTracks})
            for(auto& t:*tracks) t.clips.clear();
        return flatten(copy);
    };
    J delta=difference(metadata(before),metadata(after));
    for(auto* tracks:{&before.videoTracks,&before.audioTracks})
        for(auto& t:*tracks) for(auto& c:t.clips) old.emplace(c.clipId,&c);
    for(auto* tracks:{&after.videoTracks,&after.audioTracks})
        for(auto& t:*tracks) for(auto& c:t.clips) {
            const auto it=old.find(c.clipId);
            if(it==old.end() || *it->second!=c)
                delta.push_back({{"key","clip/"+c.clipId},{"before",it==old.end()?J(nullptr):toJson(*it->second)},{"after",toJson(c)}});
            if(it!=old.end()) old.erase(it);
        }
    for(auto& [id,c]:old)
        delta.push_back({{"key","clip/"+id},{"before",toJson(*c)},{"after",nullptr}});
    return delta;
}

Sequence unflatten(const Sequence& original,const J& flat) {
    J doc=toJson(original);
    doc["captions"]=flat.at("captions");
    doc["markers"]=J::array();
    std::map<std::string,J> tracks;
    std::map<int64_t,std::string> markers;
    for(const auto& [key,v]:flat.items()) {
        if(key.starts_with("track/")) {
            tracks[key.substr(6)]=v;
            tracks[key.substr(6)]["clips"]=J::array();
        }
        if(key.starts_with("marker/")) markers.emplace(std::stoll(key.substr(7)),v.get<std::string>());
    }
    for(auto& [frame,name]:markers) doc["markers"].push_back(Marker{frame,name});
    for(const auto& [key,v]:flat.items()) if(key.starts_with("clip/")) {
        auto it=tracks.find(v.at("trackId").get<Id>());
        if(it==tracks.end()) throw std::runtime_error("track_missing");
        it->second.at("clips").push_back(v);
    }
    for(auto kind:{"video","audio"}) {
        std::string name=std::string(kind)+"Tracks";
        auto& list=doc[name]=J::array();
        for(auto& [id,t]:tracks) if(t.at("kind")==kind) list.push_back(t);
        std::sort(list.begin(),list.end(),[](const J& a,const J& b){return a.at("index")<b.at("index");});
        for(size_t i=1;i<list.size();++i) if(list[i].at("index")==list[i-1].at("index"))
            throw std::runtime_error("track_order_changed");
    }
    auto out=sequenceFromJson(doc);
    for(auto* list:{&out.videoTracks,&out.audioTracks}) for(auto& track:*list) {
        sortClips(track);
        int64_t end=0;
        for(const auto& c:track.clips) {
            if(c.timeline.begin<end || c.timeline.empty()) throw std::runtime_error("occupied/"+track.trackId);
            end=c.timeline.end;
        }
    }
    return out;
}

J summary(const J& delta) {
    J items=J::array();
    for(const auto& d:delta) {
        const auto& a=d.at("after");
        const auto& b=d.at("before");
        const auto object=d.at("key").get<std::string>();
        J item={{"object",object},{"action",a.is_null()?"delete":b.is_null()?"add":"modify"}};
        if(object.starts_with("marker/")) {
            item["frame"]=std::stoll(object.substr(7));
            if(b.is_string()) item["beforeName"]=b;
            if(a.is_string()) item["afterName"]=a;
        }
        for(auto key:{"before","after"}) {
            const auto& value=d.at(key);
            if(value.contains("timeline")) {
                item[key]=value.at("timeline");
                item[key]["trackId"]=value.at("trackId");
            }
        }
        items.push_back(std::move(item));
    }
    return items;
}

// Reinsertions must still refer to the version that was removed, including
// after relink or collection. Hash only restored media, outside the write lock.
std::string sourceDigest(sqlite3* db,const Id& id,bool verify) {
    auto st=prepare(db,"SELECT m.sha256,m.relative_path,m.original_path FROM asset_version a "
                       "JOIN media_object m USING(media_object_id) WHERE a.asset_version_id=?");
    bindText(st.get(),1,id);
    const int rc=sqlite3_step(st.get());
    check(rc,db,"lookup original media");
    if(rc!=SQLITE_ROW) return {};
    auto sha=columnText(st.get(),0);
    if(!verify || sha.size()!=64) return sha;
    namespace fs=std::filesystem;
    const auto root=pathFromUtf8(sqlite3_db_filename(db,"main")).parent_path();
    auto rel=pathFromUtf8(columnText(st.get(),1));
    auto path=pathFromUtf8(columnText(st.get(),2));
    std::error_code ec;
    if(!rel.empty() && !rel.has_root_path() && *rel.lexically_normal().begin()!=".." && fs::is_regular_file(root/rel,ec))
        path=root/rel;
    if(path.empty() || !fs::is_regular_file(path,ec) || sha256File(path)!=sha) return {};
    return sha;
}

ApplyOutcome compensate(sqlite3* db,const Sequence& current,const EditBatch& batch,J* detail) {
    ApplyOutcome result;
    try {
        if(!available(db)) throw std::runtime_error("no_evidence");
        auto target=J::parse(*batch.revertTarget);
        auto flat=flatten(current);
        auto start=flat;
        std::map<Id,std::string> restoredDigests;
        bool run=target.contains("targetRunId");
        auto stmt=prepare(db,run ?
            "SELECT delta FROM edit_detail WHERE sequence_id=? AND run_id=? ORDER BY revision DESC,step DESC":
            "SELECT delta FROM edit_detail WHERE sequence_id=? AND request_id=? AND (?3=-1 OR step=?3) ORDER BY step DESC");
        bindText(stmt.get(),1,batch.sequenceId);
        bindText(stmt.get(),2,target.at(run?"targetRunId":"targetRequestId").get<Id>());
        if(!run) bindInt64(stmt.get(),3,target.value("step",-1));
        int rc;
        while((rc=sqlite3_step(stmt.get()))==SQLITE_ROW) {
            auto delta=J::parse(columnText(stmt.get(),0));
            for(const auto& d:delta) {
                auto k=d.at("key").get<std::string>();
                if(flat.value(k,J(nullptr))!=d.at("after")) throw std::runtime_error(k);
                for(auto key:{"before","after"}) {
                    const auto& v=d.at(key);
                    if(!v.contains("clipId")) continue;
                    auto t=flat.find("track/"+v.at("trackId").get<Id>());
                    if(t!=flat.end() && t->at("locked").get<bool>()) throw std::runtime_error("locked/"+k);
                    for(auto group:{"linkGroupId","groupId"}) if(v.contains(group)) {
                        for(auto& [other,x]:flat.items()) if(other!=k && x.contains(group) && x.at(group)==v.at(group)) {
                            if(!std::any_of(delta.begin(),delta.end(),[&](const J& p){return p.at("key")==other;}) &&
                               (d.at("before").is_null() || d.at("after").is_null()))
                                throw std::runtime_error("dependent/"+other);
                        }
                    }
                }
                if(d.at("before").contains("assetVersionId")) {
                    const auto id=d.at("before").at("assetVersionId").get<Id>();
                    if(d.at("after").is_null() || d.at("after").at("assetVersionId")!=id)
                        restoredDigests[k]=d.value("sourceSha256","");
                }
                if(d.at("before").is_null()) flat.erase(k);
                else flat[k]=d.at("before");
            }
        }
        check(rc,db,"read edit detail");
        if(flat==start) throw std::runtime_error("no_effect_or_missing_evidence");
        result.sequence=unflatten(current,flat);
        const auto diff=difference(start,flat);
        std::map<Id,std::string> verified;
        for(auto& d:diff) {
            AppliedChange change{};
            change.op="revertEdit";
            for(auto key:{"before","after"}) {
                auto& v=d.at(key);
                if(!v.contains("timeline")) continue;
                change.clipId=v.at("clipId").get<Id>(); change.trackId=v.at("trackId").get<Id>();
                if(std::string_view(key)=="before") change.before=rangeFromJson(v.at("timeline"));
                else {
                    change.after=rangeFromJson(v.at("timeline"));
                    const auto id=v.at("assetVersionId").get<Id>();
                    if(d.at("before").is_null() || d.at("before").at("assetVersionId")!=id) {
                        if(!verified.contains(id)) verified[id]=sourceDigest(db,id,true);
                        if(verified[id].size()!=64 || restoredDigests[d.at("key").get<std::string>()]!=verified[id])
                            throw std::runtime_error("source_changed/"+id);
                    }
                    auto asset=prepare(db,"SELECT 1 FROM asset_version WHERE asset_version_id=?");
                    bindText(asset.get(),1,v.at("assetVersionId").get<Id>());
                    if(sqlite3_step(asset.get())!=SQLITE_ROW) throw std::runtime_error("missing_version/"+change.clipId);
                }
            }
            result.changes.push_back(std::move(change));
        }
        if(detail) detail->push_back({{"op","revertEdit"},{"delta",diff}});
        result.ok=true;
    } catch(const std::exception& e) {
        result.error={-1,"revert_conflict",e.what()};
    }
    return result;
}
}

ApplyOutcome applyForStore(sqlite3* db,const Sequence& seq,const EditBatch& batch,J* detail) {
    if(batch.revertTarget) return compensate(db,seq,batch,detail);
    if(!detail) return applyBatch(seq,batch.operations);
    ApplyOutcome all;
    all.sequence=seq;
    for(int i=0;i<int(batch.operations.size());++i) {
        const auto& command=batch.operations[i];
        auto step=applyCommand(all.sequence,command,i);
        if(!step.ok) return step;
        J delta=operationDelta(all.sequence,step.sequence);
        detail->push_back({{"op",commandToJson(command).at("op")},{"delta",std::move(delta)}});
        all.sequence=std::move(step.sequence);
        all.changes.insert(all.changes.end(),step.changes.begin(),step.changes.end());
        all.newClipIds.insert(all.newClipIds.end(),step.newClipIds.begin(),step.newClipIds.end());
    }
    all.ok=true;
    return all;
}

void recordEditDetail(sqlite3* db,const EditBatch& batch,int64_t rev,const J& detail) {
    check(sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS edit_detail("
        "request_id TEXT NOT NULL,step INTEGER NOT NULL,revision INTEGER NOT NULL,sequence_id TEXT NOT NULL,"
        "run_id TEXT,op TEXT NOT NULL,reason TEXT,delta TEXT NOT NULL,PRIMARY KEY(request_id,step));"
        "CREATE INDEX IF NOT EXISTS edit_detail_revision ON edit_detail(sequence_id,revision,step);",
        nullptr,nullptr,nullptr),db,"edit detail schema");
    auto st=prepare(db,"INSERT INTO edit_detail(request_id,step,revision,sequence_id,run_id,op,reason,delta) VALUES(?,?,?,?,?,?,?,?)");
    int i=0;
    for(const auto& d:detail) {
        sqlite3_reset(st.get());
        bindText(st.get(),1,batch.requestId); bindInt64(st.get(),2,i++);
        bindInt64(st.get(),3,rev); bindText(st.get(),4,batch.sequenceId);
        bindTextOrNull(st.get(),5,batch.runId); bindText(st.get(),6,d.at("op").get<std::string>());
        auto delta=d.at("delta");
        for(auto& item:delta) if(item.at("before").contains("assetVersionId")) {
            const auto id=item.at("before").at("assetVersionId").get<Id>();
            if(item.at("after").is_null() || item.at("after").at("assetVersionId")!=id)
                item["sourceSha256"]=sourceDigest(db,id,false);
        }
        bindTextOrNull(st.get(),7,batch.reason); bindText(st.get(),8,delta.dump());
        check(sqlite3_step(st.get()),db,"insert edit detail");
    }
}

J editHistorySchema() {
    return J::parse(R"({"type":"object","properties":{"sequenceId":{"type":"string"},"limit":{"type":"integer","minimum":1,"maximum":100},"offset":{"type":"integer","minimum":0}},"additionalProperties":false})");
}
J revertEditSchema() {
    return J::parse(R"({"type":"object","properties":{"sequenceId":{"type":"string"},"targetRequestId":{"type":"string","minLength":1},"targetRunId":{"type":"string","minLength":1},"step":{"type":"integer","minimum":0},"mode":{"enum":["preview","commit"]},"expectedRevision":{"type":"integer","minimum":0},"requestId":{"type":"string","minLength":1},"previewRef":{"type":"string"}},"required":["mode","expectedRevision","requestId"],"oneOf":[{"required":["targetRequestId"]},{"required":["targetRunId"],"not":{"required":["step"]}}],"if":{"properties":{"mode":{"const":"commit"}}},"then":{"required":["previewRef"]},"additionalProperties":false})");
}
J editHistory(ProjectStore& store,const J& args) {
    auto seq=args.value("sequenceId","seq-1");
    const int limit=args.value("limit",50), offset=args.value("offset",0);
    if(limit<1 || limit>100 || offset<0) throw std::runtime_error("invalid_page");
    J rows=J::array();
    const auto revision=store.currentRevision();
    if(available(store.raw())) {
        auto st=prepare(store.raw(),"SELECT request_id,step,revision,run_id,op,reason,delta FROM edit_detail WHERE sequence_id=? ORDER BY revision DESC,step DESC LIMIT ? OFFSET ?");
        bindText(st.get(),1,seq); bindInt64(st.get(),2,limit); bindInt64(st.get(),3,offset);
        int rc;
        while((rc=sqlite3_step(st.get()))==SQLITE_ROW) {
            auto col=[&](int n){return columnText(st.get(),n);};
            rows.push_back({{"requestId",col(0)},{"step",sqlite3_column_int(st.get(),1)},
                {"revision",sqlite3_column_int64(st.get(),2)},{"runId",col(3)},{"op",col(4)},
                {"reason",col(5)},{"changes",summary(J::parse(col(6)))}});
        }
        check(rc,store.raw(),"list edits");
    }
    return {{"ok",true},{"revision",revision},{"items",rows},{"offset",offset}};
}

J revertEdit(ProjectStore& store,const J& args) {
    auto target=args.value("targetRequestId",""),run=args.value("targetRunId","");
    auto mode=args.at("mode").get<std::string>();
    EditBatch batch;
    batch.projectId=store.projectId(); batch.sequenceId=args.value("sequenceId","seq-1");
    batch.requestId=args.at("requestId").get<Id>();
    batch.expectedRevision=args.at("expectedRevision").get<int64_t>();
    if(target.empty()==run.empty() || batch.requestId.empty() || (mode!="preview" && mode!="commit") ||
       (args.contains("step") && (target.empty() || !args.at("step").is_number_integer() || args.at("step").get<int>()<0)))
        return {{"ok",false},{"code","invalid_arguments"}};
    J key=run.empty()?J{{"targetRequestId",target}}:J{{"targetRunId",run}};
    if(args.contains("step")) key["step"]=args.at("step");
    batch.revertTarget=key.dump();
    const auto ref=sha256Bytes(J::array({pathToUtf8(store.root()),batch.projectId,batch.sequenceId,batch.expectedRevision,batch.requestId,key}).dump());
    if(mode=="preview") {
        J detail=J::array();
        auto r=store.preview(batch,nullptr,&detail);
        if(!r.ok) return {{"ok",false},{"code",r.error?r.error->code:"revert_conflict"},{"message",r.error?r.error->message:"revert_conflict"}};
        J changes=J::array();for(const auto& c:r.changes) changes.push_back(changeToJson(c));
        return {{"ok",true},{"previewRef",ref},{"revision",r.unchangedRevision},{"changes",changes},
                {"affected",summary(detail.at(0).at("delta"))}};
    }
    if(args.value("previewRef","")!=ref) return {{"ok",false},{"code","preview_mismatch"}};
    auto r=store.commit(batch);
    if(!r.ok) return {{"ok",false},{"code",r.error?r.error->code:"revert_conflict"},{"message",r.error?r.error->message:"revert_conflict"}};
    return {{"ok",true},{"revision",r.newRevision},{"receiptId",r.receiptId},{"undoToken",r.undoToken}};
}
}
