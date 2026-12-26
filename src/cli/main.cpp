#include "application/Session.h"
#include "application/SfxAttach.h"
#include "domain/CommandApply.h"
#include "project/JsonCodec.h"
#include "project/Sha256.h"
#include "project/SearchNormalize.h"
#include "common/PathUtf8.h"
#ifdef MANDUO_HAS_MEDIA
#include "media/CutWriteback.h"
#include "application/ShotAnalysis.h"
#include "application/MotionProjectClient.h"
#include "media/Engine.h"
#endif
#include <fstream>
#include <sstream>
#include <iostream>
#include <nlohmann/json.hpp>

using manduo::application::SessionRegistry;
using Json = nlohmann::json;

static int fail(const std::string& code, const std::string& message, int status = 2) {
    Json j = {{"ok", false}, {"code", code}, {"message", message}};
    std::cout << j.dump() << "\n";
    return status;
}

static std::string slurp(const std::string& path) {
    if (path == "-") {
        std::ostringstream os;
        os << std::cin.rdbuf();
        return os.str();
    }
    std::ifstream in(manduo::pathFromUtf8(path), std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path);
    std::ostringstream os;
    os << in.rdbuf();
    return os.str();
}

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#include <vector>
static std::vector<std::string> utf8Args;
static std::vector<char*> utf8Argv;
static int makeUtf8Argv(char** argvFallback, char*** outArgv) {
    int wargc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) { *outArgv = argvFallback; return 0; }
    utf8Args.resize(static_cast<size_t>(wargc));
    utf8Argv.resize(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        const int needed = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string& slot = utf8Args[static_cast<size_t>(i)];
        slot.assign(needed > 0 ? static_cast<size_t>(needed - 1) : 0, static_cast<char>(0));
        if (needed > 1) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, slot.data(), needed, nullptr, nullptr);
        utf8Argv[static_cast<size_t>(i)] = slot.data();
    }
    LocalFree(wargv);
    *outArgv = utf8Argv.data();
    return wargc;
}
#endif

