#include "RulePackUpdate.h"
#include <fstream>

namespace montaduo::application {

nlohmann::json RulePackUpdate::readActive(const std::filesystem::path& activeFile) {
    if (!std::filesystem::exists(activeFile)) {
        return {{"ok", true}, {"active", nullptr}};
    }
    std::ifstream in(activeFile);
    nlohmann::json j; in >> j;
    return {{"ok", true}, {"active", j}};
}

nlohmann::json RulePackUpdate::planSwitch(const nlohmann::json& active,
                                          const nlohmann::json& incoming,
                                          bool compileOk) {
    if (!compileOk) {
        return {{"ok", false}, {"error", {{"code", "sql_compile_failed"}}}, {"kept", active}};
    }
    const auto dig = incoming.value("digest", "");
    const auto ver = incoming.value("version", "");
    if (dig.empty() || ver.empty()) {
        return {{"ok", false}, {"error", {{"code", "bad_pack"}}}};
    }
    nlohmann::json next = incoming;
    if (active.is_object()) next["previous"] = active;
    return {{"ok", true}, {"active", next}, {"switched", true}};
}

}  // namespace montaduo::application
