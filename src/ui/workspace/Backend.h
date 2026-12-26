#pragma once
#include "application/Session.h"
#include "AgentRunMonitor.h"
#include "project/ProjectStore.h"
#include <QCache>
#include <QImage>
#include <QProcess>
#include <QQueue>
#include <QSet>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QTemporaryFile>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QVariant>
#include <QSettings>
#include <filesystem>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#ifdef MANDUO_HAS_MEDIA
#include "media/Engine.h"
#endif

class QLockFile;

struct CanvasActivity {
    qint64 lastMs = 0;
    int phase = 0;
    int done = -1;
    bool advance(const QJsonObject& event, qint64 now) {
        const auto name = event["phase"].toString();
        const int next = event.contains("projectId") ? 1 : name == "scan" ? 2 : name == "probe" ? 3 : 0;
        const int count = next == 1 ? 0 : event["done"].toInt(-1);
        if (!next || next < phase || count < 0 || (phase == next && count <= done)) return false;
        phase = next;
        done = count;
        lastMs = now;
        return true;
    }
    bool expired(qint64 now) const { return now - lastMs >= 10 * 60 * 1000; }
};

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool recognizing READ recognizing NOTIFY recognizingChanged)
    Q_PROPERTY(QString voiceState READ voiceState NOTIFY voiceChanged)
    Q_PROPERTY(bool processingClip READ processingClip NOTIFY processingClipChanged)
    Q_PROPERTY(bool importing READ importing NOTIFY importingChanged)
    Q_PROPERTY(QString projectPath READ projectPath NOTIFY projectChanged)
    Q_PROPERTY(QString projectId READ projectId NOTIFY projectChanged)
    Q_PROPERTY(int labelRevision READ labelRevision NOTIFY projectChanged)
    Q_PROPERTY(QString projectName READ projectName NOTIFY projectChanged)
    Q_PROPERTY(QString canvasName READ canvasName NOTIFY projectChanged)
    Q_PROPERTY(QString formatSummary READ formatSummary NOTIFY projectChanged)
    Q_PROPERTY(int revision READ revision NOTIFY projectChanged)
    Q_PROPERTY(QString sequenceJson READ sequenceJson NOTIFY projectChanged)
    Q_PROPERTY(bool exporting READ exporting NOTIFY exportChanged)
    Q_PROPERTY(QVariantList exportJobs READ exportJobs NOTIFY exportChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY projectChanged)
    Q_PROPERTY(QString proxyState READ proxyState NOTIFY proxyChanged)
    Q_PROPERTY(bool playing READ playing NOTIFY playingChanged)
    Q_PROPERTY(QString outputDevice READ outputDevice NOTIFY outputDeviceChanged)
    Q_PROPERTY(double busPeak READ busPeak NOTIFY levelsChanged)
    Q_PROPERTY(double busLufs READ busLufs NOTIFY levelsChanged)
    Q_PROPERTY(double leftPeak READ leftPeak NOTIFY levelsChanged)
    Q_PROPERTY(double rightPeak READ rightPeak NOTIFY levelsChanged)
    Q_PROPERTY(int playhead READ playhead NOTIFY playheadChanged)
    Q_PROPERTY(int sourcePlayhead READ sourcePlayhead NOTIFY sourcePlayheadChanged)
    Q_PROPERTY(double sourceFps READ sourceFps NOTIFY selectionChanged)
    Q_PROPERTY(bool hasSourceMarks READ hasSourceMarks NOTIFY marksChanged)
    Q_PROPERTY(int programIn READ programIn NOTIFY marksChanged)
    Q_PROPERTY(int programOut READ programOut NOTIFY marksChanged)
    Q_PROPERTY(int markIn READ markIn NOTIFY marksChanged)
    Q_PROPERTY(int markOut READ markOut NOTIFY marksChanged)
    Q_PROPERTY(int shuttleRate READ shuttleRate NOTIFY playingChanged)
    Q_PROPERTY(QString activeMonitor READ activeMonitor NOTIFY activeMonitorChanged)
    Q_PROPERTY(QStringList selectedClips READ selectedClips NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedClipId READ selectedClipId NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedMediaKind READ selectedMediaKind NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedAssetId READ selectedAssetId NOTIFY selectionChanged)
    Q_PROPERTY(QString selectedClipJson READ selectedClipJson NOTIFY selectionChanged)
    Q_PROPERTY(QString lastSelectionSource READ lastSelectionSource NOTIFY selectionChanged)
    Q_PROPERTY(QString activeContextAssetId READ activeContextAssetId NOTIFY selectionChanged)
    Q_PROPERTY(bool framesReady READ framesReady NOTIFY framesChanged)
    Q_PROPERTY(QImage programFrame READ programFrame NOTIFY framesChanged)
    Q_PROPERTY(QImage sourceFrame READ sourceFrame NOTIFY framesChanged)
    Q_PROPERTY(QString programFrameUrl READ programFrameUrl NOTIFY framesChanged)
    Q_PROPERTY(QString sourceFrameUrl READ sourceFrameUrl NOTIFY framesChanged)
    Q_PROPERTY(QString actionsJson READ actionsJson CONSTANT)
    Q_PROPERTY(QString skinJson READ skinJson NOTIFY skinChanged)
    Q_PROPERTY(QString skinId READ skinId NOTIFY skinChanged)
    Q_PROPERTY(QVariantMap displaySkin READ displaySkin NOTIFY skinChanged)
    Q_PROPERTY(bool canvasLinked READ canvasLinked NOTIFY canvasWorkflowChanged)
    Q_PROPERTY(bool canvasBusy READ canvasBusy NOTIFY canvasWorkflowChanged)
    Q_PROPERTY(bool canSaveCanvas READ canSaveCanvas NOTIFY projectChanged)
    Q_PROPERTY(QVariantList recentProjects READ recentProjects NOTIFY recentProjectsChanged)
    Q_PROPERTY(bool agentRunActive READ agentRunActive NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunId READ agentRunId NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunStatus READ agentRunStatus NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunPhase READ agentRunPhase NOTIFY agentRunChanged)
    Q_PROPERTY(QString agentRunStep READ agentRunStep NOTIFY agentRunChanged)
    Q_PROPERTY(bool agentFollowLive READ agentFollowLive WRITE setAgentFollowLive NOTIFY agentFollowLiveChanged)
    Q_PROPERTY(qint64 agentRunRevision READ agentRunRevision NOTIFY agentRunChanged)
