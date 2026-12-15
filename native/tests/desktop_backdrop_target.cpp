#include "render/desktop_backdrop.h"
#include "render/desktop_backdrop_target.h"

#include <gtest/gtest.h>

#include <vector>

using atrium::DesktopBackdropTarget;
using atrium::DesktopHostCandidate;
using atrium::SelectDesktopBackdropTarget;

namespace {

HWND FakeHwnd(uintptr_t v) { return reinterpret_cast<HWND>(v); }

DesktopHostCandidate MakeProgman(uintptr_t id, bool hasDefView)
{
    return DesktopHostCandidate{
        .hwnd = FakeHwnd(id),
        .isProgman = true,
        .hasDefView = hasDefView,
        .visible = true,
        .cloaked = false,
        .hasVisibleChild = false,
        .rect = RECT{0, 0, 1920, 1080},
    };
}

DesktopHostCandidate MakeWorker(uintptr_t id, bool hasDefView, bool visible, bool cloaked, bool hasVisibleChild, RECT rect = {0, 0, 1920, 1080})
{
    return DesktopHostCandidate{
        .hwnd = FakeHwnd(id),
        .isProgman = false,
        .hasDefView = hasDefView,
        .visible = visible,
        .cloaked = cloaked,
        .hasVisibleChild = hasVisibleChild,
        .rect = rect,
    };
}

TEST(DesktopBackdropTargetTest, RaisedAndUnsplitDesktop)
{
    // Windows 11 24H2+ Raised Desktop keeps SHELLDLL_DefView inside Progman even if extra WorkerWs exist.
    const std::vector<DesktopHostCandidate> raised = {
        MakeWorker(0x10, false, true, false, true),
        MakeProgman(0x20, true),
    };
    const DesktopBackdropTarget t1 = SelectDesktopBackdropTarget(raised);
    EXPECT_TRUE(t1.hwnd == FakeHwnd(0x20) && t1.isProgman) << "24H2+ Raised Desktop selects Progman";

    const std::vector<DesktopHostCandidate> unsplit = {MakeProgman(0x21, true)};
    const DesktopBackdropTarget t2 = SelectDesktopBackdropTarget(unsplit);
    EXPECT_TRUE(t2.hwnd == FakeHwnd(0x21) && t2.isProgman) << "unsplit desktop selects Progman";
}

TEST(DesktopBackdropTargetTest, SplitDesktopWithLiveWallpaper)
{
    // Win10 / Win11 23H2: DefView WorkerW -> Wallpaper WorkerW (behind DefView) -> Progman (no DefView).
    const std::vector<DesktopHostCandidate> splitLive = {
        MakeWorker(0x100, true, true, false, false),
        MakeWorker(0x200, false, true, false, true),
        MakeProgman(0x300, false),
    };
    const DesktopBackdropTarget t = SelectDesktopBackdropTarget(splitLive);
    EXPECT_TRUE(t.hwnd == FakeHwnd(0x200) && !t.isProgman) << "23H2 split desktop with live wallpaper selects WorkerW behind DefView";
}

TEST(DesktopBackdropTargetTest, SplitDesktopFallbacks)
{
    // Split desktop without a live wallpaper child falls back to Progman.
    const std::vector<DesktopHostCandidate> noChild = {
        MakeWorker(0x100, true, true, false, false),
        MakeWorker(0x200, false, true, false, false),
        MakeProgman(0x300, false),
    };
    const DesktopBackdropTarget t1 = SelectDesktopBackdropTarget(noChild);
    EXPECT_TRUE(t1.hwnd == FakeHwnd(0x300) && t1.isProgman) << "split desktop without visible child falls back to Progman";

    // Hidden, cloaked, or undersized WorkerW behind DefView must be ignored.
    const std::vector<DesktopHostCandidate> invalidWorkers = {
        MakeWorker(0x100, true, true, false, false),
        MakeWorker(0x201, false, false, false, true),
        MakeWorker(0x202, false, true, true, true),
        MakeWorker(0x203, false, true, false, true, RECT{0, 0, 100, 100}),
        MakeProgman(0x300, false),
    };
    const DesktopBackdropTarget t2 = SelectDesktopBackdropTarget(invalidWorkers);
    EXPECT_TRUE(t2.hwnd == FakeHwnd(0x300) && t2.isProgman) << "hidden, cloaked, or tiny WorkerW falls back to Progman";

    // A stray WorkerW above SHELLDLL_DefView in Z-order must not be picked as a wallpaper host.
    const std::vector<DesktopHostCandidate> strayAbove = {
        MakeWorker(0x050, false, true, false, true),
        MakeWorker(0x100, true, true, false, false),
        MakeProgman(0x300, false),
    };
    const DesktopBackdropTarget t3 = SelectDesktopBackdropTarget(strayAbove);
    EXPECT_TRUE(t3.hwnd == FakeHwnd(0x300) && t3.isProgman) << "stray WorkerW above DefView is ignored";
}

TEST(DesktopBackdropTargetTest, SkipFailedWorkerAndMissingDesktop)
{
    const std::vector<DesktopHostCandidate> splitLive = {
        MakeWorker(0x100, true, true, false, false),
        MakeWorker(0x200, false, true, false, true),
        MakeProgman(0x300, false),
    };
    const DesktopBackdropTarget skippedToProgman = SelectDesktopBackdropTarget(splitLive, FakeHwnd(0x200));
    EXPECT_TRUE(skippedToProgman.hwnd == FakeHwnd(0x300) && skippedToProgman.isProgman) << "skipWorker falls back to Progman";

    const std::vector<DesktopHostCandidate> twoWorkers = {
        MakeWorker(0x100, true, true, false, false),
        MakeWorker(0x200, false, true, false, true),
        MakeWorker(0x250, false, true, false, true),
        MakeProgman(0x300, false),
    };
    const DesktopBackdropTarget skippedToSecond = SelectDesktopBackdropTarget(twoWorkers, FakeHwnd(0x200));
    EXPECT_TRUE(skippedToSecond.hwnd == FakeHwnd(0x250) && !skippedToSecond.isProgman) << "skipWorker can select next valid WorkerW";

    const DesktopBackdropTarget empty = SelectDesktopBackdropTarget({});
    EXPECT_TRUE(empty.hwnd == nullptr && empty.isProgman) << "empty candidate list returns null target";
}

TEST(DesktopBackdropTargetTest, RetryBackoffCurve)
{
    EXPECT_EQ(atrium::ComputeDesktopBackdropRetryDelayMs(0), 2000.0) << "Progman hard failure retry backoff follows 2s -> 10s -> 60s -> 300s cap";
    EXPECT_EQ(atrium::ComputeDesktopBackdropRetryDelayMs(1), 2000.0) << "Progman hard failure retry backoff follows 2s -> 10s -> 60s -> 300s cap";
    EXPECT_EQ(atrium::ComputeDesktopBackdropRetryDelayMs(2), 10000.0) << "Progman hard failure retry backoff follows 2s -> 10s -> 60s -> 300s cap";
    EXPECT_EQ(atrium::ComputeDesktopBackdropRetryDelayMs(3), 60000.0) << "Progman hard failure retry backoff follows 2s -> 10s -> 60s -> 300s cap";
    EXPECT_EQ(atrium::ComputeDesktopBackdropRetryDelayMs(4), 300000.0) << "Progman hard failure retry backoff follows 2s -> 10s -> 60s -> 300s cap";
    EXPECT_EQ(atrium::ComputeDesktopBackdropRetryDelayMs(10), 300000.0) << "Progman hard failure retry backoff follows 2s -> 10s -> 60s -> 300s cap";
}

} // namespace
