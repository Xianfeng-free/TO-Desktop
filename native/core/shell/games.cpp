#include "shell/games.h"

#include "win32_path.h"

#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwchar>
#include <atomic>
#include <condition_variable>
#include <cwctype>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace atrium {

namespace {

// Library folders of the game stores (folded): what runs from under them is a game.
constexpr const wchar_t* kStoreFolders[] = {L"\\steamapps\\common\\", L"\\epic games\\",      L"\\xboxgames\\",
                                            L"\\riot games\\",        L"\\gog games\\",       L"\\gog galaxy\\games\\",
                                            L"\\wegameapps\\",        L"\\hoyoplay\\games\\", L"\\ubisoft game launcher\\games\\",
                                            L"\\ea games\\"};
// Not games, though installed under a game store folder: launchers and utilities like any other app.
constexpr const wchar_t* kStoreApps[] = {L"\\steamapps\\common\\wallpaper_engine\\",
                                         L"\\steamapps\\common\\steamworks shared\\",
                                         L"\\epic games\\launcher\\",
                                         L"\\epic games\\epic online services\\",
                                         L"\\epic games\\directxredist\\",
                                         L"\\riot games\\riot client\\"};
constexpr ULONGLONG kStoreReadMs = 30000;   // Game Bar's list, refreshed asynchronously at most this often
constexpr ULONGLONG kPidHitTtlMs = 2000;    // short TTL on PID hits so recycled PIDs expire promptly
constexpr ULONGLONG kPidMissTtlMs = 1500;   // short TTL on negative/empty lookups

struct PidEntry {
    std::wstring path;
    bool isGame = false;
    ULONGLONG expiresAt = 0;
    uint64_t gen = 0;
};

std::mutex g_lock;
std::vector<std::wstring> g_user, g_known; // folded paths: marked by the user; Game Bar's
ULONGLONG g_knownAt = 0;
uint64_t g_gen = 1;
bool g_refreshing = false;
std::unordered_map<DWORD, PidEntry> g_byPid;

std::wstring Fold(std::wstring s)
{
    std::ranges::transform(s, s.begin(), [](wchar_t c) { return wchar_t(std::towlower(c)); });
    return s;
}

// Game Bar's games: HKCU\System\GameConfigStore\Children\*\MatchedExeFullPath.
std::vector<std::wstring> ReadGameBarList(const std::atomic<bool>& stop)
{
    std::vector<std::wstring> paths;
    HKEY children = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"System\\GameConfigStore\\Children", 0, KEY_READ, &children) != ERROR_SUCCESS)
        return paths;
    wchar_t name[256];
    for (DWORD i = 0; !stop.load(); ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(children, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            break;
        wchar_t path[MAX_PATH * 2] = {};
        DWORD size = sizeof(path);
        if (RegGetValueW(children, name, L"MatchedExeFullPath", RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS && path[0])
            paths.push_back(Fold(path));
    }
    RegCloseKey(children);
    return paths;
}

struct GameStoreWorker {
    std::mutex wakeLock;
    std::condition_variable cv;
    std::atomic<bool> stop{false};
    bool pending = false;
    std::thread thread;

    GameStoreWorker() = default;
    GameStoreWorker(const GameStoreWorker&) = delete;
    GameStoreWorker& operator=(const GameStoreWorker&) = delete;

    ~GameStoreWorker()
    {
        {
            std::lock_guard g(wakeLock);
            stop = true;
        }
        cv.notify_all();
        if (thread.joinable())
            thread.join();
    }
};

GameStoreWorker& StoreWorker()
{
    static GameStoreWorker worker;
    return worker;
}

void StoreWorkerLoop(GameStoreWorker& w)
{
    for (;;) {
        {
            std::unique_lock lk(w.wakeLock);
            w.cv.wait(lk, [&w] { return w.stop.load() || w.pending; });
            if (w.stop.load())
                return;
            w.pending = false;
        }
        std::vector<std::wstring> paths = ReadGameBarList(w.stop);
        if (w.stop.load())
            return;
        const ULONGLONG now = GetTickCount64();
        std::lock_guard g(g_lock);
        g_knownAt = now ? now : 1;
        if (paths != g_known) {
            g_known = std::move(paths);
            ++g_gen;
        }
        g_refreshing = false;
    }
}

void RequestStoreRefresh()
{
    GameStoreWorker& w = StoreWorker();
    std::lock_guard g(w.wakeLock);
    if (w.stop.load())
        return;
    w.pending = true;
    if (!w.thread.joinable())
        w.thread = std::thread([&w] { StoreWorkerLoop(w); });
    w.cv.notify_one();
}

bool IsExcludedStoreAppFolded(std::wstring_view foldedPath)
{
    return !foldedPath.empty() && std::ranges::any_of(kStoreApps, [&](const wchar_t* f) { return foldedPath.find(f) != std::wstring_view::npos; });
}

bool IsStoreGameFolded(std::wstring_view foldedPath)
{
    if (foldedPath.empty() || IsExcludedStoreAppFolded(foldedPath))
        return false;
    return std::ranges::any_of(kStoreFolders, [&](const wchar_t* f) { return foldedPath.find(f) != std::wstring_view::npos; });
}

bool IsGamePath(const std::wstring& path)
{
    if (path.empty() || IsExcludedStoreAppFolded(path))
        return false;
    if (IsStoreGameFolded(path))
        return true;
    auto matches = [&](const std::wstring& entry) { return entry.ends_with(L'\\') ? path.starts_with(entry) : path == entry; };
    return std::ranges::any_of(g_known, matches) || std::ranges::any_of(g_user, matches);
}

std::wstring ProgramOf(DWORD pid) { return Fold(BestEffortProcessImagePath(pid)); }

bool Exclusive()
{
    QUERY_USER_NOTIFICATION_STATE state{};
    return SUCCEEDED(SHQueryUserNotificationState(&state)) && state == QUNS_RUNNING_D3D_FULL_SCREEN;
}

} // namespace

