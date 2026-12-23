#pragma once
#include "DeliveryCheck.h"
#include "media/Engine.h"
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace montaduo::application {

struct ExportJobRequest {
    std::string jobId;
    std::filesystem::path projectDir;
    Id sequenceId{"seq-1"};
    std::filesystem::path outputPath;
    int64_t rangeStart{0};
    int64_t rangeEnd{0}; // 0 => full sequence
    int sampleRate{48000};
    int channels{2};
    int kbps{0};
    bool captions{true};
    bool overwrite{false};
    std::string hwAccel{"off"};  // "off" | "auto" | "nvenc" | "qsv"
    std::function<void(int64_t currentFrame, int64_t totalFrames, double progressPct)> progressCallback;
    // Optional test/fault-injection hooks (normal callers leave empty)
    std::function<void()> beforeRenderHook;
    std::function<void()> beforePromoteHook;
};

struct FrozenExportSnapshot {
    std::string jobId;
    int64_t revision{0};
    Sequence sequence;
    std::vector<project::AssetVersionRecord> assets;
    media::MediaInputs mediaInputs;
    std::vector<std::filesystem::path> allBinPaths;
    std::unordered_map<std::string, std::string> frozenHashes;
    std::unordered_map<std::string, std::pair<uintmax_t, int64_t>> frozenFileStats;
    int64_t startFrame{0};
    int64_t endFrame{0};
    std::filesystem::path tempPath;
    std::filesystem::path finalPath;
};

struct ExportJobOutcome {
    bool ok{false};
    std::string jobId;
    std::string state; // "completed" | "failed" | "cancelled"
    std::string errorCode;
    std::string errorMessage;
    int64_t frozenRevision{0};
    int64_t startFrame{0};
    int64_t endFrame{0};
    std::string outputPath;
    std::string tempPath;
    std::string hwAccelRequested{"off"};
    bool usedHardwareDecode{false};
    bool usedHardwareEncode{false};
    std::string videoCodecUsed;
    bool reusedTempVerification{false};
    DeliveryCheckResult tempCheck;
    DeliveryCheckResult finalCheck;
    nlohmann::json manifest;
};

// Freezes the sequence & source file hashes at enqueue time so subsequent project edits
// never mutate the exported revision.
FrozenExportSnapshot freezeExportSnapshot(project::ProjectStore& store,
                                          const ExportJobRequest& req);

// Executes frozen export to an isolated temp file, verifies the temp file, atomically promotes
// to the target path (protecting sources and existing files when overwrite=false), and re-verifies.
ExportJobOutcome runFrozenExportJob(const FrozenExportSnapshot& snap,
                                    const ExportJobRequest& req,
                                    const std::atomic<bool>* cancelFlag = nullptr);

nlohmann::json toJson(const ExportJobOutcome& o);

} // namespace montaduo::application
