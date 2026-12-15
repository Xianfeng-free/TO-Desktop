// Shared Win32 AppBar strip registration, positioning, and removal for Bar and MenuBar.
#pragma once

#include "bar_edge.h"
#include "shell/shell_taskbar.h"

#include <shellapi.h>
#include <windows.h>

#include <algorithm>

namespace atrium {

inline bool ConfirmAppBarRemoval(bool delivered, UINT_PTR out, HWND currentTray, DWORD currentPid, HWND regTray, DWORD regPid)
{
    if (delivered && out != 0)
        return true;
    return currentTray != nullptr && currentPid != 0 && ((regTray != nullptr && currentTray != regTray) || (regPid != 0 && currentPid != regPid));
}

struct AppBarReserveResult {
    bool ok = false;
    bool changed = false;
    bool exact = false;
    RECT want{};
};

class AppBarStrip {
public:
    static constexpr int kMaxRemoveRetries = 10;

    bool Registered() const { return registered_; }
    bool RemovePending() const { return removePending_; }
    bool Active() const { return registered_ || removePending_ || everAttempted_; }
    int ReservedOn(HMONITOR monitor, BarEdge edge) const { return registered_ && monitor_ == monitor && edge_ == edge ? reserved_ : 0; }
    int Reserved() const { return reserved_; }
    RECT Rect() const { return rect_; }

    void MarkNeedsReRegister()
    {
        needsReRegister_ = true;
        want_ = RECT{};
    }

    void InvalidatePos() { want_ = RECT{}; }

    void ArmRemove()
    {
        removePending_ = true;
        removeRetries_ = 0;
    }

    bool NeedsRefresh() const
    {
        if (!registered_ || needsReRegister_)
            return true;
        HWND tray = nullptr;
        DWORD pid = 0;
        QueryShell(tray, pid);
        return tray != nullptr && (tray != shellTray_ || pid != shellPid_);
    }

    // Releases any registration; schedules retryTimer while removal is unconfirmed unless force is set.
    // Returns true when an active registration was cleared.
    bool Release(HWND hwnd, UINT_PTR retryTimer, UINT retryMs, bool force = false)
    {
        const bool wasActive = registered_ || removePending_;
        if (!hwnd || !Active()) {
            needsReRegister_ = false;
            removeRetries_ = 0;
            shellTray_ = nullptr;
            shellPid_ = 0;
            if (hwnd && retryTimer)
                KillTimer(hwnd, retryTimer);
            return false;
        }
        HWND currentTray = nullptr;
        DWORD currentPid = 0;
        QueryShell(currentTray, currentPid);
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd;
        UINT_PTR out = 0;
        const bool delivered = TryAppBarMessage(ABM_REMOVE, abd, out);
        reserved_ = 0;
        monitor_ = nullptr;
        rect_ = RECT{};
        want_ = RECT{};
        const bool confirmed = force || ConfirmAppBarRemoval(delivered, out, currentTray, currentPid, shellTray_, shellPid_);
        if (!confirmed) {
            ++removeRetries_;
            if (registered_ || removeRetries_ < kMaxRemoveRetries) {
                removePending_ = true;
                if (retryTimer)
                    SetTimer(hwnd, retryTimer, retryMs, nullptr);
                return false;
            }
        }
        registered_ = false;
        removePending_ = false;
        needsReRegister_ = false;
        everAttempted_ = false;
        removeRetries_ = 0;
        shellTray_ = nullptr;
        shellPid_ = 0;
        if (retryTimer)
            KillTimer(hwnd, retryTimer);
        return wasActive;
    }

