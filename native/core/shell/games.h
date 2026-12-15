// Games, for everything that must keep out of their way: Windows' Game Bar's list of games (the
// GameConfigStore, by program path), programs under the game stores' library folders, the folders and
// programs the user marked for Stage Manager (stageExcluded paths: the settings app's "find games"), and
// any app holding the screen exclusively (Direct3D full screen). A game in front filling its screen (full
// screen or borderless) brings nothing up over it from the pointer, and Stage Manager never
// puts its windows away. Cheap enough per call: program paths are cached by process.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

// Pure predicate: whether a window with `windowRect` and `style` is a borderless/fullscreen game window
// covering `monitorRect` (rejecting captioned maximized windows).
inline bool IsFullscreenGameBounds(const RECT& windowRect, const RECT& monitorRect, DWORD style, bool zoomed)
{
    if (zoomed && (style & WS_CAPTION) == WS_CAPTION)
        return false;
    return windowRect.left <= monitorRect.left && windowRect.top <= monitorRect.top && windowRect.right >= monitorRect.right &&
           windowRect.bottom >= monitorRect.bottom;
}

// Pure predicate: whether a cached PID entry is still valid at `nowMs`.
inline bool IsGamePidCacheValid(ULONGLONG nowMs, ULONGLONG expiresAtMs, uint64_t entryGen, uint64_t currentGen)
{
    return entryGen == currentGen && nowMs < expiresAtMs;
}

// The stageExcluded entries that are paths (folders end in a backslash): games the user marked.
void SetUserGames(const std::vector<std::wstring>& entries);
bool IsGameWindow(HWND window);
// `window`'s game as an entry of the stageExcluded list, as the settings app's "find games" writes it:
// its store library folder (...\steamapps\common\<game>\ with the slash), else its program's path. Empty when
// it is not a game, or the user's list has it already.
std::wstring GameListEntry(HWND window);
// Pure store-path helpers: true when `path` belongs to an excluded helper/launcher under a store
// folder, or belongs to a recognized game under a store library folder.
bool IsExcludedStoreAppPath(std::wstring_view path);
bool IsStoreGamePath(std::wstring_view path);
// The window in front on `monitor` is a game filling it (or the screen is held exclusively).
bool GameInFront(HMONITOR monitor);
// Returns the PID of the foreground exclusive/game window or any open game window among `windows`.
std::uint32_t FindRunningGamePid(const std::vector<HWND>& windows);
// True while `pid` is still running (`processHandle` avoids reopening when already watched).
bool IsProcessAlive(std::uint32_t pid, HANDLE processHandle = nullptr);

} // namespace atrium
