#pragma once
#include "domain/Model.h"
#include "MediaProbe.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

struct SwsContext;

namespace manduo::media {

std::filesystem::path defaultMltPrefix();

struct EncodeSettings {
    int rate{48000},channels{2},kbps{};
    std::string hwAccel{"off"};  // "off" | "auto" | "nvenc" | "qsv"
    std::function<void(int)> progress;
};

// Supplied only by preview graphs. Audio and delivery always use MediaInput::path.
struct ProgramProxy {
    std::filesystem::path file;
    std::string sourceHash;
    Rational rate;
    int count{};
};

struct MediaInput {
    std::filesystem::path path;
    std::string kind{"legacy"};
    bool hasAudio{true};
    std::optional<ProgramProxy> proxy;
};
using MediaInputs = std::unordered_map<std::string,MediaInput>;

struct SeekSample {
    int64_t frame{0};
    double milliseconds{0};
};

struct SeekReport {
    std::string label;  // proxy | source_1080p | source_4k — never mix
    std::string hardware;
    bool hot{false};
    int count{0};
    double p50Ms{0};
    double p95Ms{0};
    double maxMs{0};
    std::vector<SeekSample> samples;
};

struct PlayReport {
    std::string label;
    std::string hardware;
    double seconds{0};
    int targetFps{24};
    int framesPulled{0};
    int lateFrames{0};
    double dropPercent{0};
    double avErrorFrames{0};
    bool usedHardwareDecode{false};
    std::string hwAccelRequested;
    std::string hwDecodePixFmt;
    std::string hwDecodeEvidence;
};

struct AuditionReport {
    bool deviceOpened{false};
    bool signalDetected{false};
    int framesPulled{0};
    int samplesWritten{0};
    int peak{0};
    int durationMs{0};
    std::string deviceName;
    std::string notes;
};

struct ExportReport {
    std::string outputPath;
    int width{0};
    int height{0};
    int frameCount{0};
    int sampleRate{0};
    bool frameIdsMatch{false};
    bool pulsesMatch{false};
    bool usedHardwareDecode{false};
    bool usedHardwareEncode{false};
    std::string videoCodecUsed;
    std::string notes;
};

class Engine {
public:
    explicit Engine(std::filesystem::path mltPrefix = {});
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    using SourceInfo = manduo::media::SourceInfo;
    SourceInfo probeMedia(const std::filesystem::path& path);
    static std::vector<std::string> inputDevices();
    static unsigned startInput(const std::string& name);
    static int readInput(unsigned device, char* bytes, unsigned size);
    static void stopInput(unsigned device);
    static std::vector<std::string> outputDevices();
    bool listen(int start, int begin, int end, bool loop, double volume, const std::string& device = {});
    void setListenVolume(double volume);
    int64_t listenSamples() const;
    int64_t lastPulse() const;
    float busPeak() const;
    float momentaryLufs() const;
    float listenPeak(int channel) const;
    void stopListening();
    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }

    void setMediaMap(std::unordered_map<std::string, std::filesystem::path> map) {
        media_.clear();
        for (auto& [id,path]:map) media_[id]=MediaInput{std::move(path)};
    }
    void setMediaInputs(MediaInputs inputs) { media_=std::move(inputs); }
    void setMinFrames(int64_t frames);
    void startPreview(int first,int end,int maxDimension);
    void stopPreview();
    bool buildGraph(const Sequence& sequence, const std::vector<std::filesystem::path>& extraAudio = {});
    bool grabFrame(int64_t frame, const std::filesystem::path& ppmPath);
    bool getFrameRgb(int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                     int maxDimension = 0);
    bool prepareSource(int width, int height, Rational rate);
    bool getMediaFrameRgb(const std::filesystem::path& media, int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb,
                          int maxW = 0, int maxH = 0, Rational rate = {0,1}, bool randomAccess = false);
    void setHwAccel(std::string name);
    const std::string& hwAccel() const { return hwAccel_; }
    const std::string& hwDecodeEvidence() const { return hwEvidence_; }
    const std::string& hwDecodePixFmt() const { return hwPixFmt_; }
    bool usedHardwareDecode() const { return usedHardwareDecode_; }
    int pumpFrames(int count);
    std::string sampleNvidiaUtilization();
    SeekReport measureSeek(const std::string& label, int count, uint32_t seed, bool hot, int rounds = 3);
    PlayReport measurePlayback(const std::string& label, double seconds, int fps);
    ExportReport exportRange(const std::filesystem::path& output, int64_t beginFrame, int64_t endFrame, int fps, const EncodeSettings& settings={});
    const std::string& graphLog() const { return graphLog_; }
    bool getAudioS16(int64_t frame, int& sampleRate, int& channels, std::vector<int16_t>& pcm,int requestedRate=48000);
    AuditionReport auditionToSpeakers(int64_t startFrame, int milliseconds);

private:
    void* listener_{nullptr};
    void* profile_{nullptr};
    void* tractor_{nullptr};
    void* sourceProfile_{nullptr};
    void* sourceProducer_{nullptr};
    struct Preview;
    std::unique_ptr<Preview> preview_;
    bool renderFrameRgb(int64_t frame, int& width, int& height, std::vector<uint8_t>& rgb, int maxDimension);
    SwsContext* previewScaler_{nullptr};
    SwsContext* sourceScaler_{nullptr};
    std::filesystem::path sourcePath_;
    void closeSourceProducer();
    bool ok_{false};
    std::string error_;
    std::filesystem::path prefix_;
    MediaInputs media_;
    int64_t minFrames_{0};
    bool completeGraph_{false};
    std::string graphLog_;
    std::string hwAccel_;
    bool usedHardwareDecode_{false};
    std::string hwEvidence_;
    std::string hwPixFmt_;
    void applyHwAccelEnvironment();
    void harvestHwFlag();
};

std::string detectHardware();

}  // namespace manduo::media
