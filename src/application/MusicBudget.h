#pragma once
#include <cstdint>
#include <string>

namespace montaduo::application {

struct MusicRequest {
    std::string provider;
    bool paid{false};
    int64_t budgetCents{0};
    int64_t quoteCents{0};
};

struct MusicDecision {
    bool ok{false};
    std::string code;
    std::string message;
};

// Paid music is refused until the user has set a project budget that covers the quote.
// Free or local sources are allowed without a budget. This is the in-repo gate; the host
// music_generation service is not called here.
inline MusicDecision authorizeMusic(const MusicRequest& req) {
    if (!req.paid) {
        return {true, "free_ok", "Free or local music does not require a budget"};
    }
    if (req.budgetCents <= 0) {
        return {false, "no_budget", "Paid music is blocked until the project budget is set"};
    }
    if (req.quoteCents > req.budgetCents) {
        return {false, "budget_exceeded", "Quote exceeds the remaining project budget"};
    }
    return {true, "budget_ok", "Paid music is authorized within the project budget"};
}

}  // namespace montaduo::application
