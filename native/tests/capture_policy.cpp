#include "render/capture.h"
#include "render/capture_policy.h"
#include "render/panel_glass_host.h"

#include <gtest/gtest.h>

using atrium::CapturePolicy;

namespace {

void EscalateToMonitorCapture(CapturePolicy& policy, uint64_t& outTime)
{
    policy.BeginSession();
    ASSERT_FALSE(policy.PollBlackBackdrop(true, 0.f, 1000));
    ASSERT_EQ(policy.OnBlackOverLitScreen(1, 2600), CapturePolicy::BlackAction::RestartCapture);
    policy.BeginSession();
    ASSERT_FALSE(policy.PollBlackBackdrop(true, 0.f, 2700));
    ASSERT_TRUE(policy.PollBlackBackdrop(true, 0.f, 4201));
    ASSERT_EQ(policy.OnBlackOverLitScreen(1, 4201), CapturePolicy::BlackAction::SwitchToMonitorCapture);
    outTime = 4201;
}

void DriveWallpaperBlackout(CapturePolicy& policy, uint64_t& t)
{
    ASSERT_EQ(policy.OnBlackOverLitScreen(1, t + 1000), CapturePolicy::BlackAction::RestartCapture);
    ASSERT_EQ(policy.OnBlackOverLitScreen(1, t + 3000), CapturePolicy::BlackAction::FallbackToWallpaper);
    ASSERT_TRUE(policy.ShouldExitBlackoutWallpaper(true, t + 33000));
    t += 33000;
}

TEST(CapturePolicyTest, InitialSelectionAndDuplicationBackoff)
{
    CapturePolicy policy;
    EXPECT_EQ(policy.ChooseInitialSource(false, 0), CapturePolicy::InitialSource::Duplication) << "starts with Desktop Duplication";
    EXPECT_EQ(policy.ChooseInitialSource(true, 0), CapturePolicy::InitialSource::Wallpaper) << "remote-control mode uses wallpaper";
    EXPECT_FALSE(policy.ShouldExitBlackoutWallpaper(false, 100000)) << "remote wallpaper has no blackout expiry";

    policy.OnDuplicationUnavailable(1000);
    EXPECT_EQ(policy.ChooseInitialSource(false, 1000), CapturePolicy::InitialSource::MonitorCapture)
        << "unavailable Desktop Duplication falls back to MonitorCapture";
    EXPECT_EQ(policy.ChooseInitialSource(true, 1000), CapturePolicy::InitialSource::Wallpaper) << "remote-control mode still overrides MonitorCapture";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, 0, 30999)) << "does not probe before 30 s backoff";
    EXPECT_FALSE(policy.ShouldProbeDuplication(false, false, false, 0, 31000)) << "does not probe while hidden";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, true, false, 0, 31000)) << "does not probe in remote mode";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, true, 0, 31000)) << "does not probe when capture already keeps own windows out";
    EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, 0, 31000)) << "probes once 30 s backoff elapses";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, 0, 90999)) << "failed probe arms 60 s backoff";
    EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, 0, 91000)) << "probes again after 60 s backoff";

    policy.OnDuplicationRecovered();
    EXPECT_EQ(policy.ChooseInitialSource(false, 61000), CapturePolicy::InitialSource::Duplication) << "recovery restores Desktop Duplication on next session";
}

TEST(CapturePolicyTest, BlackPollThresholdAndReArm)
{
    CapturePolicy policy;
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 1000)) << "first dark frame starts the 1500 ms timer";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.01f, 2500)) << "exact 1500 ms and 0.01 luma boundary stays below threshold";
    EXPECT_TRUE(policy.PollBlackBackdrop(true, 0.f, 2501)) << "sustained dark backdrop triggers ScreenLitAbove check beyond 1500 ms";

    // A genuinely dark screen never calls OnBlackOverLitScreen and must wait another 1500 ms.
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 2516)) << "next frame re-arms dark timer after a true dark screen";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 4016)) << "second dark window holds through 1500 ms";
    EXPECT_TRUE(policy.PollBlackBackdrop(true, 0.f, 4017)) << "second dark window triggers only after another 1500 ms";
    EXPECT_EQ(policy.ChooseInitialSource(false, 4017), CapturePolicy::InitialSource::Duplication) << "true dark screens never escalate capture fallback";
}

