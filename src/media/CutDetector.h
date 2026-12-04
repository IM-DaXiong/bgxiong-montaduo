#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <filesystem>

namespace montaduo::media {

struct CutMark {
    int64_t frame{0};
    double confidence{0};
};

struct CutReport {
    std::filesystem::path source;
    std::string algorithm{"histogram-diff-v1"};
    std::vector<CutMark> cuts;
};

CutReport detectCuts(const std::filesystem::path& media, double threshold = 0.35);

}  // namespace montaduo::media
