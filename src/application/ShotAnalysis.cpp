#include "ShotAnalysis.h"
#include "EventSearch.h"
#include "ShotFrames.h"
#include "ShotRhythm.h"
#include "common/PathUtf8.h"
#include "media/CutDetector.h"
#include "media/SourceClock.h"
#include "project/Sha256.h"
#include <algorithm>
#include <iomanip>
#include <map>
#include <sstream>

namespace manduo::application {
namespace {

std::filesystem::path resolveMediaPath(const project::ProjectStore& store, const project::AssetVersionRecord& rec) {
    if (rec.originalPath && !rec.originalPath->empty()) {
        auto p = pathFromUtf8(*rec.originalPath);
        if (std::filesystem::exists(p)) return p;
    }
    if (rec.relativePath && !rec.relativePath->empty()) {
        auto p = store.root() / pathFromUtf8(*rec.relativePath);
        if (std::filesystem::exists(p)) return p;
    }
    return {};
}

std::string makeRevisionRowId(const std::string& analysisRef, int64_t revision) {
    return analysisRef + "@r" + std::to_string(revision);
}

std::string encodeCursor(const std::string& analysisRef, int64_t revision, const std::string& view, size_t offset) {
    return analysisRef + "|" + std::to_string(revision) + "|" + view + "|" + std::to_string(offset);
}

bool decodeCursor(const std::string& cursor, const std::string& expectedRef, int64_t expectedRev,
                  const std::string& expectedView, size_t& outOffset) {
    if (cursor.empty()) {
        outOffset = 0;
        return true;
    }
    std::vector<std::string> parts;
    std::stringstream ss(cursor);
    std::string seg;
    while (std::getline(ss, seg, '|')) parts.push_back(seg);
    if (parts.size() != 4) return false;
    if (parts[0] != expectedRef || parts[2] != expectedView) return false;
    try {
        if (std::stoll(parts[1]) != expectedRev) return false;
        outOffset = static_cast<size_t>(std::stoull(parts[3]));
        return true;
    } catch (...) {
        return false;
    }
}

nlohmann::json loadManifestRevision(const project::ProjectStore& store, const std::string& analysisRef,
                                    int64_t requestedRev, int64_t& resolvedRev) {
    auto head = store.getAnalysis(analysisRef);
    if (!head) return nlohmann::json();
    auto headDoc = nlohmann::json::parse(head->payload, nullptr, false);
    if (headDoc.is_discarded()) return nlohmann::json();
    const int64_t latestRev = headDoc.value("revision", int64_t{1});
    resolvedRev = (requestedRev > 0) ? requestedRev : latestRev;
    if (resolvedRev == latestRev) return headDoc;
    auto revRow = store.getAnalysis(makeRevisionRowId(analysisRef, resolvedRev));
    if (!revRow) return nlohmann::json();
    auto revDoc = nlohmann::json::parse(revRow->payload, nullptr, false);
    return revDoc.is_discarded() ? nlohmann::json() : revDoc;
}

}  // namespace

nlohmann::json startShotAnalysis(project::ProjectStore& store, const ShotAnalysisStartRequest& req) {
    if (req.items.empty()) {
        return {{"ok", false}, {"code", "empty_scope"}, {"message", "items must not be empty"}};
    }

    // Build deterministic analysisRef from requestId or ordered items
    std::ostringstream seed;
    seed << req.requestId << "|";
    for (const auto& it : req.items) {
        seed << it.itemId << ":" << it.assetVersionId << ":" << it.sourceInFrame << ":" << it.sourceOutFrame
             << ":" << std::fixed << std::setprecision(3) << it.threshold << ";";
    }
    const std::string hash = project::sha256Bytes(seed.str()).substr(0, 16);
    const std::string analysisRef = "sa-" + hash;
    const std::string jobId = "job-sa-" + hash;

    // Idempotent replay by requestId
    if (!req.requestId.empty()) {
        if (auto existing = store.getAnalysis(analysisRef)) {
            auto doc = nlohmann::json::parse(existing->payload, nullptr, false);
            if (!doc.is_discarded() && doc.value("requestId", "") == req.requestId) {
                return {
                    {"ok", true},
                    {"idempotentReplay", true},
                    {"jobId", jobId},
                    {"analysisRef", analysisRef},
                    {"revision", doc.value("revision", int64_t{1})},
                    {"items", doc.value("items", nlohmann::json::array())},
                    {"shotCount", static_cast<int64_t>(doc.value("shots", nlohmann::json::array()).size())}
                };
            }
        }
    }

    nlohmann::json itemsOut = nlohmann::json::array();
    nlohmann::json shotsOut = nlohmann::json::array();
    nlohmann::json audioOut = nlohmann::json::array();
    nlohmann::json eventsOut = nlohmann::json::array();
    nlohmann::json missingOut = nlohmann::json::array();

    // Content dedup map: sha256 -> first itemId
    std::map<std::string, std::string> seenContent;
    std::string primaryAssetId;

    for (size_t idx = 0; idx < req.items.size(); ++idx) {
        if (idx && req.onProgress) req.onProgress(idx);
        const auto& item = req.items[idx];
        const std::string itemId = item.itemId.empty() ? ("item-" + std::to_string(idx + 1)) : item.itemId;
        if (primaryAssetId.empty()) primaryAssetId = item.assetVersionId;

        auto asset = store.getAsset(item.assetVersionId);
        if (!asset) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "failed"},
                                {"errorCode", "asset_not_found"}, {"errorMessage", "asset version not found"}, {"shotCount", 0}});
            missingOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"reason", "asset_not_found"}});
            continue;
        }
        const auto media = resolveMediaPath(store, *asset);
        if (media.empty() || !std::filesystem::exists(media)) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "failed"},
                                {"errorCode", "media_offline"}, {"errorMessage", "media file missing on disk"}, {"shotCount", 0}});
            missingOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"reason", "media_offline"}});
            continue;
        }

        // Content dedup check (preserve user order, skip duplicate decode when exact same media + range)
        const std::string contentKey = (asset->sha256 && !asset->sha256->empty() ? *asset->sha256 : pathToUtf8(media)) +
                                       "|" + std::to_string(item.sourceInFrame) + "|" + std::to_string(item.sourceOutFrame);
        if (auto it = seenContent.find(contentKey); it != seenContent.end()) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "deduplicated"},
                                {"duplicateOfItemId", it->second}, {"shotCount", 0}});
            continue;
        }
        seenContent[contentKey] = itemId;

        const auto clock = media::SourceClock::fromFile(media);
        const int64_t totalFrames = clock.frameCount();
        if (totalFrames <= 0) {
            itemsOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"status", "failed"},
                                {"errorCode", "probe_failed"}, {"errorMessage", "cannot probe video stream"}, {"shotCount", 0}});
            missingOut.push_back({{"itemId", itemId}, {"assetVersionId", item.assetVersionId}, {"reason", "probe_failed"}});
            continue;
        }

        const int64_t rangeIn = (item.sourceInFrame >= 0) ? std::min(item.sourceInFrame, totalFrames - 1) : 0;
        const int64_t rangeOut = (item.sourceOutFrame > rangeIn) ? std::min(item.sourceOutFrame, totalFrames) : totalFrames;

        const auto cutReport = media::detectCuts(media, item.threshold);

        // Build shot boundaries within [rangeIn, rangeOut)
        std::vector<int64_t> bounds;
        bounds.push_back(rangeIn);
        std::map<int64_t, media::CutMark> markByFrame;
        for (const auto& cm : cutReport.cuts) {
            if (cm.frame > rangeIn && cm.frame < rangeOut) {
                bounds.push_back(cm.frame);
                markByFrame[cm.frame] = cm;
            }
        }
        bounds.push_back(rangeOut);
        std::sort(bounds.begin(), bounds.end());
        bounds.erase(std::unique(bounds.begin(), bounds.end()), bounds.end());

        std::vector<ShotSpan> itemSpans;
        int ordinal = 0;
        for (size_t b = 0; b + 1 < bounds.size(); ++b) {
            ++ordinal;
            const int64_t inF = bounds[b];
            const int64_t outF = bounds[b + 1];
            const auto inT = clock.frameAt(inF);
            const auto lastT = clock.frameAt(std::max(inF, outF - 1));
            std::ostringstream sid;
            sid << itemId << "-" << std::setw(3) << std::setfill('0') << ordinal;

            const auto reps = selectShotRepresentativeFrames(media, clock, inF, outF);
            nlohmann::json boundaryOut = nlohmann::json::object();
            if (auto mit = markByFrame.find(outF); mit != markByFrame.end()) {
                boundaryOut = {
                    {"type", mit->second.type},
                    {"frame", mit->second.frame},
                    {"pts", std::to_string(mit->second.pts)},
                    {"score", mit->second.confidence},
                    {"algorithm", cutReport.algorithm}
                };
            } else {
                boundaryOut = {{"type", "end_of_range"}, {"frame", outF}, {"pts", std::to_string(lastT.outPts)}};
            }

            shotsOut.push_back({
                {"itemId", itemId},
                {"assetVersionId", item.assetVersionId},
                {"analysisRevision", 1},
                {"shotId", sid.str()},
                {"ordinal", ordinal},
                {"tombstone", false},
                {"timeBase", {{"num", clock.timeBase.num}, {"den", clock.timeBase.den}}},
                {"streamStartPts", std::to_string(clock.streamStartPts)},
                {"inFrame", inF},
                {"outFrame", outF},
                {"inPts", std::to_string(inT.inPts)},
                {"outPts", std::to_string(lastT.outPts)},
                {"boundaryOut", boundaryOut},
                {"frames", reps},
                {"eventRefs", nlohmann::json::array()},
                {"audioRefs", nlohmann::json::array()},
                {"manualLocks", nlohmann::json::array()},
                {"review", "pending"}
            });

            itemSpans.push_back({
                sid.str(), inF, outF,
                static_cast<double>(inT.inPts) * clock.timeBase.toDouble(),
                static_cast<double>(lastT.outPts) * clock.timeBase.toDouble()
            });
        }

        if (item.includeAudio) {
            auto rhythm = analyzeShotRhythm(store, item.assetVersionId, media, clock, itemSpans, item.audioTrack);
            rhythm["itemId"] = itemId;
            audioOut.push_back(std::move(rhythm));
        }

        if (item.includeEvents) {
            EventIndexOptions eopts;
            eopts.assetVersionId = item.assetVersionId;
            auto ev = indexAssetEvents(store, eopts);
            ev["itemId"] = itemId;
            eventsOut.push_back(std::move(ev));
        }

        itemsOut.push_back({
            {"itemId", itemId},
            {"assetVersionId", item.assetVersionId},
            {"status", "ok"},
            {"shotCount", ordinal},
            {"totalFrames", totalFrames},
            {"variableFrameRate", clock.variable},
            {"timestampQuality", clock.timestampQuality},
            {"timeBase", {{"num", clock.timeBase.num}, {"den", clock.timeBase.den}}}
        });
    }

    nlohmann::json manifest = {
        {"analysisRef", analysisRef},
        {"jobId", jobId},
        {"revision", 1},
        {"requestId", req.requestId},
        {"items", itemsOut},
        {"shots", shotsOut},
        {"audio", audioOut},
        {"events", eventsOut},
        {"missing", missingOut},
        {"lineage", nlohmann::json::array()}
    };

    project::AnalysisRecord headRec;
    headRec.analysisId = analysisRef;
    headRec.assetVersionId = primaryAssetId.empty() ? "multi" : primaryAssetId;
    headRec.kind = "shot_manifest";
    headRec.algorithmVersion = "shot-manifest-v1";
    headRec.confidence = 1.0;
    headRec.timeBase = {1, 1000};
    headRec.payload = manifest.dump();
    store.upsertAnalysis(headRec);

    project::AnalysisRecord revRec = headRec;
    revRec.analysisId = makeRevisionRowId(analysisRef, 1);
    revRec.kind = "shot_manifest_revision";
    store.upsertAnalysis(revRec);
    if (req.onProgress) req.onProgress(req.items.size());

    return {
        {"ok", true},
        {"jobId", jobId},
        {"status", "succeeded"},
        {"analysisRef", analysisRef},
        {"revision", 1},
        {"items", itemsOut},
        {"shotCount", static_cast<int64_t>(shotsOut.size())},
        {"missingCount", static_cast<int64_t>(missingOut.size())}
    };
}

