#include "PrecisionEdit.h"
#include "domain/Rational.h"
#include <algorithm>
#include <set>
#include <vector>

namespace montaduo::application {
namespace {

SourceTime sourceAtFrame(const SourceTime& base, int64_t deltaFrames, const Rational& fps) {
    // Convert deltaFrames on project grid to ticks in base.timeBase
    const int64_t deltaTicks = mulDivRound(deltaFrames, fps.den * base.timeBase.den, fps.num * base.timeBase.num);
    return SourceTime{base.pts + deltaTicks, base.timeBase};
}

std::vector<Clip> linkGroupCopies(const Sequence& seq, const Clip& target) {
    std::vector<Clip> out;
    if (!target.linkGroupId || target.linkGroupId->empty()) {
        out.push_back(target);
        return out;
    }
    const auto collect = [&](const std::vector<Track>& tracks) {
        for (const auto& t : tracks)
            for (const auto& c : t.clips)
                if (c.linkGroupId && *c.linkGroupId == *target.linkGroupId) out.push_back(c);
    };
    collect(seq.videoTracks);
    collect(seq.audioTracks);
    if (out.empty()) out.push_back(target);
    return out;
}

}  // namespace

nlohmann::json applyPrecisionEdit(project::ProjectStore& store, const PrecisionEditRequest& req) {
    if (req.mode != "roll" && req.mode != "slip" && req.mode != "slide" &&
        req.mode != "ripple" && req.mode != "lj_cut") {
        return {{"ok", false}, {"code", "invalid_mode"},
                {"message", "mode must be roll, slip, slide, ripple, or lj_cut"}};
    }
    if (req.deltaFrames == 0 && !req.previewOnly) {
        return {{"ok", false}, {"code", "zero_delta"}, {"message", "deltaFrames must be non-zero"}};
    }

    const auto seq = store.loadSequence(req.sequenceId);
    const auto* target = findClip(seq, req.clipId);
    if (!target) {
        return {{"ok", false}, {"code", "clip_not_found"}, {"message", "target clip not found"}};
    }

    std::vector<Command> shrink, move, extend;
    std::set<Id> involved;

    auto trim = [&](const Clip& c, int64_t left, int64_t right) -> bool {
        const HalfOpenRange range{c.timeline.begin + left, c.timeline.end + right};
        if (range.begin < 0 || range.begin >= range.end) return false;
        const auto start = sourceAtFrame(c.sourceStart, left, seq.frameRate);
        const auto end = sourceAtFrame(c.sourceEnd, right, seq.frameRate);
        if (start.pts < 0 || end.pts <= start.pts) return false;
        const auto asset = store.getAsset(c.assetVersionId);
        if (asset && asset->durationTicks > 0 && asset->kind != project::MediaKind::Image) {
            const int64_t maxTicks = mulDivChecked(asset->durationTicks,
                                                   asset->timeBase.num * c.sourceEnd.timeBase.den,
                                                   asset->timeBase.den * c.sourceEnd.timeBase.num, false);
            if (end.pts > maxTicks) return false;
        }
        (left > 0 || right < 0 ? shrink : extend).emplace_back(TrimClip{c.clipId, range, start, end});
        involved.insert(c.clipId);
        return true;
    };

    auto boundaryErr = [&](const std::string& reason) -> nlohmann::json {
        return {{"ok", false}, {"code", "precision_boundary"}, {"message", reason}};
    };

    if (req.mode == "lj_cut") {
        // L/J-cut: adjust only the audio clip (or audio peer of a video clip) while keeping video fixed.
        const Clip* audioClip = nullptr;
        for (const auto& t : seq.audioTracks) {
            for (const auto& c : t.clips) {
                if (c.clipId == target->clipId) audioClip = &c;
                else if (target->linkGroupId && c.linkGroupId && *c.linkGroupId == *target->linkGroupId)
                    audioClip = &c;
            }
        }
        if (!audioClip) {
            return boundaryErr("lj_cut requires an audio clip or a linked audio peer");
        }
        const auto* atrack = findTrack(seq, audioClip->trackId);
        if (!atrack || atrack->locked) {
            return boundaryErr("audio track is locked");
        }
        const int64_t left = (req.edge == "start") ? req.deltaFrames : 0;
        const int64_t right = (req.edge == "end") ? req.deltaFrames : 0;
        if (left == 0 && right == 0) {
            return boundaryErr("lj_cut edge must be start or end");
        }
        if (audioClip->linkGroupId && !audioClip->linkGroupId->empty()) {
            shrink.emplace_back(UnlinkClip{audioClip->clipId});
        }
        // If extending into an adjacent audio clip on the same track, trim that neighbor on the audio track too (true L/J-cut).
        if (left < 0) {
            for (const auto& peer : atrack->clips) {
                if (peer.timeline.end == audioClip->timeline.begin) {
                    if (peer.linkGroupId && !peer.linkGroupId->empty()) {
                        shrink.emplace_back(UnlinkClip{peer.clipId});
                    }
                    if (!trim(peer, 0, left)) {
                        return boundaryErr("insufficient neighbor audio range for J-cut");
                    }
                    break;
                }
            }
        }
        if (right > 0) {
            for (const auto& peer : atrack->clips) {
                if (peer.timeline.begin == audioClip->timeline.end) {
                    if (peer.linkGroupId && !peer.linkGroupId->empty()) {
                        shrink.emplace_back(UnlinkClip{peer.clipId});
                    }
                    if (!trim(peer, right, 0)) {
                        return boundaryErr("insufficient neighbor audio range for L-cut");
                    }
                    break;
                }
            }
        }
        if (!trim(*audioClip, left, right)) {
            return boundaryErr("insufficient source headroom or invalid range for lj_cut");
        }
    } else {
        const auto members = linkGroupCopies(seq, *target);
        const int64_t cut = target->timeline.end;
        for (const auto& c : members) {
            const auto* tr = findTrack(seq, c.trackId);
            if (!tr || tr->locked) return boundaryErr("track is locked: " + c.trackId);
            if (c.timeline != target->timeline) return boundaryErr("linked clips have mismatched timeline bounds");
            involved.insert(c.clipId);
            if (req.mode == "slip") {
                const auto start = sourceAtFrame(c.sourceStart, req.deltaFrames, seq.frameRate);
                const auto end = sourceAtFrame(c.sourceEnd, req.deltaFrames, seq.frameRate);
                if (start.pts < 0) return boundaryErr("slip exceeds source start");
                const auto asset = store.getAsset(c.assetVersionId);
                if (asset && asset->durationTicks > 0 && asset->kind != project::MediaKind::Image) {
                    const int64_t maxTicks = mulDivChecked(asset->durationTicks,
                                                           asset->timeBase.num * c.sourceEnd.timeBase.den,
                                                           asset->timeBase.den * c.sourceEnd.timeBase.num, false);
                    if (end.pts > maxTicks) return boundaryErr("slip exceeds source end headroom");
                }
                move.emplace_back(TrimClip{c.clipId, c.timeline, start, end});
                continue;
            }
            if (req.mode == "ripple") {
                if (!trim(c, 0, req.deltaFrames)) return boundaryErr("ripple exceeds headroom or range");
                continue;
            }
            const Clip* prev = nullptr;
            const Clip* next = nullptr;
            for (const auto& item : tr->clips) {
                if (item.timeline.end == c.timeline.begin) prev = &item;
                if (item.timeline.begin == c.timeline.end) next = &item;
            }
            if (!next || !trim(*next, req.deltaFrames, 0)) {
                return boundaryErr("adjacent next clip missing or lacks headroom");
            }
            if (req.mode == "slide") {
                if (!prev || !trim(*prev, 0, req.deltaFrames)) {
                    return boundaryErr("adjacent previous clip missing or lacks headroom");
                }
                move.emplace_back(MoveClip{c.clipId, c.trackId, c.timeline.begin + req.deltaFrames});
            } else {
                // roll
                if (!trim(c, 0, req.deltaFrames)) {
                    return boundaryErr("target clip lacks headroom for roll");
                }
            }
        }
        for (const auto& id : involved) {
            if (const auto* cl = findClip(seq, id)) {
                for (const auto& peer : linkGroupCopies(seq, *cl)) {
                    if (!involved.contains(peer.clipId)) {
                        return boundaryErr("linked peer clip not part of precision edit: " + peer.clipId);
                    }
                    const auto* pt = findTrack(seq, peer.trackId);
                    if (!pt || pt->locked) return boundaryErr("linked peer track is locked: " + peer.trackId);
                }
            }
        }
        if (req.mode == "ripple") {
            const int64_t from = std::min(cut, cut + req.deltaFrames);
            const int64_t end = std::max(cut, cut + req.deltaFrames);
            move.emplace_back(SpliceRange{{from, end}, {}, "ripple-" + req.clipId, req.deltaFrames > 0, req.deltaFrames < 0});
        }
    }

    std::vector<Command> ops;
    ops.insert(ops.end(), shrink.begin(), shrink.end());
    ops.insert(ops.end(), move.begin(), move.end());
    ops.insert(ops.end(), extend.begin(), extend.end());

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = req.sequenceId;
    batch.expectedRevision = (req.expectedRevision >= 0) ? req.expectedRevision : seq.revision;
    batch.requestId = req.requestId.empty() ? ("prec-" + req.mode + "-" + req.clipId + "-r" + std::to_string(batch.expectedRevision)) : req.requestId;
    batch.operations = ops;

    nlohmann::json opsJson = nlohmann::json::array();
    for (const auto& op : batch.operations) opsJson.push_back(commandToJson(op));
    nlohmann::json batchJson = {{"projectId", batch.projectId}, {"sequenceId", batch.sequenceId},
                                {"expectedRevision", batch.expectedRevision}, {"requestId", batch.requestId},
                                {"operations", opsJson}};
    if (req.previewOnly) {
        const auto prev = store.preview(batch);
        nlohmann::json changes = nlohmann::json::array();
        for (const auto& ch : prev.changes) changes.push_back(changeToJson(ch));
        nlohmann::json out = {{"ok", prev.ok}, {"unchangedRevision", prev.unchangedRevision}, {"changes", changes},
                              {"mode", req.mode}, {"deltaFrames", req.deltaFrames}, {"previewOnly", true}, {"batch", batchJson}};
        if (prev.error) out["error"] = {{"code", prev.error->code}, {"message", prev.error->message}};
        return out;
    }
    const auto comm = store.commit(batch);
    nlohmann::json out = {{"ok", comm.ok}, {"revision", comm.newRevision}, {"receiptId", comm.receiptId},
                          {"undoToken", comm.undoToken},
                          {"mode", req.mode}, {"deltaFrames", req.deltaFrames}, {"previewOnly", false}, {"batch", batchJson}};
    if (comm.error) out["error"] = {{"code", comm.error->code}, {"message", comm.error->message}};
    return out;
}

}  // namespace montaduo::application
