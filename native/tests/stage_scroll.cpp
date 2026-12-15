#include "ui/stage_merge.h"
#include "ui/stage_scroll.h"
#include "ui/stage_fade.h"
#include "ui/stage_open.h"

#include <gtest/gtest.h>

#include <climits>
#include <cstdint>
#include <vector>

using namespace atrium;

namespace {

TEST(StageScrollTest, FadeOpacityBlurAndDirection)
{
    EXPECT_EQ(StageFadeOpacity(0), 1.f) << "the fade's ends";
    EXPECT_EQ(StageFadeOpacity(1), 0.f) << "the fade's ends";
    EXPECT_EQ(StageFadeBlur(0), 0.f) << "the fade's ends";
    EXPECT_EQ(StageFadeBlur(1), 1.f) << "the fade's ends";
    for (int i = 0; i < 20; ++i) {
        const float v = float(i) / 20, next = float(i + 1) / 20;
        EXPECT_LE(StageFadeOpacity(next), StageFadeOpacity(v)) << "blurs more and fades more along";
        EXPECT_GE(StageFadeBlur(next), StageFadeBlur(v)) << "blurs more and fades more along";
    }
    IconImage white{40, 40, std::vector<uint8_t>(40 * 40 * 4, 255)};
    const StageFade f = StageFadeFor(40, 40);
    EXPECT_EQ(f.width, 40) << "a small picture kept at its size, room for the blur";
    EXPECT_GT(f.margin, f.maxBlur) << "a small picture kept at its size, room for the blur";
    EXPECT_GT(f.maxBlur, 0) << "a small picture kept at its size, room for the blur";
    const IconImage down = FadeAway(white, 0, 40, f, false), up = FadeAway(white, 0, 40, f, true);
    const int pad = (down.width - 40) / 2;
    auto alpha = [&](const IconImage& i, int y) { return i.Data()[(size_t(y + pad) * size_t(i.width) + size_t(i.width / 2)) * 4 + 3]; };
    EXPECT_EQ(down.width, 40 + 2 * pad) << "the margin around";
    EXPECT_EQ(down.height, down.width) << "the margin around";
    EXPECT_GT(alpha(down, 2), 245) << "away down: whole at the top, gone at the bottom";
    EXPECT_LT(alpha(down, 39), 10) << "away down: whole at the top, gone at the bottom";
    EXPECT_GT(alpha(down, 20), alpha(down, 32)) << "away down: whole at the top, gone at the bottom";
    EXPECT_GT(alpha(up, 37), 245) << "away up: the other way";
    EXPECT_LT(alpha(up, 0), 10) << "away up: the other way";
    EXPECT_EQ(alpha(down, -pad), 0) << "nothing reaches the margin's far edge";
}

TEST(StageScrollTest, CyclicScrolling)
{
    StageScroll scroll;
    EXPECT_FALSE(scroll.Wheel(-120, false, 0)) << "empty strip does not scroll";
    EXPECT_EQ(scroll.Offset(), 0) << "empty strip does not scroll";
    EXPECT_FALSE(scroll.Wheel(-120, false, 1)) << "one group does not scroll";
    EXPECT_TRUE(scroll.Wheel(-120, false, 10)) << "wheel down advances beyond the visible page";
    EXPECT_EQ(scroll.Offset(), 1) << "wheel down advances beyond the visible page";
    EXPECT_EQ(scroll.Index(5, 10), 6) << "viewport indexes the entire list, not just six cards";
    EXPECT_TRUE(scroll.Wheel(240, false, 10)) << "wheel up wraps past the start";
    EXPECT_EQ(scroll.Offset(), 9) << "wheel up wraps past the start";
    EXPECT_EQ(scroll.Index(1, 10), 0) << "viewport wraps at the end";
    scroll.Reset();
    for (int i = 0; i < 3; ++i)
        EXPECT_FALSE(scroll.Wheel(-30, false, 8)) << "partial notches must accumulate";
    EXPECT_TRUE(scroll.Wheel(-30, false, 8)) << "four precision deltas equal one notch";
    EXPECT_EQ(scroll.Offset(), 1) << "four precision deltas equal one notch";
    EXPECT_FALSE(scroll.Wheel(30, false, 8)) << "opposite partial delta waits";
    EXPECT_FALSE(scroll.Wheel(-30, false, 8)) << "reversing partial input cancels its remainder";
    EXPECT_TRUE(scroll.Wheel(120, true, 8)) << "horizontal right advances";
    EXPECT_EQ(scroll.Offset(), 2) << "horizontal right advances";
    EXPECT_TRUE(scroll.Wheel(-360, true, 8)) << "horizontal left wraps";
    EXPECT_EQ(scroll.Offset(), 7) << "horizontal left wraps";
    scroll.Fit(3);
    EXPECT_EQ(scroll.Offset(), 1) << "shrinking list normalizes offset";
    scroll.Anchor(2, 3);
    EXPECT_EQ(scroll.Index(0, 3), 2) << "rebuild preserves the first visible identity";
    scroll.Reset();
    EXPECT_EQ(scroll.Offset(), 0) << "reset clears both offset and fractional input";
    EXPECT_FALSE(scroll.Wheel(-90, false, 3)) << "reset clears both offset and fractional input";
    EXPECT_TRUE(scroll.Wheel(-32760, false, 8)) << "large wheel input stays bounded";
    EXPECT_LT(scroll.Offset(), 8) << "large wheel input stays bounded";
    scroll.Fit(0);
    EXPECT_EQ(scroll.Offset(), 0) << "empty rebuild is safe";
    EXPECT_EQ(scroll.Index(4, 0), 0) << "empty rebuild is safe";
}

TEST(StageScrollTest, NonWrappingScrollingAndClamping)
{
    StageScroll scroll;
    // Non-wrapping strip scrolling (wrap = false).
    EXPECT_TRUE(scroll.Wrap()) << "StageScroll wraps by default";
    scroll.SetWrap(false);
    EXPECT_FALSE(scroll.Wrap()) << "SetWrap(false) disables cyclic wraparound";
    EXPECT_FALSE(scroll.Wheel(-120, false, 4, 4)) << "strip fitting within capacity does not scroll";
    EXPECT_EQ(scroll.Offset(), 0) << "strip fitting within capacity does not scroll";
    EXPECT_FALSE(scroll.Wheel(120, false, 2, 4)) << "fewer cards than capacity never scroll";
    EXPECT_EQ(scroll.Offset(), 0) << "fewer cards than capacity never scroll";
    EXPECT_FALSE(scroll.Wheel(120, false, 6, 4)) << "wheel up at start stops at 0";
    EXPECT_EQ(scroll.Offset(), 0) << "wheel up at start stops at 0";
    EXPECT_TRUE(scroll.Wheel(-120, false, 6, 4)) << "wheel down advances when count exceeds capacity";
    EXPECT_EQ(scroll.Offset(), 1) << "wheel down advances when count exceeds capacity";
    EXPECT_TRUE(scroll.Wheel(-120, false, 6, 4)) << "wheel down reaches count - capacity";
    EXPECT_EQ(scroll.Offset(), 2) << "wheel down reaches count - capacity";
    EXPECT_FALSE(scroll.Wheel(-120, false, 6, 4)) << "wheel down at end stops at count - capacity";
    EXPECT_EQ(scroll.Offset(), 2) << "wheel down at end stops at count - capacity";
    EXPECT_FALSE(scroll.Wheel(120, true, 6, 4)) << "horizontal right at end stops at count - capacity";
    EXPECT_EQ(scroll.Offset(), 2) << "horizontal right at end stops at count - capacity";
    EXPECT_TRUE(scroll.Wheel(-120, true, 6, 4)) << "horizontal left moves back from end";
    EXPECT_EQ(scroll.Offset(), 1) << "horizontal left moves back from end";
    EXPECT_TRUE(scroll.Wheel(-120, true, 6, 4)) << "horizontal left reaches 0";
    EXPECT_EQ(scroll.Offset(), 0) << "horizontal left reaches 0";
    EXPECT_FALSE(scroll.Wheel(-120, true, 6, 4)) << "horizontal left at start stops at 0";
    EXPECT_EQ(scroll.Offset(), 0) << "horizontal left at start stops at 0";

    // Boundary remainder clears so reversing responds on the next notch.
    EXPECT_FALSE(scroll.Wheel(60, false, 6, 4)) << "partial upward overflow at start is clamped";
    EXPECT_EQ(scroll.Offset(), 0) << "partial upward overflow at start is clamped";
    EXPECT_TRUE(scroll.Wheel(-120, false, 6, 4)) << "single downward notch responds immediately after start overflow";
    EXPECT_EQ(scroll.Offset(), 1) << "single downward notch responds immediately after start overflow";
    EXPECT_TRUE(scroll.Wheel(-120, false, 6, 4)) << "reaches end before end-overflow check";
    EXPECT_EQ(scroll.Offset(), 2) << "reaches end before end-overflow check";
    EXPECT_FALSE(scroll.Wheel(-60, false, 6, 4)) << "partial downward overflow at end is clamped";
    EXPECT_EQ(scroll.Offset(), 2) << "partial downward overflow at end is clamped";
    EXPECT_TRUE(scroll.Wheel(120, false, 6, 4)) << "single upward notch responds immediately after end overflow";
    EXPECT_EQ(scroll.Offset(), 1) << "single upward notch responds immediately after end overflow";
    scroll.Reset();
    EXPECT_FALSE(scroll.Wheel(-60, false, 6, 4)) << "partial downward delta away from start waits";
    EXPECT_EQ(scroll.Offset(), 0) << "partial downward delta away from start waits";
    EXPECT_TRUE(scroll.Wheel(-60, false, 6, 4)) << "second partial downward delta away from start completes notch";
    EXPECT_EQ(scroll.Offset(), 1) << "second partial downward delta away from start completes notch";
    scroll.Reset();
    EXPECT_FALSE(scroll.Wheel(-60, true, 6, 4)) << "partial horizontal left overflow at start is clamped";
    EXPECT_EQ(scroll.Offset(), 0) << "partial horizontal left overflow at start is clamped";
    EXPECT_TRUE(scroll.Wheel(120, true, 6, 4)) << "single horizontal right notch responds immediately";
    EXPECT_EQ(scroll.Offset(), 1) << "single horizontal right notch responds immediately";
    scroll.Reset();
    EXPECT_TRUE(scroll.Wheel(120, true, 5, 4)) << "horizontal right reaches end (5 - 4 = 1)";
    EXPECT_EQ(scroll.Offset(), 1) << "horizontal right reaches end (5 - 4 = 1)";
    EXPECT_FALSE(scroll.Wheel(60, true, 5, 4)) << "partial horizontal right overflow at end is clamped";
    EXPECT_EQ(scroll.Offset(), 1) << "partial horizontal right overflow at end is clamped";
    EXPECT_TRUE(scroll.Wheel(-120, true, 5, 4)) << "single horizontal left notch responds immediately after end overflow";
    EXPECT_EQ(scroll.Offset(), 0) << "single horizontal left notch responds immediately after end overflow";

    // Fit and Anchor clamp when wrap = false, and SetWrap(true -> false) clamps overflow.
    scroll.Anchor(5, 6, 4);
    EXPECT_EQ(scroll.Offset(), 2) << "Anchor clamps to count - capacity when wrap is off";
    scroll.Fit(5, 4);
    EXPECT_EQ(scroll.Offset(), 1) << "Fit clamps when count shrinks";
    scroll.Fit(5, 6);
    EXPECT_EQ(scroll.Offset(), 0) << "Fit clamps to 0 when capacity grows past count";
    scroll.Anchor(2, 0, 4);
    EXPECT_EQ(scroll.Offset(), 0) << "Anchor resets to 0 on empty strip";
    scroll.SetWrap(true);
    scroll.Anchor(5, 6, 4);
    EXPECT_EQ(scroll.Offset(), 5) << "Anchor allows offset past count - capacity while wrap is on";
    scroll.SetWrap(false);
    scroll.Fit(6, 4);
    EXPECT_EQ(scroll.Offset(), 2) << "SetWrap(false) followed by Fit clamps prior cyclic offset";
}

TEST(StageScrollTest, MergeHitTestingAndGroups)
{
    EXPECT_EQ(StageEntryAt({}, 80, 100), -1) << "empty strip hits nothing";
    const std::vector<D2D1_RECT_F> left = {StageBoxRect(kStageStripW, 40, false), StageBoxRect(kStageStripW, 40 + kStageBoxH + kStageSlotGap, false)};
    EXPECT_EQ(StageEntryAt(left, 100, 90), 0) << "centres hit their strip cards";
    EXPECT_EQ(StageEntryAt(left, 100, 240), 1) << "centres hit their strip cards";
    EXPECT_EQ(StageEntryAt(left, left[0].left - 14, left[0].bottom + 23.5f), 0) << "icon overhang padding still hits its card";
    EXPECT_EQ(StageEntryAt(left, 1, 90), -1) << "snap edge and slot gap hit nothing";
    EXPECT_EQ(StageEntryAt(left, 100, left[0].bottom + 25), -1) << "snap edge and slot gap hit nothing";
    const std::vector<D2D1_RECT_F> right = {StageBoxRect(kStageStripW, 40, true)};
    EXPECT_EQ(StageEntryAt(right, right[0].left + 20, 90), 0) << "right strip hits card, not snap edge";
    EXPECT_EQ(StageEntryAt(right, kStageStripW - 1, 90), -1) << "right strip hits card, not snap edge";
    RECT frame{10, 100, 710, 600};
    EXPECT_TRUE(StageBesideRect(frame, RECT{0, 50, 238, 900}, RECT{0, 0, 1920, 1040}, false)) << "window dropped over left strip shifts beside it";
    EXPECT_EQ(frame.left, 238) << "window dropped over left strip shifts beside it";
    EXPECT_EQ(frame.right, 938) << "window dropped over left strip shifts beside it";

    using Set = std::vector<std::wstring>;
    Set stage = {L"notepad.exe|1"};
    std::vector<Set> recent = {{L"calc.exe|2"}, {L"msedge.exe|3", L"code.exe|4"}};
    EXPECT_TRUE(StageMergeGroups(stage, recent, DefaultStageExcluded(), L"notepad.exe|1", {L"code.exe|4", L"msedge.exe|3"}))
        << "lone stage window joins target group and emptied source disappears";
    EXPECT_EQ(stage, (Set{L"msedge.exe|3", L"code.exe|4", L"notepad.exe|1"})) << "lone stage window joins target group and emptied source disappears";
    EXPECT_EQ(recent, (std::vector<Set>{{L"calc.exe|2"}})) << "lone stage window joins target group and emptied source disappears";

    stage = {L"a.exe|1", L"b.exe|2"};
    recent = {{L"c.exe|3"}, {L"d.exe|4"}};
    EXPECT_TRUE(StageMergeGroups(stage, recent, {}, L"a.exe|1", {L"d.exe|4"})) << "multi-window stage parks remaining window at front of strip";
    EXPECT_EQ(stage, (Set{L"d.exe|4", L"a.exe|1"})) << "multi-window stage parks remaining window at front of strip";
    EXPECT_EQ(recent, (std::vector<Set>{{L"b.exe|2"}, {L"c.exe|3"}})) << "multi-window stage parks remaining window at front of strip";

    stage = {L"front.exe|9"};
    recent = {{L"lone.exe|5"}, {L"pair.exe|6", L"pair.exe|7"}, {L"dest.exe|8"}};
    EXPECT_TRUE(StageMergeGroups(stage, recent, {}, L"lone.exe|5", {L"dest.exe|8"})) << "prior active group parks at front and emptied strip group goes away";
    EXPECT_EQ(stage, (Set{L"dest.exe|8", L"lone.exe|5"})) << "prior active group parks at front and emptied strip group goes away";
    EXPECT_EQ(recent, (std::vector<Set>{{L"front.exe|9"}, {L"pair.exe|6", L"pair.exe|7"}}))
        << "prior active group parks at front and emptied strip group goes away";

    const Set keepStage = stage;
    const std::vector<Set> keepRecent = recent;
    EXPECT_FALSE(StageMergeGroups(stage, recent, {L"wechat.exe"}, L"d:\\apps\\wechat\\wechat.exe|10", {L"front.exe|9"})) << "stageExcluded window never merges";
    EXPECT_FALSE(StageMergeGroups(stage, recent, DefaultStageExcluded(), L"c:\\windows\\system32\\snippingtool.exe|11", {L"front.exe|9"}))
        << "default excluded screenshot window never merges";
    EXPECT_FALSE(StageMergeGroups(stage, recent, {}, L"other.exe|12", {L"missing.exe|99"})) << "unknown target changes nothing";
    EXPECT_FALSE(StageMergeGroups(stage, recent, {}, L"front.exe|9", {L"front.exe|9"})) << "self-only group cannot merge into itself";
    EXPECT_EQ(stage, keepStage) << "rejected merges leave stage and strip groups untouched";
    EXPECT_EQ(recent, keepRecent) << "rejected merges leave stage and strip groups untouched";
}

TEST(StageScrollTest, OpenIntentLifecycle)
{
    StageOpenIntent intent;
    intent.Arm(L"editor", 100);
    EXPECT_FALSE(intent.Matches(L"browser", 101)) << "a launch intent never targets another app";
    EXPECT_TRUE(intent.Matches(L"editor", 10099)) << "the requested app joins when its window arrives";
    EXPECT_FALSE(intent.Matches(L"editor", 10100)) << "a stale launch intent expires";
    intent.Arm(L"editor", 20000);
    intent.Cancel();
    EXPECT_FALSE(intent.Matches(L"editor", 20001)) << "disable or stage switching cancels a launch intent";
}

TEST(StageScrollTest, ParkAndAdoptDecisions)
{
    // Park predicate: disabled windows (e.g. blocked by a modal dialog) stay where they are.
    EXPECT_TRUE(ShouldParkStageWindow(false, true, false, true, false, false, true)) << "enabled non-transient window on monitor parks";
    EXPECT_FALSE(ShouldParkStageWindow(false, true, false, true, false, false, false)) << "disabled window is never parked";
    EXPECT_FALSE(ShouldParkStageWindow(true, true, false, true, false, false, true))
        << "parked, hidden, iconic, off-monitor, transient, and fullscreen windows do not park";
    EXPECT_FALSE(ShouldParkStageWindow(false, false, false, true, false, false, true))
        << "parked, hidden, iconic, off-monitor, transient, and fullscreen windows do not park";
    EXPECT_FALSE(ShouldParkStageWindow(false, true, true, true, false, false, true))
        << "parked, hidden, iconic, off-monitor, transient, and fullscreen windows do not park";
    EXPECT_FALSE(ShouldParkStageWindow(false, true, false, false, false, false, true))
        << "parked, hidden, iconic, off-monitor, transient, and fullscreen windows do not park";
    EXPECT_FALSE(ShouldParkStageWindow(false, true, false, true, true, false, true))
        << "parked, hidden, iconic, off-monitor, transient, and fullscreen windows do not park";
    EXPECT_FALSE(ShouldParkStageWindow(false, true, false, true, false, true, true))
        << "parked, hidden, iconic, off-monitor, transient, and fullscreen windows do not park";
    EXPECT_FALSE(ShouldParkStageWindow(false, true, false, true, false, false, true, true))
        << "auxiliary updater/installer/dialog windows are never parked (#330)";

    // Adopt / wait / drop decisions for stage windows.
    EXPECT_EQ(DecideStageAdopt(false, true, false, true, false, false), StageAdoptAction::Up) << "visible non-iconic on monitor stays up";
    EXPECT_EQ(DecideStageAdopt(false, true, false, false, true, false), StageAdoptAction::Drop) << "non-iconic moved off monitor is dropped";
    EXPECT_EQ(DecideStageAdopt(false, true, true, true, true, false), StageAdoptAction::Adopt) << "minimized on managed monitor in up_ is adopted";
    EXPECT_EQ(DecideStageAdopt(false, true, true, true, false, false), StageAdoptAction::Adopt) << "minimized stage window on managed monitor is adopted";
    EXPECT_EQ(DecideStageAdopt(false, true, true, false, true, false), StageAdoptAction::Drop) << "minimized on another display is dropped";
    EXPECT_EQ(DecideStageAdopt(false, true, true, true, false, true), StageAdoptAction::Wait) << "minimized window still restoring waits";
    EXPECT_TRUE(ShouldWaitStageRestore(true, 5000, 2000, true)) << "outbound strip flight keeps waiting beyond settle timeout";
    EXPECT_TRUE(ShouldWaitStageRestore(false, 0, 2000, true)) << "outbound strip flight waits even without prior restoring entry";
    EXPECT_EQ(DecideStageAdopt(false, true, true, true, false, ShouldWaitStageRestore(true, 100, 2000, false)), StageAdoptAction::Wait)
        << "post-flight restoring window within settle window waits";
    EXPECT_EQ(DecideStageAdopt(false, true, true, true, false, ShouldWaitStageRestore(true, 2001, 2000, false)), StageAdoptAction::Adopt)
        << "restoring window exceeding settle window after flight ends is adopted";
    EXPECT_FALSE(ShouldWaitStageRestore(false, 0, 2000, false)) << "inbound flight does not suppress adoption when not restoring";
    EXPECT_EQ(DecideStageAdopt(true, true, true, true, true, false), StageAdoptAction::Drop) << "already parked window is skipped";
    EXPECT_EQ(DecideStageAdopt(false, false, true, true, true, false), StageAdoptAction::Drop) << "hidden window is skipped";
}

TEST(StageScrollTest, PictureScheduleAndBackoff)
{
    // First-picture short delay and failed/blank retry backoff.
    EXPECT_FALSE(ShouldTakeStagePicture(false, false, 0, 299, ULLONG_MAX)) << "first picture waits 300 ms away from caption buttons";
    EXPECT_TRUE(ShouldTakeStagePicture(false, false, 0, 300, ULLONG_MAX)) << "first picture fires at 300 ms";
    EXPECT_FALSE(ShouldTakeStagePicture(false, true, 0, 199, ULLONG_MAX)) << "first picture waits 200 ms on caption buttons";
    EXPECT_TRUE(ShouldTakeStagePicture(false, true, 0, 200, ULLONG_MAX)) << "first picture fires at 200 ms on caption buttons";
    EXPECT_FALSE(ShouldTakeStagePicture(false, true, 0, 400, 100)) << "in-flight first picture does not re-request immediately";
    EXPECT_FALSE(ShouldTakeStagePicture(false, false, 1, 1000, 699)) << "first blank retries after 700 ms";
    EXPECT_TRUE(ShouldTakeStagePicture(false, false, 1, 1000, 700)) << "first blank retries after 700 ms";
    EXPECT_FALSE(ShouldTakeStagePicture(false, false, 2, 3000, 1499)) << "second blank retries after 1500 ms";
    EXPECT_TRUE(ShouldTakeStagePicture(false, false, 2, 3000, 1500)) << "second blank retries after 1500 ms";
    EXPECT_FALSE(ShouldTakeStagePicture(false, false, 3, 9000, 4999)) << "further blanks cap at 5000 ms";
    EXPECT_TRUE(ShouldTakeStagePicture(false, false, 3, 9000, 5000)) << "further blanks cap at 5000 ms";
    EXPECT_FALSE(ShouldTakeStagePicture(true, true, 0, 1499, 5000)) << "refresh with picture still waits 1500 ms settle";
    EXPECT_FALSE(ShouldTakeStagePicture(true, false, 0, 2000, 19999)) << "steady refresh away from buttons is 20 s";
    EXPECT_TRUE(ShouldTakeStagePicture(true, false, 0, 2000, 20000)) << "steady refresh away from buttons is 20 s";
    EXPECT_FALSE(ShouldTakeStagePicture(true, true, 0, 2000, 1499)) << "steady refresh on buttons is 1500 ms";
    EXPECT_TRUE(ShouldTakeStagePicture(true, true, 0, 2000, 1500)) << "steady refresh on buttons is 1500 ms";
}

TEST(StageScrollTest, ReplacePreservesMultiWindowGroup)
{
    using Set = std::vector<std::wstring>;

    // 1. Switching from a 2-window active group {A, B} to {C} keeps {A, B} together as one group.
    Set stage = {L"a.exe|1", L"b.exe|2"};
    std::vector<Set> recent = {{L"c.exe|3"}, {L"d.exe|4"}};
    auto added = StageApplyReplacedGroups(recent, stage, {L"c.exe|3"}, {L"a.exe|1", L"b.exe|2"}, {});
    EXPECT_EQ(added, (std::vector<Set>{{L"a.exe|1", L"b.exe|2"}})) << "parked stage group stays unified";
    EXPECT_EQ(stage, (Set{L"c.exe|3"})) << "target group takes the stage";
    EXPECT_EQ(recent, (std::vector<Set>{{L"a.exe|1", L"b.exe|2"}, {L"d.exe|4"}})) << "prior 2-window group moves to front of strip intact";

    // 2. Switching to the desktop keeps {A, B} together in recent.
    stage = {L"a.exe|1", L"b.exe|2"};
    recent = {{L"d.exe|4"}};
    added = StageApplyReplacedGroups(recent, stage, {}, {L"b.exe|2", L"a.exe|1"}, {});
    EXPECT_EQ(added, (std::vector<Set>{{L"b.exe|2", L"a.exe|1"}})) << "desktop switch keeps active multi-window group together";
    EXPECT_TRUE(stage.empty()) << "desktop switch clears stage";
    EXPECT_EQ(recent, (std::vector<Set>{{L"b.exe|2", L"a.exe|1"}, {L"d.exe|4"}})) << "unified group sits at front of strip";

    // 3. Dragging one window A out of a 3-window group {A, B, C} onto {D} keeps {B, C} together.
    stage = {L"b.exe|2", L"c.exe|3"};
    recent = {{L"d.exe|4"}};
    added = StageApplyReplacedGroups(recent, stage, {L"d.exe|4", L"a.exe|1"}, {L"b.exe|2", L"c.exe|3"}, {});
    EXPECT_EQ(added, (std::vector<Set>{{L"b.exe|2", L"c.exe|3"}})) << "remaining stage windows stay grouped when one is dragged away";
    EXPECT_EQ(stage, (Set{L"d.exe|4", L"a.exe|1"})) << "merged target becomes active stage";
    EXPECT_EQ(recent, (std::vector<Set>{{L"b.exe|2", L"c.exe|3"}})) << "remaining {B, C} forms one strip card";

    // 4. Stray non-stage visible windows park on individual cards behind the unified stage group.
    stage = {L"a.exe|1", L"b.exe|2"};
    recent = {{L"c.exe|3"}, {L"x.exe|10"}};
    added = StageApplyReplacedGroups(recent, stage, {L"c.exe|3"}, {L"a.exe|1", L"b.exe|2"}, {L"x.exe|10", L"y.exe|11"});
    EXPECT_EQ(added, (std::vector<Set>{{L"a.exe|1", L"b.exe|2"}, {L"x.exe|10"}, {L"y.exe|11"}}))
        << "stray non-stage windows do not merge into stage group or each other";
    EXPECT_EQ(recent, (std::vector<Set>{{L"a.exe|1", L"b.exe|2"}, {L"x.exe|10"}, {L"y.exe|11"}}))
        << "prior stage group leads followed by individual non-stage cards";

    // 5. Initial Stage Manager activation with no prior stage group parks each non-stage window alone.
    stage.clear();
    recent.clear();
    added = StageApplyReplacedGroups(recent, stage, {L"a.exe|1"}, {}, {L"b.exe|2", L"c.exe|3"});
    EXPECT_EQ(added, (std::vector<Set>{{L"b.exe|2"}, {L"c.exe|3"}})) << "initial activation keeps each non-stage window separate";
    EXPECT_EQ(stage, (Set{L"a.exe|1"})) << "foreground window takes the stage";
    EXPECT_EQ(recent, (std::vector<Set>{{L"b.exe|2"}, {L"c.exe|3"}})) << "each background app gets its own strip card";
}

TEST(StageScrollTest, NarrowUpdaterStemExemption)
{
    EXPECT_TRUE(IsStageUpdaterStem(L"updater"));
    EXPECT_TRUE(IsStageUpdaterStem(L"autoupdate"));
    EXPECT_TRUE(IsStageUpdaterStem(L"chrome_updater"));
    EXPECT_TRUE(IsStageUpdaterStem(L"myapp-update"));
    EXPECT_FALSE(IsStageUpdaterStem(L"servicebusexplorer"));
    EXPECT_FALSE(IsStageUpdaterStem(L"helper")) << "ordinary helper apps stay managed by Stage Manager";
    EXPECT_FALSE(IsStageUpdaterStem(L"setup")) << "generic setup substring alone does not bypass Stage Manager";
    EXPECT_FALSE(IsStageUpdaterStem(L"notepad"));
}

} // namespace
