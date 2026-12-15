#include "volume_store.h"

#include <algorithm>
#include <utility>

namespace atrium::index {

namespace {

constexpr size_t kMaxPendingRenames = 64;

} // namespace

VolumeStore::VolumeStore(std::wstring_view rootPath, uint64_t rootFrn, uint32_t volumeSerial)
    : rootPath_(NormalizeVolumeRoot(rootPath)),
      foldedRootPathUtf8_(EncodeUtf8(FoldString(rootPath_))),
      rootFrn_(rootFrn),
      volumeSerial_(volumeSerial)
{
}

void VolumeStore::Reset(std::wstring_view rootPath, uint64_t rootFrn, uint32_t volumeSerial)
{
    Clear();
    rootPath_ = NormalizeVolumeRoot(rootPath);
    foldedRootPathUtf8_ = EncodeUtf8(FoldString(rootPath_));
    rootFrn_ = rootFrn;
    volumeSerial_ = volumeSerial;
}

uint64_t VolumeStore::HashFrn(uint64_t frn)
{
    uint64_t h = frn;
    h ^= h >> 30u;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27u;
    h *= 0x94d049bb133111ebULL;
    h ^= h >> 31u;
    return h;
}

void VolumeStore::EnsureBucketCapacity(size_t neededEntries)
{
    const size_t minBuckets = neededEntries < 16 ? 32 : ((neededEntries * 10) / 6) + 1;
    if (buckets_.size() >= minBuckets && (records_.size() + tombstones_ + 1) * 10 < buckets_.size() * 7)
        return;
    size_t target = 32;
    while (target < minBuckets)
        target <<= 1u;
    Rehash(target);
}

void VolumeStore::Rehash(size_t newBucketCount)
{
    buckets_.assign(newBucketCount, kEmptySlot);
    tombstones_ = 0;
    const auto n = static_cast<uint32_t>(frns_.size());
    for (uint32_t i = 0; i < n; ++i)
        InsertBucket(frns_[i], i);
}

void VolumeStore::InsertBucket(uint64_t frn, uint32_t recordIndex)
{
    const size_t mask = buckets_.size() - 1;
    size_t slot = static_cast<size_t>(HashFrn(frn)) & mask;
    for (;;) {
        const uint32_t cur = buckets_[slot];
        if (cur == kEmptySlot || cur == kTombstoneSlot) {
            if (cur == kTombstoneSlot && tombstones_ > 0)
                --tombstones_;
            buckets_[slot] = recordIndex;
            return;
        }
        slot = (slot + 1) & mask;
    }
}

size_t VolumeStore::FindBucketSlot(uint64_t frn) const
{
    if (buckets_.empty())
        return buckets_.size();
    const size_t mask = buckets_.size() - 1;
    size_t slot = static_cast<size_t>(HashFrn(frn)) & mask;
    for (;;) {
        const uint32_t cur = buckets_[slot];
        if (cur == kEmptySlot)
            return buckets_.size();
        if (cur != kTombstoneSlot && frns_[cur] == frn)
            return slot;
        slot = (slot + 1) & mask;
    }
}

size_t VolumeStore::FindBucketSlotForIndex(uint64_t frn, uint32_t recordIndex) const
{
    if (buckets_.empty())
        return buckets_.size();
    const size_t mask = buckets_.size() - 1;
    size_t slot = static_cast<size_t>(HashFrn(frn)) & mask;
    for (;;) {
        const uint32_t cur = buckets_[slot];
        if (cur == kEmptySlot)
            return buckets_.size();
        if (cur == recordIndex)
            return slot;
        slot = (slot + 1) & mask;
    }
}

void VolumeStore::CollectIndicesForFrn(uint64_t frn, std::vector<uint32_t>& out) const
{
    out.clear();
    if (buckets_.empty())
        return;
    const size_t mask = buckets_.size() - 1;
    size_t slot = static_cast<size_t>(HashFrn(frn)) & mask;
    for (;;) {
        const uint32_t cur = buckets_[slot];
        if (cur == kEmptySlot)
            return;
        if (cur != kTombstoneSlot && frns_[cur] == frn)
            out.push_back(cur);
        slot = (slot + 1) & mask;
    }
}

uint32_t VolumeStore::ResolveParentIndex(uint64_t parentFrn) const
{
    if (parentFrn == rootFrn_)
        return kRootParentIndex;
    return FindIndex(parentFrn);
}

void VolumeStore::ResetChildIndex()
{
    childIndexBuilt_ = false;
    prevSibling_.clear();
    nextSibling_.clear();
    firstChild_.clear();
}

void VolumeStore::EnsureChildIndex()
{
    if (childIndexBuilt_)
        return;
    const size_t n = records_.size();
    prevSibling_.assign(n, kInvalidRecordIndex);
    nextSibling_.assign(n, kInvalidRecordIndex);
    firstChild_.clear();
    childIndexBuilt_ = true;
    for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i)
        LinkChild(i, records_[i].parentIndex);
}

