#include "MusicAttach.h"
#include "MusicBudget.h"
#include "RoughCutRun.h"
#include "common/PathUtf8.h"
#include "project/JsonCodec.h"
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace montaduo::application {
namespace {

std::string clipIdFor(const std::string& requestId) {
    std::string id = "mus-";
    for (char ch : requestId) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        id.push_back(ok ? ch : '_');
    }
    if (id.size() < 5) id += "clip";
    return id;
}

nlohmann::json timeBaseFor(const Rational& rate) {
    return {{"num", rate.den}, {"den", rate.num}};
}

}  // namespace

nlohmann::json musicAttachPlan(const nlohmann::json& musicResult,
                               int timelineEndFrames,
                               int fps,
                               const std::string& trackId) {
    if (!musicResult.value("ok", false)) {
        return {{"ok", false}, {"error", {{"code", "music_failed"}, {"message", musicResult.value("error", "music failed")}}}};
    }
    if (musicResult.value("cancelled", false) || musicResult.value("stopped", false)) {
        return {{"ok", true}, {"attached", false}, {"reason", "run_stopped_keep_host_history"}};
    }
    const auto path = musicResult.value("mediaPath", "");
    const auto assetId = musicResult.value("assetVersionId", musicResult.value("historyId", "music-1"));
    if (path.empty()) {
        return {{"ok", false}, {"error", {{"code", "music_missing_file"}, {"message", "no mediaPath"}}}};
    }
    if (!musicResult.contains("durationSec") && !musicResult.contains("durationFrames")) {
        return {{"ok", false}, {"error", {{"code", "duration_unknown"}, {"message", "durationSec or durationFrames is required"}}}};
    }
    int frames = musicResult.value("durationFrames", 0);
    if (frames <= 0) {
        const double durSec = musicResult.value("durationSec", 0.0);
        frames = durSec > 0 ? static_cast<int>(std::llround(durSec * fps)) : 0;
    }
    if (frames <= 0) {
        return {{"ok", false}, {"error", {{"code", "duration_unknown"}, {"message", "duration is not positive"}}}};
    }
    const int covered = timelineEndFrames > 0 ? std::min(frames, timelineEndFrames) : frames;
    const bool trimmed = timelineEndFrames > 0 && frames > timelineEndFrames;
    const bool shortfall = timelineEndFrames > 0 && frames < timelineEndFrames;
    const auto clipId = musicResult.value("clipId", "mus-plan");
    const nlohmann::json tb = {{"num", 1}, {"den", fps > 0 ? fps : 24}};
    nlohmann::json ops = nlohmann::json::array();
    ops.push_back({{"op", "addTrack"}, {"trackId", trackId}, {"kind", "audio"}});
    ops.push_back({{"op", "insertClip"},
                   {"trackId", trackId},
                   {"clipId", clipId},
                   {"assetVersionId", assetId},
                   {"timeline", {{"begin", 0}, {"end", covered}}},
                   {"sourceStart", {{"pts", 0}, {"timeBase", tb}}},
                   {"sourceEnd", {{"pts", covered}, {"timeBase", tb}}}});
    ops.push_back({{"op", "setAudioParams"},
                   {"clipId", clipId},
                   {"audio", {{"gainDb", musicResult.value("gainDb", -6.0)}, {"fadeInFrames", 0}, {"fadeOutFrames", 0}, {"muted", false}}}});
    return {{"ok", true},
            {"attached", false},
            {"planned", true},
            {"operations", ops},
            {"frames", covered},
            {"trimmed", trimmed},
            {"shortfall", shortfall},
            {"coverage", {{"timelineEnd", timelineEndFrames}, {"musicFrames", frames}, {"coveredFrames", covered}}}};
}

