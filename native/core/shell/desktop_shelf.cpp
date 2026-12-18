#include "shell/desktop_shelf.h"

#include "shell/shell_icon.h"
#include "settings.h"

#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cwctype>
#include <map>

namespace to {

namespace {

constexpr DWORD kDirSettleMs = 250;

DWORD WaitAndPumpSta(DWORD count, const HANDLE* handles, DWORD timeoutMs)
{
    auto pump = [] {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    };
    pump();
    const ULONGLONG deadline = timeoutMs == INFINITE ? 0 : (GetTickCount64() + timeoutMs);
    for (;;) {
        DWORD waitMs = INFINITE;
        if (timeoutMs != INFINITE) {
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline)
                return WAIT_TIMEOUT;
            waitMs = static_cast<DWORD>(deadline - now);
        }
        const DWORD r = MsgWaitForMultipleObjects(count, handles, FALSE, waitMs, QS_ALLINPUT);
        if (r != WAIT_OBJECT_0 + count)
            return r;
        pump();
    }
}

std::wstring Lower(std::wstring s)
{
    for (wchar_t& ch : s)
        ch = wchar_t(std::towlower(ch));
    return s;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id)
{
    PWSTR path = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path)) && path)
        out = path;
    CoTaskMemFree(path);
    return out;
}