public:
    explicit Backend(QObject* parent = nullptr);
    ~Backend() override { cancelRecognition(); releaseInput(); if (processing_) processing_->store(true); if (proxyTask_) proxyTask_->store(-1); }
    QString voiceState() const {return voiceLabel_;}
    Q_INVOKABLE QStringList voiceDevices() const;
    Q_INVOKABLE bool beginVoice(const QString& name,int count,int delay,bool retake);
    Q_INVOKABLE bool endVoice(bool keep);
    bool processingClip() const {return bool(processing_);}
    Q_INVOKABLE int transitionFrames(int duration=0);
    Q_INVOKABLE bool processClip(const QString& action,double parameter=1,bool pitch=true);
    Q_INVOKABLE void cancelProcessing() { if (processing_) processing_->store(true); }
    Q_INVOKABLE void proxyAction(const QString& action);
    QString proxyState() const;
    QString projectPath() const;
    QString projectId() const;
    QString projectName() const;
    QString canvasName() const { return canvasName_; }
    QString formatSummary() const;
    int revision() const;
    Q_INVOKABLE QSize sequenceSize() const;
    QString sequenceJson() const;
    QString statusText() const { return status_; }
    bool playing() const { return playing_; }
    int playhead() const { return playhead_; }
    int sourcePlayhead() const { return sourcePlayhead_; }
    bool hasSourceMarks() const { return marked_; }
    int programIn() const { return programIn_; }
    int programOut() const { return programOut_; }
    Q_INVOKABLE bool markProgram(bool out);
    Q_INVOKABLE void clearProgramMarks();
    int markIn() const { return markIn_; }
    int markOut() const { return markOut_; }
    int shuttleRate() const { return shuttleRate_; }
    QString activeMonitor() const { return activeMonitor_; }
    QString selectedClipId() const { return selectedClipId_; }
    QString selectedMediaKind() const;
    QString selectedAssetId() const { return selectedAssetId_; }
    QString selectedClipJson() const;
    QString lastSelectionSource() const { return lastSelectionSource_; }
    QString activeContextAssetId() const;
    Q_INVOKABLE QString episodeContextListJson() const;
    Q_INVOKABLE QString episodeContextSectionJson(const QString& contextId, const QString& section, const QString& cursor = {}, int limit = 0) const;
    Q_INVOKABLE QString assetDetailJson(const QString& assetVersionId, bool includeAnalysis = false) const;
    Q_INVOKABLE QString saveAssetEditorNotes(const QString& assetVersionId, int expectedRevision, const QString& editorNotes);
    Q_INVOKABLE bool copyPlainText(const QString& text) const;
    Q_INVOKABLE void startShotAnalysisAsync(const QString& reqJson);
    Q_INVOKABLE QString readShotAnalysisJson(const QString& analysisRef, int revision = 0, const QString& view = QStringLiteral("summary"), const QString& cursor = {}, int limit = 50) const;
    Q_INVOKABLE QString reviseShotAnalysisJson(const QString& reqJson);
    Q_INVOKABLE QString exportShotFramesJson(const QString& reqJson);
    bool framesReady() const { return framesReady_; }
    QImage programFrame() const { return programFrame_; }
    QImage sourceFrame() const { return sourceFrame_; }
    QString programFrameUrl() const { return programUrl_; }
    QString sourceFrameUrl() const { return sourceUrl_; }

    Q_INVOKABLE bool createProject(const QString& path, const QString& id, const QString& name,
                                   int width=1920,int height=1080,int num=25,int den=1);
    Q_INVOKABLE bool createWithFormat(int width,int height,int num,int den);
    Q_INVOKABLE void createFromVideo();
    Q_INVOKABLE bool openProject(const QString& path);
    Q_INVOKABLE bool createProjectPrompt(const QString& fallbackPath = {});
    Q_INVOKABLE bool openProjectPrompt(const QString& fallbackPath = {});
    Q_INVOKABLE bool openRecentProject(const QString& path);
    Q_INVOKABLE void removeRecentProject(const QString& path);
    Q_INVOKABLE void refreshRecentProjects();
    Q_INVOKABLE void rememberRecentIfEligible(const QString& path);
    QVariantList recentProjects() const { return recentProjects_; }
    void setSettingsFileForTest(const QString& path);
    void setRememberRecentEnabled(bool enabled) { rememberRecentEnabled_ = enabled; }
    Q_INVOKABLE QString search(const QString& text) const;
    Q_INVOKABLE bool undo();
    Q_INVOKABLE bool redo();
    Q_INVOKABLE bool splitAtPlayhead();
    Q_INVOKABLE QStringList recoveryPoints() const;
    Q_INVOKABLE void saveRecoveryPoint(bool automatic=false);
    Q_INVOKABLE void recoverCopy(const QString& id, QString destination={});
    Q_INVOKABLE void relinkPrompt();
    Q_INVOKABLE QVariantMap previewRate(int num,int den) const;
    Q_INVOKABLE bool copyRate(int num,int den,int revision);
    Q_INVOKABLE void saveCopyPrompt(bool portable = false);
    void saveCopyAsync(const QString& directory, bool leaving, bool portable = false);
    Q_INVOKABLE bool saveAs(const QString& path);
    Q_INVOKABLE void togglePlay();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void step(int frames);
    Q_INVOKABLE void setPlayhead(int frame);
    Q_INVOKABLE bool setMarker(int frame,const QString& name);
    Q_INVOKABLE void setSourcePlayhead(int frame);
    Q_INVOKABLE void scrubMonitor(bool program, int frame, bool dragging = false);
    Q_INVOKABLE void activateMonitor(const QString& which);
    Q_INVOKABLE void pressJ();
    Q_INVOKABLE void pressK();
    Q_INVOKABLE void pressL();
    QStringList selectedClips() const { return selectedClips_; }
    Q_INVOKABLE void focusSelectedClip(const QString& id) {
        if (selectedClips_.contains(id)) { selectedClipId_=id; emit selectionChanged(); }
    }
    Q_INVOKABLE void chooseClip(const QString& id,bool toggle,bool extend);
    Q_INVOKABLE void selectRange(const QStringList& tracks,int begin,int end,bool additive);
    Q_INVOKABLE void selectClip(const QString& clipId);
    Q_INVOKABLE void selectAsset(const QString& assetVersionId);
    Q_INVOKABLE bool setMarkIn();
    Q_INVOKABLE bool setMarkOut();
    Q_INVOKABLE bool deleteSelected();
    Q_INVOKABLE bool rippleDeleteSelected();
    Q_INVOKABLE bool trimInToPlayhead();
    Q_INVOKABLE bool trimOutToPlayhead();
    Q_INVOKABLE bool beginTimelineGesture();
    Q_INVOKABLE void endTimelineGesture() { timelineLease_.reset(); }
    Q_INVOKABLE QVariantMap finishTimelineGesture(const QVariantMap& draft, int expected, bool preview);
    Q_INVOKABLE QVariantMap trimBounds(const QString& clipId) const;
    Q_INVOKABLE bool trimSelected(int newBegin, int newEnd, const QString& clipId = {},
                                  int expectedRevision = -1, const QString& ownerPath = {});
    Q_INVOKABLE bool slipSelected(int deltaFrames);
    Q_INVOKABLE bool slideSelected(int deltaFrames);
    bool precisionEdit(const QString& mode,int delta,bool preview=false);
    Q_INVOKABLE QVariantMap rollLimits();
    Q_INVOKABLE bool rollAt(const QString& clip,int revision,int delta,bool preview);
    Q_PROPERTY(QString trimState READ trimState NOTIFY trimChanged)
    QString trimState() const {return trimStatus_;}
    QImage trimImage(bool right) const {return trimImages_[right];}

    Q_INVOKABLE bool moveSelected(int toBegin, const QString& toTrackId);
    Q_INVOKABLE QVariantMap previewRangeEdit(const QString& action);
    Q_INVOKABLE bool applyRangeEdit();
    Q_INVOKABLE void cancelRangeEdit() {rangeOps_.clear();}
    Q_INVOKABLE bool insertFromMarks();
    Q_INVOKABLE bool insertAssetAt(const QString& assetId, int atFrame, int duration, const QString& trackId = {});
    Q_INVOKABLE bool overwriteFromMarks();
    bool importing() const { return bool(importCancel_); }
    Q_INVOKABLE void cancelImport();
    Q_INVOKABLE bool queueImport(const QVariant& urls, int atFrame=-1, const QString& trackId={});
    Q_INVOKABLE bool importPrompt();
    Q_INVOKABLE bool importDirectoryPrompt();
    Q_INVOKABLE bool importDirectory(const QString& directory);
    void prepareImportThumbs(const QStringList& ids);
    Q_INVOKABLE QVariantList projectLibrary() const;
    Q_INVOKABLE bool openLibraryProject(const QString& key);
    Q_INVOKABLE bool cleanLibraryProject(const QString& key, bool removeProject);
    Q_INVOKABLE bool importFiles(const QStringList& paths);
    Q_INVOKABLE bool importUrls(const QVariant& urls);
    Q_INVOKABLE QString binJson(const QString& scope = QStringLiteral("all"), const QString& text = {},
                                  int limit=-1, int offset=0, const QString& filters=QStringLiteral("{}")) const;
    Q_INVOKABLE bool editBin(const QStringList& ids, const QString& action, const QString& value={});
    Q_INVOKABLE QString assetThumbUrl(const QString& assetVersionId);
    Q_INVOKABLE QString assetThumbPath(const QString& assetVersionId) const;
    Q_INVOKABLE QString existingThumbUrl(const QString& id) const;
    Q_INVOKABLE QString ensureBinThumbs();
    Q_INVOKABLE void requestBinInfo(const QString& id, bool visible);
    Q_INVOKABLE void requestThumb(const QString& id, bool visible);
    Q_INVOKABLE void minimizeMainWindow();
    Q_INVOKABLE QVariantMap beginSourceDrag();
    Q_INVOKABLE bool dropSource(const QString& token,int frame,const QString& track,const QString& paired);
    Q_INVOKABLE bool dropOnTimeline(const QString& assetId, int atFrame, const QString& trackId = {});
    Q_INVOKABLE bool importAndDropUrls(const QVariant& urls, int atFrame, const QString& trackId = {});
    Q_INVOKABLE bool arrangeByShot();
    Q_INVOKABLE bool renameAsset(const QString& assetVersionId, const QString& alias);
    int labelRevision() const { return labelRevision_; }
    Q_INVOKABLE QString assetDisplayName(const QString& id) const;
    Q_INVOKABLE QString assetAlias(const QString& assetVersionId) const;
    QString outputDevice() const { return outputDevice_; }
    Q_INVOKABLE QStringList outputDevices() const;
    Q_INVOKABLE void selectOutputDevice(const QString& name);
    double busPeak() const {return busPeak_;}
    double busLufs() const {return busLufs_;}
    double leftPeak() const { return peaks_[0]; }
    double rightPeak() const { return peaks_[1]; }
    qint64 deviceSamples() const;
    qint64 lastPulse() const;
    qint64 playedSamples() const { return playedSamples_; }
    double sourceFps() const { return sourceRate_.toDouble(); }
    Q_INVOKABLE int sourceDurationFrames() const;
    Q_INVOKABLE bool replaceSelected();
    Q_INVOKABLE bool addVideoTrack();
    Q_INVOKABLE bool addAudioTrack();
    Q_INVOKABLE bool unlinkSelected();
    Q_INVOKABLE bool importCanvasPrompt();
    Q_INVOKABLE bool importCanvasFile(const QString& path);
    Q_INVOKABLE QVariantList canvasProjects() const;
    Q_INVOKABLE bool switchCanvasProject(const QString& id);
    Q_INVOKABLE bool openCanvasFile(const QString& path);
    Q_INVOKABLE QString chooseCanvasFile();
    bool openHostCanvas(const QString& path);
    void startCanvasBridge(const QString& directory);
    bool canvasLinked() const { return !canvasBridge_.isEmpty(); }
    bool canvasBusy() const { return !canvasRequest_.isEmpty() || !firstSync_.isEmpty() || canvasJob_; }
    bool canSaveCanvas() const;
    Q_INVOKABLE void syncCanvas();
    Q_INVOKABLE void answerSync(bool accept);
    Q_PROPERTY(QString syncProgress READ syncProgress NOTIFY syncProgressChanged)
    QString syncProgress() const { return syncProgress_; }
    Q_INVOKABLE QString syncDiagJson() const;
    void resetSyncDiagCounters();
    Q_INVOKABLE void saveCanvas();
    Q_INVOKABLE bool requestCanvasClose();
    Q_INVOKABLE void resolveCanvasChange(const QString& action);
    Q_INVOKABLE bool copyAgentHandoff();
    Q_INVOKABLE QString agentHandoffText() const;
    Q_INVOKABLE QString captionData() const;
    Q_INVOKABLE bool saveCaptions(const QString& json,int expectedRevision);
    bool recognizing() const {return bool(recognition_);}
    Q_INVOKABLE bool recognizeClip(const QString& language);
    Q_INVOKABLE void cancelRecognition() {if (recognition_) recognition_->store(true);}
    Q_INVOKABLE QString importCaptions(const QString& path = {});
    Q_INVOKABLE bool exportCaptions(const QString& json,const QString& format,const QString& path = {});
    Q_INVOKABLE bool exportProjectPrompt();
    Q_INVOKABLE QString renderWarnings() const;
    Q_INVOKABLE bool exportMediaPrompt(const QString& format=QStringLiteral("mp4"),bool range=false,const QVariantMap& settings={});
    bool exportMediaFile(const QString& path,bool range=false,const QVariantMap& settings={});
    QVariantList exportJobs() const;
    Q_INVOKABLE void manageExport(int id,const QString& action);
    bool exporting() const { return exportInProgress_; }
    Q_INVOKABLE bool exportProjectFile(const QString& path);
    Q_INVOKABLE bool previewClipTransform(double scale, double rotationDeg, double x, double y);
    Q_INVOKABLE bool previewClipGain(double gainDb);
    Q_INVOKABLE QString clipPreviewUrl(const QString& clipId, int width, int height, bool defer=false);
    Q_INVOKABLE bool setVisual(const QString& json,bool preview=false);
    Q_INVOKABLE QString visualDraft() const;
    Q_INVOKABLE void discardVisualPreview() { rebuildEngine(); }
    Q_INVOKABLE int visualFrame() const;
    Q_INVOKABLE QString speedCurveDraft(const QString& clipId = {}) const;
    Q_INVOKABLE bool setSpeedCurve(const QString& clipId, const QString& curveJson, bool preview = false);
    Q_INVOKABLE bool applySlowMoTemplate(const QString& clipId, const QString& templateKind, const QString& durationMode = {});
    Q_INVOKABLE bool restoreSpeedPreset(const QString& clipId, int segmentIndex);
    Q_INVOKABLE bool addSpeedKeyAtPlayhead(const QString& clipId = {});
    Q_INVOKABLE double sourceFpsForClip(const QString& clipId) const;
    Q_INVOKABLE double speedTimelineToSource(const QString& clipId, double relTimelineFrame) const;
    Q_INVOKABLE void openCurveWindow(const QString& tab = QStringLiteral("speed"));
    Q_INVOKABLE bool setClipTransform(double scale, double rotationDeg, double x, double y);
    Q_INVOKABLE bool setClipGain(double gainDb);
    Q_INVOKABLE QVariantList duckMusic(const QString& clip,const QString& speech,int reduction,int ramp,int revision,bool apply);
    Q_INVOKABLE bool setMix(bool track,const QString& id,double db,double pan,bool mute,int fadeIn,int fadeOut);
    Q_INVOKABLE bool editTrack(const QString& id,const QString& op,const QString& value);
    Q_INVOKABLE bool setTrackLocked(const QString& trackId, bool locked);
    Q_INVOKABLE bool setTrackMuted(const QString& trackId, bool muted);
    Q_INVOKABLE bool seedTestTimeline();
    bool seedDragFixture(int total);
    Q_INVOKABLE QVariant layoutValue(const QString& key, const QVariant& fallback) const;
    Q_INVOKABLE void setLayoutValue(const QString& key, const QVariant& value);
    Q_INVOKABLE QString actionsJson() const;
    Q_INVOKABLE bool uiAnimationsEnabled() const;
    Q_INVOKABLE QString actionLabel(const QString& actionId) const;
    Q_INVOKABLE bool invokeAction(const QString& actionId);
    Q_INVOKABLE QString skinJson() const;
    Q_INVOKABLE QString skinId() const;
    QVariantMap displaySkin() const { return displaySkin_; }
    Q_INVOKABLE QString skinToken(const QString& name) const;
    Q_INVOKABLE bool applySkinFile(const QString& path);
    Q_INVOKABLE bool reloadSkin();
    Q_INVOKABLE QString lastAuditionJson() const;
    Q_INVOKABLE void monitorOptions(bool program, int loop, int volume, bool muted);
    Q_INVOKABLE void clearMarks();
    Q_INVOKABLE bool auditionSpeakers(int milliseconds = 180);
    bool agentRunActive() const;
    QString agentRunId() const;
    QString agentRunStatus() const;
    QString agentRunPhase() const;
    QString agentRunStep() const;
    bool agentFollowLive() const;
    qint64 agentRunRevision() const;
    Q_INVOKABLE void setAgentFollowLive(bool on);
    Q_INVOKABLE bool stopAgentRun();
    Q_INVOKABLE QString checkProgramUpdateJson(const QString& latestJson, const QString& currentVersion = QStringLiteral("0.0.0"));
    Q_INVOKABLE QString updateStatusJson(const QString& argsJson);
    Q_INVOKABLE QString planRulePackSwitchJson(const QString& activeJson, const QString& incomingJson, bool compileOk);
    bool grabEvidence(int frame, const QString& programPpm, const QString& sourcePpm);

    Q_INVOKABLE bool startMulticam(const QString& request) { return runWorkspaceTool("multicam",request); }
    Q_INVOKABLE void cancelMulticam() { cancelWorkspaceTool("multicam"); }
    Q_INVOKABLE bool runWorkspaceTool(const QString& tool,const QString& request);
    Q_INVOKABLE void cancelWorkspaceTool(const QString& tool);
    Q_INVOKABLE QString exchangeDirectory();
    Q_INVOKABLE void requestMotion(int token,const QString& request);