void VolumeStore::LinkChild(uint32_t idx, uint32_t parentIdx)
{
    if (!childIndexBuilt_ || idx >= records_.size() || parentIdx >= records_.size())
        return;
    const auto [it, inserted] = firstChild_.emplace(parentIdx, idx);
    if (inserted) {
        prevSibling_[idx] = kInvalidRecordIndex;
        nextSibling_[idx] = kInvalidRecordIndex;
        return;
    }
    const uint32_t oldHead = it->second;
    it->second = idx;
    prevSibling_[idx] = kInvalidRecordIndex;
    nextSibling_[idx] = oldHead;
    prevSibling_[oldHead] = idx;
}

void VolumeStore::UnlinkChild(uint32_t idx, uint32_t parentIdx)
{
    if (!childIndexBuilt_ || idx >= prevSibling_.size() || parentIdx >= records_.size())
        return;
    const uint32_t prev = prevSibling_[idx];
    const uint32_t next = nextSibling_[idx];
    if (prev != kInvalidRecordIndex) {
        nextSibling_[prev] = next;
    } else {
        const auto it = firstChild_.find(parentIdx);
        if (it != firstChild_.end() && it->second == idx) {
            if (next != kInvalidRecordIndex)
                it->second = next;
            else
                firstChild_.erase(it);
        }
    }
    if (next != kInvalidRecordIndex)
        prevSibling_[next] = prev;
    prevSibling_[idx] = kInvalidRecordIndex;
    nextSibling_[idx] = kInvalidRecordIndex;
}

void VolumeStore::DetachChildrenOf(uint32_t parentIdx)
{
    if (!childIndexBuilt_)
        return;
    const auto it = firstChild_.find(parentIdx);
    if (it == firstChild_.end())
        return;
    uint32_t cur = it->second;
    firstChild_.erase(it);
    while (cur != kInvalidRecordIndex) {
        const uint32_t next = nextSibling_[cur];
        records_[cur].parentIndex = kInvalidRecordIndex;
        prevSibling_[cur] = kInvalidRecordIndex;
        nextSibling_[cur] = kInvalidRecordIndex;
        cur = next;
    }
}

void VolumeStore::ReparentChildren(uint32_t oldParentIdx, uint32_t newParentIdx)
{
    if (!childIndexBuilt_ || oldParentIdx == newParentIdx)
        return;
    const auto it = firstChild_.find(oldParentIdx);
    if (it == firstChild_.end())
        return;
    const uint32_t head = it->second;
    firstChild_.erase(it);
    firstChild_[newParentIdx] = head;
    uint32_t cur = head;
    while (cur != kInvalidRecordIndex) {
        records_[cur].parentIndex = newParentIdx;
        cur = nextSibling_[cur];
    }
}

void VolumeStore::SetRecordParent(uint32_t idx, uint64_t parentFrn)
{
    if (bulkBuilding_) {
        if (bulkParentFrns_.size() <= idx)
            bulkParentFrns_.resize(static_cast<size_t>(idx) + 1u, 0ULL);
        bulkParentFrns_[idx] = parentFrn;
        records_[idx].parentIndex = kInvalidRecordIndex;
        return;
    }
    const uint32_t oldParent = records_[idx].parentIndex;
    const uint32_t pIdx = ResolveParentIndex(parentFrn);
    if (oldParent != pIdx) {
        UnlinkChild(idx, oldParent);
        records_[idx].parentIndex = pIdx;
        LinkChild(idx, pIdx);
    }
    if (pIdx == kInvalidRecordIndex)
        unresolvedParents_[idx] = parentFrn;
    else
        unresolvedParents_.erase(idx);
}