TEST(CapturePolicyTest, BlackPollResetAndLitStrikeClear)
{
    CapturePolicy policy;
    // Bright backdrop or ineligibility resets the dark-duration timer.
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 5000)) << "dark timer starts";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.02f, 6400)) << "bright backdrop cancels pending dark timer";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 6450)) << "dark timer restarts cleanly";
    EXPECT_FALSE(policy.PollBlackBackdrop(false, 0.f, 7900)) << "ineligible state cancels pending dark timer";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 7950)) << "re-arm after ineligible state";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 9450)) << "1500 ms boundary after re-arm";
    EXPECT_TRUE(policy.PollBlackBackdrop(true, 0.f, 9451)) << "triggers 1501 ms after re-arm";

    // One lit-screen strike clears once the backdrop stays lit for more than 30 s.
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, 10000), CapturePolicy::BlackAction::RestartCapture) << "first black-over-lit strike restarts capture";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.5f, 40000)) << "exactly 30 s lit does not clear restart count";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.5f, 40001)) << "more than 30 s lit clears restart count";
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, 42000), CapturePolicy::BlackAction::RestartCapture) << "cleared count restarts capture instead of escalating";
}

TEST(CapturePolicyTest, BlackEscalationToMonitorCapture)
{
    CapturePolicy policy;
    policy.BeginSession();
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 1000)) << "starts dark timer before session switch";
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, 2600), CapturePolicy::BlackAction::RestartCapture) << "first strike restarts Desktop Duplication";

    policy.BeginSession();
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 2700)) << "BeginSession cleared any prior dark timer";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 4200)) << "waits full 1500 ms in the new session";
    EXPECT_TRUE(policy.PollBlackBackdrop(true, 0.f, 4201)) << "detects sustained black in second session";
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, 4201), CapturePolicy::BlackAction::SwitchToMonitorCapture)
        << "second strike switches to MonitorCapture and pins black generation";
    EXPECT_EQ(policy.ChooseInitialSource(false, 4201), CapturePolicy::InitialSource::MonitorCapture) << "next session starts on MonitorCapture";
}

TEST(CapturePolicyTest, BlackBackoffAndWallpaperBlackout)
{
    CapturePolicy policy;
    uint64_t t = 0;
    EscalateToMonitorCapture(policy, t);

    // Same display generation retries Desktop Duplication with capped exponential backoff: 2s -> 4s -> 8s -> ... -> 120s.
    const uint64_t blackSteps[] = {2000, 4000, 8000, 16000, 32000, 64000, 120000, 120000};
    for (uint64_t step : blackSteps) {
        EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, 1, t + step - 1)) << "same generation does not probe before black retry backoff elapses";
        EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, 1, t + step)) << "same generation probes once black retry backoff elapses";
        t += step;
    }

    // Two black-over-lit strikes on MonitorCapture escalate to 30 s wallpaper blackout.
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, t + 1000), CapturePolicy::BlackAction::RestartCapture) << "first MonitorCapture black strike restarts capture";
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, t + 3000), CapturePolicy::BlackAction::FallbackToWallpaper)
        << "second MonitorCapture black strike falls back to wallpaper for 30 s";
    EXPECT_EQ(policy.ChooseInitialSource(false, t + 3000), CapturePolicy::InitialSource::Wallpaper) << "blackout session selects wallpaper";
    EXPECT_FALSE(policy.ShouldExitBlackoutWallpaper(true, t + 32999)) << "wallpaper blackout holds until 30 s";
    EXPECT_TRUE(policy.ShouldExitBlackoutWallpaper(true, t + 33000)) << "wallpaper blackout exits at 30 s";
    EXPECT_EQ(policy.ChooseInitialSource(false, t + 33000), CapturePolicy::InitialSource::MonitorCapture) << "post-wallpaper session returns to MonitorCapture";
}