nlohmann::json readShotAnalysis(const project::ProjectStore& store, const ShotAnalysisReadRequest& req) {
    int64_t rev = 0;
    const auto doc = loadManifestRevision(store, req.analysisRef, req.revision, rev);
    if (doc.is_null()) {
        return {{"ok", false}, {"code", "analysis_not_found"}, {"message", req.analysisRef}};
    }

    const std::string view = req.view.empty() ? "summary" : req.view;
    size_t offset = 0;
    if (!decodeCursor(req.cursor, req.analysisRef, rev, view, offset)) {
        return {{"ok", false},
                {"code", "cursor_scope_mismatch"},
                {"message", "cursor does not match requested analysisRef, revision, or view"}};
    }

    const int limit = std::clamp(req.limit, 1, 200);
    if (view == "summary") {
        return {
            {"ok", true},
            {"analysisRef", req.analysisRef},
            {"revision", rev},
            {"view", "summary"},
            {"items", doc.value("items", nlohmann::json::array())},
            {"shotCount", static_cast<int64_t>(doc.value("shots", nlohmann::json::array()).size())},
            {"audioCount", static_cast<int64_t>(doc.value("audio", nlohmann::json::array()).size())},
            {"eventCount", static_cast<int64_t>(doc.value("events", nlohmann::json::array()).size())},
            {"missingCount", static_cast<int64_t>(doc.value("missing", nlohmann::json::array()).size())}
        };
    }

    nlohmann::json arr = nlohmann::json::array();
    if (view == "shots") arr = doc.value("shots", nlohmann::json::array());
    else if (view == "events") arr = doc.value("events", nlohmann::json::array());
    else if (view == "audio") arr = doc.value("audio", nlohmann::json::array());
    else if (view == "missing") arr = doc.value("missing", nlohmann::json::array());
    else return {{"ok", false}, {"code", "invalid_view"}, {"message", view}};

    nlohmann::json page = nlohmann::json::array();
    const size_t total = arr.size();
    const size_t end = std::min(total, offset + static_cast<size_t>(limit));
    for (size_t i = offset; i < end; ++i) page.push_back(arr[i]);
    const std::string nextCursor = (end < total) ? encodeCursor(req.analysisRef, rev, view, end) : "";

    return {
        {"ok", true},
        {"analysisRef", req.analysisRef},
        {"revision", rev},
        {"view", view},
        {"total", static_cast<int64_t>(total)},
        {"offset", static_cast<int64_t>(offset)},
        {"items", page},
        {"nextCursor", nextCursor}
    };
}

