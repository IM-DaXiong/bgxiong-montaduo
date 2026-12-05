#pragma once
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>

namespace montaduo::application {

class ProgramUpdate {
public:
    static nlohmann::json parseLatest(const nlohmann::json& latest, const std::string& currentVersion,
                                      const std::string& platform = "windows-x64");
    static nlohmann::json queryStatus(const nlohmann::json& args);
    static bool verifySha256File(const std::filesystem::path& file, const std::string& expectedHex);
};

}  // namespace montaduo::application