void VolumeStore::ResolveWaitingChildren(uint64_t folderFrn, uint32_t folderIdx)
{
    if (bulkBuilding_ || unresolvedParents_.empty())
        return;
    for (auto it = unresolvedParents_.begin(); it != unresolvedParents_.end();) {
        if (it->second == folderFrn) {
            if (it->first < records_.size()) {
                UnlinkChild(it->first, records_[it->first].parentIndex);
                records_[it->first].parentIndex = folderIdx;
                LinkChild(it->first, folderIdx);
            }
            it = unresolvedParents_.erase(it);
        } else {
            ++it;
        }
    }
}

uint32_t VolumeStore::FindIndex(uint64_t frn) const
{
    const size_t slot = FindBucketSlot(frn);
    if (slot >= buckets_.size())
        return kInvalidRecordIndex;
    return buckets_[slot];
}

uint32_t VolumeStore::FindLinkIndex(uint64_t frn, uint64_t parentFrn, std::wstring_view name) const
{
    if (buckets_.empty())
        return kInvalidRecordIndex;
    const size_t mask = buckets_.size() - 1;
    size_t slot = static_cast<size_t>(HashFrn(frn)) & mask;
    const std::string foldedTarget = EncodeUtf8(FoldString(name));
    const uint32_t wantedParentIdx = bulkBuilding_ ? kInvalidRecordIndex : ResolveParentIndex(parentFrn);

    for (;;) {
        const uint32_t cur = buckets_[slot];
        if (cur == kEmptySlot)
            return kInvalidRecordIndex;
        if (cur != kTombstoneSlot && frns_[cur] == frn) {
            const FileRecord& rec = records_[cur];
            bool parentMatches = false;
            if (bulkBuilding_) {
                parentMatches = cur < bulkParentFrns_.size() && bulkParentFrns_[cur] == parentFrn;
            } else if (wantedParentIdx != kInvalidRecordIndex) {
                parentMatches = (rec.parentIndex == wantedParentIdx);
            } else if (rec.parentIndex == kInvalidRecordIndex) {
                const auto it = unresolvedParents_.find(cur);
                parentMatches = (it != unresolvedParents_.end() && it->second == parentFrn);
            }
            if (parentMatches && FoldedNameOf(rec) == foldedTarget)
                return cur;
        }
        slot = (slot + 1) & mask;
    }
}

size_t VolumeStore::CountLinks(uint64_t frn) const
{
    if (buckets_.empty())
        return 0;
    const size_t mask = buckets_.size() - 1;
    size_t slot = static_cast<size_t>(HashFrn(frn)) & mask;
    size_t count = 0;
    for (;;) {
        const uint32_t cur = buckets_[slot];
        if (cur == kEmptySlot)
            return count;
        if (cur != kTombstoneSlot && frns_[cur] == frn)
            ++count;
        slot = (slot + 1) & mask;
    }
}

const FileRecord* VolumeStore::Find(uint64_t frn) const
{
    const uint32_t idx = FindIndex(frn);
    return idx == kInvalidRecordIndex ? nullptr : &records_[idx];
}

uint64_t VolumeStore::ParentFrnOf(const FileRecord& rec) const
{
    if (rec.parentIndex == kRootParentIndex)
        return rootFrn_;
    if (rec.parentIndex < frns_.size())
        return frns_[rec.parentIndex];
    return 0ULL;
}

uint64_t VolumeStore::SizeAt(uint32_t recordIndex) const
{
    if (recordIndex >= records_.size())
        return 0;
    if (!denseMetadata_.empty())
        return denseMetadata_[recordIndex].size;
    if (sparseMetadata_) {
        const auto it = sparseMetadata_->find(frns_[recordIndex]);
        if (it != sparseMetadata_->end())
            return it->second.size;
    }
    if (recordIndex < size32_.size()) {
        const uint32_t s = size32_[recordIndex];
        if (s != kLargeSizeSentinel)
            return s;
        if (largeSizes_) {
            const auto it = largeSizes_->find(frns_[recordIndex]);
            if (it != largeSizes_->end())
                return it->second;
        }
    }
    return 0;
}

