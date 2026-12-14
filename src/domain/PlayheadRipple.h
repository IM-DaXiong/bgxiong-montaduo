#pragma once
#include "CommandApply.h"
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace montaduo {

struct PlayheadRipple {
    std::vector<Command> ops;
    std::string error;
    bool confirm{};
    int captions{}, markers{};
};

// Compose existing commands so preview, commit and undo operate on the same batch.
inline PlayheadRipple planRipple(const Sequence& seq, int64_t frame, bool left,
                                const std::unordered_set<Id>& selected, const Id& prefix) {
    PlayheadRipple plan;
    auto reject=[](std::string why) {PlayheadRipple p; p.error=std::move(why); return p;};
    std::vector<const Clip*> all, chosen, targets;
    int targeted=0;
    std::unordered_set<Id> clipIds, linkIds, groupIds;
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks) {
        targeted+=t.target;
        for (const auto& c:t.clips) {
            clipIds.insert(c.clipId);
            if (c.linkGroupId) linkIds.insert(*c.linkGroupId);
            if (c.groupId) groupIds.insert(*c.groupId);
            if (!c.timeline.contains(frame)) continue;
            all.push_back(&c);
            if (selected.contains(c.clipId)) chosen.push_back(&c);
            if (t.target) targets.push_back(&c);
        }
    }
    if (chosen.empty() && targeted>1 && targets.size()!=size_t(targeted))
        return reject("请选择一个要修剪的片段或一条目标轨");
    const auto& eligible=!chosen.empty()?chosen:targeted?targets:all;
    if (eligible.empty()) return reject("请把播放头移到目标片段内");
    const auto& focus=*eligible.front();
    auto linked=[&](const Clip& c) {return c.clipId==focus.clipId ||
        (c.linkGroupId && c.linkGroupId==focus.linkGroupId && c.timeline==focus.timeline);};
    for (auto c:eligible) if (!linked(*c)) return reject("请选择一个要修剪的片段");
    if (frame<=focus.timeline.begin) return reject("播放头已在剪辑点");
    const auto a=left?focus.timeline.begin:frame, b=left?frame:focus.timeline.end;
    const HalfOpenRange cut{a,b};
    if (!isStableId(prefix)) return reject("剪辑标识无效，请重新预演");
    plan.ops.emplace_back(SpliceRange{cut,{},prefix});
    // A group can move intact, remain intact, or be cut at matching boundaries.
    // Include peers outside the cut, even on tracks with no other affected clips.
    std::unordered_map<Id,HalfOpenRange> links, groups;
    auto aligned=[&](auto& seen,const std::optional<Id>& id,HalfOpenRange range) {
        if (!id) return true;
        if (range.end<=a) range={a,a};
        else if (range.begin>=b) range={b,b};
        return seen.try_emplace(*id,range).first->second==range;
    };
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks)
        for (const auto& c:t.clips) {
            const auto& name=t.name.empty()?t.trackId:t.name;
            if (!aligned(links,c.linkGroupId,c.timeline))
                return reject("请先对齐或解除链接片段，轨道 "+name);
            if (!aligned(groups,c.groupId,c.timeline))
                return reject("请先对齐片段或取消分组，轨道 "+name);
            if (c.timeline.end<=a) continue;
            if (t.locked) return reject("请先解锁轨道 "+name);
            if (c.timeline.begin>=b) continue;
            if (!linked(c)) plan.confirm=true;
            const bool first=c.timeline.begin<a, last=c.timeline.end>b;
            const auto rightId=first && last?prefix+"-"+c.clipId:c.clipId;
            if (first && last) {
                const auto splitId=[&](const std::optional<Id>& id)->std::optional<Id> {
                    if (!id) return {};
                    return prefix+"-"+*id;
                };
                const auto link=splitId(c.linkGroupId), group=splitId(c.groupId);
                if (clipIds.contains(rightId) || (link && linkIds.contains(*link)) ||
                    (group && groupIds.contains(*group)))
                    return reject("切分标识已存在，请重新预演，轨道 "+name);
                if (group) plan.ops.emplace_back(SetClipMembership{rightId,group,link,c.pictureOnly,c.enabled});
            }
            // Preserve the source's sub-frame offset. Rounding a one-frame duration
            // repeatedly at 29.97 fps / 48 kHz would otherwise drift by 0.4 samples per edit.
            auto boundary=[&](int64_t pos,const Id& id,HalfOpenRange kept,bool head) {
                const auto tb=c.sourceStart.timeBase, rate=seq.frameRate;
                const auto start=c.sourceStart.pts, end=c.sourceEnd.pts;
                if (start<0 || end<=start || tb!=c.sourceEnd.timeBase) return false;
                const auto offset=pos-c.timeline.begin;
                const auto origin=ticksToProjectFrame(start,tb,rate);
                if (origin>INT64_MAX-offset) return false;
                auto ticks=[&](int64_t f){return ticksToProjectFrame(f,{rate.den,rate.num},{tb.den,tb.num});};
                const auto delta=ticks(origin+offset)-ticks(origin);
                if (delta<=0 || delta>=end-start) return false;
                // SpliceRange is shared with other commands. Correct only differing
                // source boundaries in this same batch, leaving other commands alone.
                const auto legacy=mulDivRound(mulDivRound(offset,tb.den,tb.num),rate.den,rate.num);
                if (legacy>INT64_MAX-start) return false;
                if (delta!=legacy) {
                    const SourceTime edge{start+delta,tb};
                    plan.ops.emplace_back(TrimClip{id,kept,head?edge:c.sourceStart,head?c.sourceEnd:edge});
                }
                return true;
            };
            try {
                if ((first && !boundary(a,c.clipId,{c.timeline.begin,a},false)) ||
                    (last && !boundary(b,rightId,{a,c.timeline.end-cut.duration()},true)))
                    return reject("请调整剪点，源时间无法对齐，轨道 "+name);
            } catch (const std::exception&) {
                return reject("请检查素材时间基，轨道 "+name);
            }
            // Fades belong to the original outside edges. Never create a new fade at a cut.
            auto envelope=[&](const Id& id,int64_t length,bool keepIn) {
                auto v=c.transform;
                auto audio=c.audio;
                if (keepIn) {
                    v.fadeOut=0; audio.fadeOutFrames=0;
                    v.fadeIn=int(std::min<int64_t>(v.fadeIn,length));
                    audio.fadeInFrames=std::min(audio.fadeInFrames,length);
                } else {
                    v.fadeIn=0; audio.fadeInFrames=0;
                    v.fadeOut=int(std::min<int64_t>(v.fadeOut,length));
                    audio.fadeOutFrames=std::min(audio.fadeOutFrames,length);
                }
                if (v!=c.transform) plan.ops.emplace_back(SetTransform{id,v});
                if (audio!=c.audio) plan.ops.emplace_back(SetAudioParams{id,audio});
            };
            if (first) envelope(c.clipId,a-c.timeline.begin,true);
            if (last) envelope(rightId,c.timeline.end-b,false);
        }
    auto map=[&](int64_t t){return t<=a?t:t<b?a:t-(b-a);};
    std::vector<Cue> cues;
    for (auto c:seq.captions) {
        if (c.end>a) ++plan.captions;
        if (c.begin<b && c.end>a) plan.confirm=true;
        c.begin=map(c.begin); c.end=map(c.end);
        if (c.begin<c.end) cues.push_back(std::move(c));
    }
    if (plan.captions) plan.ops.emplace_back(SetCaptions{std::move(cues)});
    for (const auto& m:seq.markers) if (m.frame>=a) {
        ++plan.markers;
        if (m.frame<b) plan.confirm=true;
        plan.ops.emplace_back(SetMarker{m.frame,{}});
    }
    for (const auto& m:seq.markers) if (m.frame>=b)
        plan.ops.emplace_back(SetMarker{map(m.frame),m.name});
    return plan;
}
} // namespace montaduo
