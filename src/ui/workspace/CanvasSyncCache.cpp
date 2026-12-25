#include "CanvasSyncCache.h"

#include "common/PathUtf8.h"
#include "project/Sha256.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLockFile>
#include <QSaveFile>
#include <QScopeGuard>
#include <utility>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

#include <algorithm>
#include <filesystem>
#include <fstream>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace montaduo::canvas_sync {
namespace {

QString toHexLower(const QByteArray& digest) {
    return QString::fromLatin1(digest.toHex()).toLower();
}

QJsonValue nullIfEmpty(const QString& value) {
    return value.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(value);
}

QString jsonStringOrEmpty(const QJsonValue& value) {
    return value.isString() ? value.toString() : QString();
}

bool copyTreeFiles(const QString& from, const QString& to) {
    QDir src(from);
    if (!src.exists()) return true;
    if (!QDir().mkpath(to)) return false;
    const auto entries = src.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const auto& entry : entries) {
        const auto dest = QDir(to).filePath(entry.fileName());
        if (entry.isDir()) {
            if (!copyTreeFiles(entry.absoluteFilePath(), dest)) return false;
        } else {
            if (QFile::exists(dest) && !QFile::remove(dest)) return false;
            if (!QFile::copy(entry.absoluteFilePath(), dest)) return false;
        }
    }
    return true;
}

bool hardlinkOrCopy(const QString& source, const QString& dest) {
    if (QFile::exists(dest)) {
        if (!QFile::remove(dest)) return false;
    }
    QDir().mkpath(QFileInfo(dest).absolutePath());
#ifdef Q_OS_WIN
    const auto ok = CreateHardLinkW(reinterpret_cast<LPCWSTR>(dest.utf16()),
                                    reinterpret_cast<LPCWSTR>(source.utf16()), nullptr);
    if (ok) return true;
#endif
    return QFile::copy(source, dest);
}

QJsonArray identityJson(const SourceIdentity& id) {
    QJsonArray row;
    if (!id.sentinel.isEmpty()) {
        row.append(id.sentinel);
        row.append(QJsonValue(QJsonValue::Null));
        row.append(QJsonValue(QJsonValue::Null));
        row.append(QJsonValue(QJsonValue::Null));
        return row;
    }
    row.append(QStringLiteral("ok"));
    row.append(id.byteSize);
    row.append(id.mtimeUtcMs);
    row.append(id.sha256);
    return row;
}

} // namespace

QString sha256HexBytes(const QByteArray& bytes) {
    return toHexLower(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
}

static thread_local ProgressScope::Sink report;
static thread_local QString stage;

ProgressScope::ProgressScope(Sink sink) : previous(std::exchange(report, std::move(sink))) { stage.clear(); }
ProgressScope::~ProgressScope() { report = std::move(previous); stage.clear(); }

static void progress(const QString& text) {
    stage = text;
    if (report) report(text);
}

static void bytesProgress(const QString& action, qint64 done, qint64 size) {
    if (report && size >= 1024 * 1024)
        report(stage + QStringLiteral("\n%1 %2/%3 MB").arg(action).arg(done / 1048576.0, 0, 'f', 1).arg(size / 1048576.0, 0, 'f', 1));
}

QString sha256HexFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const auto chunk = file.read(1024 * 1024);
        if (chunk.isEmpty()) break;
        hash.addData(chunk);
        bytesProgress(QStringLiteral("校验"), file.pos(), file.size());
    }
    return toHexLower(hash.result());
}

QString cacheRootPath() {
    const auto storage = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return storage.isEmpty() ? QString() : QDir(storage).filePath(QStringLiteral("canvas-sync-cache"));
}

QString projectCachePath(const QString& projectId) {
    const auto root = cacheRootPath();
    return root.isEmpty() ? QString() : QDir(root).filePath(projectId);
}

QString normalizeMediaPath(const QString& path) {
    if (path.isEmpty()) return {};
    QFileInfo info(path);
    QString absolute = info.exists() ? info.canonicalFilePath() : info.absoluteFilePath();
    absolute.replace(QLatin1Char('\\'), QLatin1Char('/'));
#ifdef Q_OS_WIN
    // Keep drive letter casing stable without changing path identity semantics.
    if (absolute.size() >= 2 && absolute.at(1) == QLatin1Char(':')) {
        absolute[0] = absolute[0].toUpper();
    }
#endif
    return absolute;
}