bool VolumeStore::HasSizeAt(uint32_t recordIndex) const
{
    if (recordIndex >= records_.size())
        return false;
    return (records_[recordIndex].flags & kFlagHasMetadata) != 0;
}

bool VolumeStore::GetMetadataAt(uint32_t recordIndex, FileMetadata& out) const
{
    if (recordIndex >= records_.size())
        return false;
    const FileRecord& rec = records_[recordIndex];
    if ((rec.flags & kFlagHasMetadata) == 0) {
        out = {};
        return false;
    }
    if (!denseMetadata_.empty()) {
        out = denseMetadata_[recordIndex];
        return true;
    }
    if (sparseMetadata_) {
        const auto it = sparseMetadata_->find(frns_[recordIndex]);
        if (it != sparseMetadata_->end()) {
            out = it->second;
            return true;
        }
    }
    if (recordIndex < size32_.size()) {
        out.size = SizeAt(recordIndex);
        out.lastWrite = MtimeFileTimeAt(recordIndex);
        return true;
    }
    out = {};
    return false;
}

bool VolumeStore::GetMetadata(uint64_t frn, FileMetadata& out) const
{
    const uint32_t idx = FindIndex(frn);
    if (idx == kInvalidRecordIndex)
        return false;
    return GetMetadataAt(idx, out);
}

uint64_t VolumeStore::MtimeFileTime(uint64_t frn) const
{
    const uint32_t idx = FindIndex(frn);
    if (idx == kInvalidRecordIndex)
        return 0;
    return MtimeFileTimeAt(idx);
}

void VolumeStore::StoreCompactSize(uint32_t recordIndex, uint64_t frn, uint64_t size)
{
    if (size32_.size() < records_.size())
        size32_.resize(records_.size(), 0u);
    if (size >= kLargeSizeSentinel) {
        size32_[recordIndex] = kLargeSizeSentinel;
        if (!largeSizes_)
            largeSizes_ = std::make_unique<std::unordered_map<uint64_t, uint64_t>>();
        (*largeSizes_)[frn] = size;
    } else {
        size32_[recordIndex] = static_cast<uint32_t>(size);
        if (largeSizes_)
            largeSizes_->erase(frn);
    }
}

void VolumeStore::StoreMetadata(uint32_t recordIndex, uint64_t frn, bool hasMetadata, uint64_t size, uint64_t lastWrite)
{
    if (!denseMetadata_.empty()) {
        denseMetadata_[recordIndex] = hasMetadata ? FileMetadata{size, lastWrite} : FileMetadata{};
        return;
    }
    if (hasMetadata) {
        if (!sparseMetadata_)
            sparseMetadata_ = std::make_unique<std::unordered_map<uint64_t, FileMetadata>>();
        (*sparseMetadata_)[frn] = FileMetadata{size, lastWrite};
        if (records_.size() >= 256 && sparseMetadata_->size() * 2 >= records_.size()) {
            denseMetadata_.assign(records_.size(), FileMetadata{});
            for (const auto& [keyFrn, meta] : *sparseMetadata_) {
                std::vector<uint32_t> idxs;
                CollectIndicesForFrn(keyFrn, idxs);
                for (const uint32_t idx : idxs)
                    denseMetadata_[idx] = meta;
            }
            sparseMetadata_.reset();
        }
    } else if (sparseMetadata_) {
        sparseMetadata_->erase(frn);
    }
}

