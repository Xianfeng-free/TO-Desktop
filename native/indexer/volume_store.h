// Compact per-volume in-memory record store with 12-byte hot FileRecord, 32-bit parent links,
// pre-folded UTF-8/ASCII names, O(1) FRN lookup, and direct bulk cache loading.
#pragma once

#include "string_pool.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace atrium::index {

inline constexpr uint8_t kFlagFolder = 1u << 0;
inline constexpr uint8_t kFlagHidden = 1u << 1;
inline constexpr uint8_t kFlagSystem = 1u << 2;
inline constexpr uint8_t kFlagHasMetadata = 1u << 3;
inline constexpr uint8_t kFlagBuildExt = 1u << 4;
inline constexpr uint8_t kFlagHasCjk = 1u << 5;
inline constexpr uint8_t kFlagAscii = 1u << 6;
inline constexpr uint8_t kFlagFoldedSame = 1u << 7;

inline constexpr uint32_t kInvalidRecordIndex = 0xFFFFFFFFu;
inline constexpr uint32_t kRootParentIndex = 0xFFFFFFFEu;
inline constexpr uint32_t kLargeSizeSentinel = 0xFFFFFFFFu;
inline constexpr uint64_t kFileTimeTicksPerMinute = 60ULL * 10000000ULL;

inline uint32_t FileTimeToMinutes(uint64_t fileTime)
{
    if (fileTime == 0)
        return 0;
    const uint64_t mins = fileTime / kFileTimeTicksPerMinute;
    if (mins == 0)
        return 1;
    return mins > 0xFFFFFFFFULL ? 0xFFFFFFFFu : static_cast<uint32_t>(mins);
}

inline uint64_t MinutesToFileTime(uint32_t minutes) { return static_cast<uint64_t>(minutes) * kFileTimeTicksPerMinute; }

// Hot scan record: 12 bytes so 1M records occupy only 12 MB and scan 2x more cache-friendly.
struct FileRecord {
    uint32_t parentIndex = kInvalidRecordIndex; // 32-bit index into records_, or kRootParentIndex
    uint32_t nameOffset = 0;                    // byte offset into ByteStringPool
    uint16_t nameLen = 0;                       // folded UTF-8 byte length (== char len when kFlagAscii)
    uint8_t flags = 0;
    uint8_t extLen = 0; // folded UTF-8 extension byte length after final '.', 0 if none or folder
};
static_assert(sizeof(FileRecord) == 12);

struct FileMetadata {
    uint64_t size = 0;
    uint64_t lastWrite = 0;
};
static_assert(sizeof(FileMetadata) == 16);

uint8_t ComputeExtensionLength(std::wstring_view name, bool isFolder);
uint8_t ComputeExtensionLengthUtf8(std::string_view foldedName, bool isFolder);
bool IsBuildIntermediateExtension(std::wstring_view ext);
bool IsBuildIntermediateExtensionUtf8(std::string_view foldedExt);
uint8_t FlagsFromWin32Attributes(uint32_t win32Attributes, bool hasMetadata);
std::wstring NormalizeVolumeRoot(std::wstring_view rootPath);

// Pre-validated bulk arrays adopted directly by VolumeStore::AdoptBulkData (zero per-record Upsert).
struct BulkVolumeData {
    std::wstring rootPath;
    uint64_t rootFrn = 0;
    uint32_t volumeSerial = 0;
    uint64_t journalId = 0;
    int64_t nextUsn = 0;
    std::vector<FileRecord> records;
    std::vector<uint64_t> frns;
    std::vector<uint32_t> mtimeMinutes;
    std::vector<uint32_t> size32;
    std::unique_ptr<std::unordered_map<uint64_t, uint64_t>> largeSizes;
    std::vector<FileMetadata> denseMetadata;
    std::unique_ptr<std::unordered_map<uint64_t, FileMetadata>> sparseMetadata;
    std::vector<uint8_t> poolBytes;
};