#ifdef MANDUO_CAPTIONS
#include <QGuiApplication>
#endif
int main(int argc, char** argv) {
#ifdef _WIN32
    const int utf8Argc = makeUtf8Argv(argv, &argv);
    if (utf8Argc > 0) argc = utf8Argc;
#endif

    try {
        if (argc < 2) {
            std::cerr << "manduo-cli create|attach-sfx|open|status|motion|preview|commit|undo|redo|search|import-asset|dump-sequence|save-as|package|collect|relink|import-canvas|episode-context|asset-detail|set-asset-intent|seed-index|detect-cuts|apply-cuts|list-analysis\n";
            return 1;
        }
        const std::string cmd = argv[1];
        auto require = [&](int n, const std::string& usage) {
            if (argc < n) throw std::runtime_error(usage);
        };
#ifdef MANDUO_HAS_MEDIA
        if (cmd == "export-snapshot") {
            require(4, "export-snapshot <snapshot.json|-> <output.mp4>");
            const auto snapshot = Json::parse(slurp(argv[2]));
            auto sequence = manduo::sequenceFromJson(snapshot.at("sequence"));
            const auto options=snapshot.value("output",Json::object());
            if (!options.value("captions",true)) sequence.captions.clear();
#ifdef MANDUO_CAPTIONS
            int guiCount=1;
            char* guiArgs[]={argv[0],nullptr};
            std::unique_ptr<QGuiApplication> gui;
            if (!sequence.captions.empty()) gui=std::make_unique<QGuiApplication>(guiCount,guiArgs);
#endif
            manduo::media::MediaInputs media;
            for (const auto& [id, file] : snapshot.at("media").items())
                if (file.is_string()) media[id]={manduo::pathFromUtf8(file.get<std::string>())};
                else media[id]={manduo::pathFromUtf8(file.at("path").get<std::string>()),
                                file.at("kind").get<std::string>(),file.at("hasAudio").get<bool>()};
            for (const auto& [id,file]:snapshot.at("media").items()) {
                if (!file.is_object()) continue;
                auto sha=file.value("sha256",std::string{});
                if (!sha.empty() && manduo::project::sha256File(media.at(id).path)!=sha)
                    return fail("media_changed","The source changed after queueing. Relink the asset.");
            }
            int64_t frames = 0;
            const auto count = [&](const auto& tracks) {
                for (const auto& track : tracks)
                    for (const auto& clip : track.clips)
                        if (clip.enabled) frames = std::max(frames, clip.timeline.end);
            };
            count(sequence.videoTracks);
            count(sequence.audioTracks);
            if (frames <= 0) return fail("empty_timeline", "The timeline is empty");
            auto begin=snapshot.value("beginFrame",int64_t{0});
            auto end=snapshot.value("endFrame",int64_t{frames});
            if (begin<0 || end<=begin || end>frames) return fail("invalid_range","expected [beginFrame,endFrame) in project frames");
            const auto width=options.value("width",sequence.width),height=options.value("height",sequence.height);
            const auto fps=options.value("fps",0);
            if (width<16 || width>8192 || height<16 || height>8192 || width%2 || height%2 || (fps && (fps<1 || fps>120)))
                return fail("output_format","Use even frame sizes and valid output rate");
            const auto old=sequence.frameRate;
            const auto mapFrame=[&](int64_t n)->int64_t{return fps?manduo::mulDivRound(n,int64_t(fps)*old.den,old.num):n;};
            if (width!=sequence.width || height!=sequence.height || fps) {
                for (auto* tracks:{&sequence.videoTracks,&sequence.audioTracks}) for (auto& t:*tracks) for (auto& c:t.clips) {
                    if (!c.enabled) continue;
                    c.timeline={mapFrame(c.timeline.begin),mapFrame(c.timeline.end)};
                    if (c.timeline.empty()) return fail("short_clip","A clip is shorter than one output frame");
                    c.audio.fadeInFrames=mapFrame(c.audio.fadeInFrames);
                    c.audio.fadeOutFrames=mapFrame(c.audio.fadeOutFrames);
                    auto& image=c.transform;
                    image.fadeIn=int(mapFrame(image.fadeIn));
                    image.fadeOut=int(mapFrame(image.fadeOut));
                    auto convert=[&](auto& p){p.x*=double(width)/sequence.width;p.y*=double(height)/sequence.height;};
                    convert(image);
                    int64_t previous=-1;
                    for (auto& k:image.keys) {
                        k.frame=mapFrame(k.frame);
                        if (k.frame<=previous) return fail("short_keys","Keyframes collide at the selected output rate");
                        previous=k.frame;convert(k);
                    }
                }
                for (auto& c:sequence.captions) {
                    c.begin=mapFrame(c.begin);c.end=mapFrame(c.end);
                    if (c.end<=c.begin) return fail("short_caption","Caption is shorter than one output frame");
                }
                begin=mapFrame(begin);end=mapFrame(end);
                sequence.width=width;sequence.height=height;
                if (fps) sequence.frameRate={fps,1};
            }
            manduo::media::EncodeSettings settings;
            settings.rate=options.value("rate",48000);
            settings.channels=options.value("channels",2);
            settings.kbps=options.value("kbps",0);
            if (options.value("progress",false))
                settings.progress=[](int p){std::cerr<<"MD_PROGRESS "<<p<<std::endl;};
            manduo::media::Engine engine;
            engine.setMediaInputs(std::move(media));
            if (!engine.ok() || !engine.buildGraph(sequence)) return fail("media_graph", engine.error());
            const auto destination = std::filesystem::absolute(manduo::pathFromUtf8(argv[3]));
            const auto report = engine.exportRange(destination,begin,end,static_cast<int>(sequence.frameRate.toDouble()),settings);
            if (report.frameCount <= 0) return fail("export", report.notes);
            std::cout << Json({{"ok", true}, {"frames", report.frameCount}, {"revision", sequence.revision}}).dump() << "\n";
            return 0;
        }
#endif
        if (cmd == "create") {
            require(4, "create <dir> <projectId> [name] [rateNum] [rateDen] [width height]");
            const auto name = argc > 4 ? argv[4] : "Untitled";
            manduo::Rational rate{25, 1};
            if (argc > 6) rate = manduo::Rational::reduced(std::stoll(argv[5]), std::stoll(argv[6]));
            if (argc==8) return fail("invalid_size","Provide width and height together");
            const int w=argc>8?std::stoi(argv[7]):1920,h=argc>8?std::stoi(argv[8]):1080;
            if (w<16 || h<16 || (w%2) || (h%2) || w>8192 || h>8192) return fail("invalid_size","Use even dimensions from 16 to 8192");
            auto session = SessionRegistry::instance().create(manduo::pathFromUtf8(argv[2]), argv[3], name, rate,w,h);
            Json out = {{"ok", true},
                        {"projectId", session->projectId()},
                        {"path", manduo::pathToUtf8(session->root())},
                        {"revision", session->store().currentRevision()},
                        {"sequences", session->store().sequenceIds()}};
            std::cout << out.dump() << "\n";
            return 0;
        }
        require(3, cmd + " <dir> ...");
        auto session = SessionRegistry::instance().openExisting(manduo::pathFromUtf8(argv[2]));
        auto& store = session->store();
#ifdef MANDUO_CAPTIONS
        if (cmd == "motion") {
            if (argc != 4) return fail("motion_usage", "manduo-cli motion <project> <request.json|->");
            const auto out = manduo::MotionProjectClient::request(store, Json::parse(slurp(argv[3])));
            std::cout << out.dump() << "\n";
            return out.value("ok",false) ? 0 : 2;
        }
#endif
        if (cmd == "open" || cmd == "status") {
            Json out = {{"ok", true},
                        {"projectId", session->projectId()},
                        {"path", manduo::pathToUtf8(session->root())},
                        {"revision", store.currentRevision()},
                        {"sequences", store.sequenceIds()}};
            std::cout << out.dump() << "\n";
            return 0;
        }
        if (cmd == "dump-sequence") {
            const std::string seqId = argc > 3 ? argv[3] : "seq-1";
            Json out = {{"ok", true}, {"sequence", manduo::toJson(store.loadSequence(seqId))}};
            std::cout << out.dump() << "\n";
            return 0;
        }
        if (cmd == "attach-sfx") {
            require(4, "attach-sfx <dir> <request.json|->");
            auto out=manduo::application::attachSfx(*session,Json::parse(slurp(argv[3])));
            std::cout << out.dump() << "\n";
            return out.value("ok",false)?0:1;
        }
        if (cmd == "preview" || cmd == "commit") {
            require(4, cmd + " <dir> <batch.json|->");
            const auto batch = manduo::batchFromJson(Json::parse(slurp(argv[3])));
            if (cmd == "preview") {
                const auto result = store.preview(batch);
                Json out = {{"ok", result.ok}, {"revision", result.unchangedRevision}};
                if (result.error)
                    out["error"] = {{"index", result.error->index},
                                    {"code", result.error->code},
                                    {"message", result.error->message}};
                Json changes = Json::array();
                for (const auto& c : result.changes) changes.push_back(manduo::changeToJson(c));
                out["changes"] = changes;
                std::cout << out.dump() << "\n";
                return result.ok ? 0 : 3;
            }
            const auto result = store.commit(batch);
            Json out = {{"ok", result.ok},
                        {"revision", result.newRevision},
                        {"receiptId", result.receiptId},
                        {"undoToken", result.undoToken},
                        {"newClipIds", result.newClipIds}};
            if (result.error)
                out["error"] = {{"index", result.error->index},
                                {"code", result.error->code},
                                {"message", result.error->message}};
            if (result.conflictCode) out["conflictCode"] = *result.conflictCode;
            Json changes = Json::array();
            for (const auto& c : result.changes) changes.push_back(manduo::changeToJson(c));
            out["changes"] = changes;
            std::cout << out.dump() << "\n";
            return result.ok ? 0 : 3;
        }
        if (cmd == "undo" || cmd == "redo") {
            require(5, cmd + " <dir> <token> <requestId>");
            if (!argv[3][0]) return fail("invalid_arguments", "undoToken is required");
            const auto result = cmd == "undo" ? store.undo(argv[3], argv[4]) : store.redo(argv[3], argv[4]);
            Json out = {{"ok", result.ok}, {"revision", result.newRevision}, {"receiptId", result.receiptId}};
            if (result.error)
                out["error"] = {{"code", result.error->code}, {"message", result.error->message}};
            std::cout << out.dump() << "\n";
            return result.ok ? 0 : 3;
        }
        if (cmd == "import-asset") {
            require(6, "import-asset <dir> <assetVersionId> <alias> <mediaPath> [jsonMeta]");
            manduo::project::AssetVersionRecord rec;
            rec.assetVersionId = argv[3];
            rec.alias = argv[4];
            rec.originalPath = manduo::pathToUtf8(std::filesystem::absolute(manduo::pathFromUtf8(argv[5])));
            rec.mediaObjectId = "media-" + rec.assetVersionId;
            if (argc > 6) {
                const std::string metaSrc = argv[6];
                auto meta = Json::parse((!metaSrc.empty() && metaSrc.front() == '{') ? metaSrc : slurp(argv[6]));
                if (meta.contains("keywords")) rec.keywords = meta["keywords"].get<std::string>();
                if (meta.contains("mood")) rec.mood = meta["mood"].get<std::string>();
                if (meta.contains("characters")) rec.characters = meta["characters"].get<std::string>();
                if (meta.contains("intent")) rec.intent = meta["intent"].get<std::string>();
                if (meta.contains("prompt")) rec.prompt = meta["prompt"].get<std::string>();
                if (meta.contains("isCurrent")) rec.isCurrent = meta["isCurrent"].get<bool>();
                if (meta.contains("sourceNodeId")) rec.sourceNodeId = meta["sourceNodeId"].get<std::string>();
            }
            const auto inputPath=manduo::pathFromUtf8(*rec.originalPath);
            if (std::filesystem::exists(inputPath)) rec.byteSize = static_cast<int64_t>(std::filesystem::file_size(inputPath));
            store.upsertAsset(rec);
            Json out = {{"ok", true}, {"assetVersionId", rec.assetVersionId}};
            std::cout << out.dump() << "\n";
            return 0;
        }
        if (cmd == "search") {
            require(4, "search <dir> <text> [scope] [limit]");
            manduo::project::SearchQuery q;
            q.text = argv[3];
            if (argc > 4) q.scope = argv[4];
            if (argc > 5) q.limit = std::stoi(argv[5]);
            Json arr = Json::array();
            for (const auto& hit : store.search(q)) {
                arr.push_back({{"assetVersionId", hit.assetVersionId},
                               {"alias", hit.alias},
                               {"fields", hit.fields},
                               {"shotIndex", hit.shotIndex}});
            }
            std::cout << Json({{"ok", true}, {"hits", arr}}).dump() << "\n";
            return 0;
        }
        if (cmd == "save-as") {
            require(4, "save-as <dir> <destDir>");
            const auto beforeRoot = store.root();
            const auto beforeRev = store.currentRevision();
            store.saveAs(manduo::pathFromUtf8(argv[3]));
            Json out = {{"ok", true},
                        {"originalPath", manduo::pathToUtf8(beforeRoot)},
                        {"originalRevision", beforeRev},
                        {"destination", manduo::pathToUtf8(std::filesystem::absolute(manduo::pathFromUtf8(argv[3])))},
                        {"originalRevisionAfter", store.currentRevision()},
                        {"originalUnchanged", store.currentRevision() == beforeRev}};
            std::cout << out.dump() << "\n";
            return 0;
        }
        if (cmd == "package") {
            require(4, "package <dir> <new-directory>");
            const int count = store.package(manduo::pathFromUtf8(argv[3]));
            std::cout << Json({{"ok",true},{"uniqueFiles",count}}).dump() << "\n";
            return 0;
        }
        if (cmd == "collect") {
            const int n = store.collectMedia();
            std::cout << Json({{"ok", true}, {"collected", n}}).dump() << "\n";
            return 0;
        }
        if (cmd == "relink") {
            require(4, "relink <dir> <searchRoot>");
            const int n = store.relinkByHash(manduo::pathFromUtf8(argv[3]));
            std::cout << Json({{"ok", true}, {"relinked", n}}).dump() << "\n";
            return 0;
        }
        if (cmd == "import-canvas") {
            require(4, "import-canvas <dir> <snapshot.json>");
            std::cout << store.importCanvasReport(Json::parse(slurp(argv[3]))).dump() << "\n";
            return 0;
        }
        if (cmd == "episode-context") {
            require(5, "episode-context <dir> <contextId> <section> [cursor] [limit]");
            const std::string contextId = argv[3];
            const std::string section = argv[4];
            const std::string cursor = argc > 5 ? argv[5] : "";
            const int limit = argc > 6 ? std::stoi(argv[6]) : 0;
            const auto out = store.readEpisodeContextSection(contextId, section, cursor, limit);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "asset-detail") {
            require(4, "asset-detail <dir> <assetVersionId> [--analysis]");
            const std::string id = argv[3];
            bool includeAnalysis = false;
            for (int i = 4; i < argc; ++i) {
                if (std::string(argv[i]) == "--analysis") includeAnalysis = true;
            }
            const auto out = store.getAssetDetail(id, includeAnalysis);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "set-asset-intent") {
            require(6, "set-asset-intent <dir> <assetVersionId> <expectedRevision> <editorNotes> [author]");
            const std::string id = argv[3];
            const int expectedRev = std::stoi(argv[4]);
            const std::string notes = argv[5];
            const std::string author = argc > 6 ? argv[6] : "user";
            const auto r = store.updateAssetEditorNotes(id, expectedRev, notes, author);
            Json out = {{"ok", r.ok}, {"conflict", r.conflict}, {"changed", r.changed},
                        {"revision", r.revision}, {"editorNotes", r.editorNotes}};
            if (!r.errorCode.empty()) out["errorCode"] = r.errorCode;
            if (!r.message.empty()) out["message"] = r.message;
            std::cout << out.dump() << "\n";
            return r.ok ? 0 : 3;
        }
        if (cmd == "seed-index") {
            require(4, "seed-index <dir> <count> [prefix]");
            const int count = std::stoi(argv[3]);
            const std::string prefix = argc > 4 ? argv[4] : "av-";
            const int n = store.seedIndex(count, prefix);
            std::cout << Json({{"ok", true}, {"seeded", n}}).dump() << "\n";
            return 0;
        }
#ifdef MANDUO_HAS_MEDIA
        if (cmd == "detect-cuts") {
            require(4, "detect-cuts <dir> <assetVersionId> [threshold]");
            const double threshold = argc > 4 ? std::stod(argv[4]) : 0.35;
            const auto out = manduo::media::detectCutsForAsset(store, argv[3], threshold);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "apply-cuts") {
            require(5, "apply-cuts <dir> <analysisId> <preview|commit> [sequenceId] [requestId] [candidateIdsComma]");
            const std::string mode = argv[4];
            const std::string sequenceId = argc > 5 ? argv[5] : "seq-1";
            const std::string requestId = argc > 6 ? argv[6] : "";
            std::vector<std::string> ids;
            if (argc > 7 && argv[7][0] != '\0' && std::string(argv[7]) != "all") {
                std::stringstream ss(argv[7]);
                std::string item;
                while (std::getline(ss, item, ',')) if (!item.empty()) ids.push_back(item);
            }
            const auto out = manduo::media::applyPersistedCuts(store, argv[3], mode, sequenceId, requestId, ids);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "shot-analysis-start") {
            require(4, "shot-analysis-start <dir> <jsonPathOrInline>");
            std::string rawArg = argv[3];
            Json j = std::filesystem::exists(rawArg) ? Json::parse(std::ifstream(rawArg)) : Json::parse(rawArg);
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
            const auto out = manduo::application::startShotAnalysis(store, sreq);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "shot-analysis-read") {
            require(4, "shot-analysis-read <dir> <analysisRef> [revision] [view] [cursor] [limit]");
            manduo::application::ShotAnalysisReadRequest rreq;
            rreq.analysisRef = argv[3];
            rreq.revision = argc > 4 ? std::stoll(argv[4]) : 0;
            rreq.view = argc > 5 ? argv[5] : "summary";
            rreq.cursor = argc > 6 ? argv[6] : "";
            rreq.limit = argc > 7 ? std::stoi(argv[7]) : 50;
            const auto out = manduo::application::readShotAnalysis(store, rreq);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "shot-analysis-revise") {
            require(4, "shot-analysis-revise <dir> <jsonPathOrInline>");
            std::string rawArg = argv[3];
            Json j = std::filesystem::exists(rawArg) ? Json::parse(std::ifstream(rawArg)) : Json::parse(rawArg);
            manduo::application::ShotAnalysisReviseRequest vreq;
            vreq.analysisRef = j.value("analysisRef", "");
            vreq.baseRevision = j.value("baseRevision", int64_t{1});
            vreq.requestId = j.value("requestId", "");
            if (j.contains("actions")) vreq.actions = j["actions"];
            const auto out = manduo::application::reviseShotAnalysis(store, vreq);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "shot-frames-export") {
            require(4, "shot-frames-export <dir> <jsonPathOrInline>");
            std::string rawArg = argv[3];
            Json j = std::filesystem::exists(rawArg) ? Json::parse(std::ifstream(rawArg)) : Json::parse(rawArg);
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
            const auto out = manduo::application::exportShotAnalysisFrames(store, ereq);
            std::cout << out.dump() << "\n";
            return out.value("ok", false) ? 0 : 3;
        }
        if (cmd == "list-analysis") {
            const std::string asset = argc > 3 ? argv[3] : "";
            const std::string kind = argc > 4 ? argv[4] : "";
            Json arr = Json::array();
            for (const auto& row : store.listAnalysis(asset, kind)) arr.push_back(manduo::media::analysisToJson(row));
            std::cout << Json({{"ok", true}, {"rows", arr}}).dump() << "\n";
            return 0;
        }
#endif
        return fail("unknown_command", cmd, 1);


    } catch (const std::exception& ex) {
        return fail("exception", ex.what());
    }
}
