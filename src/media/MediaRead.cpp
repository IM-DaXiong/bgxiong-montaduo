#include "media/MediaRead.h"
#include "common/PathUtf8.h"
#include "media/AudioEnvelope.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <sstream>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/samplefmt.h>
}

namespace montaduo::media {
namespace {

bool writePpm(const std::filesystem::path& path, int w, int h, const std::vector<uint8_t>& rgb) {
    if (w <= 0 || h <= 0 || rgb.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 3) return false;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out << "P6\n" << w << " " << h << "\n255\n";
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(static_cast<size_t>(w) * h * 3));
    return out.good();
}

bool writeContactSheetPpm(const std::filesystem::path& path,
                          const std::vector<std::tuple<int, int, std::vector<uint8_t>>>& tiles) {
    if (tiles.empty()) return false;
    const int cols = std::min<int>(4, static_cast<int>(tiles.size()));
    const int rows = (static_cast<int>(tiles.size()) + cols - 1) / cols;
    int cellW = 0, cellH = 0;
    for (const auto& [w, h, _] : tiles) {
        cellW = std::max(cellW, w);
        cellH = std::max(cellH, h);
    }
    if (cellW <= 0 || cellH <= 0) return false;
    const int sheetW = cols * cellW;
    const int sheetH = rows * cellH;
    std::vector<uint8_t> canvas(static_cast<size_t>(sheetW) * sheetH * 3, 18);
    for (size_t idx = 0; idx < tiles.size(); ++idx) {
        const auto& [w, h, rgb] = tiles[idx];
        const int col = static_cast<int>(idx) % cols;
        const int row = static_cast<int>(idx) / cols;
        const int ox = col * cellW;
        const int oy = row * cellH;
        for (int y = 0; y < h; ++y) {
            const auto srcRow = static_cast<size_t>(y) * w * 3;
            const auto dstRow = (static_cast<size_t>(oy + y) * sheetW + ox) * 3;
            std::copy_n(rgb.data() + srcRow, static_cast<size_t>(w) * 3, canvas.data() + dstRow);
        }
    }
    return writePpm(path, sheetW, sheetH, canvas);
}

bool writeWavPcm16(const std::filesystem::path& path, int sampleRate, int channels,
                   const std::vector<int16_t>& interleaved) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    const uint32_t dataBytes = static_cast<uint32_t>(interleaved.size() * sizeof(int16_t));
    const uint32_t riffSize = 36 + dataBytes;
    const uint16_t audioFormat = 1;
    const uint16_t numChannels = static_cast<uint16_t>(channels);
    const uint32_t sr = static_cast<uint32_t>(sampleRate);
    const uint16_t bitsPerSample = 16;
    const uint16_t blockAlign = static_cast<uint16_t>(numChannels * bitsPerSample / 8);
    const uint32_t byteRate = sr * blockAlign;
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), 4);
    out.write("WAVEfmt ", 8);
    const uint32_t fmtSize = 16;
    out.write(reinterpret_cast<const char*>(&fmtSize), 4);
    out.write(reinterpret_cast<const char*>(&audioFormat), 2);
    out.write(reinterpret_cast<const char*>(&numChannels), 2);
    out.write(reinterpret_cast<const char*>(&sr), 4);
    out.write(reinterpret_cast<const char*>(&byteRate), 4);
    out.write(reinterpret_cast<const char*>(&blockAlign), 2);
    out.write(reinterpret_cast<const char*>(&bitsPerSample), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataBytes), 4);
    if (!interleaved.empty()) {
        out.write(reinterpret_cast<const char*>(interleaved.data()), dataBytes);
    }
    return out.good();
}

