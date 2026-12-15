#include "render/panel_capture_bounds.h"

#include <gtest/gtest.h>

namespace {

using atrium::ComputeSecondaryCopyBounds;
using atrium::CopyBoundsCoverPanels;
using atrium::kSecondaryUncoveredFallbackMs;
using atrium::SecondaryBackdropDecision;
using atrium::SecondaryPanelBackdropReady;

const RECT kMon{1920, 0, 3840, 1080};
constexpr int kPad = 24;
constexpr int kSlack = 128;

bool RectEq(RECT a, RECT b) { return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom; }

TEST(PanelCaptureCropTest, ComputeAndCoverBounds)
{
    // 1. Single panel adds pad + slack clamped inside monitor.
    const RECT single{2200, 300, 2600, 700};
    const RECT b1 = ComputeSecondaryCopyBounds({single}, kMon, kPad, kSlack);
    EXPECT_TRUE(RectEq(b1, RECT{2048, 148, 2752, 852})) << "single panel bounds mismatch";
    EXPECT_TRUE(CopyBoundsCoverPanels(b1, {single}, kMon, kPad)) << "initial crop should cover panel";

    // 2. Small move within 64 px fits inside 128 px slack (needs >= pad + 64 alignment margin).
    const RECT shifted{2240, 340, 2640, 740};
    EXPECT_TRUE(CopyBoundsCoverPanels(b1, {shifted}, kMon, kPad)) << "shifted panel within slack should stay covered";

    // 3. Large move beyond slack requires re-cropping.
    const RECT movedFar{2300, 300, 2700, 700};
    EXPECT_FALSE(CopyBoundsCoverPanels(b1, {movedFar}, kMon, kPad)) << "panel moved past headroom must trigger recrop";

    // 4. Multi-panel union + monitor edge clamping.
    const RECT nearEdge{1930, 10, 2100, 120};
    const RECT lowerRight{3700, 900, 3830, 1070};
    const RECT bMulti = ComputeSecondaryCopyBounds({nearEdge, lowerRight}, kMon, kPad, kSlack);
    EXPECT_TRUE(RectEq(bMulti, kMon)) << "multi-panel bounds should clamp cleanly to monitor";
    EXPECT_TRUE(CopyBoundsCoverPanels(bMulti, {nearEdge, lowerRight}, kMon, kPad)) << "monitor-clamped crop covers edge panels";

    // 5. Off-monitor or empty panels yield an empty copy rect and skip false coverage mismatches.
    const RECT primaryOnly{100, 100, 500, 500};
    const RECT emptyPanel{2100, 200, 2100, 200};
    const RECT bOff = ComputeSecondaryCopyBounds({primaryOnly, emptyPanel}, kMon, kPad, kSlack);
    EXPECT_TRUE(IsRectEmpty(&bOff) != FALSE) << "off-monitor panel should produce empty copy bounds";
    EXPECT_TRUE(CopyBoundsCoverPanels(b1, {single, primaryOnly, emptyPanel}, kMon, kPad)) << "off-monitor panels should be ignored";
    EXPECT_FALSE(CopyBoundsCoverPanels(RECT{}, {single}, kMon, kPad)) << "empty copy bounds must not cover visible panel";
}

TEST(PanelCaptureCropTest, SecondaryPanelBackdropDecisions)
{
    const RECT single{2200, 300, 2600, 700};
    const RECT b1 = ComputeSecondaryCopyBounds({single}, kMon, kPad, kSlack);
    const RECT movedFar{2300, 300, 2700, 700};

    // 6. Full-monitor copy (partialCopy=false) always covers the panel and clears pendingFresh.
    const SecondaryBackdropDecision fullInit = SecondaryPanelBackdropReady(false, kMon, movedFar, kMon, kPad, true, false, false, false, true, 0.0);
    EXPECT_TRUE(fullInit.covered) << "full-monitor capture should cover panel and clear pendingFresh";
    EXPECT_TRUE(fullInit.updateBackdrop) << "full-monitor capture should cover panel and clear pendingFresh";
    EXPECT_FALSE(fullInit.pendingFresh) << "full-monitor capture should cover panel and clear pendingFresh";
    EXPECT_FALSE(fullInit.waitForFresh) << "full-monitor capture should cover panel and clear pendingFresh";

    // 7. Partial copy covering the panel updates when pendingFresh is set and skips redundant updates when idle.
    const SecondaryBackdropDecision coveredPending = SecondaryPanelBackdropReady(true, b1, single, kMon, kPad, true, false, false, true, true, 0.0);
    EXPECT_TRUE(coveredPending.covered) << "covered panel with pendingFresh should update and clear pendingFresh";
    EXPECT_TRUE(coveredPending.updateBackdrop) << "covered panel with pendingFresh should update and clear pendingFresh";
    EXPECT_FALSE(coveredPending.pendingFresh) << "covered panel with pendingFresh should update and clear pendingFresh";
    EXPECT_FALSE(coveredPending.waitForFresh) << "covered panel with pendingFresh should update and clear pendingFresh";
    const SecondaryBackdropDecision coveredIdle = SecondaryPanelBackdropReady(true, b1, single, kMon, kPad, true, false, false, true, false, 0.0);
    EXPECT_TRUE(coveredIdle.covered) << "covered idle panel without pendingFresh should not update";
    EXPECT_FALSE(coveredIdle.updateBackdrop) << "covered idle panel without pendingFresh should not update";
    EXPECT_FALSE(coveredIdle.pendingFresh) << "covered idle panel without pendingFresh should not update";
    EXPECT_FALSE(coveredIdle.waitForFresh) << "covered idle panel without pendingFresh should not update";

    // 8. Uncovered partial copy with an existing backdrop refuses stale pixels and retains pendingFresh.
    const SecondaryBackdropDecision uncoveredWithBackdrop = SecondaryPanelBackdropReady(true, b1, movedFar, kMon, kPad, true, false, true, true, false, 0.0);
    EXPECT_FALSE(uncoveredWithBackdrop.covered) << "uncovered panel with existing backdrop must skip stale update and set pendingFresh";
    EXPECT_FALSE(uncoveredWithBackdrop.updateBackdrop) << "uncovered panel with existing backdrop must skip stale update and set pendingFresh";
    EXPECT_TRUE(uncoveredWithBackdrop.pendingFresh) << "uncovered panel with existing backdrop must skip stale update and set pendingFresh";
    EXPECT_FALSE(uncoveredWithBackdrop.waitForFresh) << "uncovered panel with existing backdrop must skip stale update and set pendingFresh";

    // 9. Uncovered partial copy without a backdrop waits up to 150 ms, then falls back to avoid starving WM_GLASS_READY.
    const SecondaryBackdropDecision uncoveredWait =
        SecondaryPanelBackdropReady(true, b1, movedFar, kMon, kPad, true, false, false, false, false, kSecondaryUncoveredFallbackMs - 1.0);
    EXPECT_FALSE(uncoveredWait.covered) << "uncovered panel without backdrop should wait before 150 ms";
    EXPECT_FALSE(uncoveredWait.updateBackdrop) << "uncovered panel without backdrop should wait before 150 ms";
    EXPECT_TRUE(uncoveredWait.pendingFresh) << "uncovered panel without backdrop should wait before 150 ms";
    EXPECT_TRUE(uncoveredWait.waitForFresh) << "uncovered panel without backdrop should wait before 150 ms";
    const SecondaryBackdropDecision uncoveredFallback =
        SecondaryPanelBackdropReady(true, b1, movedFar, kMon, kPad, true, false, false, false, false, kSecondaryUncoveredFallbackMs);
    EXPECT_FALSE(uncoveredFallback.covered) << "uncovered panel without backdrop should fall back at 150 ms while keeping pendingFresh";
    EXPECT_TRUE(uncoveredFallback.updateBackdrop) << "uncovered panel without backdrop should fall back at 150 ms while keeping pendingFresh";
    EXPECT_TRUE(uncoveredFallback.pendingFresh) << "uncovered panel without backdrop should fall back at 150 ms while keeping pendingFresh";
    EXPECT_FALSE(uncoveredFallback.waitForFresh) << "uncovered panel without backdrop should fall back at 150 ms while keeping pendingFresh";
    const SecondaryBackdropDecision uncoveredNoTex =
        SecondaryPanelBackdropReady(true, b1, movedFar, kMon, kPad, false, false, false, false, false, kSecondaryUncoveredFallbackMs);
    EXPECT_FALSE(uncoveredNoTex.covered) << "uncovered panel without texture cannot update backdrop";
    EXPECT_FALSE(uncoveredNoTex.updateBackdrop) << "uncovered panel without texture cannot update backdrop";
    EXPECT_TRUE(uncoveredNoTex.pendingFresh) << "uncovered panel without texture cannot update backdrop";
    EXPECT_FALSE(uncoveredNoTex.waitForFresh) << "uncovered panel without texture cannot update backdrop";
}

} // namespace
