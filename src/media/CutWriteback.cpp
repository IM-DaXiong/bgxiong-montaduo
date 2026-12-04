#include "CutWriteback.h"
#include "CutDetector.h"
#include "Engine.h"
#include "common/PathUtf8.h"
#include "domain/CommandApply.h"
#include "project/JsonCodec.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <memory>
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

nlohmann::json failJson(const std::string& code, const std::string& message) {
    return {{"ok", false}, {"code", code}, {"message", message}};
}

std::vector<Track*> allTracks(Sequence& seq) {
    std::vector<Track*> out;
    for (auto& t : seq.videoTracks) out.push_back(&t);
    for (auto& t : seq.audioTracks) out.push_back(&t);
    return out;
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
    nlohmann::json candidates = nlohmann::json::array();
    double best = 0;
    int64_t firstPts = 0;
    int64_t lastPts = 0;
    for (size_t i = 0; i < report.cuts.size(); ++i) {
        const auto& mark = report.cuts[i];
        std::ostringstream id;
        id << "cut-" << std::setw(3) << std::setfill('0') << (i + 1);
        candidates.push_back({{"id", id.str()},
                              {"sourceFrame", mark.frame},
                              {"confidence", mark.confidence},
                              {"reason", report.algorithm}});
        if (mark.confidence > best) best = mark.confidence;
        if (i == 0) firstPts = mark.frame;
        lastPts = mark.frame;
    }

    nlohmann::json payload = {{"algorithm", report.algorithm},
                              {"threshold", threshold},
                              {"source", media.string()},
                              {"candidates", candidates}};

    project::AnalysisRecord row;
    row.analysisId = "an-cuts-" + assetVersionId;
    row.assetVersionId = assetVersionId;
    row.kind = "cuts";
    row.algorithmVersion = report.algorithm;
    row.confidence = best;
    row.startPts = firstPts;
    row.endPts = lastPts;
    row.timeBase = rec->timeBase.den > 0 ? rec->timeBase : Rational{1, 24};
    row.payload = payload.dump();
    store.upsertAnalysis(row);

    const auto revisionAfter = store.currentRevision();
    return {{"ok", true},
            {"analysisId", row.analysisId},
            {"assetVersionId", assetVersionId},
            {"algorithmVersion", report.algorithm},
            {"count", candidates.size()},
            {"candidates", candidates},
            {"revision", revisionAfter},
            {"revisionUnchanged", revisionAfter == revisionBefore},
            {"source", media.string()}};
}

nlohmann::json applyPersistedCuts(project::ProjectStore& store, const std::string& analysisId, const std::string& mode,
                                  const std::string& sequenceId, const std::string& requestId,
                                  const std::vector<std::string>& candidateIds, int64_t expectedRevision) {
    auto row = store.getAnalysis(analysisId);
    if (!row) return failJson("analysis_not_found", analysisId);
    nlohmann::json payload;
    try {
        payload = nlohmann::json::parse(row->payload);
    } catch (const std::exception& ex) {
        return failJson("invalid_payload", ex.what());
    }
    const auto all = payload.value("candidates", nlohmann::json::array());
    std::vector<nlohmann::json> selected;
    if (candidateIds.empty()) {
        for (const auto& c : all) selected.push_back(c);
    } else {
        for (const auto& wanted : candidateIds) {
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

    auto seq = store.loadSequence(sequenceId.empty() ? "seq-1" : sequenceId);
    std::vector<Command> ops;
    nlohmann::json planned = nlohmann::json::array();
    // Ascending source frames so later splits see the right-hand clip created by earlier ones.
    std::sort(selected.begin(), selected.end(), [](const nlohmann::json& a, const nlohmann::json& b) {
        return a.value("sourceFrame", int64_t{0}) < b.value("sourceFrame", int64_t{0});
    });

    Sequence working = seq;
    for (const auto& cand : selected) {
        const auto sourceFrame = cand.value("sourceFrame", int64_t{0});
        const auto candId = cand.value("id", std::string("cut"));
        bool matched = false;
        for (auto* track : allTracks(working)) {
            if (track->locked) continue;
            // Copy clip list because applyCommand mutates it.
            const auto clips = track->clips;
            const auto trackId = track->trackId;
            for (const auto& clip : clips) {
                if (clip.assetVersionId != row->assetVersionId) continue;
                const auto t = clip.timeline.begin + (sourceFrame - clip.sourceStart.pts);
                if (t <= clip.timeline.begin || t >= clip.timeline.end) continue;
                const Id rightId = clip.clipId + "-r-" + candId;
                SplitClip split{clip.clipId, t, rightId};
                auto outcome = applyCommand(working, split, static_cast<int>(ops.size()));
                if (!outcome.ok) {
                    return failJson(outcome.error.code.empty() ? "split_failed" : outcome.error.code, outcome.error.message);
                }
                working = std::move(outcome.sequence);
                ops.emplace_back(std::move(split));
                planned.push_back({{"candidateId", candId},
                                   {"sourceFrame", sourceFrame},
                                   {"clipId", clip.clipId},
                                   {"rightClipId", rightId},
                                   {"atTimelineFrame", t},
                                   {"trackId", trackId}});
                matched = true;
            }
        }
        if (!matched) {
            planned.push_back({{"candidateId", candId},
                               {"sourceFrame", sourceFrame},
                               {"skipped", true},
                               {"reason", "no_unlocked_clip_contains_frame"}});
        }
    }

    if (ops.empty()) {
        return {{"ok", true},
                {"mode", mode},
                {"analysisId", analysisId},
                {"applied", 0},
                {"planned", planned},
                {"revision", store.currentRevision()},
                {"message", "no splits to apply"}};
    }

    EditBatch batch;
    batch.projectId = store.projectId();
    batch.sequenceId = seq.sequenceId;
    batch.expectedRevision = expectedRevision >= 0 ? expectedRevision : store.currentRevision();
    batch.requestId = requestId.empty() ? ("cuts-" + analysisId) : requestId;
    batch.operations = std::move(ops);

    if (mode == "preview") {
        const auto preview = store.preview(batch);
        nlohmann::json out = {{"ok", preview.ok},
                              {"mode", "preview"},
                              {"analysisId", analysisId},
                              {"revision", preview.unchangedRevision},
                              {"revisionUnchanged", true},
                              {"applied", planned.size()},
                              {"planned", planned},
                              {"requestId", batch.requestId}};
        if (preview.error)
            out["error"] = {{"code", preview.error->code}, {"message", preview.error->message}, {"index", preview.error->index}};
        nlohmann::json changes = nlohmann::json::array();
        for (const auto& c : preview.changes) changes.push_back(changeToJson(c));
        out["changes"] = changes;
        return out;
    }
    if (mode != "commit") return failJson("invalid_mode", mode);

    const auto committed = store.commit(batch);
    nlohmann::json out = {{"ok", committed.ok},
                          {"mode", "commit"},
                          {"analysisId", analysisId},
                          {"revision", committed.newRevision},
                          {"receiptId", committed.receiptId},
                          {"undoToken", committed.undoToken},
                          {"newClipIds", committed.newClipIds},
                          {"applied", planned.size()},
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

}  // namespace montaduo::media
