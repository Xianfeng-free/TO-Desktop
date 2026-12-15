// Where the desktop widgets go in the z-order: below every app window on their monitor, above the desktop.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace atrium {

struct StackWindow {
    HWND hwnd = nullptr;
    std::wstring cls;
    RECT rect{};
    bool visible = false, cloaked = false, iconic = false, topmost = false, toolwindow = false;
    bool owned = false, appWindow = false, clickThrough = false, hasCaption = false, hasTitle = false;
    bool hasDefView = false, ours = false, widget = false, sentinel = false;
};

struct WidgetStackPlan {
    HWND after = HWND_BOTTOM, lowestApp = nullptr, desktopHost = nullptr;
    std::wstring desktopClass, lowestClass;
    bool showDesktop = false;
    bool desktopRaised = false;
    bool topmostFloor = false;
    bool alreadyOrdered = false;
    bool sentinelAtBottom = false;
    // Visible, non-cloaked, non-widget, non-desktop WS_EX_TOPMOST windows ordered backmost-to-frontmost.
    std::vector<HWND> topmostAnchors;
    // The non-topmost windows right above the desktop host, nearest first (widgets and their helpers
    // skipped): the widgets go below the first that accepts them, so directly above the desktop.
    std::vector<HWND> aboveDesktop;
};

bool ShouldWidgetWinEventTriggerRestack(DWORD event, bool isOurs, bool topmost, bool toolwindow, bool owned, bool clickThrough, bool inShowDesktop = false);
WidgetStackPlan ComputeWidgetStackPlan(const std::vector<StackWindow>& windows, const RECT& monitorRect, HWND fgRoot, bool fgIsOurs, bool wasShowDesktop);
std::wstring WindowClassOf(HWND h);
std::vector<StackWindow> CollectStackSnapshot(const std::vector<HWND>& widgetHwnds, HWND sentinelHwnd = nullptr);
void ApplyWidgetZOrder(const std::vector<HWND>& widgetHwnds, const WidgetStackPlan& plan, HWND topmostFloorHwnd, DWORD& swpErr,
                       bool* restoredVisibility = nullptr);

} // namespace atrium
