#include "CommandApply.h"
#include "SpeedMap.h"
#include <unordered_set>
#include <sstream>
#include <cmath>
#include <charconv>
#include <unordered_set>

namespace montaduo {
namespace {

std::string failMsg(const std::string& code, const std::string& detail) { return code + ": " + detail; }

Track* requireTrack(Sequence& seq, const Id& trackId, OperationError& err, int index) {
    auto* track = findTrack(seq, trackId);
    if (!track) {
        err = {index, "track_not_found", failMsg("track_not_found", trackId)};
        return nullptr;
    }
    return track;
}

Clip* requireClip(Sequence& seq, const Id& clipId, OperationError& err, int index, Track** outTrack = nullptr) {
    for (auto* tracks : {&seq.videoTracks, &seq.audioTracks}) {
        for (auto& t : *tracks) {
            for (auto& c : t.clips) {
                if (c.clipId == clipId) {
                    if (outTrack) *outTrack = &t;
                    return &c;
                }
            }
        }
    }
    err = {index, "clip_not_found", failMsg("clip_not_found", clipId)};
    return nullptr;
}

bool ensureUnlocked(const Track& track, OperationError& err, int index) {
    if (track.locked) {
        err = {index, "track_locked", failMsg("track_locked", track.trackId)};
        return false;
    }
    return true;
}

bool ensureRange(const HalfOpenRange& range, OperationError& err, int index) {
    if (!range.valid() || range.empty()) {
        err = {index, "invalid_range", "interval must be a non-empty half-open range"};
        return false;
    }
    if (range.begin < 0) {
        err = {index, "invalid_range", "timeline begin must be >= 0"};
        return false;
    }
    return true;
}

SourceTime advanceSource(const SourceTime& start, int64_t frames, const Rational& projectRate) {
    // Convert project frames back to source ticks: ticks += frames * tb.den * pr.den / (tb.num * pr.num)
    SourceTime out = start;
    const int64_t mid = mulDivRound(frames, start.timeBase.den, start.timeBase.num);
    out.pts = start.pts + mulDivRound(mid, projectRate.den, projectRate.num);
    return out;
}

ApplyOutcome fail(Sequence seq, OperationError err) {
    ApplyOutcome o;
    o.ok = false;
    o.sequence = std::move(seq);
    o.error = std::move(err);
    return o;
}

void pushChange(ApplyOutcome& o, std::string op, Id clipId, std::optional<HalfOpenRange> before,
                std::optional<HalfOpenRange> after, Id trackId) {
    o.changes.push_back(AppliedChange{std::move(op), std::move(clipId), std::move(before), std::move(after), std::move(trackId)});
}

ApplyOutcome splice(Sequence seq,const SpliceRange& cmd,int index) {
    ApplyOutcome result;
    auto& err=result.error;
    const auto cut=cmd.timeline;
    if (!ensureRange(cut,err,index)) return fail(std::move(seq),err);
    if (!isStableId(cmd.splitPrefix) || (cmd.gapsOnly && cmd.openSpace))
        return fail(std::move(seq),{index,"invalid_splice","invalid split prefix or splice mode"});
    for (const auto& id:cmd.tracks)
        if (!requireTrack(seq,id,err,index)) return fail(std::move(seq),err);
    result.sequence=seq;
    std::unordered_set<Id> generated;
    const auto boundary=cmd.openSpace ? cut.begin : cut.end;
    const auto delta=cmd.openSpace ? cut.duration() : -cut.duration();
    bool changed=false;
    for (auto* tracks:{&result.sequence.videoTracks,&result.sequence.audioTracks}) for (auto& t:*tracks) {
        if (!cmd.tracks.empty() && std::find(cmd.tracks.begin(),cmd.tracks.end(),t.trackId)==cmd.tracks.end()) {
            for (const auto& c:t.clips) if (c.timeline.end>cut.begin && c.linkGroupId)
                for (const auto& id:cmd.tracks) for (const auto& peer:findTrack(seq,id)->clips)
                    if (peer.timeline.end>cut.begin && peer.linkGroupId==c.linkGroupId)
                        return fail(std::move(seq),{index,"linked_scope","include linked tracks"});
            continue;
        }
        std::vector<Clip> kept;
        for (const auto& c:t.clips) {
            const auto before=c.timeline;
            if (before.end<=cut.begin) { kept.push_back(c); continue; }
            if (!ensureUnlocked(t,err,index)) return fail(std::move(seq),err);
            if (cmd.gapsOnly && before.begin<cut.end)
                return fail(std::move(seq),{index,"occupied_gap",c.clipId});
            if (delta>0 && before.end>INT32_MAX-delta)
                return fail(std::move(seq),{index,"invalid_range","timeline overflow"});
            changed=true;
            const bool left=before.begin<cut.begin;
            if (left) {
                auto piece=c;
                piece.timeline.end=cut.begin;
                piece.sourceEnd=advanceSource(c.sourceStart,piece.timeline.duration(),seq.frameRate);
                pushChange(result,"trimLeft",piece.clipId,before,piece.timeline,t.trackId);
                kept.push_back(piece);
            }
            if (before.end>boundary) {
                auto piece=c;
                if (left) {
                    piece.clipId=cmd.splitPrefix+"-"+c.clipId;
                    if (findClip(seq,piece.clipId) || !generated.insert(piece.clipId).second)
                        return fail(std::move(seq),{index,"duplicate_clip",piece.clipId});
                    if (c.linkGroupId) piece.linkGroupId=cmd.splitPrefix+"-"+*c.linkGroupId;
                    result.newClipIds.push_back(piece.clipId);
                }
                const auto start=std::max(boundary,before.begin);
                if (start>before.begin) piece.sourceStart=advanceSource(c.sourceStart,start-before.begin,seq.frameRate);
                piece.timeline={start+delta,before.end+delta};
                pushChange(result,"rippleMove",piece.clipId,before,piece.timeline,t.trackId);
                kept.push_back(piece);
            } else if (!left) pushChange(result,"extract",c.clipId,before,std::nullopt,t.trackId);
        }
        t.clips=std::move(kept);
        sortClips(t);
    }
    if (!changed && !cmd.openSpace) return fail(std::move(seq),{index,"empty_range","no affected clips"});
    if (delta != 0) {
        for (auto& m : result.sequence.markers) {
            if (m.frame >= boundary) m.frame = std::max<int64_t>(0, m.frame + delta);
        }
        for (auto& cue : result.sequence.captions) {
            if (cue.begin >= boundary) {
                cue.begin = std::max<int64_t>(0, cue.begin + delta);
                cue.end = std::max<int64_t>(cue.begin, cue.end + delta);
            }
        }
    }
    result.ok=true;
    return result;
}

ApplyOutcome applyInsert(Sequence seq, const InsertClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    if (!isStableId(cmd.clipId) || !isStableId(cmd.assetVersionId) || !isStableId(cmd.trackId)) {
        return fail(std::move(o.sequence), {index, "invalid_id", "insert requires stable ids"});
    }
    if (findClip(o.sequence, cmd.clipId)) {
        return fail(std::move(o.sequence), {index, "duplicate_clip", cmd.clipId});
    }
    if (!ensureRange(cmd.timeline, o.error, index)) return fail(std::move(o.sequence), o.error);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (hasCollision(*track, cmd.timeline)) {
        return fail(std::move(o.sequence), {index, "collision", "ordinary insert refuses occupied ranges"});
    }
    Clip clip;
    clip.clipId = cmd.clipId;
    clip.assetVersionId = cmd.assetVersionId;
    clip.trackId = cmd.trackId;
    clip.timeline = cmd.timeline;
    clip.sourceStart = cmd.sourceStart;
    clip.sourceEnd = cmd.sourceEnd;
    clip.linkGroupId = cmd.linkGroupId;
    track->clips.push_back(clip);
    sortClips(*track);
    o.newClipIds.push_back(cmd.clipId);
    pushChange(o, "insertClip", cmd.clipId, std::nullopt, cmd.timeline, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyOverwrite(Sequence seq, const OverwriteClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    if (!ensureRange(cmd.timeline, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!isStableId(cmd.clipId)) return fail(std::move(o.sequence), {index, "invalid_id", "overwrite requires clip id"});
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);

    // Trim or delete existing clips that overlap the overwrite window (explicit overwrite only).
    std::vector<Clip> kept;
    kept.reserve(track->clips.size() + 1);
    for (auto& existing : track->clips) {
        if (!existing.timeline.overlaps(cmd.timeline)) {
            kept.push_back(std::move(existing));
            continue;
        }
        const auto before = existing.timeline;
        // Left remainder
        if (existing.timeline.begin < cmd.timeline.begin) {
            Clip left = existing;
            left.clipId = existing.clipId;  // keep original on the left remainder
            left.timeline = {existing.timeline.begin, cmd.timeline.begin};
            left.sourceEnd = advanceSource(existing.sourceStart, left.timeline.duration(), o.sequence.frameRate);
            pushChange(o, "overwriteTrim", left.clipId, before, left.timeline, track->trackId);
            kept.push_back(std::move(left));
        }
        // Right remainder
        if (existing.timeline.end > cmd.timeline.end) {
            Clip right = existing;
            const auto overlapStart = std::max(existing.timeline.begin, cmd.timeline.begin);
            const auto cutFrames = cmd.timeline.end - existing.timeline.begin;
            if (existing.timeline.begin < cmd.timeline.begin) {
                // left remainder kept the original id; right gets a deterministic suffix
                right.clipId = existing.clipId + "#r" + std::to_string(cmd.timeline.end);
                o.newClipIds.push_back(right.clipId);
            }
            right.timeline = {cmd.timeline.end, existing.timeline.end};
            right.sourceStart = advanceSource(existing.sourceStart, cmd.timeline.end - before.begin, o.sequence.frameRate);
            pushChange(o, "overwriteTrimRight", right.clipId, before, right.timeline, track->trackId);
            kept.push_back(std::move(right));
            (void)overlapStart;
            (void)cutFrames;
        } else if (existing.timeline.begin >= cmd.timeline.begin) {
            pushChange(o, "overwriteDelete", existing.clipId, before, std::nullopt, track->trackId);
        }
    }
    if (findClip(o.sequence, cmd.clipId) && std::none_of(kept.begin(), kept.end(), [&](const Clip& c) { return c.clipId == cmd.clipId; })) {
        // original was fully overwritten; id can be reused
    } else if (std::any_of(kept.begin(), kept.end(), [&](const Clip& c) { return c.clipId == cmd.clipId; })) {
        return fail(std::move(o.sequence), {index, "duplicate_clip", cmd.clipId});
    }
    Clip clip;
    clip.clipId = cmd.clipId;
    clip.assetVersionId = cmd.assetVersionId;
    clip.trackId = cmd.trackId;
    clip.timeline = cmd.timeline;
    clip.sourceStart = cmd.sourceStart;
    clip.sourceEnd = cmd.sourceEnd;
    clip.linkGroupId = cmd.linkGroupId;
    kept.push_back(std::move(clip));
    track->clips = std::move(kept);
    sortClips(*track);
    o.newClipIds.push_back(cmd.clipId);
    pushChange(o, "overwriteClip", cmd.clipId, std::nullopt, cmd.timeline, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyReplace(Sequence seq, const ReplaceClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto before = clip->timeline;
    // Keep landing, length, transform and independent audio; only swap the version and source window.
    const auto duration = clip->timeline.duration();
    clip->assetVersionId = cmd.assetVersionId;
    clip->sourceStart = cmd.sourceStart;
    clip->sourceEnd = cmd.sourceEnd;
    const auto srcDurTicks = cmd.sourceEnd.pts - cmd.sourceStart.pts;
    if (srcDurTicks <= 0) {
        return fail(std::move(o.sequence), {index, "insufficient_source", "replacement source range is empty"});
    }
    (void)duration;
    pushChange(o, "replaceClip", cmd.clipId, before, clip->timeline, clip->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyMove(Sequence seq, const MoveClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* from = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &from);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*from, o.error, index)) return fail(std::move(o.sequence), o.error);
    auto* to = requireTrack(o.sequence, cmd.toTrackId, o.error, index);
    if (!to) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*to, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (from->kind != to->kind) {
        return fail(std::move(o.sequence), {index, "incompatible_track", "cannot move a clip to a different media kind"});
    }
    const auto duration = clip->timeline.duration();
    HalfOpenRange dest{cmd.toBegin, cmd.toBegin + duration};
    if (!ensureRange(dest, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (hasCollision(*to, dest, cmd.clipId)) {
        return fail(std::move(o.sequence), {index, "collision", "move refuses occupied destination"});
    }
    const auto before = clip->timeline;
    Clip moved = *clip;
    moved.trackId = cmd.toTrackId;
    moved.timeline = dest;
    from->clips.erase(std::remove_if(from->clips.begin(), from->clips.end(),
                                     [&](const Clip& c) { return c.clipId == cmd.clipId; }),
                      from->clips.end());
    to->clips.push_back(std::move(moved));
    sortClips(*from);
    sortClips(*to);
    pushChange(o, "moveClip", cmd.clipId, before, dest, cmd.toTrackId);
    o.ok = true;
    return o;
}

ApplyOutcome applySplit(Sequence seq, const SplitClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!clip->timeline.contains(cmd.atTimelineFrame)) {
        return fail(std::move(o.sequence), {index, "split_out_of_range", "split point must lie inside the clip"});
    }
    if (cmd.atTimelineFrame == clip->timeline.begin) {
        return fail(std::move(o.sequence), {index, "split_out_of_range", "split point must be strictly inside the clip"});
    }
    if (!isStableId(cmd.rightClipId) || cmd.rightClipId == cmd.clipId) {
        return fail(std::move(o.sequence), {index, "invalid_id", "split requires a distinct right clip id"});
    }
    if (findClip(o.sequence, cmd.rightClipId)) {
        return fail(std::move(o.sequence), {index, "duplicate_clip", cmd.rightClipId});
    }
    const auto before = clip->timeline;
    const auto offset = cmd.atTimelineFrame - clip->timeline.begin;
    Clip right = *clip;
    right.clipId = cmd.rightClipId;
    if (right.linkGroupId)
        right.linkGroupId=*right.linkGroupId+"-split-"+std::to_string(o.sequence.revision)+"-"+std::to_string(cmd.atTimelineFrame);
    right.timeline = {cmd.atTimelineFrame, clip->timeline.end};
    if (clip->speed && !clip->speed->keys.empty()) {
        const double uStart = ticksToProjectFrameDouble(clip->sourceStart.pts, clip->sourceStart.timeBase, o.sequence.frameRate);
        const double uEnd = ticksToProjectFrameDouble(clip->sourceEnd.pts, clip->sourceEnd.timeBase, o.sequence.frameRate);
        SpeedMap sm(clip->speed, uStart, uEnd);
        const double uSplit = sm.sourceAtTimeline(double(offset));
        SourceTime splitPt = clip->sourceStart;
        splitPt.pts = projectFrameDoubleToTicks(uSplit, clip->sourceStart.timeBase, o.sequence.frameRate);
        if (splitPt.pts <= clip->sourceStart.pts) splitPt.pts = clip->sourceStart.pts + 1;
        if (splitPt.pts >= clip->sourceEnd.pts) splitPt.pts = clip->sourceEnd.pts - 1;
        right.sourceStart = splitPt;
        clip->sourceEnd = splitPt;
        auto [leftCurve, rightCurve] = splitSpeedCurveAtSource(*clip->speed, uSplit);
        if (leftCurve.durationMode == "keep") leftCurve.fixedDuration = cmd.atTimelineFrame - clip->timeline.begin;
        if (rightCurve.durationMode == "keep") rightCurve.fixedDuration = right.timeline.duration();
        clip->speed = std::move(leftCurve);
        right.speed = std::move(rightCurve);
    } else {
        right.sourceStart = advanceSource(clip->sourceStart, offset, o.sequence.frameRate);
        clip->sourceEnd = right.sourceStart;
    }
    clip->timeline.end = cmd.atTimelineFrame;
    const auto leftRange=clip->timeline;
    track->clips.push_back(right);
    sortClips(*track);
    o.newClipIds.push_back(cmd.rightClipId);
    pushChange(o, "splitClip", cmd.clipId, before, leftRange, track->trackId);
    pushChange(o, "splitClip", cmd.rightClipId, before, right.timeline, track->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyTrim(Sequence seq, const TrimClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (!ensureRange(cmd.newTimeline, o.error, index)) return fail(std::move(o.sequence), o.error);
    if (hasCollision(*track, cmd.newTimeline, cmd.clipId)) {
        return fail(std::move(o.sequence), {index, "collision", "trim refuses occupied ranges"});
    }
    const auto before = clip->timeline;
    clip->timeline = cmd.newTimeline;
    clip->sourceStart = cmd.newSourceStart;
    clip->sourceEnd = cmd.newSourceEnd;
    sortClips(*track);
    pushChange(o, "trimClip", cmd.clipId, before, cmd.newTimeline, track->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyDelete(Sequence seq, const DeleteClip& cmd, int index, bool ripple) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto before = clip->timeline;
    const auto begin = clip->timeline.begin;
    const auto duration = clip->timeline.duration();
    const auto id = clip->clipId;
    const auto trackId = track->trackId;
    track->clips.erase(std::remove_if(track->clips.begin(), track->clips.end(),
                                      [&](const Clip& c) { return c.clipId == id; }),
                       track->clips.end());
    pushChange(o, ripple ? "rippleDeleteClip" : "deleteClip", id, before, std::nullopt, trackId);
    if (ripple) {
        // Ripple shifts subsequent clips on the unlocked target track plus markers & captions.
        for (auto& c : track->clips) {
            if (c.timeline.begin >= begin) {
                const auto b = c.timeline;
                c.timeline.begin -= duration;
                c.timeline.end -= duration;
                pushChange(o, "rippleShift", c.clipId, b, c.timeline, trackId);
            }
        }
        for (auto& m : o.sequence.markers) {
            if (m.frame >= before.end) m.frame = std::max<int64_t>(0, m.frame - duration);
        }
        for (auto& cue : o.sequence.captions) {
            if (cue.begin >= before.end) {
                cue.begin = std::max<int64_t>(0, cue.begin - duration);
                cue.end = std::max<int64_t>(cue.begin, cue.end - duration);
            }
        }
    }
    sortClips(*track);
    o.ok = true;
    return o;
}

ApplyOutcome applySetTransform(Sequence seq, const SetTransform& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto& t=cmd.transform;
    auto good=[](double v,double a,double b){return std::isfinite(v) && v>=a && v<=b;};
    auto valid=[&](const auto& k){return good(k.scale,.01,100) && good(k.rotationDeg,-36000,36000)
        && good(k.x,-1e6,1e6) && good(k.y,-1e6,1e6) && good(k.opacity,0,1);};
    if (!valid(t) || !good(t.anchorX,0,1) || !good(t.anchorY,0,1) ||
        !good(t.cropLeft,0,.99) || !good(t.cropRight,0,.99) || !good(t.cropTop,0,.99) || !good(t.cropBottom,0,.99)
        || t.cropLeft+t.cropRight>=1 || t.cropTop+t.cropBottom>=1 || t.fadeIn<0 || t.fadeOut<0 ||
        !good(t.brightness,-1,1) || !good(t.temperature,-1,1) || !good(t.contrast,0,4) || !good(t.saturation,0,4)
        || (!t.background.empty() && (t.background.size()!=7 || t.background[0]!='#' ||
            t.background.find_first_not_of("0123456789abcdefABCDEF",1)!=std::string::npos)))
        return fail(std::move(o.sequence),{index,"invalid_transform","检查裁切范围、颜色和变换数值"});
    int64_t last=-1;
    for (const auto& k:t.keys) {
        if (!valid(k) || !good(k.gainDb,-96,24) || k.frame<=last ||
            (k.easing!="hold" && k.easing!="linear" && k.easing!="smooth") ||
            (!k.curve.empty() && !isValidCurvePreset(k.curve)) ||
            (!k.lastPreset.empty() && !isValidCurvePreset(k.lastPreset)) ||
            !std::isfinite(k.outHandle.du) || !std::isfinite(k.outHandle.dv) ||
            !std::isfinite(k.inHandle.du) || !std::isfinite(k.inHandle.dv))
            return fail(std::move(o.sequence),{index,"invalid_keyframe","请检查关键帧时间、插值和参数"});
        last=k.frame;
    }
    clip->transform = cmd.transform;
    pushChange(o, "setTransform", cmd.clipId, clip->timeline, clip->timeline, track->trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applySetAudio(Sequence seq, const SetAudioParams& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    const auto& a=cmd.audio;
    if (!std::isfinite(a.gainDb) || !std::isfinite(a.pan) || a.pan<-1 || a.pan>1 ||
        a.fadeInFrames<0 || a.fadeOutFrames<0 || a.fadeInFrames>clip->timeline.duration() ||
        a.fadeOutFrames>clip->timeline.duration())
        return fail(std::move(o.sequence),{index,"invalid_envelope","请检查声像和淡入淡出帧数"});
    clip->audio = cmd.audio;
    pushChange(o, "setAudioParams", cmd.clipId, clip->timeline, clip->timeline, track->trackId);
    o.ok = true;
    return o;
}


ApplyOutcome applySetSpeedCurve(Sequence seq, const SetSpeedCurve& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* primaryTrack = nullptr;
    auto* primaryClip = requireClip(o.sequence, cmd.clipId, o.error, index, &primaryTrack);
    if (!primaryClip) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*primaryTrack, o.error, index)) return fail(std::move(o.sequence), o.error);

    std::optional<SpeedCurve> normalizedCurve = cmd.speed;
    if (normalizedCurve && normalizedCurve->keys.empty()) {
        normalizedCurve.reset();
    }
    if (normalizedCurve) {
        const auto val = validateSpeedCurve(*normalizedCurve);
        if (!val.ok) {
            return fail(std::move(o.sequence), {index, val.code, val.message});
        }
    }

    const std::string mode = !cmd.durationMode.empty()
                                 ? cmd.durationMode
                                 : (normalizedCurve ? normalizedCurve->durationMode : std::string{"ripple"});
    if (mode != "ripple" && mode != "keep") {
        return fail(std::move(o.sequence), {index, "invalid_duration_mode", "durationMode must be 'ripple' or 'keep'"});
    }

    std::vector<Id> targetClipIds = {primaryClip->clipId};
    if (primaryClip->linkGroupId && !primaryClip->linkGroupId->empty()) {
        const Id lg = *primaryClip->linkGroupId;
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                for (auto& c : t.clips) {
                    if (c.clipId != primaryClip->clipId && c.linkGroupId && *c.linkGroupId == lg) {
                        if (!ensureUnlocked(t, o.error, index)) return fail(std::move(o.sequence), o.error);
                        targetClipIds.push_back(c.clipId);
                    }
                }
            }
        }
    }

    const int64_t primaryOldEnd = primaryClip->timeline.end;
    const double pStart = ticksToProjectFrameDouble(primaryClip->sourceStart.pts, primaryClip->sourceStart.timeBase, o.sequence.frameRate);
    const double pEnd = ticksToProjectFrameDouble(primaryClip->sourceEnd.pts, primaryClip->sourceEnd.timeBase, o.sequence.frameRate);
    int64_t delta = 0;

    if (mode == "ripple") {
        const int64_t newDur = SpeedMap(normalizedCurve, pStart, pEnd).roundedDuration();
        delta = newDur - primaryClip->timeline.duration();
    }

    if (mode == "ripple" && delta > 0) {
        std::unordered_set<Id> affectedTrackIds;
        std::unordered_set<Id> targetSet(targetClipIds.begin(), targetClipIds.end());
        for (const auto& cid : targetClipIds) {
            if (auto* c = findClip(o.sequence, cid)) affectedTrackIds.insert(c->trackId);
        }

        std::unordered_set<Id> shiftClipIds;
        std::unordered_set<Id> shiftLinkGroups;
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                if (!affectedTrackIds.count(t.trackId)) continue;
                for (auto& c : t.clips) {
                    if (!targetSet.count(c.clipId) && c.timeline.begin >= primaryOldEnd) {
                        shiftClipIds.insert(c.clipId);
                        if (c.linkGroupId && !c.linkGroupId->empty()) shiftLinkGroups.insert(*c.linkGroupId);
                    }
                }
            }
        }
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                for (auto& c : t.clips) {
                    if (!targetSet.count(c.clipId) && c.linkGroupId && shiftLinkGroups.count(*c.linkGroupId)) {
                        if (!ensureUnlocked(t, o.error, index)) return fail(std::move(o.sequence), o.error);
                        shiftClipIds.insert(c.clipId);
                    }
                }
            }
        }
        for (auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks}) {
            for (auto& t : *tracks) {
                bool touched = false;
                for (auto& c : t.clips) {
                    if (shiftClipIds.count(c.clipId)) {
                        const auto before = c.timeline;
                        c.timeline.begin += delta;
                        c.timeline.end += delta;
                        pushChange(o, "rippleShift", c.clipId, before, c.timeline, t.trackId);
                        touched = true;
                    }
                }
                if (touched) {
                    sortClips(t);
                    for (size_t i = 1; i < t.clips.size(); ++i) {
                        if (t.clips[i - 1].timeline.end > t.clips[i].timeline.begin) {
                            return fail(std::move(o.sequence), {index, "collision", "推动后续片段时与轨道 " + t.trackId + " 上的其他片段冲突"});
                        }
                    }
                }
            }
        }
        for (auto& m : o.sequence.markers) {
            if (m.frame >= primaryOldEnd) m.frame += delta;
        }
        for (auto& cue : o.sequence.captions) {
            if (cue.begin >= primaryOldEnd) {
                cue.begin += delta;
                cue.end += delta;
            }
        }
    }

    for (const auto& cid : targetClipIds) {
        Track* t = nullptr;
        auto* c = requireClip(o.sequence, cid, o.error, index, &t);
        if (!c || !t) continue;
        const auto before = c->timeline;
        const double cStart = ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, o.sequence.frameRate);
        const double cEnd = ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, o.sequence.frameRate);