TEST(CapturePolicyTest, LitRecoveryResetsBlackBackoff)
{
    CapturePolicy policy;
    uint64_t t = 0;
    EscalateToMonitorCapture(policy, t);
    ASSERT_TRUE(policy.ShouldProbeDuplication(true, false, false, 1, t + 2000));
    t += 2000;
    DriveWallpaperBlackout(policy, t);

    // Recovery followed by > kBlackWindowMs lit frames resets black retry backoff back to 2 s.
    policy.OnDuplicationRecovered();
    const uint64_t litStart = t + 1000;
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.5f, litStart)) << "starts lit recovery window";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.5f, litStart + CapturePolicy::kBlackWindowMs))
        << "exactly kBlackWindowMs lit does not reset black retry backoff";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.5f, litStart + CapturePolicy::kBlackWindowMs + 1)) << "beyond kBlackWindowMs lit resets black retry backoff";

    const uint64_t reblackAt = litStart + CapturePolicy::kBlackWindowMs + 2000;
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, reblackAt), CapturePolicy::BlackAction::RestartCapture) << "first strike after lit recovery restarts capture";
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, reblackAt + 1000), CapturePolicy::BlackAction::SwitchToMonitorCapture)
        << "second strike switches back to MonitorCapture";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, 1, reblackAt + 2999)) << "reset black backoff waits 2 s";
    EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, 1, reblackAt + 3000)) << "reset black backoff probes at 2 s";
}

TEST(CapturePolicyTest, GenerationChangeClearsBlackEscalation)
{
    CapturePolicy policy;
    uint64_t t = 0;
    EscalateToMonitorCapture(policy, t);

    // Display generation change clears black escalation and resets black retry backoff to 2 s.
    policy.BeginSession(0, 2);
    const uint64_t gen2At = t + 5000;
    EXPECT_EQ(policy.ChooseInitialSource(false, gen2At), CapturePolicy::InitialSource::Duplication)
        << "generation change restores Duplication as initial source";
    EXPECT_EQ(policy.OnBlackOverLitScreen(2, gen2At), CapturePolicy::BlackAction::RestartCapture) << "first black strike on generation 2 restarts capture";
    EXPECT_EQ(policy.OnBlackOverLitScreen(2, gen2At + 1000), CapturePolicy::BlackAction::SwitchToMonitorCapture)
        << "second black strike on generation 2 switches to MonitorCapture";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, 2, gen2At + 2999)) << "generation 2 starts at 2 s black backoff";
    EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, 2, gen2At + 3000)) << "generation 2 probes at 2 s";

    policy.OnDuplicationRecovered();
    policy.OnDuplicationUnavailable(gen2At + 5000);
    EXPECT_EQ(policy.ChooseInitialSource(false, gen2At + 5000), CapturePolicy::InitialSource::MonitorCapture)
        << "recovered policy can still fall back cleanly on subsequent unavailability";
    EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, 2, gen2At + 35000))
        << "recovery cleared prior black escalation so temporary unavailability retries after 30 s on generation 2";
}

TEST(CapturePolicyTest, ElsewhereSuppressesSameMonitorAndPersists)
{
    constexpr uintptr_t kMonA = 0x1001;
    constexpr uint64_t kHourMs = 3600ULL * 1000ULL;

    CapturePolicy policy;
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(1000, CapturePolicy::DuplicationFailure::Elsewhere, kMonA, 1);

    EXPECT_EQ(policy.ChooseInitialSource(false, 1000), CapturePolicy::InitialSource::MonitorCapture) << "Elsewhere failure falls back to MonitorCapture";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, 31000)) << "Elsewhere suppresses probe after 30 s on same monitor and generation";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, 1000 + kHourMs))
        << "Elsewhere suppresses probe after 1 hour on same monitor and generation";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, 1000 + 24 * kHourMs))
        << "Elsewhere suppresses probe after 24 hours on same monitor and generation";

    // Same monitor and generation on a new session stays on MonitorCapture.
    policy.BeginSession(kMonA, 1);
    EXPECT_EQ(policy.ChooseInitialSource(false, 1000 + 24 * kHourMs), CapturePolicy::InitialSource::MonitorCapture)
        << "Elsewhere persists across sessions on the same monitor and generation";
}

