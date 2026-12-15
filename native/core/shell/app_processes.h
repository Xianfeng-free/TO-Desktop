// Force-quit an application's processes, including its background helpers: the
// processes it started from its own folder. Programs it started from elsewhere
// (a game from a launcher, a server from an editor's terminal) keep running.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace atrium {

struct AppProcessIdentity {
    std::wstring exePath;
    std::wstring aumid;
    uint32_t pid = 0;
    uint64_t created = 0;
};

// Shared Windows hosts cannot be ended as if they were an application.
bool CanTerminateApp(const AppProcessIdentity& app);
bool IsSharedAppFolder(std::wstring_view folder);
std::vector<AppProcessIdentity> ExpandAppProcessTree(std::span<const AppProcessIdentity> apps);
bool TerminateAppProcesses(std::span<const AppProcessIdentity> apps);

} // namespace atrium
