#include "application/MotionProjectClient.h"

namespace montaduo {

bool MotionProjectClient::isAllowedOfflineAction(const std::string& action) {
    // §P5: Offline mode may only inspect local records and queue non-destructive delivery/reference receipts.
    // Cleanup, physical deletion, and paid model/render calls are strictly forbidden offline.
    return action == "motion.deliveryReceipt" || action == "motion.referenceSync";
}

bool MotionProjectClient::isAllowedHostAction(const std::string& action) {
    return action == "motion.project.open"
        || action == "motion.project.saveDraft"
        || action == "motion.project.restore"
        || action == "motion.project.analyze"
        || action == "motion.storage.inventory"
        || action == "motion.storage.planCleanup"
        || action == "motion.storage.executeCleanup"
        || action == "motion.storage.undoCleanup"
        || action == "motion.packaging.plan"
        || action == "motion.packaging.apply"
        || action == "motion.project.list"
        || action == "motion.project.get"
        || action == "motion.project.history"
        || action == "motion.project.save"
        || action == "motion.project.archive"
        || action == "motion.project.diff"
        || action == "motion.project.operation"
        || action == "motion.project.cancel"
        || action == "motion.storage.summary"
        || action == "motion.storage.references"
        || action == "motion.storage.reconcile"
        || action == "motion.storage.policy.get"
        || action == "motion.storage.preview"
        || action == "motion.storage.apply"
        || action == "motion.storage.undo"
        || action == "motion.packaging.capabilities"
        || action == "motion.packaging.media.list"
        || action == "motion.packaging.plan.update"
        || action == "motion.packaging.preview"
        || action == "motion.packaging.preflight"
        || action == "motion.packaging.undo";
}

bool MotionProjectClient::enqueueOfflineReceipt(const QueuedMotionReceipt& receipt) {
    if (!isAllowedOfflineAction(receipt.action)) {
        return false;
    }
    queue_.push_back(receipt);
    return true;
}

nlohmann::json MotionProjectClient::drainReceiptsJson() {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& r : queue_) {
        arr.push_back(nlohmann::json{
            {"receiptId", r.receiptId},
            {"action", r.action},
            {"payload", r.payload},
            {"queuedAtMs", r.queuedAtMs},
        });
    }
    queue_.clear();
    return arr;
}

} // namespace montaduo
