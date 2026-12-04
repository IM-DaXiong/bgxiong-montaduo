#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace montaduo {

// Qt 6 and SQLite store paths as UTF-8. MSVC's std::filesystem::path constructor
// from std::string uses the ACP (e.g. GBK), which throws
// "No mapping for the Unicode character exists in the target multi-byte code page"
// or silently resolves to the wrong file for many Chinese paths.
inline std::filesystem::path pathFromUtf8(std::string_view utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

inline std::string pathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.generic_u8string();
    return std::string(u8.begin(), u8.end());
}

}  // namespace montaduo
