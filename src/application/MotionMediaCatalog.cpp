#include "application/MotionMediaCatalog.h"

#include <unordered_set>

namespace montaduo {

std::vector<MotionMediaItem> MotionMediaCatalog::filterAuthorized(const std::vector<MotionMediaItem>& raw) {
    std::vector<MotionMediaItem> out;
    out.reserve(raw.size());
    std::unordered_set<std::string> seenDigests;
    for (MotionMediaItem item : raw) {
        if (item.readability == "excluded") {
            out.push_back(std::move(item));
            continue;
        }
        if (!item.contentDigest.empty() && seenDigests.count(item.contentDigest) > 0) {
            item.readability = "excluded";
            item.excludeReason = "duplicate_content_digest";
            out.push_back(std::move(item));
            continue;
        }
        if (!item.contentDigest.empty()) {
            seenDigests.insert(item.contentDigest);
        }
        out.push_back(std::move(item));
    }
    return out;
}

nlohmann::json MotionMediaCatalog::toJsonArray(const std::vector<MotionMediaItem>& items) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& it : items) {
        nlohmann::json obj = {
            {"assetId", it.assetId},
            {"sourceKind", it.sourceKind},
            {"mediaKind", it.mediaKind},
            {"readability", it.readability},
            {"displayName", it.displayName},
            {"durationUnits", it.durationUnits},
            {"hasAudio", it.hasAudio},
            {"proxyAvailable", it.proxyAvailable},
        };
        if (!it.externalMediaId.empty()) obj["externalMediaId"] = it.externalMediaId;
        if (!it.contentDigest.empty()) obj["contentDigest"] = it.contentDigest;
        if (it.width > 0) obj["width"] = it.width;
        if (it.height > 0) obj["height"] = it.height;
        if (!it.excludeReason.empty()) obj["excludeReason"] = it.excludeReason;
        arr.push_back(std::move(obj));
    }
    return arr;
}

} // namespace montaduo