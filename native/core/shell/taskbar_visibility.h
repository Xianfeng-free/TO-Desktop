// Shared atomic state for hiding and temporarily revealing the Windows taskbar.
#pragma once

#include <atomic>

namespace atrium {

// Process-wide shell state: tray workers must not dereference a UI-owned
// SystemChrome while restoring a temporary reveal (including during exit).
struct TaskbarVisibility {
    std::atomic_bool hidden = false;
    std::atomic_bool stopping = false;
    std::atomic_uint reveals = 0;
    // Hide by an empty window region, the window left visible: floating tools that take a
    // hidden Shell_TrayWnd for a full-screen app stay on screen (#153).
    std::atomic_bool clear = false;

    bool ShouldHide() const { return hidden && !stopping && reveals == 0; }
};

} // namespace atrium
