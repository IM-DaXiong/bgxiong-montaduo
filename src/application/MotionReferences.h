#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace montaduo {

struct MotionReferenceRecord {
    std::string holderKind = "montaduo_sequence";
    std::string holderId;
    std::string objectId;
    std::string filePath;
    std::string bundleId;
    std::string deliveryId;
    std::int64_t startFrame = 0;
    std::int64_t endFrame = 0;
    std::string strength = "hard";
};

struct MotionReferenceInventory {
    std::string sequenceId;
    std::string state = "enumerated"; // "enumerated" | "unknown"
    std::string reason;
    std::int64_t capturedAtMs = 0;
    std::vector<MotionReferenceRecord> references;
};

class MotionReferences {
public:
    static MotionReferenceInventory buildInventory(
        const std::string& sequenceId,
        const std::vector<MotionReferenceRecord>& refs,
        bool canEnumerate,
        std::int64_t nowMs,
        const std::string& unknownReason = "");

    static nlohmann::json toJson(const MotionReferenceInventory& inv);
};

} // namespace montaduo
