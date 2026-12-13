#pragma once
#include "domain/Model.h"
#include <filesystem>

namespace montaduo::media {
struct SourceInfo {
    Rational fps{24,1}, timeBase{1,24}, pixelAspect{1,1};
    int64_t start{}, duration{};
    int frames{}, width{}, height{}, rotation{}, sampleRate{}, channels{};
    bool video{}, audio{}, still{}, variable{};
};
std::vector<int64_t> presentationTimes(const std::filesystem::path&, const SourceInfo&);
SourceInfo probeLocal(const std::filesystem::path& file, Rational projectRate={24,1});
}
