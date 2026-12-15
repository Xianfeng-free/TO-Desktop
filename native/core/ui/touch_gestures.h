// Pure touch gesture and panel pan state machines. Window procedures feed
// coordinates, DPI scale, and monotonic ticks so both state machines stay
// deterministic and unit-testable without hardware touch input.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace atrium {

// Windows tags touch/pen-synthesized WM_MOUSE* messages with MI_WP_SIGNATURE
// (0xFF515700 in the upper 24 bits of GetMessageExtraInfo()).
inline bool IsTouchSynthesizedMouse(LPARAM extraInfo) { return (static_cast<uintptr_t>(extraInfo) & 0xFFFFFF00u) == 0xFF515700u; }

enum class TouchGesture { None, Tap, SwipeUp, SwipeDown, SwipeLeft, SwipeRight };

class TouchGestureDetector {
public:
    // A second finger while one is tracked is ignored: the first finger owns the gesture.
    void Down(uint32_t id, POINT pt, ULONGLONG tick)
    {
        if (active_ && id_ != id)
            return;
        active_ = true;
        id_ = id;
        start_ = pt;
        last_ = pt;
        startTick_ = tick;
        lastTick_ = tick;
        maxDriftPx_ = 0;
        longPressFired_ = false;
    }

    void Move(uint32_t id, POINT pt, ULONGLONG tick)
    {
        if (!active_ || id_ != id)
            return;
        last_ = pt;
        lastTick_ = tick;
        const int drift = static_cast<int>(std::max(std::abs(pt.x - start_.x), std::abs(pt.y - start_.y)));
        maxDriftPx_ = std::max(maxDriftPx_, drift);
    }

    TouchGesture Up(uint32_t id, POINT pt, ULONGLONG tick, int axisPx = kAxisPx, int tapSlopPx = kTapSlopPx)
    {
        if (!active_ || id_ != id)
            return TouchGesture::None;
        active_ = false;
        if (longPressFired_) {
            longPressFired_ = false;
            return TouchGesture::None;
        }
        if (tick < startTick_ || tick - startTick_ > kMaxGestureMs)
            return TouchGesture::None;
        const int reqAxis = std::max(16, axisPx);
        const int reqTap = std::max(4, tapSlopPx);
        const int dx = pt.x - start_.x;
        const int dy = pt.y - start_.y;
        const int ax = std::abs(dx);
        const int ay = std::abs(dy);
        // Require a clear dominant axis so diagonal icon drags never fire edge swipes.
        if (ay >= reqAxis && ay > ax * 4 / 3)
            return dy < 0 ? TouchGesture::SwipeUp : TouchGesture::SwipeDown;
        if (ax >= reqAxis && ax > ay * 4 / 3)
            return dx < 0 ? TouchGesture::SwipeLeft : TouchGesture::SwipeRight;
        if (ax <= reqTap && ay <= reqTap)
            return TouchGesture::Tap;
        return TouchGesture::None;
    }

    bool WithinHoldSlop(int holdSlopPx = kHoldSlopPx) const { return active_ && maxDriftPx_ <= std::max(4, holdSlopPx); }

    bool TriggerLongPress(ULONGLONG tick, int holdSlopPx = kHoldSlopPx, ULONGLONG holdMs = kLongPressMs)
    {
        if (!active_ || longPressFired_ || tick < startTick_ || tick - startTick_ < holdMs || !WithinHoldSlop(holdSlopPx))
            return false;
        longPressFired_ = true;
        return true;
    }

    void Cancel()
    {
        active_ = false;
        maxDriftPx_ = 0;
        longPressFired_ = false;
    }
    bool Active() const { return active_; }
    bool LongPressFired() const { return longPressFired_; }
    uint32_t Id() const { return id_; }
    POINT Last() const { return last_; }
    ULONGLONG LastTick() const { return lastTick_; }

    static constexpr ULONGLONG kMaxGestureMs = 800;
    static constexpr ULONGLONG kLongPressMs = 550;
    static constexpr int kAxisPx = 56;
    static constexpr int kTapSlopPx = 12;
    static constexpr int kHoldSlopPx = 14;

private:
    bool active_ = false;
    bool longPressFired_ = false;
    uint32_t id_ = 0;
    int maxDriftPx_ = 0;
    POINT start_{};
    POINT last_{};
    ULONGLONG startTick_ = 0;
    ULONGLONG lastTick_ = 0;
};

enum class TouchPanAxis { Undecided, Vertical, Horizontal };

// Locks a finger drag to vertical scrolling (translating vertical motion to
// wheel notches) or horizontal panning (leaving WM_MOUSEMOVE free for Launchpad
// page drags) once movement passes a DPI-scaled lock threshold.
class TouchPanTracker {
public:
    static constexpr ULONGLONG kSuppressClickMs = 400;

