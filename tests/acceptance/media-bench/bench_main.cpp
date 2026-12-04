#include "media/Engine.h"
#include "media/CutDetector.h"
#include "project/ProjectStore.h"
#include <cmath>
#include <fstream>
#include <unordered_map>
#include <iostream>
#include <nlohmann/json.hpp>

using Json = nlohmann::json;

static void usage() {
    std::cerr << "montaduo-media-bench --project <dir> --media-map <json> --out <report.json> "
                 "[--seconds 60] [--seeks 100] [--label source_1080p] [--export <path>] "
                 "[--mlt-prefix <path>] [--hw cuda] [--pump N]\n";
}

int main(int argc, char** argv) {
    std::filesystem::path project, reportPath, exportPath, mltPrefix, mediaMapPath, cutsPath;
    std::string label = "source_1080p";
    std::string hwAccel;
    double seconds = 60;
    int seeks = 100;
    int pump = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error("missing value for " + a);
            return argv[++i];
        };
        if (a == "--project") project = next();
        else if (a == "--media-map") mediaMapPath = next();
        else if (a == "--out") reportPath = next();
        else if (a == "--seconds") seconds = std::stod(next());
        else if (a == "--seeks") seeks = std::stoi(next());
        else if (a == "--label") label = next();
        else if (a == "--export") exportPath = next();
        else if (a == "--mlt-prefix") mltPrefix = next();
        else if (a == "--cuts") cutsPath = next();
        else if (a == "--hw") hwAccel = next();
        else if (a == "--pump") pump = std::stoi(next());
        else if (a == "--help") { usage(); return 0; }
    }
    if (project.empty() || reportPath.empty()) {
        usage();
        return 2;
    }
    montaduo::media::Engine engine(mltPrefix);
    if (!hwAccel.empty()) engine.setHwAccel(hwAccel);
    if (!engine.ok()) {
        std::cerr << engine.error() << "\n";
        return 3;
    }
    auto store = montaduo::project::ProjectStore::open(project);
    auto seq = store.loadSequence(store.sequenceIds().front());
    if (!mediaMapPath.empty()) {
        std::ifstream in(mediaMapPath);
        auto mapJson = Json::parse(in);
        std::unordered_map<std::string, std::filesystem::path> map;
        for (auto it = mapJson.begin(); it != mapJson.end(); ++it) map[it.key()] = it.value().get<std::string>();
        engine.setMediaMap(std::move(map));
    }
    const int fps = static_cast<int>(seq.frameRate.num / std::max<int64_t>(seq.frameRate.den, 1));
    engine.setMinFrames(static_cast<int64_t>(std::ceil(seconds * fps)));
    if (!engine.buildGraph(seq)) {
        std::cerr << engine.error() << "\n";
        return 4;
    }
    const auto grabDir = !exportPath.empty() ? exportPath.parent_path() : reportPath.parent_path();
    const auto grab = grabDir / (label + "-frame0.ppm");
    const bool grabbed = engine.grabFrame(0, grab);
    int pumped = 0;
    std::string utilBefore = engine.sampleNvidiaUtilization();
    if (pump > 0) pumped = engine.pumpFrames(pump);
    std::string utilAfter = engine.sampleNvidiaUtilization();
    Json out;
    out["grabFrame"] = {{"ok", grabbed}, {"path", grab.string()}};
    out["graphLog"] = engine.graphLog();
    out["hwAccelRequested"] = hwAccel;
    out["usedHardwareDecode"] = engine.usedHardwareDecode();
    out["hwDecodePixFmt"] = engine.hwDecodePixFmt();
    out["hwDecodeEvidence"] = engine.hwDecodeEvidence();
    out["pump"] = {{"requested", pump}, {"pulled", pumped}, {"nvidiaUtilBefore", utilBefore}, {"nvidiaUtilAfter", utilAfter}};
    out["hardware"] = montaduo::media::detectHardware();
    out["label"] = label;
    out["note"] = "Numbers are from this machine only. 4K source scores must stay under a source_4k label and must not be presented as a proxy result.";
    const auto cold = engine.measureSeek(label, seeks, 20261203, false, 1);
    const auto hot = engine.measureSeek(label, seeks, 20261203, true, 3);
    const auto play = engine.measurePlayback(label, seconds, static_cast<int>(seq.frameRate.num / std::max<int64_t>(seq.frameRate.den, 1)));
    auto seekJson = [](const montaduo::media::SeekReport& r) {
        return Json{{"label", r.label}, {"hardware", r.hardware}, {"hot", r.hot}, {"count", r.count},
                    {"p50Ms", r.p50Ms}, {"p95Ms", r.p95Ms}, {"maxMs", r.maxMs}};
    };
    out["seekCold"] = seekJson(cold);
    out["seekHot"] = seekJson(hot);
    out["playback"] = {{"label", play.label},
                       {"hardware", play.hardware},
                       {"seconds", play.seconds},
                       {"fps", play.targetFps},
                       {"framesPulled", play.framesPulled},
                       {"lateFrames", play.lateFrames},
                       {"dropPercent", play.dropPercent},
                       {"avErrorFrames", play.avErrorFrames},
                       {"usedHardwareDecode", play.usedHardwareDecode},
                       {"hwAccelRequested", play.hwAccelRequested},
                       {"hwDecodePixFmt", play.hwDecodePixFmt},
                       {"hwDecodeEvidence", play.hwDecodeEvidence}};
    if (!exportPath.empty()) {
        const auto exp = engine.exportRange(exportPath, 0, std::min<int64_t>(24 * 4, 96), static_cast<int>(seq.frameRate.num));
        out["export"] = {{"path", exp.outputPath},
                         {"width", exp.width},
                         {"height", exp.height},
                         {"frameCount", exp.frameCount},
                         {"sampleRate", exp.sampleRate},
                         {"notes", exp.notes}};
    }
    if (!cutsPath.empty()) {
        const auto cuts = montaduo::media::detectCuts(cutsPath, 0.35);
        Json arr = Json::array();
        for (const auto& c : cuts.cuts) arr.push_back({{"frame", c.frame}, {"confidence", c.confidence}});
        out["cuts"] = {{"source", cuts.source.string()}, {"algorithm", cuts.algorithm}, {"count", cuts.cuts.size()}, {"marks", arr}};
    }
    std::filesystem::create_directories(reportPath.parent_path());
    std::ofstream(reportPath) << out.dump(2);
    std::cout << out.dump(2) << "\n";
    return 0;
}
