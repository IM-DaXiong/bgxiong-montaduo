#pragma once
#include "project/ProjectStore.h"
#include <atomic>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace manduo::application {

// Read-only model discovery. Does not open a project, extract audio or start inference.
nlohmann::json listSpeechModels();

struct SpeechAnalysisOptions {
    std::string assetVersionId;
    int audioStreamIndex{0};       // H02: explicit audio stream selection (0:a:<index>)
    double startSec{0.0};
    double durationSec{0.0};       // 0 = to end of media
    std::string language{"zh"};
    std::string modelId;           // Optional installed Any2Text configuration ID
    std::string asrCommand;        // executable path for Any2Text stdio JSON-RPC service
    std::vector<std::string> asrArgs;
    std::string ffmpegExecutable{"ffmpeg"};
    bool saveToAnalysis{true};
    bool cancelBeforeWrite{false}; // for late-write refusal testing
};

/** T10 / A04 / H02: Headless speech extraction + Any2Text JSON-RPC stdio client.
    Only sends the selected audio stream & range; preserves language, transcript,
    sentence/word segments, speaker, manual overrides, unknowns & capabilityGaps.
    Cleans up temporary WAV after release; never writes empty captions. */
nlohmann::json runSpeechAnalysis(project::ProjectStore& store,
                                 const SpeechAnalysisOptions& opts,
                                 const std::atomic_bool* externalCancel = nullptr);

/** Apply a manual revision to a stored speech transcript analysis record without losing original text. */
nlohmann::json reviseSpeechSegment(project::ProjectStore& store,
                                   const std::string& analysisId,
                                   int segmentIndex,
                                   const std::string& revisedText,
                                   const std::string& speaker = {},
                                   const std::string& note = {});

}  // namespace manduo::application