void VolumeStore::UpdateRecordInPlace(uint32_t idx, uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t baseFlags, uint64_t size,
                                      uint64_t lastWrite)
{
    FileRecord& rec = records_[idx];
    const std::string newOrigUtf8 = EncodeUtf8(name);
    const std::string_view curOrig = OrigNameOf(rec);
    const bool nameChanged = (curOrig != newOrigUtf8);

    if (nameChanged) {
        const size_t freed = pool_.EntryBytes(rec.nameOffset, rec.nameLen, (rec.flags & kFlagAscii) != 0, (rec.flags & kFlagFoldedSame) != 0);
        pool_.NoteFreed(freed);
        const EncodedName enc = EncodeAndAppendName(name, baseFlags);
        rec.nameOffset = enc.offset;
        rec.nameLen = enc.foldedLen;
        rec.flags = enc.finalFlags;
        rec.extLen = enc.extLen;
    } else {
        const uint8_t preservedNameBits = static_cast<uint8_t>(rec.flags & (kFlagAscii | kFlagFoldedSame | kFlagHasCjk));
        const bool isFolder = (baseFlags & kFlagFolder) != 0;
        const std::string_view foldedView = FoldedNameOf(rec);
        rec.extLen = ComputeExtensionLengthUtf8(foldedView, isFolder);
        uint8_t nextFlags =
            static_cast<uint8_t>((baseFlags & static_cast<uint8_t>(~(kFlagBuildExt | kFlagHasCjk | kFlagAscii | kFlagFoldedSame))) | preservedNameBits);
        if (!isFolder && rec.extLen > 0 && rec.extLen < foldedView.size() &&
            IsBuildIntermediateExtensionUtf8(foldedView.substr(foldedView.size() - rec.extLen))) {
            nextFlags |= kFlagBuildExt;
        }
        rec.flags = nextFlags;
    }

    SetRecordParent(idx, parentFrn);
    const bool hasMeta = (rec.flags & kFlagHasMetadata) != 0;
    if (lastWrite != 0)
        mtimeMinutes_[idx] = FileTimeToMinutes(lastWrite);
    if (!size32_.empty())
        StoreCompactSize(idx, frn, hasMeta ? size : 0u);
    StoreMetadata(idx, frn, hasMeta, size, lastWrite);
    if ((rec.flags & kFlagFolder) != 0)
        ResolveWaitingChildren(frn, idx);
}

void VolumeStore::AppendNewRecord(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t baseFlags, uint64_t size, uint64_t lastWrite)
{
    EnsureBucketCapacity(records_.size() + 1);
    const EncodedName enc = EncodeAndAppendName(name, baseFlags);
    const bool hasMeta = (enc.finalFlags & kFlagHasMetadata) != 0;

    FileRecord rec{};
    rec.parentIndex = kInvalidRecordIndex;
    rec.nameOffset = enc.offset;
    rec.nameLen = enc.foldedLen;
    rec.flags = enc.finalFlags;
    rec.extLen = enc.extLen;

    const auto newIdx = static_cast<uint32_t>(records_.size());
    records_.push_back(rec);
    frns_.push_back(frn);
    mtimeMinutes_.push_back(FileTimeToMinutes(lastWrite));
    if (childIndexBuilt_) {
        prevSibling_.push_back(kInvalidRecordIndex);
        nextSibling_.push_back(kInvalidRecordIndex);
    }
    if (!size32_.empty()) {
        size32_.push_back(0u);
        if (hasMeta)
            StoreCompactSize(newIdx, frn, size);
    }
    if (!denseMetadata_.empty())
        denseMetadata_.push_back(hasMeta ? FileMetadata{size, lastWrite} : FileMetadata{});
    InsertBucket(frn, newIdx);
    SetRecordParent(newIdx, parentFrn);
    if ((enc.finalFlags & kFlagFolder) != 0)
        ResolveWaitingChildren(frn, newIdx);
    if (denseMetadata_.empty() && hasMeta)
        StoreMetadata(newIdx, frn, true, size, lastWrite);
}

void VolumeStore::Upsert(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t flags, uint64_t size, uint64_t lastWrite)
{
    const size_t linkCount = CountLinks(frn);
    if (linkCount == 1) {
        const uint32_t existingIdx = FindIndex(frn);
        UpdateRecordInPlace(existingIdx, frn, parentFrn, name, flags, size, lastWrite);
        return;
    }
    if (linkCount > 1) {
        const uint32_t linkIdx = FindLinkIndex(frn, parentFrn, name);
        if (linkIdx != kInvalidRecordIndex) {
            UpdateRecordInPlace(linkIdx, frn, parentFrn, name, flags, size, lastWrite);
            return;
        }
    }
    AppendNewRecord(frn, parentFrn, name, flags, size, lastWrite);
}

