#include <cmath>
#include "ExportJob.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <unordered_set>

namespace manduo::application {
namespace {

std::filesystem::path normPath(const std::filesystem::path& p) {
    std::error_code ec;
    auto c = std::filesystem::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

int64_t sequenceEndFrame(const Sequence& seq) {
    int64_t frames = 0;
    const auto scan = [&](const auto& tracks) {
        for (const auto& t : tracks) {
            for (const auto& c : t.clips) {
                if (c.enabled) frames = std::max(frames, c.timeline.end);
            }
        }
    };
    scan(seq.videoTracks);
    scan(seq.audioTracks);
    return frames;
}

void removeTempQuiet(const std::filesystem::path& p) {
    std::error_code ec;
    if (!p.empty() && std::filesystem::exists(p, ec)) {
        std::filesystem::remove(p, ec);
    }
}

} // namespace

FrozenExportSnapshot freezeExportSnapshot(project::ProjectStore& store,
                                          const ExportJobRequest& req) {
    FrozenExportSnapshot snap;
    unsigned char salt[16];
    sqlite3_randomness(sizeof(salt),salt);
    const auto unique=project::sha256Bytes(std::string(reinterpret_cast<const char*>(salt),sizeof(salt))).substr(0,24);
    snap.jobId=req.jobId.empty()?"exp-"+unique:req.jobId;
    snap.sequence = store.loadSequence(req.sequenceId);
    if (!req.captions) snap.sequence.captions.clear();
    snap.revision = snap.sequence.revision;
    project::SearchQuery q;
    q.limit = 100000;
    for (const auto& item : store.binPage(q, nlohmann::json::object())) {
        snap.assets.push_back(item.asset);
    }
    std::unordered_set<Id> usedAssets;
    for (const auto* tracks : {&snap.sequence.videoTracks, &snap.sequence.audioTracks}) {
        for (const auto& t : *tracks) {
            for (const auto& c : t.clips) {
                if (c.enabled && !c.assetVersionId.empty()) usedAssets.insert(c.assetVersionId);
            }
        }
    }
    for (const auto& a : snap.assets) {
        std::filesystem::path p;
        if (a.relativePath && !a.relativePath->empty()) p = store.root() / pathFromUtf8(*a.relativePath);
        else if (a.originalPath && !a.originalPath->empty()) p = pathFromUtf8(*a.originalPath);
        if (!p.empty()) snap.allBinPaths.push_back(p);
        if (!usedAssets.count(a.assetVersionId)) continue;
        snap.mediaInputs[a.assetVersionId] = media::MediaInput{p, a.kindName(), a.hasAudio};
        std::error_code ec;
        if (!p.empty() && std::filesystem::exists(p, ec)) {
            const auto sz = std::filesystem::file_size(p, ec);
            const auto mt = std::filesystem::last_write_time(p, ec).time_since_epoch().count();
            snap.frozenFileStats[a.assetVersionId] = {sz, static_cast<int64_t>(mt)};
            // Use the import identity as the expected value. Full verification runs
            // on the cancellable worker instead of blocking the stdio reader.
            snap.frozenHashes[a.assetVersionId] = a.sha256 && a.sha256->size()==64
                ? *a.sha256 : project::sha256File(p);
        }
    }
    const int64_t total = sequenceEndFrame(snap.sequence);
    snap.startFrame = std::max<int64_t>(0, req.rangeStart);
    snap.endFrame = (req.rangeEnd > snap.startFrame) ? std::min(total, req.rangeEnd) : total;
    snap.finalPath = req.outputPath;
    auto tempName = snap.finalPath.filename().wstring() + L".part-" +
                    pathFromUtf8(unique).wstring() + L".mp4";
    snap.tempPath = snap.finalPath.parent_path() / tempName;
    return snap;
}

ExportJobOutcome runFrozenExportJob(const FrozenExportSnapshot& snap,
                                    const ExportJobRequest& req,
                                    const std::atomic<bool>* cancelFlag) {
    ExportJobOutcome out;
    out.jobId = snap.jobId;
    out.frozenRevision = snap.revision;
    out.startFrame = snap.startFrame;
    out.endFrame = snap.endFrame;
    out.outputPath = pathToUtf8(snap.finalPath);
    out.tempPath = pathToUtf8(snap.tempPath);

    auto fail = [&](const std::string& code, const std::string& msg, const std::string& st = "failed") {
        removeTempQuiet(snap.tempPath);
        out.ok = false;
        out.state = st;
        out.errorCode = code;
        out.errorMessage = msg;
        return out;
    };

    if (cancelFlag && cancelFlag->load()) {
        return fail("cancelled", "export cancelled before start", "cancelled");
    }
    if (snap.endFrame <= snap.startFrame) {
        return fail("empty_range", "sequence or requested export range has zero frames");
    }

    // Target protection: never overwrite any source media file in the project bin.
    const auto targetNorm = normPath(snap.finalPath);
    for (const auto& [id, inp] : snap.mediaInputs) {
        if (normPath(inp.path) == targetNorm) {
            return fail("target_is_source", "output path points to a source media asset: " + id);
        }
    }
    for (const auto& bp : snap.allBinPaths) {
        if (normPath(bp) == targetNorm) {
            return fail("target_is_source", "output path points to a source media asset: " + pathToUtf8(bp));
        }
    }

    std::error_code ec;
    if (!req.overwrite && std::filesystem::exists(snap.finalPath, ec)) {
        return fail("target_exists", "target output already exists and overwrite is false");
    }

    if (req.beforeRenderHook) req.beforeRenderHook();
    if (cancelFlag && cancelFlag->load()) {
        return fail("cancelled", "export cancelled before render", "cancelled");
    }

    for (const auto& [id,input] : snap.mediaInputs) {
        auto expected=snap.frozenHashes.find(id);
        if(expected==snap.frozenHashes.end() || expected->second.empty() ||
           !std::filesystem::is_regular_file(input.path,ec))
            return fail("media_offline","source media unavailable: "+id);
        const auto actual=project::sha256File(input.path,cancelFlag);
        if(cancelFlag && cancelFlag->load()) return fail("cancelled","source check cancelled","cancelled");
        if(actual!=expected->second) return fail("media_changed","original media changed: "+id);
    }

    if (!snap.tempPath.parent_path().empty()) {
        std::filesystem::create_directories(snap.tempPath.parent_path(), ec);
        if (ec) return fail("io_error", "cannot create output directory: " + ec.message());
    }

    out.hwAccelRequested = req.hwAccel.empty() ? "off" : req.hwAccel;
    try {
        media::Engine engine;
        if (out.hwAccelRequested == "auto" || out.hwAccelRequested == "nvenc" || out.hwAccelRequested == "qsv") {
            engine.setHwAccel("d3d11va");
        } else {
            engine.setHwAccel("");
        }
        media::EncodeSettings enc;
        enc.rate = req.sampleRate > 0 ? req.sampleRate : 48000;
        enc.channels = req.channels > 0 ? req.channels : 2;
        enc.kbps = req.kbps;
        enc.hwAccel = out.hwAccelRequested;
        const int64_t totalFrames = std::max<int64_t>(1, snap.endFrame - snap.startFrame);
        if (cancelFlag || req.progressCallback) {
            enc.progress = [cancelFlag, &req, totalFrames](int percent) {
                if (cancelFlag && cancelFlag->load()) throw std::runtime_error("__export_cancelled__");
                if (req.progressCallback) {
                    const double pct = std::clamp(static_cast<double>(percent), 0.0, 100.0);
                    const int64_t approxFrame = std::clamp<int64_t>(
                        static_cast<int64_t>(std::llround(pct * static_cast<double>(totalFrames) / 100.0)),
                        0, totalFrames);
                    req.progressCallback(approxFrame, totalFrames, pct);
                }
            };
        }
        const int fpsInt = std::max(1, static_cast<int>(std::llround(
            double(snap.sequence.frameRate.num) / std::max<int64_t>(1, snap.sequence.frameRate.den))));
        engine.setMediaInputs(snap.mediaInputs);
        if (!engine.buildGraph(snap.sequence)) return fail("graph_failed", engine.error());
        const auto rep = engine.exportRange(snap.tempPath, snap.startFrame, snap.endFrame, fpsInt, enc);
        out.videoCodecUsed = rep.videoCodecUsed;
        out.usedHardwareEncode = rep.usedHardwareEncode;
        out.usedHardwareDecode = rep.usedHardwareDecode;
        if (rep.frameCount <= 0 || !std::filesystem::exists(snap.tempPath, ec)) {
            return fail("render_failed", rep.notes.empty() ? "export produced no output file" : rep.notes);
        }
    } catch (const std::exception& e) {
        if (std::string(e.what()) == "__export_cancelled__") {
            return fail("cancelled", "export cancelled during render", "cancelled");
        }
        return fail("render_failed", e.what());
    }

    if (cancelFlag && cancelFlag->load()) {
        return fail("cancelled", "export cancelled after render before verification", "cancelled");
    }

    // Independent verification on temp file BEFORE promoting.
    DeliveryExpectation expect;
    expect.expectedWidth = snap.sequence.width;
    expect.expectedHeight = snap.sequence.height;
    expect.expectedFrames = snap.endFrame - snap.startFrame;
    expect.expectedFps = snap.sequence.frameRate;
    expect.expectAudio = true;
    expect.expectedSampleRate = req.sampleRate > 0 ? req.sampleRate : 48000;
    out.tempCheck = verifyDeliveredFile(snap.tempPath, expect);
    if (!out.tempCheck.ok) {
        return fail("temp_verification_failed",
                    "temp export failed independent verification: " +
                    (out.tempCheck.errors.empty() ? "unknown" : out.tempCheck.errors.front()));
    }

    if (req.beforePromoteHook) req.beforePromoteHook();
    for(const auto& [id,stat] : snap.frozenFileStats) {
        const auto& path=snap.mediaInputs.at(id).path;
        if(std::filesystem::file_size(path,ec)!=stat.first || ec ||
           std::filesystem::last_write_time(path,ec).time_since_epoch().count()!=stat.second || ec)
            return fail("media_changed","original media changed during render: "+id);
    }
    if (cancelFlag && cancelFlag->load()) {
        return fail("cancelled", "export cancelled before promotion", "cancelled");
    }

    // Re-check target existence right before promotion (guards against file created after enqueue).
    if (!req.overwrite && std::filesystem::exists(snap.finalPath, ec)) {
        return fail("target_exists_on_promote",
                    "target file appeared after enqueue; refusing to overwrite existing deliverable");
    }

    // Atomic promotion (on Windows, replace existing only when overwrite=true).
    // Keep per-job backup until AFTER final post-promote SHA-256 verification succeeds.
    std::filesystem::path backup;
    bool hasBackup = false;
    if (req.overwrite && std::filesystem::exists(snap.finalPath, ec)) {
        backup = snap.tempPath;
        backup += L".old-bak";
        std::filesystem::rename(snap.finalPath, backup, ec);
        if (ec) return fail("promote_failed", "cannot stage existing target backup: " + ec.message());
        hasBackup = true;
        std::filesystem::rename(snap.tempPath, snap.finalPath, ec);
        if (ec) {
            std::error_code rb;
            std::filesystem::rename(backup, snap.finalPath, rb);
            return fail("promote_failed", "cannot promote temp file: " + ec.message());
        }
    } else {
        std::filesystem::rename(snap.tempPath, snap.finalPath, ec);
        if (ec) return fail("promote_failed", "cannot promote temp file: " + ec.message());
    }

    // P2-4: Reuse tempCheck decoded verification after atomic promotion; verify file existence, size and SHA-256.
    std::error_code finalEc;
    const bool finalExists = std::filesystem::is_regular_file(snap.finalPath, finalEc);
    const int64_t finalBytes = finalExists ? static_cast<int64_t>(std::filesystem::file_size(snap.finalPath, finalEc)) : 0;
    const std::string finalHash = (finalExists && !finalEc && finalBytes == out.tempCheck.fileSize)
        ? project::sha256File(snap.finalPath)
        : std::string{};
    if (!finalExists || finalEc || finalBytes != out.tempCheck.fileSize || finalHash != out.tempCheck.sha256) {
        if (hasBackup) {
            std::error_code rb;
            auto quarantine = snap.tempPath;
            quarantine += L".failed";
            std::filesystem::rename(snap.finalPath, quarantine, rb);
            std::filesystem::rename(backup, snap.finalPath, rb);
        }
        out.ok = false;
        out.state = "failed";
        out.errorCode = "post_promote_verification_failed";
        out.errorMessage = "final delivered file failed verification or digest mismatch";
        return out;
    }
    if (hasBackup) {
        std::error_code rmEc;
        std::filesystem::remove(backup, rmEc);
    }
    out.finalCheck = out.tempCheck;
    out.finalCheck.path = pathToUtf8(snap.finalPath);
    out.reusedTempVerification = true;

    out.manifest = buildDeliveryManifest(req.projectDir, snap.sequence, snap.assets, out.finalCheck);
    out.ok = true;
    out.state = "completed";
    return out;
}

nlohmann::json toJson(const ExportJobOutcome& o) {
    return {
        {"ok", o.ok},
        {"jobId", o.jobId},
        {"state", o.state},
        {"errorCode", o.errorCode},
        {"errorMessage", o.errorMessage},
        {"frozenRevision", o.frozenRevision},
        {"startFrame", o.startFrame},
        {"endFrame", o.endFrame},
        {"outputPath", o.outputPath},
        {"tempPath", o.tempPath},
        {"hwAccelRequested", o.hwAccelRequested},
        {"usedHardwareDecode", o.usedHardwareDecode},
        {"usedHardwareEncode", o.usedHardwareEncode},
        {"videoCodecUsed", o.videoCodecUsed},
        {"reusedTempVerification", o.reusedTempVerification},
        {"tempCheck", toJson(o.tempCheck)},
        {"finalCheck", toJson(o.finalCheck)},
        {"manifest", o.manifest}
    };
}

} // namespace manduo::application
