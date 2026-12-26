#include "TimelineExchange.h"
#include "ClipProcess.h"
#include "common/PathUtf8.h"
#include "project/SourceIdentity.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace manduo::application {
namespace {
namespace fs=std::filesystem;
using J=nlohmann::json;

struct Failure {
    std::string code,message,object;
};

struct Source {
    fs::path file;
    std::string number,url,name,sha;
    media::SourceInfo probe;
    J identity;
    Rational rate;
    int64_t tc() const {return std::max<int64_t>(0,probe.timecodeFrame);}
    bool drop() const {return probe.timecode.find(';')!=std::string::npos;}
};
struct Snapshot {
    Sequence seq;
    std::map<Id,Source> sources;
    J warnings=J::array();
    int64_t duration{};
    size_t count{};
    std::string name;
    void warn(const char* code,const Id& object) {
        static const std::map<std::string,std::string> text{
            {"source_probed_from_verified_bytes","已按导入摘要核对原片并补读源信息。"},
            {"no_source_timecode","原片没有时间码，使用文件内相对位置。"},
            {"empty_lane_in_manifest","空轨信息保存在交接清单。"},
            {"verify_fcpxml_lane_order","导入 FCPXML 后请核对画面叠放和音轨顺序。"},
            {"verify_fcpxml_markers","请按交接清单复核 FCPXML 时间线标记。"},
            {"verify_mixed_rate_xml","混合帧率 XML 使用序列帧计算入出点，请核对剪点。"},
            {"av_link_in_manifest_only","音画链接关系保存在交接清单，导入后请重新链接。"},
            {"visual_effects_in_manifest_only","画面变换与效果参数保存在交接清单，需在目标软件重设。"},
            {"audio_envelope_in_manifest_only","淡入淡出与声像参数保存在交接清单，需在目标软件重设。"},
            {"audio_levels_in_metadata","响度参数保存在元数据，导入后请核对音量与静音。"},
            {"title_in_manifest_only","标题保存在交接清单，需在目标软件重设。"},
            {"embedded_sound_separate_track","片段内的声音已导出为独立音轨。"}
        };
        warnings.push_back({{"code",code},{"objectId",object},{"message",text.at(code)}});
    }
};

std::string fileUri(const fs::path& path) {
    auto u8=path.generic_u8string();
    std::string result=u8.starts_with(u8"//")?"file:":u8.starts_with(u8"/")?"file://":"file:///";
    constexpr char hex[]="0123456789ABCDEF";
    for (auto ch:u8) {
        if ((ch>='A' && ch<='Z') || (ch>='a' && ch<='z') || (ch>='0' && ch<='9')
             || ch=='-' || ch=='/' || ch=='_' || ch=='.' || ch==':' || ch=='~') result+=static_cast<char>(ch);
        else {result+='%';result+=hex[ch>>4];result+=hex[ch&15];}
    }
    return result;
}
std::string xml(const std::string& text) {
    std::string out;
    for (char c:text) {
        switch(c) {
        case '&':out+="&amp;";break;
        case '<':out+="&lt;";break;
        case '>':out+="&gt;";break;
        case '"':out+="&quot;";break;
        case '\'':out+="&apos;";break;
        default:
            if (static_cast<unsigned char>(c)<32 && c!='\n' && c!='\t' && c!='\r')
                throw Failure{"invalid_xml_text","名称含有无法写入 XML 的控制字符，请修改后重试。",{}};
            out+=c;
        }
    }
    return out;
}
std::string seconds(int64_t f,Rational rate) {
    const auto r=Rational::reduced(mulDivRound(f,rate.den,1),rate.num);
    return std::to_string(r.num)+(r.den==1?"":"/"+std::to_string(r.den))+"s";
}
int64_t frame(const SourceTime& t,Rational rate) {
    return ticksToProjectFrame(t.pts,t.timeBase,rate);
}
bool exact(const SourceTime& t,Rational rate) {
    if (t.pts<0 || t.timeBase.num<=0 || t.timeBase.den<=0) return false;
    const auto seconds=Rational::reduced(mulDivRound(t.pts,t.timeBase.num,1),t.timeBase.den);
    return seconds==Rational::reduced(mulDivRound(frame(t,rate),rate.den,1),rate.num);
}
bool video(const Track& t) { return t.kind==TrackKind::Video; }
bool muted(const Track& t,const Clip& c,const Sequence& seq) {
    if (t.muted || c.audio.muted) return true;
    if (t.solo) return false;
    for (const auto* group:{&seq.videoTracks,&seq.audioTracks})
        for (const auto& tr:*group) if (tr.solo) return true;
    return false;
}
bool carriesAudio(const Track& t,const Clip& c,const Source& src) {
    return src.probe.audio && (!video(t) || (!c.pictureOnly && !c.linkGroupId));
}
void checkCancelled(const std::atomic<bool>* flag) {
    if (flag && flag->load()) throw Failure{"cancelled","已取消时间线交接。",{}};
}
void checkRevision(project::ProjectStore& store,int64_t expected) {
    if (store.currentRevision()!=expected) throw Failure{"revision_conflict","工程已修改，请重新预检。",{}};
}

Source inspectSource(project::ProjectStore& store,Snapshot& s,const Id& id,const std::atomic<bool>* cancel) {
    auto rec=store.getAsset(id);
    if (!rec || !rec->originalPath || rec->originalPath->empty())
        throw Failure{"media_offline","原片离线，请按内容重新关联。",id};
    Source src;
    std::error_code ec;
    src.file=fs::canonical(pathFromUtf8(*rec->originalPath),ec);
    if (ec || !fs::is_regular_file(src.file,ec))
        throw Failure{"media_offline","原片离线，请按内容重新关联。",id};
    auto proxyRoot=fs::weakly_canonical(store.root()/"cache"/"proxy",ec);
    if (ec) throw Failure{"invalid_project_path","请检查工程缓存目录。",id};
    auto rel=src.file.lexically_relative(proxyRoot);
    if ((!rel.empty() && *rel.begin()!="..") || src.file.extension()==".mdp")
        throw Failure{"proxy_source","请重新关联原片，不能交接代理文件。",id};
    if (!rec->sha256 || rec->sha256->size()!=64)
        throw Failure{"media_unverified","缺少导入时的媒体摘要，请重新核对原片。",id};
    src.sha=*rec->sha256;
    const auto digest=project::sha256File(src.file,cancel);
    checkCancelled(cancel);
    if (digest!=src.sha)
        throw Failure{"media_changed","原片内容已改变，请重新关联相同内容。",id};
    src.probe=media::probeLocal(src.file,s.seq.frameRate);
    auto& p=src.probe;
    if (!p.video && !p.audio && !p.still)
        throw Failure{"media_unreadable","请检查原片是否完整及编码是否受支持。",id};
    if (p.video && (!p.sourceRateKnown || p.duration<=0))
        throw Failure{"unknown_source_clock","无法确认源帧率或时长。",id};
    if (p.timecodeConflict || p.reelConflict || (!p.timecode.empty() && p.timecodeFrame<0))
        throw Failure{"source_tag_conflict","源时间码或卷名冲突，请核对。",id};
    src.rate=p.video?p.fps:s.seq.frameRate;
    src.identity=project::sourceIdentity(p,src.file);
    if (auto cached=project::readSourceIdentity(store.raw(),id,src.sha)) {
        if (cached->at("streamIndex")!=p.streamIndex || cached->at("timecode")!=src.identity["timecode"] ||
            cached->at("reel")!=src.identity["reel"] || cached->at("fps")!=src.identity["fps"])
            throw Failure{"source_identity_changed","源流、时间码或帧率已改变，请核对导入版本。",id};
        src.identity["filename"]=cached->at("filename");
    } else s.warn("source_probed_from_verified_bytes",id);
    if (p.video && p.timecode.empty()) s.warn("no_source_timecode",id);
    if (p.variable) {
        const auto pts=media::presentationTimes(src.file,p);
        if (pts.size()<2) throw Failure{"source_pts_unknown","无法取得逐帧显示时间。",id};
        for (size_t i=0;i<pts.size();++i) {
            if (ticksToProjectFrame(static_cast<int64_t>(i),{p.fps.den,p.fps.num},{p.timeBase.den,p.timeBase.num})!=pts[i])
                throw Failure{"variable_rate_not_representable","可变帧率的逐帧时间无法精确写入目标时间线。",id};
        }
    }
    src.name=src.identity.at("filename").get<std::string>();
    src.url=fileUri(src.file);
    src.number=std::to_string(s.sources.size()+1);
    return src;
}

Snapshot freeze(project::ProjectStore& store,const J& args,const std::atomic<bool>* cancel) {
    const auto expected=args.at("expectedRevision").get<int64_t>();
    checkRevision(store,expected);
    Snapshot s;
    s.seq=store.loadSequence(args.at("sequenceId").get<Id>());
    if (s.seq.revision!=expected) throw Failure{"revision_conflict","请刷新当前序列。",{}};
    s.name=s.seq.sequenceId+"-r"+std::to_string(s.seq.revision);
    const auto rate=s.seq.frameRate;
    for (const auto* group:{&s.seq.videoTracks,&s.seq.audioTracks}) {
        for (const auto& track:*group) {
            int64_t pos=0;
            if (args["format"]=="fcpxml")
                s.warn(track.clips.empty()?"empty_lane_in_manifest":"verify_fcpxml_lane_order",track.trackId);
            for (const auto& c:track.clips) {
                checkCancelled(cancel);
                if (c.timeline.begin<pos || c.timeline.empty()) throw Failure{"invalid_edit_range","轨道上有重叠或空片段。",c.clipId};
                if (!s.sources.contains(c.assetVersionId)) {
                    auto src=inspectSource(store,s,c.assetVersionId,cancel);
                    s.sources.emplace(c.assetVersionId,std::move(src));
                }
                const auto& src=s.sources.at(c.assetVersionId);
                if ((video(track) && !src.probe.video && !src.probe.still) || (!video(track) && !src.probe.audio))
                    throw Failure{"source_stream_missing","原片缺少片段要求的视频流或音频流。",c.clipId};
                if (c.speed && !c.speed->keys.empty())
                    throw Failure{"speed_not_representable","当前格式无法确保此变速或定格片段的剪点精度。",c.clipId};
                if (!src.probe.still) {
                    if (!exact(c.sourceStart,src.rate) || !exact(c.sourceEnd,src.rate) ||
                        frame(c.sourceEnd,rate)-frame(c.sourceStart,rate)!=c.timeline.duration())
                        throw Failure{"inexact_edit","源入出点无法精确映射到目标帧率。",c.clipId};
                    if (frame(c.sourceEnd,src.rate)>src.probe.frames)
                        throw Failure{"source_out_of_range","剪点超出原片时长。",c.clipId};
                }
                if (args["format"]=="xmeml" && src.probe.video && src.rate!=rate) {
                    if (!exact(c.sourceStart,rate) || !exact(c.sourceEnd,rate))
                        throw Failure{"inexact_edit","FCP 7 XML 无法精确表示混帧率剪点。",c.clipId};
                    s.warn("verify_mixed_rate_xml",c.clipId);
                }
                if (args["format"]=="fcpxml" && c.linkGroupId) s.warn("av_link_in_manifest_only",c.clipId);
                if (c.transform!=Transform{}) s.warn("visual_effects_in_manifest_only",c.clipId);
                if (c.audio.fadeInFrames || c.audio.fadeOutFrames || c.audio.pan!=0 || track.pan!=0)
                    s.warn("audio_envelope_in_manifest_only",c.clipId);
                if (args["format"]=="otio" && carriesAudio(track,c,src) && (track.gainDb+c.audio.gainDb!=0 || muted(track,c,s.seq)))
                    s.warn("audio_levels_in_metadata",c.clipId);
                ++s.count;
                pos=c.timeline.end;
                s.duration=std::max(s.duration,pos);
            }
        }
    }
    if (args["format"]=="fcpxml" && !s.seq.markers.empty()) s.warn("verify_fcpxml_markers",s.seq.sequenceId);
    if (!s.count) throw Failure{"empty_sequence","请先添加片段。",{}};
    for (const auto& cue:s.seq.captions) if (cue.title && cue.visible) s.warn("title_in_manifest_only",s.seq.sequenceId);
    checkRevision(store,expected);
    return s;
}

J otioTime(double value,Rational rate) {
    return {{"OTIO_SCHEMA","RationalTime.1"},{"value",value},{"rate",rate.toDouble()}};
}
J otioRange(double begin,double duration,Rational rate) {
    return {{"OTIO_SCHEMA","TimeRange.1"},{"start_time",otioTime(begin,rate)},{"duration",otioTime(duration,rate)}};
}
J otioItem(const char* schema,const std::string& name) {
    return {{"OTIO_SCHEMA",schema},{"name",name},{"metadata",J::object()},{"enabled",true},
            {"effects",J::array()},{"markers",J::array()},{"source_range",nullptr}};
}
std::string makeOtio(const Snapshot& s) {
    const auto rate=s.seq.frameRate;
    std::map<Id,size_t> links;
    auto stack=otioItem("Stack.1","tracks");
    stack["children"]=J::array();
    for (const auto& m:s.seq.markers)
        stack["markers"].push_back({{"OTIO_SCHEMA","Marker.2"},{"name",m.name},{"color","RED"},
            {"metadata",J::object()},{"marked_range",otioRange(double(m.frame),1,rate)}});
    for (const auto* group:{&s.seq.videoTracks,&s.seq.audioTracks}) {
        for (const auto& track:*group) {
            auto tr=otioItem("Track.1",track.name.empty()?track.trackId:track.name);
            tr["kind"]=video(track)?"Video":"Audio";
            tr["enabled"]=video(track)?!track.hidden:!track.muted;
            tr["metadata"]["manduo"]={{"trackId",track.trackId},{"gainDb",track.gainDb},{"muted",track.muted}};
            tr["metadata"]["Resolve_OTIO"]={{"Locked",track.locked}};
            auto& children=tr["children"]=J::array();
            int64_t pos=0;
            for (const auto& c:track.clips) {
                if (c.timeline.begin>pos) {
                    auto gap=otioItem("Gap.1","");
                    gap["source_range"]=otioRange(0,double(c.timeline.begin-pos),rate);
                    children.push_back(std::move(gap));
                }
                const auto& src=s.sources.at(c.assetVersionId);
                const auto in=src.probe.still?0:frame(c.sourceStart,src.rate);
                const auto length=src.probe.still?c.timeline.duration():frame(c.sourceEnd,src.rate)-in;
                const auto av=src.probe.still?length:src.probe.frames;
                auto item=otioItem("Clip.2",c.clipId);
                item["source_range"]=otioRange(double(src.tc()+in),double(length),src.rate);
                item["enabled"]=c.enabled && (video(track) || !muted(track,c,s.seq));
                item["metadata"]["manduo"]=toJson(c);
                auto& props=item["metadata"]["Resolve_OTIO"]=J::object();
                if (c.linkGroupId) {
                    const auto link=links.try_emplace(*c.linkGroupId,links.size()+1);
                    props["Link Group ID"]=link.first->second;
                }
                if (!src.probe.reel.empty()) props["Reel Number"]=src.probe.reel;
                item["active_media_reference_key"]="DEFAULT_MEDIA";
                item["media_references"]["DEFAULT_MEDIA"]={
                    // Resolve 21 imports its native local path. Its reader rejects
                    // percent-encoded file URIs even when the OTIO API accepts them.
                    {"OTIO_SCHEMA","ExternalReference.1"},{"name",src.name},{"target_url",pathToUtf8(src.file)},
                    {"available_image_bounds",nullptr},
                    {"available_range",otioRange(double(src.tc()),double(av),src.rate)},
                    {"metadata",{{"manduo",src.identity},{"sha256",src.sha}}}};
                children.push_back(std::move(item));
                pos=c.timeline.end;
            }
            stack["children"].push_back(std::move(tr));
        }
    }
    J doc={{"OTIO_SCHEMA","Timeline.1"},{"name",s.name},{"metadata",{{"frameRate",toJson(rate)}}},
        {"global_start_time",otioTime(0,rate)},{"tracks",std::move(stack)}};
    doc["metadata"]["Resolve_OTIO"]={{"Resolve OTIO Meta Version","1.0"}};
    return doc.dump(2);
}

std::string makeFcpxml(const Snapshot& s) {
    std::ostringstream x;
    x.imbue(std::locale::classic());
    const auto rate=s.seq.frameRate;
    x<<"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE fcpxml>\n<fcpxml version=\"1.10\"><resources>\n";
    const auto format=[&](std::string id,Rational fps,int width,int height) {
        x<<"<format id=\"f"<<id<<"\" frameDuration=\""<<seconds(1,fps)<<"\" width=\""<<width<<"\" height=\""<<height<<"\"/>\n";
    };
    format("0",rate,s.seq.width,s.seq.height);
    for (const auto& [id,m]:s.sources) {
        const auto& p=m.probe;
        if (p.video) format(m.number,m.rate,p.width,p.height);
        x<<"<asset id=\"a"<<m.number<<"\" name=\""<<xml(m.name)<<"\" start=\""<<seconds(m.tc(),m.rate)<<"\"";
        if (p.video || p.still) x<<" hasVideo=\"1\" format=\"f"<<(p.still?"0":m.number)<<"\"";
        if (p.audio) x<<" hasAudio=\"1\" audioSources=\"1\" audioChannels=\""<<p.channels<<"\" audioRate=\""<<p.sampleRate<<"\"";
        if (!p.still) x<<" duration=\""<<seconds(p.duration,{p.timeBase.den,p.timeBase.num})<<"\"";
        x<<"><media-rep kind=\"original-media\" src=\""<<xml(m.url)<<"\"/>";
        if (!p.reel.empty()) x<<"<metadata><md key=\"com.apple.proapps.studio.reel\" value=\""<<xml(p.reel)<<"\"/></metadata>";
        x<<"</asset>\n";
    }
    x<<"</resources><library><event name=\"Manduo\"><project name=\""<<xml(s.name)<<"\">"
     <<"<sequence format=\"f0\" duration=\""<<seconds(s.duration,rate)<<"\" tcStart=\"0s\" tcFormat=\"NDF\">"
     <<"<spine><gap name=\"Timeline\" offset=\"0s\" start=\"0s\" duration=\""<<seconds(s.duration,rate)<<"\">\n";
    for (const auto* group:{&s.seq.videoTracks,&s.seq.audioTracks}) {
        int lane=0;
        for (const auto& t:*group) {
            lane+=video(t)?1:-1;
            for (const auto& c:t.clips) {
                const auto& m=s.sources.at(c.assetVersionId);
                const auto start=m.tc()+(m.probe.still?0:frame(c.sourceStart,m.rate));
                const auto audio=carriesAudio(t,c,m);
                // Resolve imports both streams of an asset-clip regardless of
                // srcEnable. Address the exact stream for split A/V edits.
                const char* element=video(t)?(audio?"asset-clip":"video"):"audio";
                x<<"<"<<element<<" ref=\"a"<<m.number<<"\" name=\""<<xml(c.clipId)<<"\" lane=\""<<lane
                 <<"\" offset=\""<<seconds(c.timeline.begin,rate)<<"\" start=\""<<seconds(start,m.rate)
                 <<"\" duration=\""<<seconds(c.timeline.duration(),rate)<<"\" enabled=\""
                 <<(c.enabled && (video(t)?!t.hidden:!muted(t,c,s.seq)))<<"\">";
                if (audio && (muted(t,c,s.seq) || c.audio.gainDb+t.gainDb!=0)) {
                    x<<"<adjust-volume amount=\"";
                    if (muted(t,c,s.seq)) x<<"-96"; else x<<c.audio.gainDb+t.gainDb;
                    x<<"dB\"/>";
                }
                x<<"</"<<element<<">\n";
            }
        }
    }
    for (const auto& m:s.seq.markers)
        x<<"<marker start=\""<<seconds(m.frame,rate)<<"\" duration=\""<<seconds(1,rate)<<"\" value=\""<<xml(m.name)<<"\"/>\n";
    x<<"</gap></spine></sequence></project></event></library></fcpxml>\n";
    return x.str();
}

std::string legacyRate(Rational r) {
    r=r.reduced();
    if (r.den!=1 && (r.den!=1001 || r.num%1000))
        throw Failure{"unsupported_rate","FCP 7 XML 无法表示该帧率。",{}};
    return "<rate><timebase>"+std::to_string(r.den==1?r.num:r.num/1000)+"</timebase><ntsc>"+
        (r.den==1?"FALSE":"TRUE")+"</ntsc></rate>";
}
std::string makeXmeml(const Snapshot& s) {
    std::ostringstream x;
    x.imbue(std::locale::classic());
    const auto rate=legacyRate(s.seq.frameRate);
    x<<"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE xmeml>\n<xmeml version=\"5\"><sequence id=\"sequence-1\">"
     <<"<name>"<<xml(s.name)<<"</name><duration>"<<s.duration<<"</duration>"<<rate<<"<media>\n";
    std::map<Id,std::string> names;
    std::map<Id,std::vector<std::pair<Id,bool>>> groups;
    for (const auto* group:{&s.seq.videoTracks,&s.seq.audioTracks})
        for (const auto& t:*group) for (const auto& c:t.clips) {
            names[c.clipId]="clipitem-"+std::to_string(names.size()+1);
            if (c.linkGroupId) groups[*c.linkGroupId].emplace_back(c.clipId,video(t));
        }
    std::set<Id> seen;
    for (const auto* group:{&s.seq.videoTracks,&s.seq.audioTracks}) {
        const bool isVideo=group==&s.seq.videoTracks;
        if (isVideo)
            x<<"<video><format><samplecharacteristics>"<<rate<<"<width>"<<s.seq.width<<"</width><height>"<<s.seq.height
             <<"</height><pixelaspectratio>square</pixelaspectratio><fielddominance>none</fielddominance></samplecharacteristics></format>\n";
        else x<<"<audio><numOutputChannels>"<<s.seq.audioChannels<<"</numOutputChannels><format><samplecharacteristics>"
              <<"<depth>16</depth><samplerate>"<<s.seq.audioSampleRate<<"</samplerate></samplecharacteristics></format>\n";
        for (const auto& t:*group) {
            x<<"<track><name>"<<xml(t.name.empty()?t.trackId:t.name)<<"</name><enabled>"
             <<((isVideo?t.hidden:t.muted)?"FALSE":"TRUE")<<"</enabled><locked>"<<(t.locked?"TRUE":"FALSE")<<"</locked>\n";
            for (const auto& c:t.clips) {
                const auto& m=s.sources.at(c.assetVersionId);
                const auto& p=m.probe;
                // FCP7 cut offsets use the sequence grid. The file rate and
                // timecode retain the native grid for the original clip.
                const auto in=p.still?0:frame(c.sourceStart,s.seq.frameRate);
                const auto out=p.still?c.timeline.duration():frame(c.sourceEnd,s.seq.frameRate);
                const auto dur=p.still?out:p.frames;
                const auto sourceRate=legacyRate(m.rate);
                x<<"<clipitem id=\""<<names.at(c.clipId)<<"\"><name>"<<xml(c.clipId)<<"</name><enabled>"
                 <<((c.enabled && (isVideo || !muted(t,c,s.seq)))?"TRUE":"FALSE")<<"</enabled><duration>"<<dur<<"</duration>"
                 <<sourceRate<<"<start>"<<c.timeline.begin<<"</start><end>"<<c.timeline.end<<"</end><in>"<<in<<"</in><out>"<<out<<"</out>";
                x<<"<file id=\"file-"<<m.number<<"\"";
                if (seen.insert(c.assetVersionId).second) {
                    x<<"><name>"<<xml(m.name)<<"</name><pathurl>"<<xml(m.url)<<"</pathurl>"<<sourceRate<<"<duration>"<<dur<<"</duration>";
                    if (p.timecodeFrame>=0 || !p.reel.empty()) {
                        x<<"<timecode>"<<sourceRate;
                        if (p.timecodeFrame>=0) x<<"<string>"<<xml(p.timecode)<<"</string><frame>"<<m.tc()<<"</frame><displayformat>"
                                                  <<(m.drop()?"DF":"NDF")<<"</displayformat>";
                        if (!p.reel.empty()) x<<"<reel><name>"<<xml(p.reel)<<"</name></reel>";
                        x<<"</timecode>";
                    }
                    x<<"<media>";
                    if (p.video || p.still) x<<"<video><samplecharacteristics>"<<sourceRate<<"<width>"<<p.width<<"</width><height>"
                                             <<p.height<<"</height></samplecharacteristics></video>";
                    if (p.audio) x<<"<audio><samplecharacteristics><depth>16</depth><samplerate>"<<p.sampleRate
                                  <<"</samplerate></samplecharacteristics><channelcount>"<<p.channels<<"</channelcount></audio>";
                    x<<"</media></file>";
                } else x<<"/>";
                x<<"<sourcetrack><mediatype>"<<(isVideo?"video":"audio")<<"</mediatype><trackindex>1</trackindex></sourcetrack>";
                if (c.linkGroupId) for (const auto& [key,picture]:groups.at(*c.linkGroupId))
                    x<<"<link><linkclipref>"<<names.at(key)<<"</linkclipref><mediatype>"<<(picture?"video":"audio")<<"</mediatype></link>";
                if (!isVideo && t.gainDb+c.audio.gainDb!=0)
                    x<<"<filter><effect><name>Audio Levels</name><effectid>audiolevels</effectid><effecttype>audiolevels</effecttype>"
                     <<"<mediatype>audio</mediatype><parameter><parameterid>level</parameterid><name>Level</name><value>"
                     <<std::pow(10.0,(t.gainDb+c.audio.gainDb)/20.0)<<"</value></parameter></effect></filter>";
                x<<"</clipitem>\n";
            }
            x<<"</track>\n";
        }
        x<<(isVideo?"</video>\n":"</audio>\n");
    }
    x<<"</media>";
    for (const auto& m:s.seq.markers)
        x<<"<marker><name>"<<xml(m.name)<<"</name><in>"<<m.frame<<"</in><out>-1</out></marker>\n";
    x<<"</sequence></xmeml>\n";
    return x.str();
}

// OTIO and FCP7 separate the embedded sound of an unlinked picture from
// its picture track. Retain the original sequence verbatim in the manifest.
void splitEmbeddedSound(Snapshot& s) {
    for (auto& t:s.seq.videoTracks) {
        Track audio;
        audio.trackId="embedded-"+t.trackId;
        while (findTrack(s.seq,audio.trackId)) audio.trackId+="-audio";
        audio.name=audio.trackId;
        audio.kind=TrackKind::Audio;
        audio.muted=t.muted;
        audio.solo=t.solo;
        audio.gainDb=t.gainDb;
        for (auto& c:t.clips) {
            if (!carriesAudio(t,c,s.sources.at(c.assetVersionId))) continue;
            c.linkGroupId="embedded-"+c.clipId;
            auto part=c;
            part.trackId=audio.trackId;
            part.clipId="sound-"+c.clipId;
            while (findClip(s.seq,part.clipId)) part.clipId+="-audio";
            part.transform=Transform{};
            audio.clips.push_back(std::move(part));
        }
        if (!audio.clips.empty()) {
            s.warn("embedded_sound_separate_track",t.trackId);
            s.seq.audioTracks.push_back(std::move(audio));
        }
    }
}

void writeChecked(const fs::path& file,const std::string& data) {
    std::ofstream out(file,std::ios::binary);
    out.write(data.data(),static_cast<std::streamsize>(data.size()));
    out.close();
    if (!out || project::sha256File(file)!=project::sha256Bytes(data))
        throw Failure{"write_failed","写入交接文件失败，请检查目标目录与磁盘空间。",{}};
}
struct Stage {
    fs::path path;
    ~Stage() {
        if (!path.empty()) {
            std::error_code ec;
            for (const char* file:{"timeline.otio","timeline.fcpxml","timeline.xml","manifest.json","captions.srt"})
                fs::remove(path/file,ec);
            fs::remove(path,ec);
        }
    }
};
} // namespace

