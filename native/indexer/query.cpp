#include "query.h"

#include "query_internal.h"
#include "query_pool.h"

#include <windows.h>

#include <algorithm>

namespace atrium::index {

namespace {

using detail::CandidateOrder;
using detail::ClassifyFoldedDirPath;
using detail::ComputeRecordFrecencyBonus;
using detail::ComputeRecordScore;
using detail::DirCacheEntry;
using detail::EvaluateNonPathTerms;
using detail::EvaluateNonPathTermsTypo;
using detail::EvaluatePathTerms;
using detail::kDirCacheSlots;
using detail::kDirFlagBlocked;
using detail::kDirFlagIsRoot;
using detail::kDirFlagModerateNoise;
using detail::kDirFlagNoise;
using detail::kDirFlagReachable;
using detail::kDirFlagUserPrimary;
using detail::kScoreSubstring;
using detail::kTypoFallbackTriggerMaxHits;
using detail::PassesHoistedTypoPrefilterAscii;
using detail::PrepareContext;
using detail::PreparedContext;
using detail::RawCandidate;
using detail::RefineFlagsForChild;
using detail::ThreadScanState;
using detail::TypoScanPlan;

constexpr size_t kParallelThreshold = 32768;

bool CandidateBetter(const RawCandidate& a, const RawCandidate& b)
{
    if (a.score != b.score)
        return a.score > b.score;
    if (a.lastWrite != b.lastWrite)
        return a.lastWrite > b.lastWrite;
    if (a.pathLen != b.pathLen)
        return a.pathLen < b.pathLen;
    if (a.volumeIndex != b.volumeIndex)
        return a.volumeIndex < b.volumeIndex;
    return a.recordIndex < b.recordIndex;
}

bool CandidateBetterBroad(const RawCandidate& a, const RawCandidate& b)
{
    if (a.userPrimary != b.userPrimary)
        return a.userPrimary;
    return CandidateBetter(a, b);
}

bool CandidateBetterNewest(const RawCandidate& a, const RawCandidate& b)
{
    if (a.lastWrite != b.lastWrite)
        return a.lastWrite > b.lastWrite;
    return CandidateBetter(a, b);
}

CandidateOrder ResolveCandidateOrder(const PreparedContext& ctx)
{
    if (ctx.sortMode == QuerySortMode::NewestFirst)
        return CandidateOrder::NewestFirst;
    return ctx.isBroadQuery ? CandidateOrder::BroadUserPrimary : CandidateOrder::Relevance;
}

auto CandidateComparator(CandidateOrder order)
{
    if (order == CandidateOrder::NewestFirst)
        return CandidateBetterNewest;
    return order == CandidateOrder::BroadUserPrimary ? CandidateBetterBroad : CandidateBetter;
}

bool HitBetter(const SearchHit& a, const SearchHit& b)
{
    if (a.score != b.score)
        return a.score > b.score;
    if (a.lastWrite != b.lastWrite)
        return a.lastWrite > b.lastWrite;
    if (a.path.size() != b.path.size())
        return a.path.size() < b.path.size();
    return CompareStringOrdinal(a.path.data(), static_cast<int>(a.path.size()), b.path.data(), static_cast<int>(b.path.size()), TRUE) == CSTR_LESS_THAN;
}

bool HitBetterNewest(const SearchHit& a, const SearchHit& b)
{
    if (a.lastWrite != b.lastWrite)
        return a.lastWrite > b.lastWrite;
    return HitBetter(a, b);
}

uint64_t RecordLastWrite(const VolumeStore& store, const FileRecord& rec, uint32_t idx)
{
    if ((rec.flags & kFlagHasMetadata) != 0) {
        FileMetadata meta{};
        if (store.GetMetadataAt(idx, meta))
            return meta.lastWrite;
    }
    return store.MtimeFileTimeAt(idx);
}

DirCacheEntry LookupDirInfo(const VolumeStore& store, uint32_t parentIndex, const PreparedContext& ctx, ThreadScanState& state)
{
    if (parentIndex == kInvalidRecordIndex)
        return DirCacheEntry{};
    const size_t slot = static_cast<size_t>((parentIndex ^ (parentIndex >> 12u)) & (kDirCacheSlots - 1u));
    DirCacheEntry& cached = state.dirCache[slot];
    if (cached.epoch == state.dirCacheEpoch && cached.parentIndex == parentIndex)
        return cached;

    DirCacheEntry entry{};
    entry.parentIndex = parentIndex;
    entry.epoch = state.dirCacheEpoch;
    if (store.BuildDirectoryPathByIndexInto(parentIndex, state.scratchOrig)) {
        entry.pathLen = static_cast<uint32_t>(state.scratchOrig.size());
        state.scratchFolded.resize(state.scratchOrig.size());
        for (size_t i = 0; i < state.scratchOrig.size(); ++i)
            state.scratchFolded[i] = FoldChar(state.scratchOrig[i]);
        entry.flags = ClassifyFoldedDirPath(state.scratchFolded, ctx);
        if (parentIndex == kRootParentIndex)
            entry.flags |= kDirFlagIsRoot;
    }
    cached = entry;
    return entry;
}

void PushBoundedCandidate(std::vector<RawCandidate>& heap, const RawCandidate& cand, size_t keepLimit, CandidateOrder order)
{
    const auto better = CandidateComparator(order);
    if (heap.size() < keepLimit) {
        heap.push_back(cand);
        std::ranges::push_heap(heap, better);
        return;
    }
    if (better(cand, heap.front())) {
        std::ranges::pop_heap(heap, better);
        heap.back() = cand;
        std::ranges::push_heap(heap, better);
    }
}

void ScanStoreRange(const VolumeStore& store, uint32_t volumeIndex, size_t begin, size_t end, const ParsedQuery& query, const PreparedContext& ctx,
                    size_t keepLimit, ThreadScanState& state)
{
    state.SwitchVolume(volumeIndex);
    const auto& records = store.Records();
    const bool hasSizeFilters = !query.sizeFilters.empty();
    const bool hasDateFilters = !ctx.resolvedDateFilters.empty();
    const CandidateOrder order = ResolveCandidateOrder(ctx);

    for (size_t i = begin; i < end; ++i) {
        const FileRecord& rec = records[i];
        const bool isFolder = (rec.flags & kFlagFolder) != 0;
        if ((isFolder && !query.allowFolders) || (!isFolder && !query.allowFiles))
            continue;
        if (hasSizeFilters && !MatchesSizeFilters(store, static_cast<uint32_t>(i), isFolder, query.sizeFilters))
            continue;
        uint64_t lastWrite = 0;
        if (hasDateFilters) {
            lastWrite = RecordLastWrite(store, rec, static_cast<uint32_t>(i));
            if (!MatchesDateFilters(lastWrite, ctx.resolvedDateFilters))
                continue;
        }

        const std::string_view foldedName = store.FoldedNameOf(rec);
        int32_t nameTierScore = kScoreSubstring;
        if (!EvaluateNonPathTerms(store, rec, foldedName, query, state, nameTierScore))
            continue;

        const DirCacheEntry dirInfo = LookupDirInfo(store, rec.parentIndex, ctx, state);
        if ((dirInfo.flags & kDirFlagReachable) == 0)
            continue;

        const uint16_t finalFlags = RefineFlagsForChild(store, rec.parentIndex, dirInfo.flags, foldedName, (rec.flags & kFlagAscii) != 0, isFolder, ctx,
                                                        state.scratchOrig, state.scratchFolded);
        if (ctx.enforcePrivacy && (finalFlags & kDirFlagBlocked) != 0)
            continue;

        if (query.hasPathTerms && !EvaluatePathTerms(store, rec, foldedName, query, state))
            continue;

        ++state.totalMatches;
        if (!hasDateFilters)
            lastWrite = RecordLastWrite(store, rec, static_cast<uint32_t>(i));
        const uint32_t fullPathLen = dirInfo.pathLen + 1u + rec.nameLen;
        int32_t score = ComputeRecordScore(rec, foldedName, lastWrite, nameTierScore, finalFlags, fullPathLen, ctx);
        score += ComputeRecordFrecencyBonus(store, rec, foldedName, ctx, state);
        const bool isUserPrimary = (finalFlags & kDirFlagUserPrimary) != 0 && (finalFlags & (kDirFlagNoise | kDirFlagModerateNoise)) == 0;
        PushBoundedCandidate(state.heap, RawCandidate{volumeIndex, static_cast<uint32_t>(i), lastWrite, fullPathLen, score, isUserPrimary}, keepLimit, order);
    }
}

void ScanStoreRangeTypo(const VolumeStore& store, uint32_t volumeIndex, size_t begin, size_t end, const ParsedQuery& query, const PreparedContext& ctx,
                        size_t keepLimit, const TypoScanPlan& plan, const std::vector<uint64_t>& excludeKeys, ThreadScanState& state)
{
    state.SwitchVolume(volumeIndex);
    const auto& records = store.Records();
    const uint32_t extLenMask = plan.requiredExtLenMask;
    const size_t minBytes = plan.minRequiredNameBytes;
    const bool singleAsciiFast = !plan.allowExactFallback && plan.asciiPrimary;
    const bool hasSizeFilters = !query.sizeFilters.empty();
    const bool hasDateFilters = !ctx.resolvedDateFilters.empty();
    const CandidateOrder order = ResolveCandidateOrder(ctx);

    for (size_t i = begin; i < end; ++i) {
        const FileRecord& rec = records[i];
        if (rec.nameLen < minBytes)
            continue;
        const bool isFolder = (rec.flags & kFlagFolder) != 0;
        if ((isFolder && !query.allowFolders) || (!isFolder && !query.allowFiles))
            continue;
        if (extLenMask != 0 && (isFolder || rec.extLen == 0 || rec.extLen > 31 || ((extLenMask & (1u << rec.extLen)) == 0)))
            continue;
        if (hasSizeFilters && !MatchesSizeFilters(store, static_cast<uint32_t>(i), isFolder, query.sizeFilters))
            continue;
        uint64_t lastWrite = 0;
        if (hasDateFilters) {
            lastWrite = RecordLastWrite(store, rec, static_cast<uint32_t>(i));
            if (!MatchesDateFilters(lastWrite, ctx.resolvedDateFilters))
                continue;
        }

        const std::string_view foldedName = store.FoldedNameOf(rec);
        if (singleAsciiFast && (rec.flags & kFlagAscii) != 0 && !PassesHoistedTypoPrefilterAscii(foldedName, plan))
            continue;

        int32_t nameTierScore = kScoreSubstring;
        if (!EvaluateNonPathTermsTypo(store, rec, foldedName, query, plan.allowExactFallback, state, nameTierScore))
            continue;

        const uint64_t key = (static_cast<uint64_t>(volumeIndex) << 32u) | static_cast<uint32_t>(i);
        if (std::ranges::find(excludeKeys, key) != excludeKeys.end())
            continue;

        const DirCacheEntry dirInfo = LookupDirInfo(store, rec.parentIndex, ctx, state);
        if ((dirInfo.flags & kDirFlagReachable) == 0)
            continue;

        const uint16_t finalFlags = RefineFlagsForChild(store, rec.parentIndex, dirInfo.flags, foldedName, (rec.flags & kFlagAscii) != 0, isFolder, ctx,
                                                        state.scratchOrig, state.scratchFolded);
        if (ctx.enforcePrivacy && (finalFlags & kDirFlagBlocked) != 0)
            continue;

        if (query.hasPathTerms && !EvaluatePathTerms(store, rec, foldedName, query, state))
            continue;

        ++state.totalMatches;
        if (!hasDateFilters)
            lastWrite = RecordLastWrite(store, rec, static_cast<uint32_t>(i));
        const uint32_t fullPathLen = dirInfo.pathLen + 1u + rec.nameLen;
        int32_t score = ComputeRecordScore(rec, foldedName, lastWrite, nameTierScore, finalFlags, fullPathLen, ctx);
        score += ComputeRecordFrecencyBonus(store, rec, foldedName, ctx, state);
        const bool isUserPrimary = (finalFlags & kDirFlagUserPrimary) != 0 && (finalFlags & (kDirFlagNoise | kDirFlagModerateNoise)) == 0;
        PushBoundedCandidate(state.heap, RawCandidate{volumeIndex, static_cast<uint32_t>(i), lastWrite, fullPathLen, score, isUserPrimary}, keepLimit, order);
    }
}

struct WorkSlice {
    uint32_t volumeIndex = 0;
    size_t begin = 0;
    size_t end = 0;
};

std::vector<WorkSlice> BuildWorkSlices(const std::vector<const VolumeStore*>& stores, size_t numThreads)
{
    std::vector<WorkSlice> slices;
    for (uint32_t v = 0; v < static_cast<uint32_t>(stores.size()); ++v) {
        if (!stores[v] || stores[v]->Empty())
            continue;
        const size_t n = stores[v]->Size();
        const size_t chunks = std::min(numThreads, (n + 8191) / 8192);
        const size_t step = (n + chunks - 1) / chunks;
        for (size_t start = 0; start < n; start += step)
            slices.push_back(WorkSlice{v, start, std::min(n, start + step)});
    }
    return slices;
}

void MergeThreadStates(std::vector<ThreadScanState>& states, size_t activeThreads, size_t keepLimit, CandidateOrder order, std::vector<RawCandidate>& merged,
                       uint64_t& totalMatchesInOut)
{
    for (size_t t = 0; t < activeThreads; ++t) {
        totalMatchesInOut += states[t].totalMatches;
        for (const RawCandidate& c : states[t].heap)
            PushBoundedCandidate(merged, c, keepLimit, order);
    }
}

void PrepareTypoPassState(std::vector<ThreadScanState>& states, size_t activeThreads, const std::vector<RawCandidate>& merged,
                          std::vector<uint64_t>& excludeKeysOut)
{
    excludeKeysOut.reserve(merged.size());
    for (const RawCandidate& c : merged)
        excludeKeysOut.push_back((static_cast<uint64_t>(c.volumeIndex) << 32u) | c.recordIndex);
    for (size_t t = 0; t < activeThreads; ++t) {
        states[t].heap.clear();
        states[t].totalMatches = 0;
    }
}

std::vector<ThreadScanState>& SharedParallelScanStates(size_t needed)
{
    static std::vector<ThreadScanState> states;
    if (states.size() < needed)
        states.resize(needed);
    return states;
}

void RunScanPasses(const std::vector<const VolumeStore*>& stores, const std::vector<WorkSlice>& slices, size_t activeThreads, const ParsedQuery& query,
                   const PreparedContext& prep, size_t keepLimit, std::vector<RawCandidate>& merged, uint64_t& totalMatchesOut)
{
    TypoScanPlan typoPlan;
    const bool canTypo = BuildTypoScanPlan(query, typoPlan);
    const CandidateOrder order = ResolveCandidateOrder(prep);

    if (activeThreads <= 1) {
        thread_local ThreadScanState singleState;
        singleState.ResetForQuery();
        for (const WorkSlice& s : slices)
            ScanStoreRange(*stores[s.volumeIndex], s.volumeIndex, s.begin, s.end, query, prep, keepLimit, singleState);
        totalMatchesOut += singleState.totalMatches;
        for (const RawCandidate& c : singleState.heap)
            PushBoundedCandidate(merged, c, keepLimit, order);
        if (canTypo && totalMatchesOut < kTypoFallbackTriggerMaxHits) {
            std::vector<uint64_t> excludeKeys;
            excludeKeys.reserve(merged.size());
            for (const RawCandidate& c : merged)
                excludeKeys.push_back((static_cast<uint64_t>(c.volumeIndex) << 32u) | c.recordIndex);
            singleState.heap.clear();
            singleState.totalMatches = 0;
            for (const WorkSlice& s : slices)
                ScanStoreRangeTypo(*stores[s.volumeIndex], s.volumeIndex, s.begin, s.end, query, prep, keepLimit, typoPlan, excludeKeys, singleState);
            totalMatchesOut += singleState.totalMatches;
            for (const RawCandidate& c : singleState.heap)
                PushBoundedCandidate(merged, c, keepLimit, order);
        }
        return;
    }

    QueryWorkerPool& pool = QueryWorkerPool::Instance();
    const auto sessionLock = pool.AcquireSession();
    const size_t threads = std::min(activeThreads, pool.MaxThreads());
    std::vector<ThreadScanState>& states = SharedParallelScanStates(threads);
    for (size_t t = 0; t < threads; ++t)
        states[t].ResetForQuery();

    pool.ParallelRunLocked(threads, [&](size_t t) {
        for (size_t idx = t; idx < slices.size(); idx += threads) {
            const WorkSlice& s = slices[idx];
            ScanStoreRange(*stores[s.volumeIndex], s.volumeIndex, s.begin, s.end, query, prep, keepLimit, states[t]);
        }
    });
    MergeThreadStates(states, threads, keepLimit, order, merged, totalMatchesOut);

    if (canTypo && totalMatchesOut < kTypoFallbackTriggerMaxHits) {
        std::vector<uint64_t> excludeKeys;
        PrepareTypoPassState(states, threads, merged, excludeKeys);
        pool.ParallelRunLocked(threads, [&](size_t t) {
            for (size_t idx = t; idx < slices.size(); idx += threads) {
                const WorkSlice& s = slices[idx];
                ScanStoreRangeTypo(*stores[s.volumeIndex], s.volumeIndex, s.begin, s.end, query, prep, keepLimit, typoPlan, excludeKeys, states[t]);
            }
        });
        MergeThreadStates(states, threads, keepLimit, order, merged, totalMatchesOut);
    }
}

} // namespace

size_t QueryWorkerPoolSpawnCount() { return QueryWorkerPool::Instance().SpawnCount(); }

SearchResult ExecuteQuery(const std::vector<const VolumeStore*>& stores, const ParsedQuery& query, const QueryContext& context)
{
    SearchResult result;
    if (query.empty || (!query.allowFiles && !query.allowFolders))
        return result;

    size_t totalRecords = 0;
    for (const VolumeStore* store : stores) {
        if (store)
            totalRecords += store->Size();
    }
    if (totalRecords == 0)
        return result;

    const PreparedContext prep = PrepareContext(context, query);
    const size_t keepLimit = prep.isBroadQuery ? std::clamp<size_t>(std::max<size_t>(prep.maxResults * 2, 400), prep.maxResults, 1024) :
                                                 std::clamp<size_t>(prep.maxResults * 2, prep.maxResults, 512);

    size_t numThreads = 1;
    if (totalRecords >= kParallelThreshold) {
        const size_t poolMax = QueryWorkerPool::Instance().MaxThreads();
        const size_t cap = context.maxThreads > 0 ? std::min(context.maxThreads, poolMax) : poolMax;
        numThreads = std::max<size_t>(1, cap);
    }

    const std::vector<WorkSlice> slices = BuildWorkSlices(stores, numThreads);
    const size_t activeThreads = std::min(numThreads, slices.size());

    std::vector<RawCandidate> merged;
    RunScanPasses(stores, slices, activeThreads, query, prep, keepLimit, merged, result.totalMatches);

    const CandidateOrder order = ResolveCandidateOrder(prep);
    std::ranges::sort(merged, CandidateComparator(order));
    result.items.reserve(std::min(merged.size(), prep.maxResults));
    for (const RawCandidate& c : merged) {
        const VolumeStore& store = *stores[c.volumeIndex];
        const FileRecord& rec = store.Records()[c.recordIndex];
        std::wstring fullPath;
        if (!store.BuildPathInto(rec, fullPath))
            continue;
        if (prep.enforcePrivacy && IsPathBlockedForPrivacy(FoldString(fullPath), prep.foldedUserProfile, prep.foldedProfilesRoot))
            continue;

        FileMetadata meta{};
        const bool hasMeta = store.GetMetadataAt(c.recordIndex, meta);
        SearchHit hit;
        hit.path = std::move(fullPath);
        hit.frn = store.FrnAt(c.recordIndex);
        hit.size = hasMeta ? meta.size : 0;
        hit.lastWrite = hasMeta ? meta.lastWrite : store.MtimeFileTimeAt(c.recordIndex);
        hit.volumeIndex = c.volumeIndex;
        hit.score = c.score;
        hit.folder = (rec.flags & kFlagFolder) != 0;
        hit.hasMetadata = hasMeta;
        result.items.push_back(std::move(hit));
        if (result.items.size() >= prep.maxResults)
            break;
    }

    std::ranges::sort(result.items, prep.sortMode == QuerySortMode::NewestFirst ? HitBetterNewest : HitBetter);
    return result;
}

SearchResult ExecuteQuery(const VolumeStore& store, std::wstring_view rawQuery, const QueryContext& context)
{
    const ParsedQuery parsed = ParseQuery(rawQuery);
    const std::vector<const VolumeStore*> stores = {&store};
    return ExecuteQuery(stores, parsed, context);
}

} // namespace atrium::index