// The desktop's entries (both folders by default), by name as Explorer would show them: no hidden or
// system files (desktop.ini), earlier entries taking precedence for the same name.
std::vector<ShelfItem> EnumerateDirs(const std::vector<std::wstring>& dirs)
{
    std::vector<ShelfItem> out;
    std::map<std::wstring, bool> seen;
    for (const std::wstring& dir : dirs) {
        if (dir.empty())
            continue;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        do {
            const std::wstring name = fd.cFileName;
            if (name == L"." || name == L".." || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
                continue;
            const bool folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            ShelfItem it;
            it.path = dir + L"\\" + name;
            it.kind = ShelfKindOf(name, folder);
            it.name = name;
            const std::wstring lower = Lower(name);
            if (!folder && (lower.ends_with(L".lnk") || lower.ends_with(L".url")))
                it.name = name.substr(0, name.size() - 4);
            it.modified = (int64_t(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
            if (seen.emplace(Lower(it.name) + (folder ? L"/" : L""), true).second)
                out.push_back(std::move(it));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::ranges::sort(out, [](const ShelfItem& a, const ShelfItem& b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS, a.name.c_str(), -1, b.name.c_str(), -1, nullptr, nullptr, 0) ==
               CSTR_LESS_THAN;
    });
    return out;
}

bool SameEntries(const std::vector<ShelfItem>& a, const std::vector<ShelfItem>& b)
{
    return std::ranges::equal(a, b, [](const ShelfItem& x, const ShelfItem& y) { return x.path == y.path && x.modified == y.modified; });
}

} // namespace

ShelfKind ShelfKindOf(const std::wstring& name, bool folder)
{
    if (folder)
        return ShelfKind::Folder;
    const std::wstring lower = Lower(name);
    const size_t dot = lower.find_last_of(L'.');
    const std::wstring ext = dot == std::wstring::npos ? L"" : lower.substr(dot + 1);
    static constexpr std::array<const wchar_t*, 6> kApps{L"lnk", L"url", L"exe", L"appref-ms", L"website", L"msc"};
    static constexpr std::array<const wchar_t*, 14> kPictures{L"jpg",  L"jpeg", L"png",  L"gif", L"bmp", L"webp", L"heic",
                                                              L"heif", L"tif",  L"tiff", L"svg", L"ico", L"raw",  L"avif"};
    static constexpr std::array<const wchar_t*, 9> kArchives{L"zip", L"rar", L"7z", L"tar", L"gz", L"bz2", L"xz", L"iso", L"cab"};
    static constexpr std::array<const wchar_t*, 22> kDocuments{L"doc", L"docx",  L"xls",     L"xlsx", L"ppt",  L"pptx", L"pdf", L"txt",
                                                               L"md",  L"rtf",   L"csv",     L"wps",  L"et",   L"dps",  L"odt", L"ods",
                                                               L"odp", L"pages", L"numbers", L"key",  L"epub", L"xmind"};
    auto in = [&](const auto& list) { return std::ranges::any_of(list, [&](const wchar_t* e) { return ext == e; }); };
    if (in(kApps))
        return ShelfKind::App;
    if (in(kPictures))
        return ShelfKind::Picture;
    if (in(kArchives))
        return ShelfKind::Archive;
    if (in(kDocuments))
        return ShelfKind::Document;
    return ShelfKind::Other;
}

DesktopShelf::DesktopShelf(HWND notify, UINT msg, std::vector<std::wstring> dirs)
    : notify_(notify),
      msg_(msg),
      dirs_(std::move(dirs)),
      wake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      iconWake_(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      thread_([this] { Run(); }),
      iconThread_([this] { LoadIcons(); })
{
}

DesktopShelf::~DesktopShelf()
{
    {
        std::lock_guard g(mu_);
        stop_ = true;
    }
    if (wake_)
        SetEvent(wake_);
    if (iconWake_)
        SetEvent(iconWake_);
    if (thread_.joinable())
        thread_.join();
    if (iconThread_.joinable())
        iconThread_.join();
    if (iconWake_)
        CloseHandle(iconWake_);
    if (wake_)
        CloseHandle(wake_);
}

void DesktopShelf::Request(FileRequest request)
{
    std::lock_guard g(mu_);
    requests_.push_back(std::move(request));
    if (wake_)
        SetEvent(wake_);
}

void DesktopShelf::SetActive(bool on, int px)
{
    {
        std::lock_guard g(mu_);
        if (active_ == on && px_ == px)
            return;
        active_ = on;
        ++generation_;
        read_ = false;
        if (px_ != px) {
            px_ = px;
            items_.clear(); // the icons again, at the new size
            read_ = false;
        }
    }
    if (wake_)
        SetEvent(wake_);
}

std::vector<ShelfItem> DesktopShelf::Latest() const
{
    std::lock_guard g(mu_);
    return items_;
}

bool DesktopShelf::Read() const
{
    std::lock_guard g(mu_);
    return read_;
}

// Shell extensions may block on thumbnails. They must never hold up restores,
// shutdown of the file worker, or changes to the organization rules.
void DesktopShelf::LoadIcons()
{
    if (!iconWake_)
        return;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    while (WaitAndPumpSta(1, &iconWake_, INFINITE) == WAIT_OBJECT_0) {
        std::vector<ShelfItem> snapshot;
        uint64_t generation;
        int px;
        {
            std::lock_guard lock(mu_);
            if (stop_)
                break;
            snapshot = items_;
            generation = generation_;
            px = px_;
        }
        bool dirty = false;
        for (size_t i = 0; i < snapshot.size(); ++i) {
            const auto& item = snapshot[i];
            if (item.icon)
                continue;
            IconImage image;
            const bool loaded = LoadShellImage(item.path, px, image, item.kind == ShelfKind::Picture);
            {
                std::lock_guard lock(mu_);
                if (stop_ || !active_ || generation != generation_)
                    break;
                if (loaded) {
                    items_[i].icon = std::make_shared<const IconImage>(std::move(image));
                    dirty = true;
                }
            }
            if (dirty && i % 6 == 5) {
                PostMessageW(notify_, msg_, 0, 0);
                dirty = false;
            }
        }
        if (dirty)
            PostMessageW(notify_, msg_, 0, 0);
    }
    if (SUCCEEDED(com))
        CoUninitialize();
}

void DesktopShelf::Run()
{
    if (!wake_)
        return;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const std::vector<std::wstring> dirs =
        dirs_.empty() ? std::vector<std::wstring>{KnownFolder(FOLDERID_Desktop), KnownFolder(FOLDERID_PublicDesktop)} : dirs_;
    // Test/development profiles must never organize the user's real desktop.
    const auto data = DataDirectory();
    const auto personal = DataDirectoryArgs().empty() ? dirs.front() : data + L"\\Desktop";
    FileOrganizer organizer(dirs_.empty() ? personal : L"", data);
    bool wasActive = false, first = true;
    std::vector<HANDLE> watches;
    constexpr DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
    for (;;) {
        int px = 0;
        bool active = false;
        std::vector<FileRequest> requests;
        {
            std::lock_guard lock(mu_);
            if (stop_)
                break;
            active = active_;
            requests.swap(requests_);
            px = px_;
        }
        std::vector<std::filesystem::path> stored;
        if (dirs_.empty() && (first || wasActive || active))
            stored = organizer.Sync(active, requests);
        first = false;
        wasActive = active;
        if (!active) {
            std::ranges::for_each(watches, FindCloseChangeNotification);
            watches.clear();
            if (WaitAndPumpSta(1, &wake_, INFINITE) == WAIT_FAILED)
                break;
            continue;
        }
        if (watches.empty()) {
            for (const std::wstring& dir : dirs)
                watches.push_back(FindFirstChangeNotificationW(dir.c_str(), FALSE, kFilter));
            std::erase(watches, INVALID_HANDLE_VALUE);
        }
        std::vector<ShelfItem> now = EnumerateDirs(dirs_);
        for (const auto& path : stored) {
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr))
                continue;
            ShelfItem item;
            item.name = path.filename().wstring();
            if (const std::wstring lower = Lower(item.name); lower.ends_with(L".lnk") || lower.ends_with(L".url"))
                item.name.resize(item.name.size() - 4);
            item.path = path.wstring();
            item.cell = path.parent_path().filename().wstring();
            item.kind = ShelfKindOf(item.name, (attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
            item.stored = true;
            item.modified = (int64_t(attr.ftLastWriteTime.dwHighDateTime) << 32) | attr.ftLastWriteTime.dwLowDateTime;
            now.push_back(std::move(item));
        }
        {
            std::lock_guard lock(mu_);
            if (stop_)
                break;
            if (!active_ || px != px_)
                continue;
            if (!read_ || !SameEntries(now, items_)) {
                std::map<std::wstring, const ShelfItem*> old;
                for (const auto& it : items_)
                    old[it.path] = &it;
                for (auto& it : now)
                    if (const auto found = old.find(it.path); found != old.end() && found->second->modified == it.modified)
                        it.icon = found->second->icon;
                ++generation_;
                items_ = std::move(now);
                read_ = true;
                PostMessageW(notify_, msg_, 0, 0);
                if (iconWake_)
                    SetEvent(iconWake_);
            }
        }
        std::vector<HANDLE> waits{wake_};
        waits.insert(waits.end(), watches.begin(), watches.end());
        const DWORD r = WaitAndPumpSta(static_cast<DWORD>(waits.size()), waits.data(), 1500);
        if (r == WAIT_FAILED)
            break;
        if (r == WAIT_OBJECT_0 || r == WAIT_TIMEOUT)
            continue;
        WaitAndPumpSta(1, &wake_, kDirSettleMs);
        std::erase_if(watches, [](HANDLE h) {
            bool broken = false;
            while (!broken && WaitForSingleObject(h, 0) == WAIT_OBJECT_0)
                broken = !FindNextChangeNotification(h);
            return broken && (FindCloseChangeNotification(h), true);
        });
    }
    std::ranges::for_each(watches, FindCloseChangeNotification);
    if (wasActive)
        organizer.Close();
    if (SUCCEEDED(com))
        CoUninitialize();
}

} // namespace to
