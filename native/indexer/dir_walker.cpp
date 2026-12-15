#include "dir_walker.h"

#include "device_notify.h"

#include <cstring>
#include <deque>
#include <utility>
#include <vector>

namespace atrium::index {

namespace {

constexpr DWORD kRdcBufferBytes = 64u * 1024u;
constexpr DWORD kRdcNotifyFilter =
    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;

struct ScopedFindHandle {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ScopedFindHandle(HANDLE h) : handle(h) {}
    ~ScopedFindHandle()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            FindClose(handle);
    }
    ScopedFindHandle(const ScopedFindHandle&) = delete;
    ScopedFindHandle& operator=(const ScopedFindHandle&) = delete;
};

struct ScopedWinHandle {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ScopedWinHandle(HANDLE h) : handle(h) {}
    ~ScopedWinHandle()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            CloseHandle(handle);
    }
    ScopedWinHandle(const ScopedWinHandle&) = delete;
    ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;
    bool Valid() const { return handle != INVALID_HANDLE_VALUE && handle != nullptr; }
};

struct ScopedBgPriority {
    bool active = false;
    explicit ScopedBgPriority(bool enable)
    {
        if (enable)
            active = SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN) != FALSE;
    }
    ~ScopedBgPriority()
    {
        if (active)
            SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    }
    ScopedBgPriority(const ScopedBgPriority&) = delete;
    ScopedBgPriority& operator=(const ScopedBgPriority&) = delete;
};

bool IsStopRequested(HANDLE stopEvent) { return stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT; }

bool IsDotOrDotDot(const wchar_t* name) { return name[0] == L'.' && (name[1] == L'\0' || (name[1] == L'.' && name[2] == L'\0')); }

std::wstring JoinPath(std::wstring_view base, std::wstring_view rel)
{
    if (rel.empty())
        return std::wstring(base);
    std::wstring out;
    out.reserve(base.size() + 1 + rel.size());
    out.assign(base);
    out.push_back(L'\\');
    out.append(rel);
    return out;
}

uint64_t PackFileTime(const FILETIME& ft) { return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime; }

std::wstring CleanRelativePath(std::wstring_view rel)
{
    while (!rel.empty() && (rel.front() == L'\\' || rel.front() == L'/'))
        rel.remove_prefix(1);
    while (!rel.empty() && (rel.back() == L'\\' || rel.back() == L'/'))
        rel.remove_suffix(1);
    std::wstring out(rel);
    for (wchar_t& c : out) {
        if (c == L'/')
            c = L'\\';
    }
    return out;
}

struct RdcEvent {
    DWORD action = 0;
    std::wstring relPath;
};

std::vector<RdcEvent> ParseRdcBuffer(const std::vector<uint8_t>& buffer, DWORD bytesReturned)
{
    std::vector<RdcEvent> events;
    size_t offset = 0;
    while (offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= bytesReturned) {
        FILE_NOTIFY_INFORMATION info{};
        std::memcpy(&info, buffer.data() + offset, offsetof(FILE_NOTIFY_INFORMATION, FileName));
        const size_t nameStart = offset + offsetof(FILE_NOTIFY_INFORMATION, FileName);
        if (info.FileNameLength > 0 && (info.FileNameLength & 1u) == 0 && nameStart + info.FileNameLength <= bytesReturned) {
            const auto* chars = reinterpret_cast<const wchar_t*>(buffer.data() + nameStart);
            events.push_back(RdcEvent{info.Action, std::wstring(chars, info.FileNameLength / sizeof(wchar_t))});
        }
        if (info.NextEntryOffset == 0 || offset + info.NextEntryOffset > bytesReturned)
            break;
        offset += info.NextEntryOffset;
    }
    return events;
}

void RebuildDirectoryIndex(std::wstring_view normalized, DirectoryIndex& index, std::shared_mutex& storeMutex, HANDLE stopEvent,
                           const std::function<void()>& onMutated)
{
    DirectoryIndex rebuilt;
    DirWalkOptions opts;
    opts.stopEvent = stopEvent;
    if (rebuilt.WalkFull(normalized, opts)) {
        std::unique_lock lock(storeMutex);
        index = std::move(rebuilt);
    }
    if (onMutated)
        onMutated();
}