TEST(CapturePolicyTest, ElsewhereClearsOnMonitorOrTopologyChange)
{
    constexpr uintptr_t kMonA = 0x1001;
    constexpr uintptr_t kMonB = 0x2002;
    constexpr uint64_t kHourMs = 3600ULL * 1000ULL;

    CapturePolicy policy;
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(1000, CapturePolicy::DuplicationFailure::Elsewhere, kMonA, 1);

    // Follow Mode moves to a different monitor in the same display generation.
    policy.BeginSession(kMonB, 1);
    EXPECT_EQ(policy.ChooseInitialSource(false, 2000 + 24 * kHourMs), CapturePolicy::InitialSource::Duplication)
        << "moving to another monitor immediately retries Duplication";

    // Elsewhere on monitor A clears when display topology generation changes.
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(5000, CapturePolicy::DuplicationFailure::Elsewhere, kMonA, 1);
    policy.BeginSession(kMonA, 2);
    EXPECT_EQ(policy.ChooseInitialSource(false, 6000), CapturePolicy::InitialSource::Duplication) << "display topology change immediately retries Duplication";
}

TEST(CapturePolicyTest, ElsewhereMonitorCaptureBlackEscalation)
{
    constexpr uintptr_t kMonA = 0x1001;
    CapturePolicy policy;

    // If MonitorCapture hits black-over-lit while Elsewhere is set on gen 1, keep pinned on gen 1 across monitor switch.
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(7000, CapturePolicy::DuplicationFailure::Elsewhere, kMonA, 1);
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, 8000), CapturePolicy::BlackAction::RestartCapture)
        << "first black strike on Elsewhere MonitorCapture restarts capture";
    EXPECT_EQ(policy.OnBlackOverLitScreen(1, 9000), CapturePolicy::BlackAction::FallbackToWallpaper)
        << "second black strike on Elsewhere MonitorCapture falls back to wallpaper";
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, 100000)) << "Elsewhere MonitorCapture still suppresses Duplication probes";
}

TEST(CapturePolicyTest, UnlockRetriesDuplicationOnUnchangedMonitor)
{
    CapturePolicy policy;
    policy.BeginSession(42, 1);
    policy.OnDuplicationUnavailable(1000, CapturePolicy::DuplicationFailure::Transient, 42, 1);
    policy.BeginSession(42, 1);
    EXPECT_EQ(policy.ChooseInitialSource(false, 2000), CapturePolicy::InitialSource::MonitorCapture);
    policy.BeginSession(42, 2);
    EXPECT_EQ(policy.ChooseInitialSource(false, 2000), CapturePolicy::InitialSource::Duplication);
    EXPECT_EQ(policy.ChooseInitialSource(true, 2000), CapturePolicy::InitialSource::Wallpaper);
}

TEST(CapturePolicyTest, TransientBackoffProgression)
{
    constexpr uintptr_t kMonA = 0x1001;
    CapturePolicy policy;
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(1000, CapturePolicy::DuplicationFailure::Transient, kMonA, 1);

    uint64_t t = 1000;
    const uint64_t expectedSteps[] = {30000, 60000, 120000, 240000, 300000, 300000};
    for (uint64_t step : expectedSteps) {
        EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, t + step - 1)) << "does not probe before exponential backoff expires";
        EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, t + step)) << "probes once exponential backoff expires";
        t += step;
    }

    policy.OnDuplicationRecovered();
    policy.OnDuplicationUnavailable(t + 1000, CapturePolicy::DuplicationFailure::Transient, kMonA, 1);
    EXPECT_FALSE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, t + 1000 + 29999)) << "recovery reset backoff to 30 s (before boundary)";
    EXPECT_TRUE(policy.ShouldProbeDuplication(true, false, false, kMonA, 1, t + 1000 + 30000)) << "recovery reset backoff to 30 s (at boundary)";
}

