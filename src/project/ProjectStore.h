#pragma once
#include "JsonCodec.h"
#include "Sqlite.h"
#include "domain/CommandApply.h"
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace manduo::project {

enum class MediaKind { Video, Audio, Image };
void validateCanvas(const nlohmann::json& snapshot, bool live);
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
    std::optional<MediaKind> kind;
    bool hasAudio{};
    std::optional<int> sampleRate, channels;
    std::optional<std::string> contextId;
    std::optional<int> playOrder;
    std::optional<std::string> stage;
    std::optional<std::string> draftJson;
    std::optional<std::string> intentSourceJson;
    std::optional<nlohmann::json> intentContextJson;
    std::optional<nlohmann::json> generationRecordJson;
    std::optional<std::string> editorNotes;
    int importIntentRevision{0};
    int editorIntentRevision{0};
    bool hasPrompt{false};
    bool hasDialogue{false};
    std::string promptPreview;
    std::string sceneSummary;
    std::string roleSummary;
    std::string moodSummary;
    std::optional<nlohmann::json> sourceIdentity;
    int frames(const Rational& fps) const {
        if (!kind) return durationTicks>0 && durationTicks<=INT32_MAX ? static_cast<int>(durationTicks) : 0;
        try {
            if (fps.num<=0 || fps.den<=0) return 0;
            if (kind==MediaKind::Image) return static_cast<int>(std::clamp<int64_t>(mulDivRound(3,fps.num,fps.den),1,INT32_MAX));
            const auto a=std::gcd(timeBase.num,fps.den), b=std::gcd(timeBase.den,fps.num);
            const auto num=mulDivRound(timeBase.num/a,fps.num/b,1);
            const auto den=mulDivRound(timeBase.den/b,fps.den/a,1);
            auto f=mulDivChecked(durationTicks,num,den,false);
            if (f < INT32_MAX && durationTicks % (den / std::gcd(num,den))) ++f;
            return f<=0 || f>INT32_MAX ? 0 : static_cast<int>(f);
        } catch (const std::exception&) {return 0;}
    }
    std::string kindName() const {
        return !kind ? "legacy" : *kind == MediaKind::Audio ? "audio" : *kind == MediaKind::Image ? "image" : "video";
    }
};


struct CanvasImportResult {
    int added{}, unchanged{}, availabilityChanges{};
    nlohmann::json issues = nlohmann::json::array();
    int contextSchemaVersion{0};
    std::string metadataDigest;
    std::string contextId;
    std::vector<std::string> acceptedVersionIds;
    void issue(const Id& id, const std::string& type, const std::string& code) {
        issues.push_back({{"assetVersionId",id},{"mediaKind",type},{"code",code}});
    }
};

struct LiveMediaBinding {
    std::string relativePath;
    std::string sha256;
    int64_t byteSize{0};
    std::string originalPath;
    bool available{true};
    bool replaceUnreferenced{false};
};

struct SearchHit {
    Id assetVersionId;
    std::string alias;
    std::vector<std::string> fields;
    std::optional<int> shotIndex;
    int score{};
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

using HistoryStack = std::vector<std::shared_ptr<const UndoState>>;


struct EpisodeContextRecord {
    std::string contextId;
    std::string sourceProjectId;
    std::string canvasKind;
    std::string canvasId;
    std::string episodeId;
    std::string storyId;
    std::optional<std::string> storyName;
    std::optional<std::string> storyDescription;
    std::optional<std::string> episodeTitle;
    std::optional<int> episodeOrder;
    std::optional<std::string> episodeSummary;
    std::optional<std::string> episodeScript;
    std::optional<std::string> scriptSourceDigest;
    nlohmann::json scenes = nlohmann::json::array();
    nlohmann::json characters = nlohmann::json::array();
    nlohmann::json dialogue = nlohmann::json::array();
    nlohmann::json episodeSlots = nlohmann::json::array();
    bool redacted{false};
    int revision{1};
    std::string metadataDigest;
    std::string updatedAt;
};

struct EditorNotesUpdateResult {
    bool ok{false};
    bool conflict{false};
    bool changed{false};
    int revision{0};
    std::string editorNotes;
    std::string errorCode;
    std::string message;
};

std::string canonicalJsonString(const nlohmann::json& value);
std::string computeMetadataDigest(const nlohmann::json& snapshot);
std::string utf8PreviewCodePoints(const std::string& input, size_t maxCodePoints);

// Constructed only by the verified audio bridge. Never deserialize this from a batch.
struct SoundInsertion {
    AssetVersionRecord asset;
    std::string proof;
    std::function<void(sqlite3*)> stage;
    std::function<void()> checkBeforeCommit;
    std::function<void()> discardNewMedia;
};
class ProjectStore {
public:
    static ProjectStore create(const std::filesystem::path& directory, const std::string& projectId,
                               const std::string& name = "Untitled", Rational frameRate = kDefaultProjectRate, int width=1920, int height=1080);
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
    std::filesystem::path databasePath() const { return root_ / "project.manduo"; }
    std::filesystem::path mediaDir() const { return root_ / "media"; }
    std::filesystem::path exportsDir() const { return root_ / "exports"; }

    Sequence loadSequence(const Id& sequenceId) const;
    std::vector<Id> sequenceIds() const;
    int64_t currentRevision() const;
    // Cross-process, nonblocking. Closing the handle releases the gesture.
    DbPtr tryTimelineLease() const;