    // Registers (or re-registers) and reserves `reserve` px along `edge` of `monitor` (`bounds`).
    AppBarReserveResult Reserve(HWND hwnd, UINT callbackMsg, UINT_PTR retryTimer, HMONITOR monitor, BarEdge edge, RECT bounds, int reserve, bool reRegister)
    {
        AppBarReserveResult res;
        if (!hwnd || !monitor || reserve <= 0)
            return res;
        if (retryTimer)
            KillTimer(hwnd, retryTimer);
        removePending_ = false;
        removeRetries_ = 0;
        HWND currentTray = nullptr;
        DWORD currentPid = 0;
        QueryShell(currentTray, currentPid);
        const bool sameConfirmedShell = registered_ && shellTray_ != nullptr && currentTray == shellTray_ && currentPid != 0 && currentPid == shellPid_;
        if (!EnsureRegistered(hwnd, callbackMsg, currentTray, currentPid, sameConfirmedShell, reRegister))
            return res;
        const EdgeFrame frame{edge, bounds};
        res.want = frame.ToArea(RECT{0, LONG(frame.Across()) - reserve, LONG(frame.Along()), LONG(frame.Across())});
        if (sameConfirmedShell && !reRegister && monitor_ == monitor && edge_ == edge && EqualRect(&want_, &res.want)) {
            res.ok = true;
            res.exact = true;
            return res;
        }
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd;
        constexpr UINT kAppBarEdge[] = {ABE_BOTTOM, ABE_TOP, ABE_LEFT, ABE_RIGHT}; // in BarEdge's order
        abd.uEdge = kAppBarEdge[int(edge)];
        abd.rc = res.want;
        UINT_PTR out = 0;
        if (!TryAppBarMessage(ABM_QUERYPOS, abd, out)) {
            needsReRegister_ = true;
            return res;
        }
        RECT rc = frame.FromArea(abd.rc);
        rc.top = rc.bottom - reserve;
        abd.rc = frame.ToArea(rc);
        if (!TryAppBarMessage(ABM_SETPOS, abd, out)) {
            needsReRegister_ = true;
            return res;
        }
        const RECT granted = frame.FromArea(abd.rc);
        res.exact = EqualRect(&abd.rc, &res.want) != FALSE;
        res.changed = monitor_ != monitor || edge_ != edge || !EqualRect(&rect_, &abd.rc);
        res.ok = true;
        rect_ = abd.rc;
        // Leave want_ empty when clipped so the next relayout reclaims the full edge once Explorer releases it.
        want_ = res.exact ? res.want : RECT{};
        reserved_ = int(std::max(0L, granted.bottom - granted.top));
        monitor_ = monitor;
        edge_ = edge;
        return res;
    }

private:
    static void QueryShell(HWND& tray, DWORD& pid)
    {
        tray = ShellTaskbar();
        pid = 0;
        if (tray)
            GetWindowThreadProcessId(tray, &pid);
    }

    bool EnsureRegistered(HWND hwnd, UINT callbackMsg, HWND currentTray, DWORD currentPid, bool sameConfirmedShell, bool reRegister)
    {
        if (sameConfirmedShell && !reRegister && !needsReRegister_)
            return true;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd;
        UINT_PTR out = 0;
        auto tryNew = [&] {
            abd.uCallbackMessage = callbackMsg;
            out = 0;
            return TryAppBarMessage(ABM_NEW, abd, out);
        };
        everAttempted_ = true;
        if (!tryNew()) {
            needsReRegister_ = true;
            return false;
        }
        if (out == 0 && !sameConfirmedShell && currentTray != nullptr) {
            UINT_PTR removeOut = 0;
            TryAppBarMessage(ABM_REMOVE, abd, removeOut);
            if (!tryNew()) {
                needsReRegister_ = true;
                return false;
            }
        }
        if (out != 0) {
            registered_ = true;
            needsReRegister_ = false;
            shellTray_ = currentTray;
            shellPid_ = currentPid;
            rect_ = RECT{};
            want_ = RECT{};
            return true;
        }
        if (sameConfirmedShell) {
            needsReRegister_ = false;
            return true;
        }
        registered_ = false;
        shellTray_ = nullptr;
        shellPid_ = 0;
        needsReRegister_ = true;
        return false;
    }

    bool registered_ = false;
    bool needsReRegister_ = false;
    bool removePending_ = false;
    bool everAttempted_ = false;
    int removeRetries_ = 0;
    HWND shellTray_ = nullptr;
    DWORD shellPid_ = 0;
    int reserved_ = 0;
    HMONITOR monitor_ = nullptr;
    BarEdge edge_ = BarEdge::Bottom;
    RECT rect_{};
    RECT want_{};
};

} // namespace atrium