void VolumeStore::AddLink(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t flags, uint64_t size, uint64_t lastWrite)
{
    const uint32_t existingIdx = FindLinkIndex(frn, parentFrn, name);
    if (existingIdx != kInvalidRecordIndex) {
        UpdateRecordInPlace(existingIdx, frn, parentFrn, name, flags, size, lastWrite);
        return;
    }
    AppendNewRecord(frn, parentFrn, name, flags, size, lastWrite);
}

void VolumeStore::AppendMftLink(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t flags, uint64_t size, uint64_t lastWrite)
{
    EnsureBucketCapacity(records_.size() + 1);
    const EncodedName enc = EncodeAndAppendName(name, static_cast<uint8_t>(flags | kFlagHasMetadata));
    const bool isFolder = (enc.finalFlags & kFlagFolder) != 0;

    FileRecord rec{};
    rec.parentIndex = kInvalidRecordIndex;
    rec.nameOffset = enc.offset;
    rec.nameLen = enc.foldedLen;
    rec.flags = enc.finalFlags;
    rec.extLen = enc.extLen;

    const auto newIdx = static_cast<uint32_t>(records_.size());
    records_.push_back(rec);
    frns_.push_back(frn);
    mtimeMinutes_.push_back(FileTimeToMinutes(lastWrite));
    if (childIndexBuilt_) {
        prevSibling_.push_back(kInvalidRecordIndex);
        nextSibling_.push_back(kInvalidRecordIndex);
    }
    if (size32_.size() + 1 < records_.size())
        size32_.resize(records_.size() - 1, 0u);
    size32_.push_back(0u);
    StoreCompactSize(newIdx, frn, isFolder ? 0ULL : size);
    if (!denseMetadata_.empty())
        denseMetadata_.push_back(FileMetadata{isFolder ? 0ULL : size, lastWrite});
    InsertBucket(frn, newIdx);
    SetRecordParent(newIdx, parentFrn);
    if (isFolder)
        ResolveWaitingChildren(frn, newIdx);
}

bool VolumeStore::Rename(uint64_t frn, uint64_t newParentFrn, std::wstring_view newName, uint8_t flags)
{
    if (FindIndex(frn) == kInvalidRecordIndex)
        return false;
    Upsert(frn, newParentFrn, newName, flags, 0, 0);
    return true;
}

bool VolumeStore::RenameLink(uint64_t frn, uint64_t oldParentFrn, std::wstring_view oldName, uint64_t newParentFrn, std::wstring_view newName, uint8_t flags,
                             uint64_t lastWrite)
{
    const uint8_t strippedFlags = static_cast<uint8_t>(flags & static_cast<uint8_t>(~kFlagHasMetadata));

    uint32_t targetIdx = kInvalidRecordIndex;
    if (!oldName.empty())
        targetIdx = FindLinkIndex(frn, oldParentFrn, oldName);
    if (targetIdx == kInvalidRecordIndex && CountLinks(frn) == 1)
        targetIdx = FindIndex(frn);

    if (targetIdx != kInvalidRecordIndex) {
        const uint32_t dupIdx = FindLinkIndex(frn, newParentFrn, newName);
        if (dupIdx != kInvalidRecordIndex && dupIdx != targetIdx) {
            RemoveAt(targetIdx);
            const uint32_t liveIdx = FindLinkIndex(frn, newParentFrn, newName);
            if (liveIdx != kInvalidRecordIndex)
                UpdateRecordInPlace(liveIdx, frn, newParentFrn, newName, strippedFlags, 0, lastWrite);
        } else {
            UpdateRecordInPlace(targetIdx, frn, newParentFrn, newName, strippedFlags, 0, lastWrite);
        }
        InvalidateMetadataAndTouchMtime(frn, lastWrite);
        return true;
    }

    AddLink(frn, newParentFrn, newName, strippedFlags, 0, lastWrite);
    InvalidateMetadataAndTouchMtime(frn, lastWrite);
    return true;
}

