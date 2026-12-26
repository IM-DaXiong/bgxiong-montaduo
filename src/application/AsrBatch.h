#pragma once
#include <string>

namespace manduo::application {

// Transport-independent identity shared by the Qt and stdio clients.
struct AsrBatch {
    std::string batchId, modelId, modelName, selection, timing;

    bool validFor(const std::string& requested) const {
        return !batchId.empty() && !modelId.empty() && !modelName.empty() &&
            selection == (requested.empty() ? "default" : "explicit") &&
            (timing == "unitTimed" || timing == "segmentTimed");
    }
    bool operator==(const AsrBatch&) const = default;
};

} // namespace manduo::application
