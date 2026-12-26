#include "SfxAttach.h"
#include "RoughCutRun.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include "project/JsonCodec.h"
#include <chrono>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <regex>

namespace manduo::application {
namespace {
namespace fs=std::filesystem;
using namespace project;
using J=nlohmann::json;
J fail(const std::string& code) { return {{"ok",false},{"error",{{"code",code},{"message",code}}}}; }
J readJson(const fs::path& p) {
    if (!fs::is_regular_file(fs::symlink_status(p)) || fs::file_size(p)>65536) throw std::runtime_error("invalid");
    return J::parse(std::ifstream(p,std::ios::binary));
}
fs::path registry() {
#ifdef _WIN32
    const auto* p=_wgetenv(L"LOCALAPPDATA");
#else
    const auto* p=std::getenv("HOME");
#endif
    if (!p) throw std::runtime_error("no local data");
    return fs::path(p)/"BGXiong"/"sound-orders";
}
bool safe(const std::string& id) {
    return !id.empty() && id.size()<=96 && id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==std::string::npos;
}
int64_t nowMs(){
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}
bool live(const J& m) {
    const auto grant=readJson(pathFromUtf8(m.at("grant").get<std::string>()));
    return grant.at("actor")==m.at("actor") && grant.at("account")==m.at("account") &&
           grant.at("task")==m.at("task") && grant.at("project")==m.at("project") &&
           grant.at("stopped")==false && grant.at("expiresAt").get<int64_t>()>nowMs();
}
// The host hands over a normalized 48 kHz stereo WAV. Probe the RIFF chunks, not the filename.
int64_t samples(const fs::path& file,std::streamoff* offset=nullptr) {
    std::ifstream in(file,std::ios::binary);
    auto word=[&]()->uint32_t{
        unsigned char b[4]{};
        if(!in.read(reinterpret_cast<char*>(b),4))throw std::runtime_error("wav");
        return b[0]+(uint32_t(b[1])<<8)+(uint32_t(b[2])<<16)+(uint32_t(b[3])<<24);
    };
    const auto size=fs::file_size(file);
    if(size>240000000 || word()!=0x46464952 || word()+8ull!=size || word()!=0x45564157)return 0;
    bool fmt=false;
    while(in && uint64_t(in.tellg())+8<=size){
        auto id=word(), n=word();
        auto next=uint64_t(in.tellg())+n;
        if(next>size)return 0;
        if(id==0x20746d66 && n>=16)fmt=word()==0x20001 && word()==48000 && word()==192000 && word()==0x100004;
        if(id==0x61746164){
            if(offset)*offset=in.tellg();
            return fmt && n%4==0?n/4:0;
        }
        in.seekg(static_cast<std::streamoff>(next+(n%2)));
    }
    return 0;
}
// Only a heard, localized impact is eligible. Work on the normalized stereo
// source, using the mono fold-down also used to verify the exported mix.
J measureImpact(const fs::path& file,int64_t in,int64_t out,int64_t seed) {
    std::streamoff offset{};
    if(seed<in || seed>=out || in<0 || out>samples(file,&offset))return fail("anchor_outside");
    const auto start=std::max(in,seed-4800), end=std::min(out,seed+4801);
    std::ifstream stream(file,std::ios::binary);
    stream.seekg(offset+start*4);
    std::vector<unsigned char> data((end-start)*4);
    if(!stream.read(reinterpret_cast<char*>(data.data()),data.size()))return fail("invalid_audio");
    auto pcm=[&](size_t i){
        const int v=data[i]+256*data[i+1];
        return v<32768?v:v-65536;
    };
    std::vector<int> amplitude(end-start);
    int peak=0,local=0;
    for(auto i=start;i<end;++i){
        const size_t p=(i-start)*4;
        const int v=std::abs(pcm(p)+pcm(p+2));
        amplitude[i-start]=v;
        peak=std::max(peak,v);
        if(std::abs(i-seed)<=480)local=std::max(local,v);
    }
    if(peak<64 || local*2<peak)return fail("impact_unconfirmed");
    int64_t first=end,last=start;
    for(auto i=start;i<end;++i)if(amplitude[i-start]*10>=peak*9){
        first=std::min(first,i);
        last=i;
    }
    // Do not bridge separate events across a quiet interval.
    int quiet=0;
    for(auto i=std::min(first,seed);i<=std::max(last,seed);++i){
        quiet=amplitude[i-start]*20<peak?quiet+1:0;
        if(quiet>=576)return fail("ambiguous_impact");
    }
    return {{"ok",true},{"seedSample",seed},{"firstSample",first},{"lastSample",last},
            {"centerSample",first+(last-first)/2}};
}

bool coversImpact(J& impact,int64_t in,int64_t out,int64_t offset,int64_t n,int64_t den){
    const auto first=impact.at("firstSample").get<int64_t>(),last=impact.at("lastSample").get<int64_t>();
    const auto worst=std::max(std::abs((first-in)*n-offset*den),std::abs((last-in)*n-offset*den));
    impact["maxErrorFrames"]=double(worst)/double(den);
    return first>=in && last<out && worst<den;
}

// A constant 1x map selects the existing sub-frame PCM reader. Plain MLT
// playlist cuts round source-in to a whole frame. Never ripple adjacent clips.
J sampleReader(const std::string& id){
    J key={{"source",0.0},{"speed",1.0},{"preset","linear"},{"lastPreset","linear"}};
    return {{"op","setSpeedCurve"},{"clipId",id},{"durationMode","keep"},
            {"speed",{{"durationMode","keep"},{"preservePitch",false},{"keys",J::array({key})}}}};
}
bool hasTable(sqlite3* db) {
    auto s=prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='sfx_placement'");
    return sqlite3_step(s.get())==SQLITE_ROW;
}
bool registered(sqlite3* db,const std::string& seq,const std::string& track,const std::string& clip,const std::string& asset){
    if (!hasTable(db))return false;
    auto s=prepare(db,"SELECT 1 FROM sfx_placement WHERE sequence_id=? AND track_id=? AND (?='' OR (clip_id=? AND asset_id=?))");
    bindText(s.get(),1,seq);bindText(s.get(),2,track);bindText(s.get(),3,clip);bindText(s.get(),4,clip);bindText(s.get(),5,asset);
    return sqlite3_step(s.get())==SQLITE_ROW;
}
// Only shots overlapping this placement affect its review. Keep user edits intact.
std::string shotDigest(const Sequence& seq,int64_t begin,int64_t end){
    J shots=J::array();
    for(const auto& track:seq.videoTracks)for(const auto& clip:track.clips)
        if(clip.timeline.begin<end && begin<clip.timeline.end)shots.push_back(toJson(clip));
    return sha256Bytes(shots.dump());
}
J place(Session& session,const J& args){
    auto& store=session.store();
    auto db=store.raw();
    for(const auto* key:{"cueFrame","expectedRevision","sourceInMs","sourceOutMs","sourceAnchorMs","sourceAnchorSample","fadeInFrames","fadeOutFrames"}){
        if(args.contains(key) && !args.at(key).is_number_integer())return fail("invalid_attach");
    }
    if(args.contains("sourceAnchorMs") && args.contains("sourceAnchorSample"))return fail("invalid_attach");
    const auto mode=args.at("mode").get<std::string>();
    auto ref=args.at("assetRef").get<std::string>();
    auto req=args.at("requestId").get<std::string>();
    if(!safe(req) || !std::regex_match(ref,std::regex("asset_[a-f0-9]{64}")) || (mode!="preview" && mode!="commit"))return fail("invalid_attach");
    const auto ticket=registry()/(ref+".json");
    const auto m=readJson(ticket);
    if(sha256File(ticket)!=ref.substr(6))return fail("invalid_handoff");
    const auto& project=m.at("project");
    const auto root=fs::canonical(store.root());
    const auto seqId=args.at("sequenceId").get<std::string>();
    const auto run=args.value("runId","");
    if(args.at("projectRef")!=project.at("projectRef") || args.at("projectId")!=store.projectId() ||
       project.at("projectId")!=store.projectId() || project.at("sequenceId")!=seqId ||
       !fs::equivalent(root,pathFromUtf8(project.at("root").get<std::string>())) ||
       run!=m.value("runId",""))return fail("sfx_scope_denied");
    if(session.boundRunId().value_or("")!=run || session.boundSequenceId().value_or(seqId)!=seqId)return fail("managed_write_refused");
    J params=args;
    params.erase("mode");params.erase("previewRef");
    const auto proof=sha256Bytes(params.dump()+"|"+m.at("nonce").get<std::string>());
    const auto preview="sfx_preview_"+proof;
    if(mode=="commit" && args.value("previewRef","")!=preview)return fail("stale_preview");
    const auto rid="sfx-"+sha256Bytes(m.at("task").dump()+req);
    if(mode=="commit" && hasTable(db)){
        auto old=prepare(db,"SELECT s.proof,s.details,b.receipt FROM sfx_placement s JOIN edit_batch b ON b.request_id=s.request_id WHERE s.request_id=?");
        bindText(old.get(),1,rid);
        if(sqlite3_step(old.get())==SQLITE_ROW){
            if(columnText(old.get(),0)!=proof)return fail("request_payload_conflict");
            auto out=J::parse(columnText(old.get(),1));
            out.update(J::parse(columnText(old.get(),2)));
            out["reused"]=true;
            return out;
        }
    }
    if(!live(m))return fail("sfx_grant_stopped");
    RoughCutRun runs(store);
    const auto active=runs.activeForSequence(seqId);
    if(active ? (run!=active->runId || !runs.isWritable(run)) : !run.empty())return fail("managed_write_refused");
    const auto seq=store.loadSequence(seqId);
    if(args.at("expectedRevision")!=seq.revision)return fail("revision_conflict");
    const auto sha=m.at("sha256").get<std::string>();
    if(!std::regex_match(sha,std::regex("[a-f0-9]{64}")))return fail("invalid_handoff");
    const auto src=root/".sfx-staging"/(sha+".wav");
    if(fs::canonical(src)!=src || !fs::is_regular_file(src) || sha256File(src)!=sha)return fail("media_changed");
    const auto length=samples(src);
    if(length<=0 || length>48000*600 || fs::file_size(src)!=m.at("bytes"))return fail("invalid_audio");
    int64_t in=args.value("sourceInMs",int64_t{0}),out=args.value("sourceOutMs",int64_t{-1});
    int64_t cue=args.at("cueFrame").get<int64_t>();
    if(in<0 || in>600000 || out>600000 || out< -1 || cue<0 || cue>1000000000)return fail("source_range");
    in*=48;out=out<0?length:out*48;
    if(in>=out || out>length)return fail("source_range");
    const int64_t n=seq.frameRate.num,den=seq.frameRate.den*48000LL;
    if(n<=0 || den<=0)return fail("invalid_rate");
    const bool anchored=args.contains("sourceAnchorMs") || args.contains("sourceAnchorSample");
    const auto ms=args.value("sourceAnchorMs",int64_t{0});
    if(ms<0 || ms>600000)return fail("source_range");
    auto anchor=args.value("sourceAnchorSample",ms*48);
    J impact;
    if(args.value("alignImpact",false)){
        if(!anchored)return fail("impact_anchor_required");
        impact=measureImpact(src,in,out,anchor);
        if(!impact.at("ok").get<bool>())return impact;
        anchor=impact.at("centerSample").get<int64_t>();
    }
    auto begin=cue;
    if(anchored){
        if(anchor<in || anchor>=out)return fail("anchor_outside");
        int64_t frames=(anchor-in)*n/den;
        if(args.value("lockSourceIn",false))frames=((anchor-in)*n+den/2)/den;
        else {
            frames=std::min<int64_t>(frames,cue);
            in=anchor-(frames*den+n/2)/n;
        }
        begin=cue-frames;
    }
    if(begin<0)return fail("before_start");
    int64_t last=0;
    for(const auto& track:seq.videoTracks)for(const auto& clip:track.clips)last=std::max(last,clip.timeline.end);
    int64_t frames=(out-in)*n/den;
    if(args.value("lockSourceOut",false) && (out-in)*n%den!=0)return fail("locked_end_not_aligned");
    if(last && begin+frames>last){
        if(args.value("lockSourceOut",false))return fail("after_end");
        frames=last-begin;
    }
    if(frames<1)return fail("short_audio");
    out=in+(frames*den+n/2)/n;
    if(anchored && anchor>=out)return fail("anchor_outside");
    if(!impact.is_null() && !coversImpact(impact,in,out,cue-begin,n,den))return fail("ambiguous_impact");
    auto track=args.value("trackId","A_sfx");
    const auto replace=args.value("replaceClipId","");
    if(!safe(track) || track.rfind("A_sfx",0)!=0)return fail("invalid_track");
    for(int i=1;;++i){
        const auto* existing=findTrack(seq,track);
        if(!existing){if(!replace.empty())return fail("replace_target_missing");break;}
        if(existing->locked)return fail("track_locked");
        if(existing->kind!=TrackKind::Audio || !registered(db,seqId,track,"",""))return fail("track_not_sfx");
        bool overlap=false,found=false;
        for(const auto& c:existing->clips){
            if(c.clipId==replace){found=registered(db,seqId,track,replace,c.assetVersionId);continue;}
            if(c.timeline.begin<begin+frames && c.timeline.end>begin)overlap=true;
        }
        if(!replace.empty()&&!found)return fail("replace_target_missing");
        if(!overlap)break;
        if(args.contains("trackId") || !replace.empty() || i>128)return fail("track_occupied");
        track="A_sfx_"+std::to_string(i+1);
    }
    const auto asset="sfx-a-"+sha,clip="sfx-c-"+proof.substr(0,32);
    const auto relative="media/"+asset+".wav";
    const auto dest=root/relative;
    if(fs::weakly_canonical(dest)!=dest)return fail("unsafe_media");
    const auto gain=args.value("gainDb",-6.0);
    const int fadeIn=args.value("fadeInFrames",0),fadeOut=args.value("fadeOutFrames",0);
    if(!std::isfinite(gain) || fadeIn<0 || fadeOut<0 || int64_t(fadeIn)+fadeOut>frames)return fail("invalid_audio_params");
    J ops=J::array();
    if(!findTrack(seq,track))ops.push_back({{"op","addTrack"},{"trackId",track},{"kind","audio"}});
    if(!replace.empty())ops.push_back({{"op","deleteClip"},{"clipId",replace}});
    const J tb={{"num",1},{"den",48000}};
    ops.push_back({{"op","insertClip"},{"trackId",track},{"clipId",clip},{"assetVersionId",asset},
        {"timeline",{{"begin",begin},{"end",begin+frames}}},{"sourceStart",{{"pts",in},{"timeBase",tb}}},{"sourceEnd",{{"pts",out},{"timeBase",tb}}}});
    ops.push_back({{"op","setAudioParams"},{"clipId",clip},{"audio",{{"gainDb",gain},{"fadeInFrames",fadeIn},{"fadeOutFrames",fadeOut},{"muted",false}}}});
    if(!impact.is_null())ops.push_back(sampleReader(clip));
    J raw={{"projectId",store.projectId()},{"sequenceId",seqId},{"requestId",rid},{"expectedRevision",seq.revision},{"operations",ops}};
    if(!run.empty())raw["runId"]=run;
    const auto batch=batchFromJson(raw);
    J details={{"ok",true},{"previewRef",preview},{"assetVersionId",asset},{"clipId",clip},{"trackId",track},
        {"begin",begin},{"end",begin+frames},{"sourceInSample",in},{"sourceOutSample",out},{"gainDb",gain},
        {"anchorErrorFrames",anchored?J(double(begin-cue)+double((anchor-in)*n)/double(den)):J(nullptr)}};
    if(!impact.is_null())details["impact"]=impact;
    details["shotDigest"]=shotDigest(seq,begin,begin+frames);
    SoundInsertion plan;
    plan.proof=proof;
    auto& a=plan.asset;
    a.assetVersionId=asset;a.mediaObjectId="media-"+asset;a.alias="Sound "+sha.substr(0,8);
    a.relativePath=relative;a.sha256=sha;a.byteSize=static_cast<int64_t>(fs::file_size(src));
    a.kind=MediaKind::Audio;a.hasAudio=true;a.sampleRate=48000;a.channels=2;a.durationTicks=length;a.timeBase={1,48000};
    auto checked=store.preview(batch,&plan);
    if(!checked.ok)return fail(checked.error?checked.error->code:"invalid_batch");
    if(mode=="preview"){details["revision"]=seq.revision;return details;}
    bool created=false,staged=false;
    const auto temp=dest.parent_path()/(proof+".part");
    plan.discardNewMedia=[&]() noexcept {
        std::error_code ec;
        if(staged) fs::remove(temp,ec);
        if(created) fs::remove(dest,ec);
    };
    plan.checkBeforeCommit=[&](){
        if(!live(m) || sha256File(ticket)!=ref.substr(6))throw std::runtime_error("stopped");
    };
    plan.stage=[&](sqlite3* sql){
        if(!live(m) || sha256File(ticket)!=ref.substr(6) || fs::canonical(src)!=src || fs::weakly_canonical(dest)!=dest)throw std::runtime_error("stopped");
        fs::create_directories(dest.parent_path());
        if(!fs::exists(dest)){
            staged=fs::copy_file(src,temp);
            if(!staged || sha256File(temp)!=sha)throw std::runtime_error("changed");
            fs::rename(temp,dest);
            staged=false;
            created=true;
        }
        if(sha256File(dest)!=sha || sha256File(src)!=sha)throw std::runtime_error("changed");
        check(sqlite3_exec(sql,"CREATE TABLE IF NOT EXISTS sfx_placement(request_id TEXT PRIMARY KEY,proof TEXT NOT NULL,sequence_id TEXT,track_id TEXT,clip_id TEXT,asset_id TEXT,details TEXT,task_ref TEXT,revision INTEGER,order_ref TEXT)",nullptr,nullptr,nullptr),sql,"sound receipt");
        auto stmt=prepare(sql,"INSERT INTO sfx_placement VALUES(?,?,?,?,?,?,?,?,?,?)");
        int i=1;
        for(const auto& v:{rid,proof,seqId,track,clip,asset,details.dump(),m.at("task").at("taskRef").get<std::string>()})bindText(stmt.get(),i++,v);
        bindInt64(stmt.get(),9,seq.revision+1);
        bindText(stmt.get(),10,m.at("orderRef").get<std::string>());
        check(sqlite3_step(stmt.get()),sql,"place sound");
    };
    const auto result=store.commit(batch,&plan);
    if(!result.ok)return fail(result.error?result.error->code:"commit_failed");
    details["receiptId"]=result.receiptId;details["revision"]=result.newRevision;details["undoToken"]=result.undoToken;
    return details;
}
}
J sfxAlignment(ProjectStore& store,const Sequence& seq,const J& args){
    try{
        const auto id=args.at("clipId").get<std::string>();
        if(!args.at("sourceAnchorSample").is_number_integer() || !args.at("cueFrame").is_number_integer())
            return fail("invalid_alignment");
        const auto seed=args.at("sourceAnchorSample").get<int64_t>(),cue=args.at("cueFrame").get<int64_t>();
        const auto* clip=findClip(seq,id);
        if(!clip || !registered(store.raw(),seq.sequenceId,clip->trackId,id,clip->assetVersionId) ||
           !std::regex_match(clip->assetVersionId,std::regex("sfx-a-[a-f0-9]{64}")))return fail("unknown_sfx");
        const auto* track=findTrack(seq,clip->trackId);
        if(!track || track->locked || track->kind!=TrackKind::Audio || clip->linkGroupId ||
           clip->sourceStart.timeBase!=Rational{1,48000} || clip->sourceEnd.timeBase!=Rational{1,48000} ||
           cue<clip->timeline.begin || cue>=clip->timeline.end)return fail("alignment_scope");
        if(clip->speed && (clip->speed->keys.size()!=1 || clip->speed->preservePitch ||
           clip->speed->keys.front().speed!=1 || clip->speed->keys.front().holdFrames!=0))
            return fail("custom_speed");
        const auto file=fs::canonical(store.root())/"media"/(clip->assetVersionId+".wav");
        if(!fs::is_regular_file(file) || fs::canonical(file)!=file || fs::file_size(file)>240000000 ||
           sha256File(file)!=clip->assetVersionId.substr(6))return fail("media_changed");
        const auto in=clip->sourceStart.pts,out=clip->sourceEnd.pts;
        auto impact=measureImpact(file,in,out,seed);
        if(!impact.at("ok").get<bool>())return impact;
        const auto center=impact.at("centerSample").get<int64_t>();
        const int64_t n=seq.frameRate.num,den=seq.frameRate.den*48000LL;
        if(n<=0 || den<=0)return fail("invalid_rate");
        const auto lead=std::min((center-in)*n/den,cue-clip->timeline.begin);
        const auto begin=cue-lead,start=center-(lead*den+n/2)/n;
        const auto frames=std::min((out-start)*n/den,clip->timeline.end-begin);
        const auto end=start+(frames*den+n/2)/n;
        if(frames<1 || clip->audio.fadeInFrames+clip->audio.fadeOutFrames>frames ||
           !coversImpact(impact,start,end,lead,n,den))return fail("ambiguous_impact");
        J trim={{"op","trimClip"},{"clipId",id},{"newTimeline",{{"begin",begin},{"end",begin+frames}}},
                {"newSourceStart",toJson(SourceTime{start,{1,48000}})},{"newSourceEnd",toJson(SourceTime{end,{1,48000}})}};
        return {{"ok",true},{"impact",impact},{"expectedRevision",seq.revision},
                {"operations",J::array({trim,sampleReader(id)})}};
    }catch(const std::exception&){return fail("invalid_alignment");}
}
J pendingSfxReviews(ProjectStore& store,const Sequence& seq){
    J ranges=J::array();
    if(!hasTable(store.raw()))return ranges;
    auto q=prepare(store.raw(),"SELECT revision,details FROM sfx_placement WHERE sequence_id=? AND clip_id=? AND asset_id=? ORDER BY revision DESC LIMIT 1");
    for(const auto& track:seq.audioTracks)for(const auto& clip:track.clips){
        if(clip.clipId.rfind("sfx-c-",0)!=0)continue;
        sqlite3_reset(q.get());
        bindText(q.get(),1,seq.sequenceId);
        bindText(q.get(),2,clip.clipId);
        bindText(q.get(),3,clip.assetVersionId);
        if(sqlite3_step(q.get())!=SQLITE_ROW)continue;
        auto old=J::parse(columnText(q.get(),1),nullptr,false);
        auto begin=clip.timeline.begin,end=clip.timeline.end;
        if(!old.is_object() || old.value("begin",-1LL)!=begin || old.value("end",-1LL)!=end ||
           old.value("shotDigest","")!=shotDigest(seq,begin,end))
            ranges.push_back({{"clipId",clip.clipId},{"begin",begin},{"end",end},
                              {"placedRevision",sqlite3_column_int64(q.get(),0)},{"revision",seq.revision}});
    }
    return ranges;
}
J attachSfx(Session& session,const J& args){
    try{return place(session,args);}catch(const std::exception&){return fail("invalid_sound_handoff");}
}
}