signals:
    void multicamFinished(const QString& resultJson);
    void workspaceToolFinished(const QString& tool,const QString& resultJson);
    void motionFinished(int token,const QString& response);
    void stripReady(const QString& id);
    void binInfoReady(const QString& id, const QString& info);
    void thumbReady(const QString& id,const QString& url);
    void projectChanged();
    void playingChanged();
    void recoveryChanged();
    void outputDeviceChanged();
    void levelsChanged();
    void playheadChanged();
    void sourcePlayheadChanged();
    void marksChanged();
    void exportChanged();
    void proxyChanged();
    void activeMonitorChanged();
    void timelineCommand(const QString& command);
    void selectionChanged();
    void framesChanged();
    void skinChanged();
    void trimChanged();
    void recognizingChanged();
    void captionDraft(QString cues,QString notice);
    void voiceChanged();
    void processingClipChanged();
    void importingChanged();
    void importFlowStarted(QString stage);
    void importThumbProgress(int done, int total);
    void importThumbsPrepared(QVariantList items);
    void directoryImportFinished(bool success, QString error);
    void libraryCleaned(QString message);
    void importRequested();
    void canvasWorkflowChanged();
    void syncProgressChanged();
    void confirmFirstSync(QString name);
    void confirmCanvasChange(const QString& name, const QString& purpose);
    void closeSaveStarted();
    void canvasCloseApproved();
    void recentProjectsChanged();
    void agentRunChanged();
    void agentAnalysisProgress(QString stage,int done,int total);
    void shotAnalysisFinished(QString result);
    void agentFollowLiveChanged();
    void speedDraftChanged(const QString& clipId, const QString& draftJson);
    void curveWindowRequested(const QString& tab);