    void Down(uint32_t id, POINT screenPt)
    {
        touchDown_ = true;
        if (tracking_)
            return;
        tracking_ = true;
        id_ = id;
        anchor_ = screenPt;
        panY_ = screenPt.y;
        axis_ = TouchPanAxis::Undecided;
        emittedVertical_ = false;
    }

    // Returns positive notches for downward content scroll (finger moved up).
    int Move(uint32_t id, POINT screenPt, float scale, ULONGLONG now, bool* firstVerticalOut = nullptr)
    {
        if (firstVerticalOut != nullptr)
            *firstVerticalOut = false;
        if (!tracking_ || id != id_ || axis_ == TouchPanAxis::Horizontal)
            return 0;

        const float safeScale = scale > 0.25f ? scale : 1.0f;
        if (axis_ == TouchPanAxis::Undecided) {
            const int lockPx = std::max(10, static_cast<int>(std::lround(12.0f * safeScale)));
            const int dx = std::abs(screenPt.x - anchor_.x);
            const int dy = std::abs(screenPt.y - anchor_.y);
            if (dx < lockPx && dy < lockPx)
                return 0;
            if (dx > dy) {
                axis_ = TouchPanAxis::Horizontal;
                return 0;
            }
            axis_ = TouchPanAxis::Vertical;
            panY_ = anchor_.y;
        }

        const int stepPx = std::max(16, static_cast<int>(std::lround(28.0f * safeScale)));
        int steps = (panY_ - screenPt.y) / stepPx;
        if (steps == 0)
            return 0;
        steps = std::clamp(steps, -4, 4);
        panY_ -= steps * stepPx;
        suppressClickUntil_ = now + kSuppressClickMs;
        if (!emittedVertical_) {
            emittedVertical_ = true;
            if (firstVerticalOut != nullptr)
                *firstVerticalOut = true;
        }
        return steps;
    }

    void Up(uint32_t id)
    {
        if (!tracking_ || id != id_)
            return;
        tracking_ = false;
        touchDown_ = false;
        axis_ = TouchPanAxis::Undecided;
        emittedVertical_ = false;
    }

    void Cancel()
    {
        tracking_ = false;
        touchDown_ = false;
        axis_ = TouchPanAxis::Undecided;
        emittedVertical_ = false;
    }

    bool TouchDown() const { return touchDown_; }
    bool ShouldSuppressClick(ULONGLONG now) const { return now < suppressClickUntil_; }

private:
    uint32_t id_ = 0;
    bool tracking_ = false;
    bool touchDown_ = false;
    bool emittedVertical_ = false;
    TouchPanAxis axis_ = TouchPanAxis::Undecided;
    POINT anchor_{};
    int panY_ = 0;
    ULONGLONG suppressClickUntil_ = 0;
};

enum class TaskbarPointerRoute { PassToMouse, ClearTouchAndPassToMouse, HandleTouch };

// Routes WM_POINTER* on the taskbar: hovering pens (not in contact), pen barrel right-clicks,
// and physical mouse input pass through to DefWindowProcW so Windows drives normal hover
// magnification, tooltips, and right-click menus; only in-contact touch/pen input enters HandleTouch.
inline TaskbarPointerRoute ClassifyTaskbarPointer(UINT message, POINTER_INPUT_TYPE type, bool inContact, bool secondButton, bool touchActive,
                                                  bool matchesActiveId)
{
    if (type == PT_MOUSE)
        return (!touchActive && (message == WM_POINTERDOWN || message == WM_POINTERUPDATE)) ? TaskbarPointerRoute::ClearTouchAndPassToMouse :
                                                                                              TaskbarPointerRoute::PassToMouse;
    const bool isPen = type == PT_PEN;
    const bool isTouch = type == PT_TOUCH;
    if (!isPen && !isTouch) {
        if (touchActive && matchesActiveId && (message == WM_POINTERUPDATE || message == WM_POINTERUP || message == WM_POINTERCAPTURECHANGED))
            return TaskbarPointerRoute::HandleTouch;
        return TaskbarPointerRoute::PassToMouse;
    }
    if (isPen && message == WM_POINTERDOWN && secondButton && !touchActive)
        return TaskbarPointerRoute::ClearTouchAndPassToMouse;
    if (message == WM_POINTERUPDATE && !inContact && !touchActive)
        return isPen ? TaskbarPointerRoute::ClearTouchAndPassToMouse : TaskbarPointerRoute::PassToMouse;
    if ((message == WM_POINTERUP || message == WM_POINTERCAPTURECHANGED) && !touchActive)
        return TaskbarPointerRoute::PassToMouse;
    return TaskbarPointerRoute::HandleTouch;
}

} // namespace atrium