class VolumeStore {
public:
    explicit VolumeStore(std::wstring_view rootPath = {}, uint64_t rootFrn = 0, uint32_t volumeSerial = 0);
    ~VolumeStore() = default;
    VolumeStore(const VolumeStore&) = delete;
    VolumeStore& operator=(const VolumeStore&) = delete;
    VolumeStore(VolumeStore&&) noexcept = default;
    VolumeStore& operator=(VolumeStore&&) noexcept = default;

    void Reset(std::wstring_view rootPath, uint64_t rootFrn, uint32_t volumeSerial = 0);
    void Clear();
    void Reserve(size_t expectedRecords, bool expectDenseMetadata = false, bool expectCompactSizes = false);
    void ShrinkToFit();

    // Defers parent FRN -> 32-bit parentIndex resolution until FinishBulkBuild() for fast MFT/USN scans.
    void BeginBulkBuild(size_t expectedRecords = 0);
    void FinishBulkBuild();

    // Direct bulk adoption for cache v3 loading without per-record Upsert/folding/extension parsing.
    void AdoptBulkData(BulkVolumeData&& data);

    // Inserts or updates a record by FRN (single-link semantics; if FRN already has multiple links,
    // updates the matching (parentFrn, name) link or adds a new link). Keeps the record vector dense.
    void Upsert(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t flags, uint64_t size = 0, uint64_t lastWrite = 0);

    // Adds a hard link (frn, parentFrn, name) or updates it in-place if that exact link already exists.
    void AddLink(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t flags, uint64_t size = 0, uint64_t lastWrite = 0);

    // Fast bulk insert for raw $MFT parsing: appends a link with compact 4-byte size + mtime metadata.
    // Caller guarantees (frn, parentFrn, name) is not already present in this store.
    void AppendMftLink(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t flags, uint64_t size, uint64_t lastWrite);

    // Updates an existing record's parent, name, and flags (returns false if FRN is absent).
    bool Rename(uint64_t frn, uint64_t newParentFrn, std::wstring_view newName, uint8_t flags);

    // Renames one specific link of a potentially multi-linked FRN (falls back to sole link or AddLink).
    bool RenameLink(uint64_t frn, uint64_t oldParentFrn, std::wstring_view oldName, uint64_t newParentFrn, std::wstring_view newName, uint8_t flags,
                    uint64_t lastWrite = 0);

    // Updates size and lastWrite on all links of frn and marks kFlagHasMetadata.
    bool UpdateMetadata(uint64_t frn, uint64_t size, uint64_t lastWrite);

    // Updates compact per-record size + mtime on all links of frn without allocating sparseMetadata_.
    bool UpdateCompactMetadata(uint64_t frn, uint64_t size, uint64_t lastWrite);

    // Clears kFlagHasMetadata on all links of frn and updates compact mtime if non-zero (for USN modify).
    bool InvalidateMetadataAndTouchMtime(uint64_t frn, uint64_t lastWriteFileTime);

    // Updates compact per-record mtime (1-minute resolution) on all links of frn without marking full metadata present.
    bool UpdateMtime(uint64_t frn, uint64_t lastWriteFileTime);
    bool UpdateMtimeMinutes(uint64_t frn, uint32_t mtimeMinutes);

    // Removes all records with frn using swap-remove to preserve dense scanning.
    bool Remove(uint64_t frn);

    // Removes a specific hard link (frn, parentFrn, name); if absent and FRN has only 1 link, removes that sole link.
    bool RemoveLink(uint64_t frn, uint64_t parentFrn, std::wstring_view name);

    // Tracks pending USN_REASON_RENAME_OLD_NAME -> USN_REASON_RENAME_NEW_NAME pairs for multi-link files.
    void RecordPendingRename(uint64_t frn, uint64_t oldParentFrn, std::wstring_view oldName);
    bool ConsumePendingRename(uint64_t frn, uint64_t& oldParentFrnOut, std::wstring& oldNameOut);
    void ClearPendingRename(uint64_t frn);

    // Reclaims unused string-pool space after heavy live updates.
    void CompactPool();