template<class OnEntry>
void WalkDiskSubtree(std::wstring_view rootPath, uint64_t startParentFrn, std::wstring_view startRelDir, HANDLE stopEvent, OnEntry&& onEntry)
{
    struct PendingDir {
        uint64_t frn = 0;
        std::wstring relPath;
    };

    std::deque<PendingDir> queue;
    queue.push_back(PendingDir{startParentFrn, std::wstring(startRelDir)});

    while (!queue.empty()) {
        if (IsStopRequested(stopEvent))
            return;
        const PendingDir cur = std::move(queue.front());
        queue.pop_front();

        const std::wstring fullDir = JoinPath(rootPath, cur.relPath);
        const std::wstring pattern = fullDir + L"\\*";

        WIN32_FIND_DATAW data{};
        const ScopedFindHandle find(FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH));
        if (find.handle == INVALID_HANDLE_VALUE)
            continue;

        do {
            if (IsStopRequested(stopEvent))
                return;
            if (IsDotOrDotDot(data.cFileName))
                continue;

            const std::wstring_view name(data.cFileName);
            const bool isDir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            const bool isReparse = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            const uint8_t flags = FlagsFromWin32Attributes(data.dwFileAttributes, true);
            const uint64_t size = isDir ? 0 : ((static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow);
            const uint64_t mtime = PackFileTime(data.ftLastWriteTime);

            std::wstring childRel = cur.relPath.empty() ? std::wstring(name) : (cur.relPath + L"\\" + std::wstring(name));
            const uint64_t frn = onEntry(cur.frn, childRel, name, flags, size, mtime);

            if (isDir && !isReparse)
                queue.push_back(PendingDir{frn, std::move(childRel)});
        } while (FindNextFileW(find.handle, &data));
    }
}

void ApplyRdcBatchAndSubtrees(std::wstring_view normalized, const std::vector<RdcEvent>& events, DirectoryIndex& index, std::shared_mutex& storeMutex,
                              HANDLE stopEvent, std::wstring& pendingRenameOld, const std::function<void()>& onMutated)
{
    std::vector<std::wstring> newSubtrees;
    {
        std::unique_lock lock(storeMutex);
        for (const RdcEvent& ev : events)
            index.ApplyChange(ev.action, ev.relPath, pendingRenameOld, &newSubtrees);
        index.MutableStore().CompactPoolIfNeeded();
    }
    if (!newSubtrees.empty()) {
        std::vector<DirectoryIndex::WalkedSubtreeEntry> walked;
        for (const std::wstring& relDir : newSubtrees) {
            if (IsStopRequested(stopEvent))
                break;
            WalkDiskSubtree(normalized, 0, relDir, stopEvent,
                            [&walked](uint64_t, const std::wstring& childRel, std::wstring_view, uint8_t flags, uint64_t size, uint64_t mtime) {
                                walked.push_back(DirectoryIndex::WalkedSubtreeEntry{childRel, FoldString(childRel), flags, size, mtime});
                                return 0ULL;
                            });
        }
        if (!IsStopRequested(stopEvent) && !walked.empty()) {
            std::unique_lock lock(storeMutex);
            if (!IsStopRequested(stopEvent))
                index.IngestWalkedSubtree(walked);
        }
    }
    if (onMutated)
        onMutated();
}

} // namespace

