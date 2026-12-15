// Pure unit tests for touch gesture detection, panel touch pan axis locking,
// synthesized-mouse detection, and touchGestures settings serialization.
#include "settings.h"
#include "ui/touch_gestures.h"

#include <gtest/gtest.h>

using namespace atrium;

TEST(TouchGesturesTest, TapNeedsAFingerThatStaysPutAndRespectsSlop)
{
    TouchGestureDetector d;
    d.Down(7, {100, 100}, 1000);
    EXPECT_TRUE(d.Active());
    EXPECT_EQ(d.Id(), 7u);
    EXPECT_EQ(d.Up(7, {106, 103}, 1200), TouchGesture::Tap);
    EXPECT_FALSE(d.Active());

    // Scaled tap slop tolerates higher-DPI finger drift.
    d.Down(8, {100, 100}, 2000);
    EXPECT_EQ(d.Up(8, {118, 100}, 2200, 84, 18), TouchGesture::Tap);

    d.Down(9, {100, 100}, 3000);
    EXPECT_EQ(d.Up(9, {130, 100}, 3200), TouchGesture::None);
}

TEST(TouchGesturesTest, SwipesNeedEnoughTravelAndDominantAxis)
{
    TouchGestureDetector d;
    d.Down(1, {200, 200}, 0);
    d.Move(1, {200, 140}, 300);
    EXPECT_EQ(d.Last().y, 140);
    EXPECT_EQ(d.LastTick(), 300u);
    EXPECT_EQ(d.Up(1, {200, 130}, 500), TouchGesture::SwipeUp);

    d.Down(2, {200, 200}, 1000);
    EXPECT_EQ(d.Up(2, {270, 200}, 1300), TouchGesture::SwipeRight);

    d.Down(3, {200, 200}, 2000);
    EXPECT_EQ(d.Up(3, {140, 200}, 2300), TouchGesture::SwipeLeft);

    d.Down(4, {200, 200}, 3000);
    EXPECT_EQ(d.Up(4, {200, 270}, 3300), TouchGesture::SwipeDown);

    d.Down(5, {200, 200}, 4000);
    EXPECT_EQ(d.Up(5, {250, 250}, 4300), TouchGesture::None) << "diagonal drag is not a gesture";

    // High-DPI scaled axis threshold requires proportional distance.
    d.Down(6, {200, 200}, 5000);
    EXPECT_EQ(d.Up(6, {200, 140}, 5200, 84, 18), TouchGesture::None);
    d.Down(7, {200, 200}, 6000);
    EXPECT_EQ(d.Up(7, {200, 110}, 6200, 84, 18), TouchGesture::SwipeUp);
}

TEST(TouchGesturesTest, TimeoutBackwardsTickMultiFingerAndCancelDoNotTrigger)
{
    TouchGestureDetector d;
    d.Down(1, {100, 100}, 1000);
    d.Down(2, {150, 150}, 1050);
    EXPECT_EQ(d.Id(), 1u) << "second finger must not steal active gesture";
    EXPECT_EQ(d.Up(2, {150, 50}, 1200), TouchGesture::None);
    EXPECT_EQ(d.Up(1, {100, 30}, 2200), TouchGesture::None) << "slower than 800 ms";

    d.Down(3, {100, 100}, 3000);
    EXPECT_EQ(d.Up(3, {100, 30}, 2900), TouchGesture::None) << "backwards tick rejected";

    d.Down(4, {100, 100}, 4000);
    d.Cancel();
    EXPECT_FALSE(d.Active());
    EXPECT_EQ(d.Up(4, {100, 30}, 4100), TouchGesture::None);
}

TEST(TouchGesturesTest, PanTrackerLocksAxisScalesByDpiAndSuppressesTrailingClick)
{
    TouchPanTracker pan;
    bool firstVertical = false;

    pan.Down(11, {200, 300});
    EXPECT_TRUE(pan.TouchDown());
    // Sub-threshold jitter keeps axis undecided.
    EXPECT_EQ(pan.Move(11, {203, 294}, 1.0f, 1000, &firstVertical), 0);
    EXPECT_FALSE(firstVertical);
    EXPECT_FALSE(pan.ShouldSuppressClick(1000));

    // Vertical drag locks vertical and emits notches scaled to 100% DPI (28 px/step).
    EXPECT_EQ(pan.Move(11, {204, 240}, 1.0f, 1020, &firstVertical), 2);
    EXPECT_TRUE(firstVertical);
    EXPECT_TRUE(pan.ShouldSuppressClick(1020 + TouchPanTracker::kSuppressClickMs - 1));
    EXPECT_FALSE(pan.ShouldSuppressClick(1020 + TouchPanTracker::kSuppressClickMs));

    // Subsequent vertical movement does not re-set firstVertical and clamps large bursts to 4 steps.
    EXPECT_EQ(pan.Move(11, {204, 0}, 1.0f, 1040, &firstVertical), 4);
    EXPECT_FALSE(firstVertical);
    pan.Up(11);
    EXPECT_FALSE(pan.TouchDown());

    // Horizontal drag locks horizontal so Launchpad page drags never synthesize wheel scrolls.
    pan.Down(12, {200, 300});
    EXPECT_EQ(pan.Move(12, {225, 304}, 1.0f, 2000, &firstVertical), 0);
    EXPECT_FALSE(firstVertical);
    EXPECT_EQ(pan.Move(12, {230, 100}, 1.0f, 2020, &firstVertical), 0);
    pan.Cancel();
    EXPECT_FALSE(pan.TouchDown());

    // 200% DPI scales both the lock threshold (24 px) and step size (56 px).
    pan.Down(13, {300, 400});
    EXPECT_EQ(pan.Move(13, {300, 350}, 2.0f, 3000, &firstVertical), 0);
    EXPECT_FALSE(firstVertical);
    EXPECT_EQ(pan.Move(13, {300, 280}, 2.0f, 3020, &firstVertical), 2);
    EXPECT_TRUE(firstVertical);
    pan.Up(13);
}

