#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <cstdint>
#include <optional>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace montaduo::canvas_sync {

// Scoped to a single worker so concurrent projects never share counters.
struct ProgressScope {
    using Sink = std::function<void(const QString&)>;
    explicit ProgressScope(Sink sink);
    ~ProgressScope();
    ProgressScope(const ProgressScope&) = delete;
    ProgressScope& operator=(const ProgressScope&) = delete;
private:
    Sink previous;
};

struct SourceIdentity {
    bool readable{false};
    bool missing{true};
    qint64 byteSize{0};
    qint64 mtimeUtcMs{0};
    QString sha256;
    QString sentinel;
};

struct LiveMediaMapEntry {
    QString relativePath;
    QString sha256;
    qint64 byteSize{0};
    QString originalPath;
    bool available{true};
};

using LiveMediaMap = std::unordered_map<std::string, LiveMediaMapEntry>;

struct SnapshotSignature {
    QString mediaFingerprint;
    QString graphFingerprint;
    QString contentFingerprint;
    QString projectId;
    QString canvasKind;
    QString canvasId;
    QString episodeId;
    std::unordered_map<std::string, SourceIdentity> byVersion;
};

struct CacheGenerationMeta {
    int formatVersion{1};
    QString projectId;
    QString contentFingerprint;
    QString baseKind;
    QString baseGeneration;
    QString databaseSha256;
    QJsonArray media;
};

struct CacheLookup {
    bool ok{false};
    QString reason;
    QString generationId;
    QString generationPath;
    CacheGenerationMeta meta;
};

struct RetainStats {
    qint64 copiedBytes{0};
    int copiedFiles{0};
    int reusedFiles{0};
    int missing{0};
};

struct RetainResult {
    QJsonObject snapshot;
    LiveMediaMap map;
    RetainStats stats;
    QString error;
};

struct PublishResult {
    bool ok{false};
    QString generationId;
    QString error;
    bool skippedBusy{false};
};

struct SyncCounters {
    int requestCount{0};
    int importCalls{0};
    int upsertRows{0};
    int mediaCopyFiles{0};
    qint64 mediaCopyBytes{0};
    int rebuildCalls{0};
    int hotHits{0};
    int coldHits{0};
    int fullSyncs{0};
    int cachePublishes{0};
    int cachePublishSkipped{0};
};

QString cacheRootPath();
QString projectCachePath(const QString& projectId);
QString normalizeMediaPath(const QString& path);
SourceIdentity sampleSourceIdentity(const QString& mediaPath, bool computeSha = true);
SnapshotSignature buildSnapshotSignature(const QJsonObject& snapshot, bool computeSourceSha = true);
bool signatureUsesRawHostPaths(const SnapshotSignature& sig, const QString& scratchRoot);
RetainResult retainLiveMediaContentAddressed(const QJsonObject& snapshot, const QString& projectRoot);
CacheLookup readValidatedCache(const QString& projectId, const QString& expectedFingerprint,
                               const QString& expectedBaseKind, const QString& expectedBaseGeneration);
QString restoreGenerationToScratch(const CacheLookup& lookup, const QString& scratchTarget);
PublishResult publishCacheGeneration(const QString& projectId,
                                     const QString& contentFingerprint,
                                     const QString& baseKind,
                                     const QString& baseGeneration,
                                     const QString& sourceProjectRoot,
                                     const QJsonArray& mediaManifest);
QJsonObject metaToJson(const CacheGenerationMeta& meta);
std::optional<CacheGenerationMeta> metaFromJson(const QJsonObject& obj);
QString sha256HexFile(const QString& path);
QString sha256HexBytes(const QByteArray& bytes);
QJsonArray mediaManifestFromMap(const LiveMediaMap& map);

} // namespace montaduo::canvas_sync
