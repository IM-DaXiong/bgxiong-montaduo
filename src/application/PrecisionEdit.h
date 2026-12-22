#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <string>

namespace montaduo::application {

struct PrecisionEditRequest {
    std::string sequenceId{"seq-1"};
    std::string clipId;
    std::string mode;         // "roll" | "slip" | "slide" | "ripple" | "lj_cut"
    int64_t deltaFrames{0};   // signed frame delta (for lj_cut: negative = J-cut audio leads, positive = L-cut audio trails)
    std::string edge{"start"}; // for lj_cut: "start" (J-cut) or "end" (L-cut)
    bool previewOnly{false};
    int64_t expectedRevision{-1};
    std::string requestId;
};

/** T13 / B02 / B03: Headless precision edits reusing the exact Backend::precisionEdit semantics
    (roll, slip, slide, ripple) plus L/J-cut audio-video offset. Enforces locked tracks,
    source headroom, and link-group atomicity via ProjectStore::preview / commit. */
nlohmann::json applyPrecisionEdit(project::ProjectStore& store, const PrecisionEditRequest& req);

}  // namespace montaduo::application
