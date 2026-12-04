#pragma once
#include "Commands.h"

namespace montaduo {

// Pure, deterministic command application. Same snapshot + same commands => same result.
struct ApplyOutcome {
    bool ok{false};
    Sequence sequence;
    std::vector<AppliedChange> changes;
    std::vector<Id> newClipIds;
    OperationError error{};
};

ApplyOutcome applyCommand(Sequence sequence, const Command& command, int index);
ApplyOutcome applyBatch(Sequence sequence, const std::vector<Command>& operations);

}  // namespace montaduo