    // Preview does not write. Commit applies in a short transaction, increments revision once,
    // and records an idempotent receipt keyed by requestId.
    PreviewResult preview(const EditBatch& batch) const;
    PreviewResult preview(const EditBatch& batch, const SoundInsertion* sound,
                          nlohmann::json* detail = nullptr) const;
    CommitResult commit(const EditBatch& batch);
    CommitResult commit(const EditBatch& batch, const SoundInsertion* sound);
    CommitResult undo(const Id& undoToken, const Id& requestId);
    CommitResult redo(const Id& undoToken, const Id& requestId);
    // Asset alias change participates in the same undo/redo stack as timeline edits.
    CommitResult commitAlias(const Id& assetVersionId, const std::string& alias, const Id& requestId);

    void upsertAsset(const AssetVersionRecord& record);
    void upsertAssets(const std::vector<AssetVersionRecord>& records);
    std::vector<std::string> mediaPaths() const;
    std::optional<AssetVersionRecord> getAsset(const Id& assetVersionId) const;
    std::vector<SearchHit> search(const SearchQuery& query) const;
    struct BinItem {
        AssetVersionRecord asset;
        std::string folder;
        bool favorite{};
        int refs{};
        std::string nodeTitle, importedAlias;
    };
    std::vector<BinItem> binPage(SearchQuery query, const nlohmann::json& filters) const;
    CommitResult editBin(const std::vector<Id>& ids, const std::string& action, const std::string& value, const Id& requestId);
    void rebuildIndex();

    std::string upsertEpisodeContext(const EpisodeContextRecord& ctx);
    std::optional<EpisodeContextRecord> getEpisodeContext(const std::string& contextId) const;
    nlohmann::json listEpisodeContexts() const;
    nlohmann::json readEpisodeContextSection(const std::string& contextId, const std::string& section,
                                             const std::string& cursor = {}, int limit = 0) const;
    nlohmann::json getAssetDetail(const Id& assetVersionId, bool includeAnalysis = false) const;
    EditorNotesUpdateResult updateAssetEditorNotes(const Id& assetVersionId, int expectedRevision,
                                                   const std::string& editorNotes,
                                                   const std::string& author = "user");

    // With replaceExisting=false, an existing row is kept atomically and the call returns false.
    bool upsertAnalysis(const AnalysisRecord& record, bool replaceExisting = true);
    std::optional<AnalysisRecord> getAnalysis(const Id& analysisId) const;
    std::vector<AnalysisRecord> listAnalysis(const Id& assetVersionId = {}, const std::string& kind = {}) const;

    nlohmann::json loadReceipt(const Id& requestId) const;
    sqlite3* raw() const { return db_.get(); }

    // Copy the consistent project (WAL checkpoint + sqlite backup + media/) to a new directory.
    // The open project is left untouched; subsequent writes stay on the original path.
    void saveAs(const std::filesystem::path& destination);
    Sequence previewRate(Rational rate) const;
    void saveRateCopy(const std::filesystem::path& destination,Rational rate,int64_t expectedRevision);
    void saveRecovery(const std::filesystem::path& destination);
    void restoreRecovery(const std::filesystem::path& source, const std::filesystem::path& destination);
    int package(const std::filesystem::path& destination);
    int collectMedia();
    int relinkByHash(const std::filesystem::path& searchRoot);
    int importCanvas(const nlohmann::json& snapshot, bool refreshCurrent = false,
                     const std::unordered_map<std::string, LiveMediaBinding>* liveMedia = nullptr, CanvasImportResult* result = nullptr);
    int importCanvas(const nlohmann::json& snapshot, bool refreshCurrent,
                     const std::unordered_map<std::string, LiveMediaBinding>* liveMedia,
                     CanvasImportResult* result, bool boundProjectMedia);
    nlohmann::json importCanvasReport(const nlohmann::json& snapshot, bool refreshCurrent = false,
                                      const std::unordered_map<std::string, LiveMediaBinding>* liveMedia = nullptr);
    nlohmann::json importCanvasReport(const nlohmann::json& snapshot, bool refreshCurrent,
                                      const std::unordered_map<std::string, LiveMediaBinding>* liveMedia,
                                      bool boundProjectMedia);
    int seedIndex(int count, const std::string& prefix = "av-");
    void checkpoint();

    // At most 50 successful undo steps are retained.
    static constexpr int kUndoLimit = 50;

private:
    ProjectStore() = default;
    std::optional<OperationError> validateEdits(const Sequence&,const Sequence&, const SoundInsertion* sound = nullptr) const;
    void persistSequence(sqlite3* db, const Sequence& seq);
    Sequence readSequence(sqlite3* db, const Id& sequenceId) const;
    static void stageUndo(HistoryStack& pending, int64_t revisionBefore, const Sequence& before, const Id& requestId,
                        const nlohmann::json& extras = {});
    std::optional<AssetVersionRecord> getAssetUnlocked(const Id& id) const;
    void upsertAssetUnlocked(sqlite3* db, const AssetVersionRecord& record);
    void indexAssetLocked(sqlite3* db, const AssetVersionRecord& record, bool replace=true);
    mutable std::unique_ptr<std::recursive_mutex> mutex_{std::make_unique<std::recursive_mutex>()};
    std::filesystem::path root_;
    Id projectId_;
    DbPtr db_;
    HistoryStack undo_;
    HistoryStack redo_;
};

}  // namespace manduo::project