nlohmann::json attachMusic(project::ProjectStore& store, const nlohmann::json& args) {
    const auto runId = args.value("runId", "");
    const auto sequenceId = args.value("sequenceId", "");
    const auto requestId = args.value("requestId", "");
    if (runId.empty() || sequenceId.empty() || requestId.empty() || !args.contains("expectedRevision")) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "invalid_attach"}, {"message", "runId, sequenceId, requestId and expectedRevision are required"}}}};
    }
    RoughCutRun runs(store);
    auto snap = runs.load(runId);
    if (!snap) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "unknown_run"}, {"message", "run not found"}, {"nextAction", "Start a run or read montaduo_run_status."}}}};
    }
    if (snap->sequenceId != sequenceId) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "sequence_mismatch"}, {"message", "run is bound to " + snap->sequenceId}}}};
    }
    if (!runs.isWritable(runId)) {
        return {{"ok", true}, {"attached", false}, {"reason", "run_stopped_keep_host_history"}, {"run", RoughCutRun::toJson(*snap)}};
    }
    MusicRequest budget;
    budget.paid = args.value("paid", false);
    budget.budgetCents = args.value("budgetCents", 0);
    budget.quoteCents = args.value("quoteCents", 0);
    const auto decision = authorizeMusic(budget);
    if (!decision.ok) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", decision.code}, {"message", decision.message}}}};
    }
    const auto mediaPath = args.value("mediaPath", "");
    const auto mediaFsPath = pathFromUtf8(mediaPath);
    std::error_code fsEc;
    if (mediaPath.empty() || !std::filesystem::is_regular_file(mediaFsPath, fsEc) || fsEc) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "music_missing_file"}, {"message", "audio file is not readable"}}}};
    }
    if (!args.contains("durationSec") && !args.contains("durationFrames")) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "duration_unknown"}, {"message", "pass durationSec or durationFrames; duration was not probed"}}}};
    }
    Sequence seq;
    try {
        seq = store.loadSequence(sequenceId);
    } catch (const std::exception& ex) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "unknown_sequence"}, {"message", ex.what()}}}};
    }
    if (args["expectedRevision"].get<int64_t>() != seq.revision) {
        return {{"ok", false},
                {"attached", false},
                {"error", {{"code", "revision_conflict"},
                           {"message", "expected revision does not match the sequence"},
                           {"expected", args["expectedRevision"].get<int64_t>()},
                           {"actual", seq.revision},
                           {"nextAction", "Re-read the sequence revision and retry the same run."}}}};
    }
    const std::string trackId = args.value("trackId", "A_music");
    const Track* existing = findTrack(seq, trackId);
    if (existing && existing->locked) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "track_locked"}, {"message", "music track is locked"}}}};
    }
    int64_t timelineEnd = 0;
    for (const auto& track : seq.videoTracks) {
        for (const auto& clip : track.clips) timelineEnd = std::max(timelineEnd, clip.timeline.end);
    }
    int64_t frames = args.value("durationFrames", 0);
    if (frames <= 0) frames = static_cast<int64_t>(std::llround(args.value("durationSec", 0.0) * seq.frameRate.toDouble()));
    if (frames <= 0 || seq.frameRate.den == 0 || seq.frameRate.num <= 0) {
        return {{"ok", false}, {"attached", false}, {"error", {{"code", "duration_unknown"}, {"message", "could not map the audio duration onto the sequence frame rate"}}}};
    }
    const int64_t covered = timelineEnd > 0 ? std::min(frames, timelineEnd) : frames;
    const auto assetId = args.value("assetVersionId", "music-" + requestId);
    const auto existingAsset = store.getAsset(assetId);
    if (!existingAsset || !existingAsset->hasAudio || !existingAsset->kind || existingAsset->durationTicks < frames) {
        project::AssetVersionRecord rec = existingAsset ? *existingAsset : project::AssetVersionRecord{};
        rec.assetVersionId = assetId;
        if (rec.alias.empty()) rec.alias = args.value("alias", assetId);
        rec.originalPath = pathToUtf8(std::filesystem::absolute(mediaFsPath));
        if (!rec.mediaObjectId || rec.mediaObjectId->empty()) rec.mediaObjectId = "media-" + assetId;
        rec.kind = project::MediaKind::Audio;
        rec.hasAudio = true;
        if (args.value("_probedSampleRate", 0) > 0) rec.sampleRate = args.value("_probedSampleRate", 0);
        if (args.value("_probedChannels", 0) > 0) rec.channels = args.value("_probedChannels", 0);
        if (args.value("_probedDurationTicks", int64_t{0}) > 0) {
            rec.durationTicks = args.value("_probedDurationTicks", int64_t{0});
            const int64_t tbNum = args.value("_probedTimeBaseNum", int64_t{0});
            const int64_t tbDen = args.value("_probedTimeBaseDen", int64_t{0});
            if (tbNum > 0 && tbDen > 0) rec.timeBase = Rational{tbNum, tbDen};
        } else if (rec.durationTicks < frames) {
            rec.timeBase = Rational{seq.frameRate.den, seq.frameRate.num};
            rec.durationTicks = frames;
        }
        store.upsertAsset(rec);
    }
    const auto clipId = clipIdFor(requestId);
    nlohmann::json ops = nlohmann::json::array();
    if (!existing) ops.push_back({{"op", "addTrack"}, {"trackId", trackId}, {"kind", "audio"}});
    if (args.contains("replaceClipId") && args["replaceClipId"].is_string()) {
        const auto replaceId = args["replaceClipId"].get<std::string>();
        if (!findClip(seq, replaceId)) {
            return {{"ok", false}, {"attached", false}, {"error", {{"code", "replace_target_missing"}, {"message", "replaceClipId is not on the sequence"}}}};
        }
        ops.push_back({{"op", "deleteClip"}, {"clipId", replaceId}});
    } else if (existing && !existing->clips.empty()) {
        return {{"ok", false},
                {"attached", false},
                {"error", {{"code", "music_track_occupied"},
                           {"message", "A_music already has a clip"},
                           {"nextAction", "Pass replaceClipId to replace that music clip."}}}};
    }
    const auto tb = timeBaseFor(seq.frameRate);
    ops.push_back({{"op", "insertClip"},
                   {"trackId", trackId},
                   {"clipId", clipId},
                   {"assetVersionId", assetId},
                   {"timeline", {{"begin", 0}, {"end", covered}}},
                   {"sourceStart", {{"pts", 0}, {"timeBase", tb}}},
                   {"sourceEnd", {{"pts", covered}, {"timeBase", tb}}}});
    ops.push_back({{"op", "setAudioParams"},
                   {"clipId", clipId},
                   {"audio", {{"gainDb", args.value("gainDb", -6.0)}, {"fadeInFrames", 0}, {"fadeOutFrames", 0}, {"muted", false}}}});
    nlohmann::json batch = {{"projectId", store.projectId()},
                            {"sequenceId", sequenceId},
                            {"requestId", requestId},
                            {"expectedRevision", seq.revision},
                            {"runId", runId},
                            {"operations", ops}};
    const auto committed = store.commit(montaduo::batchFromJson(batch));
    if (!committed.ok) {
        nlohmann::json error = {{"code", committed.error ? committed.error->code : "commit_failed"},
                                {"message", committed.error ? committed.error->message : "commit failed"}};
        if (committed.error && committed.error->expected) error["expected"] = *committed.error->expected;
        if (committed.error && committed.error->actual) error["actual"] = *committed.error->actual;
        return {{"ok", false}, {"attached", false}, {"error", error}};
    }
    return {{"ok", true},
            {"attached", true},
            {"revision", committed.newRevision},
            {"receiptId", committed.receiptId},
            {"clipId", clipId},
            {"trackId", trackId},
            {"coveredFrames", covered},
            {"trimmed", timelineEnd > 0 && frames > timelineEnd},
            {"shortfall", timelineEnd > 0 && frames < timelineEnd},
            {"coverage", {{"timelineEnd", timelineEnd}, {"musicFrames", frames}, {"coveredFrames", covered}}},
            {"frameRate", {{"num", seq.frameRate.num}, {"den", seq.frameRate.den}}}};
}

}  // namespace montaduo::application