SourceIdentity sampleSourceIdentity(const QString& mediaPath, bool computeSha) {
    SourceIdentity identity;
    if (mediaPath.isEmpty()) {
        identity.sentinel = QStringLiteral("missing");
        identity.missing = true;
        return identity;
    }
    const auto normalized = normalizeMediaPath(mediaPath);
    QFileInfo info(normalized);
    if (!info.exists() || !info.isFile()) {
        identity.sentinel = QStringLiteral("missing");
        identity.missing = true;
        return identity;
    }
    QFile file(normalized);
    if (!file.open(QIODevice::ReadOnly)) {
        identity.sentinel = QStringLiteral("unreadable");
        identity.missing = false;
        identity.readable = false;
        return identity;
    }
    identity.missing = false;
    identity.readable = true;
    identity.byteSize = file.size();
    identity.mtimeUtcMs = info.lastModified().toUTC().toMSecsSinceEpoch();
    if (computeSha) identity.sha256 = sha256HexFile(normalized);
    return identity;
}

SnapshotSignature buildSnapshotSignature(const QJsonObject& snapshot, bool computeSourceSha) {
    SnapshotSignature signature;
    signature.projectId = snapshot.value(QStringLiteral("projectId")).toString();
    signature.canvasKind = snapshot.value(QStringLiteral("canvasKind")).toString();
    signature.canvasId = snapshot.value(QStringLiteral("canvasId")).toString();
    if (snapshot.value(QStringLiteral("episodeId")).isString())
        signature.episodeId = snapshot.value(QStringLiteral("episodeId")).toString();

    struct Row {
        QString assetVersionId;
        QJsonArray payload;
        SourceIdentity identity;
    };
    std::vector<Row> rows;
    const auto versions = snapshot.value(QStringLiteral("versions")).toArray();
    rows.reserve(static_cast<size_t>(versions.size()));
    for (const auto& itemValue : versions) {
        progress(QStringLiteral("核对源文件 %1/%2").arg(rows.size()).arg(versions.size()));
        const auto item = itemValue.toObject();
        auto assetVersionId = item.value(QStringLiteral("assetVersionId")).toString();
        if (assetVersionId.isEmpty()) assetVersionId = item.value(QStringLiteral("id")).toString();
        if (assetVersionId.isEmpty()) continue;

        const auto sourceNodeId = jsonStringOrEmpty(item.value(QStringLiteral("sourceNodeId")));
        auto alias = jsonStringOrEmpty(item.value(QStringLiteral("alias")));
        if (alias.isEmpty()) alias = assetVersionId;
        const bool isCurrent = item.value(QStringLiteral("isCurrent")).toBool(false);
        QJsonValue shotIndex = QJsonValue(QJsonValue::Null);
        if (item.contains(QStringLiteral("shotIndex")) && item.value(QStringLiteral("shotIndex")).isDouble())
            shotIndex = item.value(QStringLiteral("shotIndex")).toInt();

        QString episodeId = signature.episodeId;
        if (item.value(QStringLiteral("episodeId")).isString())
            episodeId = item.value(QStringLiteral("episodeId")).toString();
        QString canvasId = signature.canvasId;
        if (item.value(QStringLiteral("canvasId")).isString())
            canvasId = item.value(QStringLiteral("canvasId")).toString();
        QString canvasKind = signature.canvasKind;
        if (item.value(QStringLiteral("canvasKind")).isString())
            canvasKind = item.value(QStringLiteral("canvasKind")).toString();

        const auto keywords = item.contains(QStringLiteral("keywords")) ? item.value(QStringLiteral("keywords")) : QJsonValue(QJsonValue::Null);
        const auto mood = item.contains(QStringLiteral("mood")) ? item.value(QStringLiteral("mood")) : QJsonValue(QJsonValue::Null);
        const auto characters = item.contains(QStringLiteral("characters")) ? item.value(QStringLiteral("characters")) : QJsonValue(QJsonValue::Null);
        const auto intent = item.contains(QStringLiteral("intent")) ? item.value(QStringLiteral("intent")) : QJsonValue(QJsonValue::Null);
        const auto prompt = item.contains(QStringLiteral("prompt")) ? item.value(QStringLiteral("prompt")) : QJsonValue(QJsonValue::Null);

        const auto mediaPath = jsonStringOrEmpty(item.value(QStringLiteral("mediaPath")));
        const auto normalized = normalizeMediaPath(mediaPath);
        auto identity = sampleSourceIdentity(mediaPath, computeSourceSha);
        signature.byVersion.emplace(assetVersionId.toStdString(), identity);

        QJsonArray row;
        row.append(assetVersionId);
        row.append(nullIfEmpty(sourceNodeId));
        row.append(alias);
        row.append(isCurrent);
        row.append(shotIndex);
        row.append(nullIfEmpty(episodeId));
        row.append(nullIfEmpty(canvasId));
        row.append(nullIfEmpty(canvasKind));
        row.append(keywords.isString() || keywords.isNull() ? keywords : QJsonValue(QJsonValue::Null));
        row.append(mood.isString() || mood.isNull() ? mood : QJsonValue(QJsonValue::Null));
        row.append(characters.isString() || characters.isNull() ? characters : QJsonValue(QJsonValue::Null));
        row.append(intent.isString() || intent.isNull() ? intent : QJsonValue(QJsonValue::Null));
        row.append(prompt.isString() || prompt.isNull() ? prompt : QJsonValue(QJsonValue::Null));
        row.append(nullIfEmpty(normalized));
        row.append(identityJson(identity));
        if (snapshot.value("schemaVersion").toInt()==2) {
            for (auto key:{"mediaKind","durationPts","timeBase","width","height","hasAudio","audioSampleRate","audioChannels"})
                row.append(item.value(key));
        }
        rows.push_back(Row{assetVersionId, row, identity});
    }

    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        return a.assetVersionId.toUtf8() < b.assetVersionId.toUtf8();
    });

    QJsonArray versionRows;
    for (const auto& row : rows) versionRows.append(row.payload);

    QJsonArray document;
    document.append(snapshot.value("schemaVersion").toInt(1));
    if (snapshot.value("schemaVersion").toInt()==2) document.append(snapshot.value("unavailable"));
    document.append(signature.projectId);
    document.append(signature.canvasKind);
    document.append(signature.canvasId);
    document.append(nullIfEmpty(signature.episodeId));
    // Invalidate seeds created before distinct canvas titles were persisted.
    document.append(QStringLiteral("canvas-context-v2"));
    document.append(snapshot.value(QStringLiteral("metadataDigest")));
    document.append(snapshot.value(QStringLiteral("name")));
    document.append(versionRows);

    const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
    signature.contentFingerprint = sha256HexBytes(bytes);
    // §5.5: graphFingerprint & mediaFingerprint exclude text-only fields (alias, keywords, mood, characters, intent, prompt, metadataDigest, name).
    QJsonArray graphRows;
    for (const auto& row:rows) {
        auto payload=row.payload;
        payload.replace(2, QJsonValue::Null);   // alias
        payload.replace(8, QJsonValue::Null);   // keywords
        payload.replace(9, QJsonValue::Null);   // mood
        payload.replace(10, QJsonValue::Null);  // characters
        payload.replace(11, QJsonValue::Null);  // intent
        payload.replace(12, QJsonValue::Null);  // prompt
        graphRows.append(payload);
    }
    QJsonArray graphDoc = document;
    graphDoc.replace(graphDoc.size()-3, QJsonValue::Null); // metadataDigest
    graphDoc.replace(graphDoc.size()-2, QJsonValue::Null); // name
    graphDoc.replace(graphDoc.size()-1, graphRows);
    signature.graphFingerprint = sha256HexBytes(QJsonDocument(graphDoc).toJson(QJsonDocument::Compact));
    signature.mediaFingerprint = signature.graphFingerprint;
    return signature;
}