float readSampleAsFloat(const AVFrame* frame, int ch, int i) {
    const auto fmt = static_cast<AVSampleFormat>(frame->format);
    const int nbCh = frame->ch_layout.nb_channels;
    switch (fmt) {
        case AV_SAMPLE_FMT_FLTP:
            return reinterpret_cast<const float*>(frame->extended_data[ch])[i];
        case AV_SAMPLE_FMT_FLT:
            return reinterpret_cast<const float*>(frame->data[0])[i * nbCh + ch];
        case AV_SAMPLE_FMT_S16P:
            return reinterpret_cast<const int16_t*>(frame->extended_data[ch])[i] / 32768.0f;
        case AV_SAMPLE_FMT_S16:
            return reinterpret_cast<const int16_t*>(frame->data[0])[i * nbCh + ch] / 32768.0f;
        case AV_SAMPLE_FMT_S32P:
            return static_cast<float>(reinterpret_cast<const int32_t*>(frame->extended_data[ch])[i] / 2147483648.0);
        case AV_SAMPLE_FMT_S32:
            return static_cast<float>(reinterpret_cast<const int32_t*>(frame->data[0])[i * nbCh + ch] / 2147483648.0);
        case AV_SAMPLE_FMT_DBLP:
            return static_cast<float>(reinterpret_cast<const double*>(frame->extended_data[ch])[i]);
        case AV_SAMPLE_FMT_DBL:
            return static_cast<float>(reinterpret_cast<const double*>(frame->data[0])[i * nbCh + ch]);
        case AV_SAMPLE_FMT_U8P:
            return (reinterpret_cast<const uint8_t*>(frame->extended_data[ch])[i] - 128) / 128.0f;
        case AV_SAMPLE_FMT_U8:
            return (reinterpret_cast<const uint8_t*>(frame->data[0])[i * nbCh + ch] - 128) / 128.0f;
        default:
            return 0.0f;
    }
}

double linearToDb(double v) {
    if (v <= 1e-9) return -96.0;
    return 20.0 * std::log10(v);
}

}  // namespace

std::string mediaInputsDigest(const MediaInputs& inputs) {
    std::vector<std::string> keys;
    keys.reserve(inputs.size());
    for (const auto& [k, _] : inputs) keys.push_back(k);
    std::sort(keys.begin(), keys.end());
    std::ostringstream oss;
    for (const auto& k : keys) {
        const auto& v = inputs.at(k);
        oss << k << '=' << pathToUtf8(v.path) << ':' << v.kind << ':' << (v.hasAudio ? 1 : 0) << ';';
    }
    return project::sha256Bytes(oss.str()).substr(0, 16);
}