bool VolumeStore::UpdateMetadata(uint64_t frn, uint64_t size, uint64_t lastWrite)
{
    std::vector<uint32_t> idxs;
    CollectIndicesForFrn(frn, idxs);
    if (idxs.empty())
        return false;
    const uint32_t mins = lastWrite != 0 ? FileTimeToMinutes(lastWrite) : 0u;
    for (const uint32_t idx : idxs) {
        records_[idx].flags |= kFlagHasMetadata;
        if (mins != 0)
            mtimeMinutes_[idx] = mins;
        if (!size32_.empty())
            StoreCompactSize(idx, frn, (records_[idx].flags & kFlagFolder) != 0 ? 0ULL : size);
        StoreMetadata(idx, frn, true, size, lastWrite);
    }
    return true;
}

bool VolumeStore::UpdateCompactMetadata(uint64_t frn, uint64_t size, uint64_t lastWrite)
{
    std::vector<uint32_t> idxs;
    CollectIndicesForFrn(frn, idxs);
    if (idxs.empty())
        return false;
    const uint32_t mins = lastWrite != 0 ? FileTimeToMinutes(lastWrite) : 0u;
    for (const uint32_t idx : idxs) {
        const bool isFolder = (records_[idx].flags & kFlagFolder) != 0;
        const uint64_t effectiveSize = isFolder ? 0ULL : size;
        records_[idx].flags |= kFlagHasMetadata;
        if (mins != 0)
            mtimeMinutes_[idx] = mins;
        if (!denseMetadata_.empty()) {
            denseMetadata_[idx] = FileMetadata{effectiveSize, lastWrite};
        } else {
            StoreCompactSize(idx, frn, effectiveSize);
            if (sparseMetadata_)
                sparseMetadata_->erase(frn);
        }
    }
    return true;
}

bool VolumeStore::InvalidateMetadataAndTouchMtime(uint64_t frn, uint64_t lastWriteFileTime)
{
    std::vector<uint32_t> idxs;
    CollectIndicesForFrn(frn, idxs);
    if (idxs.empty())
        return false;
    const uint32_t mins = lastWriteFileTime != 0 ? FileTimeToMinutes(lastWriteFileTime) : 0u;
    for (const uint32_t idx : idxs) {
        records_[idx].flags &= static_cast<uint8_t>(~kFlagHasMetadata);
        if (mins != 0)
            mtimeMinutes_[idx] = mins;
        if (!denseMetadata_.empty())
            denseMetadata_[idx] = {};
    }
    if (sparseMetadata_)
        sparseMetadata_->erase(frn);
    return true;
}

bool VolumeStore::UpdateMtime(uint64_t frn, uint64_t lastWriteFileTime)
{
    if (lastWriteFileTime == 0)
        return false;
    return UpdateMtimeMinutes(frn, FileTimeToMinutes(lastWriteFileTime));
}

bool VolumeStore::UpdateMtimeMinutes(uint64_t frn, uint32_t mtimeMinutes)
{
    if (mtimeMinutes == 0)
        return false;
    std::vector<uint32_t> idxs;
    CollectIndicesForFrn(frn, idxs);
    if (idxs.empty())
        return false;
    for (const uint32_t idx : idxs)
        mtimeMinutes_[idx] = mtimeMinutes;
    return true;
}