private:
    friend class AgentWorkspace;
    bool shotAnalysisBusy_{};
    std::shared_ptr<std::atomic_bool> importCancel_;
    bool queuePaths(const QStringList& paths, int atFrame=-1, const QString& trackId={}, bool fromDirectory=false);
    void finishImportThumb(const QString& id, const QString& url);
    void endThumbBatch();
    QHash<QString,int> preparingThumbs_;
    QVariantList preparedItems_;
    bool createMediaProject(const QString& source);
    bool pendingDirectory_ = false;
    bool libraryCleaning_ = false;
    std::shared_ptr<QLockFile> libraryLease_;
    void activateProject(std::shared_ptr<manduo::application::Session> next, std::shared_ptr<QLockFile> lease = {});
    void refresh(const QString& status);
    void rebuildEngine(bool deferProgram = false);
    void pullFrames(bool playback = false);
    QImage blankProgramFrame();
    void publishMonitorFrame(bool program, QImage frame);
    QString thumbCacheDir() const;
    QString cachedThumbUrl(const manduo::project::AssetVersionRecord& rec) const;
    QHash<QString,int> thumbUsers_;
    QStringList thumbQueue_;
    QCache<QString,QString> binInfoCache_{512};
    QStringList binInfoQueue_;
    bool binInfoRunning_{};
    void nextBinInfo();
    QSet<QString> pendingStrips_;
    const manduo::Sequence& viewSequence() const;
    int labelRevision_{};
    mutable QHash<QString,QString> displayNames_;
    void invalidateNames() { displayNames_.clear(); ++labelRevision_; }
    mutable QString viewJson_;
    mutable int64_t stripRevision_{-1};
    mutable manduo::Sequence stripSequence_;
    mutable std::unordered_map<std::string,const manduo::Clip*> stripClips_;
    QString audioDemand_;
    bool thumbRunning_{};
    void nextThumb();
    bool writeAssetThumb(const manduo::project::AssetVersionRecord& rec);
    void applyShuttleTimer();
    bool commitOps(std::vector<manduo::Command> ops, const QString& label,
                   const manduo::Sequence* finishingTimelineGesture = nullptr);
    const manduo::Clip* resolveTargetClip(const manduo::Sequence& seq, manduo::Track** trackOut = nullptr,
                                           bool atPlayhead = false) const;
    manduo::SourceTime sourceAtFrame(const manduo::SourceTime& start, int64_t frames, const manduo::Rational& rate) const;
    manduo::SourceTime sourceFromFrames(int64_t frames, const manduo::Rational& rate) const;
    bool placeFromMarks(bool overwrite,bool push=false,bool preview=false);
    bool extractTimeline(bool gap,bool preview=false);
    manduo::project::DbPtr timelineLease_;
    struct GestureCheck { int expected; bool preview; };
    const GestureCheck* gestureCheck_ = nullptr;
    std::vector<manduo::Command> rangeOps_;
    std::weak_ptr<manduo::application::Session> rangeSession_;
    std::string rangeSequence_;
    int64_t rangeRevision_=-1;
    std::string newClipId(const std::string& prefix) const;
    void readCanvasReply();
    void acceptCanvasSnapshot(const QJsonObject& snapshot);
    void switchToPendingCanvas();
    enum class SwitchPurpose { None, Close, Sync, OpenDir, CreateDir };
    struct PendingSwitch {
        SwitchPurpose purpose{SwitchPurpose::None};
        QString targetPath;
        QString sourceRoot;
        quint64 serial{0};
        bool rememberRecent{false};
        bool savingContinuation{false};
        int width=1920,height=1080,num=24,den=1;
        QStringList media;
    };
    bool beginUserDirectoryAction(SwitchPurpose purpose, const QString& directPath, bool allowPicker, int width=1920,int height=1080,int num=25,int den=1,QStringList media={});
    bool preflightDirectory(SwitchPurpose purpose, const QString& path, QString* error) const;
    bool switchBlockedByBusy(QString* reason) const;
    void askLeaveCanvasOrContinue();
    void continuePendingSwitch();
    bool commitIndependentDirectory();
    void clearCanvasBindingKeepBridge();
    void clearPendingSwitch();
    void rememberRecentProject(const QString& path);
    void loadRecentProjects();
    QString normalizeProjectDir(const QString& path) const;
    bool sameProjectDir(const QString& a, const QString& b) const;
    bool isInternalManagedPath(const QString& path) const;
    bool isCanvasSnapshotPath(const QString& path) const;
    bool isManagedCanvas() const;
    QString mapProjectError(const QString& detail) const;
    QSettings appSettings() const;
    void finishCanvasChange();
    bool canvasDirty() const;
    QHash<QString,std::shared_ptr<std::atomic_bool>> toolTokens_;
    std::shared_ptr<manduo::application::Session> session_;
    AgentRunMonitor agentMonitor_;
    std::shared_ptr<std::atomic_bool> recognition_;
    void releaseInput();
    void voiceTick();
    bool pumpVoice();
    QTimer voiceTimer_;
    QElapsedTimer voiceClock_;
    QString voiceLabel_,voiceName_;
    unsigned inputId_=0;
    int voiceCount_=0,voiceSkip_=0,voiceStart_=0,voiceRevision_=0,voiceLoop_=0;
    bool retake_=false;
    std::string priorVoice_;
    std::unique_ptr<QTemporaryFile> take_;
    QTimer agentPoll_;
    QString canvasBridge_;
    QString canvasRequest_;
    QString liveCanvasId_;
    QString liveCanvasName_;
    QJsonObject pendingCanvas_;
    QTimer canvasPoll_;
    QElapsedTimer syncIdle_;
    CanvasActivity syncActivity_;
    QString syncProgress_, approvedCanvas_;
    QJsonObject firstSync_;
    void showSyncProgress(const QString& text);
    void endCanvasRequest(bool aborted = true);
    void checkFirstSync(const QJsonObject& canvas, bool preview);
    bool syncPreview_{false};
    int savedCanvasRevision_{-1};
    int canvasMediaEdits_{0};
    int savedCanvasMediaEdits_{0};
    bool canvasJob_{false}, recoveryBusy_{false};
    qint64 lastRecoveryRevision_=-1, lastRecoveryEdits_=-1;
    QString appliedContentFingerprint_;
    QString appliedGraphFingerprint_;
    int syncImportCalls_{0};
    int syncSourceHashes_{0};
    int syncCacheHashes_{0};
    int syncMediaCopyFiles_{0};
    qint64 syncMediaCopyBytes_{0};
    int syncRebuildCalls_{0};
    int syncHotHits_{0};
    int syncColdHits_{0};
    int syncFullSyncs_{0};
    quint64 syncJobSerial_{0};
    quint64 syncJobExpected_{0};
    PendingSwitch pendingSwitch_;
    quint64 switchSerial_{0};
    QVariantList recentProjects_;
    QString settingsFileOverride_;
    bool rememberRecentEnabled_{true};
    QString status_{"未打开"};
    bool playing_{false};
    int playhead_{0};
    int sourcePlayhead_{0};
    QString indexedSource_;
    quint64 indexRequest_ = 0;
    std::vector<int64_t> pts_;
    manduo::Rational sourceTimeBase_{1,24};
    bool variable_ = false, largeCfr_ = false;
    int displayIndex(int frame) const;
    int frameSlot(int index) const;
    manduo::SourceTime sourceBoundary(int frame, bool exclusive) const;
    bool marked_ = false;
    int programIn_{}, programOut_{};
    int markIn_{0};
    int markOut_{0};
    int shuttleRate_{0};
    QString activeMonitor_{"program"};
    bool selectionEdit(const QString& action,int begin=0,const QString& track={});
    QStringList selectedClips_;
    std::vector<manduo::Clip> clipboard_;
    QString selectedClipId_;
    struct SourceDrag {
        std::weak_ptr<manduo::application::Session> owner;
        QString token, asset, sequence;
        int64_t revision{};
        int length{};
        bool audio{}, linked{};
        manduo::SourceTime start,end;
    } sourceDrag_;
    QString selectedAssetId_;
    QString lastSelectionSource_;
    bool framesReady_{false};
    bool programBlank_{false};
    QImage trimImages_[2];
    QString trimStatus_;
    int trimRequest_=0;
    QImage programFrame_;
    QImage sourceFrame_;
    QString programUrl_;
    QString sourceUrl_;
    quint64 monitorFrameRevision_{0};
    QTimer playTimer_, auditionTimer_;
    QElapsedTimer clock_;
    QString outputDevice_;
    double busPeak_=0,busLufs_=-200;
    double peaks_[2]{};
    qint64 playedSamples_ = 0;
    struct MonitorOptions {
        int loop = 0;
        int volume = 75;
        bool muted = false;
        double level() const { return muted ? 0. : volume / 100.; }
    } monitor_[2];
    int clockStart_ = 0, clockBegin_ = 0, clockEnd_ = 0;
    std::shared_ptr<std::atomic_bool> processing_;
    void clearProxySelection();
    std::shared_ptr<std::atomic<int>> proxyTask_;
    QString proxyFile_,proxyKey_,proxyCache_;
