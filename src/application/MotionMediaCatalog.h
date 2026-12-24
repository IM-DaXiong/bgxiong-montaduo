#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace montaduo {

struct MotionMediaItem {
    std::string assetId;
    std::string externalMediaId;
    std::string sourceKind;
    std::string mediaKind;
    std::string readability;
    std::string displayName;
    std::string contentDigest;
    std::int64_t durationUnits = 0;
    int width = 0;
    int height = 0;
    bool hasAudio = false;
    bool proxyAvailable = false;
    std::string excludeReason;
};

class MotionMediaCatalog {
public:
    static std::vector<MotionMediaItem> filterAuthorized(const std::vector<MotionMediaItem>& raw);
    static nlohmann::json toJsonArray(const std::vector<MotionMediaItem>& items);
};

} // namespace montaduo