J timelineExchangeSchema() {
    return {{"type","object"},{"additionalProperties",false},
        {"required",J::array({"sequenceId","expectedRevision","format"})},
        {"properties",{
            {"sequenceId",{{"type","string"},{"minLength",1}}},
            {"expectedRevision",{{"type","integer"},{"minimum",0}}},
            {"format",{{"type","string"},{"enum",J::array({"otio","fcpxml","xmeml"})}}},
            {"preview",{{"type","boolean"},{"default",false},{"description","Preflight without writing output."}}},
            {"outputDir",{{"type","string"},{"minLength",1},{"description","Absolute path to a new directory, required unless preview=true."}}}
        }},
        {"anyOf",J::array({J{{"required",J::array({"outputDir"})}},J{{"required",J::array({"preview"})},{"properties",{{"preview",{{"const",true}}}}}}})}};
}

J timelineExchange(project::ProjectStore& store,const J& args,const std::atomic<bool>* cancel) {
    J result={{"ok",false}};
    try {
        const auto schema=timelineExchangeSchema();
        if (!args.is_object() || !args.contains("sequenceId") || !args.at("sequenceId").is_string() ||
            args.at("sequenceId")=="" || !args.contains("expectedRevision") || !args.at("expectedRevision").is_number_integer() ||
            args.at("expectedRevision").get<int64_t>()<0 || !args.contains("format") || !args.at("format").is_string() ||
            (args.contains("preview") && !args.at("preview").is_boolean()) ||
            (args.contains("outputDir") && (!args.at("outputDir").is_string() || args.at("outputDir")=="")))
            throw Failure{"invalid_arguments","请指定序列、当前修订和目标格式。",{}};
        for (const auto& [key,value]:args.items())
            if (!schema.at("properties").contains(key)) throw Failure{"invalid_arguments","有不支持的参数。",key};
        const auto format=args.at("format").get<std::string>();
        const bool preview=args.value("preview",false);
        if (format!="otio" && format!="fcpxml" && format!="xmeml")
            throw Failure{"invalid_format","请选择 OTIO、FCPXML 或 FCP 7 XML。",{}};
        fs::path output;
        if (!preview) {
            const auto raw=args.value("outputDir",std::string());
            output=pathFromUtf8(raw).lexically_normal();
            if (raw.find('\0')!=std::string::npos || !output.is_absolute() || output.filename().empty())
                throw Failure{"invalid_output","请选择新建交接目录的绝对路径。",{}};
            if (fs::exists(output)) throw Failure{"target_exists","目录已存在，请另选新目录。",{}};
        }
        checkCancelled(cancel);
        auto s=freeze(store,args,cancel);
        const auto& seq=s.seq;
        J manifest={{"version",1},{"projectId",store.projectId()},{"sequence",toJson(seq)},{"sources",J::object()}};
        result={{"ok",false},{"revision",seq.revision},{"format",format},{"preview",preview},{"clipCount",s.count},
                {"trackCount",seq.videoTracks.size()+seq.audioTracks.size()}};
        if (format!="fcpxml") splitEmbeddedSound(s);
        const std::string file="timeline."+(format=="xmeml"?std::string("xml"):format);
        const auto document=format=="otio"?makeOtio(s):format=="fcpxml"?makeFcpxml(s):makeXmeml(s);
        result["warnings"]=s.warnings;
        result["exchangeTrackCount"]=seq.videoTracks.size()+seq.audioTracks.size();
        size_t exchangeCount=0;
        for (const auto* group:{&seq.videoTracks,&seq.audioTracks})
            for (const auto& track:*group) exchangeCount+=track.clips.size();
        result["exchangeClipCount"]=exchangeCount;
        checkCancelled(cancel);
        checkRevision(store,seq.revision);
        if (!preview) {
            manifest["tracks"]=J::array();
            for (const auto* group:{&seq.videoTracks,&seq.audioTracks}) {
                for (const auto& track:*group) {
                    J clips=J::array();
                    for (const auto& clip:track.clips) {
                        const auto& media=s.sources.at(clip.assetVersionId);
                        clips.push_back({{"clipId",clip.clipId},{"assetVersionId",clip.assetVersionId},
                            {"sourceIn",media.probe.still?0:frame(clip.sourceStart,media.rate)},
                            {"sourceOutExclusive",media.probe.still?clip.timeline.duration():frame(clip.sourceEnd,media.rate)},
                            {"sourceRate",toJson(media.rate)},{"timelineIn",clip.timeline.begin},
                            {"timelineOutExclusive",clip.timeline.end},{"enabled",clip.enabled},
                            {"status","verified"}});
                    }
                    manifest["tracks"].push_back({{"trackId",track.trackId},{"clipCount",clips.size()},
                                                {"clips",std::move(clips)}});
                }
            }
            fs::create_directories(output.parent_path());
            const auto folder=output.parent_path()/(".manduo-exchange-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            if (!fs::create_directory(folder)) throw Failure{"stage_failed","无法创建交接暂存目录。",{}};
            Stage stage{folder};
            writeChecked(folder/file,document);
            manifest["timeline"]={{"file",file},{"sha256",project::sha256Bytes(document)}};
            manifest["warnings"]=s.warnings;
            manifest["format"]=format;
            if (std::any_of(seq.captions.begin(),seq.captions.end(),[](const Cue& c){
                    return c.visible && !c.title && !c.text.empty() && c.end>c.begin;
                })) {
                const auto dest=folder/"captions.srt";
                const auto r=exportCaptionsSidecar(store,{seq.sequenceId,"srt",pathToUtf8(dest)});
                if (!r.value("ok",false) || fs::file_size(dest)!=r.at("bytes").get<uintmax_t>())
                    throw Failure{"caption_write_failed","无法写入交接字幕。",{}};
                manifest["captions"]={{"file","captions.srt"},{"sha256",project::sha256File(dest)}};
            }
            for (const auto& [id,m]:s.sources) {
                checkCancelled(cancel);
                const auto current=store.getAsset(id);
                const auto digest=project::sha256File(m.file,cancel);
                checkCancelled(cancel);
                if (!current || !current->sha256 || *current->sha256!=m.sha || digest!=m.sha)
                    throw Failure{"media_changed","交接过程中原片已改变。",id};
                manifest["sources"][id]={{"uri",m.url},{"sha256",m.sha},{"identity",m.identity}};
            }
            writeChecked(folder/"manifest.json",manifest.dump(2));
            checkCancelled(cancel);
            checkRevision(store,seq.revision);
            if (fs::exists(output)) throw Failure{"target_exists","目录已存在，请另选新目录。",{}};
            fs::rename(folder,output);
            stage.path.clear();
            result["outputDir"]=pathToUtf8(output);
            result["timelinePath"]=pathToUtf8(output/file);
        }
        result["ok"]=true;
    } catch (const Failure& failure) {
        result["errorCode"]=failure.code;
        result["message"]=failure.message;
        if (!failure.object.empty()) result["objectId"]=failure.object;
    } catch (const fs::filesystem_error&) {
        result["errorCode"]="io_error";
        result["message"]="无法读取原片或写入交接目录，请检查权限和磁盘空间。";
    } catch (const std::exception&) {
        result["errorCode"]="exchange_failed";
        result["message"]="请检查当前序列、媒体身份和时间范围。";
    }
    return result;
}
} // namespace manduo::application
