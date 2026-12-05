#include "ProgramUpdate.h"
#include "project/Sha256.h"
#include <fstream>

namespace montaduo::application {

nlohmann::json ProgramUpdate::parseLatest(const nlohmann::json& latest, const std::string& currentVersion,
                                          const std::string& platform) {
    if (!latest.is_object()) return {{"ok", false}, {"error", {{"code", "bad_latest"}}}};
    const auto version = latest.value("version", "");
    if (version.empty()) return {{"ok", false}, {"error", {{"code", "missing_version"}}}};
    if (version == currentVersion) return {{"ok", true}, {"upToDate", true}, {"version", version}};
    nlohmann::json asset = nullptr;
    if (latest.contains("assets") && latest["assets"].is_array()) {
        for (const auto& a : latest["assets"]) {
            if (a.value("platform", "") == platform) { asset = a; break; }
        }
    }
    if (asset.is_null()) return {{"ok", false}, {"error", {{"code", "platform_mismatch"}, {"platform", platform}}}};
    return {{"ok", true}, {"upToDate", false}, {"version", version}, {"currentVersion", currentVersion},
            {"url", asset.value("url", "")}, {"sha256", asset.value("sha256", "")},
            {"signature", asset.value("signature", "")}};
}

bool ProgramUpdate::verifySha256File(const std::filesystem::path& file, const std::string& expectedHex) {
    if (expectedHex.empty() || !std::filesystem::exists(file)) return false;
    const auto actual = montaduo::project::sha256File(file);
    std::string exp = expectedHex;
    if (exp.rfind("sha256:", 0) == 0) exp = exp.substr(7);
    return actual == exp;
}

}  // namespace montaduo::application