nlohmann::json reviseShotAnalysis(project::ProjectStore& store, const ShotAnalysisReviseRequest& req) {
    auto head = store.getAnalysis(req.analysisRef);
    if (!head) return {{"ok", false}, {"code", "analysis_not_found"}, {"message", req.analysisRef}};
    auto doc = nlohmann::json::parse(head->payload, nullptr, false);
    if (doc.is_discarded()) return {{"ok", false}, {"code", "invalid_payload"}, {"message", "corrupt manifest"}};

    const int64_t currentRev = doc.value("revision", int64_t{1});
    if (req.baseRevision != currentRev) {
        return {{"ok", false},
                {"code", "revision_conflict"},
                {"message", "baseRevision does not match current analysis revision"},
                {"baseRevision", req.baseRevision},
                {"currentRevision", currentRev}};
    }

    auto& shots = doc["shots"];
    auto& lineage = doc["lineage"];
    const int64_t nextRev = currentRev + 1;
    nlohmann::json affected = nlohmann::json::array();
    nlohmann::json conflicts = nlohmann::json::array();

    for (const auto& act : req.actions) {
        if (!act.is_object()) continue;
        const std::string op = act.value("op", "");
        if (op == "lock_frame") {
            const std::string shotId = act.value("shotId", "");
            const int64_t frame = act.value("frame", int64_t{0});
            const std::string role = act.value("role", "representative");
            bool found = false;
            for (auto& sh : shots) {
                if (sh.value("shotId", "") == shotId && !sh.value("tombstone", false)) {
                    sh["manualLocks"].push_back({{"role", role}, {"frame", frame}, {"revision", nextRev}});
                    sh["analysisRevision"] = nextRev;
                    affected.push_back(shotId);
                    found = true;
                    break;
                }
            }
            if (!found) conflicts.push_back({{"op", op}, {"shotId", shotId}, {"code", "shot_not_found"}});
        } else if (op == "set_label") {
            const std::string shotId = act.value("shotId", "");
            bool found = false;
            for (auto& sh : shots) {
                if (sh.value("shotId", "") == shotId && !sh.value("tombstone", false)) {
                    if (act.contains("review")) sh["review"] = act["review"];
                    if (act.contains("label")) sh["label"] = act["label"];
                    sh["analysisRevision"] = nextRev;
                    affected.push_back(shotId);
                    found = true;
                    break;
                }
            }
            if (!found) conflicts.push_back({{"op", op}, {"shotId", shotId}, {"code", "shot_not_found"}});
        } else if (op == "split_shot") {
            const std::string shotId = act.value("shotId", "");
            const int64_t splitFrame = act.value("splitFrame", int64_t{-1});
            bool found = false;
            for (size_t i = 0; i < shots.size(); ++i) {
                if (shots[i].value("shotId", "") == shotId && !shots[i].value("tombstone", false)) {
                    const int64_t inF = shots[i].value("inFrame", int64_t{0});
                    const int64_t outF = shots[i].value("outFrame", int64_t{0});
                    if (splitFrame <= inF || splitFrame >= outF) {
                        conflicts.push_back({{"op", op}, {"shotId", shotId}, {"code", "split_out_of_range"}});
                        found = true;
                        break;
                    }
                    nlohmann::json left = shots[i];
                    nlohmann::json right = shots[i];
                    const std::string leftId = shotId + "a";
                    const std::string rightId = shotId + "b";
                    left["shotId"] = leftId;
                    left["parentShotId"] = shotId;
                    left["outFrame"] = splitFrame;
                    left["analysisRevision"] = nextRev;
                    right["shotId"] = rightId;
                    right["parentShotId"] = shotId;
                    right["inFrame"] = splitFrame;
                    right["analysisRevision"] = nextRev;
                    shots[i]["tombstone"] = true;
                    shots[i]["replacedBy"] = {leftId, rightId};
                    shots.push_back(left);
                    shots.push_back(right);
                    lineage.push_back({{"op", "split"}, {"parentShotId", shotId}, {"children", {leftId, rightId}}, {"revision", nextRev}});
                    affected.push_back(shotId);
                    affected.push_back(leftId);
                    affected.push_back(rightId);
                    found = true;
                    break;
                }
            }
            if (!found) conflicts.push_back({{"op", op}, {"shotId", shotId}, {"code", "shot_not_found"}});
        } else if (op == "merge_shots") {
            const std::string leftId = act.value("leftShotId", "");
            const std::string rightId = act.value("rightShotId", "");
            int li = -1, ri = -1;
            for (size_t i = 0; i < shots.size(); ++i) {
                if (shots[i].value("tombstone", false)) continue;
                if (shots[i].value("shotId", "") == leftId) li = static_cast<int>(i);
                if (shots[i].value("shotId", "") == rightId) ri = static_cast<int>(i);
            }
            if (li < 0 || ri < 0 || li == ri) {
                conflicts.push_back({{"op", op}, {"leftShotId", leftId}, {"rightShotId", rightId}, {"code", "shot_not_found"}});
            } else {
                nlohmann::json merged = shots[static_cast<size_t>(li)];
                const std::string mergedId = leftId + "+" + rightId;
                merged["shotId"] = mergedId;
                merged["parentShotId"] = leftId;
                merged["parentShotIds"] = {leftId, rightId};
                merged["outFrame"] = shots[static_cast<size_t>(ri)]["outFrame"];
                merged["outPts"] = shots[static_cast<size_t>(ri)]["outPts"];
                merged["boundaryOut"] = shots[static_cast<size_t>(ri)]["boundaryOut"];
                merged["analysisRevision"] = nextRev;
                shots[static_cast<size_t>(li)]["tombstone"] = true;
                shots[static_cast<size_t>(ri)]["tombstone"] = true;
                shots.push_back(merged);
                lineage.push_back({{"op", "merge"}, {"parents", {leftId, rightId}}, {"child", mergedId}, {"revision", nextRev}});
                affected.push_back(leftId);
                affected.push_back(rightId);
                affected.push_back(mergedId);
            }
        }
    }

    doc["revision"] = nextRev;
    head->payload = doc.dump();
    store.upsertAnalysis(*head);

    project::AnalysisRecord revRec = *head;
    revRec.analysisId = makeRevisionRowId(req.analysisRef, nextRev);
    revRec.kind = "shot_manifest_revision";
    store.upsertAnalysis(revRec);

    return {
        {"ok", true},
        {"analysisRef", req.analysisRef},
        {"baseRevision", req.baseRevision},
        {"revision", nextRev},
        {"affectedShotIds", affected},
        {"conflicts", conflicts},
        {"lineage", lineage}
    };
}

