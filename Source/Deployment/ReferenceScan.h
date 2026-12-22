#pragma once

#include <cstddef>
#include <functional>
#include <set>
#include <string>

namespace ce::deployment
{
// The export's reference scanner (docs/EXPORT_DEPENDENCY_RESOLUTION.md). Plain text in, references out, no project access, so
// its rules are tested on their own (tests/ReferenceScanSmoke.cpp).
//
//  - `asset:<32 hex>` with an optional `@<version number>` is a catalog reference. The exact text is reported.
//  - Every other run of letters, digits, '_' and '-' of 3..96 characters is a candidate name, reported lowercased, for the
//    caller to look up among the project's object definition and material names.
inline bool IsHexDigit(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
inline bool IsNameCharacter(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-'; }

inline void ScanReferences(const std::string& text, std::set<std::string>& assetReferences,
                           const std::function<void(const std::string&)>& name)
{
    const auto length = text.size();
    for (auto at = text.find("asset:"); at != std::string::npos; at = text.find("asset:", at + 6)) {
        auto j = at + 6;
        std::size_t digits = 0;
        while (j < length && digits < 32 && IsHexDigit(text[j])) { ++j; ++digits; }
        if (digits != 32 || (j < length && IsHexDigit(text[j]))) continue; // not an id: too short, or longer than one
        auto end = j;
        if (end < length && text[end] == '@') {
            auto k = end + 1;
            while (k < length && text[k] >= '0' && text[k] <= '9') ++k;
            if (k > end + 1) end = k;
        }
        assetReferences.insert(text.substr(at, end - at));
    }
    if (!name) return;
    for (std::size_t i = 0; i < length;) {
        if (!IsNameCharacter(text[i])) { ++i; continue; }
        auto j = i;
        while (j < length && IsNameCharacter(text[j])) ++j;
        if (j - i >= 3 && j - i <= 96) {
            std::string token = text.substr(i, j - i);
            for (auto& c : token) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            name(token);
        }
        i = j;
    }
}
}