        if (mode == "keep") {
            const int64_t fixedDur = c->timeline.duration();
            if (cmd.newSourceEnd && cid == cmd.clipId) {
                c->sourceEnd = *cmd.newSourceEnd;
            } else {
                const double maxSearch = cStart + std::max(1.0, double(fixedDur)) * kMaxAllowedSpeed + 10.0;
                const auto solvedU = SpeedMap::solveSourceEndForDuration(normalizedCurve, cStart, double(fixedDur), maxSearch);
                if (!solvedU) {
                    return fail(std::move(o.sequence), {index, "source_range", "保持片段长度时无法计算对应源出点"});
                }
                c->sourceEnd.pts = std::max(c->sourceStart.pts + 1,
                                            projectFrameDoubleToTicks(*solvedU, c->sourceEnd.timeBase, o.sequence.frameRate));
            }
            if (normalizedCurve) {
                SpeedCurve copy = *normalizedCurve;
                copy.durationMode = "keep";
                copy.fixedDuration = fixedDur;
                c->speed = std::move(copy);
            } else {
                c->speed.reset();
            }
        } else {
            const int64_t newDur = SpeedMap(normalizedCurve, cStart, cEnd).roundedDuration();
            HalfOpenRange newRange{c->timeline.begin, c->timeline.begin + newDur};
            if (hasCollision(*t, newRange, c->clipId)) {
                return fail(std::move(o.sequence), {index, "collision", "变速后片段与轨道 " + t->trackId + " 上的后续片段重叠"});
            }
            c->timeline = newRange;
            if (normalizedCurve) {
                SpeedCurve copy = *normalizedCurve;
                copy.durationMode = "ripple";
                copy.fixedDuration = 0;
                c->speed = std::move(copy);
            } else {
                c->speed.reset();
            }
            c->audio.fadeInFrames = std::min(c->audio.fadeInFrames, newDur);
            c->audio.fadeOutFrames = std::min(c->audio.fadeOutFrames, newDur);
            c->transform.fadeIn = std::min(c->transform.fadeIn, int(newDur));
            c->transform.fadeOut = std::min(c->transform.fadeOut, int(newDur));
        }
        sortClips(*t);
        pushChange(o, "setSpeedCurve", c->clipId, before, c->timeline, t->trackId);
    }

