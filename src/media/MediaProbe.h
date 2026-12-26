#pragma once
#include "domain/Model.h"
#include <filesystem>
#include <string>
#include <vector>

namespace montaduo::media {
struct SourceInfo {
    Rational fps{24,1}, timeBase{1,24}, pixelAspect{1,1};
    int64_t start{}, duration{};
    int frames{}, width{}, height{}, rotation{}, sampleRate{}, channels{};
    bool video{}, audio{}, still{}, variable{};
    double measuredFps{};
    int64_t streamBitRate{};
};
std::vector<int64_t> presentationTimes(const std::filesystem::path&, const SourceInfo&);
struct AudioStreamInfo {
    int ordinal{};
    int streamIndex{};
    int sampleRate{};
    int channels{};
    std::string codec;
    std::string language;
};
std::vector<AudioStreamInfo> probeAudioStreams(const std::filesystem::path& file);
SourceInfo probeLocal(const std::filesystem::path& file, Rational projectRate={24,1});
}
