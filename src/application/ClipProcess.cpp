#include "ClipProcess.h"
#include "common/PathUtf8.h"
#include "media/MediaProbe.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace montaduo::application {
namespace {

#ifdef _WIN32
std::wstring utf8ToW(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring quoteArgW(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos && !arg.empty()) return arg;
    std::wstring out = L"\"";
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t bs = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++bs; ++i; }
        if (i == arg.size()) { out.append(bs * 2, L'\\'); break; }
        if (arg[i] == L'"') { out.append(bs * 2 + 1, L'\\'); out.push_back(L'"'); }
        else { out.append(bs, L'\\'); out.push_back(arg[i]); }
    }
    out.push_back(L'"');
    return out;
}

int runFfmpegWin(const std::vector<std::string>& argv, int timeoutMs = 180000) {
    std::wstring cmd;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmd.push_back(L' ');
        cmd += quoteArgW(utf8ToW(argv[i]));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi)) {
        return -1;
    }
    DWORD w = WaitForSingleObject(pi.hProcess, static_cast<DWORD>(timeoutMs));
    DWORD rc = 1;
    if (w == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &rc);
    else { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 2000); rc = 999; }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(rc);
}
#endif

std::string formatCaptionTime(int64_t frames, const Rational& fps, bool vtt) {
    const double msD = (fps.num > 0) ? (1000.0 * static_cast<double>(frames) * fps.den / fps.num) : 0.0;
    const int64_t totalMs = std::max<int64_t>(0, static_cast<int64_t>(std::llround(msD)));
    const int64_t h = totalMs / 3600000;
    const int64_t m = (totalMs / 60000) % 60;
    const int64_t s = (totalMs / 1000) % 60;
    const int64_t ms = totalMs % 1000;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld%c%03lld",
                  static_cast<long long>(h), static_cast<long long>(m), static_cast<long long>(s),
                  vtt ? '.' : ',', static_cast<long long>(ms));
    return std::string(buf);
}

}  // namespace