TEST(TouchGesturesTest, DetectsTouchSynthesizedMouseExtraInfoAndRoundTripsSetting)
{
    EXPECT_TRUE(IsTouchSynthesizedMouse(static_cast<LPARAM>(0xFF515700u)));
    EXPECT_TRUE(IsTouchSynthesizedMouse(static_cast<LPARAM>(0xFF515780u)));
    EXPECT_FALSE(IsTouchSynthesizedMouse(0));
    EXPECT_FALSE(IsTouchSynthesizedMouse(static_cast<LPARAM>(0x12345678u)));

    Settings s;
    EXPECT_TRUE(s.touchGestures);
    s.touchGestures = false;
    Settings roundTripped;
    ASSERT_TRUE(Settings::FromJson(s.ToJson(), Settings{}, roundTripped));
    EXPECT_FALSE(roundTripped.touchGestures);
}

TEST(TouchGesturesTest, LongPressTriggersOnceWithinHoldSlopAndSuppressesTap)
{
    TouchGestureDetector d;
    d.Down(1, {100, 100}, 1000);
    d.Move(1, {105, 96}, 1200);
    EXPECT_TRUE(d.WithinHoldSlop());
    EXPECT_FALSE(d.TriggerLongPress(1000 + TouchGestureDetector::kLongPressMs - 1));
    EXPECT_FALSE(d.LongPressFired());

    EXPECT_TRUE(d.TriggerLongPress(1000 + TouchGestureDetector::kLongPressMs));
    EXPECT_TRUE(d.LongPressFired());
    EXPECT_FALSE(d.TriggerLongPress(1000 + TouchGestureDetector::kLongPressMs + 200)) << "long press must not fire twice";
    EXPECT_EQ(d.Up(1, {105, 96}, 1700), TouchGesture::None) << "lifting finger after long press must not click";
    EXPECT_FALSE(d.Active());
    EXPECT_FALSE(d.LongPressFired());

    // Drifting out of hold slop cancels long-press eligibility even if finger returns to start.
    d.Down(2, {100, 100}, 2000);
    d.Move(2, {130, 100}, 2150);
    d.Move(2, {100, 100}, 2300);
    EXPECT_FALSE(d.WithinHoldSlop());
    EXPECT_FALSE(d.TriggerLongPress(2000 + TouchGestureDetector::kLongPressMs));
    d.Cancel();

    // Quick release before hold threshold still produces Tap.
    d.Down(3, {100, 100}, 3000);
    EXPECT_FALSE(d.TriggerLongPress(3200));
    EXPECT_EQ(d.Up(3, {102, 101}, 3200), TouchGesture::Tap);
}

TEST(TouchGesturesTest, RoutesPenHoverAndPhysicalMouseToNormalHover)
{
    // Hovering stylus over taskbar passes through to DefWindowProcW so icons magnify.
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERUPDATE, PT_PEN, false, false, false, false), TaskbarPointerRoute::ClearTouchAndPassToMouse);
    // Stylus barrel button right-click also passes through to standard right-click handling.
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERDOWN, PT_PEN, true, true, false, false), TaskbarPointerRoute::ClearTouchAndPassToMouse);
    // In-contact stylus tap/drag uses touch handling.
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERDOWN, PT_PEN, true, false, false, false), TaskbarPointerRoute::HandleTouch);
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERUPDATE, PT_PEN, true, false, true, true), TaskbarPointerRoute::HandleTouch);
    // In-contact finger enters touch handling; trailing non-contact touch update does not clobber hover.
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERDOWN, PT_TOUCH, true, false, false, false), TaskbarPointerRoute::HandleTouch);
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERUPDATE, PT_TOUCH, false, false, false, false), TaskbarPointerRoute::PassToMouse);
    // Physical mouse recovers hover and clicks immediately.
    EXPECT_EQ(ClassifyTaskbarPointer(WM_POINTERUPDATE, PT_MOUSE, false, false, false, false), TaskbarPointerRoute::ClearTouchAndPassToMouse);
}