nlohmann::json readSourceFrames(const std::filesystem::path& file,
                                const std::filesystem::path& cacheDir,
                                const std::string& assetVersionId,
                                const std::vector<int64_t>& frames,
                                int maxDimension,
                                bool makeContactSheet,
                                Engine* sharedEngine) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return {{"ok", false}, {"code", "media_missing"}, {"message", "source media file not found"},
                {"assetVersionId", assetVersionId}, {"path", pathToUtf8(file)}};
    }
    const auto info = probeLocal(file);
    if (!info.video && !info.still) {
        return {{"ok", false}, {"code", "no_video_stream"}, {"message", "source media has no video stream"},
                {"assetVersionId", assetVersionId}};
    }
    const auto vfrPts = info.variable ? presentationTimes(file, info) : std::vector<int64_t>{};
    std::unique_ptr<Engine> localEngine;
    Engine* engPtr = sharedEngine;
    if (!engPtr) {
        localEngine = std::make_unique<Engine>();
        engPtr = localEngine.get();
    }
    Engine& engine = *engPtr;
    if (!engine.ok()) {
        return {{"ok", false}, {"code", "media_engine_unavailable"}, {"message", engine.error()}};
    }
    const int targetW = info.width > 0 ? info.width : 1920;
    const int targetH = info.height > 0 ? info.height : 1080;
    const int maxD = std::clamp(maxDimension > 0 ? maxDimension : 640, 64, 3840);
    std::string framesSig;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (i) framesSig.push_back(',');
        framesSig += std::to_string(frames[i]);
    }
    const std::string baseKeyInput = assetVersionId + "|" + pathToUtf8(file) + "|" +
                                     std::to_string(std::filesystem::file_size(file, ec)) + "|" + std::to_string(maxD);
    const std::string cacheKey = project::sha256Bytes(baseKeyInput).substr(0, 16);
    const std::string sheetKey = project::sha256Bytes(baseKeyInput + "|sheet|" + framesSig).substr(0, 16);
    const auto outDir = cacheDir / ("src-" + cacheKey);
    std::filesystem::create_directories(outDir, ec);

    nlohmann::json artifacts = nlohmann::json::array();
    std::vector<std::tuple<int, int, std::vector<uint8_t>>> tiles;
    const int64_t maxFrame = std::max<int64_t>(0, info.frames - 1);

    for (int64_t reqFrame : frames) {
        const int64_t clamped = std::clamp<int64_t>(reqFrame, 0, maxFrame);
        int w = 0, h = 0;
        std::vector<uint8_t> rgb;
        if (!engine.getMediaFrameRgb(file, clamped, w, h, rgb, maxD, maxD, info.fps, true)) {
            return {{"ok", false}, {"code", "decode_failed"},
                    {"message", "failed to decode source frame " + std::to_string(clamped)},
                    {"assetVersionId", assetVersionId}, {"frame", clamped}};
        }
        const auto ppmPath = outDir / ("frame-" + std::to_string(clamped) + ".ppm");
        if (!writePpm(ppmPath, w, h, rgb)) {
            return {{"ok", false}, {"code", "artifact_write_failed"}, {"message", "cannot write frame artifact"}};
        }
        int64_t offsetPts = clamped;
        if (info.variable && vfrPts.size() > 1) {
            const size_t idx = std::min<size_t>(static_cast<size_t>(clamped), vfrPts.size() - 2);
            offsetPts = vfrPts[idx];
        } else if (info.fps.num > 0 && info.timeBase.num > 0) {
            offsetPts = static_cast<int64_t>(std::llround(
                static_cast<double>(clamped) * info.fps.den * info.timeBase.den /
                (static_cast<double>(info.fps.num) * info.timeBase.num)));
        }
        artifacts.push_back({
            {"path", pathToUtf8(ppmPath)},
            {"mimeType", "image/x-portable-pixmap"},
            {"requestedFrame", reqFrame},
            {"frame", clamped},
            {"rawPts", info.start + offsetPts},
            {"streamStart", info.start},
            {"offsetPts", offsetPts},
            {"timeBase", {{"num", info.timeBase.num}, {"den", info.timeBase.den}}},
            {"width", w},
            {"height", h}
        });
        if (makeContactSheet) tiles.emplace_back(w, h, std::move(rgb));
    }

    nlohmann::json out = {
        {"ok", true},
        {"kind", "source_frames"},
        {"assetVersionId", assetVersionId},
        {"cacheKey", cacheKey},
        {"source", {
            {"width", targetW}, {"height", targetH}, {"rotation", info.rotation},
            {"fps", {{"num", info.fps.num}, {"den", info.fps.den}}},
            {"timeBase", {{"num", info.timeBase.num}, {"den", info.timeBase.den}}},
            {"streamStart", info.start}, {"durationTicks", info.duration},
            {"frames", info.frames}, {"variable", info.variable},
            {"vfrFrameCount", vfrPts.size() > 1 ? static_cast<int64_t>(vfrPts.size() - 1) : 0}
        }},
        {"artifacts", artifacts}
    };
    if (makeContactSheet && !tiles.empty()) {
        const auto sheetPath = outDir / ("contact-sheet-" + sheetKey + ".ppm");
        if (writeContactSheetPpm(sheetPath, tiles)) {
            out["contactSheetPath"] = pathToUtf8(sheetPath);
            out["outputPath"] = pathToUtf8(sheetPath);
            out["sheetKey"] = sheetKey;
        }
    }
    if (!out.contains("outputPath") && !artifacts.empty()) {
        out["outputPath"] = artifacts[0]["path"];
    }
    return out;
}