TEST(CapturePolicyTest, ResetBlackTimer)
{
    CapturePolicy policy;
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 1000)) << "arms black timer before hide";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 2400)) << "stays below 1500 ms before hide";

    policy.ResetBlackTimer();
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 2600)) << "ResetBlackTimer clears prior armed timer across hide/show";
    EXPECT_FALSE(policy.PollBlackBackdrop(true, 0.f, 4100)) << "requires full 1500 ms after re-arm on show";
    EXPECT_TRUE(policy.PollBlackBackdrop(true, 0.f, 4101)) << "triggers 1501 ms after re-arm on show";
}

TEST(CapturePolicyTest, MonitorCaptureFailureAndRenderRetryBackoff)
{
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(0), 1000ULL);
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(1), 1000ULL);
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(2), 2000ULL);
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(3), 5000ULL);
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(4), 10000ULL);
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(5), 30000ULL);
    EXPECT_EQ(CapturePolicy::RenderRetryDelayMs(9), 30000ULL);

    constexpr uintptr_t kMonA = 0x1001;
    CapturePolicy policy;
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(1000, CapturePolicy::DuplicationFailure::Transient, kMonA, 1);
    policy.OnMonitorCaptureFailed(2000, kMonA, 1);
    EXPECT_EQ(policy.ChooseInitialSource(false, 2000 + 14999), CapturePolicy::InitialSource::Wallpaper)
        << "MonitorCapture failure backs off to Wallpaper for 15 s first";
    EXPECT_EQ(policy.ChooseInitialSource(false, 2000 + 15000), CapturePolicy::InitialSource::MonitorCapture)
        << "exits wallpaper fallback after initial backoff window while Duplication backoff still active";
    EXPECT_EQ(policy.ChooseInitialSource(false, 1000 + 30000), CapturePolicy::InitialSource::Duplication)
        << "after transient Duplication retry backoff elapses, blackout exit retries Duplication";

    policy.OnMonitorCaptureFailed(20000, kMonA, 1);
    EXPECT_EQ(policy.ChooseInitialSource(false, 20000 + 29999), CapturePolicy::InitialSource::Wallpaper)
        << "consecutive MonitorCapture failures double backoff to 30 s";

    policy.BeginSession(kMonA, 2);
    EXPECT_EQ(policy.ChooseInitialSource(false, 20001), CapturePolicy::InitialSource::Duplication)
        << "display generation change resets MonitorCapture backoff and tries Duplication again";
}

TEST(CapturePolicyTest, DefersBlackoutExitWhileScreenHidden)
{
    constexpr uintptr_t kMonA = 0x1001;
    CapturePolicy policy;
    policy.BeginSession(kMonA, 1);
    policy.OnDuplicationUnavailable(1000, CapturePolicy::DuplicationFailure::Transient, kMonA, 1);
    policy.OnMonitorCaptureFailed(2000, kMonA, 1);

    EXPECT_FALSE(policy.ShouldExitBlackoutWallpaper(false, true, 16999)) << "does not exit before blackout expiry while hidden";
    EXPECT_FALSE(policy.ShouldExitBlackoutWallpaper(true, true, 16999)) << "does not exit before blackout expiry while visible";
    EXPECT_FALSE(policy.ShouldExitBlackoutWallpaper(false, true, 17000)) << "defers blackout exit when needScreen is false";
    EXPECT_TRUE(policy.ShouldExitBlackoutWallpaper(true, true, 17000)) << "exits blackout once screen demand returns";
    EXPECT_FALSE(policy.ShouldExitBlackoutWallpaper(true, false, 17000)) << "no blackout exit when not in blackout wallpaper";
}