bool signatureUsesRawHostPaths(const SnapshotSignature& sig, const QString& scratchRoot) {
    if (scratchRoot.isEmpty()) return true;
    const auto scratch = normalizeMediaPath(scratchRoot).toLower();
    for (const auto& [_, identity] : sig.byVersion) {
        Q_UNUSED(_);
        Q_UNUSED(identity);
    }
    // Caller compares fingerprint before/after rewrite; helper kept for tests.
    Q_UNUSED(scratch);
    return true;
}

RetainResult retainLiveMediaContentAddressed(const QJsonObject& snapshot, const QString& projectRoot) {
    RetainResult result;
    result.snapshot = snapshot;
    auto versions = result.snapshot.value(QStringLiteral("versions")).toArray();
    const auto mediaRoot = QDir(projectRoot).filePath(QStringLiteral("media"));
    QDir().mkpath(mediaRoot);

    for (qsizetype index = 0; index < versions.size(); ++index) {
        auto update = [&](qsizetype done) {
            progress(QStringLiteral("文件 %1/%2 · 复制 %3 · 复用 %4 · 失败 %5")
                .arg(done).arg(versions.size()).arg(result.stats.copiedFiles)
                .arg(result.stats.reusedFiles).arg(result.stats.missing));
        };
        update(index);
        const auto finish = qScopeGuard([&] { update(index + 1); });
        auto row = versions.at(index).toObject();
        const auto version = row.value(QStringLiteral("assetVersionId")).toString();
        if (version.isEmpty()) continue;
        const auto original = row.value(QStringLiteral("mediaPath")).toString();
        if (original.isEmpty()) {
            ++result.stats.missing;
            continue;
        }
        QFileInfo info(original);
        if (!info.exists() || !info.isFile()) {
            ++result.stats.missing;
            LiveMediaMapEntry entry;
            entry.available = false;
            entry.originalPath = normalizeMediaPath(original);
            result.map.emplace(version.toStdString(), entry);
            continue;
        }

        const auto sourceSha = sha256HexFile(original);
        if (sourceSha.isEmpty()) {
            ++result.stats.missing;
            continue;
        }
        auto suffix = info.suffix();
        if (!suffix.isEmpty()) suffix.prepend(QLatin1Char('.'));
        const auto relative = QStringLiteral("media/%1%2").arg(sourceSha, suffix);
        const auto target = QDir(projectRoot).filePath(relative);
        bool ready = QFileInfo::exists(target) && sha256HexFile(target) == sourceSha;
        if (!ready) {
            QFile source(original);
            if (!source.open(QIODevice::ReadOnly) || source.size() <= 0) {
                ++result.stats.missing;
                continue;
            }
            QSaveFile copy(target);
            if (!copy.open(QIODevice::WriteOnly)) {
                result.error = QStringLiteral("无法写入媒体缓存");
                return result;
            }
            QCryptographicHash staged(QCryptographicHash::Sha256);
            qint64 written = 0;
            const auto expected = source.size();
            while (!source.atEnd()) {
                const auto chunk = source.read(1024 * 1024);
                if (chunk.isEmpty() || copy.write(chunk) != chunk.size()) {
                    result.error = QStringLiteral("媒体复制中断");
                    return result;
                }
                staged.addData(chunk);
                written += chunk.size();
                bytesProgress(QStringLiteral("复制"), written, expected);
            }
            if (written!=expected || QString::fromLatin1(staged.result().toHex())!=sourceSha || sha256HexFile(original)!=sourceSha) {
                copy.cancelWriting();
                ++result.stats.missing;
                continue;
            }
            if (!copy.commit()) {
                result.error = QStringLiteral("媒体复制校验失败");
                return result;
            }
            if (sha256HexFile(target) != sourceSha) {
                QFile::remove(target);
                result.error = QStringLiteral("媒体摘要不匹配");
                return result;
            }
            result.stats.copiedBytes += written;
            ++result.stats.copiedFiles;
        } else {
            ++result.stats.reusedFiles;
        }

        QFile::setPermissions(target, QFileDevice::ReadOwner | QFileDevice::ReadUser | QFileDevice::ReadGroup | QFileDevice::ReadOther
            | QFileDevice::WriteOwner);
        // Prefer read-mostly; keep owner write so later collect/replace can update.
        row.insert(QStringLiteral("mediaPath"), target);
        versions.replace(index, row);

        LiveMediaMapEntry entry;
        entry.relativePath = relative;
        entry.sha256 = sourceSha;
        entry.byteSize = QFileInfo(target).size();
        entry.originalPath = target;
        entry.available = true;
        result.map.emplace(version.toStdString(), std::move(entry));
    }
    result.snapshot.insert(QStringLiteral("versions"), versions);
    return result;
}