nlohmann::json readSourceAudioWav(const std::filesystem::path& file,
                                  const std::filesystem::path& outputWav,
                                  const std::string& assetVersionId,
                                  double startSec,
                                  double durationSec,
                                  int audioStreamIndex) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return {{"ok", false}, {"code", "media_missing"}, {"message", "source media file not found"},
                {"assetVersionId", assetVersionId}};
    }
    AVFormatContext* raw = nullptr;
    AVDictionary* options = nullptr;
    av_dict_set(&options, "protocol_whitelist", "file", 0);
    if (avformat_open_input(&raw, pathToUtf8(file).c_str(), nullptr, &options) < 0) {
        av_dict_free(&options);
        return {{"ok", false}, {"code", "open_failed"}, {"message", "cannot open source media"}};
    }
    av_dict_free(&options);
    auto close = [](AVFormatContext* c) { avformat_close_input(&c); };
    std::unique_ptr<AVFormatContext, decltype(close)> ctx(raw, close);
    if (avformat_find_stream_info(raw, nullptr) < 0) {
        return {{"ok", false}, {"code", "probe_failed"}, {"message", "cannot inspect media streams"}};
    }
    int streamIdx = audioStreamIndex;
    if (streamIdx < 0) {
        streamIdx = av_find_best_stream(raw, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    }
    if (streamIdx < 0 || static_cast<unsigned>(streamIdx) >= raw->nb_streams ||
        raw->streams[streamIdx]->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) {
        return {{"ok", false}, {"code", "no_audio_stream"},
                {"message", "requested audio stream not found"}, {"requestedStreamIndex", audioStreamIndex}};
    }
    auto* st = raw->streams[streamIdx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        return {{"ok", false}, {"code", "codec_unavailable"}, {"message", "audio decoder not found"}};
    }
    auto freeDec = [](AVCodecContext* c) { avcodec_free_context(&c); };
    std::unique_ptr<AVCodecContext, decltype(freeDec)> dec(avcodec_alloc_context3(codec), freeDec);
    if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0 ||
        avcodec_open2(dec.get(), codec, nullptr) < 0) {
        return {{"ok", false}, {"code", "decoder_open_failed"}, {"message", "cannot open audio decoder"}};
    }

    const int sampleRate = dec->sample_rate > 0 ? dec->sample_rate : 48000;
    const int channels = std::max(1, dec->ch_layout.nb_channels);
    const double s0 = std::max(0.0, startSec);
    const double dur = durationSec > 0.0 ? durationSec : 5.0;
    const int64_t skipSamples = static_cast<int64_t>(std::llround(s0 * sampleRate));
    const int64_t wantSamples = static_cast<int64_t>(std::llround(dur * sampleRate));

    auto freePkt = [](AVPacket* p) { av_packet_free(&p); };
    auto freeFrm = [](AVFrame* f) { av_frame_free(&f); };
    std::unique_ptr<AVPacket, decltype(freePkt)> pkt(av_packet_alloc(), freePkt);
    std::unique_ptr<AVFrame, decltype(freeFrm)> frm(av_frame_alloc(), freeFrm);

    std::vector<int16_t> pcm;
    pcm.reserve(static_cast<size_t>(wantSamples) * channels);
    int64_t seenSamples = 0;
    double peakAbs = 0.0;
    double sumSq = 0.0;
    int64_t keptCount = 0;

    auto drain = [&]() {
        while (avcodec_receive_frame(dec.get(), frm.get()) == 0) {
            for (int i = 0; i < frm->nb_samples; ++i) {
                if (seenSamples >= skipSamples && static_cast<int64_t>(pcm.size() / channels) < wantSamples) {
                    for (int ch = 0; ch < channels; ++ch) {
                        const float v = std::clamp(readSampleAsFloat(frm.get(), ch, i), -1.0f, 1.0f);
                        peakAbs = std::max(peakAbs, static_cast<double>(std::abs(v)));
                        sumSq += static_cast<double>(v) * v;
                        ++keptCount;
                        pcm.push_back(static_cast<int16_t>(std::llround(v * 32767.0f)));
                    }
                }
                ++seenSamples;
            }
            av_frame_unref(frm.get());
        }
    };

    while (av_read_frame(raw, pkt.get()) >= 0) {
        if (pkt->stream_index == streamIdx) {
            if (avcodec_send_packet(dec.get(), pkt.get()) == 0) drain();
        }
        av_packet_unref(pkt.get());
        if (static_cast<int64_t>(pcm.size() / channels) >= wantSamples) break;
    }
    avcodec_send_packet(dec.get(), nullptr);
    drain();

    if (!writeWavPcm16(outputWav, sampleRate, channels, pcm)) {
        return {{"ok", false}, {"code", "artifact_write_failed"}, {"message", "cannot write WAV clip"}};
    }
    const double actualDur = static_cast<double>(pcm.size() / channels) / sampleRate;
    const double rms = keptCount > 0 ? std::sqrt(sumSq / keptCount) : 0.0;
    return {
        {"ok", true},
        {"kind", "source_audio"},
        {"assetVersionId", assetVersionId},
        {"streamIndex", streamIdx},
        {"sampleRate", sampleRate},
        {"channels", channels},
        {"startSec", s0},
        {"durationSec", actualDur},
        {"peakDb", linearToDb(peakAbs)},
        {"rmsDb", linearToDb(rms)},
        {"outputPath", pathToUtf8(outputWav)},
        {"artifacts", nlohmann::json::array({{
            {"path", pathToUtf8(outputWav)},
            {"mimeType", "audio/wav"},
            {"bytes", std::filesystem::file_size(outputWav, ec)}
        }})}
    };
}

