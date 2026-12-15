// Per-user (SID-isolated) bounded frecency table with atomic checksummed persistence and L1 Bloom prefilter.
#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace atrium::index {

inline constexpr size_t kMaxFrecencyEntries = 2000u;
inline constexpr uint32_t kFrecencyMagic = 0x43524641u; // "AFRC"
inline constexpr uint32_t kFrecencyVersion = 1u;
inline constexpr int32_t kMaxFrecencyBonus = 15000;

struct FrecencyEntry {
    uint32_t openCount = 0;
    uint64_t lastOpened = 0; // UTC FILETIME
};

// Normalizes path separators ('/' -> '\'), trims trailing slashes, and folds to UTF-8 matching VolumeStore paths.
std::string NormalizeFrecencyPathUtf8(std::wstring_view rawPath);

// Strict allowlist for Windows SID strings used as filenames (e.g. "S-1-5-21-..."), preventing path traversal.
bool IsValidSidFileStem(std::wstring_view sid);

// Decaying frecency boost (+9000 on first recent open up to +15000 cap, 14-day recency half-life).
int32_t ComputeFrecencyBonus(uint32_t openCount, uint64_t lastOpenedFileTime, uint64_t nowFileTime);

// Immutable thread-safe snapshot consumed by ExecuteQuery during parallel scans.
class FrecencySnapshot {
public:
    FrecencySnapshot() = default;
    explicit FrecencySnapshot(std::unordered_map<std::string, FrecencyEntry> entries);

    bool Empty() const { return entries_.empty(); }
    size_t Size() const { return entries_.size(); }

    // Fast L1-resident Bloom prefilter on folded UTF-8 leaf filename (rejects ~99.9% of non-boosted records in ~1ns).
    bool MightMatchLeaf(std::string_view foldedLeafUtf8) const;

    // Returns the frecency score bonus for a folded UTF-8 full path (0 if absent).
    int32_t BonusForFoldedPath(std::string_view foldedPathUtf8, uint64_t nowFileTime) const;

    const std::unordered_map<std::string, FrecencyEntry>& Entries() const { return entries_; }

private:
    static uint64_t HashLeafUtf8(std::string_view leaf, uint64_t seed);

    std::array<uint64_t, 32> leafBloom_{}; // 2048-bit (256-byte) Bloom filter
    std::unordered_map<std::string, FrecencyEntry> entries_;
};

// Bounded single-user frecency table with eviction and atomic checksummed disk persistence.
class FrecencyTable {
public:
    explicit FrecencyTable(size_t maxEntries = kMaxFrecencyEntries);

    void NoteOpened(std::wstring_view rawPath, uint64_t nowFileTime = 0);
    std::shared_ptr<const FrecencySnapshot> Snapshot() const;
    size_t Size() const { return entries_.size(); }
    bool Empty() const { return entries_.empty(); }

    bool SaveToFile(std::wstring_view filePath, DWORD* errorOut = nullptr) const;
    bool LoadFromFile(std::wstring_view filePath, DWORD* errorOut = nullptr);

private:
    void EvictLowestScoring(uint64_t nowFileTime);
    void RebuildSnapshot();

    size_t maxEntries_ = kMaxFrecencyEntries;
    std::unordered_map<std::string, FrecencyEntry> entries_;
    std::shared_ptr<const FrecencySnapshot> cachedSnapshot_;
};

// Thread-safe per-SID frecency coordinator persisting <cacheDir>\frecency\<SID>.frec inside LocalSystem's cache dir.
class FrecencyManager {
public:
    explicit FrecencyManager(std::wstring cacheDir = {}, size_t maxEntriesPerUser = kMaxFrecencyEntries);
    ~FrecencyManager() = default;
    FrecencyManager(const FrecencyManager&) = delete;
    FrecencyManager& operator=(const FrecencyManager&) = delete;

    std::wstring FilePathForSid(std::wstring_view clientSid) const;
    void NoteOpened(std::wstring_view clientSid, std::wstring_view path, uint64_t nowFileTime = 0);
    std::shared_ptr<const FrecencySnapshot> SnapshotForSid(std::wstring_view clientSid);

private:
    FrecencyTable& LoadOrCreateLocked(const std::wstring& sid);

    std::wstring cacheDir_;
    size_t maxEntriesPerUser_ = kMaxFrecencyEntries;
    mutable std::shared_mutex mutex_;
    std::unordered_map<std::wstring, FrecencyTable> bySid_;
};

} // namespace atrium::index
