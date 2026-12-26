#include "Multicam.h"
#include "common/PathUtf8.h"
#include "media/AudioEnvelope.h"
#include "media/MediaProbe.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

extern "C" {
#include <libavutil/tx.h>
}

namespace manduo::application {
using J = nlohmann::json;
namespace {

using Store = project::ProjectStore;
using Path = std::filesystem::path;
using Audio = std::vector<float>;
using Token = const std::atomic_bool*;

struct Failure {
    std::string code, message;
};

void require(bool condition, const std::string& code, const std::string& message) {
    if (!condition) throw Failure{code,message};
}
void checkStop(Token cancel) {
    require(!cancel || !cancel->load(),"cancelled","已停止多机位操作");
}

int64_t integer(const J& value) {
    require(value.is_number_integer() && (!value.is_number_unsigned() || value.get<uint64_t>() <= INT64_MAX),
            "invalid_number","请用整数指定帧和毫秒");
    return value.get<int64_t>();
}

int64_t field(const J& obj, const char* name, int64_t fallback = 0) {
    return obj.contains(name) ? integer(obj.at(name)) : fallback;
}

std::string id(const J& o,const char* name) {
    auto s = o.at(name).get<std::string>();
    require(isStableId(s) && s.find('\0')==s.npos,"invalid_id","缺少有效标识");
    return s;
}

void keys(const J& o, std::initializer_list<std::string_view> allowed) {
    require(o.is_object(),"invalid_multicam","请检查机位参数");
    for (const auto& [k,v] : o.items())
        require(std::find(allowed.begin(),allowed.end(),k)!=allowed.end(),"unknown_field","多机位参数含未知字段");
}

struct Hit {
    int64_t offsetMs{};
    double confidence{};
    J residuals = J::array();
    bool drift{};
};

// Linear correlation of reversed primary and secondary. Padding is mandatory:
// circular wrap-around can otherwise select an impossible end-of-take match.
struct Transform {
    AVTXContext* context{};
    av_tx_fn fn{};
    Transform(int size, int inverse) {
        require(av_tx_init(&context,&fn,AV_TX_FLOAT_FFT,inverse,size,nullptr,AV_TX_UNALIGNED)>=0,
                "fft_unavailable","无法初始化声音对齐，请检查媒体组件");
    }
    ~Transform() { av_tx_uninit(&context); }
    Transform(const Transform&)=delete;
    Transform& operator=(const Transform&)=delete;
};

Hit correlate(const Audio& a,const Audio& b,int window,int64_t maxMs,Rational rate,Token cancel) {
    require(a.size()>=8 && b.size()>=8,"audio_unusable","缺少共同声音或录音过短，请改用时间码或手动对齐");
    require(a.size()+b.size()<=INT_MAX,"audio_too_long","音频过长，请分段对齐");
    const int na=int(a.size()), nb=int(b.size());
    const int shorter=std::min(na,nb);
    const int overlap=std::min(shorter,std::max({8,500/window,shorter/20}));
    const int limit=int(std::min<int64_t>(std::max(na,nb)-1,maxMs/window));
    const int begin=std::max(-limit,overlap-na), end=std::min(limit,nb-overlap);
    // Keep each FFT within libavutil's fast radix kernels. A single 262144
    // point transform can fall back to a quadratic DFT. Overlap-add preserves
    // all lags, including matches crossing block boundaries.
    int n=1;
    while (n<na+nb-1 && n<131072) n*=2;
    const int block=n>=na+nb-1 ? n : n/2;
    using Spectrum=std::vector<AVComplexFloat>;
    Spectrum input(n), left(n), product(n);
    Transform forward(n,0), inverse(n,1);
    std::vector<Spectrum> right;
    Audio scores(end-begin+1);
    for(int64_t j=0;j<nb;j+=block) {
        checkStop(cancel);
        std::fill(input.begin(),input.end(),AVComplexFloat{});
        for(int k=0;k<block && j+k<nb;++k) input[k].re=b[j+k];
        auto& freq=right.emplace_back(n);
        forward.fn(forward.context,freq.data(),input.data(),sizeof(AVComplexFloat));
    }
    for(int64_t i=0;i<na;i+=block) {
        std::fill(input.begin(),input.end(),AVComplexFloat{});
        for(int k=0;k<block && i+k<na;++k) input[k].re=a[na-1-i-k];
        forward.fn(forward.context,left.data(),input.data(),sizeof(AVComplexFloat));
        for(int64_t j=0;j<nb;j+=block) {
            checkStop(cancel);
            const int64_t lag=i+j-na+1;
            const auto lo=std::max<int64_t>(begin,lag), hi=std::min<int64_t>(end,lag+n-1);
            if(lo>hi) continue;
            auto& freq=right[j/block];
            for(int k=0;k<n;++k) {
                const auto x=left[k], y=freq[k];
                product[k]={(x.re*y.re-x.im*y.im)/n,(x.re*y.im+x.im*y.re)/n};
            }
            inverse.fn(inverse.context,input.data(),product.data(),sizeof(AVComplexFloat));
            for(auto k=lo;k<=hi;++k) scores[k-begin]+=input[k-lag].re;
        }
    }
    int peak=begin;
    auto score=[&](int i){ return scores[i-begin]; };
    for(int i=begin;i<=end;++i) if(score(i)>=score(peak)) peak=i;
    require(score(peak)>1e-6,"audio_unusable","未找到有效共同声音");
    float second=0;
    for(int i=begin;i<=end;++i)
        if(std::abs(i-peak)>std::max(1,100/window)) second=std::max(second,score(i));
    Hit result{int64_t(peak)*window,std::clamp(1.-second/score(peak),0.,1.)};
    // Inspect three independent regions near the match. Only strong nearby
    // peaks are evidence of drift; quiet sections remain unmeasured.
    const int start=std::max(0,-peak), count=std::min(na,nb-peak)-start;
    const int radius=std::max(1,250/window), span=std::min(count/3,10000/window);
    if(span>2*radius+8) for(int i=0;i<3;++i) {
        int at=start+(count-span)*i/2;
        double best=-1; int delta=0;
        for(int d=-radius;d<=radius;++d) {
            double xy=0,xx=0,yy=0;
            for(int j=at+radius;j<at+span-radius;++j) {
                const double x=a[j],y=b[j+peak+d];
                xy+=x*y;xx+=x*x;yy+=y*y;
            }
            if(xx*yy<=1e-10) continue;
            const double s=xy/std::sqrt(xx*yy);
            if(s>best) {best=s;delta=d;}
        }
        if(best<.35) result.residuals.push_back(nullptr);
        else {
            result.residuals.push_back(delta*window);
            if(std::abs(delta*window)*rate.toDouble()>1000.) result.drift=true;
        }
    }
    return result;
}

struct Part {
    std::string asset;
    Path path;
    media::SourceInfo probe;
    int64_t first{}, last{};
    std::string digest;
    bool video{}, audio{};
};
struct Angle {
    std::string name;
    std::vector<Part> parts;
    bool video{}, audio{};
};
struct Plan {
    std::vector<Angle> cameras;
    J alignment=J::array(), warnings=J::array();
    bool review{};
    int audio{};
    int64_t span{};
};

Part readPart(Store& store,const J& item,Rational rate,bool verify,Token cancel) {
    keys(item,{"assetVersionId","offsetMs","adjustMs"});
    Part p;
    p.asset=id(item,"assetVersionId");
    auto a=store.getAsset(p.asset);
    require(a.has_value(),"asset_missing","机位素材不存在，请重新选择");
    if(a->relativePath && !a->relativePath->empty()) {
        auto rel=pathFromUtf8(*a->relativePath).lexically_normal();
        require(!rel.has_root_path() && !rel.empty() && *rel.begin()!="..","invalid_media","工程素材路径异常");
        p.path=store.root()/rel;
        if (std::filesystem::is_regular_file(p.path)) {
            const auto check=std::filesystem::canonical(p.path).lexically_relative(std::filesystem::canonical(store.root()));
            require(!check.empty() && *check.begin()!="..","invalid_media","工程素材路径越界");
        } else p.path.clear();
    }
    if(p.path.empty() && a->originalPath) p.path=pathFromUtf8(*a->originalPath);
    require(p.path.is_absolute() && std::filesystem::is_regular_file(p.path),"media_offline","机位原片离线，请先重链");
    p.digest=a->sha256.value_or("");
    require(p.digest.size()==64 && (!a->byteSize || uintmax_t(*a->byteSize)==std::filesystem::file_size(p.path)),
            "media_changed","机位原片身份有变，请核对原片");
    if(verify) {
        const auto digest=project::sha256File(p.path,cancel);
        checkStop(cancel);
        require(digest==p.digest,"media_changed","机位原片已变化，请重新导入");
    }
    p.probe=media::probeLocal(p.path,rate);
    p.video=p.probe.video && !p.probe.still;
    p.audio=p.probe.audio;
    p.last=a->frames(rate);
    require((p.video||p.audio) && p.last>0,"invalid_media","机位需要有时长的视频或音频");
    return p;
}

Rational tcSeconds(const Part& p) {
    require(!p.probe.timecodeConflict && p.probe.timecodeFrame>=0 && p.probe.fps.num>0,
            "missing_timecode","缺少可靠的起始时间码，请改用声音或手动对齐");
    return Rational::reduced(mulDivRound(p.probe.timecodeFrame,p.probe.fps.den,1),p.probe.fps.num);
}

Plan align(Store& store,const J& args,Rational rate,Token cancel) {
    Plan out;
    auto mode=args.value("alignMode","timecode");
    const auto maxMs=field(args,"maxOffsetMs",600000);
    const auto window=field(args,"envelopeFrameMs",10);
    double confidence=args.value("minConfidence",.18);
    require((mode=="audio" || mode=="manual" || mode=="timecode") && maxMs>=0 &&
            window>=5 && window<=INT_MAX && confidence>=0 && confidence<=1,"invalid_alignment","请检查对齐模式及搜索范围");
    const auto& cameras=args.at("cameras");
    require(cameras.is_array() && cameras.size()>=2,"need_cameras","请选择至少两个机位");
    std::set<std::string> names,assets;
    bool anyVideo=false;
    Audio reference;
    for(const auto& c:cameras) {
        keys(c,{"cameraId","parts"});
        auto& angle=out.cameras.emplace_back();
        angle.name=id(c,"cameraId");
        require(names.insert(angle.name).second && c.at("parts").is_array() && !c.at("parts").empty(),
                "invalid_camera","请为每个机位设置独立标识并选择素材");
        for(const auto& item:c.at("parts")) {
            checkStop(cancel);
            auto p=readPart(store,item,rate,args.at("action")=="commit",cancel);
            require(assets.insert(p.asset).second,"duplicate_asset","机位素材不能重复");
            const bool main=out.cameras.size()==1 && angle.parts.empty();
            const auto adjust=field(item,"adjustMs");
            require(!item.contains("offsetMs") || mode=="manual","invalid_alignment","自动对齐仅接受手调修正量");
            if(angle.parts.empty()) {angle.video=p.video;angle.audio=p.audio;}
            require(angle.video==p.video,"media_kind_mismatch","同一机位不能混用纯音频和视频");
            angle.audio=angle.audio && p.audio;
            anyVideo|=p.video;
            Hit hit{0,1.};
            int audioStream=-1;
            Rational offset{0,1};
            if(mode=="manual") {
                require(main || item.contains("offsetMs"),"missing_offset","请指定每段相对主机的偏移毫秒");
                offset={field(item,"offsetMs"),1000};
            } else if(mode=="timecode") {
                auto seconds=tcSeconds(p);
                if(!main) {
                    offset=addRationals(tcSeconds(out.cameras.front().parts.front()),{-seconds.num,seconds.den});
                    require(std::abs(offset.toDouble())<43200,"ambiguous_day","时间码跨日或时钟差异过大，请手动核对");
                }
            } else {
                require(p.audio,"audio_missing","机位缺少现场声，请改用时间码或手动对齐");
                auto audio=media::alignmentEnvelope(p.path,int(window),cancel,&audioStream);
                checkStop(cancel);
                require(!audio.empty(),"audio_unusable","机位无可辨识的声音，请改用时间码或手动对齐");
                if(main) reference=std::move(audio);
                else {
                    hit=correlate(reference,audio,int(window),maxMs,rate,cancel);
                    offset={hit.offsetMs,1000};
                }
            }
            require(!main || (offset.num==0 && adjust==0),"invalid_reference","主机第一段是对齐基准，偏移应为 0");
            require(abs64(offset.num)<uint64_t(INT64_MAX) && abs64(adjust)<uint64_t(INT64_MAX),"invalid_offset","偏移超出范围");
            offset=addRationals(offset,{adjust,1000});
            const auto shift=ticksToProjectFrame(offset.num,{1,offset.den},rate);
            require(abs64(shift)<=INT32_MAX,"invalid_offset","机位偏移超出工程时长");
            if (mode=="timecode" && !main &&
                std::abs(shift)>out.cameras.front().parts.front().last+p.last)
                out.warnings.push_back(p.asset+" 时间码偏移超过两段时长之和，疑似未同源");
            p.first=-shift;
            p.last+=p.first;
            const bool review=hit.confidence<confidence || hit.drift;
            out.review|=review;
            if(review) out.warnings.push_back(p.asset+(hit.drift?" 首中尾同步偏差超限":" 置信度低，请核对声音"));
            out.alignment.push_back({{"method",mode},{"streamIndex",p.probe.streamIndex},
                {"audioStreamIndex",audioStream<0 ? J(nullptr) : J(audioStream)},{"timecode",p.probe.timecode},
                {"cameraId",angle.name},{"assetVersionId",p.asset},{"offsetMs",mulDivRound(offset.num,1000,offset.den)},
                {"offsetFrames",shift},{"adjustMs",adjust},{"confidence",hit.confidence},{"residualsMs",hit.residuals},
                {"reviewRequired",review},{"kind",p.video?"video":"audio"},{"firstFrame",p.first},{"endFrame",p.last}});
            angle.parts.push_back(std::move(p));
        }
        std::sort(angle.parts.begin(),angle.parts.end(),[](const auto& a,const auto& b){return a.first<b.first;});
        for(size_t j=1;j<angle.parts.size();++j)
            require(angle.parts[j-1].last<=angle.parts[j].first,"camera_overlap","同一机位的多个文件重叠，请调整偏移");
    }
    require(anyVideo,"no_video","至少需要一个视频机位");
    const auto audio=args.value("audioCameraId",out.cameras.front().name);
    auto it=std::find_if(out.cameras.begin(),out.cameras.end(),[&](auto& a){return a.name==audio;});
    require(it!=out.cameras.end() && it->audio,"invalid_main_audio","主音轨缺少录音，请选择有声音的机位");
    out.audio=int(it-out.cameras.begin());
    out.span=out.cameras.front().parts.back().last;
    require(out.span>0 && out.span<=INT32_MAX,"invalid_duration","主机时长无效");
    return out;
}

struct Segment {
    int64_t begin{},end{},source{};
    bool review{};
    std::vector<int> full;
    int selected{-1};
    std::string reason;
};
bool covers(const Angle& a,int64_t start,int64_t end) {
    for(const auto& p:a.parts) {
        if(p.last<=start) continue;
        if(p.first>start) return false;
        start=p.last;
        if(start>=end) return true;
    }
    return false;
}

// Explicit ranges describe the retained main-camera edits. Their boundaries
// stay fixed. Ordinary subtitle cuts require two frames of head and tail.
std::vector<Segment> layout(const Plan& plan,const J& args,const Sequence& seq) {
    auto fps=seq.frameRate;
    auto threshold=args.value("thresholdSeconds",3.);
    require(std::isfinite(threshold) && threshold>=0,"invalid_threshold","切换间隔不能为负");
    auto at=field(args,"startFrame");
    require(at>=0 && at<=INT32_MAX,"invalid_start","请检查起始帧");
    J ranges=args.value("ranges",J::array({{{"begin",0},{"end",plan.span}}}));
    require(ranges.is_array() && !ranges.empty(),"invalid_ranges","请选择主机保留区间");
    std::set<int64_t> cuts,cues;
    for(auto& c:seq.captions) if(!c.title) cues.insert(c.begin);
    cuts=cues;
    if(args.contains("cutFrames")) {
        require(args.at("cutFrames").is_array(),"invalid_cuts","请用帧号数组设置切点");
        for(auto& f:args.at("cutFrames")) {
            auto n=integer(f);
            require(n>=0 && n<=INT32_MAX,"invalid_cuts","请检查切点帧号");
            cuts.insert(n);
        }
    }
    std::vector<Segment> segments;
    const auto& cams=plan.cameras;
    std::vector<int> video;
    for(int i=0;i<int(cams.size());++i) if(cams[i].video) video.push_back(i);
    for(auto& range:ranges) {
        keys(range,{"begin","end","review","discard"});
        const int64_t first=integer(range.at("begin")), last=integer(range.at("end"));
        require(first>=0 && first<last && last<=plan.span && last-first<=INT32_MAX-at,
                "invalid_ranges","主机选段超出素材或工程范围");
        const auto end=at+(last-first);
        const auto origin=at;
        const bool review=range.value("review",false)||range.value("discard",false);
        auto emitSegment=[&](int64_t boundary) {
            const auto source=first+at-origin;
            auto& seg=segments.emplace_back(Segment{at,boundary,source,review});
            for(auto i:video) if(covers(cams[i],source,source+boundary-at)) seg.full.push_back(i);
            require(!seg.full.empty(),"picture_gap","第 "+std::to_string(at)+" 帧起无完整机位画面，请调整切点或排除缺口");
            require(covers(cams[plan.audio],source,source+boundary-at),"audio_gap","主音轨在第 "+std::to_string(at)+" 帧起有缺口，请调整选段或更换主音轨");
            at=boundary;
        };
        for(auto it=cuts.upper_bound(at);it!=cuts.end() && *it<end;++it)
            if(*it-at>=2 && end-*it>=2) emitSegment(*it);
        emitSegment(end);
    }
    std::vector<std::vector<int>> groups;
    std::vector<int64_t> cueList(cues.begin(),cues.end());
    int unit=-1,cue=-1;
    int64_t frames=0;
    for(int i=0;i<int(segments.size());++i) {
        const auto& s=segments[i];
        if(s.review) continue;
        while(cue+1<int(cueList.size()) && cueList[cue+1]<=s.begin+1) ++cue;
        const auto next=cues.empty()?i:std::max(0,cue);
        if(groups.empty() || (next!=unit && frames*fps.den>=threshold*fps.num)) {
            groups.emplace_back();
            frames=0;
        }
        groups.back().push_back(i);
        frames+=s.end-s.begin;
        unit=next;
    }
    if(groups.size()>1 && frames*fps.den<threshold*fps.num) {
        auto tail=std::move(groups.back());groups.pop_back();
        groups.back().insert(groups.back().end(),tail.begin(),tail.end());
    }
    auto choose=[&](int first,const std::vector<int>& indices) {
        for(int step=0;step<int(video.size());++step) {
            int index=(first+step)%int(video.size());
            if(std::all_of(indices.begin(),indices.end(),[&](int i){
                auto& list=segments[i].full;
                return std::find(list.begin(),list.end(),video[index])!=list.end();
            })) return index;
        }
        return -1;
    };
    int previous=-1;
    for(const auto& group:groups) {
        int full=choose(previous+1,group);
        for(auto i:group) {
            previous=full>=0?full:choose(std::max(previous,0),{i});
            segments[i].selected=video.at(previous);
            segments[i].reason=full>=0?"整组覆盖":"逐段覆盖";
        }
    }
    int hold=groups.empty()?0:int(std::find(video.begin(),video.end(),segments[groups.front().front()].selected)-video.begin());
    const auto hints=args.value("suggestions",J::array());
    require(hints.is_array(),"invalid_suggestions","请用数组指定机位建议");
    std::set<int64_t> provided;
    for(auto& hint:hints) {
        keys(hint,{"frame","cameraId","reason"});
        auto frame=integer(hint.at("frame"));
        auto shot=std::find_if(segments.begin(),segments.end(),[&](auto& s){return s.begin==frame;});
        require(shot!=segments.end() && provided.insert(frame).second,"invalid_suggestions","建议应指向唯一的分段起始帧");
        auto name=id(hint,"cameraId");
        auto index=std::find_if(shot->full.begin(),shot->full.end(),[&](int k){return cams[k].name==name;});
        require(index!=shot->full.end(),"angle_unavailable","建议的机位不能覆盖整段");
        shot->selected=*index;
        shot->reason=hint.value("reason","指定机位");
    }
    for(int i=0;i<int(segments.size());++i) {
        auto& s=segments[i];
        if(s.selected<0) {
            hold=choose(hold,{i});
            s.selected=video.at(hold);
            s.reason="保留邻近画面";
        } else hold=int(std::find(video.begin(),video.end(),s.selected)-video.begin());
    }
    return segments;
}

J stage(const Sequence& seq,const Plan& plan,const std::vector<Segment>& segments,EditBatch& batch,Token cancel) {
    const auto& cams=plan.cameras;
    auto group="mc-"+project::sha256Bytes(J::array({batch.projectId,batch.sequenceId,batch.requestId}).dump()).substr(0,24);
    std::vector<std::string> v(cams.size()),a(cams.size());
    int base=-1, nextV=0, nextA=0, serial=0;
    auto allocate=[&](bool video) {
        int& next=video?nextV:nextA;
        auto& tracks=video?seq.videoTracks:seq.audioTracks;
        if(next<int(tracks.size())) {
            auto& tr=tracks[next++];
            require(!tr.locked,"track_locked","目标轨道已锁定");
            require(!tr.hidden && !tr.muted && !tr.solo,"track_unavailable","请先恢复目标轨道的显示与监听");
            return tr.trackId;
        }
        auto tid=std::string(video?"V":"A")+std::to_string(++next);
        if(findTrack(seq,tid)) tid=group+"-"+tid;
        batch.operations.emplace_back(AddTrack{tid,video?TrackKind::Video:TrackKind::Audio});
        return tid;
    };
    for(int i=0;i<int(cams.size());++i) {
        if(cams[i].video) { if(base<0) base=i; v[i]=allocate(true); }
        if(std::any_of(cams[i].parts.begin(),cams[i].parts.end(),[](auto& p){return p.audio;})) a[i]=allocate(false);
    }
    std::vector<int> placed(cams.size());
    J shots=J::array(),skipped=J::array();
    int index=0;
    for(auto& s:segments) {
        checkStop(cancel);
        auto sid=group+"-"+std::to_string(++index);
        J available=J::array(),layers=J::array();
        for(auto n:s.full) available.push_back(cams[n].name);
        for(int i=0;i<int(cams.size());++i) {
            const auto& angle=cams[i];
            bool any=false;
            for(auto& p:angle.parts) {
                auto intersection=HalfOpenRange{p.first,p.last}.intersection({s.source,s.source+s.end-s.begin});
                if(!intersection) continue;
                any=true;
                ++placed[i];
                const auto source=intersection->begin-p.first;
                const auto begin=s.begin+(intersection->begin-s.source);
                HalfOpenRange target{begin,begin+intersection->duration()};
                const Rational tb{seq.frameRate.den,seq.frameRate.num};
                auto put=[&](const std::string& track,bool video) {
                    std::string clip=sid+"-c"+std::to_string(++serial);
                    InsertClip ins{track,clip,p.asset,target,{source,tb},{source+target.duration(),tb},{}};
                    batch.operations.emplace_back(ins);
                    if(video) {
                        const bool enabled=i==base || i==s.selected;
                        batch.operations.emplace_back(SetClipMembership{clip,{}, {},true,enabled});
                        layers.push_back({{"clipId",clip},{"cameraId",angle.name},{"trackId",track},
                            {"assetVersionId",p.asset},{"begin",target.begin},{"end",target.end},{"source",source},
                            {"base",i==base}});
                    } else if(i!=plan.audio) {
                        AudioParams audio;audio.muted=true;
                        batch.operations.emplace_back(SetAudioParams{clip,audio});
                    }
                };
                if(p.video) put(v[i],true);
                if(p.audio) put(a[i],false);
            }
            if(!any || !covers(angle,s.source,s.source+s.end-s.begin))
                skipped.push_back({{"cameraId",angle.name},{"frame",s.begin},{"partial",any}});
        }
        shots.push_back({{"begin",s.begin},{"end",s.end},{"source",s.source},{"available",available},
                         {"cameraId",cams[s.selected].name},{"reason",s.reason},{"layers",layers}});
    }
    for(int i=0;i<int(cams.size());++i)
        require(placed[i]>0,"no_overlap",cams[i].name+" 与主机保留片段没有有效重叠");
    return {{"groupId",group},{"segments",shots},{"gaps",skipped},{"audioCameraId",cams[plan.audio].name}};
}

bool exactLayer(const Clip* c,const J& layer,const Sequence& seq) {
    const Rational tb{seq.frameRate.den,seq.frameRate.num};
    return c && c->trackId==id(layer,"trackId") && c->assetVersionId==id(layer,"assetVersionId") &&
        c->timeline.begin==integer(layer.at("begin")) && c->timeline.end==integer(layer.at("end")) &&
        c->sourceStart.timeBase==tb && c->sourceEnd.timeBase==tb &&
        c->sourceStart.pts==integer(layer.at("source")) && c->sourceEnd.pts==c->sourceStart.pts+c->timeline.duration() &&
        !c->speed && c->pictureOnly;
}

// Membership is re-derived from live clips. Undoing creation removes the
// visible group; undoing a switch restores its previous on-air angle.
J groups(Store& store,const Sequence& seq) {
    auto stmt=project::prepare(store.raw(),
        "SELECT json_extract(payload,'$.multicamJson') FROM edit_batch "
        "WHERE sequence_id=? AND status='committed' AND json_valid(payload) AND instr(payload,'multicamJson')>0 ORDER BY new_revision DESC");
    project::bindText(stmt.get(),1,seq.sequenceId);
    J result=J::array();
    for(;;) {
        int rc=sqlite3_step(stmt.get()); project::check(rc,store.raw(),"multicam history");
        if(rc==SQLITE_DONE) break;
        auto raw=project::columnText(stmt.get(),0);
        if(raw.empty()) continue;
        auto meta=J::parse(raw);
        if(meta.at("request").at("action")!="commit") continue;
        auto& g=meta.at("result");
        bool exists=false;
        for(auto& s:g.at("segments")) {
            bool stale=false;
            std::string onAir;
            for(auto& layer:s.at("layers")) {
                auto* c=findClip(seq,id(layer,"clipId"));
                exists|=c!=nullptr;
                if(!exactLayer(c,layer,seq)) { stale=true;continue; }
                if(c->enabled) onAir=layer.at("cameraId").get<std::string>();
            }
            s["stale"]=stale || onAir.empty();
            s["cameraId"]=onAir;
        }
        if(exists) {
            g["settings"]=meta.at("request");
            result.push_back(std::move(g));
        }
    }
    return result;
}

J changeAngle(Store& store,const J& args,const Sequence& seq,EditBatch& batch) {
    auto target=id(args,"cameraId"), group=id(args,"groupId");
    auto frame=integer(args.at("frame"));
    for(auto& g:groups(store,seq)) if(g.at("groupId")==group) {
        for(auto& shot:g.at("segments")) {
            if(frame<integer(shot.at("begin")) || frame>=integer(shot.at("end"))) continue;
            require(!shot.at("stale").get<bool>(),"stale_group","机位片段已移动或改变，请核对当前时间线");
            const auto& options=shot.at("available");
            require(std::find(options.begin(),options.end(),target)!=options.end(),"angle_unavailable","该机位未覆盖所选区间");
            require(shot.at("cameraId")!=target,"unchanged","当前已显示该机位");
            for(auto& layer:shot.at("layers")) {
                const auto* c=findClip(seq,id(layer,"clipId"));
                const auto* track=findTrack(seq,c->trackId);
                require(track && !track->locked && !track->hidden,"track_locked","机位轨道已锁定或隐藏");
                bool enabled=layer.at("base").get<bool>() || layer.at("cameraId")==target;
                if(c->enabled!=enabled)
                    batch.operations.emplace_back(SetClipMembership{c->clipId,c->groupId,c->linkGroupId,true,enabled});
            }
            require(!batch.operations.empty(),"stale_group","机位状态已改变，请刷新");
            return {{"groupId",group},{"begin",shot.at("begin")},{"end",shot.at("end")},{"cameraId",target}};
        }
    }
    throw Failure{"group_missing","播放头不在有效的机位组内"};
}

J inspect(Store& store,const Sequence& seq,const J& args) {
    project::SearchQuery q;
    q.limit=-1;
    q.text=args.value("search","");
    J items=J::array();
    for(const auto& item:store.binPage(q,J::object())) {
        auto& a=item.asset;
        if(a.kind==project::MediaKind::Image) continue;
        items.push_back({{"assetVersionId",a.assetVersionId},{"label",a.alias},{"folder",item.folder},
                          {"hasAudio",a.hasAudio},{"kind",a.kindName()}});
    }
    return {{"ok",true},{"revision",seq.revision},{"assets",items},{"groups",groups(store,seq)}};
}

J replay(Store& store,const J& args,const EditBatch& batch) {
    auto stmt=project::prepare(store.raw(),
        "SELECT payload,receipt FROM edit_batch WHERE request_id=? AND status='committed'");
    project::bindText(stmt.get(),1,batch.requestId);
    int rc=sqlite3_step(stmt.get());project::check(rc,store.raw(),"multicam replay");
    if(rc==SQLITE_DONE) return nullptr;
    auto body=J::parse(project::columnText(stmt.get(),0));
    auto meta=J::parse(body.value("multicamJson","{}"));
    require(meta.contains("request") && meta.at("request")==args &&
            body.at("projectId")==batch.projectId && body.at("sequenceId")==batch.sequenceId,
            "request_payload_conflict","请求编号已用于不同操作");
    auto receipt=J::parse(project::columnText(stmt.get(),1));
    auto result=meta.at("result");
    for(auto k:{"receiptId","revision","undoToken"}) result[k]=receipt.at(k);
    result["ok"]=true;
    result["replayed"]=true;
    return result;
}

J execute(Store& store,const J& args,Token cancel) {
    checkStop(cancel);
    const auto action=id(args,"action");
    const bool writing=action=="commit" || action=="switch";
    require(writing || action=="align" || action=="preview" || action=="inspect" || action=="suggest",
            "invalid_action","不支持的多机位操作");
    if(action=="inspect") keys(args,{"action","sequenceId","search","runId"});
    else if(action=="switch") keys(args,{"action","sequenceId","expectedRevision","requestId","runId","groupId","frame","cameraId"});
    else keys(args,{"action","sequenceId","expectedRevision","requestId","runId","alignMode","cameras","audioCameraId",
                    "ranges","cutFrames","thresholdSeconds","maxOffsetMs","minConfidence","envelopeFrameMs","startFrame",
                    "suggestions","confirmReview","previewRef"});
    auto ids=store.sequenceIds();
    require(!ids.empty(),"sequence_missing","请打开有时间线的工程");
    auto seqId=args.contains("sequenceId")?id(args,"sequenceId"):ids.front();
    require(std::find(ids.begin(),ids.end(),seqId)!=ids.end(),"sequence_missing","找不到指定的时间线");
    auto seq=store.loadSequence(seqId);
    if(action=="inspect") return inspect(store,seq,args);
    EditBatch batch;
    batch.projectId=store.projectId();
    batch.sequenceId=seqId;
    batch.requestId=writing || action=="preview"?id(args,"requestId"):"mc-suggest";
    batch.expectedRevision=writing || action=="preview"?integer(args.at("expectedRevision")):seq.revision;
    if(args.contains("runId")) batch.runId=id(args,"runId");
    if(writing) {
        auto old=replay(store,args,batch);
        if(!old.is_null()) return old;
    }
    require(seq.revision==batch.expectedRevision,"revision_conflict","时间线已更新，请重新预演");
    J result;
    if(action=="switch") result=changeAngle(store,args,seq,batch);
    else {
        auto plan=align(store,args,seq.frameRate,cancel);
        auto& primary=plan.cameras.front();
        J stt=J::array();
        for(const auto& part:primary.parts) stt.push_back(part.asset);
        result={{"ok",true},{"revision",seq.revision},{"alignments",plan.alignment},{"warnings",plan.warnings},
                {"reviewRequired",plan.review},{"sttAssetVersionIds",stt}};
        if(action=="align") return result;
        auto shots=layout(plan,args,seq);
        result.update(stage(seq,plan,shots,batch,cancel));
        if(action=="suggest") return result;
        J proof=args;
        for(auto key:{"action","previewRef","confirmReview"}) proof.erase(key);
        J identities=J::array();
        for(auto& c:plan.cameras) for(auto& p:c.parts) identities.push_back({p.asset,p.digest});
        auto ref=project::sha256Bytes(J::array({store.projectId(),seqId,pathToUtf8(store.root()),proof,identities,result}).dump());
        result["previewRef"]=ref;
        if(writing) {
            require(args.value("previewRef","")==ref,"stale_preview","请先按当前机位设置预演");
            require(!plan.review || args.value("confirmReview",false),"review_required","请先核对低置信度或漂移区间");
        }
    }
    checkStop(cancel);
    auto preview=store.preview(batch);
    if(!preview.ok) throw Failure{preview.error->code,preview.error->message};
    if(!writing) return result;
    batch.multicamJson=J{{"request",args},{"result",result}}.dump();
    checkStop(cancel);
    auto commit=store.commit(batch);
    if(!commit.ok) throw Failure{commit.error->code,commit.error->message};
    result["ok"]=true;
    result["revision"]=commit.newRevision;
    result["receiptId"]=commit.receiptId;
    result["undoToken"]=commit.undoToken;
    return result;
}
} // namespace

J multicam(Store& store,const J& args,Token cancel) {
    try { return execute(store,args,cancel); }
    catch(const Failure& e) {return {{"ok",false},{"code",e.code},{"message",e.message}};}
    catch(const J::exception&) {return {{"ok",false},{"code","invalid_multicam"},{"message","请检查机位标识、区间和修订号"}};}
    catch(const std::exception&) {return {{"ok",false},{"code","multicam_failed"},{"message","无法读取机位素材或工程，请核对原片与可用空间"}};}
}

J multicamSchema() {
    return J::parse(R"schema({
      "type":"object","required":["action"],"additionalProperties":false,
      "properties":{
        "action":{"enum":["inspect","align","suggest","preview","commit","switch"],"description":"Inspect returns asset versions and live groups. Align and suggest do not write. Preview then commit identical arguments with previewRef. Switch at a project frame."},
        "sequenceId":{"type":"string"},"requestId":{"type":"string","minLength":1},
        "runId":{"type":"string"},"expectedRevision":{"type":"integer","minimum":0},"search":{"type":"string"},
        "alignMode":{"enum":["timecode","audio","manual"],"default":"timecode"},
        "cameras":{"type":"array","minItems":2,"description":"Ordered cameras, primary first. Manual offsets: camera source time = primary source time + offsetMs. Audio mode requires shared sound.",
          "items":{"type":"object","additionalProperties":false,"required":["cameraId","parts"],"properties":{
            "cameraId":{"type":"string"},"parts":{"type":"array","minItems":1,"items":{"type":"object","required":["assetVersionId"],"additionalProperties":false,
              "properties":{"assetVersionId":{"type":"string"},"offsetMs":{"type":"integer"},"adjustMs":{"type":"integer"}}}}}}},
        "audioCameraId":{"type":"string"},"maxOffsetMs":{"type":"integer","minimum":0,"default":600000},
        "envelopeFrameMs":{"type":"integer","minimum":5,"default":10},"minConfidence":{"type":"number","minimum":0,"maximum":1,"default":0.18},
        "startFrame":{"type":"integer","minimum":0},"thresholdSeconds":{"type":"number","minimum":0,"default":3},
        "cutFrames":{"type":"array","items":{"type":"integer","minimum":0}},
        "ranges":{"type":"array","minItems":1,"description":"Retained primary ranges in project frames [begin,end), in edit order.",
          "items":{"type":"object","required":["begin","end"],"additionalProperties":false,"properties":{
              "begin":{"type":"integer"},"end":{"type":"integer"},"review":{"type":"boolean"},"discard":{"type":"boolean"}}}},
        "suggestions":{"type":"array","description":"Override a shot by exact begin frame using speaker, caption or quality evidence.",
          "items":{"type":"object","required":["frame","cameraId"],"additionalProperties":false,"properties":{
              "frame":{"type":"integer"},"cameraId":{"type":"string"},"reason":{"type":"string"}}}},
        "previewRef":{"type":"string"},"confirmReview":{"type":"boolean"},
        "groupId":{"type":"string"},"frame":{"type":"integer","minimum":0},"cameraId":{"type":"string"}
      },
      "allOf":[
        {"if":{"properties":{"action":{"enum":["preview","commit","switch"]}}},"then":{"required":["requestId","expectedRevision"]}},
        {"if":{"properties":{"action":{"enum":["align","suggest","preview","commit"]}}},"then":{"required":["cameras"]}},
        {"if":{"properties":{"action":{"const":"switch"}}},"then":{"required":["groupId","frame","cameraId"]}},
        {"if":{"properties":{"action":{"const":"commit"}}},"then":{"required":["previewRef"]}}
      ]
    })schema");
}
} // namespace manduo::application
