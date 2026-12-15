#include "query.h"

#include "pinyin_table.h"
#include "query_internal.h"

#include <algorithm>
#include <cmath>

namespace atrium::index {

namespace {

using detail::kMinTypoNeedleLen;
using detail::kScoreExactName;
using detail::kScoreExactStem;
using detail::kScorePrefix;
using detail::kScoreSubstring;
using detail::kScoreTypoExactName;
using detail::kScoreTypoExactStem;
using detail::kScoreTypoPrefix;
using detail::kScoreWordStart;

bool IsWordStartBoundary(std::wstring_view origName, size_t pos)
{
    if (pos == 0 || pos >= origName.size())
        return false;
    const wchar_t prev = origName[pos - 1];
    if (prev == L' ' || prev == L'.' || prev == L'_' || prev == L'-')
        return true;
    const wchar_t cur = origName[pos];
    if (prev >= L'a' && prev <= L'z' && cur >= L'A' && cur <= L'Z')
        return true;
    if (prev >= L'A' && prev <= L'Z' && cur >= L'A' && cur <= L'Z' && pos + 1 < origName.size()) {
        const wchar_t next = origName[pos + 1];
        if (next >= L'a' && next <= L'z')
            return true;
    }
    return false;
}

bool IsWordStartBoundaryAscii(std::string_view origName, size_t pos)
{
    if (pos == 0 || pos >= origName.size())
        return false;
    const char prev = origName[pos - 1];
    if (prev == ' ' || prev == '.' || prev == '_' || prev == '-')
        return true;
    const char cur = origName[pos];
    if (prev >= 'a' && prev <= 'z' && cur >= 'A' && cur <= 'Z')
        return true;
    if (prev >= 'A' && prev <= 'Z' && cur >= 'A' && cur <= 'Z' && pos + 1 < origName.size()) {
        const char next = origName[pos + 1];
        if (next >= 'a' && next <= 'z')
            return true;
    }
    return false;
}

bool MatchWildcardAscii(std::string_view foldedPattern, std::string_view foldedText)
{
    size_t p = 0;
    size_t t = 0;
    size_t starP = std::string_view::npos;
    size_t starT = 0;

    while (t < foldedText.size()) {
        if (p < foldedPattern.size() && (foldedPattern[p] == '?' || foldedPattern[p] == foldedText[t])) {
            ++p;
            ++t;
        } else if (p < foldedPattern.size() && foldedPattern[p] == '*') {
            starP = p++;
            starT = t;
        } else if (starP != std::string_view::npos) {
            p = starP + 1;
            t = ++starT;
        } else {
            return false;
        }
    }
    while (p < foldedPattern.size() && foldedPattern[p] == '*')
        ++p;
    return p == foldedPattern.size();
}

bool MatchesExtensionListUtf8(const FileRecord& rec, std::string_view foldedName, const std::vector<std::string>& extsUtf8)
{
    if ((rec.flags & kFlagFolder) != 0 || rec.extLen == 0 || rec.extLen >= foldedName.size())
        return false;
    const std::string_view fileExt = foldedName.substr(foldedName.size() - rec.extLen);
    return std::ranges::any_of(extsUtf8, [fileExt](const std::string& wanted) { return fileExt == wanted; });
}

int32_t ScoreNameMatchUtf8(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, std::string_view foldedNeedle)
{
    if (foldedNeedle.empty())
        return kScoreSubstring;
    size_t pos = foldedName.find(foldedNeedle);
    if (pos == std::string_view::npos)
        return 0;
    if (pos == 0) {
        if (foldedName.size() == foldedNeedle.size())
            return kScoreExactName;
        if (foldedName[foldedNeedle.size()] == '.' && foldedName.rfind('.') == foldedNeedle.size())
            return kScoreExactStem;
        return kScorePrefix;
    }

    const bool isAscii = (rec.flags & kFlagAscii) != 0;
    const bool foldedSame = (rec.flags & kFlagFoldedSame) != 0;
    const std::string_view origName = foldedSame ? foldedName : store.OrigNameOf(rec);
    const bool sameSize = (origName.size() == foldedName.size());
    while (pos != std::string_view::npos) {
        if (isAscii || sameSize) {
            if (IsWordStartBoundaryAscii(origName, pos))
                return kScoreWordStart;
        } else {
            const char prev = foldedName[pos - 1];
            if (prev == ' ' || prev == '.' || prev == '_' || prev == '-')
                return kScoreWordStart;
        }
        pos = foldedName.find(foldedNeedle, pos + 1);
    }
    return kScoreSubstring;
}

bool MatchTermWildcardUtf8(const QueryTerm& term, std::string_view foldedName, bool nameAscii, std::wstring& scratchWide)
{
    if (term.isAscii && nameAscii)
        return MatchWildcardAscii(term.foldedUtf8, foldedName);
    scratchWide.clear();
    AppendUtf8AsWide(foldedName, nameAscii, scratchWide);
    return MatchWildcardFolded(term.folded, scratchWide);
}

bool PassesTypoPrefix3FilterWide(std::wstring_view name, std::wstring_view foldedNeedle)
{
    if (name.size() < 3 || foldedNeedle.size() < 3)
        return false;
    const wchar_t n0 = FoldChar(name[0]);
    const wchar_t n1 = FoldChar(name[1]);
    const wchar_t n2 = FoldChar(name[2]);
    const wchar_t q0 = foldedNeedle[0];
    const wchar_t q1 = foldedNeedle[1];
    const wchar_t q2 = foldedNeedle[2];
    if (n0 == q0)
        return n1 == q1 || n1 == q2 || n2 == q1 || n2 == q2;
    return (n1 == q1 && n2 == q2) || (n0 == q1 && n1 == q2) || (n1 == q0 && n2 == q1) || (n0 == q1 && n1 == q0 && n2 == q2);
}

bool IsDamerauDistLe1Ascii(std::string_view a, std::string_view b)
{
    const size_t n = a.size();
    const size_t m = b.size();
    if (n > m + 1 || m > n + 1)
        return false;
    size_t i = 0;
    const size_t minLen = std::min(n, m);
    while (i < minLen && a[i] == b[i])
        ++i;
    if (i == minLen)
        return true;
    if (n == m) {
        if (i + 1 < n && a[i] == b[i + 1] && a[i + 1] == b[i])
            return a.substr(i + 2) == b.substr(i + 2);
        return a.substr(i + 1) == b.substr(i + 1);
    }
    if (n == m + 1)
        return a.substr(i + 1) == b.substr(i);
    return a.substr(i) == b.substr(i + 1);
}

bool IsTypoPrefixBoundaryOkAscii(std::string_view foldedName, std::string_view origName, size_t endPos, size_t matchedTail)
{
    if (matchedTail >= 1 || endPos >= foldedName.size())
        return true;
    const char c = foldedName[endPos];
    return c == '.' || c == '-' || c == '_' || c == ' ' || IsWordStartBoundaryAscii(origName, endPos);
}

bool IsDamerauPrefixDistLe1Ascii(std::string_view foldedName, std::string_view origName, std::string_view needle)
{
    const size_t m = needle.size();
    if (m < 5 || foldedName.size() + 1 < m)
        return false;
    size_t i = 0;
    const size_t minLen = std::min(foldedName.size(), m);
    while (i < minLen && foldedName[i] == needle[i])
        ++i;
    if (i == m)
        return true;

    if (i + 1 < foldedName.size() && i + 1 < m && foldedName[i] == needle[i + 1] && foldedName[i + 1] == needle[i]) {
        if (foldedName.substr(i + 2).starts_with(needle.substr(i + 2)))
            return true;
    }
    if (i < foldedName.size()) {
        const std::string_view tail = needle.substr(i + 1);
        if (foldedName.substr(i + 1).starts_with(tail) && IsTypoPrefixBoundaryOkAscii(foldedName, origName, i + 1 + tail.size(), tail.size()))
            return true;
    }
    if (i < foldedName.size()) {
        const std::string_view tail = needle.substr(i);
        if (foldedName.substr(i + 1).starts_with(tail) && IsTypoPrefixBoundaryOkAscii(foldedName, origName, i + 1 + tail.size(), tail.size()))
            return true;
    }
    const std::string_view tail = needle.substr(i + 1);
    return foldedName.substr(i).starts_with(tail) && IsTypoPrefixBoundaryOkAscii(foldedName, origName, i + tail.size(), tail.size());
}

bool IsTypoPrefixBoundaryOkWide(std::wstring_view name, size_t endPos, size_t matchedTail)
{
    if (matchedTail >= 1 || endPos >= name.size())
        return true;
    const wchar_t c = name[endPos];
    return c == L'.' || c == L'-' || c == L'_' || c == L' ' || IsWordStartBoundary(name, endPos);
}

bool IsDamerauPrefixDistLe1Wide(std::wstring_view name, std::wstring_view needle)
{
    const size_t m = needle.size();
    if (m < 5 || name.size() + 1 < m)
        return false;
    size_t i = 0;
    const size_t minLen = std::min(name.size(), m);
    while (i < minLen && FoldChar(name[i]) == needle[i])
        ++i;
    if (i == m)
        return true;

    if (i + 1 < name.size() && i + 1 < m && FoldChar(name[i]) == needle[i + 1] && FoldChar(name[i + 1]) == needle[i]) {
        if (StartsWithFolded(name.substr(i + 2), needle.substr(i + 2)))
            return true;
    }
    if (i < name.size()) {
        const std::wstring_view tail = needle.substr(i + 1);
        if (StartsWithFolded(name.substr(i + 1), tail) && IsTypoPrefixBoundaryOkWide(name, i + 1 + tail.size(), tail.size()))
            return true;
    }
    if (i < name.size()) {
        const std::wstring_view tail = needle.substr(i);
        if (StartsWithFolded(name.substr(i + 1), tail) && IsTypoPrefixBoundaryOkWide(name, i + 1 + tail.size(), tail.size()))
            return true;
    }
    const std::wstring_view tail = needle.substr(i + 1);
    return StartsWithFolded(name.substr(i), tail) && IsTypoPrefixBoundaryOkWide(name, i + tail.size(), tail.size());
}

int32_t ScoreTypoNameMatchUtf8(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const QueryTerm& term, std::wstring& scratchWide)
{
    if (term.isAscii && (rec.flags & kFlagAscii) != 0) {
        const std::string_view needle = term.foldedUtf8;
        if (foldedName.size() < 3 || needle.size() < kMinTypoNeedleLen || foldedName.size() + 1 < needle.size())
            return 0;
        const char n0 = foldedName[0];
        const char n1 = foldedName[1];
        const char n2 = foldedName[2];
        const char q0 = needle[0];
        const char q1 = needle[1];
        const char q2 = needle[2];
        const bool prefixOk = (n0 == q0) ? (n1 == q1 || n1 == q2 || n2 == q1 || n2 == q2) :
                                           ((n1 == q1 && n2 == q2) || (n0 == q1 && n1 == q2) || (n1 == q0 && n2 == q1) || (n0 == q1 && n1 == q0 && n2 == q2));
        if (!prefixOk)
            return 0;
        if (IsDamerauDistLe1Ascii(foldedName, needle))
            return kScoreTypoExactName;
        if ((rec.flags & kFlagFolder) == 0 && rec.extLen > 0 && static_cast<size_t>(rec.extLen) + 1 < foldedName.size()) {
            const std::string_view stem = foldedName.substr(0, foldedName.size() - rec.extLen - 1);
            if (IsDamerauDistLe1Ascii(stem, needle))
                return kScoreTypoExactStem;
        }
        const std::string_view origName = (rec.flags & kFlagFoldedSame) != 0 ? foldedName : store.OrigNameOf(rec);
        if (IsDamerauPrefixDistLe1Ascii(foldedName, origName, needle))
            return kScoreTypoPrefix;
        return 0;
    }

    if (term.folded.size() < kMinTypoNeedleLen)
        return 0;
    scratchWide.clear();
    AppendUtf8AsWide(store.OrigNameOf(rec), (rec.flags & kFlagAscii) != 0, scratchWide);
    if (scratchWide.size() + 1 < term.folded.size() || !PassesTypoPrefix3FilterWide(scratchWide, term.folded))
        return 0;
    if (IsDamerauDistanceAtMostOne(scratchWide, term.folded))
        return kScoreTypoExactName;
    if ((rec.flags & kFlagFolder) == 0) {
        const size_t dot = scratchWide.rfind(L'.');
        if (dot != std::wstring::npos && dot > 0) {
            if (IsDamerauDistanceAtMostOne(std::wstring_view(scratchWide).substr(0, dot), term.folded))
                return kScoreTypoExactStem;
        }
    }
    if (IsDamerauPrefixDistLe1Wide(scratchWide, term.folded))
        return kScoreTypoPrefix;
    return 0;
}

bool TermAppliesToKind(TermKindScope scope, bool isFolder)
{
    return (scope != TermKindScope::FoldersOnly || isFolder) && (scope != TermKindScope::FilesOnly || !isFolder);
}

bool MatchesAllExtTerms(const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, bool isFolder)
{
    return std::ranges::all_of(query.terms, [&rec, foldedName, isFolder](const QueryTerm& term) {
        if (term.matchPath || !term.isExt || !TermAppliesToKind(term.kindScope, isFolder))
            return true;
        return MatchesExtensionListUtf8(rec, foldedName, term.extensionsUtf8) != term.negated;
    });
}

int32_t ScorePositiveTermTypo(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const QueryTerm& term, bool allowExactFallback,
                              detail::ThreadScanState& state)
{
    int32_t tier = ScoreTypoNameMatchUtf8(store, rec, foldedName, term, state.scratchWideName);
    if (tier != 0 || (!allowExactFallback && term.folded.size() >= kMinTypoNeedleLen))
        return tier;
    tier = ScoreNameMatchUtf8(store, rec, foldedName, term.foldedUtf8);
    if (tier == 0 && term.allowPinyin && (rec.flags & kFlagHasCjk) != 0) {
        state.scratchWideName.clear();
        AppendUtf8AsWide(foldedName, false, state.scratchWideName);
        tier = ScorePinyinMatch(state.scratchWideName, term.folded);
    }
    return tier;
}

} // namespace

namespace detail {

bool EvaluateNonPathTerms(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, ThreadScanState& state,
                          int32_t& nameTierScoreOut)
{
    int64_t positiveSum = 0;
    int32_t positiveCount = 0;
    const bool isFolder = (rec.flags & kFlagFolder) != 0;
    const bool nameAscii = (rec.flags & kFlagAscii) != 0;

    for (const QueryTerm& term : query.terms) {
        if (term.matchPath || !TermAppliesToKind(term.kindScope, isFolder))
            continue;
        if (term.isExt) {
            if (MatchesExtensionListUtf8(rec, foldedName, term.extensionsUtf8) == term.negated)
                return false;
            continue;
        }
        if (term.hasWildcard) {
            if (MatchTermWildcardUtf8(term, foldedName, nameAscii, state.scratchWideName) == term.negated)
                return false;
            if (!term.negated) {
                positiveSum += kScoreSubstring;
                ++positiveCount;
            }
            continue;
        }
        if (term.negated) {
            if (foldedName.find(term.foldedUtf8) != std::string_view::npos)
                return false;
            continue;
        }
        int32_t tier = ScoreNameMatchUtf8(store, rec, foldedName, term.foldedUtf8);
        if (tier == 0 && term.allowPinyin && (rec.flags & kFlagHasCjk) != 0) {
            state.scratchWideName.clear();
            AppendUtf8AsWide(foldedName, false, state.scratchWideName);
            tier = ScorePinyinMatch(state.scratchWideName, term.folded);
        }
        if (tier == 0)
            return false;
        positiveSum += tier;
        ++positiveCount;
    }

    nameTierScoreOut = positiveCount > 0 ? static_cast<int32_t>(positiveSum / positiveCount) : kScoreSubstring;
    return true;
}

bool EvaluatePathTerms(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, ThreadScanState& state)
{
    auto it = state.dirPathUtf8Map.find(rec.parentIndex);
    if (it == state.dirPathUtf8Map.end()) {
        std::string foldedDir;
        if (!store.BuildFoldedDirectoryPathUtf8ByIndexInto(rec.parentIndex, foldedDir))
            return false;
        if (state.dirPathUtf8Map.size() >= 65536)
            state.dirPathUtf8Map.clear();
        it = state.dirPathUtf8Map.emplace(rec.parentIndex, std::move(foldedDir)).first;
    }

    state.scratchFoldedPathUtf8.assign(it->second);
    state.scratchFoldedPathUtf8.push_back('\\');
    state.scratchFoldedPathUtf8.append(foldedName);
    const bool isFolder = (rec.flags & kFlagFolder) != 0;
    const bool pathAscii = (rec.flags & kFlagAscii) != 0 && IsAsciiUtf8(it->second);

    return std::ranges::all_of(query.terms, [&state, isFolder, pathAscii](const QueryTerm& term) {
        if (!term.matchPath || !TermAppliesToKind(term.kindScope, isFolder))
            return true;
        const bool matched = term.hasWildcard ? MatchTermWildcardUtf8(term, state.scratchFoldedPathUtf8, pathAscii, state.scratchWideName) :
                                                (state.scratchFoldedPathUtf8.find(term.foldedUtf8) != std::string::npos);
        return matched != term.negated;
    });
}

int32_t ComputeRecordFrecencyBonus(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const PreparedContext& ctx,
                                   ThreadScanState& state)
{
    if (ctx.frecency == nullptr || !ctx.frecency->MightMatchLeaf(foldedName))
        return 0;
    auto it = state.dirPathUtf8Map.find(rec.parentIndex);
    if (it == state.dirPathUtf8Map.end()) {
        std::string foldedDir;
        if (!store.BuildFoldedDirectoryPathUtf8ByIndexInto(rec.parentIndex, foldedDir))
            return 0;
        if (state.dirPathUtf8Map.size() >= 65536)
            state.dirPathUtf8Map.clear();
        it = state.dirPathUtf8Map.emplace(rec.parentIndex, std::move(foldedDir)).first;
    }
    state.scratchFoldedPathUtf8.assign(it->second);
    state.scratchFoldedPathUtf8.push_back('\\');
    state.scratchFoldedPathUtf8.append(foldedName);
    return ctx.frecency->BonusForFoldedPath(state.scratchFoldedPathUtf8, ctx.nowFileTime);
}

int32_t ComputeRecordScore(const FileRecord& rec, std::string_view foldedName, uint64_t lastWrite, int32_t nameTierScore, uint16_t pathFlags,
                           uint32_t fullPathLen, const PreparedContext& ctx)
{
    int32_t score = nameTierScore;
    if ((pathFlags & kDirFlagNoise) != 0)
        score -= kPenaltyNoisePath;
    else if ((pathFlags & kDirFlagModerateNoise) != 0)
        score -= kPenaltyModerateNoisePath;
    else if ((pathFlags & kDirFlagUserPrimary) != 0)
        score += kBoostUserFolderPrimary;
    else if ((pathFlags & kDirFlagUserGeneral) != 0)
        score += kBoostUserFolderGeneral;

    if (!ctx.exemptBuildPenalty && (rec.flags & kFlagBuildExt) != 0)
        score -= kPenaltyBuildExt;
    if ((rec.flags & kFlagFolder) == 0 && rec.extLen > 0 && rec.extLen < foldedName.size()) {
        if (rec.extLen == 2 && !ctx.exemptPfPenalty && foldedName.substr(foldedName.size() - 2) == "pf") {
            score -= kPenaltyNoiseExt;
        } else if (rec.extLen == 3) {
            const std::string_view ext = foldedName.substr(foldedName.size() - 3);
            if ((!ctx.exemptMuiPenalty && ext == "mui") || (!ctx.exemptLnkPenalty && (pathFlags & kDirFlagAllowLnk) == 0 && ext == "lnk"))
                score -= kPenaltyNoiseExt;
        }
    }
    if ((rec.flags & (kFlagHidden | kFlagSystem)) != 0)
        score -= kPenaltyHiddenSystem;

    score += ComputeRecencyBonus(lastWrite, ctx.nowFileTime);
    score -= static_cast<int32_t>(std::min<uint32_t>(fullPathLen, 500u) * 4u);
    return score;
}

bool PassesHoistedTypoPrefilterAscii(std::string_view foldedName, const TypoScanPlan& plan)
{
    if (foldedName.size() < 3)
        return false;
    const char n0 = foldedName[0];
    const char n1 = foldedName[1];
    if (n0 != plan.q0 && n0 != plan.q1 && n1 != plan.q0 && n1 != plan.q1)
        return false;
    const char n2 = foldedName[2];
    if (n0 == plan.q0)
        return n1 == plan.q1 || n1 == plan.q2 || n2 == plan.q1 || n2 == plan.q2;
    return (n1 == plan.q1 && n2 == plan.q2) || (n0 == plan.q1 && n1 == plan.q2) || (n1 == plan.q0 && n2 == plan.q1) ||
           (n0 == plan.q1 && n1 == plan.q0 && n2 == plan.q2);
}

bool EvaluateNonPathTermsTypo(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, bool allowExactFallback,
                              ThreadScanState& state, int32_t& nameTierScoreOut)
{
    const bool isFolder = (rec.flags & kFlagFolder) != 0;
    if (!MatchesAllExtTerms(rec, foldedName, query, isFolder))
        return false;

    const bool nameAscii = (rec.flags & kFlagAscii) != 0;
    int64_t positiveSum = 0;
    int32_t positiveCount = 0;
    for (const QueryTerm& term : query.terms) {
        if (term.matchPath || term.isExt || !TermAppliesToKind(term.kindScope, isFolder))
            continue;
        if (term.hasWildcard) {
            if (MatchTermWildcardUtf8(term, foldedName, nameAscii, state.scratchWideName) == term.negated)
                return false;
            if (!term.negated) {
                positiveSum += kScoreSubstring;
                ++positiveCount;
            }
            continue;
        }
        if (term.negated) {
            if (foldedName.find(term.foldedUtf8) != std::string_view::npos)
                return false;
            continue;
        }
        const int32_t tier = ScorePositiveTermTypo(store, rec, foldedName, term, allowExactFallback, state);
        if (tier == 0)
            return false;
        positiveSum += tier;
        ++positiveCount;
    }

    nameTierScoreOut = positiveCount > 0 ? static_cast<int32_t>(positiveSum / positiveCount) : kScoreSubstring;
    return true;
}

} // namespace detail

bool MatchWildcardFolded(std::wstring_view foldedPattern, std::wstring_view origText)
{
    size_t p = 0;
    size_t t = 0;
    size_t starP = std::wstring_view::npos;
    size_t starT = 0;

    while (t < origText.size()) {
        if (p < foldedPattern.size() && (foldedPattern[p] == L'?' || foldedPattern[p] == FoldChar(origText[t]))) {
            ++p;
            ++t;
        } else if (p < foldedPattern.size() && foldedPattern[p] == L'*') {
            starP = p++;
            starT = t;
        } else if (starP != std::wstring_view::npos) {
            p = starP + 1;
            t = ++starT;
        } else {
            return false;
        }
    }
    while (p < foldedPattern.size() && foldedPattern[p] == L'*')
        ++p;
    return p == foldedPattern.size();
}

int32_t ComputeRecencyBonus(uint64_t lastWriteFileTime, uint64_t nowFileTime)
{
    if (lastWriteFileTime == 0 || nowFileTime == 0)
        return 0;
    if (lastWriteFileTime >= nowFileTime)
        return 3000;
    const double diffSeconds = static_cast<double>(nowFileTime - lastWriteFileTime) / 10000000.0;
    const double ageDays = diffSeconds / 86400.0;
    return static_cast<int32_t>(3000.0 / (1.0 + std::log2(1.0 + ageDays)));
}

int32_t ScoreNameMatch(std::wstring_view origName, std::wstring_view foldedNeedle)
{
    if (foldedNeedle.empty())
        return kScoreSubstring;
    size_t pos = FindFolded(origName, foldedNeedle, 0);
    if (pos == std::wstring_view::npos)
        return 0;
    if (pos == 0) {
        if (origName.size() == foldedNeedle.size())
            return kScoreExactName;
        if (origName[foldedNeedle.size()] == L'.' && origName.rfind(L'.') == foldedNeedle.size())
            return kScoreExactStem;
        return kScorePrefix;
    }
    while (pos != std::wstring_view::npos) {
        if (IsWordStartBoundary(origName, pos))
            return kScoreWordStart;
        pos = FindFolded(origName, foldedNeedle, pos + 1);
    }
    return kScoreSubstring;
}

bool IsDamerauDistanceAtMostOne(std::wstring_view origText, std::wstring_view foldedTarget)
{
    const size_t n = origText.size();
    const size_t m = foldedTarget.size();
    if (n > m + 1 || m > n + 1)
        return false;
    size_t i = 0;
    const size_t minLen = std::min(n, m);
    while (i < minLen && FoldChar(origText[i]) == foldedTarget[i])
        ++i;
    if (i == minLen)
        return true;
    if (n == m) {
        if (i + 1 < n && FoldChar(origText[i]) == foldedTarget[i + 1] && FoldChar(origText[i + 1]) == foldedTarget[i])
            return EqualsFolded(origText.substr(i + 2), foldedTarget.substr(i + 2));
        return EqualsFolded(origText.substr(i + 1), foldedTarget.substr(i + 1));
    }
    if (n == m + 1)
        return EqualsFolded(origText.substr(i + 1), foldedTarget.substr(i));
    return EqualsFolded(origText.substr(i), foldedTarget.substr(i + 1));
}

} // namespace atrium::index
