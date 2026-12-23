#include "application/MotionReferences.h"

#include <unordered_set>

namespace montaduo {

MotionReferenceInventory MotionReferences::buildInventory(
    const std::string& sequenceId,
    const std::vector<MotionReferenceRecord>& refs,
    bool canEnumerate,
    std::int64_t nowMs,
    const std::string& unknownReason) {
    MotionReferenceInventory inv;
    inv.sequenceId = sequenceId;
    inv.capturedAtMs = nowMs;
    if (!canEnumerate) {
        inv.state = "unknown";
        inv.reason = unknownReason.empty() ? "montaduo_enumeration_unavailable" : unknownReason;
        return inv;
    }
    inv.state = "enumerated";
    std::unordered_set<std::string> seen;
    for (const auto& r : refs) {
        const std::string key = r.holderKind + "|" + r.holderId + "|" + r.objectId + "|" + r.filePath;
        if (seen.count(key) > 0) continue;
        seen.insert(key);
        inv.references.push_back(r);
    }
    return inv;
}

nlohmann::json MotionReferences::toJson(const MotionReferenceInventory& inv) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& r : inv.references) {
        nlohmann::json obj = {
            {"holderKind", r.holderKind},
            {"holderId", r.holderId},
            {"strength", r.strength},
            {"startFrame", r.startFrame},
            {"endFrame", r.endFrame},
        };
        if (!r.objectId.empty()) obj["objectId"] = r.objectId;
        if (!r.filePath.empty()) obj["filePath"] = r.filePath;
        if (!r.bundleId.empty()) obj["bundleId"] = r.bundleId;
        if (!r.deliveryId.empty()) obj["deliveryId"] = r.deliveryId;
        arr.push_back(std::move(obj));
    }
    return nlohmann::json{
        {"schemaVersion", 1},
        {"endpointKind", "montaduo"},
        {"sequenceId", inv.sequenceId},
        {"state", inv.state},
        {"reason", inv.reason.empty() ? nlohmann::json(nullptr) : nlohmann::json(inv.reason)},
        {"capturedAtMs", inv.capturedAtMs},
        {"references", std::move(arr)},
    };
}

} // namespace montaduo
