// Compact BMP CJK (U+4E00..U+9FFF) Pinyin initials and full-pinyin matcher.
#pragma once

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace atrium::index {

inline constexpr wchar_t kCjkBlockBegin = 0x4E00;
inline constexpr wchar_t kCjkBlockEnd = 0x9FFF;

inline bool IsCjkIdeograph(wchar_t ch) { return ch >= kCjkBlockBegin && ch <= kCjkBlockEnd; }

inline bool HasCjkIdeograph(std::wstring_view text) { return std::ranges::any_of(text, IsCjkIdeograph); }

// Returns true when a folded query term is eligible for CJK Pinyin matching (ASCII [a-z0-9], len 2..32, >= 1 letter).
bool IsPinyinSearchTerm(std::wstring_view foldedNeedle);

// Returns the primary tone-stripped lowercase Pinyin syllable (with 'v' for ü) for a BMP CJK ideograph, or empty if unmapped.
std::string_view PrimaryPinyinSyllable(wchar_t ch);

// Matches an ASCII folded query against CJK Pinyin initials and/or full syllables inside origName.
// Returns 0 on no match, or a Pinyin relevance tier score (9000..26500).
int32_t ScorePinyinMatch(std::wstring_view origName, std::wstring_view foldedNeedle);

} // namespace atrium::index
