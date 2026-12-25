#include "CutWriteback.h"
#include "CutDetector.h"
#include "Engine.h"
#include "SourceClock.h"
#include "common/PathUtf8.h"
#include "domain/CommandApply.h"
#include "project/JsonCodec.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <memory>
#include <set>
#include <sstream>

using montaduo::Command;
using montaduo::EditBatch;
using montaduo::Id;
using montaduo::Rational;
using montaduo::Sequence;
using montaduo::SplitClip;
using montaduo::Track;
using montaduo::applyCommand;
using montaduo::changeToJson;

namespace montaduo::media {
namespace {

std::unique_ptr<Engine>& engineSlot() {
    static std::unique_ptr<Engine> engine;
    return engine;
}

std::filesystem::path resolveMedia(const project::ProjectStore& store, const project::AssetVersionRecord& rec) {
    if (rec.originalPath && !rec.originalPath->empty()) {
        std::filesystem::path p = montaduo::pathFromUtf8(*rec.originalPath);
        if (std::filesystem::exists(p)) return p;
    }
    if (rec.relativePath && !rec.relativePath->empty()) {
        auto p = store.root() / *rec.relativePath;
        if (std::filesystem::exists(p)) return p;
        p = store.mediaDir() / std::filesystem::path(*rec.relativePath).filename();
        if (std::filesystem::exists(p)) return p;
    }
    return {};
}

std::string mediaQuickDigest(const std::filesystem::path& p, const project::AssetVersionRecord& rec) {
    if (rec.sha256 && !rec.sha256->empty()) return *rec.sha256;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    const auto mt = std::filesystem::last_write_time(p, ec).time_since_epoch().count();
    return project::sha256Bytes(p.string() + "|" + std::to_string(sz) + "|" + std::to_string(mt)).substr(0, 16);
}

nlohmann::json failJson(const std::string& code, const std::string& message) {
    return {{"ok", false}, {"code", code}, {"message", message}};
}

std::vector<Track*> allTracks(Sequence& seq) {
    std::vector<Track*> out;
    for (auto& t : seq.videoTracks) out.push_back(&t);
    for (auto& t : seq.audioTracks) out.push_back(&t);
    return out;
}

bool isLinkedAudioLocked(const Sequence& seq, const montaduo::Clip& clip) {
    if (!clip.linkGroupId || clip.linkGroupId->empty()) return false;
    for (const auto& t : seq.audioTracks) {
        if (!t.locked) continue;
        for (const auto& ac : t.clips) {
            if (ac.linkGroupId && *ac.linkGroupId == *clip.linkGroupId) return true;
        }
    }
    return false;
}

SourceClock buildClockFromPayloadOrFile(const project::ProjectStore& store, const std::string& assetVersionId,
                                        const nlohmann::json& payload, const Rational& fallbackTb) {
    SourceClock clock;
    bool loadedFromFile = false;
    if (auto rec = store.getAsset(assetVersionId)) {
        const auto media = resolveMedia(store, *rec);
        if (!media.empty() && std::filesystem::exists(media)) {
            clock = SourceClock::fromFile(media);
            loadedFromFile = true;
        }
    }
    if (!loadedFromFile) {
        if (payload.contains("timeBase") && payload["timeBase"].is_object()) {
            clock.timeBase = Rational{payload["timeBase"].value("num", int64_t{1}),
                                      payload["timeBase"].value("den", int64_t{24})};
        } else {
            clock.timeBase = fallbackTb.den > 0 ? fallbackTb : Rational{1, 24};
        }
        if (payload.contains("fps") && payload["fps"].is_object()) {
            clock.fps = Rational{payload["fps"].value("num", int64_t{24}),
                                 payload["fps"].value("den", int64_t{1})};
        }
        clock.streamStartPts = payload.value("streamStartPts", int64_t{0});
    }
    return clock;
}

}  // namespace

bool ensureMediaEngine(std::string* error) {
    auto& slot = engineSlot();
    if (slot && slot->ok()) return true;
    slot = std::make_unique<Engine>();
    if (!slot || !slot->ok()) {
        if (error) *error = slot ? slot->error() : "engine init failed";
        return false;
    }
    return true;
}

nlohmann::json analysisToJson(const project::AnalysisRecord& record) {
    nlohmann::json payload = nlohmann::json::object();
    if (!record.payload.empty()) {
        try {
            payload = nlohmann::json::parse(record.payload);
        } catch (...) {
            payload = {{"raw", record.payload}};
        }
    }
    return {{"analysisId", record.analysisId},
            {"assetVersionId", record.assetVersionId},
            {"kind", record.kind},
            {"algorithmVersion", record.algorithmVersion},
            {"confidence", record.confidence},
            {"startPts", record.startPts},
            {"endPts", record.endPts},
            {"timeBase", {{"num", record.timeBase.num}, {"den", record.timeBase.den}}},
            {"payload", payload}};
}

nlohmann::json detectCutsForAsset(project::ProjectStore& store, const std::string& assetVersionId, double threshold,
                                  const std::optional<std::filesystem::path>& mediaOverride) {
    const auto revisionBefore = store.currentRevision();
    auto rec = store.getAsset(assetVersionId);
    if (!rec) return failJson("asset_not_found", assetVersionId);
    std::filesystem::path media = mediaOverride.value_or(std::filesystem::path{});
    if (media.empty()) media = resolveMedia(store, *rec);
    if (media.empty() || !std::filesystem::exists(media))
        return failJson("media_not_found", rec->originalPath.value_or(rec->relativePath.value_or("")));

    std::string engineError;
    if (!ensureMediaEngine(&engineError)) return failJson("media_engine", engineError);

    const auto report = detectCuts(media, threshold);
    const std::string digest = mediaQuickDigest(media, *rec);

    nlohmann::json candidates = nlohmann::json::array();
    double best = 0;
    int64_t firstPts = 0;
    int64_t lastPts = 0;
    for (size_t i = 0; i < report.cuts.size(); ++i) {
        const auto& mark = report.cuts[i];
        std::ostringstream id;
        id << "cut-" << std::setw(3) << std::setfill('0') << (i + 1);
        nlohmann::json item = {
            {"id", id.str()},
            {"sourceFrame", mark.frame},
            {"sourcePts", std::to_string(mark.pts)},
            {"prevFrame", mark.prevFrame},
            {"prevPts", std::to_string(mark.prevPts)},
            {"type", mark.type},
            {"confidence", mark.confidence},
            {"lumaDiff", mark.lumaDiff},
            {"colorDiff", mark.colorDiff},
            {"structureDiff", mark.structureDiff},
            {"edgeDiff", mark.edgeDiff},
            {"reason", report.algorithm}
        };
        if (mark.transitionStartFrame >= 0) {
            item["transitionStartFrame"] = mark.transitionStartFrame;
            item["transitionEndFrame"] = mark.transitionEndFrame;
        }
        candidates.push_back(std::move(item));
        if (mark.confidence > best) best = mark.confidence;
        if (i == 0) firstPts = mark.pts;
        lastPts = mark.pts;
    }

    nlohmann::json lowConf = nlohmann::json::array();
    for (size_t i = 0; i < report.lowConfidenceCandidates.size(); ++i) {
        const auto& mark = report.lowConfidenceCandidates[i];
        lowConf.push_back({
            {"id", "low-" + std::to_string(i + 1)},
            {"sourceFrame", mark.frame},
            {"sourcePts", std::to_string(mark.pts)},
            {"type", mark.type},
            {"confidence", mark.confidence},
            {"colorDiff", mark.colorDiff},
            {"lumaDiff", mark.lumaDiff}
        });
    }

    // Immutable parameter-bound analysisId so re-running with different thresholds/media never silently mutates old previews
    std::ostringstream keyStream;
    keyStream << assetVersionId << "|" << std::fixed << std::setprecision(4) << threshold
              << "|" << report.algorithm << "|" << digest;
    const std::string immutableId = "an-cuts-" + project::sha256Bytes(keyStream.str()).substr(0, 16);

    nlohmann::json payload = {
        {"algorithm", report.algorithm},
        {"threshold", threshold},
        {"mediaDigest", digest},
        {"source", media.string()},
        {"timeBase", {{"num", report.timeBase.num}, {"den", report.timeBase.den}}},
        {"fps", {{"num", report.fps.num}, {"den", report.fps.den}}},
        {"streamStartPts", std::to_string(report.streamStartPts)},
        {"totalFrames", report.totalFrames},
        {"variableFrameRate", report.variableFrameRate},
        {"timestampQuality", report.timestampQuality},
        {"candidates", candidates},
        {"lowConfidenceCandidates", lowConf}
    };

    project::AnalysisRecord row;
    row.analysisId = immutableId;
    row.assetVersionId = assetVersionId;
    row.kind = "cuts";
    row.algorithmVersion = report.algorithm;
    row.confidence = best;
    row.startPts = firstPts;
    row.endPts = lastPts;
    row.timeBase = report.timeBase.den > 0 ? report.timeBase : Rational{1, 24};
    row.payload = payload.dump();
    store.upsertAnalysis(row);

    const auto revisionAfter = store.currentRevision();
    return {{"ok", true},
            {"analysisId", row.analysisId},
            {"assetVersionId", assetVersionId},
            {"algorithmVersion", report.algorithm},
            {"timeBase", {{"num", report.timeBase.num}, {"den", report.timeBase.den}}},
            {"fps", {{"num", report.fps.num}, {"den", report.fps.den}}},
            {"streamStartPts", std::to_string(report.streamStartPts)},
            {"totalFrames", report.totalFrames},
            {"variableFrameRate", report.variableFrameRate},
            {"timestampQuality", report.timestampQuality},
            {"count", candidates.size()},
            {"candidates", candidates},
            {"lowConfidenceCandidates", lowConf},
            {"revision", revisionAfter},
            {"revisionUnchanged", revisionAfter == revisionBefore},
            {"source", media.string()}};
}

nlohmann::json applyPersistedCuts(project::ProjectStore& store, const ApplyCutsOptions& opts) {
    auto row = store.getAnalysis(opts.analysisId);
    if (!row) return failJson("analysis_not_found", opts.analysisId);
    nlohmann::json payload;
    try {
        payload = nlohmann::json::parse(row->payload);
    } catch (const std::exception& ex) {
        return failJson("invalid_payload", ex.what());
    }

    const int64_t currentRev = store.currentRevision();
    if (opts.expectedRevision >= 0 && opts.expectedRevision != currentRev) {
        return {{"ok", false},
                {"code", "revision_conflict"},
                {"message", "project revision changed since preview"},
                {"expectedRevision", opts.expectedRevision},
                {"currentRevision", currentRev}};
    }

    // Explicit empty selection -> safe no-op (M04 requirement)
    if (opts.hasExplicitCandidateIds && opts.candidateIds.empty()) {
        return {{"ok", true},
                {"mode", opts.mode},
                {"analysisId", opts.analysisId},
                {"applied", 0},
                {"planned", nlohmann::json::array()},
                {"revision", currentRev},
                {"revisionUnchanged", true},
                {"message", "explicit empty selection: no splits applied"}};
    }

    const auto all = payload.value("candidates", nlohmann::json::array());
    std::vector<nlohmann::json> selected;
    if (opts.candidateIds.empty()) {
        for (const auto& c : all) selected.push_back(c);
    } else {
        for (const auto& wanted : opts.candidateIds) {
            bool found = false;
            for (const auto& c : all) {
                if (c.value("id", "") == wanted) {
                    selected.push_back(c);
                    found = true;
                    break;
                }
            }
            if (!found) return failJson("candidate_not_found", wanted);
        }
    }

    const auto clock = buildClockFromPayloadOrFile(store, row->assetVersionId, payload, row->timeBase);
    auto seq = store.loadSequence(opts.sequenceId.empty() ? "seq-1" : opts.sequenceId);
    const Rational projectRate = (seq.frameRate.num > 0 && seq.frameRate.den > 0) ? seq.frameRate : Rational{25, 1};

    // Sort candidates ascending by sourceFrame and deduplicate by sourceFrame
    std::sort(selected.begin(), selected.end(), [](const nlohmann::json& a, const nlohmann::json& b) {
        return a.value("sourceFrame", int64_t{0}) < b.value("sourceFrame", int64_t{0});
    });

    // Collect target clip instances BEFORE splitting so each cut is anchored to the original clip's
    // timelineBegin & sourceStart (zero cumulative rounding drift, and targetClipId stays isolated!).
    struct TargetInstance {
        std::string trackId;
        std::string originalClipId;
        std::string activeClipId;  // advances to rightId after each split
        int64_t anchorTimelineBegin{0};
        int64_t anchorTimelineEnd{0};
        int64_t anchorSourceInPts{0};
        Rational anchorSourceTb{1, 24};
        double speed{1.0};
    };

    std::vector<TargetInstance> targets;
    for (auto* track : allTracks(seq)) {
        if (!opts.targetTrackId.empty() && track->trackId != opts.targetTrackId) continue;
        for (const auto& clip : track->clips) {
            if (!opts.targetClipId.empty()) {
                if (clip.clipId != opts.targetClipId) continue;
                if (track->locked) return failJson("track_locked", "target track is locked: " + track->trackId);
                if (isLinkedAudioLocked(seq, clip)) {
                    return failJson("linked_track_locked", "linked audio track is locked for clip: " + clip.clipId);
                }
                if (clip.assetVersionId != row->assetVersionId) {
                    return failJson("asset_mismatch", "target clip does not match analysis assetVersionId");
                }
                TargetInstance inst;
                inst.trackId = track->trackId;
                inst.originalClipId = clip.clipId;
                inst.activeClipId = clip.clipId;
                inst.anchorTimelineBegin = clip.timeline.begin;
                inst.anchorTimelineEnd = clip.timeline.end;
                inst.anchorSourceInPts = clip.sourceStart.pts;
                inst.anchorSourceTb = (clip.sourceStart.timeBase.num > 0 && clip.sourceStart.timeBase.den > 0)
                                          ? clip.sourceStart.timeBase
                                          : clock.timeBase;
                inst.speed = (clip.speed && !clip.speed->keys.empty() && clip.speed->keys.front().speed > 0.0) ? clip.speed->keys.front().speed : 1.0;
                targets.push_back(inst);
            } else {
                if (track->locked) continue;
                if (clip.assetVersionId != row->assetVersionId) continue;
                if (isLinkedAudioLocked(seq, clip)) continue;
                TargetInstance inst;
                inst.trackId = track->trackId;
                inst.originalClipId = clip.clipId;
                inst.activeClipId = clip.clipId;
                inst.anchorTimelineBegin = clip.timeline.begin;
                inst.anchorTimelineEnd = clip.timeline.end;
                inst.anchorSourceInPts = clip.sourceStart.pts;
                inst.anchorSourceTb = (clip.sourceStart.timeBase.num > 0 && clip.sourceStart.timeBase.den > 0)
                                          ? clip.sourceStart.timeBase
                                          : clock.timeBase;
                inst.speed = (clip.speed && !clip.speed->keys.empty() && clip.speed->keys.front().speed > 0.0) ? clip.speed->keys.front().speed : 1.0;
                targets.push_back(inst);
            }
        }
    }

    if (!opts.targetClipId.empty() && targets.empty()) {
        return failJson("clip_not_found", opts.targetClipId);
    }

    std::vector<Command> ops;
    nlohmann::json planned = nlohmann::json::array();
    Sequence working = seq;

    for (auto& inst : targets) {
        std::set<int64_t> usedTimelineFrames;
        for (const auto& cand : selected) {
            const auto sourceFrame = cand.value("sourceFrame", int64_t{0});
            const auto candId = cand.value("id", std::string("cut"));
            int64_t boundaryRelPts = 0;
            if (cand.contains("sourcePts")) {
                if (cand["sourcePts"].is_string()) {
                    try { boundaryRelPts = std::stoll(cand["sourcePts"].get<std::string>()); } catch (...) {
                        boundaryRelPts = clock.frameAt(sourceFrame).inPts;
                    }
                } else if (cand["sourcePts"].is_number_integer()) {
                    boundaryRelPts = cand["sourcePts"].get<int64_t>();
                }
            } else {
                boundaryRelPts = clock.frameAt(sourceFrame).inPts;
            }

            const int64_t t = clock.sourceRelPtsToProjectFrame(
                boundaryRelPts, inst.anchorSourceInPts, inst.anchorSourceTb,
                inst.anchorTimelineBegin, projectRate, inst.speed);

            if (t <= inst.anchorTimelineBegin || t >= inst.anchorTimelineEnd) {
                planned.push_back({{"candidateId", candId},
                                   {"sourceFrame", sourceFrame},
                                   {"clipId", inst.originalClipId},
                                   {"atTimelineFrame", t},
                                   {"skipped", true},
                                   {"reason", "outside_clip_range"}});
                continue;
            }
            if (!usedTimelineFrames.insert(t).second) {
                planned.push_back({{"candidateId", candId},
                                   {"sourceFrame", sourceFrame},
                                   {"clipId", inst.originalClipId},
                                   {"atTimelineFrame", t},
                                   {"skipped", true},
                                   {"reason", "duplicate_timeline_frame"}});
                continue;
            }

            const Id rightId = inst.activeClipId + "-r-" + candId;
            SplitClip split{inst.activeClipId, t, rightId};
            auto outcome = applyCommand(working, split, static_cast<int>(ops.size()));
            if (!outcome.ok) {
                return failJson(outcome.error.code.empty() ? "split_failed" : outcome.error.code,
                                outcome.error.message);
            }
            working = std::move(outcome.sequence);
            ops.emplace_back(std::move(split));
            planned.push_back({{"candidateId", candId},
                               {"sourceFrame", sourceFrame},
                               {"sourcePts", std::to_string(boundaryRelPts)},
                               {"clipId", inst.activeClipId},
                               {"originalClipId", inst.originalClipId},
                               {"rightClipId", rightId},
                               {"atTimelineFrame", t},
                               {"trackId", inst.trackId}});
            inst.activeClipId = rightId;
        }
    }

    const std::string computedPreviewDigest = project::sha256Bytes(
        opts.analysisId + "|" + seq.sequenceId + "|" + std::to_string(currentRev) + "|" + planned.dump()).substr(0, 16);

    if (opts.mode == "commit" && !opts.previewDigest.empty() && opts.previewDigest != computedPreviewDigest) {
        return {{"ok", false},
                {"code", "stale_preview"},
                {"message", "previewDigest does not match current sequence state or candidates"},
                {"expectedPreviewDigest", opts.previewDigest},
                {"currentPreviewDigest", computedPreviewDigest},
                {"revision", currentRev}};
    }

    if (ops.empty()) {
        return {{"ok", true},
                {"mode", opts.mode},
                {"analysisId", opts.analysisId},
                {"applied", 0},
                {"planned", planned},
                {"previewDigest", computedPreviewDigest},
                {"revision", currentRev},
                {"message", "no splits to apply"}};
    }

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = seq.sequenceId;
    batch.expectedRevision = opts.expectedRevision >= 0 ? opts.expectedRevision : currentRev;
    batch.requestId = opts.requestId.empty() ? ("cuts-" + opts.analysisId) : opts.requestId;
    batch.operations = std::move(ops);

    if (opts.mode == "preview") {
        const auto preview = store.preview(batch);
        nlohmann::json out = {{"ok", preview.ok},
                              {"mode", "preview"},
                              {"analysisId", opts.analysisId},
                              {"revision", preview.unchangedRevision},
                              {"revisionUnchanged", true},
                              {"previewDigest", computedPreviewDigest},
                              {"applied", batch.operations.size()},
                              {"planned", planned},
                              {"requestId", batch.requestId}};
        if (preview.error)
            out["error"] = {{"code", preview.error->code}, {"message", preview.error->message}, {"index", preview.error->index}};
        nlohmann::json changes = nlohmann::json::array();
        for (const auto& c : preview.changes) changes.push_back(changeToJson(c));
        out["changes"] = changes;
        return out;
    }
    if (opts.mode != "commit") return failJson("invalid_mode", opts.mode);

    const auto committed = store.commit(batch);
    nlohmann::json out = {{"ok", committed.ok},
                          {"mode", "commit"},
                          {"analysisId", opts.analysisId},
                          {"revision", committed.newRevision},
                          {"receiptId", committed.receiptId},
                          {"undoToken", committed.undoToken},
                          {"previewDigest", computedPreviewDigest},
                          {"newClipIds", committed.newClipIds},
                          {"applied", batch.operations.size()},
                          {"planned", planned},
                          {"requestId", batch.requestId}};
    if (committed.error)
        out["error"] = {{"code", committed.error->code}, {"message", committed.error->message}, {"index", committed.error->index}};
    if (committed.conflictCode) out["conflictCode"] = *committed.conflictCode;
    nlohmann::json changes = nlohmann::json::array();
    for (const auto& c : committed.changes) changes.push_back(changeToJson(c));
    out["changes"] = changes;
    return out;
}

nlohmann::json applyPersistedCuts(project::ProjectStore& store, const std::string& analysisId, const std::string& mode,
                                  const std::string& sequenceId, const std::string& requestId,
                                  const std::vector<std::string>& candidateIds, int64_t expectedRevision) {
    ApplyCutsOptions opts;
    opts.analysisId = analysisId;
    opts.mode = mode;
    opts.sequenceId = sequenceId;
    opts.requestId = requestId;
    opts.candidateIds = candidateIds;
    opts.hasExplicitCandidateIds = false;  // legacy callers expect empty -> all
    opts.expectedRevision = expectedRevision;
    return applyPersistedCuts(store, opts);
}

}  // namespace montaduo::media