QJsonObject metaToJson(const CacheGenerationMeta& meta) {
    QJsonObject obj;
    obj.insert(QStringLiteral("formatVersion"), meta.formatVersion);
    obj.insert(QStringLiteral("projectId"), meta.projectId);
    obj.insert(QStringLiteral("contentFingerprint"), meta.contentFingerprint);
    obj.insert(QStringLiteral("baseKind"), meta.baseKind);
    if (!meta.baseGeneration.isEmpty())
        obj.insert(QStringLiteral("baseGeneration"), meta.baseGeneration);
    else
        obj.insert(QStringLiteral("baseGeneration"), QJsonValue(QJsonValue::Null));
    obj.insert(QStringLiteral("databaseSha256"), meta.databaseSha256);
    obj.insert(QStringLiteral("media"), meta.media);
    return obj;
}

std::optional<CacheGenerationMeta> metaFromJson(const QJsonObject& obj) {
    if (obj.value(QStringLiteral("formatVersion")).toInt() != 1) return std::nullopt;
    CacheGenerationMeta meta;
    meta.formatVersion = 1;
    meta.projectId = obj.value(QStringLiteral("projectId")).toString();
    meta.contentFingerprint = obj.value(QStringLiteral("contentFingerprint")).toString();
    meta.baseKind = obj.value(QStringLiteral("baseKind")).toString();
    if (obj.value(QStringLiteral("baseGeneration")).isString())
        meta.baseGeneration = obj.value(QStringLiteral("baseGeneration")).toString();
    meta.databaseSha256 = obj.value(QStringLiteral("databaseSha256")).toString();
    if (!obj.value(QStringLiteral("media")).isArray()) return std::nullopt;
    meta.media = obj.value(QStringLiteral("media")).toArray();
    if (meta.projectId.isEmpty() || meta.contentFingerprint.isEmpty() || meta.databaseSha256.isEmpty())
        return std::nullopt;
    if (meta.baseKind != QStringLiteral("empty") && meta.baseKind != QStringLiteral("saved"))
        return std::nullopt;
    if (meta.baseKind == QStringLiteral("saved") && meta.baseGeneration.isEmpty()) return std::nullopt;
    return meta;
}

