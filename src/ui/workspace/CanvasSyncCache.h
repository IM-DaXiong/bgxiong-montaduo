#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <cstdint>
#include <optional>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace manduo::canvas_sync {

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
    QString stamp;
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
    int sourceHashes{0};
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

QString normalizeMediaPath(const QString& path);
QString sha256HexFile(const QString& path);
QString sha256HexBytes(const QByteArray& bytes);
SourceIdentity sampleSourceIdentity(const QString& mediaPath, bool computeSha = true);
SnapshotSignature buildSnapshotSignature(const QJsonObject& snapshot, bool computeSourceSha = true);
RetainResult retainLiveMediaContentAddressed(const QJsonObject& snapshot, const QString& projectRoot,
                                            const SnapshotSignature& signature);
QJsonObject readManifest(const QString& projectId);
bool mediaMatches(const QJsonObject& manifest, const SnapshotSignature& signature, int& hashes);
void publishManifest(const SnapshotSignature& signature, const LiveMediaMap& map);

} // namespace manduo::canvas_sync
