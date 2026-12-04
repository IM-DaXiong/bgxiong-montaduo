#pragma once
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace montaduo::project {

// Normalize for matching: case-fold ASCII, unify full-width punctuation/letters to half-width,
// keep original Unicode letters (including CJK) intact. Never invent missing fields.
inline std::string normalizeText(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size();) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        if (c < 0x80) {
            out.push_back(static_cast<char>(std::tolower(c)));
            ++i;
            continue;
        }
        // UTF-8 full-width Latin: EF BC 81-BF and EF BD 80-9E roughly maps 'A'-'Z','a'-'z','0'-'9'
        if (c == 0xEF && i + 2 < input.size()) {
            const unsigned char c1 = static_cast<unsigned char>(input[i + 1]);
            const unsigned char c2 = static_cast<unsigned char>(input[i + 2]);
            if (c1 == 0xBC && c2 >= 0x81 && c2 <= 0xBF) {
                // U+FF01..U+FF3F
                char mapped = static_cast<char>(c2 - 0xBC);  // not used
                const int code = 0xFF01 + (c2 - 0x81);
                if (code >= 0xFF21 && code <= 0xFF3A) {
                    out.push_back(static_cast<char>('a' + (code - 0xFF21)));
                    i += 3;
                    continue;
                }
                if (code >= 0xFF10 && code <= 0xFF19) {
                    out.push_back(static_cast<char>('0' + (code - 0xFF10)));
                    i += 3;
                    continue;
                }
                (void)mapped;
            }
            if (c1 == 0xBD && c2 >= 0x80 && c2 <= 0x9A) {
                const int code = 0xFF40 + (c2 - 0x80);
                if (code >= 0xFF41 && code <= 0xFF5A) {
                    out.push_back(static_cast<char>('a' + (code - 0xFF41)));
                    i += 3;
                    continue;
                }
            }
        }
        // copy one UTF-8 code point unchanged
        const int need = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
        for (int n = 0; n < need && i < input.size(); ++n, ++i) out.push_back(input[i]);
    }
    return out;
}

// CJK unigrams and bigrams, plus whitespace-delimited latin tokens.

inline size_t unicodeLength(std::string_view input) {
    size_t n = 0;
    for (size_t i = 0; i < input.size();) {
        const unsigned char c = static_cast<unsigned char>(input[i]);
        const int need = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
        i += static_cast<size_t>(need);
        ++n;
    }
    return n;
}

inline std::vector<std::string> shortTokens(std::string_view normalized) {
    std::vector<std::string> tokens;
    std::string latin;
    std::u32string chars;
    auto flushLatin = [&] {
        if (!latin.empty()) {
            tokens.push_back(latin);
            latin.clear();
        }
    };
    for (size_t i = 0; i < normalized.size();) {
        const unsigned char c = static_cast<unsigned char>(normalized[i]);
        if (c < 0x80) {
            if (std::isalnum(c)) {
                latin.push_back(static_cast<char>(c));
            } else {
                flushLatin();
            }
            ++i;
            continue;
        }
        flushLatin();
        const int need = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
        tokens.emplace_back(normalized.substr(i, static_cast<size_t>(need)));
        i += static_cast<size_t>(need);
    }
    flushLatin();
    // bigrams of adjacent CJK code points (3-byte UTF-8 starting with E)
    std::vector<std::string> cjk;
    for (const auto& t : tokens) {
        if (t.size() == 3 && static_cast<unsigned char>(t[0]) >= 0xE0 && static_cast<unsigned char>(t[0]) < 0xF0) cjk.push_back(t);
    }
    for (size_t i = 0; i + 1 < cjk.size(); ++i) tokens.push_back(cjk[i] + cjk[i + 1]);
    return tokens;
}

}  // namespace montaduo::project