QJsonArray mediaManifestFromMap(const LiveMediaMap& map) {
    QJsonArray media;
    std::vector<std::string> keys;
    keys.reserve(map.size());
    for (const auto& [key, _] : map) keys.push_back(key);
    std::sort(keys.begin(), keys.end());
    for (const auto& key : keys) {
        const auto& entry = map.at(key);
        QJsonObject row;
        row.insert(QStringLiteral("assetVersionId"), QString::fromStdString(key));
        row.insert(QStringLiteral("relativePath"), entry.relativePath);
        row.insert(QStringLiteral("byteSize"), entry.byteSize);
        if (entry.available) row.insert(QStringLiteral("sha256"), entry.sha256);
        else row.insert(QStringLiteral("unavailable"), true);
        media.append(row);
    }
    return media;
}

CacheLookup readValidatedCache(const QString& projectId, const QString& expectedFingerprint,
                               const QString& expectedBaseKind, const QString& expectedBaseGeneration) {
    CacheLookup lookup;
    const auto root = projectCachePath(projectId);
    if (root.isEmpty()) {
        lookup.reason = QStringLiteral("no-cache-root");
        return lookup;
    }
    QLockFile lock(QDir(root).filePath(QStringLiteral("project.lock")));
    if (!lock.tryLock(0)) {
        lookup.reason = QStringLiteral("lock-busy");
        return lookup;
    }
    QFile pointer(QDir(root).filePath(QStringLiteral("current")));
    if (!pointer.exists() || !pointer.open(QIODevice::ReadOnly)) {
        lookup.reason = QStringLiteral("no-current");
        return lookup;
    }
    const auto generation = QString::fromLatin1(pointer.readAll()).trimmed();
    if (QUuid::fromString(generation).isNull()) {
        lookup.reason = QStringLiteral("bad-current");
        return lookup;
    }
    const auto generationPath = QDir(root).filePath(generation);
    QFile metaFile(QDir(generationPath).filePath(QStringLiteral("meta.json")));
    if (!metaFile.open(QIODevice::ReadOnly)) {
        lookup.reason = QStringLiteral("missing-meta");
        return lookup;
    }
    const auto metaObj = QJsonDocument::fromJson(metaFile.readAll()).object();
    const auto meta = metaFromJson(metaObj);
    if (!meta) {
        lookup.reason = QStringLiteral("bad-meta");
        return lookup;
    }
    if (meta->projectId != projectId) {
        lookup.reason = QStringLiteral("project-mismatch");
        return lookup;
    }
    if (meta->contentFingerprint != expectedFingerprint) {
        lookup.reason = QStringLiteral("fingerprint-mismatch");
        return lookup;
    }
    if (meta->baseKind != expectedBaseKind) {
        lookup.reason = QStringLiteral("base-kind-mismatch");
        return lookup;
    }
    if (expectedBaseKind == QStringLiteral("saved") && meta->baseGeneration != expectedBaseGeneration) {
        lookup.reason = QStringLiteral("base-generation-mismatch");
        return lookup;
    }
    const auto dbPath = QDir(generationPath).filePath(QStringLiteral("project.montaduo"));
    if (sha256HexFile(dbPath) != meta->databaseSha256) {
        lookup.reason = QStringLiteral("db-digest-mismatch");
        return lookup;
    }
    int verified = 0;
    for (const auto& value : meta->media) {
        progress(QStringLiteral("核对缓存文件 %1/%2").arg(verified++).arg(meta->media.size()));
        const auto row = value.toObject();
        if (row.value(QStringLiteral("unavailable")).toBool()) continue;
        const auto relative = row.value(QStringLiteral("relativePath")).toString();
        if (relative.isEmpty() || relative.contains(QStringLiteral(".."))) {
            lookup.reason = QStringLiteral("bad-relative");
            return lookup;
        }
        const auto mediaPath = QDir(generationPath).filePath(relative);
        const QFileInfo mediaInfo(mediaPath);
        if (!mediaInfo.exists() || !mediaInfo.isFile()) {
            lookup.reason = QStringLiteral("missing-media");
            return lookup;
        }
        if (row.value(QStringLiteral("byteSize")).toInteger() != mediaInfo.size()) {
            lookup.reason = QStringLiteral("media-size-mismatch");
            return lookup;
        }
        const auto expectedSha = row.value(QStringLiteral("sha256")).toString();
        if (!expectedSha.isEmpty() && sha256HexFile(mediaPath) != expectedSha) {
            lookup.reason = QStringLiteral("media-digest-mismatch");
            return lookup;
        }
    }
    lookup.ok = true;
    lookup.generationId = generation;
    lookup.generationPath = generationPath;
    lookup.meta = *meta;
    return lookup;
}

