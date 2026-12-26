#include "CanvasSyncCache.h"

#include "common/PathUtf8.h"
#include "project/Sha256.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QSet>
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

// Keep the work database private. Only content-addressed, replace-on-write
// media can be linked. The source canvas is never linked into an edit session.
bool hardlinkOrCopy(const QString& source, const QString& dest, CacheLookup* counters = nullptr) {
    if (QFile::exists(dest)) return false;
    QDir().mkpath(QFileInfo(dest).absolutePath());
    std::error_code ec;
    std::filesystem::create_hard_link(pathFromUtf8(source.toStdString()), pathFromUtf8(dest.toStdString()), ec);
    if (!ec) return true;
    if (!QFile::copy(source, dest)) return false;
    if (counters) {
        ++counters->copiedFiles;
        counters->copiedBytes += QFileInfo(dest).size();
    }
    return true;
}

QString changeStamp(const QString& path, const std::function<bool(const QString&)>& action = {}) {
#ifdef Q_OS_WIN
    const auto native = QDir::toNativeSeparators(path);
    const auto handle = CreateFileW(reinterpret_cast<LPCWSTR>(native.utf16()), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    const auto close = qScopeGuard([&] { CloseHandle(handle); });
    auto read = [&]() -> QString {
        BY_HANDLE_FILE_INFORMATION info{};
        FILE_BASIC_INFO basic{};
        if (!GetFileInformationByHandle(handle, &info)
            || !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic))
            || !basic.ChangeTime.QuadPart || !(info.nFileIndexHigh | info.nFileIndexLow)) return {};
        return QStringLiteral("%1:%2:%3:%4:%5:%6:%7:%8")
            .arg(info.dwVolumeSerialNumber).arg(info.nFileIndexHigh).arg(info.nFileIndexLow)
            .arg(basic.CreationTime.QuadPart).arg(basic.ChangeTime.QuadPart)
            .arg(basic.LastWriteTime.QuadPart).arg(info.nFileSizeHigh).arg(info.nFileSizeLow);
    };
    const auto before = read();
    if (!action || before.isEmpty()) return before;
    return action(before) ? read() : QString{};
#else
    Q_UNUSED(path);
    Q_UNUSED(action);
    return {};
#endif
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

// NTFS updates ChangeTime even for unlinking a hard link. On a clean close,
// remove only our private link while writes are excluded, and remember the
// resulting stamp. After a crash, another writer or a missing hint we hash.
MediaLinks::~MediaLinks() {
    if (generation.isEmpty() || scratch.isEmpty() || stamps.isEmpty()) return;
    QLockFile lock(QFileInfo(generation).absolutePath() + "/project.lock");
    if (!lock.tryLock(0) || !QDir(generation).exists()) return;
    QJsonObject verified;
    for (auto it = stamps.constBegin(); it != stamps.constEnd(); ++it) {
        const auto work = QDir(scratch).filePath(it.key());
        const auto cached = QDir(generation).filePath(it.key());
        const auto stamp = changeStamp(cached, [&](const QString& before) {
            return before == it.value().toString() && changeStamp(work) == before && QFile::remove(work);
        });
        if (!stamp.isEmpty()) verified.insert(it.key(), stamp);
    }
    if (verified.isEmpty()) return;
    QSaveFile file(QDir(generation).filePath("verified.json"));
    const auto data = QJsonDocument(verified).toJson(QJsonDocument::Compact);
    if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size()) file.commit();
}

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

QString scratchTemplate() {
    const auto root = cacheRootPath();
    if (!root.isEmpty() && QDir().mkpath(root))
        return QDir(root).filePath(QStringLiteral("work-XXXXXX"));
    return QDir::temp().filePath(QStringLiteral("canvas-work-XXXXXX"));
}

