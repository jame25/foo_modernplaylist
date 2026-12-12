#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace modern_playlist {

inline constexpr char default_chinese_tag_fields[] = "title,artist,album,album artist,genre,copyright";

// Parse a comma- or semicolon-separated list of metadata field names, trimming
// whitespace and removing case-insensitive duplicates while keeping order.
inline std::vector<std::string> parse_tag_field_list(const std::string& raw) {
    std::vector<std::string> result;
    std::vector<std::string> seen;
    auto push = [&](size_t begin, size_t end) {
        while (begin < end && std::isspace(static_cast<unsigned char>(raw[begin]))) ++begin;
        while (end > begin && std::isspace(static_cast<unsigned char>(raw[end - 1]))) --end;
        if (begin >= end) return;
        std::string field = raw.substr(begin, end - begin);
        std::string lower = field;
        for (char& ch : lower) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (std::find(seen.begin(), seen.end(), lower) == seen.end()) {
            seen.push_back(std::move(lower));
            result.push_back(std::move(field));
        }
    };
    size_t start = 0;
    for (size_t i = 0; i <= raw.size(); ++i) {
        if (i == raw.size() || raw[i] == ',' || raw[i] == ';' || raw[i] == '\r' || raw[i] == '\n') {
            push(start, i);
            start = i + 1;
        }
    }
    return result;
}

// Language filter to avoid touching non-Chinese tags (pure Latin/Cyrillic/etc.,
// Japanese text containing Hiragana/Katakana, or Korean text containing Hangul).
// Returns true only when the string contains at least one CJK Unified Ideograph
// and contains neither Japanese Kana nor Korean Hangul.
inline bool should_convert_chinese_text(const std::wstring& text) {
    bool has_cjk = false;
    for (size_t i = 0; i < text.size(); ++i) {
        uint32_t cp = static_cast<uint32_t>(text[i]);
        if (cp >= 0xD800U && cp <= 0xDBFFU && i + 1 < text.size()) {
            const uint32_t low = static_cast<uint32_t>(text[i + 1]);
            if (low >= 0xDC00U && low <= 0xDFFFU) {
                cp = 0x10000U + (((cp - 0xD800U) << 10) | (low - 0xDC00U));
                ++i;
            }
        }
        // Japanese Hiragana / Katakana / Katakana Phonetic Extensions / Halfwidth Katakana.
        if ((cp >= 0x3040U && cp <= 0x30FFU) || (cp >= 0x31F0U && cp <= 0x31FFU) ||
            (cp >= 0xFF65U && cp <= 0xFF9FU))
            return false;
        // Korean Hangul Syllables / Jamo / Compatibility Jamo.
        if ((cp >= 0xAC00U && cp <= 0xD7AFU) || (cp >= 0x1100U && cp <= 0x11FFU) ||
            (cp >= 0x3130U && cp <= 0x318FU))
            return false;
        // CJK Unified Ideographs (BMP, Ext A, Compatibility, Ext B..F).
        if ((cp >= 0x4E00U && cp <= 0x9FFFU) || (cp >= 0x3400U && cp <= 0x4DBFU) ||
            (cp >= 0xF900U && cp <= 0xFAFFU) || (cp >= 0x20000U && cp <= 0x2FA1FU))
            has_cjk = true;
    }
    return has_cjk;
}

#ifdef _WIN32
// Maps Simplified <-> Traditional Chinese using Win32 LCMapStringEx with zh-CN
// (matching JSplitter / Spider Monkey Panel utils.MapString with LCID 0x0804).
inline std::wstring map_chinese_string(const std::wstring& input, bool to_traditional) {
    if (input.empty()) return input;
    const DWORD flags = to_traditional ? LCMAP_TRADITIONAL_CHINESE : LCMAP_SIMPLIFIED_CHINESE;
    const int needed = LCMapStringEx(L"zh-CN", flags, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr, 0);
    if (needed <= 0) return input;
    std::wstring output(static_cast<size_t>(needed), L'\0');
    const int written = LCMapStringEx(L"zh-CN", flags, input.data(), static_cast<int>(input.size()), output.data(), needed, nullptr, nullptr, 0);
    if (written <= 0) return input;
    output.resize(static_cast<size_t>(written));
    return output;
}
#endif

} // namespace modern_playlist