nlohmann::json analyzeSourceAudio(const std::filesystem::path& file,
                                  const std::string& assetVersionId,
                                  double startSec,
                                  double durationSec,
                                  int buckets,
                                  int /*audioStreamIndex*/) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(file, ec)) {
        return {{"ok", false}, {"code", "media_missing"}, {"message", "source media file not found"},
                {"assetVersionId", assetVersionId}};
    }
    const auto info = probeLocal(file);
    if (!info.audio) {
        return {{"ok", false}, {"code", "no_audio_stream"}, {"message", "source media has no audio stream"},
                {"assetVersionId", assetVersionId}};
    }
    const int nBuckets = std::clamp(buckets > 0 ? buckets : 64, 8, 2048);
    SourceTime st{}, en{};
    if (startSec > 0.0) st = SourceTime{static_cast<int64_t>(std::llround(startSec * 1000.0)), {1, 1000}};
    if (durationSec > 0.0) en = SourceTime{static_cast<int64_t>(std::llround((startSec + durationSec) * 1000.0)), {1, 1000}};
    const auto env = audioEnvelope(file, assetVersionId, nBuckets, st, en);
    if (env.empty()) {
        return {{"ok", false}, {"code", "audio_decode_failed"}, {"message", "unable to compute audio envelope"}};
    }

    const double totalDur = durationSec > 0.0
        ? durationSec
        : (info.duration > 0 && info.timeBase.den > 0
               ? static_cast<double>(info.duration) * info.timeBase.num / info.timeBase.den
               : 0.0);
    const double bucketDur = env.empty() ? 0.0 : (totalDur / static_cast<double>(env.size()));

    double globalPeak = 0.0;
    double globalSq = 0.0;
    int64_t globalSamples = 0;
    int64_t totalClipped = 0;
    std::vector<double> bucketDb;
    bucketDb.reserve(env.size());
    nlohmann::json waveform = nlohmann::json::array();

    for (size_t i = 0; i < env.size(); ++i) {
        const auto& e = env[i];
        const double pk = std::max(std::abs(static_cast<double>(e.low)), std::abs(static_cast<double>(e.high)));
        const double rms = e.rms();
        globalPeak = std::max(globalPeak, pk);
        globalSq += e.squares;
        globalSamples += e.count;
        totalClipped += e.clipped;
        const double db = linearToDb(rms);
        bucketDb.push_back(db);
        waveform.push_back({
            {"index", i},
            {"startSec", startSec + i * bucketDur},
            {"endSec", startSec + (i + 1) * bucketDur},
            {"peakDb", linearToDb(pk)},
            {"rmsDb", db},
            {"clipped", e.clipped}
        });
    }

    auto sortedDb = bucketDb;
    std::sort(sortedDb.begin(), sortedDb.end());
    const double noiseFloorDb = sortedDb.empty() ? -96.0 : sortedDb[sortedDb.size() / 5];
    const double silenceThreshDb = -45.0;
    const double speechThreshDb = std::max(-35.0, noiseFloorDb + 8.0);

    auto collectIntervals = [&](auto pred) {
        nlohmann::json arr = nlohmann::json::array();
        bool active = false;
        size_t sIdx = 0;
        for (size_t i = 0; i < bucketDb.size(); ++i) {
            const bool hit = pred(bucketDb[i]);
            if (hit && !active) { active = true; sIdx = i; }
            else if (!hit && active) {
                arr.push_back({{"startSec", startSec + sIdx * bucketDur}, {"endSec", startSec + i * bucketDur}});
                active = false;
            }
        }
        if (active) {
            arr.push_back({{"startSec", startSec + sIdx * bucketDur}, {"endSec", startSec + bucketDb.size() * bucketDur}});
        }
        return arr;
    };

    const double globalRms = globalSamples > 0 ? std::sqrt(globalSq / globalSamples) : 0.0;
    return {
        {"ok", true},
        {"kind", "source_audio_analysis"},
        {"assetVersionId", assetVersionId},
        {"analyzer", "audio-envelope-v1"},
        {"capabilities", {{"waveform", true}, {"peaks", true}, {"silence", true},
                          {"energySpeechActivity", true}, {"mlVad", false}}},
        {"sampleRate", info.sampleRate},
        {"channels", info.channels},
        {"peakDb", linearToDb(globalPeak)},
        {"rmsDb", linearToDb(globalRms)},
        {"noiseFloorDb", noiseFloorDb},
        {"clippedSamples", totalClipped},
        {"silenceIntervals", collectIntervals([&](double db) { return db <= silenceThreshDb; })},
        {"speechActivityIntervals", collectIntervals([&](double db) { return db >= speechThreshDb; })},
        {"waveform", waveform}
    };
}