    o.ok = true;
    return o;
}

ApplyOutcome applyLock(Sequence seq, const SetTrackLock& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    track->locked = cmd.locked;
    pushChange(o, "setTrackLock", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyMute(Sequence seq, const SetTrackMute& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    track->muted = cmd.muted;
    pushChange(o, "setTrackMute", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyGain(Sequence seq, const SetTrackGain& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    auto* track = requireTrack(o.sequence, cmd.trackId, o.error, index);
    if (!track) return fail(std::move(o.sequence), o.error);
    if (!ensureUnlocked(*track, o.error, index)) return fail(std::move(o.sequence), o.error);
    track->gainDb = cmd.gainDb;
    pushChange(o, "setTrackGain", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome editTrack(Sequence seq,const EditTrack& cmd,int index) {
    ApplyOutcome result;
    auto* track=requireTrack(seq,cmd.trackId,result.error,index);
    if (!track) return fail(std::move(seq),result.error);
    auto& list=track->kind==TrackKind::Video?seq.videoTracks:seq.audioTracks;
    const auto pos=track-list.data();
    const auto& action=cmd.action;
    const bool flag=cmd.value=="1";
    if (action=="rename" && cmd.value.size()<=256) track->name=cmd.value;
    else if (action=="pan") {
        if (!ensureUnlocked(*track,result.error,index)) return fail(std::move(seq),result.error);
        double v{};
        const auto* end=cmd.value.data()+cmd.value.size();
        auto parsed=std::from_chars(cmd.value.data(),end,v);
        if (parsed.ec!=std::errc{} || parsed.ptr!=end || !std::isfinite(v) || v<-1 || v>1)
            return fail(std::move(seq),{index,"invalid_pan","声像必须在 -1 至 1 之间"});
        track->pan=v;
    }
    else if (action=="remove" || action=="up" || action=="down") {
        if (!ensureUnlocked(*track,result.error,index)) return fail(std::move(seq),result.error);
        if (action=="remove") {
            if (list.size()<2 || cmd.value!=std::to_string(track->clips.size()))
                return fail(std::move(seq),{index,"track_changed","保留最后一条同类轨道，或重新确认删除数量"});
            for (const auto& c:track->clips) if (c.linkGroupId)
                return fail(std::move(seq),{index,"linked_track","请先解除音画关联"});
            list.erase(list.begin()+pos);
        } else {
            const int direction=(action=="up")== (track->kind==TrackKind::Video)?1:-1;
            const auto other=pos+direction;
            if (other<0 || other>=int(list.size()) || list[other].locked)
                return fail(std::move(seq),{index,"track_order","相邻轨道不存在或已锁定"});
            std::swap(list[pos],list[other]);
        }
        for (int i=0;i<int(list.size());++i) list[i].index=i;
    } else if (cmd.value!="0" && cmd.value!="1") return fail(std::move(seq),{index,"invalid_track_value",action});
    else if (action=="target") {
        if (flag) for (auto& t:list) t.target=false;
        track->target=flag;
    } else if (action=="solo") track->solo=flag;
    else if (action=="hidden" && track->kind==TrackKind::Video) track->hidden=flag;
    else return fail(std::move(seq),{index,"invalid_track_action",action});
    pushChange(result,action,{},std::nullopt,std::nullopt,cmd.trackId);
    result.ok=true;
    result.sequence=std::move(seq);
    return result;
}

ApplyOutcome applyAddTrack(Sequence seq, const AddTrack& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    if (!isStableId(cmd.trackId)) {
        return fail(std::move(o.sequence), {index, "invalid_id", "addTrack requires a stable trackId"});
    }
    if (findTrack(o.sequence, cmd.trackId)) {
        return fail(std::move(o.sequence), {index, "duplicate_track", cmd.trackId});
    }
    Track track;
    track.trackId = cmd.trackId;
    track.kind = cmd.kind;
    auto& dest = cmd.kind == TrackKind::Audio ? o.sequence.audioTracks : o.sequence.videoTracks;
    track.index = cmd.index >= 0 ? cmd.index : static_cast<int>(dest.size());
    dest.push_back(std::move(track));
    pushChange(o, "addTrack", {}, std::nullopt, std::nullopt, cmd.trackId);
    o.ok = true;
    return o;
}

ApplyOutcome applyUnlink(Sequence seq, const UnlinkClip& cmd, int index) {
    ApplyOutcome o;
    o.sequence = std::move(seq);
    Track* track = nullptr;
    auto* clip = requireClip(o.sequence, cmd.clipId, o.error, index, &track);
    if (!clip) return fail(std::move(o.sequence), o.error);
    if (!clip->linkGroupId) {
        o.ok = true;
        return o;
    }
    const auto group = *clip->linkGroupId;
    for (const auto* tracks : {&o.sequence.videoTracks, &o.sequence.audioTracks})
        for (const auto& t : *tracks)
            if (t.locked)
                for (const auto& c : t.clips)
                    if (c.linkGroupId == clip->linkGroupId)
                        return fail(std::move(o.sequence), {index, "track_locked", "linked track locked"});
    int n = 0;
    auto clear = [&](std::vector<Track>& tracks) {
        for (auto& t : tracks) {
            if (t.locked) continue;
            for (auto& c : t.clips) {
                if (c.linkGroupId && *c.linkGroupId == group) {
                    if (t.kind == TrackKind::Video) c.pictureOnly = true;
                    c.linkGroupId.reset();
                    ++n;
                    pushChange(o, "unlinkClip", c.clipId, c.timeline, c.timeline, t.trackId);
                }
            }
        }
    };
    clear(o.sequence.videoTracks);
    clear(o.sequence.audioTracks);
    if (n == 0) {
        return fail(std::move(o.sequence), {index, "track_locked", "linked clips are on locked tracks"});
    }
    o.ok = true;
    return o;
}

}  // namespace

ApplyOutcome applyCommand(Sequence sequence, const Command& command, int index) {
    return std::visit(
        [&](const auto& cmd) -> ApplyOutcome {
            using T = std::decay_t<decltype(cmd)>;
            if constexpr (std::is_same_v<T, EditTrack>) return editTrack(std::move(sequence),cmd,index);
            else if constexpr (std::is_same_v<T, SetMarker>) {
                if (cmd.frame<0 || cmd.frame>2147483647 || cmd.name.size()>512)
                    return fail(std::move(sequence),{index,"invalid_marker","标记位置无效或名称过长"});
                auto& marks=sequence.markers;
                std::erase_if(marks,[&](const auto& m){return m.frame==cmd.frame;});
                if (!cmd.name.empty()) marks.push_back({cmd.frame,cmd.name});
                std::sort(marks.begin(),marks.end(),[](const auto& a,const auto& b){return a.frame<b.frame;});
                ApplyOutcome o;
                pushChange(o,"setMarker",sequence.sequenceId,{},{},{});
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            }
            else if constexpr (std::is_same_v<T, SetCaptions>) {
                ApplyOutcome o;
                for (const auto& c:cmd.cues) {
                    if (c.begin<0 || c.begin>=c.end || c.end>2147483647 || c.text.empty() ||
                        c.text.size()>65536 || c.language.empty() || c.size<8 || c.size>360 ||
                        c.y<0 || c.y>100 || c.spacing<0 || c.spacing>60 || c.outline<0 || c.outline>20)
                        return fail(std::move(sequence),{index,"invalid_caption","Check caption time, text and style"});
                }
                sequence.captions=cmd.cues;
                pushChange(o,"setCaptions",sequence.sequenceId,{},{},{});
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            }
            else if constexpr (std::is_same_v<T, SetClipMembership>) {
                ApplyOutcome o;
                Track* track=nullptr;
                auto* clip=requireClip(sequence,cmd.clipId,o.error,index,&track);
                if (!clip || !ensureUnlocked(*track,o.error,index)) return fail(std::move(sequence),o.error);
                if ((cmd.groupId && !isStableId(*cmd.groupId)) || (cmd.linkGroupId && !isStableId(*cmd.linkGroupId))
                    || (cmd.pictureOnly && track->kind==TrackKind::Audio))
                    return fail(std::move(sequence),{index,"invalid_group","invalid group or audio routing"});
                clip->groupId=cmd.groupId;
                clip->linkGroupId=cmd.linkGroupId;
                clip->pictureOnly=cmd.pictureOnly;
                clip->enabled=cmd.enabled;
                pushChange(o,"setClipMembership",clip->clipId,clip->timeline,clip->timeline,track->trackId);
                o.sequence=std::move(sequence);
                o.ok=true;
                return o;
            } else if constexpr (std::is_same_v<T, SpliceRange>) return splice(std::move(sequence),cmd,index);
            else if constexpr (std::is_same_v<T, InsertClip>) return applyInsert(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, OverwriteClip>) return applyOverwrite(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, ReplaceClip>) return applyReplace(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, MoveClip>) return applyMove(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SplitClip>) return applySplit(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, TrimClip>) return applyTrim(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, DeleteClip>) return applyDelete(std::move(sequence), cmd, index, false);
            else if constexpr (std::is_same_v<T, RippleDeleteClip>)
                return applyDelete(std::move(sequence), DeleteClip{cmd.clipId}, index, true);
            else if constexpr (std::is_same_v<T, SetTransform>) return applySetTransform(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetAudioParams>) return applySetAudio(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetSpeedCurve>) return applySetSpeedCurve(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetTrackLock>) return applyLock(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetTrackMute>) return applyMute(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, SetTrackGain>) return applyGain(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, AddTrack>) return applyAddTrack(std::move(sequence), cmd, index);
            else if constexpr (std::is_same_v<T, UnlinkClip>) return applyUnlink(std::move(sequence), cmd, index);
            else {
                ApplyOutcome o;
                o.ok = false;
                o.sequence = std::move(sequence);
                o.error = {index, "unsupported", "unknown command"};
                return o;
            }
        },
        command);
}

ApplyOutcome applyBatch(Sequence sequence, const std::vector<Command>& operations) {
    ApplyOutcome all;
    all.ok = true;
    all.sequence = std::move(sequence);
    for (int i = 0; i < static_cast<int>(operations.size()); ++i) {
        auto step = applyCommand(all.sequence, operations[i], i);
        if (!step.ok) {
            step.changes.clear();
            step.newClipIds.clear();
            // Caller discards `step.sequence` and keeps the pre-batch snapshot.
            return step;
        }
        all.sequence = std::move(step.sequence);
        all.changes.insert(all.changes.end(), step.changes.begin(), step.changes.end());
        all.newClipIds.insert(all.newClipIds.end(), step.newClipIds.begin(), step.newClipIds.end());
    }
    return all;
}

}  // namespace montaduo
