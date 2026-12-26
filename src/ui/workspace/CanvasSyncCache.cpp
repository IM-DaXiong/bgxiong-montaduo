#include "CanvasSyncCache.h"
#include "ProjectLibrary.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSaveFile>
#include <QScopeGuard>
#include <algorithm>
#include <stdexcept>
#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace manduo::canvas_sync {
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

QString changeStamp(const QString& path) {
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
    return read();
#else
    Q_UNUSED(path);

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

QJsonObject readManifest(const QString& projectId) {
    const auto path = library::projectPath(projectId);
    if (path.isEmpty()) return {};
    QFile file(path + "/cache/sync.json");
    if (!file.open(QIODevice::ReadOnly)) return {};
    const auto doc=QJsonDocument::fromJson(file.readAll()).object();
    return doc["projectId"].toString()==projectId ? doc : QJsonObject{};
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
    const auto hints = computeSourceSha ? readManifest(signature.projectId)["media"].toObject() : QJsonObject{};
    rows.reserve(static_cast<size_t>(versions.size()));
    qsizetype index=0;
    for (const auto& itemValue : versions) {
        ++index;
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
        const bool hasPrompt=prompt.isString() || item["generationRecord"].toObject()["prompt"].isString();
        progress((hasPrompt ? QStringLiteral("核对素材与提示词 %1/%2") : QStringLiteral("核对素材 %1/%2"))
                 .arg(index).arg(versions.size()));

        const auto mediaPath = jsonStringOrEmpty(item.value(QStringLiteral("mediaPath")));
        const auto normalized = normalizeMediaPath(mediaPath);
        auto identity = sampleSourceIdentity(mediaPath, false);
        if (computeSourceSha && identity.readable) {
            const auto hint = hints.value(assetVersionId).toObject();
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

bool mediaMatches(const QJsonObject& manifest,const SnapshotSignature& signature,int& hashes) {
    if (manifest["fingerprint"].toString()!=signature.contentFingerprint) return false;
    const auto rows=manifest["media"].toObject();
    if (size_t(rows.size())!=signature.byVersion.size()) return false;
    const QDir project(library::projectPath(signature.projectId));
    for(const auto& [id,source]:signature.byVersion) {
        const auto row=rows[QString::fromStdString(id)].toObject();
        const auto key=row["file"].toString();
        if (!source.readable || key.isEmpty() || key.contains('/') || key.contains('\\')
            || key.contains(':') || QFileInfo(key).completeBaseName()!=source.sha256) return false;
        const auto path=project.filePath("media/"+key);
        const QFileInfo info(path);
        if (info.isSymLink() || !info.isFile() || info.size()!=source.byteSize) return false;
        const auto current=changeStamp(path);
        if (current.isEmpty() || current!=row["stamp"].toString()) {
            ++hashes;
            if (sha256HexFile(path)!=source.sha256) return false;
        }
    }
    return true;
}

void publishManifest(const SnapshotSignature& signature,const LiveMediaMap& map) {
    QJsonObject media;
    for (const auto& [id,entry]:map) {
        const auto& source=signature.byVersion.at(id);
        media[QString::fromStdString(id)]=QJsonObject{{"file",QFileInfo(entry.relativePath).fileName()},
            {"sha256",entry.sha256},{"byteSize",entry.byteSize},{"stamp",changeStamp(entry.originalPath)},
            {"sourceStamp",source.stamp}};
    }
    const auto root=library::projectPath(signature.projectId);
    if (root.isEmpty() || !QDir(root).mkpath("cache")) throw std::runtime_error("无法定位同步缓存");
    QSaveFile out(root+"/cache/sync.json");
    const auto bytes=QJsonDocument(QJsonObject{{"projectId",signature.projectId},
        {"fingerprint",signature.contentFingerprint},{"media",media}}).toJson(QJsonDocument::Compact);
    if(!out.open(QIODevice::WriteOnly) || out.write(bytes)!=bytes.size() || !out.commit())
        throw std::runtime_error("无法保存同步缓存，请检查磁盘空间");
}

} // namespace manduo::canvas_sync
