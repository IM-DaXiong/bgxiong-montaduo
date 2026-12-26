#include "application/ToolCatalog.h"
#include <csignal>
#include <algorithm>
#include "application/Session.h"
#include "common/PathUtf8.h"
#include <atomic>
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

static int emitResult(const Json& result,int error=3) {
    std::cout << result.dump() << "\n";
    return result.value("ok",true)?0:error;
}
static std::atomic<manduo::application::ToolCatalog*> activeCatalog{};
static void interrupt(int) { if(auto* live=activeCatalog.load()) live->cancel(); }
struct ClearHandler {
    ~ClearHandler() { activeCatalog.store(nullptr); std::signal(SIGINT,SIG_DFL); }
};

int main(int argc, char** argv) {
#ifdef _WIN32
    const int utf8Argc = makeUtf8Argv(argv, &argv);
    if (utf8Argc > 0) argc = utf8Argc;
#endif

    try {
        if (argc < 2) {
            std::cerr << "manduo-cli tools | call <manduo_tool> <project|-> <json-file|-> | batch <project|-> <steps.json|->\n";
            return 1;
        }
        const std::string cmd = argv[1];
        auto require = [&](int n, const std::string& usage) {
            if (argc < n) throw std::runtime_error(usage);
        };
        manduo::application::ToolCatalog catalog;
        ClearHandler cleanup;
        activeCatalog=&catalog;
        std::signal(SIGINT,interrupt);
        if(cmd=="tools" || cmd=="--help" || cmd=="help") {
            auto listing=catalog.list();
            listing["usage"]="call <manduo_tool> <project|-> <json-file|->; batch <project|-> <steps.json|->; tools";
            listing["batchExample"]=Json::array({{{"name","manduo_project_status"},{"arguments",Json::object()}}});
            listing["shortcuts"] = {"plan-decisions", "review-assets", "export-job", "verify-delivery",
                                    "quality-check", "edit-history", "revert-edit", "speech", "multicam", "timeline-exchange"};
            listing["maintenanceOnly"]={"seed-index"};
            return emitResult(listing);
        }
        bool opened=false;
        auto invoke=[&](const std::string& name,Json args,int code=3) {
            if (!opened) {
                auto r=catalog.call("manduo_open_project",{{"path",argv[2]}});
                if(!r.value("ok",false)) return emitResult(r,code);
                opened=true;
            }
            return emitResult(catalog.call(name,args),code);
        };
        if(cmd=="call" || cmd=="batch") {
            const bool batch=cmd=="batch";
            require(batch?4:5,"call <manduo_tool> <project|-> <json-file|-> or batch <project|-> <steps.json|->");
            const std::string project=argv[batch?2:3];
            const auto input=Json::parse(slurp(argv[batch?3:4]));
            if(project!="-") {
                auto r=catalog.call("manduo_open_project",{{"path",project}});
                if(!r.value("ok",false)) return emitResult(r);
            }
            if(!batch) return emitResult(catalog.call(argv[2],input));
            if(!input.is_array() || input.empty()) return fail("invalid_steps","Expected a nonempty array of tool calls");
            Json results=Json::array();
            for(const auto& step:input) {
                auto args=step.value("arguments",Json::object());
                if(step.value("usePreviousRef",false)) {
                    if(results.empty()) return fail("missing_reference","No previous result");
                    const auto& prev=results.back();
                    const auto key=step.at("name")=="manduo_receipt_detail" ? "receiptRef" :
                        prev.contains("previewRef")?"previewRef":"planRef";
                    if(!prev.contains(key) || args.contains(key)) return fail("invalid_reference","Missing or conflicting previous reference");
                    args[key]=prev.at(key);
                }
                const auto out=catalog.call(step.at("name").get<std::string>(),args);
                results.push_back(out);
                if(!out.value("ok",true)) return emitResult({{"ok",false},{"failedIndex",results.size()-1},{"results",results}});
            }
            return emitResult({{"ok",true},{"results",results}});
        }
        if(cmd=="plan-decisions" || cmd=="review-assets" || cmd=="export-job" || cmd=="verify-delivery" ||
           cmd=="quality-check" || cmd=="timeline-exchange" || cmd=="multicam" || cmd=="edit-history" ||
           cmd=="revert-edit" || cmd=="speech") {
            require(4,cmd+" <dir> <request.json|->");
            std::string name=cmd=="review-assets"?"read_source_frames":cmd;
            std::replace(name.begin(),name.end(),'-','_');
            return invoke("manduo_"+name,Json::parse(slurp(argv[3])));
        }
        if (cmd == "export-snapshot") {
            require(4, "export-snapshot <snapshot.json|-> <output.mp4>");
            return emitResult(catalog.call("manduo_export_snapshot",{{"snapshot",Json::parse(slurp(argv[2]))},{"outputPath",argv[3]}}),2);
        }
        if (cmd == "create") {
            require(4, "create <dir> <projectId> [name] [rateNum] [rateDen] [width height]");
            const auto name = argc > 4 ? argv[4] : "Untitled";
            manduo::Rational rate{25, 1};
            if (argc > 6) rate = manduo::Rational::reduced(std::stoll(argv[5]), std::stoll(argv[6]));
            if (argc==8) return fail("invalid_size","Provide width and height together");
            const int w=argc>8?std::stoi(argv[7]):1920,h=argc>8?std::stoi(argv[8]):1080;
            if (w<16 || h<16 || (w%2) || (h%2) || w>8192 || h>8192) return fail("invalid_size","Use even dimensions from 16 to 8192");
            return emitResult(catalog.call("manduo_create_project",{{"path",argv[2]},{"projectId",argv[3]},
                {"name",name},{"fpsNum",rate.num},{"fpsDen",rate.den},{"width",w},{"height",h}}),2);
        }
        require(3,cmd+" <dir> ...");
        if (cmd=="motion") {
            require(4,"motion <dir> <request.json|->");
            return invoke("manduo_motion_project",Json::parse(slurp(argv[3])),2);
        }
        if (cmd=="open" || cmd=="status") return invoke("manduo_project_status",Json::object());
        if (cmd=="dump-sequence") {
            Json args=Json::object();
            for(int i=3;i<argc;++i) {
                if(std::string(argv[i])=="--summary") args["summaryOnly"]=true;
                else args["sequenceId"]=argv[i];
            }
            return invoke("manduo_dump_sequence",args);
        }
        if (cmd=="attach-sfx") {
            require(4,"attach-sfx <dir> <request.json|->");
            return invoke("manduo_attach_sfx",Json::parse(slurp(argv[3])),1);
        }
        if (cmd=="preview" || cmd=="commit") {
            require(4,cmd+" <dir> <batch.json|->");
            return invoke("manduo_"+cmd+"_edit",{{"batch",Json::parse(slurp(argv[3]))}});
        }
        if (cmd=="undo" || cmd=="redo") {
            require(5,cmd+" <dir> <token> <requestId>");
            return invoke("manduo_"+cmd,{{"undoToken",argv[3]},{"requestId",argv[4]}});
        }
        if (cmd == "import-asset") {
            require(6, "import-asset <dir> <assetVersionId> <alias> <mediaPath> [jsonMeta]");
            Json args=Json::object();
            if(argc>6) {
                const std::string meta=argv[6];
                args=Json::parse(meta.starts_with("{")?meta:slurp(meta));
                if(!args.is_object()) return fail("invalid_metadata","Expected object metadata");
            }
            args["assetVersionId"]=argv[3]; args["alias"]=argv[4]; args["mediaPath"]=argv[5];
            return invoke("manduo_import_asset",args,2);
        }
        if (cmd == "search") {
            require(4, "search <dir> <text> [scope] [limit]");
            Json query={{"text",argv[3]}};
            if(argc>4) query["scope"]=argv[4];
            if(argc>5) query["limit"]=std::stoi(argv[5]);
            return invoke("manduo_search",query);
        }
        if (cmd=="save-as") {
            require(4,"save-as <dir> <destDir>");
            return invoke("manduo_save_as",{{"path",argv[3]}},2);
        }
        if(cmd=="collect") return invoke("manduo_collect",Json::object());
        if(cmd=="package" || cmd=="relink") {
            require(4,cmd+" <dir> <path>");
            return invoke("manduo_"+cmd,{{"path",argv[3]}},2);
        }
        if (cmd == "import-canvas") {
            require(4, "import-canvas <dir> <snapshot.json>");
            return invoke("manduo_import_canvas",{{"snapshot",Json::parse(slurp(argv[3]))}});
        }
        if (cmd == "episode-context") {
            require(5, "episode-context <dir> <contextId> <section> [cursor] [limit]");
            const std::string contextId = argv[3];
            const std::string section = argv[4];
            const std::string cursor = argc > 5 ? argv[5] : "";
            const int limit = argc > 6 ? std::stoi(argv[6]) : 0;
            return invoke("manduo_get_episode_context",{{"contextId",contextId},{"section",section},{"cursor",cursor},{"limit",limit}});
        }
        if (cmd == "asset-detail") {
            require(4, "asset-detail <dir> <assetVersionId> [--analysis]");
            const std::string id = argv[3];
            bool includeAnalysis = false;
            for (int i = 4; i < argc; ++i) {
                if (std::string(argv[i]) == "--analysis") includeAnalysis = true;
            }
            return invoke("manduo_asset_detail",{{"assetVersionId",id},{"includeAnalysis",includeAnalysis}});
        }
        if (cmd == "set-asset-intent") {
            require(6, "set-asset-intent <dir> <assetVersionId> <expectedRevision> <editorNotes> [author]");
            const std::string id = argv[3];
            const int expectedRev = std::stoi(argv[4]);
            const std::string notes = argv[5];
            const std::string author = argc > 6 ? argv[6] : "user";
            return invoke("manduo_set_asset_intent",{{"assetVersionId",id},{"expectedRevision",expectedRev},{"editorNotes",notes},{"author",author}});
        }
        if (cmd == "seed-index") {
            require(4, "seed-index <dir> <count> [prefix]");
            const int count = std::stoi(argv[3]);
            const std::string prefix = argc > 4 ? argv[4] : "av-";
            auto session=SessionRegistry::instance().openExisting(manduo::pathFromUtf8(argv[2]));
            const int n = session->store().seedIndex(count, prefix);
            std::cout << Json({{"ok", true}, {"seeded", n}}).dump() << "\n";
            return 0;
        }
#ifdef MANDUO_HAS_MEDIA
        if (cmd == "detect-cuts") {
            require(4, "detect-cuts <dir> <assetVersionId> [threshold]");
            const double threshold = argc > 4 ? std::stod(argv[4]) : 0.35;
            return invoke("manduo_detect_cuts",{{"assetVersionId",argv[3]},{"threshold",threshold}});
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
            Json req={{"analysisId",argv[3]},{"mode",mode},{"sequenceId",sequenceId},{"requestId",requestId}};
            if(!ids.empty()) req["candidateIds"]=ids;
            return invoke("manduo_apply_cuts",req);
        }
        if(cmd=="shot-analysis-start" || cmd=="shot-analysis-revise" || cmd=="shot-frames-export") {
            require(4,cmd+" <dir> <request.json|inline|->");
            std::string name=cmd, raw=argv[3];
            std::replace(name.begin(),name.end(),'-','_');
            return invoke("manduo_"+name,Json::parse(raw.find_first_not_of(" \t\r\n")==raw.find('{') && raw.find('{')!=std::string::npos ? raw : slurp(raw)));
        }
        if (cmd=="shot-analysis-read") {
            require(4,"shot-analysis-read <dir> <analysisRef> [revision] [view] [cursor] [limit]");
            return invoke("manduo_shot_analysis_read",{{"analysisRef",argv[3]},{"revision",argc>4?std::stoll(argv[4]):0},
                {"view",argc>5?argv[5]:"summary"},{"cursor",argc>6?argv[6]:""},{"limit",argc>7?std::stoi(argv[7]):50}});
        }
        if(cmd=="list-analysis") return invoke("manduo_list_analysis",{{"assetVersionId",argc>3?argv[3]:""},{"kind",argc>4?argv[4]:""}});
#endif
        return fail("unknown_command", cmd, 1);


    } catch (const std::exception& ex) {
        return fail("exception", ex.what());
    }
}