bool DirectoryIndex::WalkFull(std::wstring_view rootPath, const DirWalkOptions& options)
{
    const ScopedBgPriority bg(options.backgroundIoPriority);
    const std::wstring normalized = NormalizeVolumeRoot(rootPath);
    if (normalized.empty())
        return false;

    const DWORD rootAttrs = GetFileAttributesW(normalized.c_str());
    if (rootAttrs == INVALID_FILE_ATTRIBUTES || (rootAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0)
        return false;

    // Declare DeviceHandleWatch BEFORE rootHandle so rootHandle closes first on Safe Eject.
    DeviceHandleWatch deviceWatch;
    const ScopedWinHandle rootHandle(options.stopEvent != nullptr ? CreateFileW(normalized.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                                                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr) :
                                                                    INVALID_HANDLE_VALUE);
    if (rootHandle.Valid() && options.stopEvent != nullptr)
        deviceWatch.Start(rootHandle.handle, options.stopEvent, options.onDeviceEvent);

    store_.Reset(normalized, kRootFrn, 0);
    store_.Reserve(4096, true);
    pathToFrn_ = std::make_unique<std::unordered_map<std::wstring, uint64_t>>();
    pathToFrn_->reserve(4096);
    nextFrn_ = 2;

    WalkSubtree(kRootFrn, L"", options.stopEvent);
    if (IsStopRequested(options.stopEvent))
        return false;
    store_.ShrinkToFit();
    return true;
}

void DirectoryIndex::WalkSubtree(uint64_t startParentFrn, std::wstring_view startRelDir, HANDLE stopEvent)
{
    WalkDiskSubtree(store_.RootPath(), startParentFrn, startRelDir, stopEvent,
                    [this](uint64_t parentFrn, const std::wstring& childRel, std::wstring_view name, uint8_t flags, uint64_t size, uint64_t mtime) {
                        auto [it, inserted] = pathToFrn_->try_emplace(FoldString(childRel), nextFrn_);
                        if (inserted)
                            ++nextFrn_;
                        store_.Upsert(it->second, parentFrn, name, flags, size, mtime);
                        return it->second;
                    });
}

uint64_t DirectoryIndex::EnsureDirectoryChain(std::wstring_view relDir)
{
    if (relDir.empty())
        return kRootFrn;
    const std::wstring folded = FoldString(relDir);
    const auto it = pathToFrn_->find(folded);
    if (it != pathToFrn_->end())
        return it->second;

    const size_t slash = relDir.rfind(L'\\');
    const uint64_t parentFrn = (slash == std::wstring_view::npos) ? kRootFrn : EnsureDirectoryChain(relDir.substr(0, slash));
    const std::wstring_view segName = (slash == std::wstring_view::npos) ? relDir : relDir.substr(slash + 1);

    const std::wstring fullPath = JoinPath(store_.RootPath(), relDir);
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    uint8_t flags = kFlagFolder;
    uint64_t mtime = 0;
    if (GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &attrs)) {
        flags = FlagsFromWin32Attributes(attrs.dwFileAttributes | FILE_ATTRIBUTE_DIRECTORY, true);
        mtime = PackFileTime(attrs.ftLastWriteTime);
    }

    const uint64_t frn = nextFrn_++;
    (*pathToFrn_)[folded] = frn;
    store_.Upsert(frn, parentFrn, segName, flags, 0, mtime);
    return frn;
}

void DirectoryIndex::IngestWalkedSubtree(const std::vector<WalkedSubtreeEntry>& entries)
{
    if (!pathToFrn_)
        pathToFrn_ = std::make_unique<std::unordered_map<std::wstring, uint64_t>>();

    for (const WalkedSubtreeEntry& entry : entries) {
        const std::wstring_view rel(entry.relPath);
        const size_t slash = rel.rfind(L'\\');
        const uint64_t parentFrn = (slash == std::wstring_view::npos) ? kRootFrn : EnsureDirectoryChain(rel.substr(0, slash));
        const std::wstring_view name = (slash == std::wstring_view::npos) ? rel : rel.substr(slash + 1);

        uint64_t frn = 0;
        const auto existing = pathToFrn_->find(entry.foldedRelPath);
        if (existing != pathToFrn_->end()) {
            frn = existing->second;
        } else {
            frn = nextFrn_++;
            (*pathToFrn_)[entry.foldedRelPath] = frn;
        }
        store_.Upsert(frn, parentFrn, name, entry.flags, entry.size, entry.mtime);
    }
    store_.CompactPoolIfNeeded();
}

void DirectoryIndex::RemoveSubtreeByRelPath(std::wstring_view foldedRel)
{
    if (!pathToFrn_ || foldedRel.empty())
        return;
    const auto it = pathToFrn_->find(std::wstring(foldedRel));
    if (it == pathToFrn_->end())
        return;

    const FileRecord* rec = store_.Find(it->second);
    const bool isFolder = (rec != nullptr) && ((rec->flags & kFlagFolder) != 0);
    if (!isFolder) {
        store_.Remove(it->second);
        pathToFrn_->erase(it);
        return;
    }

    const std::wstring prefix = std::wstring(foldedRel) + L"\\";
    std::vector<std::wstring> toErase;
    for (const auto& [key, frn] : *pathToFrn_) {
        if (key == foldedRel || key.starts_with(prefix)) {
            store_.Remove(frn);
            toErase.push_back(key);
        }
    }
    for (const std::wstring& k : toErase)
        pathToFrn_->erase(k);
}

