#pragma once
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>

namespace montaduo::application {

class RulePackUpdate {
public:
    /** active.json: {skillId, version, digest, previous?} */
    static nlohmann::json readActive(const std::filesystem::path& activeFile);
    static nlohmann::json planSwitch(const nlohmann::json& active,
                                     const nlohmann::json& incoming,
                                     bool compileOk);
};

}  // namespace montaduo::application
