// Internal query planner, matcher, and ranking shared definitions across query_plan.cpp, query_match.cpp, and query.cpp.
#pragma once

#include "query.h"
#include "query_filters.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace atrium::index::detail {

inline constexpr int32_t kScoreExactName = 40000;
inline constexpr int32_t kScoreExactStem = 36000;
inline constexpr int32_t kScorePrefix = 28000;
inline constexpr int32_t kScoreWordStart = 20000;
inline constexpr int32_t kScoreSubstring = 10000;
inline constexpr int32_t kScoreTypoExactName = 18000;
inline constexpr int32_t kScoreTypoExactStem = 16000;
inline constexpr int32_t kScoreTypoPrefix = 12000;
inline constexpr size_t kTypoFallbackTriggerMaxHits = 5;
inline constexpr size_t kMinTypoNeedleLen = 4;
inline constexpr int32_t kBoostUserFolderPrimary = 6000;
inline constexpr int32_t kBoostUserFolderGeneral = 1500;
inline constexpr int32_t kPenaltyNoisePath = 25000;
inline constexpr int32_t kPenaltyModerateNoisePath = 12000;
inline constexpr int32_t kPenaltyBuildExt = 18000;
inline constexpr int32_t kPenaltyNoiseExt = 18000;
inline constexpr int32_t kPenaltyHiddenSystem = 500;

inline constexpr uint16_t kDirFlagReachable = 1u << 0;
inline constexpr uint16_t kDirFlagNoise = 1u << 1;
inline constexpr uint16_t kDirFlagBlocked = 1u << 2;
inline constexpr uint16_t kDirFlagUserPrimary = 1u << 3;
inline constexpr uint16_t kDirFlagUserGeneral = 1u << 4;
inline constexpr uint16_t kDirFlagIsRoot = 1u << 5;
inline constexpr uint16_t kDirFlagIsProfilesRoot = 1u << 6;
inline constexpr uint16_t kDirFlagIsUserProfile = 1u << 7;
inline constexpr uint16_t kDirFlagModerateNoise = 1u << 8;
inline constexpr uint16_t kDirFlagAllowLnk = 1u << 9;

inline constexpr size_t kDirCacheSlots = 4096;

struct PreparedContext {
    std::wstring foldedUserProfile;
    std::wstring foldedProfilesRoot;
    std::array<std::wstring, 6> boostedRoots;
    std::vector<ResolvedDateFilter> resolvedDateFilters;
    const FrecencySnapshot* frecency = nullptr;
    uint64_t nowFileTime = 0;
    size_t maxResults = 200;
    QuerySortMode sortMode = QuerySortMode::Relevance;
    bool enforcePrivacy = true;
    bool isBroadQuery = false;
    bool exemptBuildPenalty = false;
    bool exemptPfPenalty = false;
    bool exemptMuiPenalty = false;
    bool exemptLnkPenalty = false;
};

struct DirCacheEntry {
    uint32_t parentIndex = kInvalidRecordIndex;
    uint32_t epoch = 0;
    uint32_t pathLen = 0;
    uint16_t flags = 0;
};

struct RawCandidate {
    uint32_t volumeIndex = 0;
    uint32_t recordIndex = 0;
    uint64_t lastWrite = 0;
    uint32_t pathLen = 0;
    int32_t score = 0;
    bool userPrimary = false;
};

enum class CandidateOrder : uint8_t { Relevance, BroadUserPrimary, NewestFirst };

struct ThreadScanState {
    uint32_t cachedVolumeIndex = 0xFFFFFFFFu;
    uint32_t dirCacheEpoch = 1;
    std::array<DirCacheEntry, kDirCacheSlots> dirCache{};
    std::unordered_map<uint32_t, std::string> dirPathUtf8Map;
    std::wstring scratchOrig;
    std::wstring scratchFolded;
    std::wstring scratchWideName;
    std::string scratchFoldedPathUtf8;
    std::vector<RawCandidate> heap;
    uint64_t totalMatches = 0;

    void AdvanceEpoch()
    {
        if (++dirCacheEpoch == 0) {
            dirCache.fill({});
            dirCacheEpoch = 1;
        }
        if (!dirPathUtf8Map.empty())
            dirPathUtf8Map.clear();
    }

    void ResetForQuery()
    {
        cachedVolumeIndex = 0xFFFFFFFFu;
        heap.clear();
        totalMatches = 0;
        AdvanceEpoch();
    }

    void SwitchVolume(uint32_t volumeIndex)
    {
        if (cachedVolumeIndex != volumeIndex) {
            cachedVolumeIndex = volumeIndex;
            AdvanceEpoch();
        }
    }
};

struct TypoScanPlan {
    size_t minRequiredNameBytes = 0;
    uint32_t requiredExtLenMask = 0;
    const QueryTerm* primaryTypoTerm = nullptr;
    char q0 = 0;
    char q1 = 0;
    char q2 = 0;
    bool asciiPrimary = false;
    bool allowExactFallback = false;
};

PreparedContext PrepareContext(const QueryContext& ctx, const ParsedQuery& query);
uint16_t ClassifyFoldedDirPath(std::wstring_view foldedDir, const PreparedContext& ctx);
uint16_t RefineFlagsForChild(const VolumeStore& store, uint32_t parentIndex, uint16_t dirFlags, std::string_view foldedChildName, bool childAscii,
                             bool isFolder, const PreparedContext& ctx, std::wstring& scratchOrig, std::wstring& scratchFolded);
bool BuildTypoScanPlan(const ParsedQuery& query, TypoScanPlan& out);

bool EvaluateNonPathTerms(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, ThreadScanState& state,
                          int32_t& nameTierScoreOut);
bool EvaluatePathTerms(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, ThreadScanState& state);
int32_t ComputeRecordFrecencyBonus(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const PreparedContext& ctx,
                                   ThreadScanState& state);
int32_t ComputeRecordScore(const FileRecord& rec, std::string_view foldedName, uint64_t lastWrite, int32_t nameTierScore, uint16_t pathFlags,
                           uint32_t fullPathLen, const PreparedContext& ctx);
bool PassesHoistedTypoPrefilterAscii(std::string_view foldedName, const TypoScanPlan& plan);
bool EvaluateNonPathTermsTypo(const VolumeStore& store, const FileRecord& rec, std::string_view foldedName, const ParsedQuery& query, bool allowExactFallback,
                              ThreadScanState& state, int32_t& nameTierScoreOut);

} // namespace atrium::index::detail
