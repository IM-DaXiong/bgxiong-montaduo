#pragma once
#include "domain/Rational.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace montaduo::media {

struct CutMark {
    int64_t frame{0};
    int64_t pts{0};
    int64_t prevFrame{0};
    int64_t prevPts{0};
    double confidence{0};
    double lumaDiff{0};
    double colorDiff{0};
    double structureDiff{0};
    double edgeDiff{0};
    std::string type{"hard"};  // "hard", "dissolve", "fade_black", "flash_candidate"
    int64_t transitionStartFrame{-1};
    int64_t transitionEndFrame{-1};
};

struct CutReport {
    std::filesystem::path source;
    std::string algorithm{"shot-boundary-v2"};
    Rational timeBase{1, 24};
    Rational fps{24, 1};
    int64_t streamStartPts{0};
    int64_t totalFrames{0};
    bool variableFrameRate{false};
    std::string timestampQuality{"exact"};
    std::vector<CutMark> cuts;
    std::vector<CutMark> lowConfidenceCandidates;
};

CutReport detectCuts(const std::filesystem::path& media, double threshold = 0.35);

}  // namespace montaduo::media
