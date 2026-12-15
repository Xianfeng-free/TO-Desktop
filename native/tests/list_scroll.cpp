#include "ui/list_scroll.h"

#include <gtest/gtest.h>

using namespace atrium;

namespace {

// Glides to the target as frames go by.
void Settle(ListScroll& s, double& now)
{
    for (int i = 0; i < 200 && s.Step(now); ++i)
        now += 16;
}

TEST(ListScrollTest, FitsWithoutScrolling)
{
    double now = 1000;
    ListScroll s;
    s.Fit(4 * 44, 4 * 44);
    EXPECT_TRUE(!s.Scrolls() && !s.Wheel(-120, 44, now)) << "a list that fits does not scroll";
    EXPECT_TRUE(s.TopFade() == 0 && s.BottomFade() == 0 && s.ScrollerAlpha(now) == 0) << "a list that fits has no fade and no scroller";
    s.Flash(now);
    EXPECT_EQ(s.ScrollerAlpha(now), 0) << "a list that fits does not flash a scroller";
}

TEST(ListScrollTest, WheelAndTouchpadScroll)
{
    double now = 1000;
    ListScroll s;
    s.Fit(7 * 44, 4 * 44);
    EXPECT_TRUE(s.Scrolls() && s.Max() == 3 * 44) << "more rows than room scroll by the difference";
    EXPECT_TRUE(s.TopFade() == 0 && s.BottomFade() == ListScroll::kFade) << "at the top only the bottom fades";
    EXPECT_TRUE(s.Wheel(-120, 44, now)) << "the wheel down scrolls";
    Settle(s, now);
    EXPECT_EQ(s.Offset(), 44) << "one notch is one row";
    EXPECT_TRUE(s.TopFade() == ListScroll::kFade && s.BottomFade() == ListScroll::kFade) << "in the middle both ends fade";
    EXPECT_EQ(s.ScrollerAlpha(now), 1) << "the scroller is up right after a move";
    EXPECT_EQ(s.ScrollerAlpha(now + ListScroll::kShownMs + ListScroll::kOutMs + 1), 0) << "the scroller fades after";

    s.Wheel(-120 * 10, 44, now);
    Settle(s, now);
    EXPECT_TRUE(s.Offset() == s.Max() && s.BottomFade() == 0 && s.TopFade() == ListScroll::kFade) << "at the bottom only the top fades";
    s.Wheel(-30, 44, now); // a touchpad's small step past the end
    Settle(s, now);
    EXPECT_EQ(s.Offset(), s.Max()) << "the end holds";
    s.Wheel(30, 44, now);
    Settle(s, now);
    EXPECT_TRUE(s.Offset() > s.Max() - 12 && s.Offset() < s.Max()) << "a touchpad's small step moves a little at once";
}

TEST(ListScrollTest, RevealAndShrinkClamp)
{
    ListScroll s;
    s.Reset();
    s.Fit(7 * 44, 4 * 44);
    s.Reveal(5 * 44, 6 * 44);
    EXPECT_EQ(s.Offset(), 2 * 44) << "the current row comes into view at the bottom";
    s.Reveal(0, 44);
    EXPECT_EQ(s.Offset(), 0) << "a row above comes into view at the top";

    s.Fit(3 * 44, 4 * 44);
    EXPECT_TRUE(s.Offset() == 0 && !s.Scrolls()) << "rows going away bring the list back in range";
}

} // namespace
