// Everything-subset query parser, multi-threaded matcher, privacy filter, and Spotlight ranker.
#pragma once

#include "frecency_store.h"
#include "volume_store.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace atrium::index {

enum class TermKindScope : uint8_t { Any, FoldersOnly, FilesOnly };

enum class QuerySortMode : uint8_t { Relevance = 0, NewestFirst = 1 };

struct SizeFilter {
    uint64_t minBytes = 0;
    uint64_t maxBytes = 0xFFFFFFFFFFFFFFFFULL;
    bool hasMin = false;
    bool hasMax = false;
    bool negated = false;
};

enum class DateFilterKind : uint8_t {
    AbsoluteRange, // [minFileTime, maxFileTime] directly in UTC FILETIME
    Today,
    Yesterday,
    ThisWeek,
    ThisMonth,
    ThisYear,
    WithinDuration, // lastWrite >= nowFileTime - durationTicks
    OlderThan,      // lastWrite < nowFileTime - durationTicks
};

struct DateFilter {
    DateFilterKind kind = DateFilterKind::AbsoluteRange;
    uint64_t minFileTime = 0;
    uint64_t maxFileTime = 0xFFFFFFFFFFFFFFFFULL;
    uint64_t durationTicks = 0;
    bool hasMin = false;
    bool hasMax = false;
    bool negated = false;
};

struct QueryTerm {
    std::wstring folded;
    std::string foldedUtf8;
    bool isAscii = true;
    bool negated = false;
    bool matchPath = false;
    bool hasWildcard = false;
    bool isExt = false;
    bool allowPinyin = false;
    TermKindScope kindScope = TermKindScope::Any;
    std::vector<std::wstring> extensions;    // folded UTF-16 extensions without leading '.'
    std::vector<std::string> extensionsUtf8; // folded UTF-8 extensions without leading '.'
};

struct ParsedQuery {
    std::vector<QueryTerm> terms;
    std::vector<SizeFilter> sizeFilters;
    std::vector<DateFilter> dateFilters;
    bool allowFiles = true;
    bool allowFolders = true;
    bool hasPathTerms = false;
    bool empty = true;
};

struct QueryContext {
    std::wstring userProfileDir;  // e.g. L"C:\\Users\\Alice" (boosted subfolders)
    std::wstring profilesRootDir; // e.g. L"C:\\Users" (other user folders dropped when enforcePrivacy)
    std::wstring clientSid;       // e.g. L"S-1-5-21-..." (per-user frecency isolation)
    std::shared_ptr<const FrecencySnapshot> frecency;
    bool enforcePrivacy = true;
    uint64_t nowFileTime = 0;     // 0 = query current UTC system time
    size_t maxResults = 200;
    size_t maxThreads = 0;        // 0 = auto (up to 16)
    QuerySortMode sortMode = QuerySortMode::Relevance;
};

struct SearchHit {
    std::wstring path;
    uint64_t frn = 0;
    uint64_t size = 0;
    uint64_t lastWrite = 0;
    uint32_t volumeIndex = 0;
    int32_t score = 0;
    bool folder = false;
    bool hasMetadata = false;
};

struct SearchResult {
    uint64_t totalMatches = 0;
    std::vector<SearchHit> items;
};

ParsedQuery ParseQuery(std::wstring_view raw);
bool IsBroadQuery(const ParsedQuery& query);
size_t RecommendedCandidatePool(const ParsedQuery& query, size_t maxResults);
bool MatchWildcardFolded(std::wstring_view foldedPattern, std::wstring_view origText);
int32_t ComputeRecencyBonus(uint64_t lastWriteFileTime, uint64_t nowFileTime);
int32_t ScoreNameMatch(std::wstring_view origName, std::wstring_view foldedNeedle);
bool IsDamerauDistanceAtMostOne(std::wstring_view origText, std::wstring_view foldedTarget);
bool IsPathBlockedForPrivacy(std::wstring_view foldedPath, std::wstring_view foldedUserProfile, std::wstring_view foldedProfilesRoot);
bool IsNoisePath(std::wstring_view foldedPath);

// Diagnostic counter: total worker threads ever spawned by the persistent query pool.
size_t QueryWorkerPoolSpawnCount();

// Executes a query over one or more immutable VolumeStore snapshots (caller holds shared locks).
SearchResult ExecuteQuery(const std::vector<const VolumeStore*>& stores, const ParsedQuery& query, const QueryContext& context);
SearchResult ExecuteQuery(const VolumeStore& store, std::wstring_view rawQuery, const QueryContext& context = {});

} // namespace atrium::index