void SetUserGames(const std::vector<std::wstring>& entries)
{
    std::vector<std::wstring> paths;
    for (const std::wstring& e : entries)
        if (e.find(L'\\') != std::wstring::npos)
            paths.push_back(Fold(e));
    bool needRefresh = false;
    {
        std::lock_guard g(g_lock);
        if (paths != g_user) {
            g_user = std::move(paths);
            ++g_gen;
        }
        if (!g_knownAt && !g_refreshing) {
            g_refreshing = true;
            needRefresh = true;
        }
    }
    if (needRefresh)
        RequestStoreRefresh();
}

bool IsGameWindow(HWND window)
{
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || pid == GetCurrentProcessId())
        return false;
    const ULONGLONG now = GetTickCount64();
    bool needRefresh = false;
    {
        std::lock_guard g(g_lock);
        if (const auto it = g_byPid.find(pid); it != g_byPid.end() && IsGamePidCacheValid(now, it->second.expiresAt, it->second.gen, g_gen))
            return it->second.isGame;
        if (!g_refreshing && (!g_knownAt || now - g_knownAt > kStoreReadMs)) {
            g_refreshing = true;
            needRefresh = true;
        }
    }
    if (needRefresh)
        RequestStoreRefresh();
    const std::wstring path = ProgramOf(pid);
    std::lock_guard g(g_lock);
    const bool isGame = IsGamePath(path);
    if (g_byPid.size() > 512) {
        std::erase_if(g_byPid, [&](const auto& kv) { return !IsGamePidCacheValid(now, kv.second.expiresAt, kv.second.gen, g_gen); });
        if (g_byPid.size() > 512)
            g_byPid.clear();
    }
    const ULONGLONG ttl = path.empty() ? kPidMissTtlMs : kPidHitTtlMs;
    g_byPid.insert_or_assign(pid, PidEntry{path, isGame, now + ttl, g_gen});
    return isGame;
}

