#pragma once
#include "domain/Rational.h"
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace montaduo::application {

/** Translate validated shot picks and decisions.schema.json into real EditBatch operations. */
class RoughCutPlanner {
public:
    /** Legacy v1 trailer helper (preserved for backward compatibility). */
    static nlohmann::json planInserts(const nlohmann::json& rankedRows,
                                      const std::string& sequenceId,
                                      const std::string& trackId,
                                      int fps = 24);

    /** T12 / H06: Translate contracts/roughcut/v1/decisions.schema.json into real nested-SourceTime
        EditBatch operations using exact rational frame conversion with NO 30s cutoff. */
    static nlohmann::json planDecisions(const nlohmann::json& decisionsDoc,
                                        const std::string& projectId,
                                        const std::string& sequenceId,
                                        int64_t expectedRevision,
                                        const std::string& requestId,
                                        const std::string& trackId = "V1",
                                        Rational sequenceFps = {24, 1},
                                        const std::vector<std::pair<int64_t, int64_t>>& forbiddenRanges = {},
                                        bool strict = false);
};

}  // namespace montaduo::application
