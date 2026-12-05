#pragma once
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>
#include <vector>

namespace montaduo::application {

struct RoughCutCandidate {
    std::string candidateId;
    std::string assetVersionId;
    std::string sourceNodeId;
    double durationSec{0};
    bool isCurrent{true};
    bool available{true};
    std::string description;
    std::string tagsJson{"[]"};
};

struct RoughCutRanked {
    std::string candidateId;
    std::string assetVersionId;
    std::string sourceNodeId;
    double durationSec{0};
    int64_t rank{0};
};

class RoughCutRules {
public:
    explicit RoughCutRules(nlohmann::json defaults = {});
    static RoughCutRules loadFromSkillDir(const std::filesystem::path& skillDir);

    const nlohmann::json& defaults() const { return defaults_; }
    std::string sqlText() const { return sqlText_; }

    nlohmann::json rankCandidates(const std::vector<RoughCutCandidate>& candidates) const;

private:
    nlohmann::json defaults_;
    std::string sqlText_;
};

}  // namespace montaduo::application
