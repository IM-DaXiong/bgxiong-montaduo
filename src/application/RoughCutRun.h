#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

namespace montaduo::application {

struct RoughCutSkillRef {
    std::string skillId;
    std::string version;
    std::string digest;
};

struct RoughCutRunSnapshot {
    std::string runId;
    std::string projectId;
    std::string sequenceId;
    std::string status;
    int64_t revision{0};
    std::optional<std::string> lastStepId;
    int64_t eventCursor{0};
    RoughCutSkillRef skill;
    std::optional<std::string> hostTaskId;
    std::optional<std::string> error;
};

struct RoughCutEvent {
    std::string runId;
    std::string projectId;
    std::string sequenceId;
    int64_t eventSeq{0};
    std::optional<std::string> stepId;
    std::string phase;
    nlohmann::json target = nullptr;
    std::optional<int64_t> revision;
    std::optional<std::string> receiptId;
};

class RoughCutRun {
public:
    explicit RoughCutRun(project::ProjectStore& store);

    nlohmann::json start(const std::string& sequenceId, const RoughCutSkillRef& skill,
                         const std::optional<std::string>& hostTaskId = std::nullopt);
    nlohmann::json status(const std::string& runId, int64_t afterEventSeq = 0) const;
    nlohmann::json observe(const std::string& runId, const nlohmann::json& observation);
    nlohmann::json stop(const std::string& runId);
    nlohmann::json finish(const std::string& runId, bool failed = false, const std::string& error = {});

    void touchSubscription(const std::string& windowId, const std::string& runId);
    void clearSubscription(const std::string& windowId);
    nlohmann::json rememberMusicIntent(const std::string& runId, const std::string& requestKey,
                                       const std::optional<std::string>& hostTaskId);
    nlohmann::json musicLink(const std::string& runId) const;
    std::optional<RoughCutRunSnapshot> load(const std::string& runId) const;
    std::optional<RoughCutRunSnapshot> activeForSequence(const std::string& sequenceId) const;
    bool isWritable(const std::string& runId) const;
    void requireWritable(const std::string& runId) const;

    static bool isTerminal(const std::string& status);
    static nlohmann::json toJson(const RoughCutRunSnapshot& snap);
    static nlohmann::json toJson(const RoughCutEvent& ev);

private:
    project::ProjectStore& store_;
    int64_t appendEvent(sqlite3* db, const RoughCutEvent& ev);
    RoughCutRunSnapshot readRow(sqlite3_stmt* stmt) const;
};

void ensureRoughCutSchema(sqlite3* db);

}  // namespace montaduo::application