nlohmann::json exportShotAnalysisFrames(project::ProjectStore& store, const ShotAnalysisExportFramesRequest& req) {
    int64_t rev = 0;
    const auto doc = loadManifestRevision(store, req.analysisRef, req.revision, rev);
    if (doc.is_null()) {
        return {{"ok", false}, {"code", "analysis_not_found"}, {"message", req.analysisRef}};
    }

    nlohmann::json allFrames = nlohmann::json::array();
    nlohmann::json allFailures = nlohmann::json::array();

    // Direct explicit time/frame query on an item (for VFR display-interval verification!)
    if (!req.explicitTimesMs.empty() || !req.explicitFrames.empty()) {
        std::string avId;
        for (const auto& it : doc.value("items", nlohmann::json::array())) {
            if (req.itemId.empty() || it.value("itemId", "") == req.itemId) {
                avId = it.value("assetVersionId", "");
                break;
            }
        }
        if (avId.empty()) return {{"ok", false}, {"code", "item_not_found"}, {"message", req.itemId}};
        ShotFrameExportRequest freq;
        freq.assetVersionId = avId;
        freq.analysisRef = req.analysisRef;
        freq.analysisRevision = rev;
        freq.shotId = req.itemId.empty() ? "explicit" : req.itemId;
        freq.explicitFrames = req.explicitFrames;
        freq.explicitTimesMs = req.explicitTimesMs;
        freq.format = req.format;
        freq.maxWidth = req.maxWidth;
        return exportShotFrames(store, freq);
    }

    const auto& shots = doc.value("shots", nlohmann::json::array());
    for (const auto& sh : shots) {
        if (sh.value("tombstone", false)) continue;
        const std::string sid = sh.value("shotId", "");
        if (!req.shotIds.empty() && std::find(req.shotIds.begin(), req.shotIds.end(), sid) == req.shotIds.end()) {
            continue;
        }
        ShotFrameExportRequest freq;
        freq.assetVersionId = sh.value("assetVersionId", "");
        freq.analysisRef = req.analysisRef;
        freq.analysisRevision = rev;
        freq.shotId = sid;
        freq.shotInFrame = sh.value("inFrame", int64_t{0});
        freq.shotOutFrame = sh.value("outFrame", int64_t{0});
        freq.roles = req.roles;
        freq.format = req.format;
        freq.maxWidth = req.maxWidth;
        auto res = exportShotFrames(store, freq);
        if (res.value("ok", false)) {
            for (const auto& f : res.value("frames", nlohmann::json::array())) allFrames.push_back(f);
            for (const auto& fail : res.value("failures", nlohmann::json::array())) allFailures.push_back(fail);
        } else {
            allFailures.push_back({{"shotId", sid}, {"code", res.value("code", "export_failed")},
                                   {"message", res.value("message", "")}});
        }
    }

    return {
        {"ok", true},
        {"analysisRef", req.analysisRef},
        {"revision", rev},
        {"exportedCount", static_cast<int64_t>(allFrames.size())},
        {"frames", allFrames},
        {"failures", allFailures}
    };
}

}  // namespace manduo::application
