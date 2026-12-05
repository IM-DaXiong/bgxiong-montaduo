#pragma once
#include "JsonCodec.h"
#include "Sqlite.h"
#include "domain/CommandApply.h"
#include <filesystem>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace montaduo::project {

struct AssetVersionRecord {
    Id assetVersionId;
    std::optional<Id> sourceNodeId;
    std::string alias;
    bool isCurrent{false};
    std::optional<Id> mediaObjectId;
    std::optional<std::string> originalPath;
    std::optional<std::string> relativePath;
    std::optional<std::string> sha256;
    std::optional<int64_t> byteSize;
    std::optional<std::string> keywords;
    std::optional<std::string> mood;
    std::optional<std::string> characters;
    std::optional<std::string> intent;
    std::optional<std::string> prompt;
    std::optional<int> width;
    std::optional<int> height;
    Rational timeBase{1, 24};
    int64_t durationTicks{0};
    std::optional<int> shotIndex;
    std::optional<std::string> episodeId;
    std::optional<std::string> canvasId;
    std::string canvasKind;
};


struct LiveMediaBinding {
    std::string relativePath;
    std::string sha256;
    int64_t byteSize{0};
    std::string originalPath;
    bool available{true};
};

struct SearchHit {
    Id assetVersionId;
    std::string alias;
    std::vector<std::string> fields;
    std::optional<int> shotIndex;
};

struct SearchQuery {
    std::string text;
    std::string scope{"all"};  // current, history, all
    std::optional<std::string> episode;
    int limit{50};
    int offset{0};
};

struct AnalysisRecord {
    Id analysisId;
    Id assetVersionId;
    std::string kind;
    std::string algorithmVersion;
    double confidence{0};
    int64_t startPts{0};
    int64_t endPts{0};
    Rational timeBase{1, 24};
    std::string payload;
};

struct UndoState {
    int64_t revision{0};
    std::string snapshotJson;
    std::string requestId;
};

class ProjectStore {
public:
    static ProjectStore create(const std::filesystem::path& directory, const std::string& projectId,
                               const std::string& name = "Untitled", Rational frameRate = {24, 1});
    static ProjectStore open(const std::filesystem::path& directory);
    static std::string readCanvasProjectName(const std::filesystem::path& directory);

    const std::filesystem::path& root() const { return root_; }
    const Id& projectId() const { return projectId_; }
    std::string projectName() const;
    int frameRateNum() const;
    int frameRateDen() const;
    int pictureWidth() const;
    int pictureHeight() const;
    int audioChannels() const;
    std::filesystem::path databasePath() const { return root_ / "project.montaduo"; }
    std::filesystem::path mediaDir() const { return root_ / "media"; }
    std::filesystem::path exportsDir() const { return root_ / "exports"; }

    Sequence loadSequence(const Id& sequenceId) const;
    std::vector<Id> sequenceIds() const;
    int64_t currentRevision() const;

    // Preview does not write. Commit applies in a short transaction, increments revision once,
    // and records an idempotent receipt keyed by requestId.
    PreviewResult preview(const EditBatch& batch) const;
    CommitResult commit(const EditBatch& batch);
    CommitResult undo(const Id& undoToken, const Id& requestId);
    CommitResult redo(const Id& undoToken, const Id& requestId);
    // Asset alias change participates in the same undo/redo stack as timeline edits.
    CommitResult commitAlias(const Id& assetVersionId, const std::string& alias, const Id& requestId);

    void upsertAsset(const AssetVersionRecord& record);
    std::optional<AssetVersionRecord> getAsset(const Id& assetVersionId) const;
    std::vector<SearchHit> search(const SearchQuery& query) const;
    void rebuildIndex();

    void upsertAnalysis(const AnalysisRecord& record);
    std::optional<AnalysisRecord> getAnalysis(const Id& analysisId) const;
    std::vector<AnalysisRecord> listAnalysis(const Id& assetVersionId = {}, const std::string& kind = {}) const;

    nlohmann::json loadReceipt(const Id& requestId) const;
    sqlite3* raw() const { return db_.get(); }

    // Copy the consistent project (WAL checkpoint + sqlite backup + media/) to a new directory.
    // The open project is left untouched; subsequent writes stay on the original path.
    void saveAs(const std::filesystem::path& destination);
    int collectMedia();
    int relinkByHash(const std::filesystem::path& searchRoot);
    int importCanvas(const nlohmann::json& snapshot, bool refreshCurrent = false,
                     const std::unordered_map<std::string, LiveMediaBinding>* liveMedia = nullptr);
    nlohmann::json importCanvasReport(const nlohmann::json& snapshot, bool refreshCurrent = false,
                                      const std::unordered_map<std::string, LiveMediaBinding>* liveMedia = nullptr);
    int seedIndex(int count, const std::string& prefix = "av-");
    void checkpoint();

    // At most 50 successful undo steps are retained.
    static constexpr int kUndoLimit = 50;

private:
    ProjectStore() = default;
    void persistSequence(sqlite3* db, const Sequence& seq);
    Sequence readSequence(sqlite3* db, const Id& sequenceId) const;
    void saveUndoLocked(sqlite3* db, int64_t revisionBefore, const Sequence& before, const Id& requestId,
                        const nlohmann::json& extras = {});
    void upsertAssetUnlocked(sqlite3* db, const AssetVersionRecord& record);
    void indexAssetLocked(sqlite3* db, const AssetVersionRecord& record);
    mutable std::unique_ptr<std::recursive_mutex> mutex_{std::make_unique<std::recursive_mutex>()};
    std::filesystem::path root_;
    Id projectId_;
    DbPtr db_;
    std::vector<UndoState> undo_;
    std::vector<UndoState> redo_;
};

}  // namespace montaduo::project
