#pragma once
#include "domain/Model.h"
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

namespace montaduo::media {

struct QualityIssue {
    std::string issueId;
    int64_t revision{0};
    HalfOpenRange range{0, 0};
    std::string category;     // gap | missing_media | black_frame | freeze_frame | audio_clipping | audio_silence | audio_channel_bias | caption_risk
    double confidence{1.0};
    nlohmann::json evidence;
    std::string disposition{"open"}; // open | intentional | fixed | needs_human_review
    std::string recheckStatus{"initial"}; // initial | still_present | resolved
};

struct QualityCheckOptions {
    int64_t rangeStart{0};
    int64_t rangeEnd{0}; // 0 => full sequence
    int sampleStepFrames{4};
    double blackLumaThreshold{16.0};
    double freezeDiffThreshold{0.5};
    double silenceRmsThreshold{0.002};
    double channelBiasDbThreshold{9.0};
    struct IntentionalStillRange {
        int64_t begin{0};
        int64_t end{0};
        std::string reason;
    };
    std::unordered_set<std::string> intentionalIds;
    std::vector<IntentionalStillRange> intentionalStills;
    std::filesystem::path projectDir;
    std::filesystem::path renderedMediaPath; // optional rendered MP4 to inspect for black/freeze/audio
};

struct QualityReport {
    bool ok{true};
    int64_t revision{0};
    int64_t rangeStart{0};
    int64_t rangeEnd{0};
    std::string coverage{"timelineOnly"}; // timelineOnly | mediaChecked | mediaMissing | mediaDecodeFailed
    std::string mediaError;
    std::vector<QualityIssue> timelineIssues;
    std::vector<QualityIssue> mediaIssues;
};

// Timeline structural scan (gaps, missing media, caption risks).
std::vector<QualityIssue> scanTimelineQuality(const Sequence& seq,
                                              const std::vector<project::AssetVersionRecord>& assets,
                                              const QualityCheckOptions& opts);

// Media signal detection on a rendered file (black frames, freeze frames, audio clipping, silence, channel bias).
std::vector<QualityIssue> scanMediaQuality(const std::filesystem::path& mediaPath,
                                           int64_t revision,
                                           const Rational& fps,
                                           const QualityCheckOptions& opts);

QualityReport runQualityCheck(const Sequence& seq,
                              const std::vector<project::AssetVersionRecord>& assets,
                              const QualityCheckOptions& opts);

nlohmann::json toJson(const QualityIssue& i);
nlohmann::json toJson(const QualityReport& r);

} // namespace montaduo::media