bool VolumeStore::RemoveAt(uint32_t idx)
{
    if (idx >= records_.size())
        return false;
    const uint64_t removedFrn = frns_[idx];
    const uint8_t removedFlags = records_[idx].flags;
    const size_t slot = FindBucketSlotForIndex(removedFrn, idx);
    if (slot >= buckets_.size())
        return false;

    const size_t freedBytes =
        pool_.EntryBytes(records_[idx].nameOffset, records_[idx].nameLen, (removedFlags & kFlagAscii) != 0, (removedFlags & kFlagFoldedSame) != 0);
    pool_.NoteFreed(freedBytes);
    buckets_[slot] = kTombstoneSlot;
    ++tombstones_;
    unresolvedParents_.erase(idx);

    const auto lastIdx = static_cast<uint32_t>(records_.size() - 1);
    const bool removedFolder = (removedFlags & kFlagFolder) != 0;
    const bool movedFolder = (idx != lastIdx) && ((records_[lastIdx].flags & kFlagFolder) != 0);
    if ((removedFolder || movedFolder) && !childIndexBuilt_)
        EnsureChildIndex();

    if (childIndexBuilt_) {
        UnlinkChild(idx, records_[idx].parentIndex);
        DetachChildrenOf(idx);
    }

    if (idx != lastIdx) {
        if (childIndexBuilt_)
            UnlinkChild(lastIdx, records_[lastIdx].parentIndex);
        const FileRecord moved = records_[lastIdx];
        const uint64_t movedFrn = frns_[lastIdx];
        records_[idx] = moved;
        frns_[idx] = movedFrn;
        mtimeMinutes_[idx] = mtimeMinutes_[lastIdx];
        if (!size32_.empty())
            size32_[idx] = size32_[lastIdx];
        if (!denseMetadata_.empty())
            denseMetadata_[idx] = denseMetadata_[lastIdx];
        if (bulkBuilding_ && lastIdx < bulkParentFrns_.size())
            bulkParentFrns_[idx] = bulkParentFrns_[lastIdx];
        if (const auto it = unresolvedParents_.find(lastIdx); it != unresolvedParents_.end()) {
            unresolvedParents_[idx] = it->second;
            unresolvedParents_.erase(it);
        }
        const size_t movedSlot = FindBucketSlotForIndex(movedFrn, lastIdx);
        if (movedSlot < buckets_.size())
            buckets_[movedSlot] = idx;
        if (childIndexBuilt_) {
            LinkChild(idx, records_[idx].parentIndex);
            ReparentChildren(lastIdx, idx);
        }
    }
    records_.pop_back();
    frns_.pop_back();
    mtimeMinutes_.pop_back();
    if (!size32_.empty())
        size32_.pop_back();
    if (!denseMetadata_.empty())
        denseMetadata_.pop_back();
    if (bulkBuilding_ && !bulkParentFrns_.empty())
        bulkParentFrns_.pop_back();
    if (childIndexBuilt_) {
        prevSibling_.pop_back();
        nextSibling_.pop_back();
        if (records_.empty())
            ResetChildIndex();
    }

    if (CountLinks(removedFrn) == 0) {
        if (sparseMetadata_)
            sparseMetadata_->erase(removedFrn);
        if (largeSizes_)
            largeSizes_->erase(removedFrn);
    }

    if (buckets_.size() >= 64 && tombstones_ > buckets_.size() / 4)
        Rehash(buckets_.size());
    return true;
}

bool VolumeStore::Remove(uint64_t frn)
{
    bool removedAny = false;
    for (;;) {
        const uint32_t idx = FindIndex(frn);
        if (idx == kInvalidRecordIndex)
            break;
        if (!RemoveAt(idx))
            break;
        removedAny = true;
    }
    return removedAny;
}

bool VolumeStore::RemoveLink(uint64_t frn, uint64_t parentFrn, std::wstring_view name)
{
    if (name.empty())
        return Remove(frn);
    const uint32_t linkIdx = FindLinkIndex(frn, parentFrn, name);
    if (linkIdx != kInvalidRecordIndex)
        return RemoveAt(linkIdx);
    if (CountLinks(frn) == 1)
        return RemoveAt(FindIndex(frn));
    return false;
}

void VolumeStore::RecordPendingRename(uint64_t frn, uint64_t oldParentFrn, std::wstring_view oldName)
{
    if (oldName.empty())
        return;
    for (PendingRenameEntry& e : pendingRenames_) {
        if (e.frn == frn) {
            e.oldParentFrn = oldParentFrn;
            e.oldName.assign(oldName);
            return;
        }
    }
    if (pendingRenames_.size() >= kMaxPendingRenames)
        pendingRenames_.erase(pendingRenames_.begin());
    pendingRenames_.push_back(PendingRenameEntry{frn, oldParentFrn, std::wstring(oldName)});
}

bool VolumeStore::ConsumePendingRename(uint64_t frn, uint64_t& oldParentFrnOut, std::wstring& oldNameOut)
{
    for (auto it = pendingRenames_.begin(); it != pendingRenames_.end(); ++it) {
        if (it->frn == frn) {
            oldParentFrnOut = it->oldParentFrn;
            oldNameOut = std::move(it->oldName);
            pendingRenames_.erase(it);
            return true;
        }
    }
    return false;
}

void VolumeStore::ClearPendingRename(uint64_t frn)
{
    std::erase_if(pendingRenames_, [frn](const PendingRenameEntry& e) { return e.frn == frn; });
}

} // namespace atrium::index
