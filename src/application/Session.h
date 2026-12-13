#pragma once
#include "common/PathUtf8.h"
#include "project/ProjectStore.h"
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace montaduo::application {

// One writer session per absolute project directory. GUI, CLI and MCP must go through this.
class Session {
public:
    explicit Session(project::ProjectStore store) : store_(std::move(store)) {}
    project::ProjectStore& store() { return store_; }
    const project::ProjectStore& store() const { return store_; }
    const Id& projectId() const { return store_.projectId(); }
    const std::filesystem::path& root() const { return store_.root(); }
    void clearRunBinding() {
        boundSequenceId_.reset();
        boundRunId_.reset();
    }
    void bindRun(const std::string& sequenceId, const std::string& runId) {
        boundSequenceId_ = sequenceId;
        boundRunId_ = runId;
    }
    const std::optional<std::string>& boundSequenceId() const { return boundSequenceId_; }
    const std::optional<std::string>& boundRunId() const { return boundRunId_; }

private:
    project::ProjectStore store_;
    std::optional<std::string> boundSequenceId_;
    std::optional<std::string> boundRunId_;
};

class SessionRegistry {
public:
    static SessionRegistry& instance() {
        static SessionRegistry registry;
        return registry;
    }

    std::shared_ptr<Session> openExisting(const std::filesystem::path& directory) {
        const auto key = pathToUtf8(std::filesystem::weakly_canonical(std::filesystem::absolute(directory)));
        std::lock_guard lock(mutex_);
        if (auto it = sessions_.find(key); it != sessions_.end()) {
            if (auto pinned = it->second.lock()) return pinned;
        }
        auto session = std::make_shared<Session>(project::ProjectStore::open(directory));
        sessions_[key] = session;
        return session;
    }

    std::shared_ptr<Session> create(const std::filesystem::path& directory, const std::string& projectId,
                                    const std::string& name, Rational frameRate, int width=1920, int height=1080) {
        const auto key = pathToUtf8(std::filesystem::weakly_canonical(std::filesystem::absolute(directory)));
        std::lock_guard lock(mutex_);
        if (auto it = sessions_.find(key); it != sessions_.end()) {
            if (auto pinned = it->second.lock()) throw std::runtime_error("project already open: " + key);
        }
        auto session = std::make_shared<Session>(project::ProjectStore::create(directory, projectId, name, frameRate,width,height));
        sessions_[key] = session;
        return session;
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::string, std::weak_ptr<Session>> sessions_;
};

}  // namespace montaduo::application
