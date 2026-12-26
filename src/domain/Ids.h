#pragma once
#include <string>
#include <string_view>

namespace manduo {

using Id = std::string;

inline bool isStableId(std::string_view id) { return !id.empty() && id.find(' ') == std::string_view::npos; }

}  // namespace manduo