    // Compacts the string pool when wasted bytes exceed 1/3 of total allocated bytes.
    bool CompactPoolIfNeeded();

    uint32_t FindIndex(uint64_t frn) const;
    uint32_t FindLinkIndex(uint64_t frn, uint64_t parentFrn, std::wstring_view name) const;
    size_t CountLinks(uint64_t frn) const;
    const FileRecord* Find(uint64_t frn) const;
    uint64_t FrnAt(uint32_t recordIndex) const { return recordIndex < frns_.size() ? frns_[recordIndex] : 0ULL; }
    uint64_t ParentFrnOf(const FileRecord& rec) const;
    bool GetMetadataAt(uint32_t recordIndex, FileMetadata& out) const;
    bool GetMetadata(uint64_t frn, FileMetadata& out) const;
    uint64_t SizeAt(uint32_t recordIndex) const;
    bool HasSizeAt(uint32_t recordIndex) const;
    uint32_t MtimeMinutesAt(uint32_t recordIndex) const { return recordIndex < mtimeMinutes_.size() ? mtimeMinutes_[recordIndex] : 0u; }
    uint64_t MtimeFileTimeAt(uint32_t recordIndex) const { return MinutesToFileTime(MtimeMinutesAt(recordIndex)); }
    uint64_t MtimeFileTime(uint64_t frn) const;

    // Zero-copy pre-folded and original UTF-8 views of a record's filename.
    std::string_view FoldedNameOf(const FileRecord& rec) const { return pool_.View(rec.nameOffset, rec.nameLen); }
    std::string_view OrigNameOf(const FileRecord& rec) const
    {
        return pool_.OrigView(rec.nameOffset, rec.nameLen, (rec.flags & kFlagAscii) != 0, (rec.flags & kFlagFoldedSame) != 0);
    }
    std::wstring WideNameOf(const FileRecord& rec) const { return Utf8ToWide(OrigNameOf(rec), (rec.flags & kFlagAscii) != 0); }

    // Rebuilds full path on demand from the 32-bit parentIndex chain; returns empty/false if orphaned or cyclic.
    std::wstring BuildPath(uint64_t frn) const;
    std::wstring BuildPathForRecord(const FileRecord& rec) const;
    bool BuildPathInto(const FileRecord& rec, std::wstring& out) const;
    bool BuildDirectoryPathInto(uint64_t dirFrn, std::wstring& out) const;
    bool BuildDirectoryPathByIndexInto(uint32_t dirIndex, std::wstring& out) const;
    bool BuildFoldedDirectoryPathUtf8ByIndexInto(uint32_t dirIndex, std::string& out) const;

    const std::wstring& RootPath() const { return rootPath_; }
    const std::string& FoldedRootPathUtf8() const { return foldedRootPathUtf8_; }
    uint64_t RootFrn() const { return rootFrn_; }
    uint32_t VolumeSerial() const { return volumeSerial_; }
    uint64_t JournalId() const { return journalId_; }
    int64_t NextUsn() const { return nextUsn_; }
    void SetJournalState(uint64_t journalId, int64_t nextUsn)
    {
        journalId_ = journalId;
        nextUsn_ = nextUsn;
    }

    size_t Size() const { return records_.size(); }
    bool Empty() const { return records_.empty(); }
    const std::vector<FileRecord>& Records() const { return records_; }
    const std::vector<uint64_t>& Frns() const { return frns_; }
    const std::vector<uint32_t>& MtimeMinutes() const { return mtimeMinutes_; }
    const std::vector<uint32_t>& Size32() const { return size32_; }
    const std::unordered_map<uint64_t, uint64_t>* LargeSizes() const { return largeSizes_.get(); }
    const std::vector<FileMetadata>& DenseMetadata() const { return denseMetadata_; }
    const std::unordered_map<uint64_t, FileMetadata>* SparseMetadata() const { return sparseMetadata_.get(); }
    const ByteStringPool& Pool() const { return pool_; }
    size_t MemoryBytes() const;

private:
    static constexpr uint32_t kEmptySlot = 0xFFFFFFFFu;
    static constexpr uint32_t kTombstoneSlot = 0xFFFFFFFEu;

