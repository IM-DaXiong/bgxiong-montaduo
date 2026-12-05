#pragma once
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace montaduo::application {

/** Translate validated shot picks into existing edit-batch operations. */
class RoughCutPlanner {
public:
    /** Input: ranked rows + optional per-candidate in/out frames. Output: EditBatch JSON ops. */
    static nlohmann::json planInserts(const nlohmann::json& rankedRows,
                                      const std::string& sequenceId,
                                      const std::string& trackId,
                                      int fps = 24);
};

}  // namespace montaduo::application
