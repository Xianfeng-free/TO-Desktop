#include "render/glass_renderer.h"

#include <gtest/gtest.h>

namespace {

TEST(GlassPresentRetryTest, BusyOnFirstFrameThenSucceeds)
{
    const atrium::PresentStateTransition busy = atrium::ResolvePresentTransition(DXGI_ERROR_WAS_STILL_DRAWING, false, true, true);
    EXPECT_TRUE(busy.ready) << "busy first-frame Present must keep ready_ = true so next tick can retry";
    EXPECT_FALSE(busy.hasPresented) << "busy first-frame Present must not mark hasPresented_ = true";
    EXPECT_TRUE(busy.lastPresentBusy) << "busy first-frame Present must report lastPresentBusy = true";
    EXPECT_FALSE(busy.commitPresentedBackdrop) << "busy first-frame Present must not commit presented_ backdrop";

    const atrium::PresentStateTransition ok = atrium::ResolvePresentTransition(S_OK, busy.hasPresented, true, true);
    EXPECT_FALSE(ok.ready) << "successful retry must consume ready_ = false";
    EXPECT_TRUE(ok.hasPresented) << "successful retry must mark hasPresented_ = true";
    EXPECT_FALSE(ok.lastPresentBusy) << "successful retry must clear lastPresentBusy";
    EXPECT_TRUE(ok.commitPresentedBackdrop) << "successful retry must commit presented_ backdrop";
}

TEST(GlassPresentRetryTest, BusyPreservesPreviousPresentedBackdrop)
{
    const atrium::PresentStateTransition busy = atrium::ResolvePresentTransition(DXGI_ERROR_WAS_STILL_DRAWING, true, true, true);
    EXPECT_TRUE(busy.ready) << "busy Present on later frame must keep ready_ = true";
    EXPECT_TRUE(busy.hasPresented) << "busy Present must preserve prior hasPresented_ = true";
    EXPECT_TRUE(busy.lastPresentBusy) << "busy Present must report lastPresentBusy = true";
    EXPECT_FALSE(busy.commitPresentedBackdrop) << "busy Present must not overwrite presented_ backdrop with unqueued frame";

    const atrium::PresentStateTransition ok = atrium::ResolvePresentTransition(S_OK, busy.hasPresented, true, true);
    EXPECT_FALSE(ok.ready) << "subsequent S_OK must consume ready_";
    EXPECT_TRUE(ok.hasPresented) << "subsequent S_OK must preserve hasPresented_";
    EXPECT_FALSE(ok.lastPresentBusy) << "subsequent S_OK must clear lastPresentBusy";
    EXPECT_TRUE(ok.commitPresentedBackdrop) << "subsequent S_OK must commit the new presented_ backdrop";
}

TEST(GlassPresentRetryTest, NonBusyErrorAndOverlayOnly)
{
    const atrium::PresentStateTransition lost = atrium::ResolvePresentTransition(DXGI_ERROR_DEVICE_REMOVED, true, true, true);
    EXPECT_FALSE(lost.ready) << "device error must clear ready";
    EXPECT_TRUE(lost.hasPresented) << "device error must leave prior hasPresented_ untouched";
    EXPECT_FALSE(lost.lastPresentBusy) << "device error must clear busy";
    EXPECT_FALSE(lost.commitPresentedBackdrop) << "device error must leave presented_ untouched";

    const atrium::PresentStateTransition overlayOnly = atrium::ResolvePresentTransition(S_OK, true, true, false);
    EXPECT_FALSE(overlayOnly.ready) << "overlay-only S_OK must consume ready";
    EXPECT_TRUE(overlayOnly.hasPresented) << "overlay-only S_OK must preserve hasPresented_";
    EXPECT_FALSE(overlayOnly.lastPresentBusy) << "overlay-only S_OK must clear lastPresentBusy";
    EXPECT_FALSE(overlayOnly.commitPresentedBackdrop) << "overlay-only S_OK must not re-copy presented_";
}

TEST(GlassPresentRetryTest, PresentReadyStallWatchdog)
{
    double stalledSince = 0;
    EXPECT_FALSE(atrium::IsPresentReadyStalled(true, 100.0, stalledSince)) << "ready == true does not trip watchdog";
    EXPECT_EQ(stalledSince, 0.0) << "ready == true keeps stalledSinceMs reset";
    EXPECT_FALSE(atrium::IsPresentReadyStalled(false, 200.0, stalledSince)) << "first !ready does not trip watchdog";
    EXPECT_EQ(stalledSince, 200.0) << "first !ready records stall start";
    EXPECT_FALSE(atrium::IsPresentReadyStalled(false, 1199.0, stalledSince)) << "!ready before 1000 ms does not trip watchdog";
    EXPECT_TRUE(atrium::IsPresentReadyStalled(false, 1200.0, stalledSince)) << "!ready at >= 1000 ms trips stall watchdog";
    EXPECT_FALSE(atrium::IsPresentReadyStalled(true, 1300.0, stalledSince)) << "subsequent ready == true does not trip watchdog";
    EXPECT_EQ(stalledSince, 0.0) << "subsequent ready == true resets stalledSinceMs";
}

TEST(GlassPresentRetryTest, RepeatedBusyPresentTripsWatchdog)
{
    double stalledSince = 0;
    const atrium::PresentStateTransition b1 = atrium::ResolvePresentTransition(DXGI_ERROR_WAS_STILL_DRAWING, true, true, true);
    EXPECT_TRUE(b1.lastPresentBusy) << "busy transition reports lastPresentBusy";
    EXPECT_TRUE(b1.ready) << "busy transition keeps ready";
    EXPECT_FALSE(b1.commitPresentedBackdrop) << "busy transition does not commit presented_ backdrop";
    EXPECT_FALSE(atrium::IsPresentReadyStalled(false, 500.0, stalledSince)) << "first busy Present starts watchdog cleanly";

    const atrium::PresentStateTransition b2 = atrium::ResolvePresentTransition(DXGI_ERROR_WAS_STILL_DRAWING, b1.hasPresented, true, true);
    EXPECT_TRUE(b2.lastPresentBusy) << "second busy transition reports lastPresentBusy";
    EXPECT_TRUE(atrium::IsPresentReadyStalled(false, 1505.0, stalledSince)) << "repeated busy Present past 1000 ms trips rebuild watchdog";

    const atrium::PresentStateTransition ok = atrium::ResolvePresentTransition(S_OK, b2.hasPresented, true, true);
    EXPECT_FALSE(ok.lastPresentBusy) << "S_OK recovery clears busy flag";
    EXPECT_TRUE(ok.commitPresentedBackdrop) << "S_OK recovery commits presented_ backdrop";
    EXPECT_FALSE(atrium::IsPresentReadyStalled(true, 1520.0, stalledSince)) << "S_OK recovery does not trip stall watchdog";
    EXPECT_EQ(stalledSince, 0.0) << "S_OK recovery resets stall watchdog";
}

} // namespace