nlohmann::json reviewProgramFrames(const Sequence& sequence,
                                   const MediaInputs& mediaInputs,
                                   const std::filesystem::path& cacheDir,
                                   const std::vector<int64_t>& frames,
                                   int maxDimension,
                                   bool makeContactSheet,
                                   Engine* cachedEngine) {
    std::unique_ptr<Engine> localEngine;
    const bool cacheHit = (cachedEngine != nullptr && cachedEngine->ok());
    Engine* engPtr = cachedEngine;
    if (!cacheHit) {
        localEngine = std::make_unique<Engine>();
        engPtr = localEngine.get();
    }
    Engine& engine = *engPtr;
    if (!engine.ok()) {
        return {{"ok", false}, {"code", "media_engine_unavailable"}, {"message", engine.error()}};
    }
    if (!cacheHit) {
        engine.setMediaInputs(mediaInputs);
        if (!engine.buildGraph(sequence)) {
            return {{"ok", false}, {"code", "graph_build_failed"}, {"message", engine.error()}, {"graphLog", engine.graphLog()}};
        }
    }
    const int maxD = std::clamp(maxDimension > 0 ? maxDimension : 640, 64, 3840);
    std::string framesSig;
    for (size_t i = 0; i < frames.size(); ++i) {
        if (i) framesSig.push_back(',');
        framesSig += std::to_string(frames[i]);
    }
    const std::string baseKeyInput = sequence.sequenceId + "|rev" + std::to_string(sequence.revision) + "|" +
                                     mediaInputsDigest(mediaInputs) + "|" + std::to_string(maxD);
    const std::string cacheKey = project::sha256Bytes(baseKeyInput).substr(0, 16);
    const std::string sheetKey = project::sha256Bytes(baseKeyInput + "|sheet|" + framesSig).substr(0, 16);
    const auto outDir = cacheDir / ("prog-" + sequence.sequenceId + "-r" + std::to_string(sequence.revision) + "-" + cacheKey);
    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    nlohmann::json artifacts = nlohmann::json::array();
    std::vector<std::tuple<int, int, std::vector<uint8_t>>> tiles;
    for (int64_t f : frames) {
        const int64_t frame = std::max<int64_t>(0, f);
        int w = 0, h = 0;
        std::vector<uint8_t> rgb;
        if (!engine.getFrameRgb(frame, w, h, rgb, maxD)) {
            return {{"ok", false}, {"code", "render_frame_failed"},
                    {"message", "failed to render program frame " + std::to_string(frame)}};
        }
        const auto ppmPath = outDir / ("program-f" + std::to_string(frame) + ".ppm");
        if (!writePpm(ppmPath, w, h, rgb)) {
            return {{"ok", false}, {"code", "artifact_write_failed"}, {"message", "cannot write program frame"}};
        }
        artifacts.push_back({
            {"path", pathToUtf8(ppmPath)},
            {"mimeType", "image/x-portable-pixmap"},
            {"frame", frame},
            {"width", w},
            {"height", h}
        });
        if (makeContactSheet) tiles.emplace_back(w, h, std::move(rgb));
    }

    nlohmann::json out = {
        {"ok", true},
        {"kind", "program_frames"},
        {"sequenceId", sequence.sequenceId},
        {"revision", sequence.revision},
        {"cacheKey", cacheKey},
        {"engineCacheHit", cacheHit},
        {"graphLog", engine.graphLog()},
        {"artifacts", artifacts}
    };
    if (makeContactSheet && !tiles.empty()) {
        const auto sheetPath = outDir / ("program-contact-sheet-" + sheetKey + ".ppm");
        if (writeContactSheetPpm(sheetPath, tiles)) {
            out["contactSheetPath"] = pathToUtf8(sheetPath);
            out["outputPath"] = pathToUtf8(sheetPath);
            out["sheetKey"] = sheetKey;
        }
    }
    if (!out.contains("outputPath") && !artifacts.empty()) {
        out["outputPath"] = artifacts[0]["path"];
    }
    return out;
}