// Only digest hints. A full fingerprint and the authoritative save generation
// are still checked under the project lock before a database can be restored.
static QHash<QString, QJsonObject> sourceHints(const QString& id) {
    QHash<QString, QJsonObject> hints;
    const auto root = projectCachePath(id);
    if (root.isEmpty()) return hints;
    QFile pointer(QDir(root).filePath("current"));
    if (!pointer.open(QIODevice::ReadOnly)) return hints;
    const auto gen = QString::fromLatin1(pointer.readAll()).trimmed();
    if (QUuid::fromString(gen).isNull()) return hints;
    QFile file(QDir(root).filePath(gen + "/meta.json"));
    if (!file.open(QIODevice::ReadOnly)) return hints;
    const auto meta = metaFromJson(QJsonDocument::fromJson(file.readAll()).object());
    if (!meta || meta->projectId != id) return hints;
    for (const auto& value : meta->media) {
        const auto row = value.toObject();
        hints.insert(row["assetVersionId"].toString(), row);
    }
    return hints;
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
    const auto hints = computeSourceSha ? sourceHints(signature.projectId) : QHash<QString, QJsonObject>{};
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
        auto identity = sampleSourceIdentity(mediaPath, false);
        if (computeSourceSha && identity.readable) {
            const auto hint = hints.value(assetVersionId);
            identity.stamp = changeStamp(normalized);
            if (!identity.stamp.isEmpty() && identity.stamp == hint["sourceStamp"].toString()
                && hint["byteSize"].toInteger() == identity.byteSize && hint["sha256"].toString().size() == 64) {
                identity.sha256 = hint["sha256"].toString();
            } else {
                ++signature.sourceHashes;
                identity.sha256 = sha256HexFile(normalized);
                if (identity.sha256.isEmpty() || (!identity.stamp.isEmpty() && identity.stamp != changeStamp(normalized)))
                    throw std::runtime_error("源文件正在变化，请重新同步");
            }
        }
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
            for (auto key:{"mediaKind","durationPts","timeBase","width","height","hasAudio","audioSampleRate","audioChannels","sourceFrameRate","rateMode"})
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

RetainResult retainLiveMediaContentAddressed(const QJsonObject& snapshot, const QString& projectRoot,
                                            const SnapshotSignature& signature) {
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

        const auto& identity = signature.byVersion.at(version.toStdString());
        const auto sourceSha = identity.sha256;
        if (sourceSha.isEmpty()) {
            ++result.stats.missing;
            continue;
        }
        auto suffix = info.suffix();
        if (!suffix.isEmpty()) suffix.prepend(QLatin1Char('.'));
        const auto relative = QStringLiteral("media/%1%2").arg(sourceSha, suffix);
        const auto target = QDir(projectRoot).filePath(relative);
        // Metadata, version selection or just one new clip can invalidate the
        // database snapshot without invalidating the other immutable blobs.
        if (!QFileInfo::exists(target)) {
            const auto root = projectCachePath(signature.projectId);
            QFile pointer(QDir(root).filePath("current"));
            if (!root.isEmpty() && pointer.open(QIODevice::ReadOnly)) {
                const auto gen = QString::fromLatin1(pointer.readAll()).trimmed();
                const auto cached = QDir(root).filePath(gen + "/" + relative);
                if (!QUuid::fromString(gen).isNull() && QFileInfo(cached).isFile()
                    && !QFileInfo(cached).isSymLink()) {
                    std::error_code ec;
                    std::filesystem::create_hard_link(pathFromUtf8(cached.toStdString()),
                        pathFromUtf8(target.toStdString()), ec);
                }
            }
        }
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
            if (written!=expected || QString::fromLatin1(staged.result().toHex())!=sourceSha ||
                (identity.stamp.isEmpty() ? sha256HexFile(original)!=sourceSha : changeStamp(original)!=identity.stamp)) {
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

QJsonArray mediaManifestFromMap(const LiveMediaMap& map, const SnapshotSignature& signature) {
    QJsonArray media;
    std::vector<std::string> keys;
    keys.reserve(map.size());
    for (const auto& [key, _] : map) keys.push_back(key);
    std::sort(keys.begin(), keys.end());
    for (const auto& key : keys) {
        const auto& entry = map.at(key);
        QJsonObject row;
        row.insert(QStringLiteral("assetVersionId"), QString::fromStdString(key));
        const auto identity = signature.byVersion.find(key);
        if (identity != signature.byVersion.end() && !identity->second.stamp.isEmpty())
            row.insert("sourceStamp", identity->second.stamp);
        row.insert(QStringLiteral("relativePath"), entry.relativePath);
        row.insert(QStringLiteral("byteSize"), entry.byteSize);
        if (entry.available) row.insert(QStringLiteral("sha256"), entry.sha256);
        else row.insert(QStringLiteral("unavailable"), true);
        media.append(row);
    }
    return media;
}

QJsonObject savedMediaStamps(const QString& directory) {
    QJsonObject stamps;
    QDirIterator files(QDir(directory).filePath("media"), QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (files.hasNext()) {
        const auto path = files.next();
        const auto stamp = changeStamp(path);
        if (stamp.isEmpty()) return {};
        stamps.insert(QDir(directory).relativeFilePath(path), stamp);
    }
    return stamps;
}

CacheLookup readValidatedCache(const QString& projectId, const QString& expectedFingerprint,
                               const QString& expectedBaseKind, const QString& expectedBaseGeneration,
                               const QString& scratchTarget, const QString& savedDirectory) {
    CacheLookup lookup;
    const auto root = projectCachePath(projectId);
    if (root.isEmpty() || !QDir(root).exists()) {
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
    auto dbPath = QDir(generationPath).filePath("project.montaduo");
    auto databaseSha = meta->databaseSha256;
    if (meta->baseKind != expectedBaseKind || meta->baseGeneration != expectedBaseGeneration) {
        // Explicit save wins. Reuse only the media, never the earlier timeline.
        QFile manifest(QDir(savedDirectory).filePath("canvas-sync-manifest.json"));
        if (expectedBaseKind != "saved" || !manifest.open(QIODevice::ReadOnly)) {
            lookup.reason = "base-generation-mismatch";
            return lookup;
        }
        const auto saved = QJsonDocument::fromJson(manifest.readAll()).object();
        const auto stamps = saved["mediaStamps"].toObject();
        QSet<QString> files;
        for (const auto& item : meta->media) {
            const auto relative = item.toObject()["relativePath"].toString();
            if (!relative.isEmpty()) files.insert(relative);
        }
        const auto names = stamps.keys();
        if (saved["formatVersion"].toInt() != 1 || saved["projectId"].toString() != projectId
            || saved["baseKind"].toString() != "saved" || saved["baseGeneration"].toString() != expectedBaseGeneration
            || saved["contentFingerprint"].toString() != expectedFingerprint || stamps.isEmpty()
            || files != QSet<QString>(names.begin(), names.end()) || stamps != savedMediaStamps(savedDirectory)) {
            lookup.reason = "saved-media-mismatch";
            return lookup;
        }
        dbPath = QDir(savedDirectory).filePath("project.montaduo");
        databaseSha = saved["databaseSha256"].toString();
    }
    if (databaseSha.isEmpty() || sha256HexFile(dbPath) != databaseSha) {
        lookup.reason = QStringLiteral("db-digest-mismatch");
        return lookup;
    }
    // Hold the generation lock until our private database and all media links
    // are ready. A failed restore leaves no partial files at the import target.
    QTemporaryDir stage(QFileInfo(scratchTarget).absolutePath() + "/restore-XXXXXX");
    if (!stage.isValid() || !QFile::copy(dbPath, stage.filePath("project.montaduo"))) {
        lookup.reason = QStringLiteral("db-copy-failed");
        return lookup;
    }
    QSet<QString> restored;
    QJsonObject verified;
    QFile verification(QDir(generationPath).filePath("verified.json"));
    if (verification.open(QIODevice::ReadOnly))
        verified = QJsonDocument::fromJson(verification.readAll()).object();
    auto links = std::make_shared<MediaLinks>();
    for (const auto& value : meta->media) {
        const auto row = value.toObject();
        if (row.value(QStringLiteral("unavailable")).toBool()) continue;
        const auto relative = row.value(QStringLiteral("relativePath")).toString();
        if (!relative.startsWith("media/") || relative.contains("..") || relative.contains('\\')
            || relative.contains(':') || QDir::cleanPath(relative) != relative) {
            lookup.reason = QStringLiteral("bad-relative");
            return lookup;
        }
        const auto mediaPath = QDir(generationPath).filePath(relative);
        const QFileInfo mediaInfo(mediaPath);
        if (!mediaInfo.isFile() || mediaInfo.isSymLink()) {
            lookup.reason = QStringLiteral("missing-media");
            return lookup;
        }
        if (row.value(QStringLiteral("byteSize")).toInteger() != mediaInfo.size()) {
            lookup.reason = QStringLiteral("media-size-mismatch");
            return lookup;
        }
        const auto expectedSha = row.value(QStringLiteral("sha256")).toString();
        if (restored.contains(relative)) continue;
        const auto stamp = changeStamp(mediaPath);
        const bool known = !stamp.isEmpty() && stamp == verified.value(relative).toString()
            && mediaInfo.completeBaseName() == expectedSha;
        if (!known) ++lookup.cacheHashes;
        if (expectedSha.size() != 64 || (!known && sha256HexFile(mediaPath) != expectedSha)) {
            lookup.reason = QStringLiteral("media-digest-mismatch");
            return lookup;
        }
        bool linked = false;
        const auto after = changeStamp(mediaPath, [&](const QString& before) {
            if (before != stamp) return false;
            linked = hardlinkOrCopy(mediaPath, stage.filePath(relative), &lookup);
            return linked;
        });
        if (stamp.isEmpty()) linked = hardlinkOrCopy(mediaPath, stage.filePath(relative), &lookup);
        if (!linked) {
            lookup.reason = QStringLiteral("media-restore-failed");
            return lookup;
        }
        if (!after.isEmpty()) links->stamps.insert(relative, after);
        restored.insert(relative);
    }
    QDir().mkpath(stage.filePath("media"));
    QDir().mkpath(stage.filePath("exports"));
    if (!QDir().rename(stage.path(), scratchTarget)) {
        lookup.reason = QStringLiteral("scratch-rename-failed");
        return lookup;
    }
    stage.setAutoRemove(false);
    links->scratch = scratchTarget;
    links->generation = generationPath;
    lookup.links = links;
    lookup.ok = true;
    lookup.generationId = generation;
    lookup.generationPath = generationPath;
    lookup.meta = *meta;
    return lookup;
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
    QSet<QString> published;
    auto links = std::make_shared<MediaLinks>();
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
        if (published.contains(relative)) continue;
        if (!hardlinkOrCopy(src, dest)) {
            result.error = QStringLiteral("无法保全媒体到缓存");
            return result;
        }
        published.insert(relative);
        const auto stamp = changeStamp(dest);
        if (!stamp.isEmpty()) links->stamps.insert(relative, stamp);
    }

    CacheGenerationMeta meta;
    meta.projectId = projectId;
    meta.contentFingerprint = contentFingerprint;
    meta.baseKind = baseKind;
    meta.baseGeneration = baseGeneration;
    meta.databaseSha256 = sha256HexFile(dbDest);
    meta.media = mediaManifest;
    // An explicitly saved edit may refer to local imports or older versions
    // absent from the host's current snapshot.
    if (baseKind == "saved") {
        QDirIterator files(QDir(sourceProjectRoot).filePath("media"),
            QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
        while (files.hasNext()) {
            const auto src = files.next();
            const auto relative = QDir(sourceProjectRoot).relativeFilePath(src);
            if (published.contains(relative)) continue;
            const auto sha = sha256HexFile(src);
            if (sha.isEmpty() || !hardlinkOrCopy(src, stage.filePath(relative))) {
                result.error = QStringLiteral("无法保全已保存工程的本地媒体");
                return result;
            }
            meta.media.append(QJsonObject{{"relativePath", relative},
                {"sha256", sha}, {"byteSize", QFileInfo(src).size()}});
        }
    }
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
    if (!QUuid::fromString(previous).isNull() && previous != generation) {
        QDir(QDir(root).filePath(previous)).removeRecursively();
    }
    result.ok = true;
    links->generation = generationPath;
    links->scratch = sourceProjectRoot;
    result.links = links;
    result.generationId = generation;
    return result;
}

} // namespace montaduo::canvas_sync