TEST(CapturePolicyTest, DesktopBackdropRenderWaitPolicy)
{
    EXPECT_TRUE(atrium::ShouldWaitDesktopFrameHandle(false, false));
    EXPECT_TRUE(atrium::ShouldWaitDesktopFrameHandle(false, true));
    EXPECT_FALSE(atrium::ShouldWaitDesktopFrameHandle(true, false)) << "drops frame handle only when screen paused and no active desktop panels";
    EXPECT_TRUE(atrium::ShouldWaitDesktopFrameHandle(true, true)) << "keeps frame handle when active desktop panels exist";

    EXPECT_EQ(atrium::ComputeIdleWaitTimeoutMs(false, false), 1000u);
    EXPECT_EQ(atrium::ComputeIdleWaitTimeoutMs(false, true), 1000u);
    EXPECT_EQ(atrium::ComputeIdleWaitTimeoutMs(true, false), INFINITE) << "sleeps INFINITE only when no desktop backdrop work is pending";
    EXPECT_NE(atrium::ComputeIdleWaitTimeoutMs(true, true), INFINITE) << "never sleeps INFINITE while desktop backdrop is pending";
}

TEST(CapturePolicyTest, ResolveMonitorColorInfoSdrAcmAndHdr)
{
    const atrium::MonitorColorInfo sdr = atrium::ResolveMonitorColorInfo(false, false, 0);
    EXPECT_FALSE(sdr.advancedColor);
    EXPECT_FALSE(sdr.hdr);
    EXPECT_FLOAT_EQ(sdr.sdrWhiteScale, 1.0f);

    // Windows 11 ACM (wideColorEnforced=1): capture FP16, keep SDR white scale at 1.0 (not HDR).
    const atrium::MonitorColorInfo acm = atrium::ResolveMonitorColorInfo(true, true, 3000);
    EXPECT_TRUE(acm.advancedColor);
    EXPECT_FALSE(acm.hdr);
    EXPECT_FLOAT_EQ(acm.sdrWhiteScale, 1.0f);

    // HDR at default (0 -> 1.0 fallback), 80 nits (1000), 240 nits (3000), 480 nits (6000).
    const atrium::MonitorColorInfo hdrDefault = atrium::ResolveMonitorColorInfo(true, false, 0);
    EXPECT_TRUE(hdrDefault.advancedColor);
    EXPECT_TRUE(hdrDefault.hdr);
    EXPECT_FLOAT_EQ(hdrDefault.sdrWhiteScale, 1.0f);

    const atrium::MonitorColorInfo hdr80 = atrium::ResolveMonitorColorInfo(true, false, 1000);
    EXPECT_TRUE(hdr80.hdr);
    EXPECT_FLOAT_EQ(hdr80.sdrWhiteScale, 1.0f);

    const atrium::MonitorColorInfo hdr240 = atrium::ResolveMonitorColorInfo(true, false, 3000);
    EXPECT_TRUE(hdr240.hdr);
    EXPECT_FLOAT_EQ(hdr240.sdrWhiteScale, 3.0f);

    const atrium::MonitorColorInfo hdr480 = atrium::ResolveMonitorColorInfo(true, false, 6000);
    EXPECT_TRUE(hdr480.hdr);
    EXPECT_FLOAT_EQ(hdr480.sdrWhiteScale, 6.0f);

    // Clamping lower and upper bounds against malformed DisplayConfig values.
    EXPECT_FLOAT_EQ(atrium::ResolveMonitorColorInfo(true, false, 100).sdrWhiteScale, 0.5f);
    EXPECT_FLOAT_EQ(atrium::ResolveMonitorColorInfo(true, false, 30000).sdrWhiteScale, 16.0f);
}

} // namespace