nlohmann::json reviewProgramRange(const Sequence& sequence,
                                  const MediaInputs& mediaInputs,
                                  const std::filesystem::path& outputMp4,
                                  int64_t beginFrame,
                                  int64_t endFrame,
                                  Engine* cachedEngine) {
    if (endFrame <= beginFrame || beginFrame < 0) {
        return {{"ok", false}, {"code", "invalid_range"}, {"message", "endFrame must be > beginFrame >= 0"}};
    }
    std::unique_ptr<Engine> localEngine;
    const bool cacheHit = (cachedEngine != nullptr && cachedEngine->ok());
    Engine* engPtr = cachedEngine;
    if (!cacheHit) {
        localEngine = std::make_unique<Engine>();
        engPtr = localEngine.get();
    }
    Engine& engine = *engPtr;
    if (!engine.ok()) {
        return {{"ok", false}, {"code", "media_engine_unavailable"}, {"message", engine.error()}};
    }
    if (!cacheHit) {
        engine.setMediaInputs(mediaInputs);
        if (!engine.buildGraph(sequence)) {
            return {{"ok", false}, {"code", "graph_build_failed"}, {"message", engine.error()}, {"graphLog", engine.graphLog()}};
        }
    }
    const int fps = std::max(1, static_cast<int>(std::llround(sequence.frameRate.toDouble())));
    std::error_code ec;
    std::filesystem::create_directories(outputMp4.parent_path(), ec);
    const auto rep = engine.exportRange(outputMp4, beginFrame, endFrame, fps);
    if (!std::filesystem::is_regular_file(outputMp4, ec) || std::filesystem::file_size(outputMp4, ec) == 0) {
        return {{"ok", false}, {"code", "export_failed"}, {"message", rep.notes.empty() ? "program range export failed" : rep.notes}};
    }
    return {
        {"ok", true},
        {"kind", "program_range"},
        {"engineCacheHit", cacheHit},
        {"sequenceId", sequence.sequenceId},
        {"revision", sequence.revision},
        {"beginFrame", beginFrame},
        {"endFrame", endFrame},
        {"fps", fps},
        {"width", rep.width},
        {"height", rep.height},
        {"frameCount", rep.frameCount},
        {"sampleRate", rep.sampleRate},
        {"outputPath", pathToUtf8(outputMp4)},
        {"artifacts", nlohmann::json::array({{
            {"path", pathToUtf8(outputMp4)},
            {"mimeType", "video/mp4"},
            {"bytes", std::filesystem::file_size(outputMp4, ec)}
        }})}
    };
}

}  // namespace montaduo::media