nlohmann::json processClipHeadless(project::ProjectStore& store, const ClipProcessRequest& req) {
    const bool isSpeed = req.action == "speed";
    const bool isReverse = req.action == "reverse";
    const bool isFreeze = req.action == "freeze";
    const bool isDenoise = req.action == "denoise";
    const bool isNormalize = req.action == "normalize";
    if (!isSpeed && !isReverse && !isFreeze && !isDenoise && !isNormalize) {
        return {{"ok", false}, {"code", "invalid_action"},
                {"message", "action must be speed, reverse, freeze, denoise, or normalize"}};
    }
    if ((isSpeed && (req.parameter < 0.5 || req.parameter > 2.0)) ||
        (isDenoise && (req.parameter < 0.01 || req.parameter > 97.0)) ||
        (isNormalize && (req.parameter < -36.0 || req.parameter > -5.0))) {
        return {{"ok", false}, {"code", "invalid_parameter"}, {"message", "parameter out of supported range"}};
    }

    const auto seq = store.loadSequence(req.sequenceId);
    const auto* clip = findClip(seq, req.clipId);
    if (!clip) {
        return {{"ok", false}, {"code", "clip_not_found"}, {"message", "clip not found"}};
    }
    if ((isSpeed || isReverse || isFreeze) && clip->speed.has_value()) {
        return {{"ok", false}, {"code", "speed_curve_conflict"},
                {"message", "clip has a speed ramp curve; please clear the speed curve first (请先清除坡度变速)"}};
    }
    const auto* track = findTrack(seq, clip->trackId);
    if (!track || track->locked) {
        return {{"ok", false}, {"code", "track_locked"}, {"message", "clip track is locked"}};
    }
    const auto asset = store.getAsset(clip->assetVersionId);
    if (!asset || !asset->originalPath || asset->originalPath->empty()) {
        return {{"ok", false}, {"code", "asset_offline"}, {"message", "asset has no local path"}};
    }
    const auto originPath = std::filesystem::path(pathFromUtf8(*asset->originalPath));
    if (!std::filesystem::exists(originPath)) {
        return {{"ok", false}, {"code", "media_offline"}, {"message", "source media missing on disk"}};
    }

    const bool hasVideo = asset->kind == project::MediaKind::Video;
    const bool hasAudio = !hasVideo || asset->hasAudio;
    if ((isFreeze && !hasVideo) || ((isDenoise || isNormalize) && !hasAudio)) {
        return {{"ok", false}, {"code", "missing_stream"}, {"message", "source lacks required stream for action"}};
    }

    const int64_t origFrames = clip->timeline.duration();
    const double factor = isSpeed ? req.parameter : 1.0;
    const int64_t newFrames = std::max<int64_t>(1, static_cast<int64_t>(std::llround(origFrames / factor)));
    const HalfOpenRange newRange{clip->timeline.begin, clip->timeline.begin + newFrames};
    if (hasCollision(*track, newRange, clip->clipId)) {
        return {{"ok", false}, {"code", "collision"}, {"message", "insufficient timeline space after speed change"}};
    }

    const double startSec = static_cast<double>(clip->sourceStart.pts) * clip->sourceStart.timeBase.toDouble();
    const double durSec = static_cast<double>(clip->sourceEnd.pts - clip->sourceStart.pts) * clip->sourceStart.timeBase.toDouble();
    if (durSec <= 0.0) {
        return {{"ok", false}, {"code", "invalid_source_range"}, {"message", "clip source range has zero duration"}};
    }

    std::error_code ec;
    std::filesystem::create_directories(store.mediaDir(), ec);
    const std::string tag = req.action + "-" + req.clipId + "-" +
                            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string derivedId = "derived-" + project::sha256Bytes(tag).substr(0, 12);
    const auto outFile = store.mediaDir() / (derivedId + (hasVideo ? ".mov" : ".wav"));

    std::vector<std::string> ff = {
        req.ffmpegExecutable.empty() ? "ffmpeg" : req.ffmpegExecutable,
        "-nostdin", "-v", "error", "-y",
        "-ss", std::to_string(startSec),
        "-t", std::to_string(durSec),
        "-i", pathToUtf8(originPath)
    };

    if (hasVideo) {
        std::string vf;
        if (isSpeed) {
            vf = "setpts=" + std::to_string(1.0 / factor) + "*PTS";
        } else if (isReverse) {
            vf = "reverse";
        } else if (isFreeze) {
            vf = "tpad=stop_mode=clone:stop_duration=" + std::to_string(durSec);
        }
        if (!vf.empty()) { ff.push_back("-vf"); ff.push_back(vf); }
        ff.insert(ff.end(), {"-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "veryfast", "-crf", "18"});
    } else {
        ff.push_back("-vn");
    }

    if (hasAudio && !isFreeze) {
        std::string af;
        if (isSpeed) {
            af = "atempo=" + std::to_string(factor);
        } else if (isReverse) {
            af = "areverse";
        } else if (isDenoise) {
            af = "afftdn=nr=" + std::to_string(req.parameter);
        } else if (isNormalize) {
            af = "loudnorm=I=" + std::to_string(req.parameter) + ":TP=-1.5:LRA=11";
        }
        if (!af.empty()) { ff.push_back("-af"); ff.push_back(af); }
        ff.insert(ff.end(), {"-c:a", hasVideo ? "aac" : "pcm_s16le", "-ar", "48000"});
    } else if (hasVideo) {
        ff.push_back("-an");
    }
    ff.push_back(pathToUtf8(outFile));

#ifdef _WIN32
    const int rc = runFfmpegWin(ff);
    if (rc != 0 || !std::filesystem::exists(outFile)) {
        return {{"ok", false}, {"code", "ffmpeg_failed"}, {"message", "FFmpeg derived processing failed"}, {"exitCode", rc}};
    }
#else
    return {{"ok", false}, {"code", "unsupported_platform"}, {"message", "Windows only"}};
#endif

    const auto probe = media::probeLocal(outFile);
    if (probe.duration <= 0) {
        return {{"ok", false}, {"code", "probe_derived_failed"}, {"message", "cannot probe derived media"}};
    }

    project::AssetVersionRecord derived;
    derived.assetVersionId = derivedId;
    derived.mediaObjectId = "mo-" + derivedId;
    derived.alias = asset->alias + " [" + req.action + "]";
    derived.isCurrent = true;
    derived.originalPath = pathToUtf8(outFile);
    derived.relativePath = "media/" + outFile.filename().string();
    derived.sha256 = project::sha256File(outFile);
    derived.byteSize = static_cast<int64_t>(std::filesystem::file_size(outFile, ec));
    derived.kind = hasVideo ? project::MediaKind::Video : project::MediaKind::Audio;
    derived.width = probe.width > 0 ? std::optional<int>(probe.width) : asset->width;
    derived.height = probe.height > 0 ? std::optional<int>(probe.height) : asset->height;
    derived.hasAudio = probe.audio;
    derived.sampleRate = probe.sampleRate > 0 ? std::optional<int>(probe.sampleRate) : asset->sampleRate;
    derived.channels = probe.channels > 0 ? std::optional<int>(probe.channels) : asset->channels;
    derived.timeBase = probe.timeBase;
    derived.durationTicks = probe.duration;
    store.upsertAsset(derived);

    const SourceTime newSrcStart{0, probe.timeBase};
    const int64_t targetTicks = std::min(probe.duration, mulDivRound(newFrames, seq.frameRate.den * probe.timeBase.den, seq.frameRate.num * probe.timeBase.num));
    const SourceTime newSrcEnd{std::max<int64_t>(1, targetTicks), probe.timeBase};

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = req.sequenceId;
    batch.expectedRevision = (req.expectedRevision >= 0) ? req.expectedRevision : seq.revision;
    batch.requestId = req.requestId.empty() ? ("proc-" + derivedId) : req.requestId;
    batch.operations.emplace_back(DeleteClip{clip->clipId});
    batch.operations.emplace_back(InsertClip{
        clip->trackId, clip->clipId, derivedId, newRange, newSrcStart, newSrcEnd
    });
    if (clip->transform != Transform{}) {
        batch.operations.emplace_back(SetTransform{clip->clipId, clip->transform});
    }
    if (clip->audio != AudioParams{}) {
        batch.operations.emplace_back(SetAudioParams{clip->clipId, clip->audio});
    }

    const auto comm = store.commit(batch);

    // Record derivation mapping for bypass/revert traceability
    project::AnalysisRecord trace;
    trace.analysisId = "deriv-" + derivedId;
    trace.assetVersionId = derivedId;
    trace.kind = "derived_clip";
    trace.algorithmVersion = "ffmpeg-v1";
    trace.confidence = 1.0;
    trace.timeBase = probe.timeBase;
    trace.startPts = 0;
    trace.endPts = probe.duration;
    trace.payload = nlohmann::json{
        {"clipId", clip->clipId},
        {"action", req.action},
        {"parameter", req.parameter},
        {"originalAssetVersionId", clip->assetVersionId},
        {"originalSourceStart", {{"pts", clip->sourceStart.pts}, {"timeBase", {{"num", clip->sourceStart.timeBase.num}, {"den", clip->sourceStart.timeBase.den}}}}},
        {"originalSourceEnd", {{"pts", clip->sourceEnd.pts}, {"timeBase", {{"num", clip->sourceEnd.timeBase.num}, {"den", clip->sourceEnd.timeBase.den}}}}},
        {"derivedAssetVersionId", derivedId},
        {"derivedPath", pathToUtf8(outFile)}
    }.dump();
    store.upsertAnalysis(trace);

    nlohmann::json out = {{"ok", comm.ok}, {"revision", comm.newRevision}, {"receiptId", comm.receiptId}, {"undoToken", comm.undoToken}}; if (comm.error) out["error"] = {{"code", comm.error->code}, {"message", comm.error->message}};
    out["derivedAssetVersionId"] = derivedId;
    out["derivedPath"] = pathToUtf8(outFile);
    out["originalAssetVersionId"] = clip->assetVersionId;
    out["action"] = req.action;
    out["parameter"] = req.parameter;
    out["newTimeline"] = {{"begin", newRange.begin}, {"end", newRange.end}};
    return out;
}

nlohmann::json duckMusicUnderDialogue(project::ProjectStore& store, const AudioDuckRequest& req) {
    const auto seq = store.loadSequence(req.sequenceId);
    const auto* dlgTrack = findTrack(seq, req.dialogueTrackId);
    const auto* musTrack = findTrack(seq, req.musicTrackId);
    if (!dlgTrack || !musTrack) {
        return {{"ok", false}, {"code", "track_not_found"}, {"message", "dialogue or music track not found"}};
    }
    if (musTrack->locked) {
        return {{"ok", false}, {"code", "track_locked"}, {"message", "music track is locked"}};
    }

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = req.sequenceId;
    batch.expectedRevision = (req.expectedRevision >= 0) ? req.expectedRevision : seq.revision;
    batch.requestId = req.requestId.empty() ? ("duck-" + req.musicTrackId + "-r" + std::to_string(batch.expectedRevision)) : req.requestId;

    nlohmann::json bypassParams = nlohmann::json::array();
    nlohmann::json affected = nlohmann::json::array();

    for (const auto& mc : musTrack->clips) {
        bool overlapsDialogue = false;
        for (const auto& dc : dlgTrack->clips) {
            if (mc.timeline.overlaps(dc.timeline)) { overlapsDialogue = true; break; }
        }
        if (!overlapsDialogue) continue;
        bypassParams.push_back({
            {"clipId", mc.clipId},
            {"previousGainDb", mc.audio.gainDb},
            {"previousFadeInFrames", mc.audio.fadeInFrames},
            {"previousFadeOutFrames", mc.audio.fadeOutFrames}
        });
        AudioParams next = mc.audio;
        next.gainDb = req.duckGainDb;
        next.fadeInFrames = std::max(next.fadeInFrames, req.fadeFrames);
        next.fadeOutFrames = std::max(next.fadeOutFrames, req.fadeFrames);
        batch.operations.emplace_back(SetAudioParams{mc.clipId, next});
        affected.push_back(mc.clipId);
    }

    if (batch.operations.empty()) {
        return {{"ok", true}, {"duckedClips", nlohmann::json::array()}, {"message", "no music clips overlap dialogue"}};
    }

    if (req.previewOnly) {
        const auto pr = store.preview(batch); nlohmann::json out = {{"ok", pr.ok}, {"unchangedRevision", pr.unchangedRevision}}; if (pr.error) out["error"] = {{"code", pr.error->code}, {"message", pr.error->message}};
        out["duckedClips"] = affected;
        out["bypassParams"] = bypassParams;
        out["previewOnly"] = true;
        return out;
    }

    auto comm = store.commit(batch);
    if (comm.ok && !musTrack->clips.empty()) {
        project::AnalysisRecord rec;
        rec.analysisId = "duck-" + batch.requestId;
        rec.assetVersionId = musTrack->clips.front().assetVersionId;
        rec.kind = "audio_duck_bypass";
        rec.algorithmVersion = "montaduo-duck-v1";
        rec.confidence = 1.0;
        rec.payload = nlohmann::json{{"bypassParams", bypassParams}, {"duckGainDb", req.duckGainDb}}.dump();
        store.upsertAnalysis(rec);
    }
    nlohmann::json out = {{"ok", comm.ok}, {"revision", comm.newRevision}, {"receiptId", comm.receiptId}, {"undoToken", comm.undoToken}}; if (comm.error) out["error"] = {{"code", comm.error->code}, {"message", comm.error->message}};
    out["duckedClips"] = affected;
    out["bypassParams"] = bypassParams;
    out["previewOnly"] = false;
    return out;
}

nlohmann::json exportCaptionsSidecar(const project::ProjectStore& store, const CaptionExportRequest& req) {
    if (req.format != "srt" && req.format != "vtt") {
        return {{"ok", false}, {"code", "invalid_format"}, {"message", "format must be srt or vtt"}};
    }
    if (req.outputPath.empty()) {
        return {{"ok", false}, {"code", "missing_output_path"}, {"message", "outputPath is required"}};
    }
    const auto seq = store.loadSequence(req.sequenceId);
    auto cues = seq.captions;
    std::stable_sort(cues.begin(), cues.end(), [](const Cue& a, const Cue& b) { return a.begin < b.begin; });

    const bool useRange = req.rangeEndFrame > req.rangeBeginFrame;
    const bool isVtt = req.format == "vtt";
    std::ostringstream oss;
    if (isVtt) oss << "WEBVTT\n\n";
    int exported = 0;
    int skippedTitles = 0;

    for (const auto& c : cues) {
        if (c.title) { ++skippedTitles; continue; }
        if (!c.visible || c.text.empty() || c.end <= c.begin) continue;
        if (!req.languageFilter.empty() && c.language != req.languageFilter) continue;
        int64_t b = c.begin;
        int64_t e = c.end;
        if (useRange) {
            if (e <= req.rangeBeginFrame || b >= req.rangeEndFrame) continue;
            b = std::max(b, req.rangeBeginFrame) - req.rangeBeginFrame;
            e = std::min(e, req.rangeEndFrame) - req.rangeBeginFrame;
            if (e <= b) continue;
        }
        std::string txt = c.text;
        for (size_t pos = 0; (pos = txt.find("\n\n", pos)) != std::string::npos; pos += 3) {
            txt.replace(pos, 2, "\n \n");
        }
        oss << (++exported) << "\n"
            << formatCaptionTime(b, seq.frameRate, isVtt) << " --> "
            << formatCaptionTime(e, seq.frameRate, isVtt) << "\n"
            << txt << "\n\n";
    }

    if (exported == 0) {
        return {{"ok", false}, {"code", "no_captions"}, {"message", "no exportable non-title captions in range"},
                {"skippedTitles", skippedTitles}};
    }

    const auto outPath = std::filesystem::path(pathFromUtf8(req.outputPath));
    std::error_code ec;
    if (outPath.has_parent_path()) std::filesystem::create_directories(outPath.parent_path(), ec);
    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        return {{"ok", false}, {"code", "write_failed"}, {"message", "cannot open caption output file"}};
    }
    const auto body = oss.str();
    out.write(body.data(), static_cast<std::streamsize>(body.size()));
    out.close();

    return {
        {"ok", true},
        {"format", req.format},
        {"outputPath", pathToUtf8(outPath)},
        {"exportedCount", exported},
        {"skippedTitles", skippedTitles},
        {"rangeOffsetFrames", useRange ? req.rangeBeginFrame : 0},
        {"bytes", static_cast<int64_t>(body.size())}
    };
}

nlohmann::json inspectVisualPackaging(const project::ProjectStore& store, const std::string& sequenceId) {
    const auto seq = store.loadSequence(sequenceId);
    nlohmann::json clips = nlohmann::json::array();
    nlohmann::json missingDeps = nlohmann::json::array();

    for (const auto& t : seq.videoTracks) {
        for (const auto& c : t.clips) {
            const auto asset = store.getAsset(c.assetVersionId);
            bool offline = true;
            if (asset) {
                if (asset->originalPath && std::filesystem::exists(pathFromUtf8(*asset->originalPath))) offline = false;
                else if (asset->relativePath && std::filesystem::exists(store.root() / pathFromUtf8(*asset->relativePath))) offline = false;
            }
            if (offline) {
                missingDeps.push_back({{"clipId", c.clipId}, {"kind", "media"}, {"detail", "source media offline"}});
            }
            const bool hasReframe = c.transform.cropLeft > 0 || c.transform.cropTop > 0 ||
                                    c.transform.cropRight > 0 || c.transform.cropBottom > 0 ||
                                    c.transform.scale != 1.0 || c.transform.x != 0.0 || c.transform.y != 0.0;
            const bool hasColor = c.transform.brightness != 0.0 || c.transform.contrast != 1.0 ||
                                  c.transform.saturation != 1.0 || c.transform.temperature != 0.0;
            clips.push_back({
                {"clipId", c.clipId},
                {"trackId", t.trackId},
                {"assetVersionId", c.assetVersionId},
                {"rotationDeg", c.transform.rotationDeg},
                {"hasReframe", hasReframe},
                {"hasColor", hasColor},
                {"keyframeCount", static_cast<int64_t>(c.transform.keys.size())},
                {"hasSpeedCurve", bool(c.speed && !c.speed->keys.empty())},
                {"speedKeyframeCount", c.speed ? static_cast<int64_t>(c.speed->keys.size()) : int64_t{0}},
                {"speedDurationMode", c.speed ? c.speed->durationMode : std::string{"ripple"}},
                {"currentDurationFrames", c.timeline.duration()},
                {"fadeIn", c.transform.fadeIn},
                {"fadeOut", c.transform.fadeOut},
                {"background", c.transform.background},
                {"offline", offline}
            });
        }
    }

    // Check caption fonts (explicitly report if a custom font file path was specified and is missing)
    for (size_t i = 0; i < seq.captions.size(); ++i) {
        const auto& cue = seq.captions[i];
        if (!cue.font.empty() && (cue.font.find('/') != std::string::npos || cue.font.find('\\') != std::string::npos)) {
            if (!std::filesystem::exists(std::filesystem::path(pathFromUtf8(cue.font)))) {
                missingDeps.push_back({{"captionIndex", static_cast<int64_t>(i)}, {"kind", "font"}, {"detail", cue.font}});
            }
        }
    }

    return {
        {"ok", missingDeps.empty()},
        {"sequenceId", seq.sequenceId},
        {"revision", seq.revision},
        {"width", seq.width},
        {"height", seq.height},
        {"colorSpace", seq.colorSpace},
        {"clips", clips},
        {"missingDependencies", missingDeps}
    };
}


nlohmann::json addTransitionHeadless(project::ProjectStore& store, const TransitionRequest& req) {
    if (req.outgoingClipId.empty() || req.durationFrames <= 0) {
        return {{"ok", false}, {"code", "invalid_arguments"},
                {"message", "outgoingClipId must be non-empty and durationFrames > 0"}};
    }
    const auto seq = store.loadSequence(req.sequenceId);
    const Track* targetTrack = nullptr;
    const Clip* outgoing = nullptr;
    for (const auto& t : seq.videoTracks) {
        for (const auto& c : t.clips) {
            if (c.clipId == req.outgoingClipId) { targetTrack = &t; outgoing = &c; break; }
        }
        if (outgoing) break;
    }
    if (!outgoing) {
        for (const auto& t : seq.audioTracks) {
            for (const auto& c : t.clips) {
                if (c.clipId == req.outgoingClipId) { targetTrack = &t; outgoing = &c; break; }
            }
            if (outgoing) break;
        }
    }
    if (!outgoing || !targetTrack) {
        return {{"ok", false}, {"code", "clip_not_found"}, {"message", "outgoing clip not found"}};
    }
    if (targetTrack->locked) {
        return {{"ok", false}, {"code", "track_locked"}, {"message", "target track is locked"}};
    }
    if (!outgoing->enabled) {
        return {{"ok", false}, {"code", "clip_disabled"}, {"message", "outgoing clip is disabled"}};
    }
    const int64_t cut = outgoing->timeline.end;
    const Clip* incoming = nullptr;
    for (const auto& c : targetTrack->clips) {
        if (c.timeline.begin == cut && c.enabled) { incoming = &c; break; }
    }
    if (!incoming) {
        return {{"ok", false}, {"code", "no_adjacent_clip"},
                {"message", "no enabled incoming clip immediately adjacent at cut point"}};
    }
    const auto inAsset = store.getAsset(incoming->assetVersionId);
    if (!inAsset) {
        return {{"ok", false}, {"code", "asset_not_found"}, {"message", "incoming asset not found"}};
    }
    const bool still = (inAsset->kind == project::MediaKind::Image);
    const int64_t outAvailable = outgoing->timeline.duration();
    int64_t inAvailable = outAvailable;
    if (!still) {
        const auto inStartFrame = ticksToProjectFrame(incoming->sourceStart.pts, incoming->sourceStart.timeBase, seq.frameRate);
        inAvailable = std::max<int64_t>(0, inStartFrame);
    }
    const int64_t available = std::min(outAvailable, inAvailable);
    if (req.durationFrames > available) {
        return {{"ok", false}, {"code", "insufficient_headroom"},
                {"message", "insufficient transition headroom on outgoing or incoming clip; refusing hard-cut fallback"},
                {"requestedFrames", req.durationFrames},
                {"availableFrames", available},
                {"outgoingDurationFrames", outAvailable},
                {"incomingHeadroomFrames", inAvailable}};
    }
    const bool isVideo = (targetTrack->kind == TrackKind::Video);
    const std::string layerId = (isVideo ? "V-" : "A-") + targetTrack->trackId + "-blend-" + std::to_string(cut);
    const std::string blendClipId = layerId + "-clip";
    const auto frameTb = Rational{seq.frameRate.den, seq.frameRate.num};
    SourceTime startSt;
    SourceTime endSt;
    if (still) {
        startSt = SourceTime{0, frameTb};
        endSt = SourceTime{req.durationFrames, frameTb};
    } else {
        const auto inStartFrame = ticksToProjectFrame(incoming->sourceStart.pts, incoming->sourceStart.timeBase, seq.frameRate);
        const int64_t newFrame = std::max<int64_t>(0, inStartFrame - req.durationFrames);
        const auto tb = incoming->sourceStart.timeBase;
        const int64_t deltaTicks = static_cast<int64_t>(std::llround(
            double(newFrame) * double(seq.frameRate.den) * double(tb.den) /
            std::max(1.0, double(seq.frameRate.num) * double(tb.num))));
        startSt = SourceTime{std::max<int64_t>(0, deltaTicks), incoming->sourceStart.timeBase};
        endSt = incoming->sourceStart;
    }

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = seq.sequenceId;
    batch.expectedRevision = req.expectedRevision >= 0 ? req.expectedRevision : seq.revision;
    batch.requestId = req.requestId.empty() ? ("trans-" + req.outgoingClipId + "-" + std::to_string(seq.revision)) : req.requestId;
    batch.operations.emplace_back(AddTrack{layerId, targetTrack->kind, -1});
    batch.operations.emplace_back(EditTrack{layerId, "rename", isVideo ? "dissolve" : "crossfade"});
    if (targetTrack->muted) batch.operations.emplace_back(SetTrackMute{layerId, true});
    if (targetTrack->gainDb != 0) batch.operations.emplace_back(SetTrackGain{layerId, targetTrack->gainDb});
    batch.operations.emplace_back(InsertClip{layerId, blendClipId, incoming->assetVersionId,
                                             {cut - req.durationFrames, cut}, startSt, endSt, std::nullopt});
    auto image = incoming->transform;
    image.fadeIn = static_cast<int>(req.durationFrames);
    image.fadeOut = 0;
    batch.operations.emplace_back(SetTransform{blendClipId, image});
    auto outAudio = outgoing->audio;
    auto inAudio = incoming->audio;
    outAudio.fadeOutFrames = static_cast<int>(req.durationFrames);
    inAudio.fadeInFrames = static_cast<int>(req.durationFrames);
    inAudio.fadeOutFrames = 0;
    batch.operations.emplace_back(SetAudioParams{outgoing->clipId, outAudio});
    batch.operations.emplace_back(SetAudioParams{blendClipId, inAudio});

    const auto comm = store.commit(batch);
    if (!comm.ok) {
        return {{"ok", false},
                {"code", comm.conflictCode ? *comm.conflictCode : (comm.error ? comm.error->code : "commit_failed")},
                {"message", comm.error ? comm.error->message : "transition commit failed"}};
    }
    return {{"ok", true},
            {"revision", comm.newRevision},
            {"undoToken", comm.undoToken},
            {"layerTrackId", layerId},
            {"blendClipId", blendClipId},
            {"cutFrame", cut},
            {"durationFrames", req.durationFrames},
            {"availableFrames", available}};
}

}  // namespace montaduo::application
