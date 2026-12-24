#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace montaduo::application {

/** Pure projection helper converting full receipts/results into compact summary views
 *  without dropping error codes, revision, undo tokens, counts, or detail references. */
nlohmann::json projectReceiptSummary(const nlohmann::json& full,
                                     const std::string& receiptRef,
                                     const std::string& kind);

/** Read-only page slice of an array field stored inside a full receipt object. */
nlohmann::json paginateReceiptSection(const nlohmann::json& full,
                                      const std::string& section,
                                      size_t offset,
                                      size_t limit);

}  // namespace montaduo::application