std::wstring GameListEntry(HWND window)
{
    DWORD pid = 0;
    if (!window || !GetWindowThreadProcessId(window, &pid) || pid == GetCurrentProcessId() || !IsGameWindow(window))
        return {};
    std::wstring raw = BestEffortProcessImagePath(pid);
    const std::wstring path = Fold(raw); // same length: positions in it are positions in raw
    if (path.empty())
        return {};
    {
        std::lock_guard g(g_lock);
        if (std::ranges::any_of(g_user, [&](const std::wstring& e) { return e.ends_with(L'\\') ? path.starts_with(e) : path == e; }))
            return {};
    }
    for (const wchar_t* f : kStoreFolders)
        if (const size_t at = path.find(f); at != std::wstring::npos)
            if (const size_t end = path.find(L'\\', at + std::wcslen(f)); end != std::wstring::npos)
                return raw.substr(0, end + 1);
    return raw;
}

bool IsExcludedStoreAppPath(std::wstring_view path) { return IsExcludedStoreAppFolded(Fold(std::wstring(path))); }

bool IsStoreGamePath(std::wstring_view path) { return IsStoreGameFolded(Fold(std::wstring(path))); }

bool GameInFront(HMONITOR monitor)
{
    HWND fg = GetForegroundWindow();
    HWND root = fg ? GetAncestor(fg, GA_ROOT) : nullptr;
    if (!root || IsIconic(root) || MonitorFromWindow(root, MONITOR_DEFAULTTONULL) != monitor)
        return false;
    DWORD pid = 0;
    if (!GetWindowThreadProcessId(root, &pid) || pid == GetCurrentProcessId())
        return false;
    if (Exclusive())
        return true;
    if (!IsGameWindow(root))
        return false;
    MONITORINFO mi{sizeof(mi)};
    RECT r{};
    if (!GetMonitorInfoW(monitor, &mi) || !GetWindowRect(root, &r))
        return false;
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(root, GWL_STYLE));
    return IsFullscreenGameBounds(r, mi.rcMonitor, style, IsZoomed(root) != FALSE);
}

std::uint32_t FindRunningGamePid(const std::vector<HWND>& windows)
{
    if (HWND fg = GetForegroundWindow()) {
        HWND root = GetAncestor(fg, GA_ROOT);
        if (root && !IsIconic(root)) {
            DWORD pid = 0;
            if (GetWindowThreadProcessId(root, &pid) && pid != 0 && pid != GetCurrentProcessId()) {
                if (Exclusive() || IsGameWindow(root))
                    return static_cast<std::uint32_t>(pid);
            }
        }
    }
    for (HWND hwnd : windows) {
        if (!hwnd || !IsWindow(hwnd))
            continue;
        HWND root = GetAncestor(hwnd, GA_ROOT);
        if (!root)
            root = hwnd;
        DWORD pid = 0;
        if (!GetWindowThreadProcessId(root, &pid) || pid == 0 || pid == GetCurrentProcessId())
            continue;
        if (IsGameWindow(root))
            return static_cast<std::uint32_t>(pid);
    }
    return 0;
}

bool IsProcessAlive(std::uint32_t pid, HANDLE processHandle)
{
    if (pid == 0)
        return false;
    if (processHandle) {
        const DWORD wait = WaitForSingleObject(processHandle, 0);
        if (wait == WAIT_TIMEOUT)
            return true;
        if (wait == WAIT_OBJECT_0)
            return false;
        DWORD code = 0;
        return GetExitCodeProcess(processHandle, &code) && code == STILL_ACTIVE;
    }
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (h) {
        const DWORD wait = WaitForSingleObject(h, 0);
        CloseHandle(h);
        if (wait == WAIT_TIMEOUT)
            return true;
        if (wait == WAIT_OBJECT_0)
            return false;
    }
    if (GetLastError() == ERROR_ACCESS_DENIED) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE)
            return true;
        PROCESSENTRY32W pe{sizeof(pe)};
        bool found = false;
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            if (pe.th32ProcessID == static_cast<DWORD>(pid)) {
                found = true;
                break;
            }
        }
        CloseHandle(snap);
        return found;
    }
    return false;
}

} // namespace atrium