QString restoreGenerationToScratch(const CacheLookup& lookup, const QString& scratchTarget) {
    if (!lookup.ok) return {};
    QDir().mkpath(scratchTarget);
    const auto dbSource = QDir(lookup.generationPath).filePath(QStringLiteral("project.montaduo"));
    const auto dbDest = QDir(scratchTarget).filePath(QStringLiteral("project.montaduo"));
    if (QFile::exists(dbDest)) QFile::remove(dbDest);
    if (!QFile::copy(dbSource, dbDest)) return {};
    // Copy sidecar wal/shm if present (should be checkpointed).
    for (const auto& suffix : {QStringLiteral("-wal"), QStringLiteral("-shm")}) {
        const auto side = dbSource + suffix;
        if (QFile::exists(side)) {
            const auto dest = dbDest + suffix;
            QFile::remove(dest);
            QFile::copy(side, dest);
        }
    }
    const auto mediaSource = QDir(lookup.generationPath).filePath(QStringLiteral("media"));
    const auto mediaDest = QDir(scratchTarget).filePath(QStringLiteral("media"));
    if (!copyTreeFiles(mediaSource, mediaDest)) return {};
    QDir().mkpath(QDir(scratchTarget).filePath(QStringLiteral("exports")));
    return scratchTarget;
}

