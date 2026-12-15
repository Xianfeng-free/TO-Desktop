#include "shell/tray_host.h"
#include "shell/tray_host_wire.h"

#include <gtest/gtest.h>

#include <chrono>

using namespace atrium;

namespace {

TEST(TrayHostExitTest, StartAllBackYieldPolicy)
{
    EXPECT_FALSE(ShouldYieldToStartAllBack(false, false)) << "ShouldYieldToStartAllBack truth table mismatch";
    EXPECT_FALSE(ShouldYieldToStartAllBack(false, true)) << "ShouldYieldToStartAllBack truth table mismatch";
    EXPECT_FALSE(ShouldYieldToStartAllBack(true, true)) << "ShouldYieldToStartAllBack truth table mismatch";
    EXPECT_TRUE(ShouldYieldToStartAllBack(true, false)) << "ShouldYieldToStartAllBack truth table mismatch";

    TrayHostYieldPolicy policy;
    EXPECT_FALSE(policy.OnShellPid(100, true, true)) << "OnShellPid(100, true, true) should not yield when disabled for current user";
    EXPECT_TRUE(policy.hasStartAllBackModule) << "OnShellPid(100, true, true) should not yield when disabled for current user";
    EXPECT_FALSE(policy.hasStartAllBack) << "OnShellPid(100, true, true) should not yield when disabled for current user";
    EXPECT_FALSE(policy.Yielded()) << "OnShellPid(100, true, true) should not yield when disabled for current user";
    EXPECT_EQ(policy.Reason(), TrayHostYieldReason::None) << "OnShellPid(100, true, true) should not yield when disabled for current user";

    EXPECT_FALSE(policy.OnStartAllBackActive(false)) << "OnStartAllBackActive(false) should be a no-op when already inactive";

    EXPECT_FALSE(policy.OnStartAllBackActive(true)) << "OnStartAllBackActive(true) should yield without changing shellPid";
    EXPECT_EQ(policy.shellPid, 100u) << "OnStartAllBackActive(true) should yield without changing shellPid";
    EXPECT_TRUE(policy.hasStartAllBack) << "OnStartAllBackActive(true) should yield without changing shellPid";
    EXPECT_TRUE(policy.Yielded()) << "OnStartAllBackActive(true) should yield without changing shellPid";
    EXPECT_EQ(policy.Reason(), TrayHostYieldReason::StartAllBack) << "OnStartAllBackActive(true) should yield without changing shellPid";

    EXPECT_FALSE(policy.OnStartAllBackActive(true)) << "OnStartAllBackActive(true) should be a no-op when already active";

    EXPECT_TRUE(policy.OnStartAllBackActive(false)) << "OnStartAllBackActive(false) should clear StartAllBack yield without changing shellPid";
    EXPECT_EQ(policy.shellPid, 100u) << "OnStartAllBackActive(false) should clear StartAllBack yield without changing shellPid";
    EXPECT_FALSE(policy.hasStartAllBack) << "OnStartAllBackActive(false) should clear StartAllBack yield without changing shellPid";
    EXPECT_FALSE(policy.Yielded()) << "OnStartAllBackActive(false) should clear StartAllBack yield without changing shellPid";
    EXPECT_EQ(policy.Reason(), TrayHostYieldReason::None) << "OnStartAllBackActive(false) should clear StartAllBack yield without changing shellPid";

    EXPECT_FALSE(policy.OnShellPid(200, true)) << "2-arg OnShellPid(200, true) should yield";
    EXPECT_TRUE(policy.hasStartAllBackModule) << "2-arg OnShellPid(200, true) should yield";
    EXPECT_TRUE(policy.hasStartAllBack) << "2-arg OnShellPid(200, true) should yield";
    EXPECT_TRUE(policy.Yielded()) << "2-arg OnShellPid(200, true) should yield";
    EXPECT_EQ(policy.Reason(), TrayHostYieldReason::StartAllBack) << "2-arg OnShellPid(200, true) should yield";

    EXPECT_TRUE(policy.OnShellPid(300, true, true)) << "OnShellPid(300, true, true) should resume when disabled for current user";
    EXPECT_TRUE(policy.hasStartAllBackModule) << "OnShellPid(300, true, true) should resume when disabled for current user";
    EXPECT_FALSE(policy.hasStartAllBack) << "OnShellPid(300, true, true) should resume when disabled for current user";
    EXPECT_FALSE(policy.Yielded()) << "OnShellPid(300, true, true) should resume when disabled for current user";
    EXPECT_EQ(policy.Reason(), TrayHostYieldReason::None) << "OnShellPid(300, true, true) should resume when disabled for current user";
}

TEST(TrayHostExitTest, RapidLossYieldPolicy)
{
    TrayHostYieldPolicy policy;
    bool newlyYielded = false;

    // 100ms bursts within kLossSampleMs (400ms) must not increment rapidLosses.
    EXPECT_TRUE(policy.OnExplorerFirst(1000, newlyYielded)) << "first loss should record rapidLosses=1";
    EXPECT_FALSE(newlyYielded) << "first loss should record rapidLosses=1";
    EXPECT_EQ(policy.rapidLosses, 1) << "first loss should record rapidLosses=1";
    EXPECT_EQ(policy.lastLossAt, 1000ULL) << "first loss should record rapidLosses=1";
    for (ULONGLONG t : {1100ULL, 1200ULL, 1399ULL}) {
        EXPECT_TRUE(policy.OnExplorerFirst(t, newlyYielded)) << "sub-sample burst at " << t << " should be debounced";
        EXPECT_FALSE(newlyYielded) << "sub-sample burst at " << t << " should be debounced";
        EXPECT_EQ(policy.rapidLosses, 1) << "sub-sample burst at " << t << " should be debounced";
        EXPECT_EQ(policy.lastLossAt, 1000ULL) << "sub-sample burst at " << t << " should be debounced";
    }

    // Samples >= 400ms apart accumulate to kRapidLossLimit (6) -> flat kRapidBackoffMs backoff.
    ULONGLONG t = 1400;
    for (int i = 2; i < TrayHostYieldPolicy::kRapidLossLimit; ++i, t += 400) {
        EXPECT_TRUE(policy.OnExplorerFirst(t, newlyYielded)) << "expected rapidLosses=" << i << " at " << t;
        EXPECT_FALSE(newlyYielded) << "expected rapidLosses=" << i << " at " << t;
        EXPECT_EQ(policy.rapidLosses, i) << "expected rapidLosses=" << i << " at " << t;
    }
    EXPECT_FALSE(policy.OnExplorerFirst(t, newlyYielded)) << "6th sampled loss should trigger RapidLoss backoff";
    EXPECT_TRUE(newlyYielded) << "6th sampled loss should trigger RapidLoss backoff";
    EXPECT_EQ(policy.Reason(), TrayHostYieldReason::RapidLoss) << "6th sampled loss should trigger RapidLoss backoff";
    EXPECT_EQ(policy.retryAt, t + TrayHostYieldPolicy::kRapidBackoffMs) << "6th sampled loss should trigger RapidLoss backoff";
    EXPECT_FALSE(policy.OnExplorerFirst(t + TrayHostYieldPolicy::kRapidBackoffMs - 1, newlyYielded)) << "should stay yielded during backoff";
    EXPECT_FALSE(newlyYielded) << "should stay yielded during backoff";

    // Recovery after backoff expires allows reclaim again, and OnFirst() resets rapid-loss state.
    t += TrayHostYieldPolicy::kRapidBackoffMs;
    EXPECT_TRUE(policy.OnExplorerFirst(t, newlyYielded)) << "post-backoff recovery should allow reclaim";
    EXPECT_FALSE(newlyYielded) << "post-backoff recovery should allow reclaim";
    EXPECT_EQ(policy.rapidLosses, 1) << "post-backoff recovery should start a fresh loss window";
    EXPECT_FALSE(policy.OnFirst()) << "OnFirst() should reset rapid-loss state";
    EXPECT_FALSE(policy.Yielded()) << "OnFirst() should reset rapid-loss state";
    EXPECT_EQ(policy.lastLossAt, 0ULL) << "OnFirst() should reset rapid-loss state";
    EXPECT_EQ(policy.rapidLosses, 0) << "OnFirst() should reset rapid-loss state";
}

TEST(TrayHostExitTest, DelayedStartStopCyclesExitQuickly)
{
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 20; ++i) {
        TrayHost host(nullptr, WM_APP, 0, 60000);
        EXPECT_FALSE(host.Running()) << "host reported Running() before delayed start finished";
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    EXPECT_LE(elapsed, 5000) << "start/stop loop took too long (" << elapsed << " ms)";
}

TEST(TrayHostExitTest, QueryShellIconRectWireFormat)
{
    RECT empty{};
    EXPECT_FALSE(tray_wire::QueryShellIconRect(nullptr, nullptr, 0, nullptr, empty));

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
        if (m == WM_COPYDATA) {
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(l);
            if (cds && cds->dwData == 3 && cds->cbData >= sizeof(tray_wire::NotifyIconIdentifier32)) {
                const auto* id = static_cast<const tray_wire::NotifyIconIdentifier32*>(cds->lpData);
                if (w == tray_wire::kBypassHostQueryWParam && id->signature == tray_wire::kSignature && id->uID == 77) {
                    if (id->message == 1)
                        return MAKELONG(100, 200);
                    if (id->message == 2)
                        return MAKELONG(24, 24);
                }
                if (w == tray_wire::kBypassHostQueryWParam && id->signature == tray_wire::kSignature && id->uID == 78) {
                    if (id->message == 1)
                        return MAKELONG(static_cast<WORD>(static_cast<SHORT>(-100)), static_cast<WORD>(static_cast<SHORT>(-50)));
                    if (id->message == 2)
                        return MAKELONG(24, 32);
                }
            }
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"AtriumWireIconRectTest";
    RegisterClassExW(&wc);
    HWND mockShell = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    ASSERT_NE(mockShell, nullptr);

    RECT got{};
    EXPECT_TRUE(tray_wire::QueryShellIconRect(mockShell, mockShell, 77, nullptr, got));
    EXPECT_TRUE(got.left == 100 && got.top == 200 && got.right == 124 && got.bottom == 224);

    RECT neg{};
    EXPECT_TRUE(tray_wire::QueryShellIconRect(mockShell, mockShell, 78, nullptr, neg));
    EXPECT_TRUE(neg.left == -100 && neg.top == -50 && neg.right == -76 && neg.bottom == -18);

    RECT missing{};
    EXPECT_FALSE(tray_wire::QueryShellIconRect(mockShell, mockShell, 88, nullptr, missing));
    DestroyWindow(mockShell);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

} // namespace
