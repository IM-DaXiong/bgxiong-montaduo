#include "SpeechAnalysis.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace montaduo::application {
namespace {

double parseSrtTimestamp(const std::string& ts) {
    int h = 0, m = 0, s = 0, ms = 0;
    char sep = ',';
    if (std::sscanf(ts.c_str(), "%d:%d:%d%c%d", &h, &m, &s, &sep, &ms) >= 4) {
        return h * 3600.0 + m * 60.0 + s + ms / 1000.0;
    }
    return 0.0;
}

std::string trimStr(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    return s.substr(i);
}

nlohmann::json parseSrtFile(const std::filesystem::path& srtPath, double baseOffsetSec) {
    nlohmann::json segments = nlohmann::json::array();
    std::ifstream in(srtPath, std::ios::binary);
    if (!in) return segments;
    std::string line;
    int idx = 0;
    while (std::getline(in, line)) {
        line = trimStr(line);
        if (line.empty()) continue;
        bool allDigits = !line.empty() && std::all_of(line.begin(), line.end(), [](unsigned char c) { return std::isdigit(c); });
        if (allDigits && !std::getline(in, line)) break;
        line = trimStr(line);
        const auto arrow = line.find("-->");
        if (arrow == std::string::npos) continue;
        const double beginSec = baseOffsetSec + parseSrtTimestamp(trimStr(line.substr(0, arrow)));
        const double endSec = baseOffsetSec + parseSrtTimestamp(trimStr(line.substr(arrow + 3)));
        std::string text;
        while (std::getline(in, line)) {
            auto t = trimStr(line);
            if (t.empty()) break;
            if (!text.empty()) text += "\n";
            text += t;
        }
        if (!text.empty() && endSec > beginSec) {
            segments.push_back({
                {"index", idx++},
                {"beginSec", beginSec},
                {"endSec", endSec},
                {"originalText", text},
                {"text", text},
                {"words", nlohmann::json::array()},
                {"speaker", nullptr},
                {"confidence", nullptr},
                {"manualOverride", false}
            });
        }
    }
    return segments;
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring quoteWinArg(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos && !arg.empty()) return arg;
    std::wstring out = L"\"";
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t bs = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++bs; ++i; }
        if (i == arg.size()) {
            out.append(bs * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(bs, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

int runProcessSync(const std::vector<std::string>& argv,
                   const std::filesystem::path& workDir,
                   int timeoutMs,
                   const std::atomic_bool* cancel) {
    std::wstring cmd;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmd.push_back(L' ');
        cmd += quoteWinArg(utf8ToWide(argv[i]));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring wd = workDir.empty() ? L"" : workDir.wstring();
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, wd.empty() ? nullptr : wd.c_str(), &si, &pi)) {
        return -1;
    }
    auto start = std::chrono::steady_clock::now();
    DWORD exitCode = 1;
    while (true) {
        DWORD w = WaitForSingleObject(pi.hProcess, 100);
        if (w == WAIT_OBJECT_0) {
            GetExitCodeProcess(pi.hProcess, &exitCode);
            break;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        if ((cancel && cancel->load()) || elapsed > timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            exitCode = 999;
            break;
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exitCode);
}

struct RpcResult {
    bool ok{false};
    bool waitStopped{false};
    bool serviceTerminated{false};
    std::string code;
    std::string message;
};

RpcResult runAny2TextRpc(const std::string& command,
                         const std::vector<std::string>& args,
                         const std::filesystem::path& stageDir,
                         const std::filesystem::path& inDir,
                         const std::filesystem::path& outDir,
                         const std::string& language,
                         const std::atomic_bool* cancel) {
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childStdinR = nullptr, childStdinW = nullptr;
    HANDLE childStdoutR = nullptr, childStdoutW = nullptr;
    if (!CreatePipe(&childStdinR, &childStdinW, &sa, 0) ||
        !CreatePipe(&childStdoutR, &childStdoutW, &sa, 0)) {
        return {false, false, false, "pipe_error", "cannot create stdio pipes"};
    }
    SetHandleInformation(childStdinW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(childStdoutR, HANDLE_FLAG_INHERIT, 0);

    SetEnvironmentVariableW(L"ANY2TEXT_INPUT_ROOT", inDir.wstring().c_str());
    SetEnvironmentVariableW(L"ANY2TEXT_OUTPUT_ROOT", outDir.wstring().c_str());

    std::wstring cmd = quoteWinArg(utf8ToWide(command));
    for (const auto& a : args) {
        cmd.push_back(L' ');
        cmd += quoteWinArg(utf8ToWide(a));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = childStdinR;
    si.hStdOutput = childStdoutW;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                        nullptr, stageDir.wstring().c_str(), &si, &pi);
    CloseHandle(childStdinR);
    CloseHandle(childStdoutW);
    if (!started) {
        CloseHandle(childStdinW);
        CloseHandle(childStdoutR);
        return {false, false, false, "asr_service_unavailable", "failed to start ASR service process"};
    }

    auto shutdown = [&](bool forceKill) -> bool {
        if (childStdinW) { CloseHandle(childStdinW); childStdinW = nullptr; }
        DWORD w = WaitForSingleObject(pi.hProcess, 1000);
        bool terminated = (w == WAIT_OBJECT_0);
        if (!terminated && forceKill) {
            TerminateProcess(pi.hProcess, 1);
            terminated = (WaitForSingleObject(pi.hProcess, 2000) == WAIT_OBJECT_0);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(childStdoutR);
        return terminated;
    };

    std::string readBuf;
    int reqId = 0;
    auto rpc = [&](const std::string& method, const nlohmann::json& params) -> nlohmann::json {
        if (cancel && cancel->load()) return {};
        const int id = ++reqId;
        std::string line = nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump() + "\n";
        DWORD written = 0;
        if (!WriteFile(childStdinW, line.data(), static_cast<DWORD>(line.size()), &written, nullptr)) return {};
        auto t0 = std::chrono::steady_clock::now();
        while (!(cancel && cancel->load())) {
            const auto nl = readBuf.find('\n');
            if (nl != std::string::npos) {
                std::string one = readBuf.substr(0, nl);
                readBuf.erase(0, nl + 1);
                auto j = nlohmann::json::parse(one, nullptr, false);
                if (!j.is_discarded() && j.value("id", -1) == id) return j.value("result", nlohmann::json::object());
                continue;
            }
            DWORD avail = 0;
            if (!PeekNamedPipe(childStdoutR, nullptr, 0, nullptr, &avail, nullptr)) break;
            if (avail > 0) {
                char tmp[4096];
                DWORD got = 0;
                if (!ReadFile(childStdoutR, tmp, std::min<DWORD>(avail, sizeof(tmp)), &got, nullptr) || got == 0) break;
                readBuf.append(tmp, got);
            } else {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0).count();
                if (elapsed > 45000) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        return {};
    };

    auto init = rpc("initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", nlohmann::json::object()},
                                   {"clientInfo", {{"name", "MontaDuo"}, {"version", "1"}}}});
    if (!init.contains("capabilities")) {
        bool term = shutdown(true);
        return {false, false, term, "asr_protocol_error", "ASR service did not return capabilities"};
    }
    std::string notif = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n";
    DWORD nw = 0;
    WriteFile(childStdinW, notif.data(), static_cast<DWORD>(notif.size()), &nw, nullptr);

    auto callTool = [&](const std::string& tool, const nlohmann::json& a) -> nlohmann::json {
        auto rep = rpc("tools/call", {{"name", "any2text_" + tool}, {"arguments", a}});
        if (rep.value("isError", true) || !rep.contains("content") || !rep["content"].is_array() || rep["content"].empty())
            return {};
        return nlohmann::json::parse(rep["content"][0].value("text", ""), nullptr, false);
    };

    auto startRes = callTool("start", {{"inputDir", "."}, {"outputDir", "."}, {"language", language}});
    const std::string batchId = startRes.value("batchId", "");
    if (batchId.empty() || startRes.value("total", 0) != 1) {
        bool term = shutdown(true);
        return {false, false, term, "asr_start_failed", "ASR service did not accept audio batch"};
    }

    auto res = startRes;
    auto pollStart = std::chrono::steady_clock::now();
    while (res.value("running", false)) {
        if (cancel && cancel->load()) {
            bool term = shutdown(true);
            return {false, true, term, "cancelled", "stopped waiting for Any2Text result"};
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - pollStart).count();
        if (elapsed > 300) {
            bool term = shutdown(true);
            return {false, true, term, "timeout", "ASR polling timed out"};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        res = callTool("status", {{"batchId", batchId}});
        if (res.value("batchId", "") != batchId) {
            bool term = shutdown(true);
            return {false, false, term, "asr_disconnected", "ASR status polling lost connection"};
        }
    }
    bool term = shutdown(true);
    const auto srt = outDir / "clip.wav.srt";
    if (!std::filesystem::is_regular_file(srt)) {
        return {false, false, term, "asr_no_output", "ASR service did not produce clip.wav.srt"};
    }
    return {true, false, term, "ok", "ok"};
}
#endif

}  // namespace

nlohmann::json runSpeechAnalysis(project::ProjectStore& store,
                                 const SpeechAnalysisOptions& opts,
                                 const std::atomic_bool* externalCancel) {
    const auto asset = store.getAsset(opts.assetVersionId);
    if (!asset || !asset->originalPath || asset->originalPath->empty()) {
        return {{"ok", false}, {"code", "asset_not_found"}, {"message", "asset has no local media path"}};
    }
    const auto mediaPath = std::filesystem::path(pathFromUtf8(*asset->originalPath));
    if (!std::filesystem::exists(mediaPath)) {
        return {{"ok", false}, {"code", "media_offline"}, {"message", "media file does not exist"}};
    }
    std::string resolvedCommand = opts.asrCommand;
    if (resolvedCommand.empty()) {
        if (const char* envCmd = std::getenv("MONTADUO_ANY2TEXT"); envCmd && *envCmd) {
            resolvedCommand = envCmd;
        }
    }
    if (resolvedCommand.empty()) {
        return {{"ok", false}, {"code", "asr_service_unavailable"},
                {"message", "no ASR service command configured (user-initiated Any2Text endpoint required)"}};
    }
    std::vector<std::string> resolvedArgs = opts.asrArgs;
    {
        std::string fname = std::filesystem::path(pathFromUtf8(resolvedCommand)).filename().string();
        std::transform(fname.begin(), fname.end(), fname.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (fname == "bgxiong-any2text.exe" || fname == "bgxiong-any2text" || fname == "any2text.exe") {
            const bool hasMcp = std::find(resolvedArgs.begin(), resolvedArgs.end(), "--mcp") != resolvedArgs.end();
            if (!hasMcp) resolvedArgs.insert(resolvedArgs.begin(), "--mcp");
        }
    }

    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto stageDir = store.root() / "cache" / ("speech-stage-" + stamp);
    const auto inDir = stageDir / "input";
    const auto outDir = stageDir / "output";
    std::error_code ec;
    std::filesystem::create_directories(inDir, ec);
    std::filesystem::create_directories(outDir, ec);
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() {
            std::error_code e;
            std::filesystem::remove_all(dir, e);
        }
    } cleanup{stageDir};

    const auto wavPath = inDir / "clip.wav";
    const double s0 = std::max(0.0, opts.startSec);
    std::vector<std::string> ffArgs = {
        opts.ffmpegExecutable.empty() ? "ffmpeg" : opts.ffmpegExecutable,
        "-nostdin", "-v", "error", "-y",
        "-ss", std::to_string(s0),
        "-i", pathToUtf8(mediaPath)
    };
    if (opts.durationSec > 0.0) {
        ffArgs.push_back("-t");
        ffArgs.push_back(std::to_string(opts.durationSec));
    }
    ffArgs.push_back("-map");
    ffArgs.push_back("0:a:" + std::to_string(std::max(0, opts.audioStreamIndex)));
    ffArgs.insert(ffArgs.end(), {"-vn", "-ac", "1", "-ar", "16000", "-c:a", "pcm_s16le", pathToUtf8(wavPath)});

#ifdef _WIN32
    const int ffRc = runProcessSync(ffArgs, stageDir, 120000, externalCancel);
    if (ffRc != 0 || !std::filesystem::exists(wavPath) || std::filesystem::file_size(wavPath, ec) <= 80) {
        return {{"ok", false}, {"code", "audio_extract_failed"},
                {"audioStreamIndex", opts.audioStreamIndex},
                {"message", "failed to extract selected audio stream 0:a:" + std::to_string(opts.audioStreamIndex)}};
    }

    const auto rpcRes = runAny2TextRpc(resolvedCommand, resolvedArgs, stageDir, inDir, outDir, opts.language, externalCancel);
    if (!rpcRes.ok) {
        return {{"ok", false},
                {"code", rpcRes.code},
                {"message", rpcRes.message},
                {"waitStopped", rpcRes.waitStopped},
                {"serviceTerminated", rpcRes.serviceTerminated},
                {"tempCleaned", true}};
    }

    if (opts.cancelBeforeWrite || (externalCancel && externalCancel->load())) {
        return {{"ok", false},
                {"code", "late_write_refused"},
                {"message", "analysis cancelled before write; late result discarded"},
                {"waitStopped", true},
                {"serviceTerminated", rpcRes.serviceTerminated},
                {"tempCleaned", true}};
    }

    const auto segments = parseSrtFile(outDir / "clip.wav.srt", s0);
    if (segments.empty()) {
        return {{"ok", false},
                {"code", "empty_transcript"},
                {"message", "ASR produced no valid speech segments; refusing to write empty captions"},
                {"tempCleaned", true}};
    }

    std::string fullText;
    for (const auto& seg : segments) {
        if (!fullText.empty()) fullText += " ";
        fullText += seg.value("text", "");
    }

    nlohmann::json capabilityGaps = nlohmann::json::array();
    capabilityGaps.push_back("word_alignment");
    capabilityGaps.push_back("speaker_diarization");

    const std::string keyInput = opts.assetVersionId + "|" + std::to_string(opts.audioStreamIndex) + "|" +
                                 std::to_string(static_cast<int64_t>(s0 * 1000)) + "|" +
                                 std::to_string(static_cast<int64_t>(opts.durationSec * 1000)) + "|" + opts.language;
    const std::string analysisId = "speech-" + project::sha256Bytes(keyInput).substr(0, 16);

    nlohmann::json payload = {
        {"analysisId", analysisId},
        {"assetVersionId", opts.assetVersionId},
        {"audioStreamIndex", opts.audioStreamIndex},
        {"language", opts.language},
        {"startSec", s0},
        {"durationSec", opts.durationSec},
        {"transcript", fullText},
        {"segments", segments},
        {"unknowns", nlohmann::json::array()},
        {"capabilityGaps", capabilityGaps}
    };

    if (opts.saveToAnalysis) {
        project::AnalysisRecord rec;
        rec.analysisId = analysisId;
        rec.assetVersionId = opts.assetVersionId;
        rec.kind = "speech_transcript";
        rec.algorithmVersion = "any2text-srt-v1";
        rec.confidence = 0.8;
        rec.timeBase = {1, 1000};
        rec.startPts = static_cast<int64_t>(s0 * 1000.0);
        const double endSec = segments.back().value("endSec", s0 + opts.durationSec);
        rec.endPts = static_cast<int64_t>(endSec * 1000.0);
        rec.payload = payload.dump();
        store.upsertAnalysis(rec);
    }

    payload["ok"] = true;
    payload["savedToAnalysis"] = opts.saveToAnalysis;
    payload["serviceTerminated"] = rpcRes.serviceTerminated;
    payload["tempCleaned"] = true;
    return payload;
#else
    return {{"ok", false}, {"code", "unsupported_platform"}, {"message", "SpeechAnalysis currently implemented for Windows"}};
#endif
}

nlohmann::json reviseSpeechSegment(project::ProjectStore& store,
                                   const std::string& analysisId,
                                   int segmentIndex,
                                   const std::string& revisedText,
                                   const std::string& speaker,
                                   const std::string& note) {
    auto rec = store.getAnalysis(analysisId);
    if (!rec || rec->kind != "speech_transcript") {
        return {{"ok", false}, {"code", "analysis_not_found"}, {"message", "speech_transcript analysis not found"}};
    }
    auto payload = nlohmann::json::parse(rec->payload, nullptr, false);
    if (payload.is_discarded() || !payload.contains("segments") || !payload["segments"].is_array()) {
        return {{"ok", false}, {"code", "invalid_payload"}, {"message", "corrupt speech payload"}};
    }
    auto& segs = payload["segments"];
    if (segmentIndex < 0 || segmentIndex >= static_cast<int>(segs.size())) {
        return {{"ok", false}, {"code", "segment_out_of_range"}, {"message", "segmentIndex out of range"}};
    }
    auto& seg = segs[segmentIndex];
    if (!revisedText.empty()) {
        seg["text"] = revisedText;
        seg["manualOverride"] = true;
    }
    if (!speaker.empty()) seg["speaker"] = speaker;
    if (!note.empty()) seg["note"] = note;

    std::string fullText;
    for (const auto& s : segs) {
        if (!fullText.empty()) fullText += " ";
        fullText += s.value("text", "");
    }
    payload["transcript"] = fullText;
    rec->payload = payload.dump();
    store.upsertAnalysis(*rec);
    return {{"ok", true}, {"analysisId", analysisId}, {"segment", seg}, {"transcript", fullText}};
}

}  // namespace montaduo::application
