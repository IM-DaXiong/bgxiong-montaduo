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

namespace {

int compareVersion(const std::string& left, const std::string& right) {
    auto next = [](const std::string& text, size_t& index) {
        if (index >= text.size()) return 0;
        int value = 0;
        while (index < text.size() && text[index] != '.') {
            if (text[index] >= '0' && text[index] <= '9') value = value * 10 + (text[index] - '0');
            ++index;
        }
        if (index < text.size() && text[index] == '.') ++index;
        return value;
    };
    size_t i = 0;
    size_t j = 0;
    for (int part = 0; part < 4; ++part) {
        const int a = next(left, i);
        const int b = next(right, j);
        if (a < b) return -1;
        if (a > b) return 1;
    }
    return 0;
}

nlohmann::json readJsonFile(const std::filesystem::path& path, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "unreadable";
        return nullptr;
    }
    nlohmann::json parsed = nlohmann::json::parse(in, nullptr, false);
    if (parsed.is_discarded()) {
        error = "unreadable";
        return nullptr;
    }
    return parsed;
}

}  // namespace

nlohmann::json ProgramUpdate::queryStatus(const nlohmann::json& args) {
    const auto current = args.value("currentVersion", "0.0.0");
    const auto batch = args.value("batch", "");
    const auto platform = args.value("platform", "windows-x64");
    nlohmann::json program = {{"query", "channel_unconfigured"}, {"updatable", false}, {"versions", nlohmann::json::array()}};
    if (args.contains("programManifest") && args["programManifest"].is_string() && !args["programManifest"].get<std::string>().empty()) {
        const auto path = std::filesystem::path(args["programManifest"].get<std::string>());
        if (!std::filesystem::exists(path)) {
            program = {{"query", "missing"}, {"updatable", false}, {"error", {{"code", "manifest_missing"}}}, {"versions", nlohmann::json::array()}};
        } else {
            std::string error;
            const auto latest = readJsonFile(path, error);
            if (!error.empty()) {
                program = {{"query", "error"}, {"updatable", false}, {"error", {{"code", "bad_manifest"}}}, {"versions", nlohmann::json::array()}};
            } else {
                auto parsed = parseLatest(latest, current, platform);
                bool updatable = false;
                std::string reason = "not_newer";
                if (parsed.value("ok", false) && parsed.value("upToDate", false) == false && parsed.contains("version")) {
                    const auto newer = compareVersion(parsed.value("version", ""), current) > 0;
                    const auto verified = !parsed.value("sha256", "").empty();
                    const auto platformOk = parsed.value("error", nlohmann::json::object()).value("code", "") != "platform_mismatch";
                    updatable = newer && verified && platformOk && parsed.value("ok", false);
                    if (!newer) reason = "older_or_same";
                    else if (!verified) reason = "unverified";
                    else reason = "update_available";
                } else if (parsed.value("upToDate", false)) {
                    reason = "same_version";
                } else if (parsed.contains("error")) {
                    reason = parsed["error"].value("code", "error");
                }
                if (parsed.contains("error") && parsed["error"].value("code", "") == "platform_mismatch") {
                    program = {{"query", "error"}, {"updatable", false}, {"reason", "platform_mismatch"}, {"error", parsed["error"]},
                               {"versions", nlohmann::json::array()}};
                } else {
                    nlohmann::json versions = nlohmann::json::array();
                    if (parsed.contains("version")) versions.push_back({{"version", parsed["version"]}, {"verified", !parsed.value("sha256", "").empty()}});
                    program = {{"query", "ok"}, {"updatable", updatable}, {"reason", reason}, {"detail", parsed}, {"versions", versions}};
                }
            }
        }
    }
    nlohmann::json rules = {{"query", "channel_unconfigured"}, {"active", nullptr}, {"activeState", "unconfigured"}, {"versions", nlohmann::json::array()}};
    if (args.contains("ruleActive") && args["ruleActive"].is_string() && !args["ruleActive"].get<std::string>().empty()) {
        const auto path = std::filesystem::path(args["ruleActive"].get<std::string>());
        if (!std::filesystem::exists(path)) {
            rules = {{"query", "ok"}, {"active", nullptr}, {"activeState", "empty"}, {"versions", nlohmann::json::array()}};
        } else {
            std::string error;
            const auto active = readJsonFile(path, error);
            if (!error.empty()) {
                rules = {{"query", "error"}, {"active", nullptr}, {"activeState", "unreadable"},
                         {"error", {{"code", "active_unreadable"}}}, {"versions", nlohmann::json::array()}};
            } else {
                nlohmann::json versions = nlohmann::json::array();
                if (active.is_object() && active.contains("version")) {
                    versions.push_back({{"version", active["version"]}, {"digest", active.value("digest", "")}});
                }
                rules = {{"query", "ok"}, {"active", active}, {"activeState", active.is_null() ? "empty" : "present"}, {"versions", versions}};
            }
        }
    }
    return {{"ok", true},
            {"currentVersion", current},
            {"batch", batch},
            {"writes", false},
            {"program", program},
            {"rules", rules}};
}

}  // namespace montaduo::application