void DirectoryIndex::RenameSubtreePathKeys(std::wstring_view oldFoldedRel, std::wstring_view newFoldedRel, bool isFolder)
{
    if (!pathToFrn_ || oldFoldedRel == newFoldedRel)
        return;
    if (!isFolder) {
        const auto it = pathToFrn_->find(std::wstring(oldFoldedRel));
        if (it != pathToFrn_->end()) {
            const uint64_t frn = it->second;
            pathToFrn_->erase(it);
            (*pathToFrn_)[std::wstring(newFoldedRel)] = frn;
        }
        return;
    }

    const std::wstring oldPrefix = std::wstring(oldFoldedRel) + L"\\";
    std::vector<std::pair<std::wstring, std::pair<std::wstring, uint64_t>>> moved;
    for (const auto& [key, frn] : *pathToFrn_) {
        if (key == oldFoldedRel) {
            moved.push_back({key, {std::wstring(newFoldedRel), frn}});
        } else if (key.starts_with(oldPrefix)) {
            std::wstring remapped = std::wstring(newFoldedRel) + key.substr(oldFoldedRel.size());
            moved.push_back({key, {std::move(remapped), frn}});
        }
    }
    for (const auto& [oldKey, pairVal] : moved)
        pathToFrn_->erase(oldKey);
    for (auto& [oldKey, pairVal] : moved)
        (*pathToFrn_)[std::move(pairVal.first)] = pairVal.second;
}