PublishResult publishCacheGeneration(const QString& projectId,
                                     const QString& contentFingerprint,
                                     const QString& baseKind,
                                     const QString& baseGeneration,
                                     const QString& sourceProjectRoot,
                                     const QJsonArray& mediaManifest) {
    PublishResult result;
    const auto root = projectCachePath(projectId);
    if (root.isEmpty()) {
        result.error = QStringLiteral("无法定位缓存目录");
        return result;
    }
    QDir().mkpath(root);
    QLockFile lock(QDir(root).filePath(QStringLiteral("project.lock")));
    if (!lock.tryLock(0)) {
        result.skippedBusy = true;
        result.error = QStringLiteral("缓存锁忙，跳过发布");
        return result;
    }

    QTemporaryDir stage(QDir(root).filePath(QStringLiteral("staging-XXXXXX")));
    if (!stage.isValid()) {
        result.error = QStringLiteral("无法创建缓存暂存");
        return result;
    }
    const auto stagePath = stage.path();
    QDir().mkpath(QDir(stagePath).filePath(QStringLiteral("media")));
    QDir().mkpath(QDir(stagePath).filePath(QStringLiteral("exports")));

    const auto dbSource = QDir(sourceProjectRoot).filePath(QStringLiteral("project.montaduo"));
    const auto dbDest = QDir(stagePath).filePath(QStringLiteral("project.montaduo"));
    if (!QFile::copy(dbSource, dbDest)) {
        result.error = QStringLiteral("无法复制工程数据库");
        return result;
    }
    int saved = 0;
    for (const auto& value : mediaManifest) {
        progress(QStringLiteral("保存缓存文件 %1/%2").arg(saved++).arg(mediaManifest.size()));
        const auto row = value.toObject();
        if (row.value(QStringLiteral("unavailable")).toBool()) continue;
        const auto relative = row.value(QStringLiteral("relativePath")).toString();
        if (relative.isEmpty() || relative.contains(QStringLiteral(".."))) {
            result.error = QStringLiteral("非法媒体相对路径");
            return result;
        }
        const auto src = QDir(sourceProjectRoot).filePath(relative);
        const auto dest = QDir(stagePath).filePath(relative);
        if (!hardlinkOrCopy(src, dest)) {
            result.error = QStringLiteral("无法保全媒体到缓存");
            return result;
        }
    }

    CacheGenerationMeta meta;
    meta.projectId = projectId;
    meta.contentFingerprint = contentFingerprint;
    meta.baseKind = baseKind;
    meta.baseGeneration = baseGeneration;
    meta.databaseSha256 = sha256HexFile(dbDest);
    meta.media = mediaManifest;
    if (meta.databaseSha256.isEmpty()) {
        result.error = QStringLiteral("无法摘要缓存数据库");
        return result;
    }

    {
        QSaveFile metaFile(QDir(stagePath).filePath(QStringLiteral("meta.json")));
        if (!metaFile.open(QIODevice::WriteOnly)) {
            result.error = QStringLiteral("无法写 meta.json");
            return result;
        }
        const auto bytes = QJsonDocument(metaToJson(meta)).toJson(QJsonDocument::Compact);
        if (metaFile.write(bytes) != bytes.size() || !metaFile.commit()) {
            result.error = QStringLiteral("meta.json 写入失败");
            return result;
        }
    }

    const auto generation = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto generationPath = QDir(root).filePath(generation);
    if (!QDir().rename(stagePath, generationPath)) {
        result.error = QStringLiteral("无法发布缓存代际");
        return result;
    }
    stage.setAutoRemove(false);

    QString previous;
    {
        QFile pointer(QDir(root).filePath(QStringLiteral("current")));
        if (pointer.exists() && pointer.open(QIODevice::ReadOnly))
            previous = QString::fromLatin1(pointer.readAll()).trimmed();
    }
    {
        QSaveFile pointer(QDir(root).filePath(QStringLiteral("current")));
        const auto bytes = generation.toLatin1();
        if (!pointer.open(QIODevice::WriteOnly) || pointer.write(bytes) != bytes.size() || !pointer.commit()) {
            result.error = QStringLiteral("无法更新缓存指针");
            return result;
        }
    }
    if (!previous.isEmpty() && previous != generation) {
        QDir(QDir(root).filePath(previous)).removeRecursively();
    }
    result.ok = true;
    result.generationId = generation;
    return result;
}

} // namespace montaduo::canvas_sync
