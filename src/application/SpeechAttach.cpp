#include "SpeechAttach.h"
#include "CreatorProcess.h"
#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "project/ProjectStore.h"
#include "project/Sha256.h"
#include <QTemporaryFile>
#include <map>
#include <regex>

namespace manduo::application {
using namespace project;
using J=nlohmann::json;
namespace fs=std::filesystem;
namespace {
J fail(std::string code) { return {{"ok",false},{"code",code},{"timelineChanged",false}}; }

J host(const std::string& method,J args,bool binary=false) {
    auto out=creatorProcess({"call",QString::fromStdString(method),"--file","-"},args.dump(),binary);
    if(out.contains("code") && out.at("code").is_string()) {
        auto code=out.at("code").get<std::string>();
        if(code.starts_with("motion_")) return fail("speech_"+code.substr(7));
    }
    return out;
}

// Creator enforces the original caller's task ownership. Never read files from
// paths returned by a tool or accept a chunk outside its declared byte range.
J readArtifact(const J& args,QTemporaryFile& file,const std::atomic<bool>& cancel) {
    const auto id=args.at("taskId").get<std::string>();
    const auto sha=args.at("sha256").get<std::string>();
    if(id.empty() || !std::regex_match(sha,std::regex("[a-f0-9]{64}"))) return fail("invalid_audio_ref");
    if(!file.open()) return fail("audio_cache_unavailable");
    J req={{"taskId",id},{"sha256",sha}};
    int64_t size=-1;
    std::string mime;
    for(;;) {
        if(cancel) return fail("cancelled");
        auto raw=host("speech.audio.read",req,true);
        if(!raw.contains("structuredContent")) return fail(raw.value("code","invalid_audio_reply"));
        const auto& envelope=raw.at("structuredContent");
        if(!envelope.value("ok",false)) return envelope;
        const auto& d=envelope.at("data");
        if(size<0) { size=d.at("bytes").get<int64_t>(); mime=d.at("mime").get<std::string>(); }
        if(size<=0 || d.at("bytes")!=size || d.at("mime")!=mime || d.at("taskId")!=id ||
           d.at("sha256")!=sha || d.at("byteRange").at("start")!=file.pos()) return fail("audio_identity_mismatch");
        QByteArray bytes;
        for(const auto& part:raw.at("content")) if(part.value("type","")=="resource") {
            if(!bytes.isEmpty()) return fail("invalid_audio_chunk");
            auto blob=QByteArray::fromStdString(part.at("resource").at("blob").get<std::string>());
            bytes=QByteArray::fromBase64(blob,QByteArray::AbortOnBase64DecodingErrors);
        }
        if(bytes.isEmpty() || bytes.size()>size-file.pos() ||
           d.at("byteRange").at("endExclusive")!=file.pos()+bytes.size() ||
           d.at("chunkSha256")!=sha256Bytes(bytes.toStdString())) return fail("invalid_audio_chunk");
        if(file.write(bytes)!=bytes.size()) return fail("audio_cache_unavailable");
        if(!d.contains("nextCursor") || d.at("nextCursor").is_null() || d.at("nextCursor")=="") break;
        if(!d.at("nextCursor").is_string() || file.pos()>=size) return fail("invalid_cursor");
        req["cursor"]=d.at("nextCursor");
    }
    if(file.pos()!=size || !file.flush()) return fail("audio_truncated");
    file.close();
    const auto path=pathFromUtf8(file.fileName().toStdString());
    if(sha256File(path)!=sha) return fail("audio_digest_mismatch");
    return {{"ok",true},{"mime",mime},{"bytes",size}};
}

J place(ProjectStore& store,const J& args,const std::atomic<bool>& cancel) {
    auto mode=args.at("action").get<std::string>();
    auto sha=args.at("sha256").get<std::string>();
    J identity=args;
    identity.erase("previewRef");
    identity.erase("action");
    const auto root=fs::canonical(store.root());
    auto proof=sha256Bytes(J::array({pathToUtf8(root),store.projectId(),identity}).dump());
    if(mode=="commit" && args.value("previewRef","")!=proof) return fail("preview_mismatch");
    QTemporaryFile temp;
    auto downloaded=readArtifact(args,temp,cancel);
    if(!downloaded.value("ok",false)) return downloaded;
    const auto src=pathFromUtf8(temp.fileName().toStdString());
    const auto seq=store.loadSequence(args.value("sequenceId","seq-1"));
    auto info=media::probeLocal(src,seq.frameRate);
    if(!info.audio || info.video || info.duration<=0 || info.sampleRate<=0) return fail("invalid_speech_media");
    static const std::map<std::string,std::string> formats={{"audio/wav","wav"},{"audio/x-wav","wav"},
        {"audio/mpeg","mp3"},{"audio/mp3","mp3"},{"audio/flac","flac"},{"audio/ogg","ogg"},
        {"audio/mp4","m4a"},{"audio/aac","aac"},{"audio/opus","opus"}};
    auto format=formats.find(downloaded.at("mime").get<std::string>());
    if(format==formats.end()) return fail("unsupported_audio_format");
    const auto asset="tts-"+sha;
    const auto filename=asset+"."+format->second;
    auto persist=[&](const fs::path& path) {
        if(fs::weakly_canonical(path)!=path) throw std::runtime_error("unsafe_media_path");
        fs::create_directories(path.parent_path());
        if(fs::exists(path)) {
            if(!fs::is_regular_file(path) || sha256File(path)!=sha) throw std::runtime_error("media_changed");
            return false;
        }
        if(!fs::copy_file(src,path)) throw std::runtime_error("copy_failed");
        if(sha256File(path)!=sha) { fs::remove(path); throw std::runtime_error("media_changed"); }
        return true;
    };
    if(mode=="audition") {
        auto path=root/".speech-preview"/filename;
        persist(path);
        return {{"ok",true},{"outputPath",pathToUtf8(path)},{"sha256",sha},{"timelineChanged",false}};
    }
    const auto track=args.at("trackId").get<Id>();
    const auto tid=findTrack(seq,track);
    if(!tid || tid->kind!=TrackKind::Audio || tid->locked) return fail("audio_track_unavailable");
    SoundInsertion sound;
    sound.proof=proof;
    auto& a=sound.asset;
    a.assetVersionId=asset; a.mediaObjectId="media-"+asset; a.alias="配音 "+sha.substr(0,8);
    a.relativePath="media/"+filename; a.sha256=sha; a.byteSize=fs::file_size(src);
    a.kind=MediaKind::Audio; a.hasAudio=true; a.sampleRate=info.sampleRate; a.channels=info.channels;
    a.timeBase=info.timeBase; a.durationTicks=info.duration;
    const int64_t begin=args.at("begin").get<int64_t>(), offset=args.value("sourceIn",int64_t{0});
    const auto length=a.frames(seq.frameRate);
    if(begin<0 || offset<0 || offset>=length || begin>INT64_MAX-length) return fail("invalid_speech_range");
    const auto end=args.value("end",begin+length-offset);
    if(end<=begin || end-begin>length-offset) return fail("invalid_speech_range");
    const auto clip="voice-"+proof.substr(0,32);
    const J tb={{"num",seq.frameRate.den},{"den",seq.frameRate.num}};
    J op={{"op","insertClip"},{"clipId",clip},{"trackId",track},{"assetVersionId",asset},
          {"timeline",{{"begin",begin},{"end",end}}},{"sourceStart",{{"pts",offset},{"timeBase",tb}}},
          {"sourceEnd",{{"pts",offset+end-begin},{"timeBase",tb}}}};
    J raw={{"requestId",args.at("requestId")},{"projectId",store.projectId()},{"sequenceId",seq.sequenceId},
           {"expectedRevision",args.at("expectedRevision")},{"operations",J::array({op})}};
    auto batch=batchFromJson(raw);
    if(batch.requestId.empty()) return fail("request_required");
    J result={{"ok",true},{"assetVersionId",asset},{"clipId",clip},{"trackId",track},{"begin",begin},{"end",end},
              {"previewRef",proof},{"revision",seq.revision},{"sha256",sha}};
    if(mode=="preview") {
        auto r=store.preview(batch,&sound);
        return r.ok ? result : fail(r.error->code);
    }
    const auto dest=root/"media"/filename;
    bool created=false;
    sound.discardNewMedia=[&]() noexcept { if(created) { std::error_code ec;fs::remove(dest,ec); } };
    sound.stage=[&](sqlite3*) { created=persist(dest); };
    sound.checkBeforeCommit=[&] {
        if(cancel || fs::canonical(dest)!=dest || sha256File(dest)!=sha) throw std::runtime_error("speech_changed");
    };
    auto r=store.commit(batch,&sound);
    if(!r.ok) return fail(r.error?r.error->code:r.conflictCode.value_or("commit_failed"));
    result["revision"]=r.newRevision; result["receiptId"]=r.receiptId; result["undoToken"]=r.undoToken;
    return result;
}
}

J speechSchema() {
    return J::parse(R"({"type":"object","required":["action"],"properties":{
      "action":{"enum":["models","describe","preflight","quote","generate","status","cancel","audition","preview","commit"]},
      "params":{"type":"object","description":"Creator arguments. Generation requires kind tts, artifact target, callContext.hostIdempotencyKey and localFree billing or a host grant."},
      "taskId":{"type":"string","minLength":1},"sha256":{"type":"string","pattern":"^[a-f0-9]{64}$"},
      "sequenceId":{"type":"string"},"trackId":{"type":"string"},"begin":{"type":"integer","minimum":0},
      "end":{"type":"integer","minimum":1},"sourceIn":{"type":"integer","minimum":0},
      "expectedRevision":{"type":"integer","minimum":0},"requestId":{"type":"string","minLength":1},"previewRef":{"type":"string"}
    },"allOf":[
      {"if":{"properties":{"action":{"enum":["audition","preview","commit"]}}},"then":{"required":["taskId","sha256"]}},
      {"if":{"properties":{"action":{"enum":["preview","commit"]}}},"then":{"required":["requestId","expectedRevision","begin","trackId"]}},
      {"if":{"properties":{"action":{"const":"commit"}}},"then":{"required":["previewRef"]}}
    ],"additionalProperties":false})");
}

