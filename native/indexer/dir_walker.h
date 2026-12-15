// Non-NTFS and user-folder directory walker (FindFirstFileExW LARGE_FETCH) and ReadDirectoryChangesW watcher.
#pragma once

#include "volume_store.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace atrium::index {

struct DirWalkOptions {
    bool backgroundIoPriority = true;
    HANDLE stopEvent = nullptr;
    std::function<void(bool queryRemove, bool failed)> onDeviceEvent;
};

// Owns a VolumeStore populated by directory walking and keeps a relative-path map for live RDC updates.
class DirectoryIndex {
public:
    static constexpr uint64_t kRootFrn = 1;

    DirectoryIndex() = default;
    ~DirectoryIndex() = default;
    DirectoryIndex(const DirectoryIndex&) = delete;
    DirectoryIndex& operator=(const DirectoryIndex&) = delete;
    DirectoryIndex(DirectoryIndex&&) noexcept = default;
    DirectoryIndex& operator=(DirectoryIndex&&) noexcept = default;

    struct WalkedSubtreeEntry {
        std::wstring relPath;
        std::wstring foldedRelPath;
        uint8_t flags = 0;
        uint64_t size = 0;
        uint64_t mtime = 0;
    };

    // Walks rootPath recursively (skipping reparse-point directories) and populates the internal VolumeStore.
    bool WalkFull(std::wstring_view rootPath, const DirWalkOptions& options = {});

    // Inserts pre-walked subtree entries into this DirectoryIndex (caller holds exclusive storeMutex).
    void IngestWalkedSubtree(const std::vector<WalkedSubtreeEntry>& entries);

    // Applies a single FILE_NOTIFY_INFORMATION event (relative to rootPath).
    // If newSubtreesOut is provided, newly added directories are appended to it instead of walking inline.
    void ApplyChange(DWORD action, std::wstring_view relPath, std::wstring& pendingRenameOldRel, std::vector<std::wstring>* newSubtreesOut = nullptr);

    const VolumeStore& Store() const { return store_; }
    VolumeStore& MutableStore() { return store_; }
    const std::wstring& RootPath() const { return store_.RootPath(); }

private:
    uint64_t EnsureDirectoryChain(std::wstring_view relDir);
    void WalkSubtree(uint64_t startParentFrn, std::wstring_view startRelDir, HANDLE stopEvent);
    void RemoveSubtreeByRelPath(std::wstring_view foldedRel);
    void RenameSubtreePathKeys(std::wstring_view oldFoldedRel, std::wstring_view newFoldedRel, bool isFolder);
    void UpsertFromDisk(std::wstring_view relPath, bool walkIfNewDir, std::vector<std::wstring>* newSubtreesOut);

    VolumeStore store_;
    std::unique_ptr<std::unordered_map<std::wstring, uint64_t>> pathToFrn_;
    uint64_t nextFrn_ = 2;
};

// Runs a blocking ReadDirectoryChangesW loop until stopEvent is signaled or the device is ejected/removed.
// Acquires storeMutex exclusively only while applying a batch or swapping after buffer overflow.
void RunDirectoryWatchLoop(std::wstring_view rootPath, DirectoryIndex& index, std::shared_mutex& storeMutex, HANDLE stopEvent,
                           const std::function<void()>& onMutated = {}, const std::function<void(bool queryRemove, bool failed)>& onDeviceEvent = {},
                           HANDLE watchReadyEvent = nullptr);

} // namespace atrium::index
