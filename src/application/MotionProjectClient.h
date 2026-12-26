#pragma once

#include <cstdint>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace manduo {

namespace project { class ProjectStore; }

struct MotionProjectSummary {
    std::string motionProjectId;
    std::string sourceId;
    std::string sequenceId;
    std::int64_t draftRevision = 0;
    std::int64_t protectedObjectCount = 0;
    bool hostConnected = false;
};

struct QueuedMotionReceipt {
    std::string receiptId;
    std::string action;
    nlohmann::json payload;
    std::int64_t queuedAtMs = 0;
};

class MotionProjectClient {
public:
    // Available on Qt builds that can import motion media.
    static nlohmann::json request(project::ProjectStore& store, const nlohmann::json& args);
    static bool readOnlyAction(const std::string& action);
    static bool isAllowedOfflineAction(const std::string& action);
    static bool isAllowedHostAction(const std::string& action);
    bool enqueueOfflineReceipt(const QueuedMotionReceipt& receipt);
    const std::vector<QueuedMotionReceipt>& pendingReceipts() const { return queue_; }
    nlohmann::json drainReceiptsJson();

private:
    std::vector<QueuedMotionReceipt> queue_;
};

} // namespace manduo