void DirectoryIndex::UpsertFromDisk(std::wstring_view relPath, bool walkIfNewDir, std::vector<std::wstring>* newSubtreesOut)
{
    if (!pathToFrn_)
        pathToFrn_ = std::make_unique<std::unordered_map<std::wstring, uint64_t>>();

    const std::wstring fullPath = JoinPath(store_.RootPath(), relPath);
    WIN32_FILE_ATTRIBUTE_DATA attrs{};
    if (!GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &attrs))
        return;

    const size_t slash = relPath.rfind(L'\\');
    const uint64_t parentFrn = (slash == std::wstring_view::npos) ? kRootFrn : EnsureDirectoryChain(relPath.substr(0, slash));
    const std::wstring_view name = (slash == std::wstring_view::npos) ? relPath : relPath.substr(slash + 1);
    const bool isDir = (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool isReparse = (attrs.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    const uint8_t flags = FlagsFromWin32Attributes(attrs.dwFileAttributes, true);
    const uint64_t size = isDir ? 0 : ((static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow);
    const uint64_t mtime = PackFileTime(attrs.ftLastWriteTime);

    const std::wstring foldedRel = FoldString(relPath);
    const auto it = pathToFrn_->find(foldedRel);
    const bool existed = (it != pathToFrn_->end());
    const uint64_t frn = existed ? it->second : nextFrn_++;
    if (!existed)
        (*pathToFrn_)[foldedRel] = frn;
    store_.Upsert(frn, parentFrn, name, flags, size, mtime);

    if (walkIfNewDir && isDir && !isReparse && !existed) {
        if (newSubtreesOut != nullptr)
            newSubtreesOut->emplace_back(relPath);
        else
            WalkSubtree(frn, relPath, nullptr);
    }
}

void DirectoryIndex::ApplyChange(DWORD action, std::wstring_view rawRelPath, std::wstring& pendingRenameOldRel, std::vector<std::wstring>* newSubtreesOut)
{
    const std::wstring relPath = CleanRelativePath(rawRelPath);
    if (relPath.empty())
        return;

    if (action == FILE_ACTION_REMOVED) {
        RemoveSubtreeByRelPath(FoldString(relPath));
        return;
    }
    if (action == FILE_ACTION_RENAMED_OLD_NAME) {
        pendingRenameOldRel = relPath;
        return;
    }
    if (action == FILE_ACTION_RENAMED_NEW_NAME) {
        const std::wstring oldRel = std::move(pendingRenameOldRel);
        pendingRenameOldRel.clear();
        const std::wstring oldFolded = FoldString(oldRel);
        if (oldRel.empty() || !pathToFrn_) {
            UpsertFromDisk(relPath, true, newSubtreesOut);
            return;
        }
        const auto it = pathToFrn_->find(oldFolded);
        if (it == pathToFrn_->end()) {
            UpsertFromDisk(relPath, true, newSubtreesOut);
            return;
        }
        const uint64_t frn = it->second;
        const size_t slash = relPath.rfind(L'\\');
        const uint64_t newParentFrn = (slash == std::wstring_view::npos) ? kRootFrn : EnsureDirectoryChain(relPath.substr(0, slash));
        const std::wstring_view newName = (slash == std::wstring_view::npos) ? std::wstring_view(relPath) : std::wstring_view(relPath).substr(slash + 1);
        const FileRecord* existing = store_.Find(frn);
        uint8_t flags = existing ? existing->flags : 0;
        uint64_t size = 0;
        uint64_t mtime = 0;
        const std::wstring fullPath = JoinPath(store_.RootPath(), relPath);
        WIN32_FILE_ATTRIBUTE_DATA attrs{};
        if (GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &attrs)) {
            const bool isDir = (attrs.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            flags = FlagsFromWin32Attributes(attrs.dwFileAttributes, true);
            size = isDir ? 0 : ((static_cast<uint64_t>(attrs.nFileSizeHigh) << 32) | attrs.nFileSizeLow);
            mtime = PackFileTime(attrs.ftLastWriteTime);
        }
        store_.Upsert(frn, newParentFrn, newName, flags, size, mtime);
        RenameSubtreePathKeys(oldFolded, FoldString(relPath), (flags & kFlagFolder) != 0);
        return;
    }
    if (action == FILE_ACTION_ADDED) {
        UpsertFromDisk(relPath, true, newSubtreesOut);
        return;
    }
    if (action == FILE_ACTION_MODIFIED)
        UpsertFromDisk(relPath, false, newSubtreesOut);
}

void RunDirectoryWatchLoop(std::wstring_view rootPath, DirectoryIndex& index, std::shared_mutex& storeMutex, HANDLE stopEvent,
                           const std::function<void()>& onMutated, const std::function<void(bool queryRemove, bool failed)>& onDeviceEvent,
                           HANDLE watchReadyEvent)
{
    const std::wstring normalized = NormalizeVolumeRoot(rootPath);
    if (normalized.empty() || stopEvent == nullptr)
        return;

    // Declare DeviceHandleWatch BEFORE dirHandle so dirHandle closes BEFORE watch unregisters on Safe Eject.
    DeviceHandleWatch deviceWatch;
    const ScopedWinHandle dirHandle(CreateFileW(normalized.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                                OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr));
    if (!dirHandle.Valid())
        return;
    deviceWatch.Start(dirHandle.handle, stopEvent, onDeviceEvent);

    const ScopedWinHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ioEvent.Valid())
        return;

    std::vector<uint8_t> buffer(kRdcBufferBytes);
    std::wstring pendingRenameOld;
    HANDLE handles[2] = {ioEvent.handle, stopEvent};
    bool signaledReady = false;

    while (!IsStopRequested(stopEvent)) {
        OVERLAPPED ov{};
        ov.hEvent = ioEvent.handle;
        ResetEvent(ioEvent.handle);

        DWORD bytes = 0;
        const BOOL started =
            ReadDirectoryChangesW(dirHandle.handle, buffer.data(), static_cast<DWORD>(buffer.size()), TRUE, kRdcNotifyFilter, nullptr, &ov, nullptr);
        if (!started) {
            const DWORD err = GetLastError();
            if (err == ERROR_NOTIFY_ENUM_DIR) {
                RebuildDirectoryIndex(normalized, index, storeMutex, stopEvent, onMutated);
                continue;
            }
            if (err != ERROR_IO_PENDING)
                break;
        }

        if (!signaledReady && watchReadyEvent != nullptr) {
            SetEvent(watchReadyEvent);
            signaledReady = true;
        }

        const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (wait != WAIT_OBJECT_0) {
            CancelIoEx(dirHandle.handle, &ov);
            GetOverlappedResult(dirHandle.handle, &ov, &bytes, TRUE);
            break;
        }

        if (!GetOverlappedResult(dirHandle.handle, &ov, &bytes, FALSE)) {
            if (GetLastError() == ERROR_NOTIFY_ENUM_DIR) {
                RebuildDirectoryIndex(normalized, index, storeMutex, stopEvent, onMutated);
                continue;
            }
            break;
        }

        if (bytes == 0) {
            RebuildDirectoryIndex(normalized, index, storeMutex, stopEvent, onMutated);
            continue;
        }

        const std::vector<RdcEvent> events = ParseRdcBuffer(buffer, bytes);
        if (!events.empty())
            ApplyRdcBatchAndSubtrees(normalized, events, index, storeMutex, stopEvent, pendingRenameOld, onMutated);
    }
}

} // namespace atrium::index