J speechAttach(ProjectStore& store,const J& args,const std::atomic<bool>& cancel) try {
    const auto action=args.at("action").get<std::string>();
    if(action=="audition" || action=="preview" || action=="commit") return place(store,args,cancel);
    static const std::map<std::string,std::string> allowed={{"models","speech.models.list"},{"describe","speech.model.describe"},
        {"preflight","speech.preflight"},{"quote","generation.quote"},{"generate","generation.submit"},
        {"status","task.get"},{"cancel","task.cancel"}};
    auto item=allowed.find(action);
    if(item==allowed.end()) return fail("invalid_speech_action");
    auto params=args.value("params",J::object());
    if(!params.is_object()) return fail("invalid_arguments");
    if(action=="generate" || action=="quote" || action=="preflight") {
        if(params.value("kind","")!="tts" || params.contains("storyId") || params.contains("canvasSource") ||
           params.at("input").at("target")!=J{{"kind","artifact"}} || params.at("input").contains("canvasSource"))
            return fail("artifact_only");
    }
    if(action=="generate") {
        if(params.value("billingClass","")!="localFree" && params.value("grantId","").empty()) return fail("speech_grant_required");
        if(params.value("callContext",J::object()).value("hostIdempotencyKey","").empty()) return fail("request_required");
    }
    if(action=="cancel") {
        auto status=host("task.get",{{"taskId",params.at("taskId")}});
        if(!status.value("ok",false)) return status;
        const auto kind=status.at("data").value("aiTask",J::object()).value("kind","");
        if(!kind.starts_with("tts_studio_synthesis_")) return fail("speech_task_required");
    }
    if(cancel) return fail("cancelled");
    return host(item->second,params);
} catch(const J::exception&) {
    return fail("invalid_speech_request_or_reply");
} catch(const std::exception&) {
    return fail("speech_media_unavailable");
}
}