    struct PendingRenameEntry {
        uint64_t frn = 0;
        uint64_t oldParentFrn = 0;
        std::wstring oldName;
    };

    struct EncodedName {
        uint32_t offset = 0;
        uint16_t foldedLen = 0;
        uint8_t finalFlags = 0;
        uint8_t extLen = 0;
    };

    static uint64_t HashFrn(uint64_t frn);
    void EnsureBucketCapacity(size_t neededEntries);
    void Rehash(size_t newBucketCount);
    void InsertBucket(uint64_t frn, uint32_t recordIndex);
    size_t FindBucketSlot(uint64_t frn) const;
    size_t FindBucketSlotForIndex(uint64_t frn, uint32_t recordIndex) const;
    void CollectIndicesForFrn(uint64_t frn, std::vector<uint32_t>& out) const;
    uint32_t ResolveParentIndex(uint64_t parentFrn) const;
    void SetRecordParent(uint32_t idx, uint64_t parentFrn);
    void ResolveWaitingChildren(uint64_t folderFrn, uint32_t folderIdx);
    void ResetChildIndex();
    void EnsureChildIndex();
    void LinkChild(uint32_t idx, uint32_t parentIdx);
    void UnlinkChild(uint32_t idx, uint32_t parentIdx);
    void DetachChildrenOf(uint32_t parentIdx);
    void ReparentChildren(uint32_t oldParentIdx, uint32_t newParentIdx);
    EncodedName EncodeAndAppendName(std::wstring_view name, uint8_t baseFlags);
    void StoreMetadata(uint32_t recordIndex, uint64_t frn, bool hasMetadata, uint64_t size, uint64_t lastWrite);
    void StoreCompactSize(uint32_t recordIndex, uint64_t frn, uint64_t size);
    void UpdateRecordInPlace(uint32_t idx, uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t baseFlags, uint64_t size, uint64_t lastWrite);
    void AppendNewRecord(uint64_t frn, uint64_t parentFrn, std::wstring_view name, uint8_t baseFlags, uint64_t size, uint64_t lastWrite);
    bool RemoveAt(uint32_t idx);

    std::wstring rootPath_; // normalized without trailing backslash, e.g. L"C:" or L"C:\\Users\\Me\\Desktop"
    std::string foldedRootPathUtf8_;
    uint64_t rootFrn_ = 0;
    uint32_t volumeSerial_ = 0;
    uint64_t journalId_ = 0;
    int64_t nextUsn_ = 0;

    std::vector<FileRecord> records_;
    std::vector<uint64_t> frns_;              // parallel cold FRN array (never touched on hot query scan)
    std::vector<uint32_t> mtimeMinutes_;      // compact 4 B/record mtime (minutes since 1601 UTC; 0 = unknown)
    std::vector<uint32_t> size32_;            // compact 4 B/record exact size for MFT (< 4 GiB-1; kLargeSizeSentinel -> largeSizes_)
    std::unique_ptr<std::unordered_map<uint64_t, uint64_t>> largeSizes_;
    std::vector<FileMetadata> denseMetadata_; // allocated only when bulk-populated with 100ns mtime (e.g. directory walk)
    std::unique_ptr<std::unordered_map<uint64_t, FileMetadata>> sparseMetadata_;
    std::vector<uint32_t> buckets_;
    size_t tombstones_ = 0;
    ByteStringPool pool_;
    std::vector<uint64_t> bulkParentFrns_;
    bool bulkBuilding_ = false;
    std::unordered_map<uint32_t, uint64_t> unresolvedParents_;
    std::vector<PendingRenameEntry> pendingRenames_;
    bool childIndexBuilt_ = false;
    std::vector<uint32_t> prevSibling_;
    std::vector<uint32_t> nextSibling_;
    std::unordered_map<uint32_t, uint32_t> firstChild_;
};

} // namespace atrium::index
