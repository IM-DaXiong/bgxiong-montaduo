#pragma once
#include "domain/Model.h"
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace montaduo::application {

struct DeliveryExpectation {
    int expectedWidth{0};
    int expectedHeight{0};
    int64_t expectedFrames{0};
    Rational expectedFps{24, 1};
    bool expectAudio{true};
    int expectedSampleRate{48000};
    double durationToleranceSec{0.5};
};

struct DeliveryCheckResult {
    bool ok{false};
    std::string path;
    int64_t fileSize{0};
    std::string sha256;
    int width{0};
    int height{0};
    Rational fps{0, 1};
    double durationSec{0.0};
    int videoStreams{0};
    int audioStreams{0};
    int sampleRate{0};
    int channels{0};
    int decodedCheckFrames{0};
    bool firstFrameDecoded{false};
    bool midFrameDecoded{false};
    bool lastFrameDecoded{false};
    bool audioDecoded{false};
    double audioPeakDb{-120.0};
    double audioRmsDb{-120.0};
    std::vector<std::string> errors;
    std::vector<std::string> unverifiedItems;
    nlohmann::json manifest;
};

// Independently re-opens and decodes the delivered file from disk (no cached metadata).
DeliveryCheckResult verifyDeliveredFile(const std::filesystem::path& filePath,
                                        const DeliveryExpectation& expect = {});

// Builds the full delivery manifest including project revision, external media dependencies, and captions.
nlohmann::json buildDeliveryManifest(const std::filesystem::path& projectDir,
                                     const Sequence& seq,
                                     const std::vector<project::AssetVersionRecord>& assets,
                                     const DeliveryCheckResult& check,
                                     const std::vector<std::string>& extraUnverified = {});

nlohmann::json toJson(const DeliveryCheckResult& r);

} // namespace montaduo::application