#ifdef MANDUO_HAS_MEDIA
    std::unordered_map<manduo::Id,manduo::media::ProgramProxy> programProxies_;
#endif
    int sourceLength_ = 0, programLength_ = 0;
    manduo::Rational sourceRate_{24,1};
    double clockFps_ = 24.;
    void tickPlayback();
    void updateSourceLength();
#ifdef MANDUO_HAS_MEDIA
    std::unique_ptr<manduo::media::Engine> listener_;
#endif
    QString renderTargetIssue(const QString& path, const QJsonObject& expected = {});
    struct RenderJob {
        int id;
        QString path;
        QByteArray snapshot;
        qint64 revision;
        QString status;
        QJsonObject target;
        bool canceled{};
        int percent{};
        QString error;
    };
    QList<RenderJob> renders_;
    int nextRender_{},runningRender_{};
    QProcess* exportWorker_{};
    void startRender();
    void endRender(bool success);
    bool exportInProgress_{false};
#ifdef MANDUO_HAS_MEDIA
    struct ScrubGraph;
    void renderPendingScrub();
    void buildPendingProgram();
    void ensureProgramGraph();
    bool programBuildPending_{false};
    bool programBuildRunning_{false};
    std::shared_ptr<ScrubGraph> scrubGraph_;
    quint64 scrubContext_{0};
    quint64 programScrubSerial_{0};
    quint64 programScrubEpoch_{0};
    int programScrubDirection_{0};
    bool programDragging_{false};
    quint64 sourceScrubSerial_{0};
    bool scrubInFlight_{false};
    bool pendingProgramScrub_{false};
    bool pendingSourceScrub_{false};
    bool programGraphReady_{false};
    std::unique_ptr<manduo::media::Engine> media_;
    std::filesystem::path sourceMedia_;
#endif
    QString actionsJson_;
    QString skinJson_;
    QString skinId_;
    QJsonObject skinTokens_;
    QVariantMap displaySkin_;
    void updateDisplaySkin();
    QString lastAuditionJson_{"{}"};
    QString canvasName_{"未选画布"};
    void loadActionCatalog();
    void loadSkinFromStores();
    bool applySkinDocument(const QString& jsonText, bool writeCache);
    QString bundledSkinPath() const;
    QString skinCachePath() const;
    void refreshHostSkin(const QString& path);
    mutable std::unordered_map<std::string, double> sourceFpsCache_;
};

