#include "application/EditRevert.h"
#ifdef MANDUO_HAS_MEDIA
#include "application/Multicam.h"
#include "application/TimelineExchange.h"
#endif
#include "Backend.h"
#include "AgentWorkspace.h"
#include "application/MotionProjectClient.h"
#ifdef MANDUO_HAS_MEDIA
#include "application/ShotAnalysis.h"
#endif
#include "domain/SpeedMap.h"
#include "media/AudioEnvelope.h"
#include "media/ProxyFrame.h"
#include <QThreadPool>
#include "domain/PlayheadRipple.h"
#include <QtEndian>
#include "CaptionAsr.h"
#include "CanvasSyncCache.h"
#include "ProjectLibrary.h"
#include <QDirIterator>
#include <mutex>
#include <nlohmann/json.hpp>
#include "application/ProgramUpdate.h"
#include "application/RulePackUpdate.h"
#include "domain/IntMath.h"
#include "domain/Model.h"
#include "domain/Commands.h"
#include "domain/CommandApply.h"
#include "project/JsonCodec.h"
#include "project/Sha256.h"
#include "project/SourceIdentity.h"
#include "common/PathUtf8.h"
#include <QCoreApplication>
#include <QScopedValueRollback>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSaveFile>
#include <QBuffer>
#include <QStorageInfo>
#include <QFontDatabase>
#include <QDataStream>
#include <QThread>
#include <set>
#include <QLockFile>
#include <QRegularExpression>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QProcess>
#include <QTemporaryFile>
#include <QStandardPaths>
#include <QDir>
#include <QDesktopServices>
#include <QDateTime>
#include <QColor>
#include <cmath>
#include <QPainter>
#include <QCryptographicHash>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSettings>
#include <QClipboard>
#include <QGuiApplication>
#include <QWindow>
#include <QTextStream>
#include <QUrl>
#include <QUuid>
#include <QVariantList>
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <cstdlib>
#include <fstream>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shobjidl.h>
#ifdef max
#undef max
#endif
#ifdef min
#undef min
#endif
#endif

#ifdef MANDUO_HAS_MEDIA
namespace {
QImage rgbToImage(int w, int h, const std::vector<uint8_t>& rgb) {
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * h * 3) return {};
    QImage img(w, h, QImage::Format_RGB888);
    for (int y = 0; y < h; ++y) {
        memcpy(img.scanLine(y), rgb.data() + static_cast<size_t>(y) * w * 3, static_cast<size_t>(w) * 3);
    }
    return img;
}

using manduo::media::proxyFrame;

bool writePpm(const QString& path, const QImage& img) {
    if (img.isNull()) return false;
    const QImage rgb = img.convertToFormat(QImage::Format_RGB888);
    const auto fsPath = std::filesystem::path(path.toStdWString());
    std::filesystem::create_directories(fsPath.parent_path());
    std::ofstream out(fsPath, std::ios::binary);
    out << "P6\n" << rgb.width() << " " << rgb.height() << "\n255\n";
    for (int y = 0; y < rgb.height(); ++y) {
        out.write(reinterpret_cast<const char*>(rgb.constScanLine(y)), static_cast<std::streamsize>(rgb.width()) * 3);
    }
    return out.good();
}
}  // namespace
#endif

static std::vector<manduo::Clip> linkGroupCopies(const manduo::Sequence& seq, const manduo::Clip& target) {
    std::vector<manduo::Clip> out;
    auto collect = [&](const std::vector<manduo::Track>& tracks) {
        for (const auto& tr : tracks) {
            for (const auto& c : tr.clips) {
                if (c.clipId == target.clipId) out.push_back(c);
                else if (target.linkGroupId && c.linkGroupId && *c.linkGroupId == *target.linkGroupId) out.push_back(c);
            }
        }
    };
    collect(seq.videoTracks);
    collect(seq.audioTracks);
    if (out.empty()) out.push_back(target);
    return out;
}

Backend::Backend(QObject* parent) : QObject(parent) {
    connect(&voiceTimer_,&QTimer::timeout,this,&Backend::voiceTick);
    agentPoll_.setInterval(200);
    new AgentWorkspace(*this);
    connect(this,&Backend::projectChanged,this,[this]{
        if (session_) agentMonitor_.markDisplayed(revision());
    });
    connect(&agentPoll_, &QTimer::timeout, this, [this]() { agentMonitor_.poll(); });
    connect(&agentMonitor_, &AgentRunMonitor::changed, this, [this]() { emit agentRunChanged(); });
    connect(&agentMonitor_, &AgentRunMonitor::followLiveChanged, this, [this]() { emit agentFollowLiveChanged(); });
    connect(&agentMonitor_, &AgentRunMonitor::committedRevision, this, [this](qint64) {
        if (!session_) return;
        if (agentMonitor_.followLive()) {
            refresh(QStringLiteral("智能体已落剪"));
            rebuildEngine();
        } else {
            refresh(QStringLiteral("智能体已落剪（实时反馈关闭）"));
        }
    });
    agentPoll_.start();
    auto* recovery = new QTimer(this);
    connect(recovery,&QTimer::timeout,this,[this]{ saveRecoveryPoint(true); });
    recovery->start(120000);
    auditionTimer_.setSingleShot(true);
    connect(&auditionTimer_, &QTimer::timeout, this, &Backend::pause);
    playTimer_.setTimerType(Qt::PreciseTimer);
    connect(&playTimer_, &QTimer::timeout, this, &Backend::tickPlayback);
    loadActionCatalog();
    loadSkinFromStores();
    loadRecentProjects();
    const auto hostSkin = qEnvironmentVariable("MANDUO_HOST_SKIN");
    if (!hostSkin.isEmpty()) {
        refreshHostSkin(hostSkin);
        auto* watcher = new QTimer(this);
        connect(watcher, &QTimer::timeout, this, [this, hostSkin]() { refreshHostSkin(hostSkin); });
        watcher->start(750);
    }
}

QString Backend::projectPath() const { return session_ ? QString::fromStdString(manduo::pathToUtf8(session_->root())) : QString(); }
QString Backend::projectId() const { return session_ ? QString::fromStdString(session_->projectId()) : QString(); }
QString Backend::projectName() const {
    if (!liveCanvasName_.isEmpty()) return liveCanvasName_;
    if (!session_) return QStringLiteral("未打开");
    const auto name = QString::fromStdString(session_->store().projectName()).trimmed();
    if (!name.isEmpty()) return name;
    const auto id = QString::fromStdString(session_->projectId());
    return id.isEmpty() ? QStringLiteral("未命名") : id;
}
QString Backend::formatSummary() const {
    if (!session_) return QStringLiteral("24 FPS / 16:9 / 立体声");
    const auto& store = session_->store();
    const int num = store.frameRateNum();
    const int den = std::max(1, store.frameRateDen());
    const int w = std::max(1, store.pictureWidth());
    const int h = std::max(1, store.pictureHeight());
    const int ch = store.audioChannels();
    QString fps;
    if (den == 1) fps = QString::number(num) + QStringLiteral(" FPS");
    else fps = QString::number(static_cast<double>(num) / den, 'f', 3) + QStringLiteral(" FPS");
    auto gcd = [](int a, int b) {
        while (b) { const int t = a % b; a = b; b = t; }
        return a == 0 ? 1 : a;
    };
    const int g = gcd(w, h);
    const QString aspect = QString::number(w / g) + ":" + QString::number(h / g);
    const QString audio = (ch >= 2) ? QStringLiteral("立体声") : QStringLiteral("单声道");
    return fps + QStringLiteral(" / ") + aspect + QStringLiteral(" / ") + audio;
}
int Backend::revision() const { return session_ ? static_cast<int>(session_->store().currentRevision()) : -1; }

const manduo::Sequence& Backend::viewSequence() const {
    auto& store=session_->store();
    const auto revision=store.currentRevision();
    if (stripRevision_!=revision) {
        stripClips_.clear();
        stripSequence_=store.loadSequence(store.sequenceIds().front());
        for (const auto* lanes:{&stripSequence_.videoTracks,&stripSequence_.audioTracks})
            for (const auto& lane:*lanes) for (const auto& entry:lane.clips)
                stripClips_.emplace(entry.clipId,&entry);
        stripRevision_=revision;
        viewJson_.clear();
    }
    return stripSequence_;
}

QSize Backend::sequenceSize() const {
    if (!session_ || session_->store().sequenceIds().empty()) return {1920,1080};
    const auto& seq=viewSequence();
    return {seq.width,seq.height};
}

QString Backend::sequenceJson() const {
    if (!session_) return QStringLiteral("{}");
    const auto ids = session_->store().sequenceIds();
    if (ids.empty()) return QStringLiteral("{}");
    const auto& seq=viewSequence();
    if (viewJson_.isEmpty()) viewJson_=QString::fromStdString(manduo::toJson(seq).dump());
    return viewJson_;
}

QString Backend::activeContextAssetId() const {
    if (lastSelectionSource_ == QStringLiteral("clip") && !selectedClipId_.isEmpty() && session_) {
        const auto seq = viewSequence();
        if (const auto* clip = manduo::findClip(seq, selectedClipId_.toStdString())) {
            return QString::fromStdString(clip->assetVersionId);
        }
    }
    return selectedAssetId_;
}

void Backend::startShotAnalysisAsync(const QString& reqJson) {
    auto reject=[this](const QString& message) {
        emit shotAnalysisFinished(QString::fromUtf8(QJsonDocument(QJsonObject{
            {"ok",false},{"message",message}}).toJson(QJsonDocument::Compact)));
    };
    if (!session_) return reject(QStringLiteral("请先打开项目"));
    if (shotAnalysisBusy_) return reject(QStringLiteral("素材正在分析，请稍后重试"));
#ifdef MANDUO_HAS_MEDIA
    try {
        auto j = nlohmann::json::parse(reqJson.toStdString());
        manduo::application::ShotAnalysisStartRequest sreq;
        sreq.requestId = j.value("requestId", "");
        if (j.contains("items") && j["items"].is_array()) {
            for (const auto& it : j["items"]) {
                manduo::application::ShotAnalysisItemInput item;
                item.itemId = it.value("itemId", "");
                item.assetVersionId = it.value("assetVersionId", "");
                item.threshold = it.value("threshold", 0.35);
                item.includeAudio = it.value("includeAudio", true);
                sreq.items.push_back(std::move(item));
            }
        }
        if (sreq.items.empty()) return reject(QStringLiteral("请先选择视频素材"));
        const auto owner=session_;
        const int total=static_cast<int>(sreq.items.size());
        auto* watcher=new QFutureWatcher<QString>(this);
        connect(watcher,&QFutureWatcher<QString>::progressValueChanged,this,[this,owner,total](int done){
            if (session_==owner) emit agentAnalysisProgress(QStringLiteral("正在分析素材"),done,total);
        });
        connect(watcher,&QFutureWatcher<QString>::finished,this,[this,watcher,owner]{
            watcher->deleteLater();
            shotAnalysisBusy_=false;
            emit agentAnalysisProgress({},0,0);
            emit shotAnalysisFinished(session_==owner ? watcher->result() : QString{});
        });
        shotAnalysisBusy_=true;
        emit agentAnalysisProgress(QStringLiteral("正在分析素材"),0,total);
        watcher->setFuture(QtConcurrent::run([path=owner->root(),id=owner->projectId(),total,
                                             sreq=std::move(sreq)](QPromise<QString>& result) mutable {
            try {
                auto store=manduo::project::ProjectStore::open(path);
                if (store.projectId()!=id) throw std::runtime_error("project changed");
                result.setProgressRange(0,total);
                sreq.onProgress=[&result](size_t done){result.setProgressValue(static_cast<int>(done));};
                const auto report=manduo::application::startShotAnalysis(store,sreq);
                result.addResult(QString::fromStdString(report.dump()));
            } catch (const std::exception& ex) {
                qWarning()<<"[MANDUO_ANALYSIS]"<<ex.what();
                result.addResult(QStringLiteral(R"({"ok":false,"message":"请检查素材是否可读，稍后重试"})"));
            }
        }));
    } catch (const std::exception& e) {
        qWarning()<<"[MANDUO_ANALYSIS]"<<e.what();
        shotAnalysisBusy_=false;
        emit agentAnalysisProgress({},0,0);
        reject(QStringLiteral("无法开始分析，请重新选择素材"));
    }
#else
    Q_UNUSED(reqJson);
    reject(QStringLiteral("当前版本不支持镜头分析"));
#endif
}

QString Backend::readShotAnalysisJson(const QString& analysisRef, int revision, const QString& view, const QString& cursor, int limit) const {
    if (!session_) return QStringLiteral("{\"ok\":false,\"code\":\"no_project\"}");
#ifdef MANDUO_HAS_MEDIA
    manduo::application::ShotAnalysisReadRequest rreq;
    rreq.analysisRef = analysisRef.toStdString();
    rreq.revision = revision;
    rreq.view = view.toStdString();
    rreq.cursor = cursor.toStdString();
    rreq.limit = limit > 0 ? limit : 50;
    try {
        return QString::fromStdString(manduo::application::readShotAnalysis(session_->store(), rreq).dump());
    } catch (const std::exception& e) {
        qWarning()<<"[MANDUO_ANALYSIS]"<<e.what();
        return QStringLiteral(R"({"ok":false,"message":"请重新打开项目后重试"})");
    }
#else
    Q_UNUSED(analysisRef); Q_UNUSED(revision); Q_UNUSED(view); Q_UNUSED(cursor); Q_UNUSED(limit);
    return QStringLiteral("{\"ok\":false,\"code\":\"media_unavailable\"}");
#endif
}

QString Backend::reviseShotAnalysisJson(const QString& reqJson) {
    if (!session_) return QStringLiteral("{\"ok\":false,\"code\":\"no_project\"}");
#ifdef MANDUO_HAS_MEDIA
    try {
        auto j = nlohmann::json::parse(reqJson.toStdString());
        manduo::application::ShotAnalysisReviseRequest vreq;
        vreq.analysisRef = j.value("analysisRef", "");
        vreq.baseRevision = j.value("baseRevision", int64_t{1});
        vreq.requestId = j.value("requestId", "");
        if (j.contains("actions")) vreq.actions = j["actions"];
        return QString::fromStdString(manduo::application::reviseShotAnalysis(session_->store(), vreq).dump());
    } catch (const std::exception& e) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"code", "bad_request"}, {"message", e.what()}}).dump());
    }
#else
    Q_UNUSED(reqJson);
    return QStringLiteral("{\"ok\":false,\"code\":\"media_unavailable\"}");
#endif
}

QString Backend::exportShotFramesJson(const QString& reqJson) {
    if (!session_) return QStringLiteral("{\"ok\":false,\"code\":\"no_project\"}");
#ifdef MANDUO_HAS_MEDIA
    try {
        auto j = nlohmann::json::parse(reqJson.toStdString());
        manduo::application::ShotAnalysisExportFramesRequest ereq;
        ereq.analysisRef = j.value("analysisRef", "");
        ereq.revision = j.value("revision", int64_t{0});
        ereq.itemId = j.value("itemId", "");
        ereq.format = j.value("format", "png");
        ereq.maxWidth = j.value("maxWidth", 1280);
        if (j.contains("shotIds") && j["shotIds"].is_array()) for (const auto& s : j["shotIds"]) ereq.shotIds.push_back(s.get<std::string>());
        if (j.contains("roles") && j["roles"].is_array()) for (const auto& r : j["roles"]) ereq.roles.push_back(r.get<std::string>());
        if (j.contains("explicitFrames") && j["explicitFrames"].is_array()) for (const auto& f : j["explicitFrames"]) ereq.explicitFrames.push_back(f.get<int64_t>());
        if (j.contains("explicitTimesMs") && j["explicitTimesMs"].is_array()) for (const auto& t : j["explicitTimesMs"]) ereq.explicitTimesMs.push_back(t.get<double>());
        return QString::fromStdString(manduo::application::exportShotAnalysisFrames(session_->store(), ereq).dump());
    } catch (const std::exception& e) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"code", "bad_request"}, {"message", e.what()}}).dump());
    }
#else
    Q_UNUSED(reqJson);
    return QStringLiteral("{\"ok\":false,\"code\":\"media_unavailable\"}");
#endif
}

QString Backend::episodeContextListJson() const {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", true}, {"items", nlohmann::json::array()}}).dump());
    return QString::fromStdString(session_->store().listEpisodeContexts().dump());
}

QString Backend::episodeContextSectionJson(const QString& contextId, const QString& section, const QString& cursor, int limit) const {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "no_project"}}}}).dump());
    return QString::fromStdString(session_->store().readEpisodeContextSection(
        contextId.toStdString(), section.toStdString(), cursor.toStdString(), limit).dump());
}

QString Backend::assetDetailJson(const QString& assetVersionId, bool includeAnalysis) const {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "no_project"}}}}).dump());
    return QString::fromStdString(session_->store().getAssetDetail(assetVersionId.toStdString(), includeAnalysis).dump());
}

QString Backend::saveAssetEditorNotes(const QString& assetVersionId, int expectedRevision, const QString& editorNotes) {
    if (!session_) return QString::fromStdString(nlohmann::json({{"ok", false}, {"errorCode", "no_project"}, {"message", "未打开工程"}}).dump());
    const auto r = session_->store().updateAssetEditorNotes(
        assetVersionId.toStdString(), expectedRevision, editorNotes.toStdString(), "user");
    nlohmann::json out = {{"ok", r.ok}, {"conflict", r.conflict}, {"changed", r.changed},
                          {"revision", r.revision}, {"editorNotes", r.editorNotes}};
    if (!r.errorCode.empty()) out["errorCode"] = r.errorCode;
    if (!r.message.empty()) out["message"] = r.message;
    if (r.ok && r.changed) emit projectChanged();
    return QString::fromStdString(out.dump());
}

bool Backend::copyPlainText(const QString& text) const {
    if (text.isEmpty()) return false;
    if (auto* cb = QGuiApplication::clipboard()) {
        cb->setText(text);
        return true;
    }
    return false;
}

QString Backend::selectedClipJson() const {
    if (!session_ || selectedClipId_.isEmpty()) return QStringLiteral("{}");
    const auto ids = session_->store().sequenceIds();
    if (ids.empty()) return QStringLiteral("{}");
    viewSequence();
    const auto entry=stripClips_.find(selectedClipId_.toStdString());
    const auto* clip=entry==stripClips_.end()?nullptr:entry->second;
    if (!clip) return QStringLiteral("{}");
    return QString::fromStdString(manduo::toJson(*clip).dump());
}

void Backend::refresh(const QString& status) {
    status_ = status;
    emit projectChanged();
    emit selectionChanged();
}

#ifdef MANDUO_HAS_MEDIA
struct Backend::ScrubGraph {
    manduo::Sequence sequence;
    manduo::media::MediaInputs paths,originals;
    int64_t length = 0;
    std::vector<manduo::HalfOpenRange> videoRanges;
    QImage black;

    const manduo::HalfOpenRange* pictureRangeAt(int frame) const {
        const auto next = std::upper_bound(videoRanges.begin(), videoRanges.end(), frame,
            [](int position, const auto& range) { return position < range.begin; });
        if (next == videoRanges.begin() || frame >= std::prev(next)->end) return nullptr;
        return &*std::prev(next);
    }
    std::unique_ptr<manduo::media::Engine> engine;
    bool programReady = false;
    int64_t windowBegin=0,windowEnd=0;
    // A scrub requests one picture, so only clips covering the cursor can
    // contribute. Retain all video layers, source offsets and absolute times.
    // Audio playback and export continue to use the full immutable graph.
    void preparePicture(int frame) {
        if (programReady && frame>=windowBegin && frame<windowEnd) return;
        windowBegin=0;windowEnd=length;
        auto picture=sequence;
        picture.audioTracks.clear();
        for (auto& track:picture.videoTracks) {
            std::erase_if(track.clips,[&](const auto& clip) {
                if (!clip.enabled || track.hidden) return true;
                auto a=clip.timeline.begin,b=clip.timeline.end;
                if (b<=frame) {windowBegin=std::max(windowBegin,b);return true;}
                if (a>frame) {windowEnd=std::min(windowEnd,a);return true;}
                windowBegin=std::max(windowBegin,a);
                windowEnd=std::min(windowEnd,b);
                return false;
            });
        }
        engine->setMediaInputs(paths);
        engine->setMinFrames(length);
        // A caption over a gap needs the continuous black bed from the full
        // project. An empty media graph is intentionally invalid for export.
        const bool hasPicture=std::any_of(picture.videoTracks.begin(),picture.videoTracks.end(),
            [](const auto& track){return !track.clips.empty();});
        programReady=engine->buildGraph(hasPicture?picture:sequence);
    }
};
#endif

void Backend::rebuildEngine(bool deferProgram) {
    if (playing_) pause();
#ifdef MANDUO_HAS_MEDIA
    try {
    deferProgram = deferProgram && session_ && media_ && media_->ok();
    ++scrubContext_;
    pendingProgramScrub_ = pendingSourceScrub_ = false;
    scrubGraph_.reset();
    programGraphReady_ = false;
    programBuildPending_ = false;
    if (!deferProgram) {
        framesReady_ = false;
        programUrl_.clear();
        sourceUrl_.clear();
        programFrame_ = {};
        programBlank_ = false;
        sourceFrame_ = {};
        media_.reset();
        sourceMedia_.clear();
    }
    if (!session_) {
        emit framesChanged();
        return;
    }
    if (!media_) media_ = std::make_unique<manduo::media::Engine>();
    if (!media_->ok()) {
        refresh(QString::fromStdString(media_->error()));
        emit framesChanged();
        return;
    }
    auto& store = session_->store();
    const auto ids = store.sequenceIds();
    if (ids.empty()) {
        emit framesChanged();
        return;
    }
    auto seq = viewSequence();
    manduo::media::MediaInputs map;
    auto add = [&](const manduo::Track& track) {
        for (const auto& clip : track.clips) {
            if (map.contains(clip.assetVersionId)) continue;
            if (auto rec = store.getAsset(clip.assetVersionId)) {
                if (rec->originalPath && !rec->originalPath->empty()) {
                    map[clip.assetVersionId] = {manduo::pathFromUtf8(*rec->originalPath),rec->kindName(),!rec->kind || rec->hasAudio};
                    if (sourceMedia_.empty() && track.kind == manduo::TrackKind::Video)
                        sourceMedia_ = manduo::pathFromUtf8(*rec->originalPath);
                }
            }
        }
    };
    for (const auto& t : seq.videoTracks) add(t);
    for (const auto& t : seq.audioTracks) add(t);
    if (selectedAssetId_.isEmpty() && sourceMedia_.empty()) {
        manduo::project::SearchQuery candidates;
        candidates.scope="current";
        candidates.limit=32;
        for (const auto& item : store.search(candidates)) {
            auto record=store.getAsset(item.assetVersionId);
            if (!record || !record->originalPath ||
                !QFileInfo(QString::fromStdString(*record->originalPath)).isFile()) continue;
            selectedAssetId_=QString::fromStdString(item.assetVersionId);
            emit selectionChanged();
            break;
        }
    }
    if (!selectedAssetId_.isEmpty()) {
        if (auto rec = store.getAsset(selectedAssetId_.toStdString())) {
            if (rec->originalPath && !rec->originalPath->empty()) sourceMedia_ = manduo::pathFromUtf8(*rec->originalPath);
        }
    }
    int64_t maxFrames = 0;
    for (const auto& t : seq.videoTracks)
        for (const auto& c : t.clips) if (c.enabled) maxFrames = std::max(maxFrames, c.timeline.end);
    for (const auto& t : seq.audioTracks)
        for (const auto& c : t.clips) if (c.enabled) maxFrames = std::max(maxFrames, c.timeline.end);
    scrubGraph_ = std::make_shared<ScrubGraph>();
    scrubGraph_->sequence = std::move(seq);
    scrubGraph_->originals = map;
    for (auto& [id,input]:map) {
        const auto proxy=programProxies_.find(id);
        if (proxy==programProxies_.end()) continue;
        const auto rec=store.getAsset(id);
        if (rec && rec->sha256==proxy->second.sourceHash && std::filesystem::is_regular_file(proxy->second.file))
            input.proxy=proxy->second;
        else {
            programProxies_.erase(proxy);
            if (selectedAssetId_.toStdString()==id) proxyFile_.clear();
            refresh("代理或素材版本已变更，已切回原片，请重建代理");
            emit proxyChanged();
        }
    }
    scrubGraph_->paths = std::move(map);
    scrubGraph_->length = maxFrames;
    programLength_ = int(std::min<int64_t>(INT_MAX,maxFrames));
    if (programOut_>programLength_) {
        programOut_=programLength_;
        if (programIn_>=programOut_) programIn_=programOut_=monitor_[1].loop=0;
        emit marksChanged();
    }
    auto& ranges = scrubGraph_->videoRanges;
    for (const auto& track : scrubGraph_->sequence.videoTracks) {
        for (const auto& clip : track.clips) {
            if (!track.hidden && clip.enabled) ranges.push_back(clip.timeline);
        }
    }
    for (const auto& cue:scrubGraph_->sequence.captions)
        if (cue.visible && cue.begin<maxFrames) ranges.push_back({cue.begin,std::min(cue.end,maxFrames)});
    std::sort(ranges.begin(), ranges.end(),
        [](const auto& left, const auto& right) { return left.begin < right.begin; });
    size_t merged = 0;
    for (const auto range : ranges) {
        if (merged > 0 && range.begin <= ranges[merged - 1].end)
            ranges[merged - 1].end = std::max(ranges[merged - 1].end, range.end);
        else
            ranges[merged++] = range;
    }
    ranges.resize(merged);
    programBuildPending_ = true;
    if (deferProgram) {
        if (!scrubGraph_->pictureRangeAt(playhead_) && !programBlank_) {
            publishMonitorFrame(true, blankProgramFrame());
            programBlank_ = framesReady_ = !programFrame_.isNull();
            emit framesChanged();
        }
        buildPendingProgram();
        return;
    }
    ensureProgramGraph();
    updateSourceLength();
    // An empty program has nothing to play. Arm the source without autoplay.
    if (!playing_ && !programLength_ && sourceLength_ > 0 && !selectedAssetId_.isEmpty())
        activateMonitor(QStringLiteral("source"));
    const bool hasTimelineClips = maxFrames > 0 || std::any_of(scrubGraph_->sequence.audioTracks.begin(), scrubGraph_->sequence.audioTracks.end(),
        [](const auto& track) { return !track.clips.empty(); });
    if (!programGraphReady_ && hasTimelineClips)
        refresh(QString::fromStdString(media_->error()));
    pullFrames();
    } catch (const std::exception& ex) {
        framesReady_ = false;
        refresh(QStringLiteral("Media engine error: %1").arg(QString::fromUtf8(ex.what())));
        emit framesChanged();
    }
#else
    Q_UNUSED(deferProgram);
    framesReady_ = false;
    emit framesChanged();
#endif
}

#ifdef MANDUO_HAS_MEDIA
void Backend::ensureProgramGraph() {
    if (!programBuildPending_ || !scrubGraph_ || !media_) return;
    programBuildPending_ = false;
    media_->setMediaInputs(scrubGraph_->paths);
    media_->setMinFrames(scrubGraph_->length);
    programGraphReady_ = media_->buildGraph(scrubGraph_->sequence);
}

void Backend::buildPendingProgram() {
    if (programBuildRunning_ || !programBuildPending_ || !scrubGraph_) return;
    struct Prepared {
        std::unique_ptr<manduo::media::Engine> engine;
        bool ready = false;
        QImage frame;
        QImage sourceFrame;
    };
    const auto graph = scrubGraph_;
    const auto frame = playhead_;
    const auto source = sourceMedia_;
    const auto sourcePosition = sourcePlayhead_;
    const auto sourceUrl = sourceUrl_;
    programBuildRunning_ = true;
    auto* watcher = new QFutureWatcher<std::shared_ptr<Prepared>>(this);
    connect(watcher, &QFutureWatcher<std::shared_ptr<Prepared>>::finished, this, [=, this] {
        const auto prepared = watcher->result();
        watcher->deleteLater();
        programBuildRunning_ = false;
        if (graph == scrubGraph_ && programBuildPending_) {
            programBuildPending_ = false;
            if (prepared->engine && prepared->engine->ok()) media_ = std::move(prepared->engine);
            programGraphReady_ = prepared->ready;
            if (playhead_ == frame) {
                const bool blank = !graph->pictureRangeAt(frame);
                publishMonitorFrame(true, blank ? blankProgramFrame() : prepared->frame);
                programBlank_ = blank;
                framesReady_ = !programFrame_.isNull();
            }
            if (proxyFile_.isEmpty() && source == sourceMedia_ && sourcePosition == sourcePlayhead_ && sourceUrl == sourceUrl_
                && !prepared->sourceFrame.isNull())
                publishMonitorFrame(false, prepared->sourceFrame);
            emit framesChanged();
        }
        buildPendingProgram();
    });
    watcher->setFuture(QtConcurrent::run([graph, frame, source, sourcePosition, rate=sourceRate_] {
        auto prepared = std::make_shared<Prepared>();
        try {
            prepared->engine = std::make_unique<manduo::media::Engine>();
            prepared->engine->setMediaInputs(graph->paths);
            prepared->engine->setMinFrames(graph->length);
            prepared->ready = prepared->engine->buildGraph(graph->sequence);
            int width = 0, height = 0;
            std::vector<uint8_t> rgb;
            if (prepared->ready && graph->pictureRangeAt(frame)
                && prepared->engine->getFrameRgb(frame, width, height, rgb))
                prepared->frame = rgbToImage(width, height, rgb);
            if (!source.empty() && prepared->engine->getMediaFrameRgb(source, sourcePosition, width, height, rgb, 0, 0, rate))
                prepared->sourceFrame = rgbToImage(width, height, rgb);
        } catch (const std::exception&) {
            prepared->ready = false;
        }
        return prepared;
    }));
}
#endif

void Backend::publishMonitorFrame(bool program, QImage frame) {
    auto& image = program ? programFrame_ : sourceFrame_;
    auto& url = program ? programUrl_ : sourceUrl_;
    image = std::move(frame);
    url = image.isNull() ? QString{} : QStringLiteral("image://monitor/%1/%2")
        .arg(program ? QStringLiteral("program") : QStringLiteral("source"))
        .arg(++monitorFrameRevision_);
}

QImage Backend::blankProgramFrame() {
#ifdef MANDUO_HAS_MEDIA
    if (scrubGraph_) {
        const auto& seq = scrubGraph_->sequence;
        auto& black = scrubGraph_->black;
        if (black.isNull()) {
            black = QImage(seq.width, seq.height, QImage::Format_RGB888);
            black.fill(Qt::black);
        }
        return black;
    }
#endif
    return {};
}

void Backend::pullFrames(bool playback) {
#ifdef MANDUO_HAS_MEDIA
    ++scrubContext_;
    pendingProgramScrub_ = pendingSourceScrub_ = false;
    try {
    if (!media_ || !media_->ok()) {
        framesReady_ = false;
        emit framesChanged();
        return;
    }
    ensureProgramGraph();
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;
    // During transport only the active monitor advances. Reopening the stationary
    // source (especially a waveform on disk) here can block the device clock.
    if (!playback || activeMonitor_ == "program") {
    const bool blank = scrubGraph_ && !scrubGraph_->pictureRangeAt(playhead_);
    programFrame_ = blank ? blankProgramFrame() : QImage{};
    programBlank_ = blank;
    if (!blank && programGraphReady_ && media_->getFrameRgb(playhead_, w, h, rgb, playback ? 960 : 0))
        programFrame_ = rgbToImage(w, h, rgb);
    publishMonitorFrame(true, programFrame_);
    }
    if (!playback || (activeMonitor_ == "source" && selectedMediaKind()!="audio")) {
    if (selectedMediaKind()=="audio") {
        if (audioDemand_!=selectedAssetId_) {
            requestThumb(audioDemand_,false);
            audioDemand_=selectedAssetId_;
            requestThumb(audioDemand_,true);
        }
        const auto audio=session_->store().getAsset(selectedAssetId_.toStdString());
        const auto url=audio?cachedThumbUrl(*audio):QString{};
        sourceFrame_=url.isEmpty()?QImage{}:QImage(QUrl(url).toLocalFile());
    } else if (!proxyFile_.isEmpty()) {
        sourceFrame_=proxyFrame(proxyFile_,sourcePlayhead_);
        if (sourceFrame_.isNull()) refresh("代理帧损坏，请重建代理或切回原片");
    } else if (!sourceMedia_.empty() && media_->getMediaFrameRgb(sourceMedia_, sourcePlayhead_, w, h, rgb, 0, 0, sourceRate_)) {
        sourceFrame_ = rgbToImage(w, h, rgb);
    } else {
        sourceFrame_ = blankProgramFrame();
    }
    if (sourceFrame_.isNull()) sourceFrame_ = blankProgramFrame();
    publishMonitorFrame(false, sourceFrame_);
    }
    framesReady_ = !programFrame_.isNull();
    emit framesChanged();
    } catch (const std::exception& ex) {
        framesReady_ = false;
        programBlank_ = false;
        publishMonitorFrame(true, {});
        refresh(QStringLiteral("Preview error: %1").arg(QString::fromUtf8(ex.what())));
        emit framesChanged();
    }
#endif
}

bool Backend::grabEvidence(int frame, const QString& programPpm, const QString& sourcePpm) {
#ifdef MANDUO_HAS_MEDIA
    setPlayhead(frame);
    pullFrames();
    const bool okP = writePpm(programPpm, programFrame_);
    const bool okS = writePpm(sourcePpm, sourceFrame_);
    return okP && okS && framesReady_;
#else
    (void)frame;
    (void)programPpm;
    (void)sourcePpm;
    return false;
#endif
}

static QString canvasProjectsPath() {
    const auto storage = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return storage.isEmpty() ? QString() : QDir(storage).filePath("projects");
}

static bool isCanvasProjectId(const QString& id) {
    static const QRegularExpression validId(QStringLiteral("^[a-f0-9]{64}$"));
    return validId.match(id).hasMatch();
}

void Backend::activateProject(std::shared_ptr<manduo::application::Session> next, std::shared_ptr<QLockFile> lease) {
    const auto incoming = QString::fromStdString(manduo::pathToUtf8(next->root()));
    const auto key = manduo::library::managedKey(incoming);
    if (!key.isEmpty() && !lease)
        lease = sameProjectDir(projectPath(),incoming) && libraryLease_ ? libraryLease_ : manduo::library::acquire(key);
    endTimelineGesture();
    endThumbBatch();
    invalidateNames();
    stripRevision_=-1;
    stripClips_.clear();
    requestThumb(audioDemand_,false);
    audioDemand_.clear();
    cancelRecognition();
    endVoice(false);
    priorVoice_.clear();
    cancelRangeEdit();
    cancelProcessing();
    QString clipId;
    QString assetId;
    const auto ids = next->store().sequenceIds();
    if (!ids.empty()) {
        const auto seq = next->store().loadSequence(ids.front());
        for (const auto& track : seq.videoTracks) {
            if (track.clips.empty()) continue;
            clipId = QString::fromStdString(track.clips.front().clipId);
            assetId = QString::fromStdString(track.clips.front().assetVersionId);
            break;
        }
    }
    if (!ids.empty() && assetId.isEmpty()) {
        const auto seq = next->store().loadSequence(ids.front());
        for (const auto& track : seq.audioTracks) {
            if (track.clips.empty()) continue;
            clipId = QString::fromStdString(track.clips.front().clipId);
            assetId = QString::fromStdString(track.clips.front().assetVersionId);
            break;
        }
    }
    const auto path = QDir(QString::fromStdString(manduo::pathToUtf8(next->root())));
    const auto storage = canvasProjectsPath();
    const bool canvasProject = !storage.isEmpty() && path.absolutePath() == QDir(storage).filePath(path.dirName())
        && isCanvasProjectId(path.dirName());
    const auto name = canvasProject ? QString::fromStdString(next->store().projectName()) : QStringLiteral("未选画布");

    pause();
    cancelImport();
    indexedSource_.clear();
    ++indexRequest_;
    for(const auto& token : std::as_const(toolTokens_)) token->store(true);
    session_ = std::move(next);
    libraryLease_ = std::move(lease);
    lastRecoveryRevision_=-1;
    lastRecoveryEdits_=-1;
    agentMonitor_.setSession(session_);
    canvasName_ = name;
    {
        if (key.isEmpty() || !isCanvasProjectId(key)) {
            liveCanvasId_.clear();
            liveCanvasName_.clear();
            savedCanvasRevision_ = -1;
            savedCanvasMediaEdits_ = 0;
            canvasMediaEdits_ = 0;
            pendingCanvas_ = {};
        } else {
            liveCanvasId_ = key;
            liveCanvasName_ = canvasName_ = QString::fromStdString(session_->store().projectName());
            savedCanvasRevision_ = revision();
            savedCanvasMediaEdits_ = canvasMediaEdits_ = 0;
            appliedContentFingerprint_.clear();
            appliedGraphFingerprint_.clear();
        }
    }
    clearProxySelection();
#ifdef MANDUO_HAS_MEDIA
    programProxies_.clear();
#endif
    sourceLength_ = programLength_ = 0;
    programIn_=programOut_=monitor_[1].loop=0;
    marked_ = false;
    monitor_[0].loop = 0;
    playhead_ = sourcePlayhead_ = markIn_ = markOut_ = 0;
    clipboard_.clear();
    selectedClips_.clear();
    if (!clipId.isEmpty()) selectedClips_.append(clipId);
    selectedClipId_ = clipId;
    selectedAssetId_ = assetId;
    activateMonitor(QStringLiteral("program"));
    programUrl_.clear();
    sourceUrl_.clear();
    rebuildEngine();
    emit playheadChanged();
    emit sourcePlayheadChanged();
    emit marksChanged();
    refresh(QStringLiteral("就绪"));
}

bool Backend::createProject(const QString& path, const QString& id, const QString& name,int width,int height,int num,int den) {
    try {
        activateProject(manduo::application::SessionRegistry::instance().create(
            manduo::pathFromUtf8(path.toStdString()), id.toStdString(), name.toStdString(), manduo::Rational{num,den},width,height));
        return true;
    } catch (const std::exception& ex) {
        refresh(mapProjectError(QString::fromUtf8(ex.what())));
        return false;
    }
}

void Backend::requestMotion(int token,const QString& request) {
#ifdef MANDUO_HAS_MEDIA
    if (session_) {
        auto session = session_;
        auto watcher = new QFutureWatcher<QString>(this);
        connect(watcher,&QFutureWatcher<QString>::finished,this,[this,session,watcher,token] {
            watcher->deleteLater();
            const auto result = QJsonDocument::fromJson(watcher->result().toUtf8()).object();
            if (session_ == session && result.value("timelineChanged").toBool()) {
                refresh(QStringLiteral("已添加动态模板"));
                rebuildEngine();
            }
            emit motionFinished(token,session_ == session ? watcher->result()
                : QStringLiteral(R"({"ok":false,"code":"motion_project_changed"})"));
        });
        watcher->setFuture(QtConcurrent::run([session,request] {
            const auto input = nlohmann::json::parse(request.toStdString(),nullptr,false);
            return QString::fromStdString(manduo::MotionProjectClient::request(session->store(),input).dump());
        }));
        return;
    }
#endif
    emit motionFinished(token,QStringLiteral(R"({"ok":false,"code":"motion_no_project"})"));
}

bool Backend::openProject(const QString& path) {
    try {
        activateProject(manduo::application::SessionRegistry::instance().openExisting(
            manduo::pathFromUtf8(path.toStdString())));
        return true;
    } catch (const std::exception& ex) {
        refresh(mapProjectError(QString::fromUtf8(ex.what())));
        return false;
    }
}

QString Backend::search(const QString& text) const {
    QJsonArray arr;
    if (!session_) return QStringLiteral("[]");
    manduo::project::SearchQuery q;
    q.text = text.toStdString();
    for (const auto& hit : session_->store().search(q)) {
        QJsonObject o;
        o.insert("assetVersionId", QString::fromStdString(hit.assetVersionId));
        o.insert("alias", QString::fromStdString(hit.alias));
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

static QString projectWriteFailure(const manduo::project::SqliteError& e) {
    if ((e.code & 255) == SQLITE_FULL)
        return QStringLiteral("工程空间不足，请释放磁盘空间后重试");
    return QStringLiteral("无法写入工程，请检查目录权限和磁盘连接后重试");
}

bool Backend::undo() {
    if (!session_) return false;
    manduo::CommitResult result;
    try {
        result = session_->store().undo({}, newClipId("ui-undo"));
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    invalidateNames();
    refresh(result.ok ? QStringLiteral("已撤销") : QStringLiteral("没有可撤销的操作"));
    if (result.ok) rebuildEngine();
    return result.ok;
}

bool Backend::redo() {
    if (!session_) return false;
    manduo::CommitResult result;
    try {
        result = session_->store().redo({}, newClipId("ui-redo"));
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    invalidateNames();
    refresh(result.ok ? QStringLiteral("已重做") : QStringLiteral("没有可重做的操作"));
    if (result.ok) rebuildEngine();
    return result.ok;
}

void Backend::togglePlay() {
    if (playing_ || shuttleRate_ != 0) {
        pause();
        return;
    }
    shuttleRate_ = 1;
    applyShuttleTimer();
}

void Backend::pause() {
    shuttleRate_ = 0;
    applyShuttleTimer();
}

void Backend::stop() {
    shuttleRate_ = 0;
    applyShuttleTimer();
}

QStringList Backend::outputDevices() const {
    QStringList devices;
#ifdef MANDUO_HAS_MEDIA
    for (const auto& device : manduo::media::Engine::outputDevices())
        devices.append(QString::fromStdString(device));
#endif
    return devices;
}

void Backend::selectOutputDevice(const QString& name) {
    outputDevice_ = name;
    emit outputDeviceChanged();
    if (playing_) applyShuttleTimer();
}

void Backend::monitorOptions(bool program, int loop, int volume, bool muted) {
    if (loop==2 && (program ? programOut_<=programIn_ : !marked_)) loop=0;
    auto& option = monitor_[program];
    bool restart = option.loop != loop;
    option = {loop, std::clamp(volume, 0, 100), muted};
    if (!playing_ || program != (activeMonitor_ == "program")) return;
    if (restart) applyShuttleTimer();
#ifdef MANDUO_HAS_MEDIA
    else if (listener_) listener_->setListenVolume(option.level());
#endif
}

bool Backend::markProgram(bool out) {
    if (playhead_<0 || playhead_>=programLength_) return false;
    if (out) {
        programOut_=playhead_+1;
        if (programIn_>=programOut_) programIn_=0;
    } else {
        programIn_=playhead_;
        if (programOut_<=programIn_) programOut_=programLength_;
    }
    emit marksChanged();
    if (playing_ && activeMonitor_=="program" && monitor_[1].loop==2) applyShuttleTimer();
    return true;
}

void Backend::clearProgramMarks() {
    programIn_=programOut_=0;
    if (monitor_[1].loop==2) {
        monitor_[1].loop=0;
        if (playing_ && activeMonitor_=="program") applyShuttleTimer();
    }
    emit marksChanged();
}

void Backend::clearMarks() {
    marked_ = false;
    if (monitor_[0].loop==2) monitor_[0].loop=0;
    markIn_ = 0;
    markOut_ = sourceLength_;
    emit marksChanged();
    if (playing_ && activeMonitor_=="source") applyShuttleTimer();
}

void Backend::applyShuttleTimer() {
    auditionTimer_.stop();
    playTimer_.stop();
#ifdef MANDUO_HAS_MEDIA
    if (media_) media_->stopPreview();
    listener_.reset();
    busPeak_=0;busLufs_=-200;
    peaks_[0] = peaks_[1] = 0;
    emit levelsChanged();
#endif
    const bool program = activeMonitor_ == "program";
    auto& pos = program ? playhead_ : sourcePlayhead_;
    const auto& option = monitor_[program];
    const int first=program ? programIn_ : markIn_;
    const int last=program ? programOut_ : markOut_;
    const int duration=program ? programLength_ : sourceLength_;
    const bool range=option.loop==2 && last>first && first<duration;
    clockBegin_=range ? first : 0;
    clockEnd_=range ? std::min(last,duration) : duration;
    if (!session_ || !shuttleRate_ || clockEnd_ <= clockBegin_) {
        playing_ = false;
        shuttleRate_ = 0;
        emit playingChanged();
        return;
    }
    if (shuttleRate_<0 && pos==clockBegin_ && !option.loop) {
        shuttleRate_=0;
        playing_=false;
        emit playingChanged();
        return;
    }
    if (pos < clockBegin_ || pos >= clockEnd_ || (shuttleRate_ > 0 && pos == clockEnd_-1)
        || (shuttleRate_ < 0 && pos == clockBegin_)) {
        pos = shuttleRate_ > 0 ? clockBegin_ : clockEnd_-1;
        if (program) emit playheadChanged(); else emit sourcePlayheadChanged();
        pullFrames();
    }
    auto& store = session_->store();
    clockFps_ = program ? double(store.frameRateNum()) / store.frameRateDen() : sourceFps();
    clockStart_ = pos;
    playedSamples_ = 0;
#ifdef MANDUO_HAS_MEDIA
    if (shuttleRate_ == 1 && scrubGraph_ && (program || (!sourceMedia_.empty() && selectedMediaKind()!="image"))) {
        if (program && !scrubGraph_->videoRanges.empty()) {
            ensureProgramGraph();
            if (programGraphReady_) media_->startPreview(pos+1,clockEnd_,960);
        }
        auto engine = std::make_unique<manduo::media::Engine>();
        auto seq = scrubGraph_->sequence;
        if (program) engine->setMediaInputs(scrubGraph_->originals);
        else {
            seq.frameRate = sourceRate_;
            seq.videoTracks.clear();
            seq.audioTracks.clear();
            manduo::Track audio;
            audio.trackId = "A1";
            audio.kind = manduo::TrackKind::Audio;
            audio.clips.push_back({"source","input","A1",{0,clockEnd_},sourceFromFrames(0,seq.frameRate),
                                   sourceFromFrames(clockEnd_,seq.frameRate)});
            seq.audioTracks.push_back(audio);
            engine->setMediaInputs({{"input",{sourceMedia_,"audio",true}}});
        }
        if (engine->ok() && engine->buildGraph(seq) && engine->listen(pos, clockBegin_, clockEnd_, option.loop != 0, option.level(), outputDevice_.toStdString()))
            listener_ = std::move(engine);
        else refresh(QStringLiteral("无法监听，请在「更多播放选项 → 音频输出」中选择设备"));
    }
#endif
    clock_.restart();
    playing_ = true;
    playTimer_.start(4);
    emit playingChanged();
}

qint64 Backend::deviceSamples() const {
#ifdef MANDUO_HAS_MEDIA
    if (listener_) return listener_->listenSamples();
#endif
    return -1;
}

qint64 Backend::lastPulse() const {
#ifdef MANDUO_HAS_MEDIA
    if (listener_) return listener_->lastPulse();
#endif
    return -1;
}

void Backend::tickPlayback() {
    if (!playing_) return;
    const bool program = activeMonitor_ == "program";
    auto& pos = program ? playhead_ : sourcePlayhead_;
    qint64 next = clockStart_ + qint64(clock_.elapsed() * clockFps_ * std::abs(shuttleRate_) / 1000.) * (shuttleRate_ > 0 ? 1 : -1);
#ifdef MANDUO_HAS_MEDIA
    if (listener_) {
        const auto samples = listener_->listenSamples();
        if (samples >= 0) {
            playedSamples_ = samples;
            // A callback ending exactly on a boundary has not read the next frame yet.
            const auto span = std::llround((clockEnd_-clockStart_) * 48000. / clockFps_);
            next = !monitor_[program].loop && samples>=span ? clockEnd_ :
                clockStart_ + qint64(std::max<qint64>(0,samples-1) * clockFps_ / 48000.);
            busPeak_=listener_->busPeak();busLufs_=listener_->momentaryLufs();
            for (int i=0;i<2;++i) peaks_[i] = listener_->listenPeak(i);
            emit levelsChanged();
        } else {
            listener_.reset();
            refresh(QStringLiteral("监听已中断，请在「更多播放选项 → 音频输出」中重选设备"));
            busPeak_=0;busLufs_=-200;
            peaks_[0] = peaks_[1] = 0;
            emit levelsChanged();
            clockStart_ = pos;
            clock_.restart();
            next = pos;
        }
    }
#endif
    const qint64 length = clockEnd_ - clockBegin_;
    if (monitor_[program].loop && length > 0)
        next = clockBegin_ + ((next - clockBegin_) % length + length) % length;
    const bool done = next >= clockEnd_ || next < clockBegin_;
    const int target = int(std::clamp<qint64>(next, clockBegin_, clockEnd_-1));
    if (pos != target) {
        pos = target;
        if (program) emit playheadChanged(); else emit sourcePlayheadChanged();
        pullFrames(true);
    }
    if (done) pause();
}

void Backend::pressJ() {
    if (shuttleRate_ > 0 || shuttleRate_ == 0) shuttleRate_ = -1;
    else if (shuttleRate_ == -1) shuttleRate_ = -2;
    else shuttleRate_ = -4;
    applyShuttleTimer();
}

void Backend::pressK() { pause(); }

void Backend::pressL() {
    if (shuttleRate_ < 0 || shuttleRate_ == 0) shuttleRate_ = 1;
    else if (shuttleRate_ == 1) shuttleRate_ = 2;
    else shuttleRate_ = 4;
    applyShuttleTimer();
}

void Backend::step(int frames) {
    if (playing_) pause();
    if (activeMonitor_ == "source") {
        sourcePlayhead_ = pts_.empty() ? std::clamp(sourcePlayhead_ + frames, 0, std::max(0, sourceLength_-1))
            : frameSlot(std::clamp(displayIndex(sourcePlayhead_)+frames,0,int(pts_.size())-2));
        emit sourcePlayheadChanged();
    } else {
        playhead_ = std::max(0, playhead_ + frames);
        emit playheadChanged();
    }
    pullFrames();
}

bool Backend::setMarker(int frame,const QString& name) {
    return commitOps({manduo::SetMarker{frame,name.trimmed().toStdString()}},"Marker");
}

void Backend::setPlayhead(int frame) {
    if (playing_) pause();
    playhead_ = std::max(0, frame);
    emit playheadChanged();
    pullFrames();
}

void Backend::setSourcePlayhead(int frame) {
    if (playing_) pause();
    sourcePlayhead_ = sourceLength_ > 0 ? std::clamp(frame, 0, sourceLength_-1) : std::max(0,frame);
    emit sourcePlayheadChanged();
    pullFrames();
}

void Backend::scrubMonitor(bool program, int frame, bool dragging) {
    if (playing_) pause();
    const int requested = program ? std::max(0,frame) : std::clamp(frame, 0, std::max(0, sourceLength_-1));
    auto& position = program ? playhead_ : sourcePlayhead_;
    bool finishedProgramDrag = false;
#ifdef MANDUO_HAS_MEDIA
    const auto* range = program && scrubGraph_ ? scrubGraph_->pictureRangeAt(requested) : nullptr;
    if (program) {
        finishedProgramDrag = programDragging_ && !dragging;
        const int direction = (requested > position) - (requested < position);
        const bool reversed = direction && programScrubDirection_ && direction != programScrubDirection_;
        const bool crossedGap = scrubGraph_ && range != scrubGraph_->pictureRangeAt(position);
        if (!programDragging_ || !dragging || reversed || crossedGap) ++programScrubEpoch_;
        if (direction || !dragging) programScrubDirection_ = dragging ? direction : 0;
        programDragging_ = dragging;
    }
#else
    Q_UNUSED(dragging);
#endif
    if (!program && selectedMediaKind()=="audio") {
        position = requested;
        emit sourcePlayheadChanged();
        return;
    }
    if (position == requested) {
        if (!finishedProgramDrag) return;
    } else {
        position = requested;
        if (program) emit playheadChanged();
        else emit sourcePlayheadChanged();
    }
#ifdef MANDUO_HAS_MEDIA
    auto& serial = program ? programScrubSerial_ : sourceScrubSerial_;
    ++serial;
    if (program && scrubGraph_ && !range) {
        pendingProgramScrub_ = false;
        if (!programBlank_) {
            publishMonitorFrame(true, blankProgramFrame());
            programBlank_ = framesReady_ = !programFrame_.isNull();
            emit framesChanged();
        }
        return;
    }
    (program ? pendingProgramScrub_ : pendingSourceScrub_) = true;
    renderPendingScrub();
#endif
}

#ifdef MANDUO_HAS_MEDIA
void Backend::renderPendingScrub() {
    if (scrubInFlight_ || !scrubGraph_ || (!pendingProgramScrub_ && !pendingSourceScrub_)) return;
    const bool program = pendingProgramScrub_ && (!pendingSourceScrub_ || activeMonitor_ == "program");
    (program ? pendingProgramScrub_ : pendingSourceScrub_) = false;
    const int frame = program ? playhead_ : sourcePlayhead_;
    const auto context = scrubContext_;
    const auto serial = program ? programScrubSerial_ : sourceScrubSerial_;
    const auto epoch = programScrubEpoch_;
    const int previewLimit = program && programDragging_ ? 960 : 0;
    scrubInFlight_ = true;
    auto* worker = new QFutureWatcher<QImage>(this);
    connect(worker, &QFutureWatcher<QImage>::finished, this, [this, worker, context, serial, epoch, program] {
        const auto image = worker->result();
        worker->deleteLater();
        scrubInFlight_ = false;
        const bool latest = serial == (program ? programScrubSerial_ : sourceScrubSerial_);
        // In order within a drag, show completed frames while decoding catches up.
        // A reversal, a gap, or release requires a frame from the new request.
        const bool progressing = program && programDragging_ && epoch == programScrubEpoch_;
        if (context == scrubContext_ && (latest || progressing)) {
            publishMonitorFrame(program, image);
            if (program) {
                programBlank_ = false;
                framesReady_ = !image.isNull();
            }
            emit framesChanged();
        }
        renderPendingScrub();
    });
    worker->setFuture(QtConcurrent::run([graph = scrubGraph_, source = sourceMedia_, program, frame, previewLimit, rate=sourceRate_,proxy=proxyFile_,randomAccess=largeCfr_]() -> QImage {
        try {
            if (!program && !proxy.isEmpty()) return proxyFrame(proxy,frame);
            if (!graph->engine) graph->engine = std::make_unique<manduo::media::Engine>();
            if (program) graph->preparePicture(frame);
            int width = 0, height = 0;
            std::vector<uint8_t> pixels;
            const bool decoded = program
                ? graph->programReady && graph->engine->getFrameRgb(frame, width, height, pixels, previewLimit)
                : !source.empty() && graph->engine->getMediaFrameRgb(source, frame, width, height, pixels, 0, 0, rate,randomAccess);
            return decoded ? rgbToImage(width, height, pixels) : QImage{};
        } catch (const std::exception&) {
            return {};
        }
    }));
}
#endif

void Backend::activateMonitor(const QString& which) {
    const QString w = (which == "source") ? QStringLiteral("source") : QStringLiteral("program");
    if (w == activeMonitor_) return;
    if (playing_) pause();
    activeMonitor_ = w;
    emit activeMonitorChanged();
}

void Backend::selectClip(const QString& clipId) {
    selectedClipId_=clipId;
    selectedClips_.clear();
    if (!clipId.isEmpty()) {
        selectedClips_<<clipId;
        lastSelectionSource_ = QStringLiteral("clip");
    }
    emit selectionChanged();
}

void Backend::chooseClip(const QString& id,bool toggle,bool extend) {
    if (!session_ || id.isEmpty()) return;
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    auto* hit=manduo::findClip(seq,id.toStdString());
    if (!hit) return;
    const auto* anchor=selectedClips_.empty()?nullptr:manduo::findClip(seq,selectedClips_.first().toStdString());
    if (extend && anchor) {
        selectRange({QString::fromStdString(hit->trackId),QString::fromStdString(anchor->trackId)},
                    int(std::min(anchor->timeline.begin,hit->timeline.begin)),
                    int(std::max(anchor->timeline.end,hit->timeline.end)),true);
        selectedClipId_=id;
    } else {
        bool remove=toggle && selectedClips_.contains(id);
        if (!toggle) selectedClips_.clear();
        for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*tracks)
            for (const auto& c:t.clips) {
                if (c.clipId!=hit->clipId && (!hit->groupId || c.groupId!=hit->groupId)) continue;
                const auto key=QString::fromStdString(c.clipId);
                selectedClips_.removeAll(key);
                if (!remove) selectedClips_<<key;
            }
        selectedClipId_=remove?selectedClips_.value(0):id;
    }
    emit selectionChanged();
}

void Backend::selectRange(const QStringList& tracks,int begin,int end,bool additive) {
    if (!session_) return;
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    if (!additive) selectedClips_.clear();
    for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows) {
        if (!tracks.empty() && !tracks.contains(QString::fromStdString(t.trackId))) continue;
        for (const auto& c:t.clips) if (c.timeline.end>begin && c.timeline.begin<end) {
            const auto key=QString::fromStdString(c.clipId);
            if (!selectedClips_.contains(key)) selectedClips_<<key;
        }
    }
    selectedClipId_=selectedClips_.value(0);
    emit selectionChanged();
}

bool Backend::selectionEdit(const QString& action,int begin,const QString& track) {
    if (!session_) return false;
    if (action=="selectAll") {selectRange({},0,INT_MAX,false);return true;}
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    const bool paste=action=="paste", move=action=="move";
    std::vector<manduo::Clip> clips;
    std::unordered_set<std::string> chosen,groups,links;
    if (paste) clips=clipboard_;
    else {
        for (const auto& key:selectedClips_)
            if (const auto* c=manduo::findClip(seq,key.toStdString())) chosen.insert(c->clipId);
        bool changed=true;
        while (changed) {
            changed=false;
            for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows)
                for (const auto& c:t.clips) {
                    if (!chosen.contains(c.clipId) && !(c.groupId && groups.contains(*c.groupId))
                        && !(c.linkGroupId && links.contains(*c.linkGroupId))) continue;
                    changed|=chosen.insert(c.clipId).second;
                    if (c.groupId) changed|=groups.insert(*c.groupId).second;
                    if (c.linkGroupId) changed|=links.insert(*c.linkGroupId).second;
                }
        }
        for (const auto* rows:{&seq.videoTracks,&seq.audioTracks}) for (const auto& t:*rows)
            for (const auto& c:t.clips) if (chosen.contains(c.clipId)) clips.push_back(c);
    }
    if (clips.empty()) {refresh(paste?QStringLiteral("请先复制片段"):QStringLiteral("请先选择片段"));return false;}
    if (action=="copy") {clipboard_=clips;refresh(QStringLiteral("已复制 %1 个片段").arg(clips.size()));return true;}
    std::vector<manduo::Command> ops;
    QStringList next;
    if (action=="cut" || action=="delete" || move)
        for (const auto& c:clips) ops.emplace_back(manduo::DeleteClip{c.clipId});
    if (action=="group" || action=="ungroup" || action=="relink") {
        if (action=="group" && clips.size()<2) return false;
        if (action=="relink" && (clips.size()!=2 || clips.front().assetVersionId!=clips.back().assetVersionId
            || clips.front().timeline!=clips.back().timeline || clips.front().sourceStart!=clips.back().sourceStart
            || clips.front().sourceEnd!=clips.back().sourceEnd
            || findTrack(seq,clips.front().trackId)->kind==findTrack(seq,clips.back().trackId)->kind)) {
            refresh(QStringLiteral("请选择来自同一版本、源区间和位置一致的画面和声音"));
            return false;
        }
        for (auto c:clips) {
            if (action=="group") c.groupId=newClipId("group");
            if (action=="ungroup") c.groupId.reset();
            if (action=="relink") {c.linkGroupId=newClipId("link");c.pictureOnly=false;}
            ops.emplace_back(manduo::SetClipMembership{c.clipId,c.groupId,c.linkGroupId,c.pictureOnly,c.enabled});
            next<<QString::fromStdString(c.clipId);
        }
    }
    if (paste || move || action=="duplicate") {
        int64_t first=INT64_MAX,last=0;
        for (const auto& c:clips) {first=std::min(first,c.timeline.begin);last=std::max(last,c.timeline.end);}
        const auto* anchor=manduo::findClip(seq,selectedClipId_.toStdString());
        if (move && !anchor) return false;
        const auto shift=move ? begin-anchor->timeline.begin : (paste ? playhead_:last)-first;
        if (first+shift<0 || last+shift>INT_MAX) {refresh(QStringLiteral("移动超出时间线范围"));return false;}
        const auto prefix=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        std::unordered_map<std::string,std::string> groupKeys,linkKeys;
        int serial=0;
        for (auto c:clips) {
            if (!move) {
                c.clipId=prefix+"-"+std::to_string(++serial);
                if (c.groupId) c.groupId=groupKeys.try_emplace(*c.groupId,c.clipId+"-g").first->second;
                if (c.linkGroupId) c.linkGroupId=linkKeys.try_emplace(*c.linkGroupId,c.clipId+"-l").first->second;
            } else if (!track.isEmpty() && c.trackId==anchor->trackId) {
                const auto* dest=findTrack(seq,track.toStdString());
                if (!dest || dest->kind!=findTrack(seq,c.trackId)->kind) return false;
                c.trackId=dest->trackId;
            }
            c.timeline.begin+=shift;
            c.timeline.end+=shift;
            ops.emplace_back(manduo::InsertClip{c.trackId,c.clipId,c.assetVersionId,c.timeline,c.sourceStart,c.sourceEnd,c.linkGroupId});
            if (c.transform!=manduo::Transform{}) ops.emplace_back(manduo::SetTransform{c.clipId,c.transform});
            if (c.audio!=manduo::AudioParams{}) ops.emplace_back(manduo::SetAudioParams{c.clipId,c.audio});
            ops.emplace_back(manduo::SetClipMembership{c.clipId,c.groupId,c.linkGroupId,c.pictureOnly,c.enabled});
            next<<QString::fromStdString(c.clipId);
        }
    }
    if (ops.empty()) return false;
    pause();
    if (!commitOps(std::move(ops),action,&seq)) return false;
    if (gestureCheck_ && gestureCheck_->preview) return true;
    if (action=="cut") clipboard_=clips;
    selectedClips_=next;
    if (!next.contains(selectedClipId_)) selectedClipId_=next.value(0);
    emit selectionChanged();
    return true;
}

QString Backend::proxyState() const {
    if (proxyTask_) return proxyTask_->load()==1?"paused":"building";
    return proxyFile_.isEmpty()?"original":"proxy";
}

void Backend::clearProxySelection() {
    if (proxyTask_) proxyTask_->store(-1);
    proxyTask_.reset();
    proxyFile_.clear();
    proxyKey_.clear();
    proxyCache_.clear();
    emit proxyChanged();
}

void Backend::proxyAction(const QString& action) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || sourceMedia_.empty() || selectedMediaKind()!="video" || sourceLength_<=0) return;
    if (action=="pause" || action=="resume") {
        if (proxyTask_) proxyTask_->store(action=="pause"?1:0);
        emit proxyChanged();
        return;
    }
    if (proxyTask_) {
        if (action!="cancel") return;
        proxyTask_->store(-1);
        proxyTask_.reset();
        emit proxyChanged();
        return;
    }
    const auto version=selectedAssetId_.toStdString();
    const auto metadata=proxyCache_+".json";
    if (action=="original" || action=="clear") {
        proxyFile_.clear();
        const bool rebuild=programProxies_.erase(version)>0;
        if (rebuild) rebuildEngine();
        else pullFrames();
        if (action=="clear" && ((QFileInfo::exists(proxyCache_) && !QFile::remove(proxyCache_)) ||
            (QFileInfo::exists(metadata) && !QFile::remove(metadata))))
            refresh("代理文件使用中，请稍后再清理");
        emit proxyChanged();
        return;
    }
    if (action!="build" && action!="use") return;
    auto token=std::make_shared<std::atomic<int>>(0);
    proxyTask_=token;
    emit proxyChanged();
    const auto file=sourceMedia_;
    const auto key=proxyKey_;
    const auto target=proxyCache_;
    const int limit=key.endsWith("|1920-v1")?1920:960;
    const auto count=sourceLength_;
    const auto rate=sourceRate_;
    auto* worker=new QFutureWatcher<QString>(this);
    connect(worker,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto err=worker->result();
        worker->deleteLater();
        if (token!=proxyTask_ || key!=proxyKey_) return;
        proxyTask_.reset();
        if (!err.isEmpty()) {
            proxyFile_.clear();
            if (programProxies_.erase(version)) rebuildEngine();
            refresh(err);
        } else {
            proxyFile_=target;
            programProxies_[version]={manduo::pathFromUtf8(target.toStdString()),key.section("|",-4,-4).toStdString(),rate,count};
            rebuildEngine();
        }
        emit proxyChanged();
    });
    worker->setFuture(QtConcurrent::run([=]()->QString {
        try {
            if (target.isEmpty() || count>10000000 || !QDir().mkpath(QFileInfo(target).absolutePath()))
                return "代理目录不可写或素材过长";
            const auto sha=manduo::project::sha256File(file);
            if (key.section("|",-4,-4)!=QString::fromStdString(sha)) return "素材内容已变更，请重新导入";
            manduo::media::Engine engine;
            const auto info=engine.probeMedia(file);
            auto identity=manduo::project::sourceIdentity(info,file);
            identity["version"]=version;
            identity["sourceHash"]=sha;
            identity["profile"]=key.section("|",-1).toStdString();
            identity["slotCount"]=count;
            // MDP1 slots use the original monitor's nominal display grid. Bind
            // the actual presentation boundaries as well for irregular streams.
            if (info.variable) {
                auto pts=manduo::media::presentationTimes(file,info);
                if (pts.size()<2) return "无法确认原片显示时间，请检查原片";
                identity["presentationTimes"]=std::move(pts);
            }
            const auto cache=manduo::pathFromUtf8(target.toStdString());
            if (action=="use") {
                QFile sidecar(metadata);
                if (!sidecar.open(QIODevice::ReadOnly) || !QFileInfo(target).isFile())
                    return "代理或原片对应表缺失，请重建代理";
                identity["cacheHash"]=manduo::project::sha256File(cache);
                if (nlohmann::json::parse(sidecar.readAll().toStdString(),nullptr,false)!=identity ||
                    proxyFrame(target,0).isNull() || proxyFrame(target,count-1).isNull())
                    return "代理损坏或原片不匹配，请重建代理";
                return {};
            }
            QSaveFile out(target);
            if (!out.open(QIODevice::WriteOnly) || out.write("MDP1",4)!=4) return "无法创建代理，请检查缓存目录";
            QDataStream stream(&out);
            stream<<qint32(count);
            QVector<qint64> offsets(count+1);
            if (!out.seek(8+8LL*(count+1))) return "无法写入代理索引";
            auto size=QSize(info.width,info.height);
            if (std::abs(info.rotation)%180==90) size.transpose();
            if (std::max(size.width(),size.height())>limit) size.scale(limit,limit,Qt::KeepAspectRatio);
            std::vector<uint8_t> rgb;
            int w=0,h=0;
            for (int i=0;i<count;++i) {
                while (token->load()==1) QThread::msleep(60);
                if (token->load()<0) return "已取消代理";
                if (!engine.getMediaFrameRgb(file,i,w,h,rgb,size.width(),size.height(),rate)) return QString("原片第 %1 帧不可读").arg(i);
                auto image=rgbToImage(w,h,rgb);
                if (std::max(w,h)>limit) image=image.scaled(limit,limit,Qt::KeepAspectRatio,Qt::SmoothTransformation);
                offsets[i]=out.pos();
                QByteArray bytes;
                QBuffer buffer(&bytes);
                buffer.open(QIODevice::WriteOnly);
                if (!image.save(&buffer,"JPEG",86) || out.write(bytes)!=bytes.size()) return "代理写入失败，请检查磁盘空间";
            }
            offsets[count]=out.pos();
            if (!out.seek(8)) return "无法写入代理索引";
            for (auto offset:offsets) stream<<offset;
            if (stream.status()!=QDataStream::Ok || token->load()<0 || manduo::project::sha256File(file)!=sha ||
                token->load()<0 || !out.commit()) return "代理未完成，请检查原片和缓存空间";
            identity["cacheHash"]=manduo::project::sha256File(cache);
            const auto data=QByteArray::fromStdString(identity.dump());
            QSaveFile sidecar(metadata);
            if (!sidecar.open(QIODevice::WriteOnly) || sidecar.write(data)!=data.size() ||
                token->load()<0 || !sidecar.commit()) return "代理对应表写入失败，请重建代理";
            return {};
        } catch (...) {return "代理生成失败，请检查原片是否可读";}
    }));
#else
    Q_UNUSED(action);
#endif
}

void Backend::selectAsset(const QString& assetVersionId) {
    if (playing_) pause();
    if (selectedAssetId_ != assetVersionId) {
        requestThumb(audioDemand_,false);
        audioDemand_.clear();
        clearProxySelection();
        sourcePlayhead_ = sourceLength_ = markIn_ = markOut_ = 0;
        emit sourcePlayheadChanged();
    }
    selectedAssetId_ = assetVersionId;
    if (!assetVersionId.isEmpty()) lastSelectionSource_ = QStringLiteral("asset");
#ifdef MANDUO_HAS_MEDIA
    sourceMedia_.clear();
    if (session_) {
        if (auto rec = session_->store().getAsset(assetVersionId.toStdString()); rec && rec->originalPath)
            sourceMedia_ = manduo::pathFromUtf8(*rec->originalPath);
        updateSourceLength();
        pullFrames();
    }
#endif
    emit selectionChanged();
}

void Backend::updateSourceLength() {
#ifdef MANDUO_HAS_MEDIA
    int frames = 0;
    if (session_ && media_ && !sourceMedia_.empty()) {
        auto& store = session_->store();
        auto rec = store.getAsset(selectedAssetId_.toStdString());
        const auto info = media_->probeMedia(sourceMedia_);
        sourceRate_ = info.fps;
        const auto hash=rec && rec->sha256?QString::fromStdString(*rec->sha256):QString{};
        const auto identity=selectedAssetId_+"|"+hash+"|"+QString::number(info.fps.num)+"/"+QString::number(info.fps.den)
            +"|"+QString::number(info.width)+"x"+QString::number(info.height)+(std::max(info.width,info.height)>1920?"|1920-v1":"|960-v1");
        if (identity!=proxyKey_) {
            clearProxySelection();
            proxyKey_=identity;
            const auto digest=QCryptographicHash::hash(identity.toUtf8(),QCryptographicHash::Sha256).toHex();
            proxyCache_=QDir(projectPath()).filePath("cache/proxy/"+QString::fromLatin1(digest)+".mdp");
            const auto active=programProxies_.find(selectedAssetId_.toStdString());
            if (active!=programProxies_.end() && active->second.sourceHash==hash.toStdString() &&
                active->second.file==manduo::pathFromUtf8(proxyCache_.toStdString())) proxyFile_=proxyCache_;
        }
        sourceTimeBase_ = info.timeBase;
        variable_ = info.variable;
        largeCfr_ = !info.variable && std::max(info.width,info.height)>=3840;
        const auto key = selectedAssetId_ + "|" + QString::fromStdString(manduo::pathToUtf8(sourceMedia_));
        if (indexedSource_ != key) {
            indexedSource_ = key;
            pts_.clear();
            const auto request = ++indexRequest_;
            if (variable_) {
                using IndexJob = QFutureWatcher<std::vector<int64_t>>;
                auto* job = new IndexJob(this);
                connect(job,&IndexJob::finished,this,[this,job,request] {
                    job->deleteLater();
                    if (request!=indexRequest_) return;
                    pts_ = job->result();
                    if (pts_.empty()) {
                        indexedSource_.clear();
                        refresh(QStringLiteral("无法建立画面索引，请重新选择素材"));
                    } else emit selectionChanged();
                });
                job->setFuture(QtConcurrent::run([file=sourceMedia_,info] {
                    try { return manduo::media::presentationTimes(file,info); }
                    catch (...) { return std::vector<int64_t>{}; }
                }));
            }
        }
        frames = info.frames;
        if (rec && rec->kind && info.still) frames = rec->frames(sourceRate_);
    }
    if (frames != sourceLength_) {
        sourceLength_ = frames;
        sourcePlayhead_ = std::clamp(sourcePlayhead_, 0, std::max(0, frames-1));
        clearMarks();
        emit sourcePlayheadChanged();
        emit selectionChanged();
    }
#endif
}

int Backend::displayIndex(int frame) const {
    if (pts_.empty()) return frame;
    const auto ticks = manduo::mulDivRound(frame,sourceRate_.den*sourceTimeBase_.den,sourceRate_.num*sourceTimeBase_.num);
    return std::clamp(int(std::upper_bound(pts_.begin(),pts_.end(),ticks)-pts_.begin())-1,0,int(pts_.size())-2);
}

int Backend::frameSlot(int index) const {
    if (pts_.empty()) return index;
    if (index>=int(pts_.size())-1) return sourceLength_;
    const auto pts = pts_[std::max(0,index)];
    return int(manduo::mulDivRound(pts,sourceTimeBase_.num*sourceRate_.num,sourceTimeBase_.den*sourceRate_.den));
}

manduo::SourceTime Backend::sourceBoundary(int frame, bool exclusive) const {
    if (pts_.empty()) return sourceFromFrames(frame,sourceRate_);
    const int i = exclusive ? displayIndex(frame-1)+1 : displayIndex(frame);
    return {pts_[i],sourceTimeBase_};
}

bool Backend::setMarkIn() {
    if (sourceLength_<=0) return false;
    marked_ = true;
    markIn_ = frameSlot(displayIndex(sourcePlayhead_));
    if (markOut_ <= markIn_) markOut_ = sourceLength_;
    emit marksChanged();
    if (playing_ && activeMonitor_=="source" && monitor_[0].loop==2) applyShuttleTimer();
    refresh(QStringLiteral("In mark at source frame %1").arg(markIn_));
    return true;
}

bool Backend::setMarkOut() {
    if (sourceLength_<=0) return false;
    marked_ = true;
    markOut_ = frameSlot(displayIndex(sourcePlayhead_)+1);
    if (markIn_ >= markOut_) markIn_ = 0;
    emit marksChanged();
    if (playing_ && activeMonitor_=="source" && monitor_[0].loop==2) applyShuttleTimer();
    refresh(QStringLiteral("Out mark at source frame %1").arg(markOut_));
    return true;
}

manduo::SourceTime Backend::sourceFromFrames(int64_t frames, const manduo::Rational& rate) const {
    manduo::SourceTime t;
    t.timeBase = manduo::Rational::reduced(rate.den, rate.num);
    t.pts = frames;
    return t;
}

manduo::SourceTime Backend::sourceAtFrame(const manduo::SourceTime& start, int64_t frames,
                                            const manduo::Rational& rate) const {
    manduo::SourceTime out = start;
    const int64_t mid = manduo::mulDivRound(frames, start.timeBase.den, start.timeBase.num);
    out.pts = start.pts + manduo::mulDivRound(mid, rate.den, rate.num);
    return out;
}

std::string Backend::newClipId(const std::string& prefix) const {
    const int rev = session_ ? static_cast<int>(session_->store().currentRevision()) : 0;
    return prefix + "-" + std::to_string(rev) + "-" + std::to_string(playhead_) + "-" + std::to_string(sourcePlayhead_);
}

const manduo::Clip* Backend::resolveTargetClip(const manduo::Sequence& seq, manduo::Track** trackOut,
                                                bool atPlayhead) const {
    if (!selectedClipId_.isEmpty()) {
        for (auto* tracks : {const_cast<std::vector<manduo::Track>*>(&seq.videoTracks),
                             const_cast<std::vector<manduo::Track>*>(&seq.audioTracks)}) {
            for (auto& t : *tracks) {
                for (auto& c : t.clips) {
                    if (c.clipId == selectedClipId_.toStdString() && (!atPlayhead || c.timeline.contains(playhead_))) {
                        if (trackOut) *trackOut = &t;
                        return &c;
                    }
                }
            }
        }
    }
    const manduo::Clip* found = nullptr;
    auto scan = [&](const std::vector<manduo::Track>& tracks) {
        for (auto& t : const_cast<std::vector<manduo::Track>&>(tracks)) {
            for (auto& c : t.clips) {
                if (c.timeline.contains(playhead_) && playhead_ != c.timeline.end) {
                    found = &c;
                    if (trackOut) *trackOut = &t;
                    return true;
                }
            }
        }
        return false;
    };
    if (scan(seq.videoTracks)) return found;
    scan(seq.audioTracks);
    return found;
}

bool Backend::commitOps(std::vector<manduo::Command> ops, const QString& label,
                        const manduo::Sequence* finishingTimelineGesture) {
    if (!session_) {
        refresh(QStringLiteral("未打开"));
        return false;
    }
    auto& store = session_->store();
    const auto ids = store.sequenceIds();
    if (ids.empty()) return false;
    const auto seq = finishingTimelineGesture ? manduo::Sequence{} : store.loadSequence(ids.front());
    const auto& before = finishingTimelineGesture ? *finishingTimelineGesture : seq;
    manduo::EditBatch batch;
    batch.requestId = "ui-" + label.toStdString() + "-" + std::to_string(store.currentRevision() + 1);
    batch.projectId = session_->projectId();
    batch.sequenceId = before.sequenceId;
    batch.expectedRevision = before.revision;
    batch.operations = std::move(ops);
    if (gestureCheck_) {
        if (gestureCheck_->expected != before.revision) return false;
        if (gestureCheck_->preview) return store.preview(batch).ok;
    }
    QElapsedTimer traceTimer; traceTimer.start();
    manduo::CommitResult result;
    try {
        result = store.commit(batch);
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    const auto dbMs=traceTimer.restart();
    if (result.ok && finishingTimelineGesture) rebuildEngine(true);
    const auto engineMs=traceTimer.restart();
    refresh(result.ok ? (label + " revision " + QString::number(result.newRevision))
                      : QString::fromStdString(result.error ? result.error->message : "edit failed"));
    if (result.ok && !finishingTimelineGesture) rebuildEngine();
    if (qEnvironmentVariableIsSet("MANDUO_PROFILE_GESTURE")) qWarning()<<"gesture-ms"<<label<<dbMs<<engineMs<<traceTimer.elapsed();
    return result.ok;
}

bool Backend::splitAtPlayhead() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq, nullptr, true);
    if (!target || !target->timeline.contains(playhead_) || playhead_ == target->timeline.begin ||
        playhead_ == target->timeline.end) {
        refresh("No clip under playhead to split");
        return false;
    }
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq, *target)) {
        if (!c.timeline.contains(playhead_) || playhead_ == c.timeline.begin || playhead_ == c.timeline.end) continue;
        ops.emplace_back(manduo::SplitClip{c.clipId, playhead_, newClipId("split-" + c.clipId)});
    }
    if (ops.empty()) {
        refresh("No clip under playhead to split");
        return false;
    }
    return commitOps(std::move(ops), "Split");
}

bool Backend::deleteSelected() {
    if (selectedClips_.size()>1) return selectionEdit("delete");
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("No clip selected or under playhead");
        return false;
    }
    const auto id = target->clipId;
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq, *target)) ops.emplace_back(manduo::DeleteClip{c.clipId});
    const bool ok = commitOps(std::move(ops), "Delete");
    if (ok && selectedClipId_.toStdString() == id) {
        selectedClips_.clear();
        selectedClipId_.clear();
        emit selectionChanged();
    }
    return ok;
}

bool Backend::rippleDeleteSelected() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("No clip selected or under playhead");
        return false;
    }
    const auto id = target->clipId;
    std::vector<manduo::Command> ops;
    ops.emplace_back(manduo::RippleDeleteClip{target->clipId});
    const bool ok = commitOps(std::move(ops), "Ripple delete");
    if (ok && selectedClipId_.toStdString() == id) {
        selectedClipId_.clear();
        emit selectionChanged();
    }
    return ok;
}

bool Backend::beginTimelineGesture() {
    if (!session_) return false;
    if (timelineLease_) return true;
    try {
        timelineLease_ = session_->store().tryTimelineLease();
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    if (!timelineLease_) refresh(QStringLiteral("时间线正在写入，请稍后再拖动"));
    return bool(timelineLease_);
}

QVariantMap Backend::finishTimelineGesture(const QVariantMap& draft, int expected, bool preview) {
    endTimelineGesture();
    if (!session_ || draft.value("path").toString()!=projectPath()
        || draft.value("projectId").toString()!=projectId()) return {};
    const auto id=draft.value("clipId").toString(), edge=draft.value("edge").toString();
    const auto track=draft.value("trackId").toString(), asset=draft.value("asset").toString();
    const int begin=draft.value("begin").toInt(), end=draft.value("end").toInt();
    const auto& seq=viewSequence();
    const auto* clip=manduo::findClip(seq,id.toStdString());
    const bool same=clip && clip->assetVersionId==asset.toStdString();
    QVariantMap result{{"revision",int(seq.revision)},{"available",same || edge=="asset"}};
    if (same) {
        result.insert("range",QStringLiteral("%1  [%2, %3)").arg(QString::fromStdString(clip->trackId))
                      .arg(clip->timeline.begin).arg(clip->timeline.end));
    }
    if (expected!=seq.revision) {
        refresh(QStringLiteral("时间线已更新，已保留拖动草稿"));
        rebuildEngine(true);
        result.insert("conflict",true);
        return result;
    }
    const GestureCheck check{expected,preview};
    QScopedValueRollback<const GestureCheck*> guard(gestureCheck_, &check);
    bool ok=false;
    if (same && (edge=="in" || edge=="out")) {
        ok=trimSelected(begin,end,id,expected,projectPath());
    } else if (same && edge=="move" && selectedClipId_==id &&
               draft.value("selection").toStringList()==selectedClips_) {
        bool complete=true;
        for (const auto& key : selectedClips_)
            if (!manduo::findClip(seq,key.toStdString())) complete=false;
        if (complete) ok=moveSelected(begin,track);
    } else if (edge=="asset" && !asset.isEmpty()) {
        const auto token=draft.value("token").toString();
        if (token.isEmpty()) {
            ok=dropOnTimeline(asset,begin,track);
            if (ok && !preview) activateMonitor("program");
        } else {
            ok=dropSource(token,begin,track,draft.value("paired").toString());
        }
    }
    result.insert("ok",ok);
    if (!ok && revision()!=expected) {
        result.insert("conflict",true);
        result.insert("revision",revision());
        refresh(QStringLiteral("时间线已更新，已保留拖动草稿"));
        rebuildEngine(true);
    }
    return result;
}

QVariantMap Backend::trimBounds(const QString& clipId) const {
    if (!session_) return {};
    const auto& seq = viewSequence();
    const auto* target = manduo::findClip(seq, clipId.toStdString());
    if (!target) return {};
    int64_t begin = 0, end = INT32_MAX;
    for (const auto& c : linkGroupCopies(seq, *target)) {
        const auto asset = session_->store().getAsset(c.assetVersionId);
        if (!asset || !asset->kind || *asset->kind == manduo::project::MediaKind::Image ||
            (c.speed && !c.speed->keys.empty())) continue; // final validation uses the speed map
        const auto start = manduo::ticksToProjectFrame(c.sourceStart.pts, c.sourceStart.timeBase, seq.frameRate);
        const auto head = std::min(c.timeline.begin, start);
        begin = std::max(begin, target->timeline.begin - head);
        end = std::min(end, target->timeline.begin + asset->frames(seq.frameRate) - start);
    }
    return {{"begin", int(begin)}, {"end", int(end)}};
}

bool Backend::trimSelected(int newBegin, int newEnd, const QString& clipId, int expectedRevision,
                           const QString& ownerPath) {
    if (!session_ || (!ownerPath.isEmpty() && ownerPath != projectPath())) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    if (expectedRevision >= 0 && seq.revision != expectedRevision) {
        refresh(QStringLiteral("时间线已更新，请重新裁切"));
        return false;
    }
    const auto* target = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!target) {
        refresh("No clip to trim");
        return false;
    }
    manduo::HalfOpenRange next{newBegin, newEnd};
    if (!next.valid() || next.empty()) {
        refresh("Invalid trim range");
        return false;
    }
    const auto deltaIn = next.begin - target->timeline.begin;
    const auto newDur = next.duration();
    auto mappedTrimSource = [&](const manduo::Clip& c, int64_t dIn, int64_t dur) -> std::pair<manduo::SourceTime, manduo::SourceTime> {
        if (c.speed && !c.speed->keys.empty()) {
            const double u0 = manduo::ticksToProjectFrameDouble(c.sourceStart.pts, c.sourceStart.timeBase, seq.frameRate);
            const double u1 = manduo::ticksToProjectFrameDouble(c.sourceEnd.pts, c.sourceEnd.timeBase, seq.frameRate);
            manduo::SpeedMap sm(c.speed, u0, u1);
            const double newU0 = std::max(0.0, sm.sourceAtTimeline(double(dIn)));
            const double newU1 = std::max(newU0 + 0.01, sm.sourceAtTimeline(double(dIn + dur)));
            manduo::SourceTime s0 = c.sourceStart;
            manduo::SourceTime s1 = c.sourceEnd;
            s0.pts = manduo::projectFrameDoubleToTicks(newU0, s0.timeBase, seq.frameRate);
            s1.pts = std::max(s0.pts + 1, manduo::projectFrameDoubleToTicks(newU1, s1.timeBase, seq.frameRate));
            return {s0, s1};
        }
        const auto s0 = sourceAtFrame(c.sourceStart, dIn, seq.frameRate);
        const auto s1 = sourceAtFrame(s0, dur, seq.frameRate);
        return {s0, s1};
    };
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq, *target)) {
        if (c.clipId == target->clipId) {
            const auto [srcStart, srcEnd] = mappedTrimSource(c, deltaIn, newDur);
            ops.emplace_back(manduo::TrimClip{c.clipId, next, srcStart, srcEnd});
        } else {
            manduo::HalfOpenRange rng{c.timeline.begin + deltaIn, c.timeline.begin + deltaIn + newDur};
            if (!rng.valid() || rng.empty() || rng.begin < 0) { refresh("关联片段超出边界"); return false; }
            const auto [s0, s1] = mappedTrimSource(c, deltaIn, newDur);
            ops.emplace_back(manduo::TrimClip{c.clipId, rng, s0, s1});
        }
    }
    return commitOps(std::move(ops), "Trim", &seq);
}

bool Backend::trimInToPlayhead() { 
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) return false;
    return trimSelected(static_cast<int>(playhead_), static_cast<int>(target->timeline.end));
}

bool Backend::trimOutToPlayhead() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) return false;
    return trimSelected(static_cast<int>(target->timeline.begin), static_cast<int>(playhead_));
}

bool Backend::slipSelected(int delta) { return precisionEdit("slip",delta); }
bool Backend::slideSelected(int delta) { return precisionEdit("slide",delta); }

int Backend::transitionFrames(int duration) {
    if (!session_) return 0;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    const auto* target=resolveTargetClip(seq);
    if (!target) return 0;
    const auto members=linkGroupCopies(seq,*target);
    std::vector<manduo::Command> ops;
    int64_t available=target->timeline.duration();
    std::optional<manduo::Id> link;
    if (members.size()>1) link=newClipId("transition");
    const auto cut=target->timeline.end;
    for (const auto& clip:members) {
        const auto* track=findTrack(seq,clip.trackId);
        if (!track || track->locked || clip.timeline!=target->timeline || !clip.enabled) return 0;
        auto next=std::find_if(track->clips.begin(),track->clips.end(),[&](const auto& c){return c.timeline.begin==cut;});
        if (next==track->clips.end() || !next->enabled) return 0;
        const auto incoming=linkGroupCopies(seq,*next);
        if (incoming.size()!=members.size() || std::any_of(incoming.begin(),incoming.end(),[&](const auto& peer){
            return peer.timeline.begin!=cut || std::none_of(members.begin(),members.end(),[&](const auto& c){return c.trackId==peer.trackId;});
        })) return 0;
        const auto asset=store.getAsset(next->assetVersionId);
        if (!asset) return 0;
        const bool still=asset->kind==manduo::project::MediaKind::Image;
        if (!still) {
            if (next->speed && !next->speed->keys.empty()) {
                const double uStart = manduo::ticksToProjectFrameDouble(next->sourceStart.pts, next->sourceStart.timeBase, seq.frameRate);
                const int64_t headAvail = uStart > 0.0 ? manduo::SpeedMap(next->speed, 0.0, uStart).roundedDuration() : 0;
                available = std::min(available, headAvail);
            } else {
                const auto source=manduo::ticksToProjectFrame(next->sourceStart.pts,next->sourceStart.timeBase,seq.frameRate);
                available=std::min(available,source);
                while (available>0 && sourceAtFrame(next->sourceStart,-available,seq.frameRate).pts<0) --available;
            }
        }
        if (duration<=0) continue;
        if (duration>available) return 0;
        const auto v=track->kind==manduo::TrackKind::Video;
        const auto layer=newClipId((v?"V-":"A-")+track->trackId+"-blend");
        const auto id=layer+"-clip";
        const auto start=still?sourceFromFrames(0,seq.frameRate):sourceAtFrame(next->sourceStart,-duration,seq.frameRate);
        const auto end=still?sourceFromFrames(duration,seq.frameRate):next->sourceStart;
        ops.emplace_back(manduo::AddTrack{layer,track->kind,-1});
        ops.emplace_back(manduo::EditTrack{layer,"rename",v?"叠化":"交叉淡化"});
        if (track->muted) ops.emplace_back(manduo::SetTrackMute{layer,true});
        if (track->hidden && v) ops.emplace_back(manduo::EditTrack{layer,"hidden","1"});
        if (track->solo) ops.emplace_back(manduo::EditTrack{layer,"solo","1"});
        if (track->pan!=0) ops.emplace_back(manduo::EditTrack{layer,"pan",std::to_string(track->pan)});
        if (track->gainDb!=0) ops.emplace_back(manduo::SetTrackGain{layer,track->gainDb});
        ops.emplace_back(manduo::InsertClip{layer,id,next->assetVersionId,{cut-duration,cut},start,end,link});
        ops.emplace_back(manduo::SetClipMembership{id,std::nullopt,link,next->pictureOnly,true});
        auto image=next->transform;
        image.fadeIn=duration;
        image.fadeOut=0;
        ops.emplace_back(manduo::SetTransform{id,image});
        auto out=clip.audio,in=next->audio;
        out.fadeOutFrames=duration;
        in.fadeInFrames=duration;
        in.fadeOutFrames=0;
        ops.emplace_back(manduo::SetAudioParams{clip.clipId,out});
        ops.emplace_back(manduo::SetAudioParams{id,in});
    }
    if (!duration) return int(std::max<int64_t>(0,available));
    return duration>0 && commitOps(std::move(ops),"Dissolve",&seq)?duration:0;
}

QVariantMap Backend::rollLimits() {
    if (!session_) return {};
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    const auto* chosen=resolveTargetClip(seq);
    if (!chosen) return {};
    int64_t left=INT_MAX,right=INT_MAX;
    for (const auto& item:linkGroupCopies(seq,*chosen)) {
        auto* tr=findTrack(seq,item.trackId);
        if (!tr || tr->locked || item.timeline!=chosen->timeline) return {};
        auto after=std::find_if(tr->clips.begin(),tr->clips.end(),[&](const auto& c){return c.timeline.begin==item.timeline.end;});
        if (after==tr->clips.end()) return {};
        const auto asset=store.getAsset(item.assetVersionId);
        if (!asset) return {};
        auto start=manduo::ticksToProjectFrame(item.sourceStart.pts,item.sourceStart.timeBase,seq.frameRate);
        auto head=manduo::ticksToProjectFrame(after->sourceStart.pts,after->sourceStart.timeBase,seq.frameRate);
        left=std::min({left,item.timeline.duration()-1,head});
        right=std::min(right,after->timeline.duration()-1);
        if (asset->kind!=manduo::project::MediaKind::Image)
            right=std::min(right,asset->frames(seq.frameRate)-start-item.timeline.duration());
    }
    return {{"clip",QString::fromStdString(chosen->clipId)},{"revision",int(seq.revision)},
        {"in",int(std::max<int64_t>(0,left))},{"out",int(std::max<int64_t>(0,right))},{"cut",int(chosen->timeline.end)}};
}

bool Backend::rollAt(const QString& clip,int rev,int delta,bool preview) {
    if (clip!=selectedClipId_ || revision()!=rev) {refresh("工程或选择已变化，请重新选择剪点");return false;}
    return precisionEdit("roll",delta,preview);
}

bool Backend::precisionEdit(const QString& mode,int delta,bool preview) {
    if (!session_ || (!delta && !preview)) return false;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    const auto* target=resolveTargetClip(seq);
    if (!target) {refresh("请选择要精剪的片段");return false;}
    std::vector<manduo::Command> shrink,move,extend;
    const auto cut=target->timeline.end;
    const auto members=linkGroupCopies(seq,*target);
    std::set<manduo::Id> involved;
    auto trim=[&](const manduo::Clip& c,int left,int right) {
        const manduo::HalfOpenRange range{c.timeline.begin+left,c.timeline.end+right};
        if (range.begin<0 || range.begin>=range.end) return false;
        const auto start=sourceAtFrame(c.sourceStart,left,seq.frameRate);
        const auto end=sourceAtFrame(c.sourceEnd,right,seq.frameRate);
        if (start.pts<0 || end.pts<=start.pts) return false;
        (left>0 || right<0 ? shrink:extend).emplace_back(manduo::TrimClip{c.clipId,range,start,end});
        involved.insert(c.clipId);
        return true;
    };
    auto boundary=[&]{refresh("已到剪点边界，请检查相邻片段、关联轨和源余量");return false;};
    for (const auto& c:members) {
        if (c.timeline!=target->timeline) return boundary();
        involved.insert(c.clipId);
        if (mode=="slip") {
            const auto start=sourceAtFrame(c.sourceStart,delta,seq.frameRate);
            const auto end=sourceAtFrame(c.sourceEnd,delta,seq.frameRate);
            if (start.pts<0) return boundary();
            move.emplace_back(manduo::TrimClip{c.clipId,c.timeline,start,end});
            continue;
        }
        if (mode=="ripple") {
            if (!trim(c,0,delta)) return boundary();
            continue;
        }
        auto* track=findTrack(seq,c.trackId);
        const manduo::Clip *prev=nullptr,*next=nullptr;
        for (const auto& item:track->clips) {
            if (item.timeline.end==c.timeline.begin) prev=&item;
            if (item.timeline.begin==c.timeline.end) next=&item;
        }
        if (!next || !trim(*next,delta,0)) return boundary();
        if (mode=="slide") {
            if (!prev || !trim(*prev,0,delta)) return boundary();
            move.emplace_back(manduo::MoveClip{c.clipId,c.trackId,c.timeline.begin+delta});
        } else if (!trim(c,0,delta)) return boundary();
    }
    for (const auto& id:involved)
        for (const auto& peer:linkGroupCopies(seq,*manduo::findClip(seq,id)))
            if (!involved.contains(peer.clipId)) return boundary();
    if (mode=="ripple") {
        const auto from=std::min(cut,cut+delta);
        const auto end=std::max(cut,cut+delta);
        move.emplace_back(manduo::SpliceRange{{from,end},{},newClipId("ripple"),delta>0,delta<0});
    }
    shrink.insert(shrink.end(),move.begin(),move.end());
    shrink.insert(shrink.end(),extend.begin(),extend.end());
    if (preview) {
#ifdef MANDUO_HAS_MEDIA
        if (!scrubGraph_ || trimStatus_=="busy") return false;
        if (playing_) pause();
        if (delta) {
            manduo::EditBatch batch;
            batch.projectId=session_->projectId();
            batch.sequenceId=seq.sequenceId;
            batch.requestId=newClipId("roll-preview");
            batch.expectedRevision=seq.revision;
            batch.operations=shrink;
            if (!store.preview(batch).ok) return boundary();
            auto draft=manduo::applyBatch(seq,shrink);
            if (!draft.ok) return boundary();
            seq=std::move(draft.sequence);
        }
        const auto serial=++trimRequest_;
        trimStatus_="busy";emit trimChanged();
        auto* job=new QFutureWatcher<QPair<QImage,QImage>>(this);
        connect(job,&QFutureWatcher<QPair<QImage,QImage>>::finished,this,[this,job,serial,owner=session_,rev=seq.revision]{
            auto pair=job->result();
            job->deleteLater();
            if (serial!=trimRequest_) return;
            trimImages_[0]=pair.first;trimImages_[1]=pair.second;
            trimStatus_=owner==session_ && rev==revision() && !pair.first.isNull() && !pair.second.isNull()?
                QString::number(serial):QString("error");
            emit trimChanged();
        });
        job->setFuture(QtConcurrent::run([seq=std::move(seq),at=cut+delta,paths=scrubGraph_->paths]() -> QPair<QImage,QImage> {
            try {
                manduo::media::Engine engine;
                engine.setMediaInputs(paths);
                if (!engine.buildGraph(seq)) return {};
                auto frame=[&](int64_t pos) {
                    int w=0,h=0;
                    std::vector<uint8_t> rgb;
                    if (!engine.getFrameRgb(pos,w,h,rgb,640)) return QImage{};
                    return rgbToImage(w,h,rgb);
                };
                auto a=frame(at-1);
                return {a,frame(at)};
            } catch (...) {return {};}
        }));
        return true;
#else
        return false;
#endif
    }
    return commitOps(std::move(shrink),mode,&seq);
}

bool Backend::moveSelected(int toBegin, const QString& toTrackId) {
    if (selectedClips_.size()>1) return selectionEdit("move",toBegin,toTrackId);
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("No clip to move");
        return false;
    }
    const auto trackId = toTrackId.isEmpty() ? target->trackId : toTrackId.toStdString();
    const int delta = toBegin - static_cast<int>(target->timeline.begin);
    std::vector<manduo::Command> ops;
    for (const auto& c : linkGroupCopies(seq, *target)) {
        const auto destTrack = (c.clipId == target->clipId) ? trackId : c.trackId;
        const auto destBegin = c.timeline.begin + delta;
        if (destBegin<0) {refresh(QStringLiteral("链接片段不能移到时间线之前"));return false;}
        ops.emplace_back(manduo::MoveClip{c.clipId, destTrack, destBegin});
    }
    return commitOps(std::move(ops), "Move", &seq);
}

QVariantMap Backend::previewRangeEdit(const QString& action) {
    cancelRangeEdit();
    const bool ripple=action=="timeline.leftRipple" || action=="timeline.rightRipple";
    if (!session_ || (!ripple && action!="push" && action!="extract" && action!="gap")) return {};
    pause();
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    rangeSession_=session_;
    rangeSequence_=seq.sequenceId;
    manduo::PlayheadRipple plan;
    if (ripple) {
        std::unordered_set<std::string> ids;
        for (const auto& id:selectedClips_) ids.insert(id.toStdString());
        if (!selectedClipId_.isEmpty()) ids.insert(selectedClipId_.toStdString());
        plan=manduo::planRipple(seq,playhead_,action=="timeline.leftRipple",ids,newClipId("ripple"));
        if (!plan.error.empty()) {refresh(QString::fromStdString(plan.error));return {};}
        rangeRevision_=seq.revision;
        rangeOps_=std::move(plan.ops);
    } else if (!(action=="push"?placeFromMarks(false,true,true):extractTimeline(action=="gap",true))) return {};
    manduo::EditBatch batch;
    batch.sequenceId=seq.sequenceId;
    batch.projectId=session_->projectId();
    batch.expectedRevision=rangeRevision_;
    batch.requestId=newClipId("range-preview");
    batch.operations=rangeOps_;
    const auto result=store.preview(batch);
    if (!result.ok || seq.revision!=rangeRevision_) {
        cancelRangeEdit();
        refresh("无法应用，请检查锁轨、源余量和工程修订");
        return {};
    }
    if (ripple && !plan.confirm) { applyRangeEdit();return {}; }
    auto draft=manduo::applyBatch(seq,rangeOps_);
    if (!draft.ok) {cancelRangeEdit();return {};}
    auto span=[](const auto& range) {return QString("[%1, %2)").arg(range.begin).arg(range.end);};
    const auto& op=std::get<manduo::SpliceRange>(rangeOps_.front());
    QStringList lines;
    if (plan.captions) lines<<QStringLiteral("同步调整字幕 %1 条").arg(plan.captions);
    if (plan.markers) lines<<QStringLiteral("同步调整标记 %1 个").arg(plan.markers);
    for (const auto* group:{&seq.videoTracks,&seq.audioTracks}) for (const auto& track:*group) {
        const auto label=QString::fromStdString(track.trackId)+"   ";
        const auto* after=manduo::findTrack(draft.sequence,track.trackId);
        for (const auto& clip:track.clips) {
            auto* changed=manduo::findClip(draft.sequence,clip.clipId);
            if (changed && changed->timeline==clip.timeline) continue;
            lines<<label+span(clip.timeline)+"  →  "+(changed?span(changed->timeline):"移除");
        }
        for (const auto& clip:after->clips) if (!manduo::findClip(seq,clip.clipId))
            lines<<label+"新增  "+span(clip.timeline);
    }
    return {{"range",span(op.timeline)},{"frames",int(op.timeline.duration())},{"changes",lines}};
}

bool Backend::applyRangeEdit() {
    if (!session_ || rangeOps_.empty()) return false;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    if (session_!=rangeSession_.lock() || seq.sequenceId!=rangeSequence_ || seq.revision!=rangeRevision_) {cancelRangeEdit();refresh("工程已变更，请重新预演");return false;}
    const auto range=std::get<manduo::SpliceRange>(rangeOps_.front());
    auto ops=std::move(rangeOps_);cancelRangeEdit();
    if (!commitOps(std::move(ops),range.openSpace?"推移插入":range.gapsOnly?"删除空隙":"提取选区",&seq)) return false;
    if (!range.openSpace) {clearProgramMarks();setPlayhead(int(range.timeline.begin));}
    return true;
}

bool Backend::extractTimeline(bool gap,bool preview) {
    if (!session_) return false;
    auto seq=session_->store().loadSequence(session_->store().sequenceIds().front());
    manduo::HalfOpenRange range{programIn_,programOut_};
    if (gap) {
        range={0,INT32_MAX};
        for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks})
            for (const auto& t:*tracks) for (const auto& c:t.clips) {
                if (c.timeline.contains(playhead_)) { refresh(QStringLiteral("请把播放头放在各轨的公共空隙内")); return false; }
                if (c.timeline.end<=playhead_) range.begin=std::max(range.begin,c.timeline.end);
                else range.end=std::min(range.end,c.timeline.begin);
            }
        if (range.end==INT32_MAX) { refresh(QStringLiteral("后方没有片段")); return false; }
    } else if (range.end<=range.begin) { refresh(QStringLiteral("请先在时间线设置入出点")); return false; }
    pause();
    if (preview) {
        rangeOps_={manduo::SpliceRange{range,{},newClipId("cut"),false,gap}};
        rangeRevision_=seq.revision;
        return true;
    }
    if (!commitOps({manduo::SpliceRange{range,{},newClipId("cut"),false,gap}},
                   gap?QStringLiteral("删除空隙"):QStringLiteral("提取选区"),&seq)) return false;
    clearProgramMarks();
    setPlayhead(int(range.begin));
    return true;
}

static bool looksAudioPath(const QString& path);
static int64_t markedDuration(manduo::Rational rate,manduo::SourceTime start,manduo::SourceTime end) {
    if (start.timeBase!=end.timeBase || end.pts<=start.pts) return 0;
    const auto numerator=rate.num*start.timeBase.num;
    const auto denominator=rate.den*start.timeBase.den;
    if (numerator<=0 || denominator<=0) return 0;
    const auto ticks=end.pts-start.pts;
    return manduo::mulDivChecked(ticks,numerator,denominator,false)
        + (ticks%(denominator/std::gcd(numerator,denominator))!=0);
}

QVariantMap Backend::beginSourceDrag() {
    sourceDrag_={};
    if (!session_ || selectedAssetId_.isEmpty() || markOut_<=markIn_ || markOut_>sourceLength_) return {};
    if (variable_ && pts_.empty()) { refresh(QStringLiteral("请等待原片索引完成")); return {}; }
    auto& store=session_->store();
    const auto asset=store.getAsset(selectedAssetId_.toStdString());
    if (!asset || !asset->originalPath || !QFileInfo::exists(QString::fromStdString(*asset->originalPath))) {
        refresh(QStringLiteral("请先重新链接离线素材"));return {};
    }
    auto& drag=sourceDrag_;
    drag.audio=asset->kind ? asset->kind==manduo::project::MediaKind::Audio : looksAudioPath(QString::fromStdString(*asset->originalPath));
    drag.linked=!drag.audio && (!asset->kind || (asset->kind==manduo::project::MediaKind::Video && asset->hasAudio));
    drag.start=sourceBoundary(markIn_,false);
    drag.end=sourceBoundary(markOut_,true);
    if (drag.audio && asset->sampleRate && *asset->sampleRate>0) {
        const int hz=*asset->sampleRate;
        auto samples=[&](auto time){return manduo::mulDivRound(time.pts,time.timeBase.num*hz,time.timeBase.den);};
        const auto limit=samples(manduo::SourceTime{asset->durationTicks,asset->timeBase});
        drag.start={samples(drag.start),{1,hz}};
        drag.end={std::min(limit,samples(drag.end)),{1,hz}};
    }
    const auto seq=store.loadSequence(store.sequenceIds().front());
    const auto duration=markedDuration(seq.frameRate,drag.start,drag.end);
    if (duration<=0 || duration>INT_MAX) {refresh(QStringLiteral("请重新设置原片入出点"));return {};}
    drag.owner=session_;
    drag.asset=selectedAssetId_;
    drag.sequence=QString::fromStdString(seq.sequenceId);
    drag.revision=seq.revision;
    drag.length=int(duration);
    drag.token=QUuid::createUuid().toString(QUuid::WithoutBraces);
    return {{"token",drag.token},{"projectId",projectId()},{"revision",revision()},{"duration",drag.length},{"audio",drag.audio},{"linked",drag.linked},
            {"label",assetDisplayName(drag.asset)},{"id",drag.asset}};
}

bool Backend::dropSource(const QString& token,int frame,const QString& track,const QString& paired) {
    if (token.isEmpty() || token!=sourceDrag_.token) {refresh(QStringLiteral("拖动已失效，请重新拖入")); return false;}
    const auto drag=sourceDrag_;
    if (!gestureCheck_) sourceDrag_={};
    if (!session_ || drag.owner.lock()!=session_ || selectedAssetId_!=drag.asset ||
        frame<0 || frame>INT_MAX-drag.length) {refresh(QStringLiteral("原片或目标位置已变化，请重新拖入"));return false;}
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    auto asset=store.getAsset(drag.asset.toStdString());
    if ((!gestureCheck_ && drag.revision!=seq.revision) || seq.sequenceId!=drag.sequence.toStdString() ||
        !asset || !asset->originalPath || !QFileInfo::exists(QString::fromStdString(*asset->originalPath))) {
        refresh(QStringLiteral("工程或素材已变化，请重新拖入"));return false;
    }
    const manduo::HalfOpenRange range{frame,frame+drag.length};
    std::vector<manduo::Command> ops;
    const auto link=drag.linked?std::optional<std::string>(newClipId("link")):std::nullopt;
    auto add=[&](const QString& id, bool audio) {
        const auto* dest=manduo::findTrack(seq,id.toStdString());
        if (!dest || dest->locked || (dest->kind==manduo::TrackKind::Audio)!=audio ||
            manduo::hasCollision(*dest,range)) return false;
        ops.emplace_back(manduo::InsertClip{dest->trackId,newClipId(audio?"drop-a":"drop-v"),asset->assetVersionId,range,drag.start,drag.end,link});
        return true;
    };
    if (!add(track,drag.audio) || (drag.linked && !add(paired,true))) {
        refresh(QStringLiteral("请拖到未锁定且有足够空位的匹配轨道"));return false;
    }
    pause();
    if (!commitOps(std::move(ops),QStringLiteral("拖入原片"),&seq)) return false;
    if (gestureCheck_ && gestureCheck_->preview) return true;
    sourceDrag_={};
    activateMonitor("program");
    setPlayhead(frame);
    return true;
}

bool Backend::placeFromMarks(bool overwrite,bool push,bool preview) {
    if (variable_ && pts_.empty()) {
        refresh(QStringLiteral("等待素材画面索引完成后重试"));
        return false;
    }
    if (!session_) return false;
    if (markOut_ <= markIn_) {
        refresh("Set source In/Out marks first (I / O)");
        return false;
    }
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    std::string assetId = selectedAssetId_.toStdString();
    if (assetId.empty()) {
        manduo::project::SearchQuery q;
        const auto hits = store.search(q);
        if (!hits.empty()) assetId = hits.front().assetVersionId;
    }
    if (assetId.empty()) {
        refresh("No source asset selected");
        return false;
    }
    const auto asset=store.getAsset(assetId);
    const bool audio=asset && asset->kind==manduo::project::MediaKind::Audio;
    manduo::Track* dest = nullptr;
    for (auto& t : (audio ? seq.audioTracks : seq.videoTracks)) {
        if (t.target) { dest=t.locked?nullptr:&t; break; }
        if (!dest && !t.locked) dest=&t;
    }
    if (!dest) {
        refresh(audio ? QStringLiteral("没有可用的音轨") : QStringLiteral("没有可用的视频轨"));
        return false;
    }
    const auto srcStart = sourceBoundary(markIn_,false);
    const auto srcEnd = sourceBoundary(markOut_,true);
    const auto dur=markedDuration(seq.frameRate,srcStart,srcEnd);
    if (dur <= 0 || dur > INT_MAX - playhead_) return false;
    manduo::HalfOpenRange timeline{playhead_, playhead_ + dur};
    const auto clipId = newClipId(overwrite ? "ow" : "ins");
    const auto audioTarget=std::find_if(seq.audioTracks.begin(),seq.audioTracks.end(),[](const auto& t){return t.target;});
    if (push) {
        std::vector<manduo::Command> ops{manduo::SpliceRange{timeline,{},newClipId("push"),true}};
        std::optional<manduo::Id> group;
        if (asset && asset->kind==manduo::project::MediaKind::Video && asset->hasAudio) {
            const auto it=audioTarget!=seq.audioTracks.end()?audioTarget:std::find_if(seq.audioTracks.begin(),seq.audioTracks.end(),[](const auto& t){return !t.locked;});
            if (it==seq.audioTracks.end() || it->locked) { refresh(QStringLiteral("请解锁或添加音轨")); return false; }
            group=newClipId("link");
            ops.emplace_back(manduo::InsertClip{it->trackId,newClipId("ins-a"),assetId,timeline,srcStart,srcEnd,group});
        }
        ops.emplace_back(manduo::InsertClip{dest->trackId,clipId,assetId,timeline,srcStart,srcEnd,group});
        pause();
        if (preview) {rangeOps_=std::move(ops);rangeRevision_=seq.revision;return true;}
        return commitOps(std::move(ops),QStringLiteral("推移插入"),&seq);
    }
    if (!overwrite && asset && asset->kind == manduo::project::MediaKind::Video && asset->hasAudio) {
        for (const auto& track : seq.audioTracks) {
            if (audioTarget!=seq.audioTracks.end() && !track.target) continue;
            if (track.locked || manduo::hasCollision(track, timeline)) continue;
            const auto group = newClipId("link");
            return commitOps({manduo::InsertClip{dest->trackId,clipId,assetId,timeline,srcStart,srcEnd,group},
                              manduo::InsertClip{track.trackId,newClipId("ins-a"),assetId,timeline,srcStart,srcEnd,group}},
                             "Insert linked source");
        }
        refresh(QStringLiteral("没有可用的音轨，请添加音轨或清空目标区间"));
        return false;
    }
    if (overwrite) {
        return commitOps({manduo::OverwriteClip{dest->trackId, clipId, assetId, timeline, srcStart, srcEnd, std::nullopt}},
                         "Overwrite");
    }
    return commitOps({manduo::InsertClip{dest->trackId, clipId, assetId, timeline, srcStart, srcEnd, std::nullopt}},
                     "Insert");
}



bool Backend::insertFromMarks() { return placeFromMarks(false); }
bool Backend::overwriteFromMarks() { return placeFromMarks(true); }

bool Backend::replaceSelected() {
    if (variable_ && pts_.empty()) {
        refresh(QStringLiteral("等待素材画面索引完成后重试"));
        return false;
    }
    if (!session_) return false;
    if (markOut_ <= markIn_) {
        refresh("Set source In/Out marks first (I / O)");
        return false;
    }
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("No clip to replace");
        return false;
    }
    std::string assetId = selectedAssetId_.toStdString();
    if (assetId.empty()) {
        refresh("No replacement asset selected");
        return false;
    }
    const auto needed = target->timeline.duration();
    const auto replacement=session_->store().getAsset(assetId);
    if ((!replacement || replacement->kind!=manduo::project::MediaKind::Image) && (markOut_ - markIn_) * seq.frameRate.toDouble() + 1e-9 < needed * sourceFps()) {
        refresh("Replacement source range is shorter than the clip; reselect In/Out");
        return false;
    }
    const auto srcStart = sourceBoundary(markIn_,false);
    const auto srcEnd = sourceAtFrame(srcStart,needed,seq.frameRate);
    return commitOps({manduo::ReplaceClip{target->clipId, assetId, srcStart, srcEnd}}, "Replace");
}

int Backend::visualFrame() const {
    if (!session_) return 0;
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    auto* c=resolveTargetClip(seq);
    if (!c) return 0;
    const int64_t rel = std::clamp<int64_t>(playhead_ - c->timeline.begin, 0, std::max<int64_t>(0, c->timeline.duration() - 1));
    if (c->speed && !c->speed->keys.empty()) {
        const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
        const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
        manduo::SpeedMap sm(c->speed, u0, u1);
        return int(std::llround(sm.sourceAtTimeline(double(rel))));
    }
    return int(manduo::ticksToProjectFrame(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate) + rel);
}

QString Backend::visualDraft() const {
    if (!session_) return "{}";
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    auto* c=resolveTargetClip(seq);
    if (!c) return "{}";
    auto t=manduo::toJson(c->transform);
    auto k=manduo::motionAt(c->transform,visualFrame());
    t.update(nlohmann::json(k));
    return QString::fromStdString(t.dump());
}

bool Backend::setVisual(const QString& json,bool preview) {
    if (!session_) return false;
    try {
        auto& store=session_->store();
        auto seq=store.loadSequence(store.sequenceIds().front());
        auto* c=resolveTargetClip(seq);
        if (!c) return false;
        const auto t=nlohmann::json::parse(json.toStdString()).get<manduo::Transform>();
        if (preview) {
#ifdef MANDUO_HAS_MEDIA
            if (!media_) return false;
            if (playing_) pause();
            auto batch=manduo::EditBatch{};
            batch.sequenceId=seq.sequenceId;
            batch.projectId=session_->projectId();
            batch.expectedRevision=seq.revision;
            batch.requestId=newClipId("previewVisual");
            batch.operations.emplace_back(manduo::SetTransform{c->clipId,t});
            auto result=store.preview(batch);
            if (!result.ok) {refresh("请检查裁切范围、关键帧和画面参数");return false;}
            ensureProgramGraph();
            manduo::findClip(seq,c->clipId)->transform=t;
            if (!media_->buildGraph(seq)) {rebuildEngine();return false;}
            pullFrames();
            return true;
#else
            return false;
#endif
        }
        return commitOps({manduo::SetTransform{c->clipId,t}},"Visual");
    } catch (...) {refresh("请检查画面参数");return false;}
}


static nlohmann::json buildSpeedDraftJson(const manduo::Clip& clip, const manduo::Sequence& seq,
                                          const QString& clipName, double sourceFps,
                                          const std::optional<manduo::SpeedCurve>& overrideCurve = std::nullopt) {
    const double u0 = manduo::ticksToProjectFrameDouble(clip.sourceStart.pts, clip.sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(clip.sourceEnd.pts, clip.sourceEnd.timeBase, seq.frameRate);
    const auto& activeCurve = overrideCurve.has_value() ? overrideCurve : clip.speed;
    manduo::SpeedMap sm(activeCurve, u0, u1);
    const double origDur = std::max(1.0, u1 - u0);
    const double curDur = (activeCurve && !activeCurve->keys.empty()) ? sm.totalTimelineFrames() : double(clip.timeline.duration());

    nlohmann::json keysArr = nlohmann::json::array();
    if (activeCurve) {
        for (const auto& k : activeCurve->keys) {
            keysArr.push_back({
                {"source", k.source},
                {"timeline", sm.timelineAtSource(k.source)},
                {"speed", k.speed},
                {"preset", k.preset},
                {"lastPreset", k.lastPreset.empty() ? "linear" : k.lastPreset},
                {"outHandle", {{"du", k.outHandle.du}, {"dv", k.outHandle.dv}}},
                {"inHandle", {{"du", k.inHandle.du}, {"dv", k.inHandle.dv}}},
                {"holdFrames", k.holdFrames}
            });
        }
    }

    nlohmann::json samplesArr = nlohmann::json::array();
    const int nSamples = 96;
    const double spanT = std::max(1.0, curDur);
    for (int i = 0; i <= nSamples; ++i) {
        const double t = spanT * double(i) / double(nSamples);
        const double u = sm.sourceAtTimeline(t);
        const double v = sm.speedAtTimeline(t);
        samplesArr.push_back({{"t", t}, {"u", u}, {"v", v}});
    }

    return {
        {"clipId", clip.clipId},
        {"clipName", clipName.toStdString()},
        {"trackId", clip.trackId},
        {"sourceStartFrame", u0},
        {"sourceEndFrame", u1},
        {"timelineBegin", clip.timeline.begin},
        {"timelineEnd", clip.timeline.end},
        {"originalDurationFrames", origDur},
        {"currentDurationFrames", curDur},
        {"projectFps", seq.frameRate.toDouble()},
        {"sourceFps", sourceFps},
        {"durationMode", activeCurve ? activeCurve->durationMode : std::string{"ripple"}},
        {"preservePitch", activeCurve ? activeCurve->preservePitch : true},
        {"hasSpeed", bool(activeCurve && !activeCurve->keys.empty())},
        {"keys", keysArr},
        {"samples", samplesArr}
    };
}

double Backend::sourceFpsForClip(const QString& clipId) const {
    if (!session_) return 0.0;
    const auto& seq = viewSequence();
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(const_cast<manduo::Sequence&>(seq))
                                               : manduo::findClip(seq, clipId.toStdString());
    if (!c) return 0.0;
    auto it = sourceFpsCache_.find(c->assetVersionId);
    if (it != sourceFpsCache_.end()) return it->second;
    double fps = 0.0;
    if (const auto rec = session_->store().getAsset(c->assetVersionId)) {
        if (rec->originalPath && !rec->originalPath->empty()) {
            try {
                const auto info = manduo::media::probeLocal(std::filesystem::path(QString::fromStdString(*rec->originalPath).toStdWString()));
                if (info.fps.num > 0 && info.fps.den > 0) fps = info.fps.toDouble();
            } catch (...) {}
        }
    }
    sourceFpsCache_[c->assetVersionId] = fps;
    return fps;
}

QString Backend::speedCurveDraft(const QString& clipId) const {
    if (!session_) return "{}";
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return "{}";
    const QString name = assetDisplayName(QString::fromStdString(c->assetVersionId));
    const double sfps = sourceFpsForClip(QString::fromStdString(c->clipId));
    return QString::fromStdString(buildSpeedDraftJson(*c, seq, name, sfps).dump());
}

double Backend::speedTimelineToSource(const QString& clipId, double relTimelineFrame) const {
    if (!session_) return 0.0;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return 0.0;
    const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
    manduo::SpeedMap sm(c->speed, u0, u1);
    return sm.sourceAtTimeline(relTimelineFrame);
}

bool Backend::setSpeedCurve(const QString& clipId, const QString& curveJson, bool preview) {
    if (!session_) return false;
    try {
        auto& store = session_->store();
        auto seq = store.loadSequence(store.sequenceIds().front());
        const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
        if (!c) return false;
        const std::string cid = c->clipId;

        std::optional<manduo::SpeedCurve> curve;
        std::string mode = "ripple";
        const auto trimmed = curveJson.trimmed();
        if (!trimmed.isEmpty() && trimmed != "null" && trimmed != "{}") {
            const auto j = nlohmann::json::parse(trimmed.toStdString());
            if (j.is_object() && j.contains("keys") && j["keys"].is_array() && !j["keys"].empty()) {
                curve = j.get<manduo::SpeedCurve>();
                mode = curve->durationMode;
            } else if (j.is_object() && j.contains("durationMode")) {
                mode = j.value("durationMode", std::string{"ripple"});
            }
        }

        manduo::SetSpeedCurve cmd{cid, curve, mode};
        if (preview) {
            auto applied = manduo::applyCommand(seq, cmd, 0);
            if (!applied.ok) {
                if (!applied.error.message.empty()) refresh(QString::fromStdString(applied.error.message));
                return false;
            }
            const auto* updatedClip = manduo::findClip(applied.sequence, cid);
            if (updatedClip) {
                const QString name = assetDisplayName(QString::fromStdString(updatedClip->assetVersionId));
                const double sfps = sourceFpsForClip(QString::fromStdString(cid));
                emit speedDraftChanged(QString::fromStdString(cid),
                                       QString::fromStdString(buildSpeedDraftJson(*updatedClip, applied.sequence, name, sfps).dump()));
            }
#ifdef MANDUO_HAS_MEDIA
            if (media_) {
                if (playing_) pause();
                ensureProgramGraph();
                if (media_->buildGraph(applied.sequence)) pullFrames();
            }
#endif
            return true;
        }

        const bool ok = commitOps({cmd}, "SpeedCurve");
        if (ok) {
            emit speedDraftChanged(QString::fromStdString(cid), speedCurveDraft(QString::fromStdString(cid)));
        }
        return ok;
    } catch (const std::exception& ex) {
        refresh(QString::fromUtf8(ex.what()));
        return false;
    } catch (...) {
        refresh("请检查速度曲线参数");
        return false;
    }
}

bool Backend::applySlowMoTemplate(const QString& clipId, const QString& templateKind, const QString& durationMode) {
    if (!session_) return false;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return false;
    const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
    const double pfps = seq.frameRate.toDouble();
    const double sfps = sourceFpsForClip(QString::fromStdString(c->clipId));
    const double slowSpeed = (sfps > pfps + 0.5) ? std::clamp(pfps / sfps, 0.05, 1.0) : 0.5;
    const std::string mode = !durationMode.isEmpty()
                                 ? durationMode.toStdString()
                                 : (c->speed ? c->speed->durationMode : std::string{"ripple"});
    const auto curve = manduo::makeSlowMoTemplate(u0, u1, slowSpeed, templateKind.toStdString(), mode);
    return setSpeedCurve(QString::fromStdString(c->clipId), QString::fromStdString(nlohmann::json(curve).dump()), false);
}

bool Backend::restoreSpeedPreset(const QString& clipId, int segmentIndex) {
    if (!session_ || segmentIndex < 0) return false;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c || !c->speed) return false;
    auto curve = *c->speed;
    if (!manduo::restoreSegmentPreset(curve, static_cast<size_t>(segmentIndex))) return false;
    return setSpeedCurve(QString::fromStdString(c->clipId), QString::fromStdString(nlohmann::json(curve).dump()), false);
}

bool Backend::addSpeedKeyAtPlayhead(const QString& clipId) {
    if (!session_) return false;
    auto& store = session_->store();
    auto seq = store.loadSequence(store.sequenceIds().front());
    const manduo::Clip* c = clipId.isEmpty() ? resolveTargetClip(seq) : manduo::findClip(seq, clipId.toStdString());
    if (!c) return false;
    const int64_t rel = playhead_ - c->timeline.begin;
    if (rel < 0 || rel >= c->timeline.duration()) {
        refresh("请将播放头移至所选片段内再添加速度关键帧");
        return false;
    }
    const double u0 = manduo::ticksToProjectFrameDouble(c->sourceStart.pts, c->sourceStart.timeBase, seq.frameRate);
    const double u1 = manduo::ticksToProjectFrameDouble(c->sourceEnd.pts, c->sourceEnd.timeBase, seq.frameRate);
    manduo::SpeedMap sm(c->speed, u0, u1);
    const double uAt = sm.sourceAtTimeline(double(rel));
    const double vAt = sm.speedAtSource(uAt);

    manduo::SpeedCurve curve = c->speed ? *c->speed : manduo::SpeedCurve{};
    for (const auto& existing : curve.keys) {
        if (std::abs(existing.source - uAt) < 0.25) return true; // already have a key here
    }
    manduo::SpeedKey nk;
    nk.source = uAt;
    nk.speed = std::clamp(vAt, manduo::kMinAllowedSpeed, manduo::kMaxAllowedSpeed);
    nk.preset = "easeInOut";
    nk.lastPreset = "easeInOut";
    auto pos = std::lower_bound(curve.keys.begin(), curve.keys.end(), uAt,
                                [](const manduo::SpeedKey& k, double val) { return k.source < val; });
    const size_t insertedIdx = static_cast<size_t>(std::distance(curve.keys.begin(), pos));
    curve.keys.insert(pos, nk);
    if (insertedIdx > 0 && curve.keys[insertedIdx - 1].preset != "custom") {
        manduo::applySegmentPreset(curve, insertedIdx - 1, curve.keys[insertedIdx - 1].preset);
    }
    if (insertedIdx + 1 < curve.keys.size() && curve.keys[insertedIdx].preset != "custom") {
        manduo::applySegmentPreset(curve, insertedIdx, curve.keys[insertedIdx].preset);
    }
    return setSpeedCurve(QString::fromStdString(c->clipId), QString::fromStdString(nlohmann::json(curve).dump()), false);
}

void Backend::openCurveWindow(const QString& tab) {
    emit curveWindowRequested(tab.isEmpty() ? QStringLiteral("speed") : tab);
}

bool Backend::setClipTransform(double scale, double rotationDeg, double x, double y) {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("Select a video clip first");
        return false;
    }
    auto t=target->transform;
    t.scale=scale;t.rotationDeg=rotationDeg;t.x=x;t.y=y;
    return commitOps({manduo::SetTransform{target->clipId,t}}, "Transform");
}

// Dialogue is the occupied time of the chosen track. Preview and commit
// share the frozen revision. Never erase a manually authored envelope.
QVariantList Backend::duckMusic(const QString& clip,const QString& speech,int reduction,int ramp,int rev,bool apply) {
    if (!session_ || reduction<1 || reduction>48 || ramp<1 || ramp>300) return {};
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    if (seq.revision!=rev) {refresh("工程已变更，请重新预演");return {};}
    const auto* bed=manduo::findClip(seq,clip.toStdString());
    const auto* track=manduo::findTrack(seq,speech.toStdString());
    if (!bed || !track || track->kind!=manduo::TrackKind::Audio || track->muted || track->trackId==bed->trackId ||
        manduo::findTrack(seq,bed->trackId)->kind!=manduo::TrackKind::Audio ||
        manduo::findTrack(seq,bed->trackId)->locked) {refresh("请选择未锁定的配乐片段及另一条有声对白轨");return {};}
    auto fx=bed->transform;
    if (!fx.keys.empty()) {refresh("所选片段已有关键帧，请先另存或移除曲线");return {};}
    const auto start=bed->timeline.begin, last=bed->timeline.end-1;
    std::vector<std::pair<int64_t,int64_t>> spans;
    for (const auto& c:track->clips) {
        auto a=std::max(start,c.timeline.begin), b=std::min(last,c.timeline.end-1);
        if (a<=b && c.enabled && !c.audio.muted) spans.emplace_back(a,b);
    }
    if (spans.empty()) {refresh("所选对白轨与配乐没有重叠");return {};}
    std::sort(spans.begin(),spans.end());
    std::vector<std::pair<int64_t,int64_t>> merged;
    for (auto [a,b]:spans) {
        if (!merged.empty() && a<=merged.back().second+2*ramp) merged.back().second=std::max(merged.back().second,b);
        else merged.emplace_back(a,b);
    }
    QVariantList envelope;
    const auto origin=manduo::ticksToProjectFrame(bed->sourceStart.pts,bed->sourceStart.timeBase,seq.frameRate);
    auto add=[&](int64_t f,double db) {
        auto key=manduo::motionAt(bed->transform,origin+f-start);
        key.frame=origin+f-start;key.gainDb=db;
        if (!fx.keys.empty() && fx.keys.back().frame==key.frame) return;
        fx.keys.push_back(key);
        envelope<<QVariantMap{{"x",double(f-start)/std::max<int64_t>(1,last-start)},{"db",db}};
    };
    if (merged.front().first>start) add(start,0);
    for (auto [a,b]:merged) {
        if (a>start) add(std::max(start,a-ramp),0);
        add(a,-reduction);add(b,-reduction);
        if (b<last) add(std::min(last,b+ramp),0);
    }
    if (merged.back().second<last) add(last,0);
    if (apply && !commitOps({manduo::SetTransform{bed->clipId,fx}},"配乐避让",&seq)) return {};
    return envelope;
}

bool Backend::setMix(bool track,const QString& id,double db,double pan,bool mute,int fadeIn,int fadeOut) {
    if (!session_ || id.isEmpty() || !std::isfinite(db) || !std::isfinite(pan) ||
        db < -96 || db>24 || pan<-1 || pan>1) return false;
    const auto key=id.toStdString();
    if (track) return commitOps({manduo::SetTrackGain{key,db},manduo::SetTrackMute{key,mute},
                                manduo::EditTrack{key,"pan",std::to_string(pan)}},QStringLiteral("轨道混音"));
    return commitOps({manduo::SetAudioParams{key,{db,fadeIn,fadeOut,mute,pan}}},QStringLiteral("片段混音"));
}

bool Backend::setClipGain(double gainDb) {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("Select an audio clip first");
        return false;
    }
    auto audio = target->audio;
    audio.gainDb = gainDb;
    audio.muted = gainDb<=-60.;
    return commitOps({manduo::SetAudioParams{target->clipId, audio}}, "Gain");
}

bool Backend::editTrack(const QString& id,const QString& op,const QString& value) {
    return commitOps({manduo::EditTrack{id.toStdString(),op.toStdString(),value.trimmed().toStdString()}},QStringLiteral("轨道"));
}

bool Backend::setTrackLocked(const QString& trackId, bool locked) {
    return commitOps({manduo::SetTrackLock{trackId.toStdString(), locked}}, locked ? "Lock track" : "Unlock track");
}

bool Backend::setTrackMuted(const QString& trackId, bool muted) {
    return commitOps({manduo::SetTrackMute{trackId.toStdString(), muted}}, muted ? "Mute track" : "Unmute track");
}

bool Backend::seedDragFixture(int total) {
    if (!session_ || total<4 || total>1000) return false;
    auto& store=session_->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    std::vector<manduo::Command> ops;
    for (int i=int(seq.audioTracks.size());i<6;++i)
        ops.emplace_back(manduo::AddTrack{"A"+std::to_string(i+1),manduo::TrackKind::Audio,-1});
    for (int i=0;i<total-3;++i) {
        const int start=600+(i/5)*30;
        ops.emplace_back(manduo::InsertClip{"A"+std::to_string(2+i%5),"bench-"+std::to_string(i),
            selectedAssetId_.toStdString(),{start,start+24},{0,{1,48000}},{48000,{1,48000}},{}});
    }
    return commitOps(std::move(ops),"Drag fixture",&seq);
}

bool Backend::seedTestTimeline() {
    if (!session_) return false;
    auto& store = session_->store();
    manduo::project::AssetVersionRecord asset;
    asset.assetVersionId = "av-1";
    asset.alias = "fixture";
    asset.mediaObjectId = "media-av-1";
    asset.sha256 = std::string(64, 'a');
    asset.byteSize = 1;
    store.upsertAsset(asset);
    auto seq = store.loadSequence(store.sequenceIds().front());
    std::vector<manduo::Command> ops;
    auto mk = [&](const char* id, int64_t b, int64_t e) {
        manduo::InsertClip c;
        c.clipId = id;
        c.trackId = seq.videoTracks.empty() ? "V1" : seq.videoTracks.front().trackId;
        c.assetVersionId = "av-1";
        c.timeline = {b, e};
        c.sourceStart = sourceFromFrames(b, seq.frameRate);
        c.sourceEnd = sourceFromFrames(e, seq.frameRate);
        ops.push_back(c);
    };
    mk("c1", 0, 10);
    mk("c2", 10, 20);
    mk("c3", 20, 30);
    if (!commitOps(std::move(ops), "Seed")) return false;
    selectedClipId_ = "c2";
    selectedAssetId_ = "av-1";
    emit selectionChanged();
    return true;
}

QVariant Backend::layoutValue(const QString& key, const QVariant& fallback) const {
    auto settings = appSettings();
    return settings.value(QStringLiteral("layout/") + key, fallback);
}

void Backend::setLayoutValue(const QString& key, const QVariant& value) {
    auto settings = appSettings();
    settings.setValue(QStringLiteral("layout/") + key, value);
}

bool Backend::saveAs(const QString& path) {
    if (!session_) return false;
    try {
        session_->store().saveAs(std::filesystem::path(path.toStdWString()));
        refresh("Saved a copy to " + path + " (original left in place)");
        return true;
    } catch (const std::exception& ex) {
        refresh(QString::fromUtf8(ex.what()));
        return false;
    }
}

static QString repoFileIfExists(const QString& relative) {
    const QByteArray env = qgetenv("MANDUO_REPO");
    QStringList roots;
    if (!env.isEmpty()) roots << QString::fromLocal8Bit(env);
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 8; ++i) {
        roots << dir.absolutePath();
        if (!dir.cdUp()) break;
    }
    for (const auto& root : roots) {
        const QString path = QDir(root).filePath(relative);
        if (QFileInfo::exists(path)) return path;
    }
    return {};
}

static QString firstExisting(const QStringList& paths) {
    for (const auto& p : paths) {
        if (!p.isEmpty() && QFileInfo::exists(p)) return p;
    }
    return {};
}

void Backend::loadActionCatalog() {
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + "/actions.json",
        repoFileIfExists(QStringLiteral("src/ui/shared/actions.json")),
        QDir(QCoreApplication::applicationDirPath() + "/../../src/ui/shared").absoluteFilePath("actions.json")
    };
    const QString path = firstExisting(candidates);
    if (!path.isEmpty()) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly)) {
            actionsJson_ = QString::fromUtf8(f.readAll());
            return;
        }
    }
    actionsJson_ = QStringLiteral("{\"schemaVersion\":1,\"actions\":[]}");
}

QString Backend::actionsJson() const { return actionsJson_; }

bool Backend::uiAnimationsEnabled() const {
#ifdef _WIN32
    BOOL enabled = TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0))
        return enabled != FALSE;
#endif
    return true;
}

QString Backend::actionLabel(const QString& actionId) const {
    const auto doc = QJsonDocument::fromJson(actionsJson_.toUtf8());
    for (const auto& v : doc.object().value("actions").toArray()) {
        const auto o = v.toObject();
        if (o.value("id").toString() == actionId) return o.value("label").toString();
    }
    return actionId;
}

bool Backend::invokeAction(const QString& actionId) {
    const auto doc = QJsonDocument::fromJson(actionsJson_.toUtf8());
    QString command = actionId;
    for (const auto& v : doc.object().value("actions").toArray()) {
        const auto o = v.toObject();
        if (o.value("id").toString() == actionId) {
            command = o.value("command").toString();
            break;
        }
    }
    if (command == "togglePlay") { togglePlay(); return true; }
    if (command == "pressJ") { pressJ(); return true; }
    if (command == "pressK") { pressK(); return true; }
    if (command == "pressL") { pressL(); return true; }
    if (command == "stepBack") { step(-1); return true; }
    if (command == "stepForward") { step(1); return true; }
    if (command == "setMarkIn") return activeMonitor_=="program" ? markProgram(false) : setMarkIn();
    if (command == "setMarkOut") return activeMonitor_=="program" ? markProgram(true) : setMarkOut();
    if (command == "splitAtPlayhead") return splitAtPlayhead();
    if (command == "undo") return undo();
    if (command == "redo") return redo();
    if (command == "deleteSelected") return deleteSelected();
    if (command == "rippleDeleteSelected") return rippleDeleteSelected();
    if (command.startsWith("selection.")) return selectionEdit(command.mid(10));
    if (command == "pushFromMarks") return placeFromMarks(false,true);
    if (command == "extractTimeline") return extractTimeline(false);
    if (command == "closeGap") return extractTimeline(true);
    if (command == "insertFromMarks") return insertFromMarks();
    if (command == "overwriteFromMarks") return overwriteFromMarks();
    if (command == "replaceSelected") return replaceSelected();
    if (command == "trimInToPlayhead") return trimInToPlayhead();
    if (command == "trimOutToPlayhead") return trimOutToPlayhead();
    if (command=="rollBack" || command=="rollForward") return precisionEdit("roll",command.endsWith("Back")?-1:1);
    if (command=="rippleBack" || command=="rippleForward") return precisionEdit("ripple",command.endsWith("Back")?-1:1);
    if (command.startsWith("timeline.")) {emit timelineCommand(command);return true;}
    if (command == "slipBack") return slipSelected(-1);
    if (command == "slipForward") return slipSelected(1);
    if (command == "slideBack") return slideSelected(-1);
    if (command == "slideForward") return slideSelected(1);
    if (command == "auditionSpeakers") {
        if (playing_) pause();
        togglePlay();
        if (!playing_) {
            refresh(QStringLiteral("请先选择可试听的素材或时间线片段"));
            return false;
        }
        auditionTimer_.start(400);
#ifdef MANDUO_HAS_MEDIA
        if (listener_) refresh(monitor_[activeMonitor_=="program"].level() > 0
            ? QStringLiteral("正在试听当前片段") : QStringLiteral("当前监听已静音，请点击扬声器恢复"));
#endif
        return true;
    }
    if (command == "arrangeByShot") return arrangeByShot();
    if (command == "importPrompt") { emit importRequested(); return importPrompt(); }
    if (command == "importCanvasPrompt") return importCanvasPrompt();
    if (command == "syncCanvas") { syncCanvas(); return true; }
    if (command == "saveCanvas") { saveCanvas(); return true; }
    if (command == "unlinkSelected") return unlinkSelected();
    if (command == "addVideoTrack") return addVideoTrack();
    if (command == "addAudioTrack") return addAudioTrack();
    refresh("Unknown action " + actionId);
    return false;
}

static QJsonObject readSkinObjectFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const auto doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

QString Backend::bundledSkinPath() const {
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + "/skins/manduo-offline.v1.json",
        repoFileIfExists(QStringLiteral("src/ui/shared/skins/manduo-offline.v1.json")),
        QDir(QCoreApplication::applicationDirPath() + "/../../src/ui/shared/skins").absoluteFilePath("manduo-offline.v1.json")
    };
    QString best;
    int bestRev = -1;
    for (const auto& path : candidates) {
        if (!QFileInfo::exists(path)) continue;
        const int rev = readSkinObjectFile(path).value("revision").toInt(-1);
        if (best.isEmpty() || rev > bestRev) {
            best = path;
            bestRev = rev;
        }
    }
    return best;
}

static int mergeMissingSkinTokens(QJsonObject& tokens, const QJsonObject& bundledTokens) {
    int added = 0;
    for (auto it = bundledTokens.begin(); it != bundledTokens.end(); ++it) {
        const auto have = tokens.value(it.key()).toString();
        if (!have.isEmpty()) continue;
        if (!it.value().isString() || it.value().toString().isEmpty()) continue;
        tokens.insert(it.key(), it.value());
        ++added;
    }
    return added;
}

QString Backend::skinCachePath() const {
    const auto env = qEnvironmentVariable("MANDUO_SKIN_CACHE");
    if (!env.isEmpty()) return env;
    const auto root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return root + "/skin/current.json";
}

static QString canonicalJson(const QJsonValue& value) {
    if (value.isObject()) {
        const auto obj = value.toObject();
        auto keys = obj.keys();
        keys.sort();
        QStringList parts;
        for (const auto& key : keys) parts += QStringLiteral("\"%1\":%2").arg(key, canonicalJson(obj.value(key)));
        return "{" + parts.join(",") + "}";
    }
    if (value.isArray()) {
        QStringList parts;
        for (const auto& v : value.toArray()) parts += canonicalJson(v);
        return "[" + parts.join(",") + "]";
    }
    if (value.isString()) {
        const auto encoded = QString::fromUtf8(QJsonDocument(QJsonArray{value.toString()}).toJson(QJsonDocument::Compact));
        // encoded is like ["text"] — strip brackets
        return encoded.mid(1, encoded.size() - 2);
    }
    if (value.isBool()) return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isDouble()) {
        const double d = value.toDouble();
        if (d == static_cast<double>(value.toInt())) return QString::number(value.toInt());
        return QString::number(d, 'g', 17);
    }
    if (value.isNull()) return QStringLiteral("null");
    return QStringLiteral("null");
}

static QString skinDigestOf(const QJsonObject& obj) {
    auto copy = obj;
    copy.remove("digest");
    const auto canon = canonicalJson(copy);
    return QString::fromStdString("sha256:" + manduo::project::sha256Bytes(canon.toUtf8().toStdString()));
}

bool Backend::applySkinDocument(const QString& jsonText, bool writeCache) {
    const auto doc = QJsonDocument::fromJson(jsonText.toUtf8());
    if (!doc.isObject()) {
        refresh("Skin document is not a JSON object");
        return false;
    }
    auto obj = doc.object();
    if (!obj.contains("tokens") || !obj.value("tokens").isObject()) {
        refresh("Skin is missing tokens");
        return false;
    }
    const auto expected = skinDigestOf(obj);
    const auto got = obj.value("digest").toString();
    if (!got.isEmpty() && got != expected) {
        refresh("Skin digest mismatch");
        return false;
    }
    skinTokens_ = obj.value("tokens").toObject();
    skinId_ = obj.value("skinId").toString();
    if (got.isEmpty()) obj.insert("digest", expected);
    skinJson_ = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    if (writeCache) {
        const auto cache = skinCachePath();
        QDir().mkpath(QFileInfo(cache).absolutePath());
        QSaveFile file(cache);
        const auto bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
        if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size()) file.commit();
    }
    updateDisplaySkin();
    emit skinChanged();
    return true;
}

void Backend::refreshHostSkin(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 64 * 1024) return;
    const auto doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject()) return;
    const auto obj = doc.object();
    const auto digest = obj.value("digest").toString();
    if (obj.value("schemaVersion").toInt() != 1 || !obj.value("skinId").toString().startsWith("bgxiong-")
        || digest.isEmpty() || digest == QJsonDocument::fromJson(skinJson_.toUtf8()).object().value("digest").toString()
        || digest != skinDigestOf(obj)) return;
    const auto tokens = obj.value("tokens").toObject();
    for (auto it = skinTokens_.constBegin(); it != skinTokens_.constEnd(); ++it)
        if (!QColor(tokens.value(it.key()).toString()).isValid()) return;
    applySkinDocument(QString::fromUtf8(doc.toJson(QJsonDocument::Compact)), true);
}

void Backend::loadSkinFromStores() {
    const auto bundledPath = bundledSkinPath();
    const auto bundledObj = bundledPath.isEmpty() ? QJsonObject{} : readSkinObjectFile(bundledPath);
    const auto bundledTokens = bundledObj.value("tokens").toObject();

    const auto cache = skinCachePath();
    bool loadedCache = false;
    if (QFileInfo::exists(cache)) {
        QFile f(cache);
        if (f.open(QIODevice::ReadOnly)) {
            loadedCache = applySkinDocument(QString::fromUtf8(f.readAll()), false);
        }
    }
    if (loadedCache) {
        auto obj = QJsonDocument::fromJson(skinJson_.toUtf8()).object();
        const auto cacheId = obj.value("skinId").toString();
        const int cacheRev = obj.value("revision").toInt();
        const int bundledRev = bundledObj.value("revision").toInt();
        const bool official = cacheId == QLatin1String("manduo-offline-dark")
                           || cacheId == QLatin1String("manduo-builtin");
        // Official/builtin cache + newer bundled revision: take bundled tokens in full.
        // Custom skins (other skinId) keep existing values and only fill missing tokens.
        if (!bundledObj.isEmpty() && official && bundledRev > cacheRev) {
            applySkinDocument(QString::fromUtf8(QJsonDocument(bundledObj).toJson(QJsonDocument::Compact)), true);
            return;
        }
        auto tokens = obj.value("tokens").toObject();
        if (mergeMissingSkinTokens(tokens, bundledTokens) > 0) {
            obj.insert("tokens", tokens);
            obj.remove("digest");
            applySkinDocument(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)), true);
        }
        return;
    }
    if (!bundledObj.isEmpty()) {
        applySkinDocument(QString::fromUtf8(QJsonDocument(bundledObj).toJson(QJsonDocument::Compact)), true);
        return;
    }
    applySkinDocument(QStringLiteral("{\"schemaVersion\":1,\"skinId\":\"manduo-builtin\",\"revision\":0,\"tokens\":{\"bg\":\"#17191c\",\"bgScreens\":\"#191a1d\",\"bgRaised\":\"#202124\",\"bgSunken\":\"#202124\",\"bgDeep\":\"#090a0c\",\"border\":\"#36383b\",\"text\":\"#f0f0f2\",\"accent\":\"#ff9858\"}}"), false);
}


bool Backend::reloadSkin() {
    loadSkinFromStores();
    return !skinId_.isEmpty();
}

bool Backend::applySkinFile(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        refresh("Cannot read skin " + path);
        return false;
    }
    if (!applySkinDocument(QString::fromUtf8(f.readAll()), true)) return false;
    refresh("Applied skin " + skinId_);
    return true;
}

QString Backend::skinJson() const { return skinJson_; }
QString Backend::skinId() const { return skinId_; }

QString Backend::skinToken(const QString& name) const {
    const auto v = skinTokens_.value(name).toString();
    if (!v.isEmpty()) return v;
    // Neon diagnostic only when explicitly requested. A missing token must never
    // fill the normal GUI (monitors, action bar, panels) with #ff00ff.
    if (qEnvironmentVariableIntValue("MANDUO_SKIN_DIAG") > 0)
        return QStringLiteral("#ff00ff");
    if (name == QLatin1String("bgScreens") || name == QLatin1String("bg") || name == QLatin1String("bgDeep"))
        return QStringLiteral("#191a1d");
    if (name == QLatin1String("accent") || name == QLatin1String("accentFill") || name == QLatin1String("playhead") || name == QLatin1String("clipSelected"))
        return QStringLiteral("#ff9858");
    if (name == QLatin1String("text"))
        return QStringLiteral("#f0f0f2");
    if (name == QLatin1String("border"))
        return QStringLiteral("#36383b");
    return QStringLiteral("#202124");
}

static double luminance(const QColor& color) {
    const auto linear = [](double channel) {
        return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

static double contrast(const QColor& first, const QColor& second) {
    const auto a = luminance(first);
    const auto b = luminance(second);
    return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

static QColor mixColor(const QColor& base, const QColor& tint, double amount) {
    return QColor::fromRgbF(base.redF() + (tint.redF() - base.redF()) * amount,
                            base.greenF() + (tint.greenF() - base.greenF()) * amount,
                            base.blueF() + (tint.blueF() - base.blueF()) * amount);
}

static QColor readableColor(const QColor& color, const QColor& background, double minimum) {
    if (contrast(color, background) >= minimum) return color;
    const QColor black(Qt::black);
    const QColor white(Qt::white);
    const auto end = contrast(black, background) > contrast(white, background) ? black : white;
    for (int step = 1; step < 16; ++step) {
        const auto adjusted = mixColor(color, end, step / 16.0);
        if (contrast(adjusted, background) >= minimum) return adjusted;
    }
    return end;
}

void Backend::updateDisplaySkin() {
    auto colors = readSkinObjectFile(bundledSkinPath()).value("tokens").toObject();
    for (auto it = skinTokens_.constBegin(); it != skinTokens_.constEnd(); ++it)
        colors.insert(it.key(), it.value());
    displaySkin_ = colors.toVariantMap();
    const auto get = [&](const QString& name) {
        const QColor color(displaySkin_.value(name).toString());
        return color.isValid() ? color : QColor(skinToken(name));
    };
    const auto set = [&](const QString& name, const QColor& color) {
        displaySkin_.insert(name, color.name());
    };
    const auto panel = get("bgRaised");
    const auto accent = get("accent");
    const auto fill = readableColor(get("accentFill"), panel, 3.0);
    const auto hover = readableColor(get("accentHover"), panel, 3.0);
    set("accentInk", readableColor(accent, panel, 4.5));
    set("accentFill", fill);
    set("accentHover", hover);
    set("accentText", readableColor(get("accentText"), fill, 4.5));
    set("accentHoverText", readableColor(get("accentText"), hover, 4.5));
    set("windowFrame", mixColor(get("border"), get("text"), 0.32));
    const auto tooltip = mixColor(panel, get("text"), 0.20);
    set("tooltipSurface", tooltip);
    set("tooltipText", readableColor(get("text"), tooltip, 4.5));
    set("tooltipBorder", mixColor(tooltip, get("text"), 0.22));
    set("splitLine", mixColor(get("border"), get("text"), 0.40));
    set("selectedRow", mixColor(panel, accent, 0.14));
    set("selectedRowText", readableColor(get("text"), get("selectedRow"), 4.5));
    set("seekTrack", mixColor(get("bgScreens"), get("text"), 0.38));
    set("playhead", readableColor(get("playhead"), get("bgTrack"), 3.0));
    set("mediaMatte", QColor("#090a0c"));
    set("mediaText", QColor("#a6a8ac"));
    set("clipVideoText", readableColor(get("textOnClip"), get("clipVideo"), 4.5));
    set("clipAudioText", readableColor(get("textOnClip"), get("clipAudio"), 4.5));
    set("clipSelectedText", readableColor(get("textOnClip"), get("clipSelected"), 4.5));
}

QString Backend::lastAuditionJson() const { return lastAuditionJson_; }

QString Backend::selectedMediaKind() const {
    if (!session_ || selectedAssetId_.isEmpty()) return {};
    auto asset=session_->store().getAsset(selectedAssetId_.toStdString());
    return asset ? QString::fromStdString(asset->kindName()) : QString{};
}

bool Backend::auditionSpeakers(int milliseconds) {
#ifdef MANDUO_HAS_MEDIA
    ensureProgramGraph();
    manduo::media::AuditionReport report;
    if (media_ && media_->ok()) {
        report = media_->auditionToSpeakers(playhead_, milliseconds);
    } else {
        manduo::media::Engine tmp;
        report = tmp.auditionToSpeakers(playhead_, milliseconds);
    }
    QJsonObject o;
    o.insert("deviceOpened", report.deviceOpened);
    o.insert("signalDetected", report.signalDetected);
    o.insert("framesPulled", report.framesPulled);
    o.insert("samplesWritten", report.samplesWritten);
    o.insert("peak", report.peak);
    o.insert("durationMs", report.durationMs);
    o.insert("deviceName", QString::fromStdString(report.deviceName));
    o.insert("notes", QString::fromStdString(report.notes));
    lastAuditionJson_ = QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    refresh(report.deviceOpened ? "Auditioned on " + QString::fromStdString(report.deviceName)
                                : "Audition failed: " + QString::fromStdString(report.notes));
    return report.deviceOpened;
#else
    refresh("Media engine is not compiled; cannot audition");
    return false;
#endif
}

static bool looksAudioPath(const QString& path) {
    const auto ext = QFileInfo(path).suffix().toLower();
    return ext == "wav" || ext == "mp3" || ext == "aac" || ext == "flac" || ext == "m4a" || ext == "ogg" || ext == "aif" || ext == "aiff";
}

static bool looksVideoPath(const QString& path) {
    const auto ext = QFileInfo(path).suffix().toLower();
    return ext == "mp4" || ext == "mov" || ext == "mkv" || ext == "webm" || ext == "m4v" || ext == "avi" || ext == "mxf" || ext == "mpg" || ext == "mpeg";
}


static manduo::Track* pickTrack(manduo::Sequence& seq, const QString& trackId, bool preferAudio) {
    const auto id = trackId.toStdString();
    if (!id.empty()) {
        for (auto& t : seq.videoTracks) if (t.trackId == id) return &t;
        for (auto& t : seq.audioTracks) if (t.trackId == id) return &t;
        return nullptr;
    }
    for (auto& t:(preferAudio?seq.audioTracks:seq.videoTracks)) if (t.target) return t.locked?nullptr:&t;
    if (preferAudio) {
        for (auto& t : seq.audioTracks) if (!t.locked) return &t;
        return nullptr;
    }
    for (auto& t : seq.videoTracks) if (!t.locked) return &t;
    for (auto& t : seq.audioTracks) if (!t.locked) return &t;
    return nullptr;
}

QStringList urlsToPaths(const QVariant& urls) {
    QStringList paths;
    QVariantList list;
    if (urls.metaType().id() == QMetaType::QStringList) {
        for (const auto& s : urls.toStringList()) list.append(s);
    } else if (urls.canConvert<QVariantList>()) {
        list = urls.toList();
    } else if (urls.canConvert<QUrl>()) {
        list.append(urls);
    } else if (urls.canConvert<QString>()) {
        list.append(urls.toString());
    }
    for (const auto& v : list) {
        QString path;
        if (v.canConvert<QUrl>()) {
            const auto url = v.toUrl();
            path = url.isLocalFile() ? url.toLocalFile() : url.toString();
        } else {
            path = v.toString();
        }
        if (path.startsWith("file:")) path = QUrl(path).toLocalFile();
        if (!path.isEmpty()) paths << path;
    }
    return paths;
}

bool Backend::insertAssetAt(const QString& assetId, int atFrame, int duration, const QString& trackId) {
    if (!session_) return false;
    if (!assetId.isEmpty() && assetId != selectedAssetId_) selectAsset(assetId);
    auto& store = session_->store();
    if (store.sequenceIds().empty()) {
        refresh("No sequence");
        return false;
    }
    auto seq = store.loadSequence(store.sequenceIds().front());
    std::string id = selectedAssetId_.toStdString();
    if (id.empty()) {
        refresh("No source asset selected");
        return false;
    }
    int dur = duration;
    bool preferAudio = false, linkAudio = true;
    if (auto rec = store.getAsset(id)) {
        if (dur <= 0) dur = rec->frames({session_->store().frameRateNum(),session_->store().frameRateDen()});
        preferAudio=rec->kind ? rec->kind==manduo::project::MediaKind::Audio :
            rec->originalPath && looksAudioPath(QString::fromStdString(*rec->originalPath));
        linkAudio=!rec->kind || rec->hasAudio;
        if (rec->kind && (dur<=0 || !rec->originalPath || !QFileInfo::exists(QString::fromStdString(*rec->originalPath)))) {
            refresh(QStringLiteral("素材不可用或不足一帧"));return false;
        }
    }
    if (dur <= 0) { refresh(QStringLiteral("无法读取素材时长，请重新关联")); return false; }
    auto* dest = pickTrack(seq, trackId, preferAudio);
    if (!dest) {
        refresh("No unlocked track for this drop");
        return false;
    }
    if (dest->locked) {
        refresh("Track is locked");
        return false;
    }
    const int at = std::max(0, atFrame);
    if (!gestureCheck_ || !gestureCheck_->preview) {
        playhead_ = at;
        emit playheadChanged();
    }
    manduo::HalfOpenRange timeline{at, at + dur};
    const auto srcStart = sourceFromFrames(0, seq.frameRate);
    const auto srcEnd = sourceFromFrames(dur, seq.frameRate);
    std::vector<manduo::Command> ops;
    const bool isVideo = !preferAudio && dest->kind != manduo::TrackKind::Audio;
    std::optional<std::string> link;
    if (isVideo && linkAudio) {
        auto* audioDest = pickTrack(seq, {}, true);
        if (audioDest && audioDest->kind == manduo::TrackKind::Audio && !audioDest->locked
            && !manduo::hasCollision(*audioDest, timeline)) {
            link = "lnk-" + newClipId("g");
        }
    }
    ops.emplace_back(manduo::InsertClip{dest->trackId, newClipId("ins-v"), id, timeline, srcStart, srcEnd, link});
    if (link) {
        auto* audioDest = pickTrack(seq, {}, true);
        ops.emplace_back(manduo::InsertClip{audioDest->trackId, newClipId("ins-a"), id, timeline, srcStart, srcEnd, link});
    }
    return commitOps(std::move(ops), "Insert asset");
}


#ifdef _WIN32
// Prefer a visible top-level HWND so IFileDialog/GetOpenFileName stay owned by the
// Manduo window. Show(nullptr) can place the modal picker behind frameless /
// high-DPI windows and leave the UI thread frozen until that invisible dialog ends.
static QWindow* nativeDialogOwnerWindow()
{
    // Prefer the Manduo main window. focusWindow() is often the popup Menu that
    // is closing as the action runs; owning IFileDialog to that HWND leaves a
    // modal picker stranded after the menu destroys itself (invisible freeze).
    QWindow* best = nullptr;
    QWindow* titled = nullptr;
    for (auto* w : QGuiApplication::topLevelWindows()) {
        if (!w || !w->isVisible() || w->visibility() == QWindow::Minimized) continue;
        // Skip transient popups / menus: they are small or lack the app title.
        if (w->flags().testFlag(Qt::Popup) || w->flags().testFlag(Qt::ToolTip))
            continue;
        if (w->title().contains(QString::fromUtf8("剪辑台"))) {
            titled = w;
            break;
        }
        if (!best || (w->width() * w->height() > best->width() * best->height()))
            best = w;
    }
    if (titled) return titled;
    if (best) return best;
    if (auto* focused = QGuiApplication::focusWindow()) {
        if (focused->isVisible() && focused->visibility() != QWindow::Minimized
            && !focused->flags().testFlag(Qt::Popup))
            return focused;
    }
    return nullptr;
}

static HWND nativeDialogOwnerHwnd()
{
    if (auto* w = nativeDialogOwnerWindow())
        return reinterpret_cast<HWND>(w->winId());
    return nullptr;
}

static QString nativePickFolder(const wchar_t* title)
{
    IFileDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg))))
        return {};
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    if (title) dlg->SetTitle(title);
    const HWND owner = nativeDialogOwnerHwnd();
    const HRESULT shown = dlg->Show(owner);
    QString out;
    if (SUCCEEDED(shown)) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                out = QString::fromWCharArray(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dlg->Release();
    if (owner)
        SetForegroundWindow(owner);
    return out;
}

static QStringList nativeOpenMediaFiles()
{
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = nativeDialogOwnerHwnd();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrFilter = L"Media files\0*.mp4;*.mov;*.mkv;*.webm;*.m4v;*.avi;*.wav;*.mp3;*.aac;*.flac;*.m4a;*.jpg;*.jpeg;*.png;*.json\0All files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrTitle = L"\u5bfc\u5165\u7d20\u6750";
    if (!GetOpenFileNameW(&ofn)) {
        if (ofn.hwndOwner)
            SetForegroundWindow(ofn.hwndOwner);
        return {};
    }
    QStringList out;
    const wchar_t* p = buf.c_str();
    const QString first = QString::fromWCharArray(p);
    p += first.size() + 1;
    if (*p == L'\0') {
        out << first;
    } else {
        const QDir dir(first);
        while (*p) {
            const QString name = QString::fromWCharArray(p);
            out << QDir::cleanPath(dir.filePath(name));
            p += name.size() + 1;
        }
    }
    if (ofn.hwndOwner)
        SetForegroundWindow(ofn.hwndOwner);
    return out;
}
#else
static QString nativePickFolder(const wchar_t*) { return {}; }
static QStringList nativeOpenMediaFiles() { return {}; }
#endif


// --- project switch / recent helpers (PLAN 20261205T164433) ---
static QString g_settingsFileOverride;

QSettings Backend::appSettings() const {
    if (!settingsFileOverride_.isEmpty())
        return QSettings(settingsFileOverride_, QSettings::IniFormat);
    if (!g_settingsFileOverride.isEmpty())
        return QSettings(g_settingsFileOverride, QSettings::IniFormat);
    return QSettings(QStringLiteral("BGXiong"), QStringLiteral("Manduo"));
}

void Backend::setSettingsFileForTest(const QString& path) {
    settingsFileOverride_ = path;
    g_settingsFileOverride = path;
    loadRecentProjects();
}

QString Backend::normalizeProjectDir(const QString& path) const {
    if (path.trimmed().isEmpty()) return {};
    QFileInfo info(path);
    QString abs = info.exists() ? info.canonicalFilePath() : QFileInfo(QDir::cleanPath(path)).absoluteFilePath();
    if (abs.isEmpty()) abs = QDir::cleanPath(path);
#ifdef Q_OS_WIN
    abs.replace(QLatin1Char('/'), QLatin1Char('\\'));
    // Drop long-path prefix for stable compare while keeping usable path elsewhere.
    if (abs.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive))
        abs = QStringLiteral("\\\\") + abs.mid(8);
    else if (abs.startsWith(QStringLiteral("\\\\?\\"), Qt::CaseInsensitive))
        abs = abs.mid(4);
#endif
    while (abs.size() > 3 && (abs.endsWith(QLatin1Char('\\')) || abs.endsWith(QLatin1Char('/'))))
        abs.chop(1);
    return abs;
}

bool Backend::sameProjectDir(const QString& a, const QString& b) const {
    const auto na = normalizeProjectDir(a);
    const auto nb = normalizeProjectDir(b);
    if (na.isEmpty() || nb.isEmpty()) return false;
#ifdef Q_OS_WIN
    return QString::compare(na, nb, Qt::CaseInsensitive) == 0;
#else
    return na == nb;
#endif
}

bool Backend::isManagedCanvas() const {
    return session_ && isCanvasProjectId(liveCanvasId_) && manduo::library::managedKey(projectPath()) == liveCanvasId_;
}

bool Backend::isCanvasSnapshotPath(const QString& path) const {
    const auto info=QFileInfo(path);
    return isCanvasProjectId(info.fileName()) && !info.isSymLink() && !info.isJunction()
        && sameProjectDir(info.absolutePath(),canvasProjectsPath());
}

bool Backend::isInternalManagedPath(const QString& path) const {
    const auto norm = normalizeProjectDir(path);
    if (norm.isEmpty()) return false;
    QStringList roots;
    const auto storage = canvasProjectsPath();
    if (!storage.isEmpty()) roots << storage;
    const auto saves = storage.isEmpty() ? QString() : QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath(QStringLiteral("canvas-saves"));
    if (!saves.isEmpty()) roots << saves;
    for (const auto& rootRaw : roots) {
        const auto root = normalizeProjectDir(rootRaw);
        if (root.isEmpty()) continue;
        if (sameProjectDir(norm, root)) return true;
#ifdef Q_OS_WIN
        const QChar sep = QLatin1Char('\\');
        if (norm.startsWith(root + sep, Qt::CaseInsensitive)) return true;
#else
        if (norm.startsWith(root + QLatin1Char('/'))) return true;
#endif
    }
    return false;
}

QString Backend::mapProjectError(const QString& detail) const {
    const auto d = detail.toLower();
    if (d.startsWith("package missing media") || d.startsWith("package changed media"))
        return QStringLiteral("工程包未生成，请重新链接缺失或已变化的素材后再试。%1").arg(detail.section(": ",1));
    if (d.contains("missing project.manduo"))
        return QStringLiteral("所选目录不是剪辑工程（缺少 project.manduo）。请选择含工程库的文件夹，或改用「新建工程」。");
    if (d.contains("refusing to overwrite") || d.contains("already in progress"))
        return QStringLiteral("该目录已有工程库，不能覆盖。请另选空目录，或改用「打开工程」。");
    if (d.contains("unsupported schema_version"))
        return QStringLiteral("工程库版本较新，当前剪辑台无法打开。请升级软件后再试。");
    if (d.contains("project table is empty") || d.contains("database disk image is malformed") || d.contains("file is not a database") || d.contains("sqlite"))
        return QStringLiteral("工程库损坏或无法读取。原文件未改动，请检查磁盘或从备份恢复。");
    if (d.contains("permission") || d.contains("access") || d.contains("denied") || d.contains("read-only") || d.contains("readonly"))
        return QStringLiteral("没有权限访问该工程目录。请检查磁盘是否只读或需要授权。");
    if (d.contains("project already open"))
        return QStringLiteral("该工程已在其他会话中打开。请先关闭另一窗口，或选择其他目录。");
    if (detail.trimmed().isEmpty())
        return QStringLiteral("无法打开工程。");
    return QStringLiteral("无法打开工程：%1").arg(detail);
}

void Backend::clearPendingSwitch() {
    pendingSwitch_ = {};
}

void Backend::clearCanvasBindingKeepBridge() {
    liveCanvasId_.clear();
    appliedContentFingerprint_.clear();
    appliedGraphFingerprint_.clear();
    liveCanvasName_.clear();
    canvasName_ = QStringLiteral("未选画布");
    savedCanvasRevision_ = -1;
    savedCanvasMediaEdits_ = canvasMediaEdits_ = 0;
    pendingCanvas_ = {};
}

void Backend::loadRecentProjects() {
    QVariantList rows;
    auto settings = appSettings();
    const auto paths = settings.value(QStringLiteral("recentProjects")).toStringList();
    const auto current = normalizeProjectDir(projectPath());
    QMap<QString, int> nameCounts;
    for (const auto& raw : paths) {
        const auto base = QFileInfo(raw).fileName();
        nameCounts[base] = nameCounts.value(base) + 1;
    }
    for (const auto& raw : paths) {
        const auto norm = normalizeProjectDir(raw);
        if (norm.isEmpty()) continue;
        QVariantMap row;
        row.insert(QStringLiteral("path"), norm);
        const auto base = QFileInfo(norm).fileName();
        QString label = base.isEmpty() ? norm : base;
        if (nameCounts.value(base) > 1) {
            const auto parent = QFileInfo(norm).dir().dirName();
            if (!parent.isEmpty() && parent != QStringLiteral(".") && parent != QStringLiteral("/"))
                label = parent + QStringLiteral(" / ") + base;
            else
                label = norm;
        }
        row.insert(QStringLiteral("label"), label);
        row.insert(QStringLiteral("current"), !current.isEmpty() && sameProjectDir(norm, current));
        row.insert(QStringLiteral("missing"), !QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo"))));
        rows.push_back(row);
    }
    if (rows != recentProjects_) {
        recentProjects_ = rows;
        emit recentProjectsChanged();
    } else {
        recentProjects_ = rows;
        emit recentProjectsChanged();
    }
}

void Backend::refreshRecentProjects() { loadRecentProjects(); }

void Backend::rememberRecentIfEligible(const QString& path) {
    rememberRecentProject(path);
}

void Backend::rememberRecentProject(const QString& path) {
    if (!rememberRecentEnabled_) return;
    const auto norm = normalizeProjectDir(path);
    if (norm.isEmpty() || isInternalManagedPath(norm)) return;
    if (!QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo")))) return;

    const auto lockDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(lockDir);
    QLockFile lock(QDir(lockDir.isEmpty() ? QDir::tempPath() : lockDir).filePath(QStringLiteral("recent-projects.lock")));
    if (!lock.tryLock(2000)) {
        refresh(QStringLiteral("最近工程列表正忙，工程已打开但未能更新列表"));
        loadRecentProjects();
        return;
    }
    auto settings = appSettings();
    auto list = settings.value(QStringLiteral("recentProjects")).toStringList();
    QStringList next;
    next << norm;
    for (const auto& item : list) {
        const auto n = normalizeProjectDir(item);
        if (n.isEmpty() || sameProjectDir(n, norm)) continue;
        next << n;
        if (next.size() >= 10) break;
    }
    auto known=settings.value("libraryProjects").toStringList();
    known.removeAll(norm);
    known.prepend(norm);
    settings.setValue("libraryProjects",known);
    settings.setValue(QStringLiteral("recentProjects"), next);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        refresh(QStringLiteral("最近工程列表写入失败，工程已打开"));
    loadRecentProjects();
}

void Backend::removeRecentProject(const QString& path) {
    const auto norm = normalizeProjectDir(path);
    const auto lockDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(lockDir);
    QLockFile lock(QDir(lockDir.isEmpty() ? QDir::tempPath() : lockDir).filePath(QStringLiteral("recent-projects.lock")));
    if (!lock.tryLock(2000)) {
        refresh(QStringLiteral("最近工程列表正忙，请稍后重试移除"));
        return;
    }
    auto settings = appSettings();
    auto list = settings.value(QStringLiteral("recentProjects")).toStringList();
    QStringList next;
    for (const auto& item : list) {
        const auto n = normalizeProjectDir(item);
        if (n.isEmpty() || sameProjectDir(n, norm)) continue;
        next << n;
    }
    settings.setValue(QStringLiteral("recentProjects"), next);
    settings.sync();
    loadRecentProjects();
    refresh(QStringLiteral("已从最近工程移除"));
}

bool Backend::switchBlockedByBusy(QString* reason) const {
    if (canvasBusy() || !pendingCanvas_.isEmpty() || importing() || libraryCleaning_) {
        if (reason) *reason = QStringLiteral("正在同步或保存，请稍候再切换工程");
        return true;
    }
    if (agentRunActive()) {
        if (reason) *reason = QStringLiteral("粗剪仍在进行，请先在原工程终止后再切换");
        return true;
    }
    return false;
}

bool Backend::preflightDirectory(SwitchPurpose purpose, const QString& path, QString* error) const {
    const auto norm = normalizeProjectDir(path);
    if (norm.isEmpty()) {
        if (error) *error = QStringLiteral("请选择有效的工程目录");
        return false;
    }
    if (isInternalManagedPath(norm) && !(purpose==SwitchPurpose::OpenDir
            && (!manduo::library::managedKey(norm).isEmpty() || isCanvasSnapshotPath(norm)))) {
        if (error) *error = QStringLiteral("这是画布工作目录，请用「同步画布」返回宿主画布，不要当作独立工程打开或新建");
        return false;
    }
    if (purpose == SwitchPurpose::CreateDir) {
        if (session_ && sameProjectDir(norm, projectPath())) {
            if (error) *error = QStringLiteral("不能在当前工程目录上新建工程，请另选目录");
            return false;
        }
        if (QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo")))) {
            if (error) *error = QStringLiteral("该目录已有工程库，不能覆盖。请另选空目录，或改用「打开工程」。");
            return false;
        }
        return true;
    }
    if (purpose == SwitchPurpose::OpenDir) {
        if (!QFileInfo(norm).isDir()) {
            if (error) *error = QStringLiteral("所选路径不是文件夹");
            return false;
        }
        if (!QFileInfo::exists(QDir(norm).filePath(QStringLiteral("project.manduo")))) {
            if (error) *error = QStringLiteral("所选目录不是剪辑工程（缺少 project.manduo）。请选择含工程库的文件夹，或改用「新建工程」。");
            return false;
        }
        return true;
    }
    if (error) *error = QStringLiteral("未知操作");
    return false;
}

bool Backend::commitIndependentDirectory() {
    if (pendingSwitch_.purpose != SwitchPurpose::OpenDir && pendingSwitch_.purpose != SwitchPurpose::CreateDir)
        return false;
    const auto path = pendingSwitch_.targetPath;
    const bool remember = pendingSwitch_.rememberRecent;
    const auto format = pendingSwitch_;
    const auto purpose = pendingSwitch_.purpose;
    clearPendingSwitch();

    if (session_ && sameProjectDir(path, projectPath()) && purpose == SwitchPurpose::OpenDir) {
        refresh(QStringLiteral("已在当前工程"));
        loadRecentProjects();
        return true;
    }

    QString err;
    if (!preflightDirectory(purpose, path, &err)) {
        refresh(err);
        return false;
    }
    if (switchBlockedByBusy(&err)) {
        refresh(err);
        return false;
    }

    bool ok = false;
    if (purpose == SwitchPurpose::CreateDir) {
        const auto name = QFileInfo(path).fileName();
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ok = createProject(path,id,name.isEmpty() ? QStringLiteral("未命名工程") : name,
                           format.width,format.height,format.num,format.den);
        if (ok && !format.media.isEmpty()) queuePaths(format.media);
    } else {
        ok = openProject(path);
    }
    if (!ok) {
        // create/open already refreshed with mapped Chinese error
        return false;
    }
    if (isManagedCanvas()) {
        refresh(QStringLiteral("已打开画布项目"));
        return true;
    }
    clearCanvasBindingKeepBridge();
    // create/open already called activateProject; re-assert independent binding + name from store
    if (session_) {
        canvasName_ = QStringLiteral("未选画布");
        liveCanvasId_.clear();
        liveCanvasName_.clear();
        emit projectChanged();
    }
    if (remember) rememberRecentProject(path);
    else loadRecentProjects();
    refresh(purpose == SwitchPurpose::CreateDir ? QStringLiteral("已新建工程") : QStringLiteral("已打开工程"));
    return true;
}

void Backend::continuePendingSwitch() {
    if (pendingSwitch_.purpose == SwitchPurpose::None) return;
    if (pendingSwitch_.purpose == SwitchPurpose::Close) {
        clearPendingSwitch();
        emit canvasCloseApproved();
        return;
    }
    if (pendingSwitch_.purpose == SwitchPurpose::Sync) {
        // pendingCanvas_ already set; finish by switching
        clearPendingSwitch();
        switchToPendingCanvas();
        return;
    }
    if (pendingSwitch_.purpose == SwitchPurpose::OpenDir || pendingSwitch_.purpose == SwitchPurpose::CreateDir) {
        QString err;
        if (canvasBusy()) {
            refresh(QStringLiteral("正在同步或保存，请稍候再切换工程"));
            clearPendingSwitch();
            return;
        }
        if (agentRunActive()) {
            refresh(QStringLiteral("粗剪仍在进行，请先在原工程终止后再切换"));
            clearPendingSwitch();
            return;
        }
        if (!preflightDirectory(pendingSwitch_.purpose, pendingSwitch_.targetPath, &err)) {
            refresh(err);
            clearPendingSwitch();
            return;
        }
        commitIndependentDirectory();
    }
}

void Backend::askLeaveCanvasOrContinue() {
    if (canvasDirty()) {
        const char* purpose = "switch";
        if (pendingSwitch_.purpose == SwitchPurpose::Close) purpose = "close";
        else if (pendingSwitch_.purpose == SwitchPurpose::Sync) purpose = "sync";
        emit confirmCanvasChange(projectName(), QString::fromUtf8(purpose));
        return;
    }
    continuePendingSwitch();
}

bool Backend::beginUserDirectoryAction(SwitchPurpose purpose, const QString& directPath, bool allowPicker,int width,int height,int num,int den,QStringList media) {
    QString reason;
    if (pendingSwitch_.purpose != SwitchPurpose::None) {
        refresh(QStringLiteral("请先完成当前的工程切换或保存确认"));
        return false;
    }
    if (switchBlockedByBusy(&reason)) {
        refresh(reason);
        return false;
    }
    // Occupy intent before nested native dialog.
    pendingSwitch_.width=width;
    pendingSwitch_.height=height;
    pendingSwitch_.num=num;
    pendingSwitch_.den=den;
    pendingSwitch_.media=std::move(media);
    pendingSwitch_.purpose = purpose;
    pendingSwitch_.targetPath.clear();
    pendingSwitch_.sourceRoot = projectPath();
    pendingSwitch_.serial = ++switchSerial_;
    pendingSwitch_.rememberRecent = true;
    pendingSwitch_.savingContinuation = false;

    QString path = directPath;
    if (path.isEmpty() && allowPicker) {
        const wchar_t* title = purpose == SwitchPurpose::CreateDir ? L"新建工程目录" : L"打开工程";
        path = nativePickFolder(title);
        if (path.isEmpty()) {
            clearPendingSwitch();
            return false; // cancel: no message
        }
    }
    if (path.isEmpty()) {
        clearPendingSwitch();
        refresh(QStringLiteral("请选择工程目录"));
        return false;
    }
    path = normalizeProjectDir(path);
    QString err;
    if (!preflightDirectory(purpose, path, &err)) {
        clearPendingSwitch();
        refresh(err);
        return false;
    }
    if (purpose == SwitchPurpose::OpenDir && session_ && sameProjectDir(path, projectPath())) {
        clearPendingSwitch();
        refresh(QStringLiteral("已在当前工程"));
        loadRecentProjects();
        return true;
    }
    // Re-check busy after dialog
    if (switchBlockedByBusy(&err)) {
        clearPendingSwitch();
        refresh(err);
        return false;
    }
    pendingSwitch_.targetPath = path;
    askLeaveCanvasOrContinue();
    return true;
}

bool Backend::createWithFormat(int width,int height,int num,int den) {
    if (num<=0 || den<=0 || double(num)/den>240) return false;
    return beginUserDirectoryAction(SwitchPurpose::CreateDir,{},true,width,height,num,den);
}

void Backend::createFromVideo() {
#ifdef MANDUO_HAS_MEDIA
    const auto files=nativeOpenMediaFiles();
    if (files.isEmpty()) return;
    auto* job=new QFutureWatcher<manduo::media::SourceInfo>(this);
    const auto serial=switchSerial_;
    refresh(QStringLiteral("正在读取首条视频规格"));
    connect(job,&QFutureWatcher<manduo::media::SourceInfo>::finished,this,[=,this] {
        auto info=job->result();
        job->deleteLater();
        if (serial!=switchSerial_) return;
        if (!info.video || !info.frames || !info.width || !info.height) {
            refresh(QStringLiteral("请选择可读取的视频"));
            return;
        }
        if (std::abs(info.rotation)%180==90) std::swap(info.width,info.height);
        beginUserDirectoryAction(SwitchPurpose::CreateDir,{},true,info.width,info.height,
                                 int(info.fps.num),int(info.fps.den),files);
    });
    job->setFuture(QtConcurrent::run([file=files.first()] {
        try { return manduo::media::probeLocal(manduo::pathFromUtf8(file.toStdString())); }
        catch (...) { return manduo::media::SourceInfo{}; }
    }));
#endif
}

bool Backend::createProjectPrompt(const QString& fallbackPath)
{
    if (!fallbackPath.isEmpty())
        return beginUserDirectoryAction(SwitchPurpose::CreateDir, fallbackPath, false);
    return beginUserDirectoryAction(SwitchPurpose::CreateDir, {}, true);
}

bool Backend::openProjectPrompt(const QString& fallbackPath)
{
    if (!fallbackPath.isEmpty())
        return beginUserDirectoryAction(SwitchPurpose::OpenDir, fallbackPath, false);
    return beginUserDirectoryAction(SwitchPurpose::OpenDir, {}, true);
}

bool Backend::openRecentProject(const QString& path)
{
    return beginUserDirectoryAction(SwitchPurpose::OpenDir, path, false);
}

bool Backend::renameAsset(const QString& assetVersionId, const QString& alias)
{
    if (!session_ || assetVersionId.isEmpty() || alias.trimmed().isEmpty()) return false;
    manduo::CommitResult result;
    try {
        result = session_->store().commitAlias(assetVersionId.toStdString(), alias.trimmed().toStdString(),
                                                      "ui-alias-" + std::to_string(session_->store().currentRevision() + 1));
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    }
    invalidateNames();
    refresh(result.ok ? ("Renamed to " + alias.trimmed() + " revision " + QString::number(result.newRevision))
                      : QString::fromStdString(result.error ? result.error->message : "rename failed"));
    return result.ok;
}

QString Backend::assetAlias(const QString& assetVersionId) const
{
    if (!session_ || assetVersionId.isEmpty()) return {};
    if (auto rec = session_->store().getAsset(assetVersionId.toStdString()))
        return QString::fromStdString(rec->alias);
    return {};
}

int Backend::sourceDurationFrames() const { return sourceLength_; }

bool Backend::importPrompt()
{
    try {
        const auto files = nativeOpenMediaFiles();
        if (files.isEmpty()) return false;
        bool imported = false;
        QStringList media;
        for (const auto& path : files) {
            if (QFileInfo(path).suffix().compare("json", Qt::CaseInsensitive) == 0)
                imported = importCanvasFile(path) || imported;
            else media.append(path);
        }
        return (!media.isEmpty() && queuePaths(media)) || imported;
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

namespace {
using ImportRecord = manduo::project::AssetVersionRecord;
std::optional<ImportRecord> prepareImport(const QString& raw) {
    QFileInfo fi(raw);
    if (!fi.isFile()) return {};
    const auto originalSize = fi.size();
    const auto originalTime = fi.lastModified();
    ImportRecord rec;
    rec.assetVersionId = "imp-" + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    rec.sourceNodeId = rec.assetVersionId;
    rec.alias = fi.completeBaseName().toStdString();
    rec.originalPath = fi.absoluteFilePath().toStdString();
    rec.mediaObjectId = "media-" + rec.assetVersionId;
    rec.isCurrent = true;
    rec.canvasKind = "imported";
    rec.byteSize = originalSize;
    const auto path = manduo::pathFromUtf8(*rec.originalPath);
#ifdef MANDUO_HAS_MEDIA
    const auto info = manduo::media::probeLocal(path);
    if (info.frames <= 0 || !(info.still || info.video || info.audio)) return {};
    rec.sourceIdentity=manduo::project::sourceIdentity(info,path);
    rec.kind = info.still ? manduo::project::MediaKind::Image :
               info.video ? manduo::project::MediaKind::Video : manduo::project::MediaKind::Audio;
    rec.hasAudio = info.audio;
    rec.durationTicks = info.duration;
    rec.timeBase = info.timeBase;
    if (info.audio) { rec.sampleRate = info.sampleRate; rec.channels = info.channels; }
    if (info.width>0) { rec.width = info.width; rec.height = info.height; }
#else
    return {};
#endif
    rec.sha256 = manduo::project::sha256File(path);
    fi.refresh();
    if (rec.sha256->empty() || !fi.isFile() || fi.size()!=originalSize || fi.lastModified()!=originalTime) return {};
    return rec;
}

int nextImportIndex(manduo::project::ProjectStore& store) {
    manduo::project::SearchQuery q;
    q.scope = "current";
    q.limit = -1;
    int shot = 0;
    for (const auto& hit : store.search(q))
        if (hit.shotIndex && *hit.shotIndex >= shot) shot = *hit.shotIndex + 1;
    return shot;
}
}

QStringList Backend::voiceDevices() const {
    QStringList names;
#ifdef MANDUO_HAS_MEDIA
    for (const auto& name:manduo::media::Engine::inputDevices()) names<<QString::fromStdString(name);
#endif
    return names;
}

void Backend::releaseInput() {
    voiceTimer_.stop();
#ifdef MANDUO_HAS_MEDIA
    manduo::media::Engine::stopInput(inputId_);
#endif
    inputId_=0;
}

bool Backend::beginVoice(const QString& name,int count,int delay,bool retake) {
    if (!session_ || take_ || count<0 || count>10 || delay<0 || delay>2000) return false;
    const auto path=QDir(projectPath()).filePath("media");
    if (!QDir().mkpath(path)) {refresh("工程目录不可写");return false;}
    auto file=std::make_unique<QTemporaryFile>(path+"/.voice-XXXXXX.wav");
    if (!file->open() || file->write(QByteArray(44,0))!=44) {refresh("无法创建录音文件");return false;}
    pause();
    activateMonitor("program");
    take_=std::move(file);
    voiceStart_=playhead_;
    voiceRevision_=revision();
    voiceLoop_=monitor_[1].loop;
    voiceName_=name;
    voiceCount_=count;
    voiceSkip_=delay*96;
    retake_=retake;
    voiceClock_.restart();
    voiceTimer_.start(40);
    voiceTick();
    return bool(take_);
}

bool Backend::pumpVoice() {
#ifdef MANDUO_HAS_MEDIA
    char data[16384];
    for (;;) {
        int n=manduo::media::Engine::readInput(inputId_,data,sizeof data);
        if (n<0 || take_->size()>4000000000LL) return false;
        if (!n) return true;
        int skip=std::min(n,voiceSkip_);
        voiceSkip_-=skip;
        if (n>skip && take_->write(data+skip,n-skip)!=n-skip) return false;
    }
#else
    return false;
#endif
}

void Backend::voiceTick() {
    if (!take_) return;
    const auto remain=voiceCount_-voiceClock_.elapsed()/1000;
    QString text;
    if (!inputId_ && remain>0) text=QString("倒数 %1").arg(remain);
    else {
        if (!inputId_) {
#ifdef MANDUO_HAS_MEDIA
            inputId_=manduo::media::Engine::startInput(voiceName_.toStdString());
#endif
            if (!inputId_) {endVoice(false);refresh("无法打开输入设备，请检查麦克风权限和设备");return;}
            monitor_[1].loop=0;
            if (voiceStart_<programLength_-1) togglePlay();
        }
        if (!pumpVoice()) {endVoice(true);refresh("录音中断，请检查设备和磁盘空间");return;}
        text=QString("正在录音 %1 秒").arg((take_->size()-44)/96000.,0,'f',1);
    }
    if (text!=voiceLabel_) {voiceLabel_=text;emit voiceChanged();}
}

bool Backend::endVoice(bool keep) {
    if (!take_) return false;
    if (inputId_ && keep) pumpVoice();
    releaseInput();
    auto file=std::move(take_);
    pause();
    monitor_[1].loop=voiceLoop_;
    setPlayhead(voiceStart_);
    voiceLabel_.clear();
    emit voiceChanged();
    if (!keep) return true;
    const quint32 bytes=quint32(file->size()-44);
    if (!bytes || !file->seek(0)) {refresh("未录到声音数据，请重试");return false;}
    QDataStream wav(file.get());
    wav.setByteOrder(QDataStream::LittleEndian);
    wav.writeRawData("RIFF",4);
    wav<<quint32(36+bytes);
    wav.writeRawData("WAVEfmt ",8);
    wav<<quint32(16)<<quint16(1)<<quint16(1)<<quint32(48000)<<quint32(96000)<<quint16(2)<<quint16(16);
    wav.writeRawData("data",4);
    wav<<bytes;
    if (wav.status()!=QDataStream::Ok || !file->flush()) {refresh("写入录音失败，请检查磁盘空间");return false;}
    file->close();
    try {
        auto rec=prepareImport(file->fileName());
        if (!rec) {refresh("录音无法解码，请重试");return false;}
        auto& store=session_->store();
        auto seq=store.loadSequence(store.sequenceIds().front());
        const auto frames=rec->frames(seq.frameRate);
        if (frames<=0) {refresh("录音过短，请重试");return false;}
        const auto name=QString::fromStdString(rec->assetVersionId)+".wav";
        const auto dest=QDir(projectPath()).filePath("media/"+name);
        if (!file->rename(dest)) {refresh("无法保存旁白，请检查工程目录");return false;}
        rec->alias=("旁白 "+QDateTime::currentDateTime().toString("HH-mm-ss")).toStdString();
        rec->originalPath=dest.toStdString();
        rec->relativePath=("media/"+name).toStdString();
        rec->shotIndex=nextImportIndex(store);
        store.upsertAsset(*rec);
        file->setAutoRemove(false);
        ++canvasMediaEdits_;
        if (seq.revision!=voiceRevision_) {refresh("工程已变更，录音已放入素材箱");return true;}
        int n=int(seq.audioTracks.size());
        std::string id;
        do {id="A"+std::to_string(++n);} while (manduo::findTrack(seq,id));
        std::vector<manduo::Command> ops;
        if (retake_) for (const auto& track:seq.audioTracks) {
            if (!track.locked && track.clips.size()==1 && track.clips.front().assetVersionId==priorVoice_ &&
                track.clips.front().timeline.begin==voiceStart_) ops.emplace_back(manduo::SetTrackMute{track.trackId,true});
        }
        ops.emplace_back(manduo::AddTrack{id,manduo::TrackKind::Audio,-1});
        ops.emplace_back(manduo::InsertClip{id,newClipId("voice"),rec->assetVersionId,
            {voiceStart_,voiceStart_+frames},sourceFromFrames(0,seq.frameRate),sourceFromFrames(frames,seq.frameRate),std::nullopt});
        if (!commitOps(ops,"录制旁白",&seq)) {refresh("录音已保存在素材箱，请手动加入音轨");return false;}
        priorVoice_=rec->assetVersionId;
        return true;
    } catch (const std::exception&) {refresh("录音保存失败，请检查工程目录");return false;}
}

// Only used on our private, freshly encoded PCM16 WAV. Reverse whole sample
// frames so channel order is preserved. Failed/cancelled staging files are discarded.
static bool reverseStagedPcm(const QString& path, const std::atomic_bool& cancelled) {
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite)) return false;
    const auto header=file.read(12);
    if (header.size()!=12 || !header.endsWith("WAVE") ||
        (!header.startsWith("RIFF") && !header.startsWith("RF64"))) return false;
    int stride=0;
    while (!cancelled) {
        const auto chunk=file.read(8);
        if (chunk.size()!=8) return false;
        const qint64 size=qFromLittleEndian<quint32>(chunk.constData()+4);
        const auto start=file.pos();
        if (chunk.startsWith("fmt ")) {
            auto fmt=file.read(16);
            if (size<16 || fmt.size()!=16 || qFromLittleEndian<quint16>(fmt.constData()+14)!=16) return false;
            stride=qFromLittleEndian<quint16>(fmt.constData()+12);
            if (stride!=2*qFromLittleEndian<quint16>(fmt.constData()+2)) return false;
        } else if (chunk.startsWith("data")) {
            // The muxer writes data last. RF64 uses a sentinel chunk size.
            qint64 left=start, right=file.size();
            if (!stride || (right-left)%stride || (size!=right-left && size!=0xffffffffLL)) return false;
            auto readReversed=[&](qint64 offset,qint64 bytes,QByteArray& block) {
                if (!file.seek(offset)) return false;
                block=file.read(bytes);
                if (block.size()!=bytes) return false;
                auto* p=block.data();
                for (qint64 i=0,j=bytes-stride;i<j;i+=stride,j-=stride)
                    std::swap_ranges(p+i,p+i+stride,p+j);
                return true;
            };
            while (right-left>stride) {
                if (cancelled) return false;
                const auto bytes=std::min<qint64>(262144/stride,(right-left)/stride/2)*stride;
                right-=bytes;
                QByteArray a,b;
                if (!readReversed(left,bytes,a) || !readReversed(right,bytes,b) ||
                    !file.seek(left) || file.write(b)!=bytes ||
                    !file.seek(right) || file.write(a)!=bytes) return false;
                left+=bytes;
            }
            return !cancelled && file.flush();
        }
        if (!file.seek(start+size+(size&1))) return false;
    }
    return false;
}

// A retimed asset is a new, self-contained original in the project. All tools
// (including older clients) consume its ordinary 1:1 source coordinates.
bool Backend::processClip(const QString& action,double parameter,bool pitch) {
    if (!session_ || processing_ || !std::isfinite(parameter)) return false;
    const bool speed=action=="speed",reverse=action=="reverse",freeze=action=="freeze";
    const bool denoise=action=="denoise",normalize=action=="normalize";
    if ((!speed && !reverse && !freeze && !denoise && !normalize) ||
        (speed && (parameter<.5 || parameter>2)) || (denoise && (parameter<.01 || parameter>97)) ||
        (normalize && (parameter< -36 || parameter> -5))) {refresh("请检查处理参数");return false;}
    const auto ff=QStandardPaths::findExecutable("ffmpeg");
    if (ff.isEmpty()) {refresh("请安装 FFmpeg 并将其加入 PATH 后重试");return false;}
    auto target=session_;
    auto& store=target->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    auto* clip=resolveTargetClip(seq);
    if (!clip) {refresh("请先选择片段");return false;}
    if ((speed || reverse || freeze) && clip->speed && !clip->speed->keys.empty()) {refresh("请先清除坡度变速后再使用旧版变速/倒放/定格");return false;}
    const auto asset=store.getAsset(clip->assetVersionId);
    if (!asset || !asset->originalPath || !asset->kind || asset->kind==manduo::project::MediaKind::Image) {
        refresh("请选择已连接的视频或声音");return false;
    }
    const bool video=asset->kind==manduo::project::MediaKind::Video;
    const bool audio=!video || asset->hasAudio;
    if ((freeze && !video) || ((denoise || normalize) && !audio)) {refresh("此素材没有所需的媒体流");return false;}
    const auto members=linkGroupCopies(seq,*clip);
    const auto length=clip->timeline.duration();
    const auto fps=seq.frameRate;
    const double factor=speed?parameter:1.;
    const int64_t frames=std::max<int64_t>(1,qRound64(length/factor));
    const int64_t slot=std::clamp<int64_t>(playhead_-clip->timeline.begin,0,length-1);
    const int64_t source=manduo::ticksToProjectFrame(clip->sourceStart.pts,clip->sourceStart.timeBase,fps);
    for (const auto& m:members) {
        const auto* track=findTrack(seq,m.trackId);
        if (!track || track->locked || m.timeline!=clip->timeline || m.assetVersionId!=clip->assetVersionId ||
            m.sourceStart!=clip->sourceStart || m.sourceEnd!=clip->sourceEnd) {
            refresh("请先解锁轨道并检查音画关联");return false;
        }
        for (const auto& other:track->clips) if (other.clipId!=m.clipId &&
            other.timeline.overlaps({m.timeline.begin,m.timeline.begin+frames})) {
            refresh("变速后空间不足，请先移开后续片段");return false;
        }
    }
    const auto origin=QString::fromStdString(*asset->originalPath);
    const auto dir=QDir(projectPath()).filePath("media");
    if (!QDir().mkpath(dir)) {refresh("工程媒体目录不可写");return false;}
    auto stage=std::make_shared<QTemporaryDir>(QDir(projectPath()).filePath(".processing-XXXXXX"));
    if (!stage->isValid()) {refresh("无法创建处理目录");return false;}
    const auto path=stage->filePath(video?"derived.mov":"derived.wav");
    const auto start=clip->sourceStart.pts*clip->sourceStart.timeBase.toDouble();
    const auto expected=asset->sha256.value_or("");
    const auto key=asset->assetVersionId;
    const auto label=QString::fromStdString(asset->alias)+" · "+(freeze?"定格":reverse?"倒放":speed?QString::number(factor)+"×":denoise?"降噪":"响度归一");
    auto token=processing_=std::make_shared<std::atomic_bool>(false);
    auto* worker=new QFutureWatcher<std::optional<ImportRecord>>(this);
    connect(worker,&QFutureWatcher<std::optional<ImportRecord>>::finished,this,[=,this] {
        auto result=worker->result();
        worker->deleteLater();
        if (processing_==token) {processing_.reset();emit processingClipChanged();}
        if (target!=session_) return;
        if (*token) {refresh("已取消处理");return;}
        if (!result || result->frames(fps)<frames) {
            QFile log(stage->filePath("processing.log"));
            if (log.open(QIODevice::ReadOnly)) qWarning().noquote()<<log.read(4096);
            refresh("处理失败，请检查媒体、FFmpeg 能力及磁盘空间");return;
        }
        try {
            auto rec=*result;
            const auto name=QString::fromStdString(rec.assetVersionId)+(video?".mov":".wav");
            const auto dest=QDir(dir).filePath(name);
            if (!QFile::rename(stage->filePath(QFileInfo(path).fileName()),dest)) {refresh("无法保存处理结果，请检查工程目录");return;}
            rec.originalPath=dest.toStdString();
            rec.relativePath=("media/"+name).toStdString();
            rec.alias=label.toStdString();
            rec.shotIndex=nextImportIndex(target->store());
            rec.intent=nlohmann::json{{"sourceAsset",key},{"sourceFrame",source},{"length",length},{"outputFrames",frames},
                {"action",action.toStdString()},{"parameter",parameter},{"keepPitch",pitch},{"freezeSlot",slot}}.dump();
            target->store().upsertAsset(rec);
            ++canvasMediaEdits_;
            if (seq.revision!=target->store().currentRevision()) {refresh("工程已变更，处理结果已放入素材箱");return;}
            std::vector<manduo::Command> ops;
            auto begin=sourceFromFrames(0,fps),end=sourceFromFrames(frames,fps);
            for (const auto& c:members) {
                ops.emplace_back(manduo::ReplaceClip{c.clipId,rec.assetVersionId,begin,end});
                ops.emplace_back(manduo::TrimClip{c.clipId,{c.timeline.begin,c.timeline.begin+frames},begin,end});
                if (!c.transform.keys.empty()) {
                    auto fx=c.transform;
                    fx.keys.clear();
                    // Sample on the same grid as the generated frames. This also
                    // handles reverse holds without changing either original handle.
                    for (int64_t i=0;i<frames;++i) {
                        auto k=manduo::motionAt(c.transform,source+(freeze?slot:reverse?length-1-i:std::min<double>(length-1,i*factor)));
                        k.frame=i;
                        k.easing="linear";
                        fx.keys.push_back(k);
                    }
                    ops.emplace_back(manduo::SetTransform{c.clipId,fx});
                }
            }
            if (!commitOps(std::move(ops),"Process",&seq)) refresh("替换未完成，结果保留在素材箱");
            else refresh(label);
        } catch (const std::exception& ex) {refresh(mapProjectError(QString::fromUtf8(ex.what())));}
    });
    emit processingClipChanged();
    refresh("正在处理 "+label);
    worker->setFuture(QtConcurrent::run([=]()->std::optional<ImportRecord> {
        try {
            auto number=[](double d){return QString::number(d,'f',9);};
            auto input=manduo::pathFromUtf8(origin.toStdString());
            const auto before=manduo::project::sha256File(input);
            if ((expected.size()==64 && before!=expected) || *token) return {};
            const auto hz=fps.toDouble();
            const auto rational=QString::number(fps.num)+"/"+QString::number(fps.den);
            const auto len=number(frames/hz);
            QStringList args{"-nostdin","-v","error","-xerror","-ss",number(start+(freeze?slot/hz:0.)),
                "-t",number((freeze?1:length)/hz),"-i",origin};
            auto encode=[&](const QStringList& params) {
                if (*token) return false;
                QProcess child;
                child.setStandardErrorFile(stage->filePath("processing.log"),QIODevice::Append);
                child.start(ff,params);
                if (!child.waitForStarted(10000)) return false;
                QElapsedTimer clock;
                clock.start();
                while (!child.waitForFinished(100)) {
                    if (*token || child.state()==QProcess::NotRunning || clock.elapsed()>90000+qint64(5000*frames/hz)) {
                        child.kill();child.waitForFinished();return false;
                    }
                }
                return !*token && child.exitStatus()==QProcess::NormalExit && child.exitCode()==0;
            };
            const auto videoOut=audio?stage->filePath("video.mov"):path;
            const auto audioOut=video?stage->filePath("sound.wav"):path;
            if (video) {
                QStringList filters{"fps="+rational};
                if (reverse) filters<<"reverse";
                if (freeze) filters<<"trim=end_frame=1";
                if (speed) filters<<("settb="+QString::number(fps.den)+"/"+QString::number(fps.num*10000))
                                  <<("setpts=floor(N*10000/"+number(factor)+")")<<("fps="+rational+":round=up");
                filters<<("tpad=stop_mode=clone:stop="+QString::number(frames))<<("trim=end_frame="+QString::number(frames))<<"setpts=PTS-STARTPTS";
                auto v=args;
                v<<"-map"<<"0:v:0"<<"-an"<<"-vf"<<filters.join(',')<<"-c:v"<<"libx264"<<"-preset"<<"veryfast"<<"-crf"<<"12"
                 <<"-frames:v"<<QString::number(frames)<<videoOut;
                // FFmpeg reverse buffers its complete input. Reverse bounded
                // source windows and join them from tail to head instead.
                const auto pixels=int64_t(asset->width.value_or(4096))*asset->height.value_or(2160);
                const auto chunk=std::clamp<int64_t>(64*1024*1024/std::max<int64_t>(1,pixels),1,120);
                if (reverse && frames>chunk) {
                    auto file=stage->filePath("parts.txt");
                    v.insert(v.size()-1,"-bf");
                    v.insert(v.size()-1,"0");
                    QFile list(file);
                    if (!list.open(QIODevice::WriteOnly)) return {};
                    for (int64_t end=frames;end>0;) {
                        const auto first=std::max<int64_t>(0,end-chunk);
                        const auto name=QString::number(end)+".mov";
                        auto part=v;
                        part[part.indexOf("-ss")+1]=number(start+first/hz);
                        part[part.indexOf("-t")+1]=number((end-first)/hz);
                        part[part.indexOf("-frames:v")+1]=QString::number(end-first);
                        part.last()=stage->filePath(name);
                        if (!encode(part)) return {};
                        list.write(("file '"+name+"'\nduration "+number((end-first)/hz)+"\n").toUtf8());
                        end=first;
                    }
                    list.close();
                    if (!encode({"-nostdin","-v","error","-xerror","-f","concat","-safe","1","-i",file,"-c","copy",videoOut})) return {};
                } else if (!encode(v)) return {};
            }
            if (audio) {
                QStringList filters{"aresample=48000"};
                if (freeze) filters<<"volume=0";
                if (speed && pitch) filters<<"atempo="+number(factor);
                if (speed && !pitch) filters<<"asetrate="+QString::number(qRound(48000*factor))<<"aresample=48000";
                if (denoise) filters<<"afftdn=nr="+number(parameter);
                if (normalize) filters<<("loudnorm=I="+number(parameter)+":TP=-1.5:LRA=11")<<"aresample=48000";
                filters<<"apad"<<("atrim=duration="+len)<<"asetpts=PTS-STARTPTS";
                auto a=args;
                a<<"-map"<<"0:a:0"<<"-vn"<<"-af"<<filters.join(',')<<"-c:a"<<"pcm_s16le"<<"-t"<<len<<audioOut;
                if (reverse) {
                    a.insert(a.size()-1,"-rf64");
                    a.insert(a.size()-1,"auto");
                }
                if (!encode(a) || (reverse && !reverseStagedPcm(audioOut,*token))) return {};
            }
            if (audio && video && !encode({"-nostdin","-v","error","-xerror","-i",videoOut,"-i",audioOut,
                                           "-map","0:v:0","-map","1:a:0","-c","copy",path})) return {};
            if (*token || manduo::project::sha256File(input)!=before) return {};
            return prepareImport(path);
        } catch (...) {return {};}
    }));
    return true;
}

void Backend::cancelImport() {
    if (importCancel_) {
        *importCancel_ = true;
        importCancel_.reset();
        emit importingChanged();
        emit importThumbsPrepared({});
        if (std::exchange(pendingDirectory_,false)) emit directoryImportFinished(false,QStringLiteral("已取消导入"));
    }
}

bool Backend::queueImport(const QVariant& urls, int atFrame, const QString& trackId) {
    return queuePaths(urlsToPaths(urls),atFrame,trackId);
}

bool Backend::queuePaths(const QStringList& paths, int atFrame, const QString& trackId,bool fromDirectory) {
    if (paths.isEmpty() || importing() || canvasBusy()) return false;
    if (paths.size()==1 && QFileInfo(paths.front()).isDir()) return importDirectory(paths.front());
    if (!session_ && !createMediaProject(QFileInfo(paths.front()).absolutePath())) return false;
    endThumbBatch();
    const auto target = session_;
    const auto cancel = importCancel_ = std::make_shared<std::atomic_bool>(false);
    emit importingChanged();
    emit importFlowStarted(QStringLiteral("正在分析 %1 项素材").arg(paths.size()));
    refresh(QStringLiteral("正在读取 %1 项素材").arg(paths.size()));
    struct Batch {
        int count = 0, next = 0;
        QString lastId;
        QStringList ids;
    };
    auto batch = std::make_shared<Batch>();
    using Job = QFutureWatcher<ImportRecord>;
    auto* job = new Job(this);
    connect(job,&Job::resultReadyAt,this,[this,job,target,batch,cancel](int i) {
        if (*cancel || session_!=target) return;
        try {
            auto rec = job->resultAt(i);
            auto& store = target->store();
            if (!batch->count) batch->next = nextImportIndex(store);
            rec.shotIndex = batch->next++;
            store.upsertAsset(rec);
            ++canvasMediaEdits_;
            ++batch->count;
            batch->lastId = QString::fromStdString(rec.assetVersionId);
            batch->ids.append(batch->lastId);
            if (batch->count%10==0) emit importFlowStarted(QStringLiteral("已分析 %1 项素材").arg(batch->count));
        } catch (const std::exception& e) {
            refresh(QStringLiteral("写入素材失败：%1").arg(QString::fromUtf8(e.what())));
            cancelImport();
        }
    });
    connect(job,&Job::finished,this,[this,job,batch,cancel,target,atFrame,trackId,total=paths.size(),fromDirectory] {
        job->deleteLater();
        if (session_!=target) return;
        if (importCancel_==cancel) { importCancel_.reset(); emit importingChanged(); }
        if (*cancel && importing()) return;
        try {
            if (batch->count) {
                if (!*cancel) selectAsset(batch->lastId);
                rebuildEngine();
                pullFrames();
            }
            if (*cancel) refresh(QStringLiteral("已停止导入，保留 %1 项").arg(batch->count));
            else if (batch->count!=total)
                refresh(QStringLiteral("已导入 %1 项，%2 项无法读取，请检查文件后重试").arg(batch->count).arg(total-batch->count));
            else if (atFrame>=0) {
                if (dropOnTimeline(batch->lastId,atFrame,trackId)) activateMonitor("program");
            } else refresh(QStringLiteral("已导入 %1 项到素材箱").arg(batch->count));
        } catch (const std::exception& e) {
            refresh(QString::fromUtf8(e.what()));
            *cancel=true;
            emit importThumbsPrepared({});
        }
        if (!*cancel) prepareImportThumbs(batch->ids);
        if (fromDirectory && std::exchange(pendingDirectory_,false)) {
            const bool ok=!*cancel && batch->count>0;
            emit directoryImportFinished(ok,ok?QString{}:statusText());
        }
    });
    job->setFuture(QtConcurrent::run([paths,cancel](QPromise<ImportRecord>& promise) {
        for (const auto& file : paths) {
            if (*cancel || promise.isCanceled()) break;
            try {
                auto rec = prepareImport(file);
                if (rec && !*cancel) promise.addResult(std::move(*rec));
            } catch (const std::exception&) { /* Failed items are counted at completion. */ }
        }
    }));
    return true;
}

bool Backend::importFiles(const QStringList& paths) {
    try {
    if (!session_) {
        refresh("Open or create a project before importing media");
        return false;
    }
    auto& store = session_->store();
    int n = 0;
    int nextShot = nextImportIndex(store);
    QString lastId;
    for (const auto& raw : paths) {
        auto prepared = prepareImport(raw);
        if (!prepared) continue;
        auto& rec = *prepared;
        rec.shotIndex = nextShot++;
        store.upsertAsset(rec);
        lastId = QString::fromStdString(rec.assetVersionId);
        n++;
    }
    if (n == 0) {
        refresh(QStringLiteral("无法读取素材，请检查文件或重新关联"));
        return false;
    }
    canvasMediaEdits_ += n;
    selectAsset(lastId);
    rebuildEngine();
    pullFrames();
    refresh(QStringLiteral("已导入 %1 项到素材箱").arg(n));
    return true;
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

bool Backend::importUrls(const QVariant& urls) {
    try {
        return importFiles(urlsToPaths(urls));
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}


namespace {
constexpr int kBinThumbW = 272;
constexpr int kBinThumbH = 153;

QString thumbIndexPath(const QString& dir) { return dir + "/index.json"; }

QJsonObject loadThumbIndex(const QString& dir) {
    QFile f(thumbIndexPath(dir));
    if (!f.open(QIODevice::ReadOnly)) return {};
    const auto doc = QJsonDocument::fromJson(f.readAll());
    return doc.isObject() ? doc.object() : QJsonObject{};
}

void saveThumbIndex(const QString& dir, const QJsonObject& obj) {
    QDir().mkpath(dir);
    QSaveFile f(thumbIndexPath(dir));
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    f.commit();
}

QJsonObject sourceFingerprint(const QString& mediaPath, const QString& sha256 = {}) {
    QJsonObject o;
    o.insert("path", QDir::fromNativeSeparators(mediaPath));
    const QFileInfo fi(mediaPath);
    o.insert("size", fi.exists() ? static_cast<qint64>(fi.size()) : 0);
    o.insert("mtime", fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : 0);
    if (!sha256.isEmpty()) o.insert("sha256", sha256);
    return o;
}

bool samePathSizeMtime(const QJsonObject& cached, const QJsonObject& now) {
    return !cached.isEmpty() && !now.isEmpty()
        && cached.value("path").toString() == now.value("path").toString()
        && cached.value("size").toInteger() == now.value("size").toInteger()
        && cached.value("mtime").toInteger() == now.value("mtime").toInteger();
}

QString computeFileSha(const QString& mediaPath) {
    if (mediaPath.isEmpty() || !QFileInfo::exists(mediaPath)) return {};
    return QString::fromStdString(manduo::project::sha256File(std::filesystem::path(mediaPath.toStdWString())));
}

// Fresh if path+mtime+size still match, or the bytes still hash to the cached sha256 (moved/copied file).
bool fingerprintFresh(const QJsonObject& cached, const QString& mediaPath) {
    if (cached.isEmpty() || mediaPath.isEmpty()) return false;
    if (samePathSizeMtime(cached, sourceFingerprint(mediaPath))) return true;
    const auto shaC = cached.value("sha256").toString();
    if (shaC.isEmpty()) return false;
    return shaC == computeFileSha(mediaPath);
}
}  // namespace

QString Backend::thumbCacheDir() const {
    if (!session_) return {};
    return QString::fromStdWString((session_->store().root() / "cache" / "thumbs").wstring());
}

QString Backend::cachedThumbUrl(const manduo::project::AssetVersionRecord& rec) const {
    const auto dir = thumbCacheDir();
    if (dir.isEmpty()) return {};
    const auto id = QString::fromStdString(rec.assetVersionId);
    const auto idx = loadThumbIndex(dir);
    const auto entry = idx.value(id).toObject();
    if (entry.isEmpty() || entry.value("appearance").toString()!=("wave3/"+skinToken("accent"))) return {};
    const auto fileName = entry.value("file").toString(id + ".png");
    const auto png = dir + "/" + fileName;
    if (!QFileInfo::exists(png) || QFileInfo(png).size() < 32) return {};
    QString mediaPath;
    if (rec.originalPath) mediaPath = QString::fromStdString(*rec.originalPath);
    if (!mediaPath.isEmpty() && !fingerprintFresh(entry, mediaPath)) return {};
    return QUrl::fromLocalFile(png).toString() + "?t=" + QString::number(QFileInfo(png).lastModified().toMSecsSinceEpoch());
}

QString Backend::assetThumbPath(const QString& assetVersionId) const {
    if (!session_ || assetVersionId.isEmpty()) return {};
    const auto dir = thumbCacheDir();
    const auto idx = loadThumbIndex(dir);
    const auto fileName = idx.value(assetVersionId).toObject().value("file").toString(assetVersionId + ".png");
    const auto png = dir + "/" + fileName;
    return QFileInfo::exists(png) ? png : QString{};
}

#ifdef MANDUO_HAS_MEDIA
static QThreadPool* waveformPool() {
    static QThreadPool pool;
    static const bool configured=[] {pool.setMaxThreadCount(1);return true;}();
    Q_UNUSED(configured)
    return &pool;
}

static QImage waveform(const QString& path, const QString& hash, QSize size, const QString& accent,
                       manduo::SourceTime from={},manduo::SourceTime to={}) {
    const auto info=QFileInfo(path);
    const auto identity=path+"|"+hash+"|"+QString::number(info.size())+"|"+QString::number(info.lastModified().toMSecsSinceEpoch());
    const auto values=manduo::media::audioEnvelope(manduo::pathFromUtf8(path.toStdString()),identity.toStdString(),size.width(),from,to);
    if (values.empty()) return {};
    QImage image(size,QImage::Format_RGB32);
    image.fill(QColor("#161c23"));
    QPainter paint(&image);
    QColor ink(accent),soft(ink);
    soft.setAlpha(100);
    const int middle=size.height()/2;
    const double scale=std::max(1,middle-2)*.95;
    paint.setPen(soft);
    paint.drawLine(0,middle,size.width()-1,middle);
    for (int x=0;x<size.width();++x) {
        const auto& v=values[x];
        if (!v.count || v.squares==0) continue;
        int high=std::max(0,qRound(scale*v.high)), low=std::max(0,qRound(-scale*v.low));
        paint.setPen(soft);
        paint.drawLine(x,middle-high,x,middle+low);
        const int body=qRound(scale*v.rms());
        paint.setPen(ink);
        paint.drawLine(x,middle-std::min(high,body),x,middle+std::min(low,body));
    }
    return image;
}
#endif

static bool generateThumb(const manduo::project::AssetVersionRecord& rec, const QString& dir,
                          manduo::Rational fps,const QString& accent) {
    QString mediaPath;
    if (rec.originalPath) mediaPath = QString::fromStdString(*rec.originalPath);
    if (mediaPath.isEmpty() || !QFileInfo::exists(mediaPath)) return false;
    QImage img(kBinThumbW, kBinThumbH, QImage::Format_RGB888);
    img.fill(QColor("#090a0c"));
    bool painted = false;
#ifdef MANDUO_HAS_MEDIA
    if (rec.kind?rec.kind==manduo::project::MediaKind::Audio:looksAudioPath(mediaPath)) {
        img=waveform(mediaPath,QString::fromStdString(rec.sha256.value_or("")),{kBinThumbW*3,kBinThumbH*3},accent);
        painted=!img.isNull();
    } else {
        manduo::media::Engine engine;
        auto* media_=&engine;
        if (engine.prepareSource(kBinThumbW,kBinThumbH,fps)) {
            const auto fsPath = std::filesystem::path(mediaPath.toStdWString());
            int w = 0, h = 0;
            std::vector<uint8_t> rgb;
            const int64_t frames[] = {12, 1, 0, 24};
            for (int64_t fr : frames) {
                if (!media_->getMediaFrameRgb(fsPath, fr, w, h, rgb, kBinThumbW, kBinThumbH)) continue;
                if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * h * 3) continue;
                QImage tile(rgb.data(), w, h, w * 3, QImage::Format_RGB888);
                img = tile.copy().scaled(kBinThumbW, kBinThumbH, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
                if (img.width() != kBinThumbW || img.height() != kBinThumbH) {
                    QImage canvas(kBinThumbW, kBinThumbH, QImage::Format_RGB888);
                    canvas.fill(QColor("#090a0c"));
                    QPainter p(&canvas);
                    p.drawImage((kBinThumbW - img.width()) / 2, (kBinThumbH - img.height()) / 2, img);
                    p.end();
                    img = canvas;
                }
                painted = true;
                break;
            }
        }
    }
#endif
    if (!painted) return false;
    QDir().mkpath(dir);
    const auto id = QString::fromStdString(rec.assetVersionId);
    const auto hash=computeFileSha(mediaPath);
    const auto config="wave3|"+id+"|"+hash+"|"+QString::fromStdString(fps.toString())+"|"+QString::number(kBinThumbW)+"|"+accent;
    const auto fileName=QString::fromLatin1(QCryptographicHash::hash(config.toUtf8(),QCryptographicHash::Sha256).toHex())+".png";
    const auto png = dir + "/" + fileName;
    QSaveFile output(png);
    if (!output.open(QIODevice::WriteOnly) || !img.save(&output,"PNG") || !output.commit()) return false;
    QLockFile guard(dir+"/index.lock");
    if (!guard.tryLock(1000)) return false;
    auto idx = loadThumbIndex(dir);
    auto entry = sourceFingerprint(mediaPath, hash);
    entry.insert("file", fileName);
    entry.insert("appearance","wave3/"+accent);
    idx.insert(id, entry);
    saveThumbIndex(dir, idx);
    return true;
}

bool Backend::writeAssetThumb(const manduo::project::AssetVersionRecord& rec) {
    if (!session_ || rec.assetVersionId.empty()) return false;
    return generateThumb(rec,thumbCacheDir(),{session_->store().frameRateNum(),session_->store().frameRateDen()},skinToken("accent"));
}

namespace {
QString binDetails(double seconds, int width, int height, double fps, qint64 bitrate, qint64 bytes) {
    QStringList parts;
    if (seconds>0 && seconds<1e12) {
        const auto cs=qMax<qint64>(1,qRound64(seconds*100));
        QString time=QStringLiteral("%1:%2").arg(cs/6000%60,2,10,QChar('0')).arg(cs/100%60,2,10,QChar('0'));
        if (cs>=360000) time=QString::number(cs/360000)+":"+time;
        if (cs%100) time+=QStringLiteral(".%1").arg(cs%100,2,10,QChar('0'));
        parts << time;
    }
    if (width>0 && height>0) parts << QStringLiteral("%1×%2").arg(width).arg(height);
    if (fps>0) parts << QString::number(fps,'g',5)+" fps";
    const double rate=bitrate>0 ? double(bitrate) : seconds>0 ? bytes*8.0/seconds : 0;
    if (rate>0) {
        const auto label=rate>=1e6 ? QString::number(rate/1e6,'g',3)+" Mb/s"
                                   : QString::number(rate/1e3,'g',3)+" kb/s";
        parts << (bitrate>0 ? label : QStringLiteral("总约 ")+label);
    }
    return parts.join(QStringLiteral(" · "));
}
}

void Backend::requestBinInfo(const QString& id,bool visible) {
    binInfoQueue_.removeAll(id);
    if (!visible || id.isEmpty()) return;
    binInfoQueue_.append(id);
    QTimer::singleShot(0,this,&Backend::nextBinInfo);
}

void Backend::nextBinInfo() {
#ifdef MANDUO_HAS_MEDIA
    if (binInfoRunning_ || !session_) return;
    while (!binInfoQueue_.isEmpty()) {
        const auto id=binInfoQueue_.takeFirst();
        const auto rec=session_->store().getAsset(id.toStdString());
        if (!rec || !rec->originalPath || rec->kind==manduo::project::MediaKind::Image) continue;
        const auto path=QString::fromStdString(*rec->originalPath);
        const QFileInfo file(path);
        if (!file.isFile()) continue;
        const auto bytes=file.size();
        const auto key=path+"|"+QString::number(bytes)+"|"+QString::number(file.lastModified().toMSecsSinceEpoch());
        if (const auto cached=binInfoCache_.object(key)) {
            emit binInfoReady(id,*cached);
            continue;
        }
        binInfoRunning_=true;
        auto* task=new QFutureWatcher<QString>(this);
        connect(task,&QFutureWatcher<QString>::finished,this,[this,task,id,key,rec,session=session_] {
            binInfoRunning_=false;
            task->deleteLater();
            const auto info=task->result();
            if (!info.isEmpty() && session==session_) {
                binInfoCache_.insert(key,new QString(info));
                const auto latest=session_->store().getAsset(id.toStdString());
                if (latest && latest->originalPath==rec->originalPath && latest->sha256==rec->sha256)
                    emit binInfoReady(id,info);
            }
            nextBinInfo();
        });
        task->setFuture(QtConcurrent::run([path,bytes]()->QString {
            try {
                auto info=manduo::media::probeLocal(std::filesystem::path(path.toStdWString()));
                if (!info.video && !info.audio) return {};
                if (std::abs(info.rotation)%180==90) std::swap(info.width,info.height);
                return binDetails(info.duration*info.timeBase.toDouble(),info.width,info.height,
                                  info.measuredFps,info.streamBitRate,bytes);
            } catch (...) { return {}; }
        }));
        break;
    }
#endif
}

void Backend::requestThumb(const QString& id,bool visible) {
    if (id.isEmpty()) return;
    if (!visible) {
        if (thumbUsers_.value(id)<=1) {
            thumbUsers_.remove(id);
            thumbQueue_.removeAll(id);
        } else --thumbUsers_[id];
        return;
    }
    if (++thumbUsers_[id]==1) {
        thumbQueue_.append(id);
        QTimer::singleShot(0,this,&Backend::nextThumb);
    }
}

void Backend::nextThumb() {
    if (thumbRunning_ || !session_) return;
    while (!thumbQueue_.isEmpty()) {
        const auto id=thumbQueue_.takeFirst();
        const auto rec=session_->store().getAsset(id.toStdString());
        if (!rec || !thumbUsers_.contains(id)) {finishImportThumb(id,{}); continue;}
        auto url=cachedThumbUrl(*rec);
        if (!url.isEmpty()) { emit thumbReady(id,url);finishImportThumb(id,url);continue; }
        const auto dir=thumbCacheDir();
        const auto accent=skinToken("accent");
        const manduo::Rational fps{session_->store().frameRateNum(),session_->store().frameRateDen()};
        auto* task=new QFutureWatcher<bool>(this);
        thumbRunning_=true;
        connect(task,&QFutureWatcher<bool>::finished,this,[=,this] {
            thumbRunning_=false;
            task->deleteLater();
            QString ready;
            if (task->result() && session_ && dir==thumbCacheDir() && thumbUsers_.contains(id)) {
                const auto latest=session_->store().getAsset(id.toStdString());
                if (latest && latest->originalPath==rec->originalPath && latest->sha256==rec->sha256)
                {
                    const auto url=ready=cachedThumbUrl(*latest);
                    emit thumbReady(id,url);
                    if (id==selectedAssetId_ && id==audioDemand_ && !url.isEmpty()) {
                        sourceFrame_=QImage(QUrl(url).toLocalFile());
                        publishMonitorFrame(false,sourceFrame_);
                        emit framesChanged();
                    }
                }
            }
            if (dir==thumbCacheDir()) finishImportThumb(id,ready);
            nextThumb();
        });
        task->setFuture(QtConcurrent::run([rec,dir,fps,accent] {
            try { return generateThumb(*rec,dir,fps,accent); } catch (...) { return false; }
        }));
        break;
    }
}

QString Backend::existingThumbUrl(const QString& id) const {
    if (!session_ || id.isEmpty()) return {};
    const auto rec = session_->store().getAsset(id.toStdString());
    return rec ? cachedThumbUrl(*rec) : QString{};
}

QString Backend::assetThumbUrl(const QString& assetVersionId) {
    if (!session_ || assetVersionId.isEmpty()) return {};
    const auto rec = session_->store().getAsset(assetVersionId.toStdString());
    if (!rec) return {};
    auto url = cachedThumbUrl(*rec);
    if (!url.isEmpty()) return url;
    if (writeAssetThumb(*rec)) return cachedThumbUrl(*rec);
    return {};
}


void Backend::minimizeMainWindow()
{
#ifdef _WIN32
    for (auto* w : QGuiApplication::topLevelWindows()) {
        if (!w || !w->isVisible() || w->visibility() == QWindow::Minimized) continue;
        ShowWindow(reinterpret_cast<HWND>(w->winId()), SW_MINIMIZE);
        return;
    }
#endif
    for (auto* w : QGuiApplication::topLevelWindows()) {
        if (w && w->isVisible()) { w->showMinimized(); return; }
    }
}

QString Backend::ensureBinThumbs() {
    QJsonObject out;
    int generated = 0, reused = 0, failed = 0;
    out.insert("dir", thumbCacheDir());
    if (!session_) {
        out.insert("ok", false);
        out.insert("generated", 0);
        out.insert("reused", 0);
        out.insert("failed", 0);
        return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
    }
    QDir().mkpath(thumbCacheDir());
    manduo::project::SearchQuery q;
    q.scope = "all";
    q.limit = 400;
    for (const auto& hit : session_->store().search(q)) {
        auto rec = session_->store().getAsset(hit.assetVersionId);
        if (!rec) continue;
        if (!cachedThumbUrl(*rec).isEmpty()) {
            reused++;
            continue;
        }
        if (writeAssetThumb(*rec)) generated++;
        else failed++;
    }
    out.insert("ok", true);
    out.insert("generated", generated);
    out.insert("reused", reused);
    out.insert("failed", failed);
    return QString::fromUtf8(QJsonDocument(out).toJson(QJsonDocument::Compact));
}

bool Backend::editBin(const QStringList& ids,const QString& action,const QString& value) {
    if (!session_ || ids.empty()) return false;
    try {
        auto& store=session_->store();
        if (action=="locate") {
            auto file=store.getAsset(ids.front().toStdString());
            if (file && file->originalPath) {
                const QFileInfo info(QString::fromStdString(*file->originalPath));
                if (info.exists() && QDesktopServices::openUrl(QUrl::fromLocalFile(info.absolutePath()))) return true;
            }
            refresh(QStringLiteral("找不到文件，请重新链接"));
            return false;
        }
        if (action=="refs") {
            auto seq=store.loadSequence(store.sequenceIds().front());
            QStringList refs;
            for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks})
                for (const auto& track:*tracks) for (const auto& c:track.clips) {
                    if (!ids.contains(QString::fromStdString(c.assetVersionId))) continue;
                    if (refs.empty()) {
                        setPlayhead(int(c.timeline.begin));
                        selectClip(QString::fromStdString(c.clipId));
                    }
                    refs << QString::fromStdString(track.trackId)+"@"+QString::number(c.timeline.begin);
                }
            refresh(refs.empty()?QStringLiteral("未在时间线使用"):refs.join("  "));
            return !refs.empty();
        }
        std::vector<manduo::Id> keys;
        for (const auto& id:ids) keys.push_back(id.toStdString());
        auto r=store.editBin(keys,action.toStdString(),value.trimmed().toStdString(),QUuid::createUuid().toString().toStdString());
        invalidateNames();
        if (r.ok && action=="remove" && ids.contains(selectedAssetId_)) selectAsset({});
        refresh(r.ok?QStringLiteral("已更新素材箱"):QString::fromStdString(r.error->message));
        return r.ok;
    } catch (const manduo::project::SqliteError& e) {
        refresh(projectWriteFailure(e));
        return false;
    } catch (const std::exception& ex) { refresh(QString::fromUtf8(ex.what())); return false; }
}

static void insertAssetNames(const manduo::project::ProjectStore::BinItem& item,QJsonObject& o) {
    const auto* rec=&item.asset;
    const auto alias=QString::fromStdString(rec->alias).trimmed();
    const auto original=QString::fromStdString(item.importedAlias).trimmed();
    auto title=QString::fromStdString(item.nodeTitle).trimmed();
    if (title==QString::fromStdString(rec->assetVersionId)) title.clear();
    const auto local=alias==original && !title.isEmpty() ? title : alias;
    o.insert("alias",local);
    o.insert("nodeTitle",title);
    if (!title.isEmpty() && !local.isEmpty() && local!=title && local!=QString::fromStdString(rec->assetVersionId))
        title+=" · "+local;
    if (title.isEmpty() && local!=QString::fromStdString(rec->assetVersionId)) title=local;
    if (title.isEmpty() && rec->originalPath) title=QFileInfo(QString::fromStdString(*rec->originalPath)).completeBaseName();
    o.insert("displayName",title.isEmpty()?QString::fromStdString(rec->kindName()):title);
}

#include "BackendImport.inc"

QString Backend::exchangeDirectory() {
    auto parent=nativePickFolder(L"选择时间线交接包的上级目录");
    return parent.isEmpty()?QString():QDir(parent).filePath("Manduo-"+QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz"));
}
void Backend::cancelWorkspaceTool(const QString& tool) {
    if(auto token=toolTokens_.value(tool)) token->store(true);
}
bool Backend::runWorkspaceTool(const QString& tool,const QString& request) {
#ifdef MANDUO_HAS_MEDIA
    if(!session_ || toolTokens_.contains(tool)) return false;
    const auto session=session_;
    const auto token=std::make_shared<std::atomic_bool>(false);
    toolTokens_.insert(tool,token);
    auto* watcher=new QFutureWatcher<QString>(this);
    connect(watcher,&QFutureWatcher<QString>::finished,this,[this,tool,watcher,session,request]{
        watcher->deleteLater();
        toolTokens_.remove(tool);
        const auto output=session==session_ ? watcher->result() : QStringLiteral(R"({"ok":false,"code":"project_changed"})");
        auto args=QJsonDocument::fromJson(request.toUtf8()).object();
        auto action=args.value("action").toString();
        if (QJsonDocument::fromJson(output.toUtf8()).object().value("ok").toBool() &&
            ((tool=="multicam" && (action=="commit" || action=="switch")) ||
             (tool=="revert" && args.value("mode").toString()=="commit"))) {
            refresh(QStringLiteral("时间线已更新"));
            rebuildEngine();
        }
        if(tool=="multicam") emit multicamFinished(output);
        else emit workspaceToolFinished(tool,output);
    });
    watcher->setFuture(QtConcurrent::run([session,token,tool,request]()->QString {
        using namespace manduo::application;
        try {
            if(token->load()) return QStringLiteral(R"({"ok":false,"code":"cancelled"})");
            const auto args=nlohmann::json::parse(request.toStdString());
            nlohmann::json result;
            if(tool=="multicam") result=multicam(session->store(),args,token.get());
            else if(tool=="history") result=editHistory(session->store(),args);
            else if(tool=="revert") result=revertEdit(session->store(),args);
            else if(tool=="exchange") result=timelineExchange(session->store(),args,token.get());
            else throw std::runtime_error("Unknown operation");
            return QString::fromStdString(result.dump());
        } catch(const std::exception& e) {
            qWarning()<<"workspace tool"<<tool<<e.what();
            return QStringLiteral(R"({"ok":false,"code":"operation_failed","message":"操作未完成，请检查工程和素材后重试"})");
        }
    }));
    return true;
#else
    return false;
#endif
}

QString Backend::assetDisplayName(const QString& id) const {
    if (!session_ || id.isEmpty()) return {};
    if (auto it=displayNames_.constFind(id);it!=displayNames_.cend()) return it.value();
    const auto matches=session_->store().binPage({},{{"assetVersionId",id.toStdString()}});
    if (matches.empty()) return {};
    QJsonObject names;
    insertAssetNames(matches.front(),names);
    const auto title=names.value("displayName").toString();
    displayNames_.insert(id,title);
    return title;
}

QString Backend::binJson(const QString& scope, const QString& text,int limit,int offset,const QString& filters) const {
    QJsonArray arr;
    if (!session_) return QStringLiteral("[]");
    manduo::project::SearchQuery q;
    q.text = text.toStdString();
    q.scope = scope.isEmpty() ? "all" : scope.toStdString();
    q.limit=limit;
    q.offset=offset;
    const auto opts=nlohmann::json::parse(filters.toStdString(),nullptr,false);
    if (!opts.is_object()) return "[]";
    const manduo::Rational fps{session_->store().frameRateNum(),session_->store().frameRateDen()};
    for (const auto& item:session_->store().binPage(q,opts)) {
        QJsonObject o;
        const auto* rec=&item.asset;
        o.insert("assetVersionId",QString::fromStdString(rec->assetVersionId));
        insertAssetNames(item,o);
        o.insert("favorite",item.favorite);
        o.insert("folder",QString::fromStdString(item.folder));
        o.insert("references",item.refs);
        o.insert("hasPrompt", rec->hasPrompt);
        o.insert("hasDialogue", rec->hasDialogue);
        if (!rec->promptPreview.empty()) o.insert("promptPreview", QString::fromStdString(rec->promptPreview));
        if (!rec->sceneSummary.empty()) o.insert("sceneSummary", QString::fromStdString(rec->sceneSummary));
        if (!rec->roleSummary.empty()) o.insert("roleSummary", QString::fromStdString(rec->roleSummary));
        if (!rec->moodSummary.empty()) o.insert("moodSummary", QString::fromStdString(rec->moodSummary));
        if (rec->shotIndex) o.insert("shotIndex",*rec->shotIndex);
        {
            o.insert("isCurrent", rec->isCurrent);
            o.insert("mediaKind",QString::fromStdString(rec->kindName()));
            o.insert("hasAudio",rec->kind ? QJsonValue(rec->hasAudio) : QJsonValue(QJsonValue::Null));
            o.insert("available",rec->originalPath && QFileInfo::exists(QString::fromStdString(*rec->originalPath)));
            o.insert("versionLabel", rec->isCurrent ? QStringLiteral("当前") : QStringLiteral("历史"));
            if (rec->originalPath) o.insert("path", QString::fromStdString(*rec->originalPath));
            if (rec->keywords) o.insert("keywords", QString::fromStdString(*rec->keywords));
            if (rec->mood) o.insert("mood", QString::fromStdString(*rec->mood));
            if (rec->intent) o.insert("intent", QString::fromStdString(*rec->intent));
            o.insert("durationFrames", rec->frames(fps));
            const double seconds=rec->kind && rec->kind!=manduo::project::MediaKind::Image
                ? rec->durationTicks*rec->timeBase.toDouble() : 0;
            o.insert("mediaDetails",binDetails(seconds,rec->width.value_or(0),rec->height.value_or(0),
                                               0,0,rec->byteSize.value_or(0)));
            const auto thumb = cachedThumbUrl(*rec);
            if (!thumb.isEmpty()) o.insert("thumbUrl", thumb);
        }
        arr.append(o);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

bool Backend::dropOnTimeline(const QString& assetId, int atFrame, const QString& trackId) {
    if (!assetId.isEmpty() && assetId != selectedAssetId_) selectAsset(assetId);
    emit selectionChanged();
    return insertAssetAt(selectedAssetId_, atFrame, 0, trackId);
}

bool Backend::importAndDropUrls(const QVariant& urls, int atFrame, const QString& trackId) {
    const auto paths = urlsToPaths(urls);
    if (paths.isEmpty()) {
        refresh("Drop did not contain local files");
        return false;
    }
    try {
        if (!importFiles(paths)) return false;
        // selectedAssetId_ is the last imported item
        return dropOnTimeline(selectedAssetId_, atFrame, trackId);
    } catch (const std::exception& ex) {
        refresh(QStringLiteral("导入失败：%1").arg(QString::fromUtf8(ex.what())));
        return false;
    }
}

bool Backend::arrangeByShot() {
    if (!session_) {
        refresh("Open or create a project first");
        return false;
    }
    auto& store = session_->store();
    if (store.sequenceIds().empty()) {
        refresh("No sequence");
        return false;
    }
    auto seq = store.loadSequence(store.sequenceIds().front());
    auto* dest = pickTrack(seq, {}, false);
    if (!dest) {
        refresh("No unlocked video track");
        return false;
    }
    manduo::project::SearchQuery q;
    q.scope = "current";
    q.limit = -1;
    auto candidates=[&] {
        std::vector<manduo::project::SearchHit> rows;
        for (const auto& item:store.binPage(q,nlohmann::json::object()))
            rows.push_back({item.asset.assetVersionId,item.asset.alias,{},item.asset.shotIndex});
        std::erase_if(rows,[&](const auto& hit) {
            const auto r=store.getAsset(hit.assetVersionId);
            return !r || !r->originalPath || !QFileInfo::exists(QString::fromStdString(*r->originalPath))
                || (r->kind ? r->kind!=manduo::project::MediaKind::Video : !looksVideoPath(QString::fromStdString(*r->originalPath)))
                || r->frames(seq.frameRate)<=0;
        });
        if (rows.size()>200) rows.resize(200);
        return rows;
    };
    auto hits=candidates();
    if (hits.empty()) {q.scope="all";hits=candidates();}
    if (hits.empty()) {
        refresh("Bin has no assets to lay by shot");
        return false;
    }
    std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) {
        const int sa = a.shotIndex.value_or(100000);
        const int sb = b.shotIndex.value_or(100000);
        if (sa != sb) return sa < sb;
        return a.alias < b.alias;
    });
    auto* audioDest = pickTrack(seq, {}, true);
    std::vector<manduo::Command> ops;
    for (const auto& clip : dest->clips) ops.emplace_back(manduo::DeleteClip{clip.clipId});
    if (audioDest && audioDest->kind == manduo::TrackKind::Audio) {
        for (const auto& clip : audioDest->clips) ops.emplace_back(manduo::DeleteClip{clip.clipId});
    }
    int at = 0;
    int i = 0;
    int laidVideo = 0;
    for (const auto& hit : hits) {
        auto rec = store.getAsset(hit.assetVersionId);
        if (!rec) continue;
        const int dur = rec->frames(seq.frameRate);
        if (dur <= 0) continue;
        manduo::HalfOpenRange timeline{at, at + dur};
        const auto srcStart = sourceFromFrames(0, seq.frameRate);
        const auto srcEnd = sourceFromFrames(dur, seq.frameRate);
        {
            std::optional<std::string> link;
            if (rec && (!rec->kind || rec->hasAudio) && audioDest && audioDest->kind == manduo::TrackKind::Audio && !audioDest->locked)
                link = "lnk-shot-" + std::to_string(i);
            ops.emplace_back(manduo::InsertClip{dest->trackId, newClipId("shot") + "-" + std::to_string(i++),
                                                  hit.assetVersionId, timeline, srcStart, srcEnd, link});
            ++laidVideo;
            if (link)
                ops.emplace_back(manduo::InsertClip{audioDest->trackId, newClipId("shot-a") + "-" + std::to_string(i++),
                                                      hit.assetVersionId, timeline, srcStart, srcEnd, link});
        }
        at += dur;
    }
    if (!laidVideo || !commitOps(std::move(ops), "Arrange by shot")) return false;
    playhead_ = 0;
    emit playheadChanged();
    refresh(QStringLiteral("Laid %1 shot(s) on the main video track").arg(laidVideo));
    return true;
}

bool Backend::addVideoTrack() {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    int n = static_cast<int>(seq.videoTracks.size());
    std::string id;
    do {
        ++n;
        id = "V" + std::to_string(n);
    } while (manduo::findTrack(seq, id));
    return commitOps({manduo::AddTrack{id, manduo::TrackKind::Video, -1}}, "Add video track");
}

bool Backend::addAudioTrack() {
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    int n = static_cast<int>(seq.audioTracks.size());
    std::string id;
    do {
        ++n;
        id = "A" + std::to_string(n);
    } while (manduo::findTrack(seq, id));
    return commitOps({manduo::AddTrack{id, manduo::TrackKind::Audio, -1}}, "Add audio track");
}

bool Backend::unlinkSelected() {
    if (!session_) return false;
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    const auto* target = resolveTargetClip(seq);
    if (!target) {
        refresh("Select a linked clip first");
        return false;
    }
    if (!target->linkGroupId) {
        refresh("Selected clip is not linked");
        return false;
    }
    return commitOps({manduo::UnlinkClip{target->clipId}}, "Unlink");
}

#ifdef _WIN32
static QString nativeOpenJsonFile(QWindow* owner,bool captions=false)
{
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner ? reinterpret_cast<HWND>(owner->winId()) : nativeDialogOwnerHwnd();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrFilter = captions?L"字幕文件\0*.srt;*.vtt\0":L"Canvas JSON\0*.json\0All files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrTitle = captions?L"导入字幕":L"\u5bfc\u5165\u753b\u5e03 JSON";
    if (!GetOpenFileNameW(&ofn)) return {};
    return QString::fromWCharArray(buf.c_str());
}
#else
static QString nativeOpenJsonFile(QWindow*,bool=false) { return {}; }
#endif

QString Backend::chooseCanvasFile()
{
    return nativeOpenJsonFile(QGuiApplication::focusWindow());
}

bool Backend::importCanvasPrompt()
{
    const auto path = chooseCanvasFile();
    if (path.isEmpty()) return false;
    return importCanvasFile(path);
}

QVariantList Backend::canvasProjects() const
{
    QVariantList projects;
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty()) return projects;
    const QDir directory(storage);
    QMap<QString, int> nameCounts;
    for (const auto& entry : directory.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks, QDir::Name)) {
        const auto id = entry.fileName();
        if (!isCanvasProjectId(id)) continue;
        try {
            const auto name = QString::fromStdString(manduo::project::ProjectStore::readCanvasProjectName(
                manduo::pathFromUtf8(entry.absoluteFilePath().toStdString())));
            if (name.isEmpty()) continue;
            ++nameCounts[name];
            projects.append(QVariantMap{{"id", id}, {"name", name}, {"active", projectPath() == entry.absoluteFilePath()}});
        } catch (const std::exception&) {
            qWarning("Could not read canvas project %s", qPrintable(id));
        }
    }
    for (auto& item : projects) {
        auto project = item.toMap();
        const auto name = project.value("name").toString();
        if (nameCounts.value(name) > 1) {
            project.insert("name", name + QStringLiteral(" · ") + project.value("id").toString().left(8));
            item = project;
        }
    }
    return projects;
}

bool Backend::switchCanvasProject(const QString& id)
{
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty() || !isCanvasProjectId(id)) return false;
    const auto path = QDir(storage).filePath(id);
    if (projectPath() == path) return true;
    try {
        activateProject(manduo::application::SessionRegistry::instance().openExisting(
            manduo::pathFromUtf8(path.toStdString())));
        return true;
    } catch (const std::exception&) {
        qWarning("Could not switch to canvas project %s", qPrintable(id));
        return false;
    }
}

bool Backend::openCanvasFile(const QString& path)
{
    QFile source(path);
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty() || !source.open(QIODevice::ReadOnly)) return false;
    const auto bytes = source.readAll();
    const auto snapshot = QJsonDocument::fromJson(bytes).object();
    if (snapshot.value("versions").toArray().isEmpty()) return false;
    if (snapshot.contains("projectId")) return openHostCanvas(path);
    const auto canvas = snapshot.value("canvasId").toString();
    const auto identity = canvas.isEmpty()
        ? QJsonArray{QStringLiteral("json"), QFileInfo(source).canonicalFilePath()}
        : QJsonArray{QStringLiteral("json"), snapshot.value("canvasKind"), canvas, snapshot.value("episodeId")};
    const auto id = QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(identity).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
    const auto name = canvasProjectName(snapshot,QFileInfo(source).completeBaseName());
    const auto directory = QDir(storage).filePath(id);
    const auto root = manduo::pathFromUtf8(directory.toStdString());
    endThumbBatch();
    emit importFlowStarted(QStringLiteral("正在导入画布素材"));
    try {
        auto& registry = manduo::application::SessionRegistry::instance();
        auto next = QFileInfo::exists(QDir(directory).filePath("project.manduo"))
            ? registry.openExisting(root)
            : registry.create(root, id.toStdString(), name.toStdString(), manduo::Rational{25, 1});
        manduo::project::CanvasImportResult report;
        if (!next->store().importCanvas(nlohmann::json::parse(bytes.constBegin(), bytes.constEnd()),false,nullptr,&report)) {
            emit importThumbsPrepared({});
            return false;
        }
        if (session_ == next) {
            rebuildEngine();
            refresh(QStringLiteral("已更新画布素材"));
        } else {
            activateProject(std::move(next));
        }
        prepareImportThumbs(canvasIds(report));
        appSettings().remove("hiddenSnapshots/"+id);
        return true;
    } catch (const std::exception&) {
        emit importThumbsPrepared({});
        qWarning("Could not import canvas project %s", qPrintable(id));
        return false;
    }
}

namespace {
using CanvasSession = std::shared_ptr<manduo::application::Session>;

QString readCanvasGeneration(const QString& directory) {
    QFile pointer(QDir(directory).filePath("current"));
    if (!pointer.exists()) return {};
    if (!pointer.open(QIODevice::ReadOnly))
        throw std::runtime_error("无法读取已保存工程");
    const auto generation = QString::fromLatin1(pointer.readAll()).trimmed();
    if (QUuid::fromString(generation).isNull())
        throw std::runtime_error("已保存工程索引无效");
    return generation;
}

QString canvasSaveDirectory(const QString& id) {
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty()) throw std::runtime_error("无法定位默认保存目录");
    return QDir(storage).filePath("canvas-saves/" + id);
}

QJsonObject retainHostMedia(const QJsonObject& snapshot, const QString& mediaRoot) {
    auto document = snapshot;
    auto versions = document.value("versions").toArray();
    QDir().mkpath(mediaRoot);
    for (qsizetype index = 0; index < versions.size(); ++index) {
        auto row = versions.at(index).toObject();
        const auto version = row.value("assetVersionId").toString();
        const auto original = row.value("mediaPath").toString();
        if (!isCanvasProjectId(version) || original.isEmpty()) continue;
        QFile file(original);
        const auto suffix = QFileInfo(original).suffix();
        const auto target = QDir(mediaRoot).filePath(version + "." + suffix);
        bool retained = QFileInfo(target).size() > 0;
        if (!retained && file.open(QIODevice::ReadOnly) && file.size() > 0) {
            const auto expected = file.size();
            QSaveFile copy(target);
            if (copy.open(QIODevice::WriteOnly)) {
                qint64 written = 0;
                while (!file.atEnd()) {
                    const auto chunk = file.read(1024 * 1024);
                    if (chunk.isEmpty() || copy.write(chunk) != chunk.size()) break;
                    written += chunk.size();
                }
                retained = written == expected && copy.commit();
            }
        }
        if (retained) row.insert("mediaPath", target);
        versions.replace(index, row);
    }
    document.insert("versions", versions);
    return document;
}

struct LiveImportResult {
    manduo::project::CanvasImportResult report;
    int count{0};
    manduo::canvas_sync::LiveMediaMap map;
    manduo::canvas_sync::RetainStats stats;
    QString fingerprint;
    QString error;
};

LiveImportResult importLiveCanvasCached(const CanvasSession& session,const QJsonObject& snapshot,
                                        const manduo::canvas_sync::SnapshotSignature& signature) {
    LiveImportResult out;
    const auto project = QString::fromStdString(manduo::pathToUtf8(session->root()));
    out.fingerprint = signature.contentFingerprint;
    auto retained = manduo::canvas_sync::retainLiveMediaContentAddressed(snapshot, project, signature);
    if (!retained.error.isEmpty()) {
        out.error = retained.error;
        return out;
    }
    out.map = retained.map;
    out.stats = retained.stats;
    std::unordered_map<std::string, manduo::project::LiveMediaBinding> live;
    for (const auto& [id, entry] : retained.map) {
        manduo::project::LiveMediaBinding binding;
        binding.relativePath = entry.relativePath.toStdString();
        binding.sha256 = entry.sha256.toStdString();
        binding.byteSize = entry.byteSize;
        binding.originalPath = entry.originalPath.toStdString();
        binding.available = entry.available;
        binding.replaceUnreferenced = entry.available;
        live.emplace(id, std::move(binding));
    }
    const auto bytes = QJsonDocument(retained.snapshot).toJson(QJsonDocument::Compact);
    out.count = session->store().importCanvas(
        nlohmann::json::parse(bytes.constBegin(), bytes.constEnd()), true, &live, &out.report);
    return out;
}

bool sessionMediaMatchesFingerprint(const CanvasSession& session, const QJsonObject& snapshot,
                                    const QString& appliedFingerprint,
                                    const manduo::canvas_sync::SnapshotSignature& signature) {
    if (!session || appliedFingerprint.isEmpty()) return false;
    if (signature.contentFingerprint != appliedFingerprint) return false;
    for (const auto& value : snapshot.value(QStringLiteral("versions")).toArray()) {
        const auto row = value.toObject();
        const auto id = row.value(QStringLiteral("assetVersionId")).toString();
        if (id.isEmpty()) continue;
        const auto asset = session->store().getAsset(id.toStdString());
        if (!asset) return false;
        if (!row.value(QStringLiteral("isCurrent")).toBool()) continue;
        const auto mediaPath = row.value(QStringLiteral("mediaPath")).toString();
        if (mediaPath.isEmpty()) continue;
        if (!asset->originalPath || !QFileInfo(QString::fromStdString(*asset->originalPath)).isFile())
            return false;
        const auto& expected = signature.byVersion.at(id.toStdString());
        if (!expected.readable || expected.sha256.isEmpty()) return false;
        if (!asset->sha256 || QString::fromStdString(*asset->sha256) != expected.sha256) return false;
    }
    return true;
}
}

void Backend::startCanvasBridge(const QString& directory) {
    canvasBridge_ = directory;
    connect(&canvasPoll_, &QTimer::timeout, this, &Backend::readCanvasReply, Qt::UniqueConnection);
    syncCanvas();
}

bool Backend::canSaveCanvas() const {
    return isManagedCanvas();
}

bool Backend::canvasDirty() const {
    if (!isManagedCanvas()) return false;
    return revision() != savedCanvasRevision_ || canvasMediaEdits_ != savedCanvasMediaEdits_;
}

QString Backend::syncDiagJson() const {
    QJsonObject o;
    o.insert(QStringLiteral("importCalls"), syncImportCalls_);
    o.insert("sourceHashes", syncSourceHashes_);
    o.insert("cacheHashes", syncCacheHashes_);
    o.insert(QStringLiteral("mediaCopyFiles"), syncMediaCopyFiles_);
    o.insert(QStringLiteral("mediaCopyBytes"), syncMediaCopyBytes_);
    o.insert(QStringLiteral("rebuildCalls"), syncRebuildCalls_);
    o.insert(QStringLiteral("hotHits"), syncHotHits_);
    o.insert(QStringLiteral("coldHits"), syncColdHits_);
    o.insert(QStringLiteral("fullSyncs"), syncFullSyncs_);
    o.insert(QStringLiteral("appliedFingerprint"), appliedContentFingerprint_);
    o.insert(QStringLiteral("liveCanvasId"), liveCanvasId_);
    o.insert(QStringLiteral("status"), status_);
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

void Backend::resetSyncDiagCounters() {
    syncImportCalls_ = 0;
    syncSourceHashes_ = 0;
    syncCacheHashes_ = 0;
    syncMediaCopyFiles_ = 0;
    syncMediaCopyBytes_ = 0;
    syncRebuildCalls_ = 0;
    syncHotHits_ = 0;
    syncColdHits_ = 0;
    syncFullSyncs_ = 0;
}

void Backend::syncCanvas() {
    if (canvasBusy() || importing() || libraryCleaning_ || !canvasLinked() || !pendingCanvas_.isEmpty() || pendingSwitch_.purpose != SwitchPurpose::None) return;
    endThumbBatch();
    canvasRequest_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto capPath=QDir(canvasBridge_).filePath(canvasRequest_ + ".cap.json");
    QSaveFile cap(capPath);
    const auto bytes=QJsonDocument(QJsonObject{{"requestId",canvasRequest_},{"canvasSchemaVersions",QJsonArray{1,2}},{"confirmProgress",true}}).toJson(QJsonDocument::Compact);
    if (!cap.open(QIODevice::WriteOnly) || cap.write(bytes)!=bytes.size() || !cap.commit()) {
        canvasRequest_.clear();
        refresh(QStringLiteral("无法请求画布素材，请重试"));
        return;
    }
    QSaveFile request(QDir(canvasBridge_).filePath("request"));
    const auto id = canvasRequest_.toLatin1();
    if (!request.open(QIODevice::WriteOnly) || request.write(id) != id.size() || !request.commit()) {
        QFile::remove(capPath);
        canvasRequest_.clear();
        refresh(QStringLiteral("请从比格熊打开剪辑台后同步"));
        return;
    }
    approvedCanvas_.clear();
    syncActivity_ = {};
    syncIdle_.start();
    emit importFlowStarted(QStringLiteral("正在识别画布"));
    showSyncProgress(QStringLiteral("正在识别画布…"));
    canvasPoll_.start(100);
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在同步画布…"));
}

void Backend::showSyncProgress(const QString& text) {
    syncProgress_ = text;
    emit syncProgressChanged();
}

void Backend::endCanvasRequest(bool aborted) {
    canvasPoll_.stop();
    if (!canvasRequest_.isEmpty()) for (const auto suffix : {".cap.json", ".progress.json", ".accept"})
        QFile::remove(QDir(canvasBridge_).filePath(canvasRequest_ + suffix));
    canvasRequest_.clear();
    showSyncProgress({});
    if (aborted) emit importThumbsPrepared({});
    emit canvasWorkflowChanged();
}

void Backend::checkFirstSync(const QJsonObject& canvas, bool preview) {
    const auto id = canvas.value("projectId").toString();
    if (!isCanvasProjectId(id)) {
        endCanvasRequest();
        refresh(QStringLiteral("画布标识无效，请重新同步"));
        return;
    }
    canvasPoll_.stop();
    firstSync_ = canvas;
    syncPreview_ = preview;
    const auto saved = [&] {
        if (canvasProjectsPath().isEmpty()) return false;
        const auto path=manduo::library::projectPath(id);
        if (!path.isEmpty() && QFileInfo(path+"/library.json").isFile()) return true;
        if (QFileInfo(QDir(canvasProjectsPath()).filePath(id + "/project.manduo")).isFile()) return true;
        const QDir root(canvasSaveDirectory(id));
        QFile pointer(root.filePath("current"));
        if (!pointer.open(QIODevice::ReadOnly)) return false;
        const auto gen = QString::fromLatin1(pointer.readAll()).trimmed();
        return !QUuid::fromString(gen).isNull() && QFileInfo(root.filePath(gen + "/project.manduo")).isFile();
    };
    if (appSettings().value("syncedCanvas/" + id).toBool() || saved()) {
        answerSync(true);
        return;
    }
    showSyncProgress(QStringLiteral("等待确认同步"));
    emit canvasWorkflowChanged();
    emit confirmFirstSync(canvas.value("name").toString());
}

void Backend::answerSync(bool accept) {
    if (firstSync_.isEmpty()) return;
    auto canvas = std::exchange(firstSync_, {});
    if (!accept) {
        endCanvasRequest();
        refresh(QStringLiteral("已取消同步"));
        return;
    }
    approvedCanvas_ = canvas.value("projectId").toString();
    if (!syncPreview_) {
        showSyncProgress({});
        emit canvasWorkflowChanged();
        acceptCanvasSnapshot(canvas);
        return;
    }
    QSaveFile consent(QDir(canvasBridge_).filePath(canvasRequest_ + ".accept"));
    if (!consent.open(QIODevice::WriteOnly) || !consent.commit()) {
        endCanvasRequest();
        refresh(QStringLiteral("无法确认，请重新同步"));
        return;
    }
    showSyncProgress(QStringLiteral("正在读取画布…"));
    syncActivity_.lastMs = syncIdle_.elapsed();
    canvasPoll_.start(100);
}

void Backend::readCanvasReply() {
    QFile reply(QDir(canvasBridge_).filePath(canvasRequest_ + ".json"));
    if (!reply.open(QIODevice::ReadOnly)) {
        QFile progress(QDir(canvasBridge_).filePath(canvasRequest_ + ".progress.json"));
        if (progress.open(QIODevice::ReadOnly)) {
            const auto packet = progress.readAll();
            const auto event = QJsonDocument::fromJson(packet).object();
            if (syncActivity_.advance(event, syncIdle_.elapsed())) {
                if (event.contains("projectId")) {
                    checkFirstSync(event, true);
                    return;
                }
                const auto label = event["phase"].toString() == "scan"
                    ? QStringLiteral("扫描节点 %1/%2")
                    : QStringLiteral("检查文件 %1/%2 · 失败 ") + QString::number(event["failed"].toInt());
                showSyncProgress(label.arg(event["done"].toInt()).arg(event["total"].toInt()));
            }
        }
        if (!syncActivity_.expired(syncIdle_.elapsed())) return;
        endCanvasRequest();
        refresh(QStringLiteral("10 分钟无进展，请重新同步"));
        return;
    }
    const auto response = QJsonDocument::fromJson(reply.readAll()).object();
    endCanvasRequest(false);
    reply.remove();
    if (response.contains("error") || !response.contains("canvas")) {
        emit importThumbsPrepared({});
        refresh(response.value("error").toString(QStringLiteral("画布响应无效，请重新同步")));
        return;
    }
    if (response.value("canvas").isNull()) {
        emit importThumbsPrepared({});
        refresh(QStringLiteral("请先在比格熊打开画布，再点同步画布"));
        return;
    }
    if (response.value("canvas").isObject()) {
        const auto canvas = response.value("canvas").toObject();
        if (approvedCanvas_.isEmpty()) checkFirstSync(canvas, false);
        else if (approvedCanvas_ == canvas.value("projectId").toString()) acceptCanvasSnapshot(canvas);
        else {
            emit importThumbsPrepared({});
            refresh(QStringLiteral("画布已切换，请重新同步"));
        }
    } else {
        emit importThumbsPrepared({});
        refresh(response.value("error").toString(QStringLiteral("无法读取画布素材")));
    }
}

static bool validCanvasDocument(const QJsonObject& snapshot, bool live) {
    try {
        const auto raw=QJsonDocument(snapshot).toJson(QJsonDocument::Compact);
        manduo::project::validateCanvas(nlohmann::json::parse(raw.constBegin(),raw.constEnd()),live);
        return true;
    } catch (const std::exception&) { return false; }
}

void Backend::acceptCanvasSnapshot(const QJsonObject& snapshot) {
    const auto id = snapshot.value("projectId").toString();
    if (!isCanvasProjectId(id) || !validCanvasDocument(snapshot,true)) {
        emit importThumbsPrepared({});
        refresh(QStringLiteral("画布素材清单无效"));
        return;
    }
    pendingCanvas_ = snapshot;
    if (id != liveCanvasId_ && (isCanvasProjectId(liveCanvasId_) || canvasDirty())) {
        if (pendingSwitch_.purpose != SwitchPurpose::None) {
            refresh(QStringLiteral("请先完成当前的工程切换或保存确认"));
            pendingCanvas_ = {};
            emit importThumbsPrepared({});
            return;
        }
        pendingSwitch_.purpose = SwitchPurpose::Sync;
        pendingSwitch_.serial = ++switchSerial_;
        pendingSwitch_.sourceRoot = projectPath();
        pendingSwitch_.rememberRecent = false;
        emit confirmCanvasChange(projectName(), QStringLiteral("sync"));
        return;
    }
    switchToPendingCanvas();
}

void Backend::switchToPendingCanvas() {
    if (pendingCanvas_.isEmpty()) return;
    const auto snapshot = std::exchange(pendingCanvas_, {});
    const auto id = snapshot.value("projectId").toString();
    const auto name = canvasProjectName(snapshot,QStringLiteral("画布 · ") + id.left(8));
    const bool same = session_ && id == liveCanvasId_;
    const auto target = manduo::library::projectPath(id);
    const bool preserveEdits = same && canvasDirty();
    emit importFlowStarted(QStringLiteral("正在同步画布 · %1 个版本").arg(snapshot["versions"].toArray().size()));
    const auto jobSerial = ++syncJobSerial_;
    syncJobExpected_ = jobSerial;
    canvasJob_ = true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在同步画布…"));
    struct Result {
        CanvasSession session;
        int count = 0;
        int availableCurrent = 0;
        QString firstPlayable;
        QString error;
        QString status;
        QString fingerprint;
        QString graphFingerprint;
        QString summary;
        enum class Branch { Hot, Cold, Full } branch{Branch::Full};
        int mediaCopyFiles{0};
        int sourceHashes{0};
        int cacheHashes{0};
        std::shared_ptr<QLockFile> lease;
        QStringList ids;
        qint64 mediaCopyBytes{0};
        bool skipRebuild{false};
    };
    auto* job = new QFutureWatcher<Result>(this);
    connect(job, &QFutureWatcher<Result>::finished, this, [this, job, same, id, name, jobSerial, legacy=snapshot.value("schemaVersion").toInt()==1] {
        const auto result = job->future().takeResult();
        job->deleteLater();
        showSyncProgress({});
        if (jobSerial != syncJobExpected_) {
            emit importThumbsPrepared({});
            canvasJob_ = false;
            emit canvasWorkflowChanged();
            return;
        }
        canvasJob_ = false;
        emit canvasWorkflowChanged();
        if (!result.error.isEmpty()) {
            refresh(result.error);
            emit importThumbsPrepared({});
            return;
        }
        syncSourceHashes_ += result.sourceHashes;
        syncCacheHashes_ += result.cacheHashes;

        syncMediaCopyFiles_ += result.mediaCopyFiles;
        syncMediaCopyBytes_ += result.mediaCopyBytes;
        if (result.branch == Result::Branch::Hot) {
            ++syncHotHits_;
        } else if (result.branch == Result::Branch::Cold) {
            ++syncColdHits_;
        } else {
            ++syncFullSyncs_;
            ++syncImportCalls_;
        }
        if (!same) {
            activateProject(result.session,result.lease);
            savedCanvasRevision_ = revision();
            savedCanvasMediaEdits_ = canvasMediaEdits_;
        }
        if (!result.fingerprint.isEmpty()) appSettings().setValue("syncedCanvas/" + id, true);
        liveCanvasId_ = id;
        liveCanvasName_ = name;
        canvasName_ = name;
        invalidateNames();
        appliedContentFingerprint_ = result.fingerprint;
        appliedGraphFingerprint_ = result.fingerprint.isEmpty()?QString{}:result.graphFingerprint;
        const bool selectPreview = selectedAssetId_.isEmpty() && !result.firstPlayable.isEmpty();

        if (!result.skipRebuild) {
            ++syncRebuildCalls_;
            rebuildEngine();
        }
        if (selectPreview) selectAsset(result.firstPlayable);
        const auto status = result.summary.isEmpty() ? result.status : result.status + " · " + result.summary;
        refresh(legacy ? status + QStringLiteral(" · 当前比格熊版本仅支持同步视频") : status);
        prepareImportThumbs(result.ids);
    });
    struct Progress {
        std::mutex lock;
        QString message;
    };
    auto progress = std::make_shared<Progress>();
    auto* timer = new QTimer(job);
    connect(timer, &QTimer::timeout, this, [this, progress, jobSerial] {
        if (!canvasJob_ || jobSerial != syncJobExpected_) return;
        QString message;
        {
            std::lock_guard guard(progress->lock);
            message = std::exchange(progress->message, {});
        }
        if (!message.isEmpty()) showSyncProgress(message);
    });
    timer->start(120);
    showSyncProgress((snapshot["episodeContext"].isObject() ? QStringLiteral("正在读取剧集内容 · %1 个版本")
        : QStringLiteral("正在读取画布信息 · %1 个版本")).arg(snapshot["versions"].toArray().size()));
    const QString applied = appliedContentFingerprint_;
    const QString appliedGraph = appliedGraphFingerprint_;
    job->setFuture(QtConcurrent::run([snapshot, id, name, target, current = same ? session_ : CanvasSession{}, applied, appliedGraph, same, preserveEdits, progress]() -> Result {
        manduo::canvas_sync::ProgressScope scope([progress](const QString& message) {
            std::lock_guard guard(progress->lock);
            progress->message = message;
        });
        try {
            Result result;
            if (!same) result.lease=manduo::library::acquire(id);
            const auto signature = manduo::canvas_sync::buildSnapshotSignature(snapshot, true);
            result.sourceHashes = signature.sourceHashes;
            result.fingerprint = signature.contentFingerprint;
            result.graphFingerprint=signature.graphFingerprint;

            // Validate live packet before any cache hit.
            if (snapshot.value(QStringLiteral("partial")).toBool(false))
                throw std::runtime_error("partial_snapshot_cannot_refresh");
            if (snapshot.contains(QStringLiteral("nextPageToken"))
                && snapshot.value(QStringLiteral("nextPageToken")).isString()
                && !snapshot.value(QStringLiteral("nextPageToken")).toString().isEmpty())
                throw std::runtime_error("partial_snapshot_cannot_refresh");
            if (snapshot.contains(QStringLiteral("page")) && snapshot.value(QStringLiteral("page")).toInt(0) > 0)
                throw std::runtime_error("partial_snapshot_cannot_refresh");

            auto fillAvailability = [&](const CanvasSession& session) {
                for (const auto& value : snapshot.value(QStringLiteral("versions")).toArray()) {
                    const auto version = value.toObject();
                    if (!version.value(QStringLiteral("isCurrent")).toBool()) continue;
                    const auto assetId = version.value(QStringLiteral("assetVersionId")).toString();
                    const auto asset = session->store().getAsset(assetId.toStdString());
                    if (!asset || !asset->originalPath
                        || !QFileInfo(QString::fromStdString(*asset->originalPath)).isFile())
                        continue;
                    ++result.availableCurrent;
                    if (result.firstPlayable.isEmpty()) result.firstPlayable = assetId;
                }
                result.count = snapshot.value(QStringLiteral("versions")).toArray().size();
            };

            auto next=current;
            auto& registry=manduo::application::SessionRegistry::instance();
            const auto working=manduo::pathFromUtf8(target.toStdString());
            if (!next && QFileInfo(target+"/project.manduo").isFile()) {
                next=registry.openExisting(working);
                if (next->projectId()!=id.toStdString()) throw std::runtime_error("画布标识与项目不符");
            }
            if (next) {
                const auto manifest=manduo::canvas_sync::readManifest(id);
                const auto fingerprint=same ? applied : manifest["fingerprint"].toString();
                if (sessionMediaMatchesFingerprint(next,snapshot,fingerprint,signature)
                    && manduo::canvas_sync::mediaMatches(manifest,signature,result.cacheHashes)) {
                    result.session=next;
                    result.branch=same?Result::Branch::Hot:Result::Branch::Cold;
                    result.skipRebuild=true;
                    fillAvailability(next);
                    result.status=QStringLiteral("内容未变，已复用缓存 · %1 个文件").arg(result.count);
                    return result;
                }
            } else {
                // Seed an existing user's last explicit save only on first adoption.
                const auto directory=canvasSaveDirectory(id);
                QLockFile lock(QDir(directory).filePath("project.lock"));
                if (QDir(directory).exists() && !lock.tryLock(10000))
                    throw std::runtime_error("工程正在保存，请重试");
                const auto generation=readCanvasGeneration(directory);
                const auto prior=generation.isEmpty()?QDir(canvasProjectsPath()).filePath(id)
                                                     :QDir(directory).filePath(generation);
                if (QFileInfo(prior+"/project.manduo").isFile()) {
                    registry.openExisting(manduo::pathFromUtf8(prior.toStdString()))->store().saveAs(working);
                    next=registry.openExisting(working);
                } else {
                    next=registry.create(working,id.toStdString(),name.toStdString(),{25,1});
                }
            }
            auto imported=importLiveCanvasCached(next,snapshot,signature);
            if (!imported.error.isEmpty()) throw std::runtime_error(imported.error.toStdString());
            result.session = next;
            result.count = imported.count;
            result.mediaCopyFiles = imported.stats.copiedFiles;
            result.mediaCopyBytes = imported.stats.copiedBytes;
            const auto failures=std::max<qsizetype>(imported.report.issues.size(),
                imported.stats.missing + snapshot["unavailable"].toArray().size());
            result.summary = QStringLiteral("复制 %1 · 复用 %2 · 失败 %3")
                .arg(imported.stats.copiedFiles).arg(imported.stats.reusedFiles)
                .arg(failures);
            result.fingerprint = imported.fingerprint.isEmpty() ? result.fingerprint : imported.fingerprint;
            result.branch = Result::Branch::Full;
            fillAvailability(next);
            result.count=imported.count;
            result.status = result.count == 0
                ? QStringLiteral("当前画布没有可用素材")
                : QStringLiteral("已同步 %1 个版本，%2 条当前素材可用").arg(result.count).arg(result.availableCurrent);

            const bool metadataOnly=same && !appliedGraph.isEmpty() && appliedGraph==signature.graphFingerprint
                && !imported.stats.copiedFiles;
            result.skipRebuild=!same || metadataOnly;
            if (!preserveEdits) manduo::library::captureBaseline(target,next);
            manduo::library::registerProject(id,name,QStringLiteral("比格熊画布"));
            if (!metadataOnly) result.ids=canvasIds(imported.report);
            if (failures) {
                result.status=QStringLiteral("已同步 %1 个版本，%2 项未更新，请检查来源素材").arg(result.count).arg(failures);
                result.fingerprint.clear();
                QFile::remove(target+"/cache/sync.json");
            } else {
                manduo::canvas_sync::publishManifest(signature,imported.map);
            }
            return result;
        } catch (const std::exception& error) {
            Result result;
            result.error = QStringLiteral("同步失败：%1").arg(QString::fromUtf8(error.what()));
            return result;
        }
    }));
}

void Backend::saveCanvas() {
    if (canvasBusy() || !canSaveCanvas()) return;
    const auto id = liveCanvasId_.isEmpty() ? projectId() : liveCanvasId_;
    const auto name = projectName();
    const auto revisionAtStart = revision();
    const auto mediaEditsAtStart = canvasMediaEdits_;
    canvasJob_ = true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在保存「%1」…").arg(name));
    auto* job = new QFutureWatcher<QString>(this);
    connect(job, &QFutureWatcher<QString>::finished, this, [this, job, revisionAtStart, mediaEditsAtStart, name] {
        const auto error = job->result();
        job->deleteLater();
        canvasJob_ = false;
        emit canvasWorkflowChanged();
        if (!error.isEmpty()) {
            pendingCanvas_ = {};
            if (pendingSwitch_.savingContinuation)
                clearPendingSwitch();
            refresh(error);
            return;
        }
        savedCanvasRevision_ = revisionAtStart;
        savedCanvasMediaEdits_ = mediaEditsAtStart;
        refresh(QStringLiteral("已保存「%1」").arg(name));
        if (pendingSwitch_.purpose != SwitchPurpose::None || !pendingCanvas_.isEmpty()) {
            if (canvasDirty()) {
                QString purpose = QStringLiteral("switch");
                if (pendingSwitch_.purpose == SwitchPurpose::Close) purpose = QStringLiteral("close");
                else if (pendingSwitch_.purpose == SwitchPurpose::Sync) purpose = QStringLiteral("sync");
                emit confirmCanvasChange(projectName(), purpose);
            } else {
                finishCanvasChange();
            }
        }
    });
    job->setFuture(QtConcurrent::run([id, target = session_]() -> QString {
        try {
            const auto directory = canvasSaveDirectory(id);
            if (!QDir().mkpath(directory)) throw std::runtime_error("无法创建保存目录");
            QLockFile lock(QDir(directory).filePath("project.lock"));
            if (!lock.tryLock(10000)) throw std::runtime_error("工程正在保存，请重试");
            const auto previous = readCanvasGeneration(directory);
            QTemporaryDir stage(QDir(directory).filePath("staging-XXXXXX"));
            if (!stage.isValid()) throw std::runtime_error("无法创建保存副本");
            const auto generation = QUuid::createUuid().toString(QUuid::WithoutBraces);
            const auto path = manduo::pathFromUtf8(stage.path().toStdString());
            target->store().saveAs(path);
            {
                auto saved = manduo::project::ProjectStore::open(path);
                saved.collectMedia();
                saved.checkpoint();
            }
            if (!QDir().rename(stage.path(), QDir(directory).filePath(generation)))
                throw std::runtime_error("无法发布保存副本");
            QSaveFile pointer(QDir(directory).filePath("current"));
            const auto bytes = generation.toLatin1();
            if (!pointer.open(QIODevice::WriteOnly) || pointer.write(bytes) != bytes.size() || !pointer.commit())
                throw std::runtime_error("无法更新保存进度");
            manduo::library::captureBaseline(QString::fromStdString(manduo::pathToUtf8(target->root())),target);
            if (!previous.isEmpty()) QDir(QDir(directory).filePath(previous)).removeRecursively();
            return {};
        } catch (const std::exception& error) {
            return QStringLiteral("保存失败：%1").arg(QString::fromUtf8(error.what()));
        }
    }));
}

bool Backend::requestCanvasClose() {
    if (canvasBusy()) return false;
    if (pendingSwitch_.purpose == SwitchPurpose::OpenDir || pendingSwitch_.purpose == SwitchPurpose::CreateDir) {
        // Directory picker / leave-confirm abandoned: never keep the close button dead.
        clearPendingSwitch();
        refresh(QStringLiteral("已取消工程切换"));
    }
    if (pendingSwitch_.purpose != SwitchPurpose::None) return false;
    if (!canvasDirty()) return true;
    pendingSwitch_.purpose = SwitchPurpose::Close;
    pendingSwitch_.serial = ++switchSerial_;
    pendingSwitch_.sourceRoot = projectPath();
    pendingSwitch_.rememberRecent = false;
    emit confirmCanvasChange(projectName(), QStringLiteral("close"));
    return false;
}

void Backend::finishCanvasChange() {
    continuePendingSwitch();
}

QStringList Backend::recoveryPoints() const {
    if (!session_) return {};
    QDir folder(QDir(projectPath()).filePath(".recovery"));
    QStringList entries;
    const QRegularExpression pattern("^r[0-9]{17}-[0-9a-f]{32}$");
    for (const auto& item : folder.entryInfoList(QDir::Dirs|QDir::NoDotAndDotDot|QDir::NoSymLinks,QDir::Name|QDir::Reversed)) {
        if (!pattern.match(item.fileName()).hasMatch()) continue;
        QFileInfo db(QDir(item.filePath()).filePath("project.manduo"));
        if (db.isFile() && !db.isSymLink()) entries.push_back(item.fileName());
    }
    return entries;
}

void Backend::saveRecoveryPoint(bool automatic) {
    if (!session_ || recoveryBusy_ || canvasBusy()) return;
    const auto target = session_;
    const auto rev = revision();
    const auto edits = canvasMediaEdits_;
    if (automatic && rev==lastRecoveryRevision_ && edits==lastRecoveryEdits_) return;
    const auto id = "r" + QDateTime::currentDateTimeUtc().toString("yyyyMMddhhmmsszzz") + "-" +
        QUuid::createUuid().toString(QUuid::Id128);
    const auto root = QDir(projectPath()).filePath(".recovery");
    if (QFileInfo(root).isSymLink()) return;
    const auto directory = QDir(root).filePath(id);
    auto* job = new QFutureWatcher<QString>(this);
    recoveryBusy_ = true;
    if (!automatic) refresh(QStringLiteral("正在创建恢复点"));
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        auto error = job->result();
        job->deleteLater();
        recoveryBusy_ = false;
        if (target!=session_) return;
        if (!error.isEmpty()) { refresh(mapProjectError(error)); return; }
        lastRecoveryRevision_=rev;
        lastRecoveryEdits_=edits;
        const auto points = recoveryPoints();
        // Delete only the app-created database, never a directory tree or user media.
        for (int i=5;i<points.size();++i) {
            QDir old(QDir(root).filePath(points[i]));
            if (old.entryList(QDir::AllEntries|QDir::NoDotAndDotDot|QDir::Hidden).size()!=1) continue;
            if (old.remove("project.manduo")) QDir(root).rmdir(points[i]);
        }
        if (!automatic) refresh(QStringLiteral("已创建恢复点"));
        emit recoveryChanged();
    });
    job->setFuture(QtConcurrent::run([target,directory]() -> QString {
        try {
            target->store().saveRecovery(manduo::pathFromUtf8(directory.toStdString()));
            return {};
        } catch (const std::exception& e) { return QString::fromUtf8(e.what()); }
    }));
}

void Backend::recoverCopy(const QString& id, QString destination) {
    if (!session_ || canvasBusy() || recoveryBusy_ || !recoveryPoints().contains(id)) return;
    if (destination.isEmpty()) destination=nativePickFolder(L"将恢复点还原到新目录");
    if (destination.isEmpty()) return;
    const auto path = normalizeProjectDir(destination);
    QString err;
    if (!preflightDirectory(SwitchPurpose::CreateDir,path,&err)) { refresh(err); return; }
    const auto source=QDir(projectPath()).filePath(".recovery/"+id+"/project.manduo");
    auto* job = new QFutureWatcher<QString>(this);
    const auto target=session_;
    recoveryBusy_=true;
    refresh(QStringLiteral("正在恢复到新工程"));
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        auto error=job->result();
        job->deleteLater();
        recoveryBusy_=false;
        if (session_!=target) return;
        if (!error.isEmpty()) { refresh(mapProjectError(error)); return; }
        openProjectPrompt(path);
    });
    job->setFuture(QtConcurrent::run([target,source,path]() -> QString {
        try {
            target->store().restoreRecovery(manduo::pathFromUtf8(source.toStdString()),
                                            manduo::pathFromUtf8(path.toStdString()));
            return {};
        } catch (const std::exception& e) { return QString::fromUtf8(e.what()); }
    }));
}

void Backend::relinkPrompt() {
    if (!session_ || canvasBusy()) return;
    const auto root=nativePickFolder(L"查找与离线素材内容一致的文件");
    if (root.isEmpty()) return;
    auto target=session_;
    canvasJob_=true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在校验候选文件"));
    auto* job=new QFutureWatcher<QPair<int,QString>>(this);
    connect(job,&QFutureWatcher<QPair<int,QString>>::finished,this,[this,job,target] {
        const auto result=job->result();
        job->deleteLater();
        canvasJob_=false;
        emit canvasWorkflowChanged();
        if (session_!=target) return;
        if (!result.second.isEmpty()) { refresh(mapProjectError(result.second)); return; }
        if (result.first) {
            ++canvasMediaEdits_;
            indexedSource_.clear();
            rebuildEngine();
            pullFrames();
        }
        refresh(result.first ? QStringLiteral("已重连 %1 项离线素材").arg(result.first)
                             : QStringLiteral("未找到匹配的离线素材，请选择包含原文件的目录"));
    });
    job->setFuture(QtConcurrent::run([target,root]() -> QPair<int,QString> {
        try { return {target->store().relinkByHash(manduo::pathFromUtf8(root.toStdString())),{}}; }
        catch(const std::exception& e) { return {0,QString::fromUtf8(e.what())}; }
    }));
}

QVariantMap Backend::previewRate(int num,int den) const {
    if (!session_) return {};
    try {
        auto& store=session_->store();
        auto seq=store.previewRate({num,den});
        auto original=store.loadSequence(seq.sequenceId);
        if (original.revision!=seq.revision) return {{"error","工程已变化，请重新预览"}};
        QStringList changes;
        for (const auto* group:{&original.videoTracks,&original.audioTracks}) {
            for (const auto& track:*group) {
                const auto* after=manduo::findTrack(seq,track.trackId);
                for (size_t i=0;i<track.clips.size();++i) {
                    const auto& a=track.clips[i].timeline;
                    const auto& b=after->clips.at(i).timeline;
                    changes<<QString("%1   [%2, %3)  →  [%4, %5)").arg(QString::fromStdString(track.trackId))
                        .arg(a.begin).arg(a.end).arg(b.begin).arg(b.end);
                }
            }
        }
        return {{"revision",int(seq.revision)},{"changes",changes},
            {"summary",QString("%1/%2 → %3/%4 fps    %5 段    %6 条文字    %7 个标记")
                .arg(original.frameRate.num).arg(original.frameRate.den).arg(num).arg(den)
                .arg(changes.size()).arg(seq.captions.size()).arg(seq.markers.size())}};
    } catch (const std::exception& e) {return {{"error",QString::fromUtf8(e.what())}};}
}

bool Backend::copyRate(int num,int den,int rev) {
    if (!session_ || canvasBusy() || revision()!=rev) {refresh("请重新预览后再保存");return false;}
    const auto target=session_;
    const auto root=nativePickFolder(L"选择帧率副本的上级目录");
    if (root.isEmpty() || session_!=target || canvasBusy()) return false;
    const auto dest=QDir(root).filePath(QString("Manduo-%1-%2-%3").arg(num).arg(den)
        .arg(QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss")));
    canvasJob_=true;emit canvasWorkflowChanged();
    refresh("正在生成新帧率副本");
    auto* job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto err=job->result();job->deleteLater();
        canvasJob_=false;emit canvasWorkflowChanged();
        if (session_==target) refresh(err.isEmpty()?"已另存帧率副本 "+dest:err);
    });
    job->setFuture(QtConcurrent::run([target,dest,num,den,rev]()->QString {
        try {target->store().saveRateCopy(manduo::pathFromUtf8(dest.toStdString()),{num,den},rev);return {};}
        catch (const std::exception& e) {return QString::fromUtf8(e.what());}
    }));
    return true;
}

void Backend::saveCopyPrompt(bool portable) {
    if (!session_ || canvasBusy()) return;
    const auto path = nativePickFolder(portable ? L"选择存放工程包的上级目录" : L"另存工程副本");
    if (path.isEmpty()) return;
    const auto norm = normalizeProjectDir(path);
    QString error;
    if (!preflightDirectory(SwitchPurpose::CreateDir,norm,&error)) { refresh(error); return; }
    saveCopyAsync(portable ? QDir(norm).filePath("Manduo-"+QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss")) : norm,false,portable);
}

void Backend::saveCopyAsync(const QString& norm, bool leaving, bool portable) {
    if (!session_ || canvasBusy()) return;
    const auto target = session_;
    const auto rev = revision();
    const auto edits = canvasMediaEdits_;
    canvasJob_ = true;
    emit canvasWorkflowChanged();
    refresh(QStringLiteral("正在保存工程副本"));
    auto* job = new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto error = job->result();
        job->deleteLater();
        canvasJob_ = false;
        emit canvasWorkflowChanged();
        if (session_!=target || !error.isEmpty()) {
            if (leaving) clearPendingSwitch();
            if (session_==target) refresh(mapProjectError(error));
            return;
        }
        refresh(QStringLiteral("已保存工程副本到 %1").arg(norm));
        if (!leaving) return;
        if (revision()!=rev || canvasMediaEdits_!=edits) {
            clearPendingSwitch();
            refresh(QStringLiteral("已生成副本，保存期间有新编辑，请再次保存后离开"));
            return;
        }
        savedCanvasRevision_=rev;
        savedCanvasMediaEdits_=edits;
        finishCanvasChange();
    });
    job->setFuture(QtConcurrent::run([target,norm,leaving,portable]() -> QString {
        try {
            auto path = manduo::pathFromUtf8(norm.toStdString());
            if (portable) { target->store().package(path); return {}; }
            target->store().saveAs(path);
            if (leaving) {
                auto saved = manduo::project::ProjectStore::open(path);
                saved.collectMedia();
                saved.checkpoint();
            }
            return {};
        } catch (const std::exception& ex) { return QString::fromUtf8(ex.what()); }
    }));
}

void Backend::resolveCanvasChange(const QString& action) {
    if (canvasBusy() && action != QLatin1String("cancel")) return;
    if (action == QLatin1String("save")) {
        if (!canSaveCanvas()) {
            // Dirty scratch without host canvas id: save as independent directory then continue.
            const auto path = nativePickFolder(L"保存工程副本");
            if (path.isEmpty()) {
                // cancel leave / cancel picker — drop pending so close stays usable
                clearPendingSwitch();
                refresh(QStringLiteral("已取消保存"));
                return;
            }
            const auto norm = normalizeProjectDir(path);
            QString err;
            if (!preflightDirectory(SwitchPurpose::CreateDir, norm, &err)) {
                clearPendingSwitch();
                refresh(err);
                return;
            }
            if (pendingSwitch_.purpose == SwitchPurpose::Close) emit closeSaveStarted();
            saveCopyAsync(norm,true);
            return;
        }
        pendingSwitch_.savingContinuation = true;
        if (pendingSwitch_.purpose == SwitchPurpose::Close) emit closeSaveStarted();
        saveCanvas();
    } else if (action == QLatin1String("discard")) {
        if (canvasDirty()) {
            try { manduo::library::discardChanges(session_); }
            catch (const std::exception& e) {
                refresh(QStringLiteral("无法恢复上次剪辑：%1").arg(QString::fromUtf8(e.what())));
                pendingCanvas_={};
                clearPendingSwitch();
                emit importThumbsPrepared({});
                return;
            }
        }
        finishCanvasChange();
    } else {
        if (pendingSwitch_.purpose==SwitchPurpose::Sync) emit importThumbsPrepared({});
        pendingCanvas_ = {};
        clearPendingSwitch();
    }
}

bool Backend::openHostCanvas(const QString& path)
{
    QFile source(path);
    if (!source.open(QIODevice::ReadOnly)) {
        refresh(QStringLiteral("画布素材清单无法读取"));
        return false;
    }
    const auto snapshot = QJsonDocument::fromJson(source.readAll()).object();
    const auto id = snapshot.value("projectId").toString();
    const auto kind = snapshot.value("canvasKind").toString();
    if (!validCanvasDocument(snapshot,false) || !isCanvasProjectId(id)
        || (kind != "segment" && kind != "free") || snapshot.value("versions").toArray().isEmpty()) {
        refresh(QStringLiteral("画布素材清单无效"));
        return false;
    }
    const auto storage = canvasProjectsPath();
    if (storage.isEmpty()) {
        refresh(QStringLiteral("无法定位剪辑工程目录"));
        return false;
    }
    const auto project = QDir(storage).filePath(id);
    const bool opened = QFileInfo::exists(QDir(project).filePath("project.manduo"))
        ? openProject(project)
        : createProject(project, id, canvasProjectName(snapshot,
            kind == "segment" ? QStringLiteral("片段画布") : QStringLiteral("自由画布")));
    if (!opened) return false;
    endThumbBatch();
    appSettings().remove("hiddenSnapshots/"+id);
    emit importFlowStarted(QStringLiteral("正在导入画布素材"));
    refresh(QStringLiteral("正在导入画布素材"));
    const auto mediaRoot = QDir(project).filePath("host-originals");
    auto* job = new QFutureWatcher<QJsonObject>(this);
    connect(job, &QFutureWatcher<QJsonObject>::finished, this, [this, job, target = session_]() {
        const auto document = job->result();
        job->deleteLater();
        try {
            const auto json = nlohmann::json::parse(QJsonDocument(document).toJson(QJsonDocument::Compact).constData());
            manduo::project::CanvasImportResult report;
            const int count = target->store().importCanvas(json,false,nullptr,&report);
            if (session_ == target) {
                rebuildEngine();
                invalidateNames();
                refresh(QStringLiteral("已导入 %1 个画布版本").arg(count));
                prepareImportThumbs(canvasIds(report));
            }
        } catch (const std::exception& error) {
            if (session_ == target) {
                emit importThumbsPrepared({});
                refresh(QString::fromUtf8(error.what()));
            }
            else qWarning("Could not finish importing the previous canvas project");
        }
    });
    job->setFuture(QtConcurrent::run([snapshot, mediaRoot]() {
        return retainHostMedia(snapshot, mediaRoot);
    }));
    return true;
}

bool Backend::importCanvasFile(const QString& path)
{
    if (!session_) return openCanvasFile(path);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        refresh("Cannot read " + path);
        return false;
    }
    endThumbBatch();
    emit importFlowStarted(QStringLiteral("正在导入画布素材"));
    try {
        const auto text = f.readAll().toStdString();
        const auto snap = nlohmann::json::parse(text);
        manduo::project::CanvasImportResult report;
        const int n = session_->store().importCanvas(snap,false,nullptr,&report);
        if (n > 0) ++canvasMediaEdits_;
        QString label;
        if (snap.contains("name") && snap["name"].is_string()) label = QString::fromStdString(snap["name"].get<std::string>());
        else if (snap.contains("canvasId") && snap["canvasId"].is_string()) label = QString::fromStdString(snap["canvasId"].get<std::string>());
        if (label.isEmpty() && snap.contains("versions") && snap["versions"].is_array() && !snap["versions"].empty()) {
            const auto& v0 = snap["versions"][0];
            if (v0.contains("alias") && v0["alias"].is_string()) label = QString::fromStdString(v0["alias"].get<std::string>());
        }
        if (!label.isEmpty() && QFileInfo(projectPath()).absolutePath() != canvasProjectsPath())
            canvasName_ = label;
        rebuildEngine();
        invalidateNames();
        refresh(QStringLiteral("已导入 %1 个画布版本").arg(n));
        emit projectChanged();
        emit selectionChanged();
        prepareImportThumbs(canvasIds(report));
        return n > 0;
    } catch (const std::exception& ex) {
        emit importThumbsPrepared({});
        refresh(QString::fromUtf8(ex.what()));
        return false;
    }
}


QString Backend::agentHandoffText() const
{
    const QStringList candidates = {
        QCoreApplication::applicationDirPath() + "/mcp-handoff.txt",
        repoFileIfExists(QStringLiteral("prototype/mcp-handoff.txt")),
        QDir(QCoreApplication::applicationDirPath() + "/../../prototype").absoluteFilePath("mcp-handoff.txt")
    };
    for (const auto& path : candidates) {
        QFile f(path);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text))
            return QString::fromUtf8(f.readAll()).trimmed();
    }
    return QStringLiteral("请连接独立剪辑台 bgxiong-manduo 的 MCP 服务。若已加载该服务，直接用只读调用验证。否则在运行剪辑台的 Windows 用户环境中，展开 %LOCALAPPDATA%\\BGXiong\\Manduo\\mcp-connect 并读取其中的「接入说明.md」和「mcp.json」。目录名 Manduo 是安装标识。把配置中的服务项合并到你所用客户端，保留其他 MCP 服务。也可根据该配置启动同一 stdio 程序验证。先 initialize，再 tools/list，调用 manduo_connection_status，并读 manduo://docs/connect。按实际发现结果报告是否连通以及有哪些能力。接入目录不存在时，请先在本机 bgxiong-manduo 接入组件中运行「复制给智能体.cmd」。比格熊可关闭；当前无需令牌。远程环境不能运行本机 stdio 时请标明限制，不使用 Creator 凭证。");
}

bool Backend::copyAgentHandoff()
{
    const auto text = agentHandoffText();
    if (text.isEmpty()) {
        refresh("接入说明读取失败，请重试");
        return false;
    }
    if (auto* cb = QGuiApplication::clipboard()) {
        cb->setText(text);
        refresh("已复制 bgxiong-manduo 接入说明");
        return true;
    }
    refresh("无法访问剪贴板");
    return false;
}

#ifdef _WIN32
static QString nativeExportPath(bool video,const QString& format={})
{
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrFilter = format=="srt"?L"SRT\0*.srt\0":format=="vtt"?L"WebVTT\0*.vtt\0":format=="png"?L"PNG (*.png)\0*.png\0":format=="wav"?L"WAV (*.wav)\0*.wav\0":video ? L"MP4 (*.mp4)\0*.mp4\0" : L"JSON (*.json)\0*.json\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"\u5bfc\u51fa\u5de5\u7a0b";
    ofn.lpstrDefExt = format=="srt"?L"srt":format=="vtt"?L"vtt":format=="png"?L"png":format=="wav"?L"wav":video ? L"mp4" : L"json";
    if (!GetSaveFileNameW(&ofn)) return {};
    return QString::fromWCharArray(buf.c_str());
}
#else
static QString nativeExportPath(bool,const QString& = {}) { return {}; }
#endif

QString Backend::captionData() const {
    if (!session_) return "[]";
    auto& store=session_->store();
    return QString::fromStdString(nlohmann::json(store.loadSequence(store.sequenceIds().front()).captions).dump());
}

bool Backend::saveCaptions(const QString& json,int expectedRevision) {
    if (!session_ || revision()!=expectedRevision) { refresh("工程已变化，请重新打开字幕");return false; }
    try {
        auto cues=nlohmann::json::parse(json.toStdString()).get<std::vector<manduo::Cue>>();
        std::stable_sort(cues.begin(),cues.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
        return commitOps({manduo::SetCaptions{std::move(cues)}},"编辑字幕");
    } catch (...) { refresh("请检查字幕文字、时间和样式");return false; }
}

bool Backend::recognizeClip(const QString& language) {
    if (!session_ || recognition_ || language.trimmed().isEmpty()) return false;
    auto owner=session_;
    auto& store=owner->store();
    const auto seq=store.loadSequence(store.sequenceIds().front());
    const auto* selected=manduo::findClip(seq,selectedClipId_.toStdString());
    if (!selected) {refresh("请先在时间线上选择一段带声素材");return false;}
    auto rec=store.getAsset(selected->assetVersionId);
    if (!rec || !rec->originalPath || !rec->hasAudio) {refresh("请选择已连接且有声音的片段");return false;}
    auto service=qEnvironmentVariable("MANDUO_ANY2TEXT");
    if (service.isEmpty()) {
        auto name=QStringLiteral("bgxiong-any2text");
#ifdef Q_OS_WIN
        name+=".exe";
#endif
        for (const auto& relative:QStringList{name,"../"+name,"../any2text/"+name}) {
            const auto info=QFileInfo(QDir(QCoreApplication::applicationDirPath()).filePath(relative));
            if (info.isFile()) {service=info.absoluteFilePath();break;}
        }
    }
    auto ff=QStandardPaths::findExecutable("ffmpeg");
    if (ff.isEmpty() || !QFileInfo(service).isAbsolute() || !QFileInfo(service).isExecutable()) {
        refresh("请安装 Any2Text 和 FFmpeg，或导入已有字幕");return false;
    }
    const auto clip=*selected;
    const auto rev=seq.revision;
    const auto fps=seq.frameRate;
    auto stage=std::make_shared<QTemporaryDir>();
    auto token=recognition_=std::make_shared<std::atomic_bool>(false);
    emit recognizingChanged();
    auto* job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto error=job->result();job->deleteLater();
        recognition_.reset();emit recognizingChanged();
        if (*token || owner!=session_) return;
        if (!error.isEmpty()) {emit captionDraft({},error);return;}
        if (revision()!=rev) {emit captionDraft({},"工程有新编辑，请重新选择片段");return;}
        const auto data=importCaptions(stage->filePath("output/clip.wav.srt"));
        if (data.isEmpty()) {emit captionDraft({},statusText());return;}
        QJsonArray draft;
        for (auto item:QJsonDocument::fromJson(data.toUtf8()).array()) {
            auto cue=item.toObject();
            const auto a=clip.timeline.begin+cue["begin"].toInteger();
            const auto b=std::min<int64_t>(clip.timeline.end,clip.timeline.begin+cue["end"].toInteger());
            if (a>=b) continue;
            cue["begin"]=qint64(a);cue["end"]=qint64(b);cue["language"]=language;
            draft.append(cue);
        }
        if (draft.isEmpty()) {emit captionDraft({},"没有与片段相交的字幕");return;}
        emit captionDraft(QString::fromUtf8(QJsonDocument(draft).toJson(QJsonDocument::Compact)),"");
    });
    job->setFuture(QtConcurrent::run([=]()->QString {
        try {
            if (rec->sha256 && manduo::project::sha256File(manduo::pathFromUtf8(*rec->originalPath))!=*rec->sha256)
                return "素材已改变，请重新链接";
            const auto& s=clip.sourceStart;
            const auto& e=clip.sourceEnd;
            double start=double(s.pts)*s.timeBase.num/s.timeBase.den;
            double end=double(e.pts)*e.timeBase.num/e.timeBase.den;
            return manduo::captions::run(service,{"--mcp"},ff,QString::fromStdString(*rec->originalPath),
                start,std::min(end-start,double(clip.timeline.duration())*fps.den/fps.num),language,*stage,*token);
        } catch (...) {return "读取素材失败，请检查原件";}
    }));
    return true;
}

QString Backend::importCaptions(const QString& path) {
    if (!session_) return {};
    auto file=path.isEmpty()?nativeOpenJsonFile(QGuiApplication::focusWindow(),true):path;
    if (file.isEmpty()) return {};
    QFile input(file);
    if (!input.open(QIODevice::ReadOnly) || input.size()>16*1024*1024) {refresh("请检查字幕文件及大小（最大 16 MB）");return {}; }
    auto bytes=input.readAll();
    if (!bytes.isValidUtf8()) {refresh("请先将字幕另存为 UTF-8");return {}; }
    QString doc=QString::fromUtf8(bytes).replace("\r\n","\n").replace('\r','\n').trimmed();
    static const QRegularExpression timing(R"(^(?:(\d{1,3}):)?(\d\d):(\d\d)[,.](\d{3})\s+-->\s+(?:(\d{1,3}):)?(\d\d):(\d\d)[,.](\d{3})(?:\s+.*)?$)");
    auto& store=session_->store();
    const double fps=double(store.frameRateNum())/store.frameRateDen();
    std::vector<manduo::Cue> cues;
    auto invalid=[this]()->QString {refresh("字幕时码或正文有误，请检查文件");return {};};
    for (auto block:doc.split(QRegularExpression("\\n[ \\t]*\\n+"),Qt::SkipEmptyParts)) {
        auto lines=block.trimmed().split('\n');
        if (lines.first().startsWith("WEBVTT") || lines.first().startsWith("NOTE ") ||
            lines.first()=="STYLE" || lines.first()=="REGION") continue;
        if (!lines.first().contains("-->")) lines.removeFirst();
        if (lines.size()<2) return invalid();
        const auto match=timing.match(lines.takeFirst().trimmed());
        if (!match.hasMatch()) return invalid();
        auto frame=[&](int i) -> qint64 {
            auto n=[&](int j){return match.captured(i+j).toInt();};
            if (n(1)>59 || n(2)>59) return -1;
            return qRound64((n(0)*3600+n(1)*60+n(2)+n(3)/1000.)*fps);
        };
        manduo::Cue cue;
        cue.begin=frame(1);
        cue.end=frame(5);
        cue.text=lines.join('\n').trimmed().toStdString();
        if (cue.begin<0 || cue.end<=cue.begin || cue.text.empty()) return invalid();
        cues.push_back(std::move(cue));
    }
    if (cues.empty()) return invalid();
    return QString::fromStdString(nlohmann::json(cues).dump());
}

bool Backend::exportCaptions(const QString& json,const QString& format,const QString& path) {
    if (!session_ || (format!="srt" && format!="vtt")) return false;
    auto& store=session_->store();
    auto stamp=[&](qint64 f) {
        auto t=qRound64(1000.*f*store.frameRateDen()/store.frameRateNum());
        return QString("%1:%2:%3%4%5").arg(t/3600000,2,10,QChar('0')).arg(t/60000%60,2,10,QChar('0'))
            .arg(t/1000%60,2,10,QChar('0')).arg(format=="srt"?",":".").arg(t%1000,3,10,QChar('0'));
    };
    QString body=format=="vtt"?"WEBVTT\n\n":"";
    int index=0;
    try {
        auto cues=nlohmann::json::parse(json.toStdString()).get<std::vector<manduo::Cue>>();
        std::stable_sort(cues.begin(),cues.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
        for (const auto& c:cues) {
            if (c.title) continue;
            if (c.begin<0 || c.end<=c.begin || c.text.empty()) {refresh("请检查字幕起止帧及正文");return false;}
            auto text=QString::fromStdString(c.text);
            text.replace("\n\n","\n \n");
            body+=QString::number(++index)+"\n"+stamp(c.begin)+" --> "+stamp(c.end)+"\n"+text+"\n\n";
        }
    } catch (...) {refresh("请检查字幕格式");return false;}
    if (!index) {refresh("当前语言没有可导出的字幕");return false;}
    auto file=path.isEmpty()?nativeExportPath(false,format):path;
    if (file.isEmpty()) return false;
    if (QFileInfo(file).suffix().toLower()!=format) {refresh("请选择对应的字幕扩展名");return false;}
    QSaveFile out(file);
    auto data=body.toUtf8();
    if (!out.open(QIODevice::WriteOnly) || out.write(data)!=data.size() || !out.commit()) {
        refresh("未能保存字幕，请更换目录");return false;
    }
    refresh("已导出字幕 "+file);
    return true;
}

bool Backend::exportProjectFile(const QString& path)
{
    if (!session_ || path.isEmpty()) return false;
    nlohmann::json doc;
    doc["schema"] = 1;
    doc["project"] = session_->store().projectName();
    doc["projectId"] = session_->projectId();
    doc["canvas"] = canvasName_.toStdString();
    doc["revision"] = session_->store().currentRevision();
    doc["fps"] = {
        {"num", session_->store().frameRateNum()},
        {"den", session_->store().frameRateDen()}
    };
    const auto ids = session_->store().sequenceIds();
    if (!ids.empty())
        doc["sequence"] = nlohmann::json::parse(manduo::toJson(session_->store().loadSequence(ids.front())).dump());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        refresh("无法写入 " + path);
        return false;
    }
    const auto text = QByteArray::fromStdString(doc.dump(2));
    if (f.write(text) != text.size()) {
        refresh("导出写入不完整");
        return false;
    }
    refresh("已导出剪辑工程 JSON");
    return true;
}

bool Backend::exportProjectPrompt()
{
    if (!session_) {
        refresh("请先打开或新建工程");
        return false;
    }
    const auto path = nativeExportPath(false);
    if (path.isEmpty()) return false;
    return exportProjectFile(path);
}

QString Backend::renderWarnings() const {
    if (!session_) return "请先打开工程";
    auto& store=session_->store();
    auto seq=store.loadSequence(store.sequenceIds().front());
    QStringList empty,muted,missing,fonts;
    for (const auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& track:*tracks) {
        const auto name=QString::fromStdString(track.name.empty()?track.trackId:track.name);
        if (track.clips.empty()) {empty<<name;continue;}
        if (track.muted) muted<<name;
        for (const auto& clip:track.clips) {
            if (!clip.enabled) continue;
            const auto rec=store.getAsset(clip.assetVersionId);
            const auto label=QString::fromStdString(rec?rec->alias:clip.assetVersionId);
            if (!rec || !rec->originalPath || !QFileInfo::exists(QString::fromStdString(*rec->originalPath))) missing<<label;
            if (!track.muted && clip.audio.muted) muted<<label;
        }
    }
    const auto families=QFontDatabase::families();
    for (const auto& cue:seq.captions) {
        const auto family=QString::fromStdString(cue.font);
        if (cue.visible && !family.isEmpty() && !families.contains(family,Qt::CaseInsensitive)) fonts<<family;
    }
    QStringList warnings;
    auto append=[&](QString title,QStringList list) {
        if (list.empty()) return;
        list.removeDuplicates();
        warnings<<title+" "+list.mid(0,4).join("、")+(list.size()>4?QString(" 等 %1 项").arg(list.size()):QString{});
    };
    append("离线",missing);append("缺少字体，将使用替代字体",fonts);append("静音",muted);append("空轨",empty);
    return warnings.join("  ·  ");
}

bool Backend::exportMediaPrompt(const QString& format,bool range,const QVariantMap& settings)
{
#ifdef MANDUO_HAS_MEDIA
    if (format!="mp4" && format!="wav" && format!="png") return false;
    if (!session_ || session_->store().sequenceIds().empty()) {
        refresh(QStringLiteral("请先打开工程"));
        return false;
    }
    auto path=nativeExportPath(true,format);
    if (path.isEmpty()) return false;
    if (QFileInfo(path).suffix().toLower()!=format) { refresh(QStringLiteral("请选择匹配的文件扩展名")); return false; }
    return exportMediaFile(path,range,settings);
#else
    return false;
#endif
}

QString Backend::renderTargetIssue(const QString& path, const QJsonObject& expected) {
    const QFileInfo destination(path);
    if (!expected.isEmpty() && !samePathSizeMtime(expected,sourceFingerprint(path)))
        return QStringLiteral("目标文件已变化，请另选文件重新导出");
    if (session_) {
        try {
            const auto absolute=destination.absoluteFilePath();
            const auto canonical=destination.canonicalFilePath();
#ifdef Q_OS_WIN
            constexpr auto sensitivity=Qt::CaseInsensitive;
#else
            constexpr auto sensitivity=Qt::CaseSensitive;
#endif
            for (const auto& media:session_->store().mediaPaths()) {
                const auto original=QDir::cleanPath(QString::fromStdString(media));
                if (original.compare(absolute,sensitivity)==0 ||
                    (!canonical.isEmpty() && original.compare(canonical,sensitivity)==0))
                    return QStringLiteral("请另选文件，不能覆盖原素材");
            }
        } catch (const std::exception&) {
            return QStringLiteral("无法核对工程素材，请检查工程连接后重试");
        }
    }
    if (!destination.exists()) return {};
    if (!destination.isFile() || !destination.isWritable())
        return QStringLiteral("目标不可写，请更换文件或目录");
#ifdef Q_OS_WIN
    // Probe delete sharing without truncating or marking the target for deletion.
    // Replacement still has to succeed after encoding.
    const auto native=QDir::toNativeSeparators(destination.absoluteFilePath()).toStdWString();
    const auto handle=CreateFileW(native.c_str(),DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                                  nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (handle!=INVALID_HANDLE_VALUE) CloseHandle(handle);
    else {
        const auto error=GetLastError();
        if (error==ERROR_SHARING_VIOLATION || error==ERROR_LOCK_VIOLATION)
            return QStringLiteral("目标文件被占用，请关闭后重试或更换文件名");
    }
#endif
    return {};
}

bool Backend::exportMediaFile(const QString& path,bool range,const QVariantMap& settings) {
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || session_->store().sequenceIds().empty()) return false;
    if (path.isEmpty()) return false;
    auto& store = session_->store();
    const auto revision = store.currentRevision();
    const auto sequence = store.loadSequence(store.sequenceIds().front());
    const auto format=QFileInfo(path).suffix().toLower();
    const bool still=format=="png";
    const int first=still?playhead_:range?programIn_:0;
    const int last=still?playhead_+1:range?programOut_:programLength_;
    if (first<0 || last<=first || last>programLength_) {refresh(QStringLiteral("请先选择有效的时间线范围"));return false;}
    if (format!="png" && format!="mp4" && format!="wav") return false;
    for (const auto& job:renders_) if ((job.status=="queued" || job.status=="running")
        && QFileInfo(job.path).absoluteFilePath().compare(QFileInfo(path).absoluteFilePath(),Qt::CaseInsensitive)==0) {
        refresh(QStringLiteral("该文件已在队列中，请选择其他文件名"));return false;
    }
    QStringList offline;
    nlohmann::json media = nlohmann::json::object();
    const auto add = [&](const auto& tracks) {
        for (const auto& track : tracks) {
            for (const auto& clip : track.clips) {
                if (!clip.enabled || media.contains(clip.assetVersionId)) continue;
                const auto record = store.getAsset(clip.assetVersionId);
                if (!record || !record->originalPath || !QFileInfo::exists(QString::fromStdString(*record->originalPath))) {
                    offline<<QString::fromStdString(record?record->alias:clip.assetVersionId);continue;
                }
                if (record->originalPath) media[clip.assetVersionId] = {
                    {"sha256",record->sha256.value_or("")},
                    {"path",*record->originalPath},{"kind",record->kindName()},{"hasAudio",!record->kind || record->hasAudio}};
            }
        }
    };
    add(sequence.videoTracks);
    add(sequence.audioTracks);
    if (!offline.empty()) {refresh(QStringLiteral("请重新链接 ")+offline.join("、"));return false;}
    if (media.empty() || revision != store.currentRevision()) {
        refresh(QStringLiteral("请补齐时间线素材后重试导出"));
        return false;
    }
    const auto output=manduo::pathFromUtf8(path.toStdString());
    for (const auto& input : media) {
        std::error_code ec;
        if (std::filesystem::equivalent(output,manduo::pathFromUtf8(input.at("path").get<std::string>()),ec)) {
            refresh(QStringLiteral("请另选文件，不能覆盖原素材"));
            return false;
        }
    }
    const QFileInfo destination(path);
    const auto target=sourceFingerprint(path);
    if (const auto issue=renderTargetIssue(path); !issue.isEmpty()) {
        refresh(issue);
        return false;
    }
    auto options=QJsonObject::fromVariantMap(settings);
    options.insert("progress",true);
    const auto rate=options.value("rate").toInt(48000),ch=options.value("channels").toInt(2);
    const auto duration=(last-first)/sequence.frameRate.toDouble();
    const auto kbps=options.value("kbps").toInt();
    const qint64 need=still?0:qint64(duration*(format=="wav"?rate*ch*2.:(kbps?kbps+128:128)*125.));
    const QStorageInfo disk(destination.absolutePath());
    if (disk.isValid() && disk.bytesAvailable()>=0 && disk.bytesAvailable()<need) {
        refresh("保存空间不足，请更换磁盘");return false;
    }
    auto parsed=nlohmann::json::parse(QJsonDocument(options).toJson().toStdString());
    const auto snapshot=QByteArray::fromStdString(nlohmann::json{
        {"output",parsed},{"sequence",manduo::toJson(sequence)},{"media",media},{"beginFrame",first},{"endFrame",last}
    }.dump());
    renders_.append(RenderJob{++nextRender_,path,snapshot,revision,"queued",target});
    exportInProgress_=true;
    emit exportChanged();
    refresh(QStringLiteral("已加入导出队列"));
    QTimer::singleShot(0,this,&Backend::startRender);
    return true;
#else
    return false;
#endif
}

QVariantList Backend::exportJobs() const {
    QVariantList jobs;
    for (const auto& j:renders_) jobs.append(QVariantMap{{"id",j.id},{"file",QFileInfo(j.path).fileName()},
        {"revision",j.revision},{"state",j.status},{"percent",j.percent},{"error",j.error}});
    return jobs;
}

void Backend::manageExport(int id,const QString& action) {
    for (auto& j:renders_) if (j.id==id) {
        if (action=="folder") QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(j.path).absolutePath()));
        if (action=="cancel" && j.status=="running") {
            j.canceled=true;
            if (exportWorker_) exportWorker_->kill();
        } else if (action=="cancel" && j.status=="queued") {j.status="canceled";j.canceled=true;}
        else if (action=="retry" && (j.status=="failed" || j.status=="canceled")) {
            for (const auto& job:renders_) if ((job.status=="queued" || job.status=="running") &&
                QFileInfo(job.path).absoluteFilePath().compare(QFileInfo(j.path).absoluteFilePath(),Qt::CaseInsensitive)==0) return;
            j.status="queued";
            j.canceled=false;
            j.percent=0;
            j.error.clear();
            exportInProgress_=true;
        }
        emit exportChanged();
        QTimer::singleShot(0,this,&Backend::startRender);
        return;
    }
}

void Backend::endRender(bool success) {
    for (auto& job:renders_) if (job.id==runningRender_) {
        job.status=job.canceled?"canceled":success?"done":"failed";
        if (success) {job.snapshot.clear();job.percent=100;}
        break;
    }
    if (exportWorker_) exportWorker_->deleteLater();
    exportWorker_=nullptr;
    runningRender_=0;
    exportInProgress_=std::any_of(renders_.cbegin(),renders_.cend(),[](const auto& j){return j.status=="queued";});
    emit exportChanged();
    refresh(success?QStringLiteral("已导出成片"):QStringLiteral("导出已停止，请检查队列"));
    QTimer::singleShot(0,this,&Backend::startRender);
}

void Backend::startRender() {
    if (runningRender_) return;
    auto it=std::find_if(renders_.begin(),renders_.end(),[](const auto& j){return j.status=="queued";});
    if (it==renders_.end()) { exportInProgress_=false;return; }
    const auto path=it->path;
    const auto snapshot=it->snapshot;
    runningRender_=it->id;
    it->status="running";
    if (const auto issue=renderTargetIssue(path,it->target); !issue.isEmpty()) {
        it->error=issue;
        endRender(false);
        return;
    }
    auto* worker=exportWorker_=new QProcess(this);
    auto temporary=std::make_shared<QTemporaryDir>(QFileInfo(path).absolutePath()+"/.render-XXXXXX");
    if (!temporary->isValid()) {endRender(false);return;}
    const auto staged=temporary->filePath("result."+QFileInfo(path).suffix().toLower());
    connect(worker,&QProcess::readyReadStandardError,this,[this,worker] {
        if (worker!=exportWorker_) return;
        worker->setReadChannel(QProcess::StandardError);
        int percent=-1;
        while (worker->canReadLine()) {
            const auto line=worker->readLine().trimmed();
            if (line.startsWith("MD_PROGRESS ")) percent=line.mid(12).toInt();
            else qWarning().noquote()<<line;
        }
        if (percent<0) return;
        for (auto& j:renders_) if (j.id==runningRender_) {
            j.percent=std::clamp(percent,0,99);
            break;
        }
        emit exportChanged();
    });
    connect(worker,&QProcess::started,worker,[worker,snapshot]{
        worker->write(snapshot);
        worker->closeWriteChannel();
    });
    connect(worker,&QProcess::errorOccurred,this,[this,worker](QProcess::ProcessError error) {
        if (worker==exportWorker_ && error==QProcess::FailedToStart) endRender(false);
    });
    connect(worker,&QProcess::finished,this,[this,worker,path,staged,temporary](int code,QProcess::ExitStatus status) {
        if (worker!=exportWorker_) return;
        bool promoted=false;
        const auto found=std::find_if(renders_.cbegin(),renders_.cend(),[this](const auto& j){return j.id==runningRender_;});
        if (found!=renders_.cend() && !found->canceled && code==0 && status==QProcess::NormalExit && QFileInfo(staged).size()>0) {
            const auto issue=renderTargetIssue(path,found->target);
            if (issue.isEmpty()) {
                std::error_code ec;
                std::filesystem::rename(manduo::pathFromUtf8(staged.toStdString()),manduo::pathFromUtf8(path.toStdString()),ec);
                promoted=!ec;
            } else {
                for (auto& job:renders_) if (job.id==runningRender_) job.error=issue;
            }
        }
        if (!promoted) {
            const auto message=worker->readAllStandardOutput()+worker->readAllStandardError();
            qWarning().noquote()<<message;
            for (auto& j:renders_) if (j.id==runningRender_ && !j.canceled && j.error.isEmpty())
                j.error=message.contains("media_changed")?"原件已变更":message.contains("short_")?"请提高帧率":
                    message.contains("media_graph")?"检查素材和效果":code==0?"请关闭目标文件":"检查参数及空间";
        }
        endRender(promoted);
    });
    worker->setWorkingDirectory(QCoreApplication::applicationDirPath());
    worker->start(QCoreApplication::applicationDirPath()+"/manduo-cli.exe",{"export-snapshot","-",staged});
    emit exportChanged();
}

bool Backend::previewClipTransform(double scale, double rotationDeg, double x, double y)
{
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || !media_ || session_->store().sequenceIds().empty()) return false;
    ensureProgramGraph();
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    auto* clip = manduo::findClip(seq, selectedClipId_.toStdString());
    if (!clip) return false;
    auto& t=clip->transform;
    t.scale=scale;t.rotationDeg=rotationDeg;t.x=x;t.y=y;
    if (!media_->buildGraph(seq)) return false;
    pullFrames();
    return true;
#else
    Q_UNUSED(scale); Q_UNUSED(rotationDeg); Q_UNUSED(x); Q_UNUSED(y);
    return false;
#endif
}

bool Backend::previewClipGain(double gainDb)
{
#ifdef MANDUO_HAS_MEDIA
    if (!session_ || !media_ || session_->store().sequenceIds().empty()) return false;
    ensureProgramGraph();
    auto seq = session_->store().loadSequence(session_->store().sequenceIds().front());
    auto* clip = manduo::findClip(seq, selectedClipId_.toStdString());
    if (!clip) return false;
    clip->audio.gainDb = gainDb;
    clip->audio.muted=gainDb<=-60.;
    if (!media_->buildGraph(seq)) return false;
    pullFrames();
    return true;
#else
    Q_UNUSED(gainDb);
    return false;
#endif
}

QString Backend::clipPreviewUrl(const QString& clipId, int width, int height, bool defer)
{
    if (!session_ || clipId.isEmpty()) return {};
    width = std::max(8, std::min(width, 800));
    height = std::max(8, std::min(height, 240));
    const auto& seq=viewSequence();
    const auto item=stripClips_.find(clipId.toStdString());
    if (item==stripClips_.end()) return {};
    const auto* clip=item->second;
    const auto rec = session_->store().getAsset(clip->assetVersionId);
    QString mediaPath;
    if (rec && rec->originalPath) mediaPath = QString::fromStdString(*rec->originalPath);
    const auto accent=skinToken("accent");
    const auto keySrc = "strip3|"+accent+"|"+QString::number(QFileInfo(mediaPath).lastModified().toMSecsSinceEpoch())+"|"
        + QString::fromStdString(clip->sourceStart.timeBase.toString())+"|"+QString::fromStdString(seq.frameRate.toString())+"|"+QString::fromStdString(rec?rec->sha256.value_or(""):"")+"|"+clipId + "|" + QString::fromStdString(clip->assetVersionId) + "|"
        + QString::number(clip->sourceStart.pts) + "|" + QString::number(clip->sourceEnd.pts) + "|"
        + (clip->speed ? QString::fromStdString(nlohmann::json(*clip->speed).dump()) : QString{}) + "|"
        + QString::number(width) + "x" + QString::number(height) + "|" + mediaPath;
    const auto digest = QCryptographicHash::hash(keySrc.toUtf8(), QCryptographicHash::Sha1).toHex();
    const auto dir = QDir(thumbCacheDir()).filePath("strips");
    QDir().mkpath(dir);
    const auto outPath = dir + "/" + digest + ".png";
    if (QFileInfo::exists(outPath) && QFileInfo(outPath).size() > 32)
        return QUrl::fromLocalFile(outPath).toString();

    QImage img(width, height, QImage::Format_RGB888);
    img.fill(QColor("#2a2e36"));
    const auto* lane=manduo::findTrack(seq,clip->trackId);
    const bool audioClip=lane && lane->kind==manduo::TrackKind::Audio;
#ifdef MANDUO_HAS_MEDIA
    if (media_ && media_->ok() && !mediaPath.isEmpty() && QFileInfo::exists(mediaPath)) {
        const auto fsPath = std::filesystem::path(mediaPath.toStdWString());
        const int64_t src0 = manduo::ticksToProjectFrame(clip->sourceStart.pts,clip->sourceStart.timeBase,seq.frameRate);
        const int64_t src1 = std::max(src0 + 1, manduo::ticksToProjectFrame(clip->sourceEnd.pts,clip->sourceEnd.timeBase,seq.frameRate));
        if (audioClip) {
            const auto make=[outPath,mediaPath,accent,width,height,from=clip->sourceStart,to=clip->sourceEnd,
                             hash=QString::fromStdString(rec?rec->sha256.value_or(""):"")] {
                try {
                    auto strip=waveform(mediaPath,hash,{width,height},accent,from,to);
                    QSaveFile file(outPath);
                    return !strip.isNull() && file.open(QIODevice::WriteOnly) && strip.save(&file,"PNG") && file.commit();
                } catch (...) {return false;}
            };
            if (!defer) return make()?QUrl::fromLocalFile(outPath).toString():QString{};
            if (!pendingStrips_.contains(outPath)) {
                pendingStrips_.insert(outPath);
                auto* watcher=new QFutureWatcher<bool>(this);
                connect(watcher,&QFutureWatcher<bool>::finished,this,[this,watcher,outPath,clipId,owner=session_]{
                    pendingStrips_.remove(outPath);
                    watcher->deleteLater();
                    if (watcher->result() && session_==owner) emit stripReady(clipId);
                });
                watcher->setFuture(QtConcurrent::run(waveformPool(),make));
            }
            return {};
        } else {
            const int tileW = std::max(16, height * 16 / 9);
            const int tiles = std::max(1, (width + tileW - 1) / tileW);
            QPainter p(&img);
            std::optional<manduo::SpeedMap> sm;
            if (clip->speed && !clip->speed->keys.empty()) {
                const double u0 = manduo::ticksToProjectFrameDouble(clip->sourceStart.pts, clip->sourceStart.timeBase, seq.frameRate);
                const double u1 = manduo::ticksToProjectFrameDouble(clip->sourceEnd.pts, clip->sourceEnd.timeBase, seq.frameRate);
                sm.emplace(clip->speed, u0, u1);
            }
            for (int i = 0; i < tiles; ++i) {
                const int64_t fr = sm
                    ? static_cast<int64_t>(std::llround(sm->sourceAtTimeline(double(clip->timeline.duration()) * i / std::max(1, tiles))))
                    : (src0 + ((src1 - src0 - 1) * i) / std::max(1, tiles));
                int w = 0, h = 0;
                std::vector<uint8_t> rgb;
                if (!media_->getMediaFrameRgb(fsPath, fr, w, h, rgb, tileW, height,seq.frameRate)) continue;
                QImage tile = QImage(rgb.data(), w, h, w * 3, QImage::Format_RGB888).copy();
                p.drawImage(QRect(i * tileW, 0, tileW, height), tile);
            }
            p.end();
        }
    }
#endif
    if (!img.save(outPath, "PNG")) return {};
    return QUrl::fromLocalFile(outPath).toString();
}


bool Backend::agentRunActive() const { return agentMonitor_.active(); }
QString Backend::agentRunId() const { return agentMonitor_.runId(); }
QString Backend::agentRunStatus() const { return agentMonitor_.status(); }
QString Backend::agentRunPhase() const { return agentMonitor_.phase(); }
QString Backend::agentRunStep() const { return agentMonitor_.stepSummary(); }
bool Backend::agentFollowLive() const { return agentMonitor_.followLive(); }
qint64 Backend::agentRunRevision() const { return agentMonitor_.revision(); }
void Backend::setAgentFollowLive(bool on) { agentMonitor_.setFollowLive(on); }
bool Backend::stopAgentRun() { return agentMonitor_.stopRun(); }

QString Backend::checkProgramUpdateJson(const QString& latestJson, const QString& currentVersion) {
    try {
        const auto latest = nlohmann::json::parse(latestJson.toStdString());
        const auto out = manduo::application::ProgramUpdate::parseLatest(latest, currentVersion.toStdString());
        return QString::fromStdString(out.dump());
    } catch (const std::exception& ex) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "exception"}, {"message", ex.what()}}}}).dump());
    }
}

QString Backend::updateStatusJson(const QString& argsJson) {
    try {
        const auto args = nlohmann::json::parse(argsJson.isEmpty() ? "{}" : argsJson.toStdString());
        return QString::fromStdString(manduo::application::ProgramUpdate::queryStatus(args).dump());
    } catch (const std::exception& ex) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "exception"}, {"message", ex.what()}}}}).dump());
    }
}

QString Backend::planRulePackSwitchJson(const QString& activeJson, const QString& incomingJson, bool compileOk) {
    try {
        nlohmann::json active = nlohmann::json::parse(activeJson.isEmpty() ? "null" : activeJson.toStdString());
        const auto incoming = nlohmann::json::parse(incomingJson.toStdString());
        const auto out = manduo::application::RulePackUpdate::planSwitch(active, incoming, compileOk);
        return QString::fromStdString(out.dump());
    } catch (const std::exception& ex) {
        return QString::fromStdString(nlohmann::json({{"ok", false}, {"error", {{"code", "exception"}, {"message", ex.what()}}}}).dump());
    }
}
