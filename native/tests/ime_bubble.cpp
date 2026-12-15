#include "ui/ime_bubble_model.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <iterator>

using namespace atrium;

// The bubble's melt rides in the paint's own parts budget: one shape carries at
// most six parts (ime_bubble.cpp publishes the skin, and every group of drops,
// as such a shape), so the model must never ask for more.
static_assert(ImeBubbleModel::kMaxMeltParts == 6, "the bubble's melt fits the paint's parts");

namespace {

void CheckFrameBounds(const ImeBubbleModel::Frame& f, bool checkLobes)
{
    const float rad = ImeBubbleModel::kRadius * f.scale;
    EXPECT_TRUE(std::isfinite(f.cx) && std::isfinite(f.cy) && std::isfinite(f.scale) && std::isfinite(f.opacity)) << "frame values are finite";
    EXPECT_TRUE(f.cy - rad >= 0 && f.cy + rad <= ImeBubbleModel::kH) << "the skin stays in the window";
    ASSERT_GE(f.lobeCount, 0) << "lobeCount is non-negative";
    ASSERT_LE(f.lobeCount, static_cast<int>(std::size(f.lobes))) << "a frame carries no more than it can draw";
    if (checkLobes) {
        for (int i = 0; i < f.lobeCount; ++i) {
            const auto& lobe = f.lobes[i];
            EXPECT_TRUE(std::isfinite(lobe.x) && std::isfinite(lobe.y) && std::isfinite(lobe.r) && lobe.r > 0) << "every newcomer drawn is a real bubble";
            EXPECT_TRUE(lobe.u >= 0 && lobe.u < 1) << "each has its own place in its absorb";
            EXPECT_GE(lobe.y - lobe.r, 0.f) << "no newcomer ever leaves the window through the top";
            if (lobe.y + lobe.r <= ImeBubbleModel::kH) {
                EXPECT_TRUE(lobe.x - lobe.r >= 0 && lobe.x + lobe.r <= ImeBubbleModel::kW && lobe.y - lobe.r >= 0) << "a newcomer inside stays inside";
            }
        }
    }
    ASSERT_GE(f.beadCount, 0) << "beadCount is non-negative";
    ASSERT_LE(f.beadCount, static_cast<int>(std::size(f.beads))) << "beadCount stays within the beads array";
    for (int i = 0; i < f.beadCount; ++i) {
        const auto& bead = f.beads[i];
        EXPECT_TRUE(std::isfinite(bead.x) && std::isfinite(bead.y) && std::isfinite(bead.r) && bead.r >= 0) << "every bead is valid";
        EXPECT_TRUE(bead.x - bead.r >= 0 && bead.x + bead.r <= ImeBubbleModel::kW && bead.y - bead.r >= 0 && bead.y + bead.r <= ImeBubbleModel::kH)
            << "the burst stays inside the window";
    }
}

ImeBubbleModel MakeMerged(double start, int count, double firstFuse, double step)
{
    ImeBubbleModel bubble;
    bubble.Begin(start);
    for (int i = 0; i < count; ++i)
        bubble.Fuse(firstFuse + i * step);
    return bubble;
}

TEST(ImeBubbleTest, LifecycleSwellsInWithOvershoot)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    const auto emerging = bubble.Step(1030);
    EXPECT_TRUE(emerging.active && emerging.animating) << "the announce is running";
    EXPECT_TRUE(emerging.opacity > 0 && emerging.opacity < 1) << "the bubble fades in";
    EXPECT_TRUE(emerging.cy > ImeBubbleModel::kCyRest && emerging.scale < 1) << "it starts below its rest, small";
    EXPECT_GT(bubble.Step(1000 + 300).scale, 1.f) << "the emerge passes its end by a little before settling";
}

TEST(ImeBubbleTest, LifecycleFloatDriftsUp)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    const auto rested = bubble.Step(1000 + ImeBubbleModel::kEmergeMs + 1);
    EXPECT_LT(std::abs(rested.cy - ImeBubbleModel::kCyRest), 0.5f) << "the emerge ends at the resting place";
    EXPECT_TRUE(rested.opacity == 1 && std::abs(rested.scale - 1) < 0.02f) << "a settled bubble is whole";
    const auto floated = bubble.Step(1000 + ImeBubbleModel::kPopAt - 1);
    EXPECT_TRUE(floated.cy < ImeBubbleModel::kCyRest - 5 && floated.beadCount == 0) << "the float rises without bursting early";
}

TEST(ImeBubbleTest, LifecyclePopTearsSkinIntoFoamAndMist)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    const auto burst = bubble.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + 10);
    ASSERT_GE(burst.beadCount, 0) << "burst beadCount is non-negative";
    ASSERT_LE(burst.beadCount, static_cast<int>(std::size(burst.beads))) << "burst beadCount stays within the beads array";
    EXPECT_TRUE(burst.beadCount >= ImeBubbleModel::kMinBeads && burst.beadCount <= ImeBubbleModel::kMaxBeads) << "every pop has its own number of drops";
    EXPECT_TRUE(burst.foamCount >= 5 && burst.foamCount < burst.beadCount) << "drops lead, mist follows";
    EXPECT_TRUE(burst.beadOpacity > 0.9f && burst.opacity < 1 && burst.opacity > 0 && burst.scale > 1.15f) << "skin leaves as foam starts";
    for (int i = 0; i < burst.beadCount; ++i)
        EXPECT_GT(burst.beads[i].r, 0.f) << "every drop of the foam is a real one";
    const auto flying = bubble.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + 40);
    ASSERT_GE(flying.beadCount, 0) << "flying beadCount is non-negative";
    ASSERT_LE(flying.beadCount, static_cast<int>(std::size(flying.beads))) << "flying beadCount stays within the beads array";
    const float by = ImeBubbleModel::kCyRest - ImeBubbleModel::kFloatRise;
    int above = 0;
    for (int i = 0; i < flying.beadCount; ++i)
        above += flying.beads[i].y < by - 1;
    EXPECT_GE(above, 3) << "the foam scatters upwards, like a bubble breaking";
}

TEST(ImeBubbleTest, LifecycleEveryPopHasOwnPattern)
{
    ImeBubbleModel first, second;
    first.Begin(1000);
    second.Begin(3100);
    const auto a = first.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + 60);
    const auto b = second.Step(3100 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + 60);
    ASSERT_GE(a.beadCount, 0) << "first pop beadCount is non-negative";
    ASSERT_LE(a.beadCount, static_cast<int>(std::size(a.beads))) << "first pop beadCount stays within the beads array";
    ASSERT_GE(b.beadCount, 0) << "second pop beadCount is non-negative";
    ASSERT_LE(b.beadCount, static_cast<int>(std::size(b.beads))) << "second pop beadCount stays within the beads array";
    bool same = a.beadCount == b.beadCount && a.foamCount == b.foamCount;
    for (int i = 0; same && i < a.beadCount; ++i)
        same = std::abs(a.beads[i].x - b.beads[i].x) < 0.5f && std::abs(a.beads[i].y - b.beads[i].y) < 0.5f;
    EXPECT_FALSE(same) << "two pops cannot share one frozen pattern";
}

TEST(ImeBubbleTest, LifecycleWholeLifeStaysInWindow)
{
    for (int seed = 0; seed < 3; ++seed) {
        const double begin = 1000 + seed * 7919;
        ImeBubbleModel bubble;
        bubble.Begin(begin);
        for (int ms = 8; begin + ms < bubble.EndMs(); ms += 8) {
            const auto f = bubble.Step(begin + ms);
            EXPECT_TRUE(f.active && f.animating && f.opacity >= 0 && f.opacity <= 1 && f.scale >= 0.4f && f.scale <= 1.7f)
                << "the bubble stays visible and bounded";
            CheckFrameBounds(f, false);
        }
    }
}

TEST(ImeBubbleTest, LifecycleEndsBoundedAndRestartClean)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_FALSE(bubble.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + ImeBubbleModel::kBurstMs + 1).active)
        << "the bubble is done after its total";
    EXPECT_FALSE(bubble.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + ImeBubbleModel::kBurstMs + 500).animating) << "it never animates again";
    bubble.Begin(3000);
    const auto fresh = bubble.Step(3050);
    EXPECT_TRUE(fresh.active && fresh.opacity < 1 && fresh.cy > ImeBubbleModel::kCyRest) << "a restarted bubble emerges like the first";
    bubble.Cancel();
    EXPECT_FALSE(bubble.Step(3100).active) << "cancel removes it at once";
}

TEST(ImeBubbleTest, LifecycleBrokenClockIgnored)
{
    const double nan = std::nan("");
    const double inf = INFINITY;
    ImeBubbleModel bubble;
    bubble.Begin(nan);
    EXPECT_TRUE(!bubble.Active() && !bubble.Step(1000).active) << "a broken start never begins";
    bubble.Begin(inf);
    EXPECT_FALSE(bubble.Active()) << "and neither does an infinite one";
    bubble.Begin(0);
    EXPECT_TRUE(!bubble.Active() && !bubble.Mergeable(1) && !bubble.Fuse(1)) << "time nought is no clock either";
    bubble.Begin(1000);
    EXPECT_TRUE(!bubble.Fuse(nan) && !bubble.Fuse(inf) && bubble.Fusions() == 1) << "a broken merge time changes nothing";
    EXPECT_TRUE(!bubble.Step(nan).active && !bubble.Step(inf).active) << "a broken frame time draws nothing";
    EXPECT_TRUE(bubble.Step(1100).active) << "while the real clock still runs it";
}

TEST(ImeBubbleTest, DeterminismLateFrameMatchesPunctual)
{
    ImeBubbleModel slow, jumped;
    slow.Begin(1000);
    jumped.Begin(1000);
    constexpr int kAt = 1000 + 617;
    for (int t = 1008; t < kAt; t += 8)
        slow.Step(static_cast<double>(t));
    const auto a = slow.Step(static_cast<double>(kAt));
    const auto b = jumped.Step(static_cast<double>(kAt));
    ASSERT_EQ(a.beadCount, b.beadCount) << "the frame is a pure function of time (beadCount)";
    ASSERT_GE(a.beadCount, 0) << "beadCount is non-negative";
    ASSERT_LE(a.beadCount, static_cast<int>(std::size(a.beads))) << "beadCount stays within the beads array";
    EXPECT_TRUE(std::abs(a.cy - b.cy) < 0.01f && std::abs(a.scale - b.scale) < 0.01f && std::abs(a.opacity - b.opacity) < 0.01f)
        << "the frame is a pure function of time";
    for (int i = 0; i < a.beadCount; ++i) {
        EXPECT_TRUE(std::abs(a.beads[i].x - b.beads[i].x) < 0.01f && std::abs(a.beads[i].y - b.beads[i].y) < 0.01f)
            << "the drawn burst pattern is the same for late and punctual frames";
    }
}

TEST(ImeBubbleTest, DeterminismLateFrameMatchesPunctualMidMerge)
{
    ImeBubbleModel slow, jumped;
    slow.Begin(1000);
    jumped.Begin(1000);
    slow.Fuse(1200);
    jumped.Fuse(1200);
    slow.Fuse(1300);
    jumped.Fuse(1300);
    constexpr int kAt = 1700;
    for (int t = 1008; t < kAt; t += 8)
        slow.Step(static_cast<double>(t));
    const auto a = slow.Step(static_cast<double>(kAt));
    const auto b = jumped.Step(static_cast<double>(kAt));
    ASSERT_TRUE(a.lobeCount == 2 && b.lobeCount == 2) << "both rising newcomers are in the frame";
    for (int i = 0; i < a.lobeCount; ++i) {
        EXPECT_TRUE(std::abs(a.lobes[i].x - b.lobes[i].x) < 0.01f && std::abs(a.lobes[i].y - b.lobes[i].y) < 0.01f &&
                    std::abs(a.lobes[i].r - b.lobes[i].r) < 0.01f && std::abs(a.lobes[i].u - b.lobes[i].u) < 0.0001f)
            << "each rising newcomer is the same";
    }
    ASSERT_EQ(a.beadCount, b.beadCount) << "drop count matches";
    ASSERT_GE(a.beadCount, 0) << "beadCount is non-negative";
    ASSERT_LE(a.beadCount, static_cast<int>(std::size(a.beads))) << "beadCount stays within the beads array";
    EXPECT_TRUE(std::abs(a.grow - b.grow) < 0.01f && std::abs(a.wob - b.wob) < 0.01f && std::abs(a.scale - b.scale) < 0.01f)
        << "size, wobble and drops are the same";
    for (int i = 0; i < a.beadCount; ++i) {
        EXPECT_TRUE(std::abs(a.beads[i].x - b.beads[i].x) < 0.01f && std::abs(a.beads[i].y - b.beads[i].y) < 0.01f) << "any drawn drops are the same";
    }
}

TEST(ImeBubbleTest, MergesGrowLogarithmicallyAndStopAtTen)
{
    const ImeBubbleModel defaults{};
    EXPECT_TRUE(std::abs(defaults.ScaleAt(1) - 1.f) < 1e-6f && std::abs(defaults.RadiusAt(1) - ImeBubbleModel::kRadius) < 1e-6f)
        << "one bubble is the nominal size";
    float last = defaults.ScaleAt(1);
    for (int x = 2; x <= ImeBubbleModel::kMaxFusions; ++x) {
        const float s = defaults.ScaleAt(x);
        EXPECT_GT(s, last) << "every merge is larger than the last";
        last = s;
    }
    EXPECT_TRUE(std::abs(defaults.RadiusAt(ImeBubbleModel::kMaxFusions) - 51) < 1e-4f &&
                std::abs(defaults.ScaleAt(ImeBubbleModel::kMaxFusions) - 51.f / ImeBubbleModel::kRadius) < 1e-5f)
        << "ten merges reach 51/32 of the base";
    EXPECT_TRUE(defaults.ScaleAt(14) == defaults.ScaleAt(ImeBubbleModel::kMaxFusions) && defaults.ScaleAt(0) == defaults.ScaleAt(1))
        << "the count clamps at [1, 10]";
    EXPECT_GT(defaults.ScaleAt(2) - defaults.ScaleAt(1), defaults.ScaleAt(ImeBubbleModel::kMaxFusions) - defaults.ScaleAt(ImeBubbleModel::kMaxFusions - 1))
        << "the growth tapers, as a logarithmic size must";
}

TEST(ImeBubbleTest, ConstantsKeepOriginalSizesAndLetterScale)
{
    static_assert(ImeBubbleModel::kStartRadius == 32.f && ImeBubbleModel::kEndRadius == 51.f, "the original sizes");
    static_assert(ImeBubbleModel::kStartRadius == ImeBubbleModel::kRadius, "the first bubble is the nominal one");
    static_assert(ImeBubbleModel::kEndRadius > ImeBubbleModel::kStartRadius, "a bubble grows or stays, never shrinks");
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_LT(std::abs(bubble.Step(1000 + ImeBubbleModel::kEmergeMs + 1).scale - 1.f), 0.02f) << "an unmerged frame rides the start size";
    for (int i = 0; i < ImeBubbleModel::kMaxFusions; ++i)
        EXPECT_TRUE(bubble.Fuse(1150 + i * 120.0)) << "every switch merges";
    EXPECT_LT(std::abs(bubble.Step(bubble.PopAt() - 1).grow - ImeBubbleModel::kEndRadius / ImeBubbleModel::kRadius), 0.02f) << "ten merges ride the end size";
}

TEST(ImeBubbleTest, FeelAndLifeSurviveRestart)
{
    EXPECT_LT(std::abs(ImeBubbleModel::SoftBounce(196, ImeBubbleModel::kRebound) - 1.308f), 0.01f) << "the bounce matches the old one";
    EXPECT_TRUE(ImeBubbleModel::SoftBounce(900, ImeBubbleModel::kRebound) < 1.01f && ImeBubbleModel::SoftBounce(196, 0.05f) < 1.10f)
        << "the bounce settles and scales with rebound";
    static_assert(ImeBubbleModel::kCompression == 0.10f && ImeBubbleModel::kRebound == 0.31f && ImeBubbleModel::kWobbleAmp == 0.875f &&
                      ImeBubbleModel::kWobbleHz == 4.3f && ImeBubbleModel::kLifeMs == 1060.f,
                  "the defaults are the original feel and life");
    ImeBubbleModel plain;
    plain.Begin(1000);
    EXPECT_LT(std::abs(plain.EndMs() - (1000 + 1060 + 46 + 440)), 0.5) << "the life is the old one";
    plain.Begin(2500);
    EXPECT_LT(std::abs(plain.EndMs() - (2500 + 1060 + 46 + 440)), 0.5) << "Begin keeps the life";
    plain.Cancel();
    plain.Begin(4000);
    EXPECT_LT(std::abs(plain.EndMs() - (4000 + 1060 + 46 + 440)), 0.5) << "Cancel keeps the life";

    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    const double hit = 1200 + bubble.TouchMs();
    const auto at = bubble.Step(hit);
    EXPECT_LT(std::abs(at.scale / at.grow - (1 - ImeBubbleModel::kCompression)), 0.02f) << "the compression is the constant's";
    EXPECT_LE(std::abs(bubble.Step(hit + 60).wob), 1.15f * ImeBubbleModel::kWobbleAmp) << "and the wobble stays inside its own bound";
}

TEST(ImeBubbleTest, BirthDipsAndNewcomerThreeActs)
{
    static_assert(ImeBubbleModel::kFirstBirthDip == 18 && ImeBubbleModel::kLobeBirthDip == 10 && ImeBubbleModel::kLobeRiseMs == 380 &&
                      ImeBubbleModel::kLobeAttachMs == 243 && ImeBubbleModel::kLobeSwallowMs == 137,
                  "the constants are the old birth points and acts");
    const ImeBubbleModel defaults{};
    EXPECT_TRUE(std::abs(defaults.RiseEndMs() - 380) < 1e-9 && std::abs(defaults.AbsorbMs() - 760) < 1e-9 && std::abs(defaults.AttachEndMs() - 623) < 1e-9 &&
                std::abs(defaults.TouchMs() - 623) < 1e-9 && std::abs(defaults.TouchFrac() - 623.0 / 760.0) < 1e-9)
        << "the derived timeline is the old one";
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_LT(std::abs(bubble.Step(1000).cy - (ImeBubbleModel::kCyRest + 18)), 1e-4f) << "the first bubble is born below its resting centre";
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    const auto born = bubble.Step(1200);
    ASSERT_GE(born.lobeCount, 1);
    EXPECT_LT(std::abs(born.lobes[0].y - (ImeBubbleModel::kH + 10)), 1e-4f) << "the newcomer is born below the window's bottom edge";
    EXPECT_LT(std::abs(born.lobes[0].r - 0.30f * ImeBubbleModel::kStartRadius), 0.01f) << "it is born at the start of its own radius rhythm";
    const float rTouch = 0.55f * ImeBubbleModel::kStartRadius;
    EXPECT_TRUE(std::abs(bubble.Step(1200 + 379.5).lobes[0].r - 0.8f * rTouch) < 0.5f && bubble.Step(1200 + 622.5).lobes[0].r > 0.95f * rTouch)
        << "rise and approach hit the rim radius";
    EXPECT_TRUE(std::abs(bubble.Step(1200 + 622).grow - 1.f) < 1e-4f && bubble.Step(1200 + 624).grow > 1.f) << "size steps at the touch";
    EXPECT_TRUE(bubble.Step(1200 + 645).lobes[0].r < 0.65f * rTouch && bubble.Step(1200 + 684).lobes[0].r < 0.25f * rTouch &&
                bubble.Step(1200 + 761).lobeCount == 0)
        << "the swallow draws it in cleanly";
    bubble.Begin(2500);
    EXPECT_LT(std::abs(bubble.Step(2500).cy - (ImeBubbleModel::kCyRest + 18)), 1e-4f) << "Begin keeps the birth dip";
    bubble.Cancel();
    bubble.Begin(4000);
    EXPECT_TRUE(bubble.Fuse(4200) && std::abs(bubble.Step(4200).lobes[0].y - (ImeBubbleModel::kH + 10)) < 1e-4f)
        << "a newcomer after restart keeps the birth dip";
}

TEST(ImeBubbleTest, AbsorbThreeActsOrderedAndFinite)
{
    static_assert(ImeBubbleModel::kLobeRiseMs > 0 && ImeBubbleModel::kLobeAttachMs > 0 && ImeBubbleModel::kLobeSwallowMs > 0, "no act is zero");
    const ImeBubbleModel model{};
    EXPECT_LT(std::abs(model.AbsorbMs() - static_cast<double>(ImeBubbleModel::kLobeRiseMs + ImeBubbleModel::kLobeAttachMs + ImeBubbleModel::kLobeSwallowMs)),
              1e-9)
        << "the absorb is exactly its three acts";
    EXPECT_TRUE(model.RiseEndMs() < model.TouchMs() && model.TouchMs() < model.AbsorbMs() && std::abs(model.AttachEndMs() - model.TouchMs()) < 1e-9 &&
                model.TouchFrac() > 0 && model.TouchFrac() < 1 && std::abs(model.TouchFrac() - model.TouchMs() / model.AbsorbMs()) < 1e-12)
        << "absorb milestones stay ordered";
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    double prevU = -1;
    for (int dt = 0; static_cast<double>(dt) < bubble.AbsorbMs(); dt += 8) {
        const auto f = bubble.Step(1200.0 + dt);
        ASSERT_TRUE(f.active && f.lobeCount == 1);
        EXPECT_GT(f.lobes[0].u, prevU) << "its place advances";
        prevU = f.lobes[0].u;
        EXPECT_TRUE(std::isfinite(f.lobes[0].x) && std::isfinite(f.lobes[0].y) && std::isfinite(f.lobes[0].r) && std::isfinite(f.cx) && std::isfinite(f.cy) &&
                    std::isfinite(f.scale) && std::isfinite(f.wob))
            << "every frame of it is finite";
    }
    EXPECT_EQ(bubble.Step(1200 + bubble.AbsorbMs()).lobeCount, 0) << "and is gone at the absorb's own end";
}

TEST(ImeBubbleTest, PopIsOneLifeOutAndBurstFollows)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(std::abs(bubble.PopAt() - (1000 + 1060)) < 0.5 && bubble.Mergeable(bubble.PopAt() - 5) && !bubble.Mergeable(bubble.PopAt() + 5))
        << "the default life sets the pop";
    EXPECT_LT(std::abs(bubble.EndMs() - (bubble.PopAt() + 486)), 0.5) << "the swell and burst follow the pop";
    const double before = bubble.EndMs();
    EXPECT_TRUE(bubble.Fuse(bubble.PopAt() - 100) && bubble.EndMs() > before) << "the newcomer is absorbed and the pop is pushed back";
}

TEST(ImeBubbleTest, MergePushesPopPastLifeAndSwallow)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    const double fuseAt = bubble.PopAt() - 100;
    EXPECT_TRUE(bubble.Fuse(fuseAt)) << "a state just before the pop still merges";
    EXPECT_TRUE(std::abs(bubble.PopAt() - (fuseAt + ImeBubbleModel::kLifeMs)) < 0.5 && bubble.PopAt() >= fuseAt + bubble.AbsorbMs())
        << "pop moves past life and absorb";
    const auto lastFrame = bubble.Step(fuseAt + bubble.AbsorbMs() - 1);
    EXPECT_TRUE(lastFrame.lobeCount == 1 && lastFrame.lobes[0].r < 1.f) << "its newcomer is all but swallowed when its absorb ends";
    const auto atPop = bubble.Step(bubble.PopAt() - 0.5);
    EXPECT_TRUE(atPop.active && atPop.lobeCount == 0 && !bubble.Mergeable(bubble.PopAt())) << "swallowed long before burst";
}

TEST(ImeBubbleTest, LiveBubbleMergesSoftSpringyOneStepLarger)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    const double fuseAt = 1000 + ImeBubbleModel::kPopAt - 100;
    const double end1 = bubble.EndMs();
    const auto before = bubble.Step(fuseAt);
    EXPECT_TRUE(bubble.Fusions() == 1 && before.active && bubble.Fuse(fuseAt) && bubble.Fusions() == 2 && bubble.EndMs() > end1)
        << "a live state merges and extends life";
    const auto at = bubble.Step(fuseAt);
    EXPECT_TRUE(std::abs(at.scale - before.scale) < 0.01f && std::abs(at.grow - 1.f) < 1e-4f) << "the size waits for the newcomer to touch";
    const double touch = fuseAt + bubble.TouchMs();
    EXPECT_TRUE(std::abs(bubble.Step(touch - 30).grow - 1.f) < 1e-3f && bubble.Step(touch + 60).grow > 1.f) << "touch presses the skin wider";
    float peak = 0;
    for (int ms = 0; ms <= 900; ms += 10)
        peak = std::max(peak, bubble.Step(touch + ms).grow);
    EXPECT_GT(peak, bubble.ScaleAt(2) + 0.05f) << "a real merge overshoots its new size";
    const auto nearPop = bubble.Step(bubble.PopAt() - 1);
    const auto settled = bubble.Step(touch + 920);
    EXPECT_TRUE(nearPop.active && std::abs(nearPop.grow - bubble.ScaleAt(2)) < 0.02f && std::abs(settled.grow - bubble.ScaleAt(2)) < 0.001f && settled.active)
        << "it settles at the new size";
}

TEST(ImeBubbleTest, LoneMergeKeepsSizeSquashAndWobble)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    const double touch = 1200 + bubble.TouchMs();
    const float step = bubble.ScaleAt(2) - bubble.ScaleAt(1);
    for (int t = 1200; static_cast<double>(t) < bubble.PopAt(); t += 7) {
        const auto td = static_cast<double>(t);
        const float want = td < touch ? bubble.ScaleAt(1) : bubble.ScaleAt(1) + step * ImeBubbleModel::SoftBounce(td - touch, ImeBubbleModel::kRebound);
        EXPECT_LT(std::abs(bubble.Step(td).grow - want), 1e-5f) << "the size is the base plus one step";
    }
    const double absorb = bubble.AbsorbMs();
    const auto touchFrac = static_cast<float>(bubble.TouchFrac());
    const int startT = 1000 + static_cast<int>(ImeBubbleModel::kEmergeMs) + 40;
    for (int t = startT; static_cast<double>(t) < 1200 + absorb; t += 7) {
        const float u = static_cast<float>((static_cast<double>(t) - 1200) / absorb);
        const float d = (u - touchFrac) / static_cast<float>(ImeBubbleModel::kDipSpan);
        const float breath =
            1.f + 0.012f * std::sin(6.2831853f * static_cast<float>((static_cast<double>(t) - 1000 - ImeBubbleModel::kEmergeMs) / ImeBubbleModel::kFloatMs));
        const float want = breath * (1 - ImeBubbleModel::kCompression * std::exp(-d * d));
        const auto f = bubble.Step(static_cast<double>(t));
        EXPECT_LT(std::abs(f.scale / f.grow - want), 1e-4f) << "the hit squashes the skin by the old amount";
    }
    for (int ms = 20; ms <= 420; ms += 20) {
        EXPECT_LT(std::abs(ImeBubbleModel::WobbleAt(ms, 2 * ImeBubbleModel::kWobbleAmp, ImeBubbleModel::kWobbleHz) -
                           2 * ImeBubbleModel::WobbleAt(ms, ImeBubbleModel::kWobbleAmp, ImeBubbleModel::kWobbleHz)),
                  1e-6f)
            << "the wobble's strength is its own";
        EXPECT_LT(
            std::abs(ImeBubbleModel::WobbleAt(ms, ImeBubbleModel::kWobbleAmp, 2 * ImeBubbleModel::kWobbleHz) -
                     ImeBubbleModel::WobbleAt(2.0 * ms, ImeBubbleModel::kWobbleAmp, ImeBubbleModel::kWobbleHz) * static_cast<float>(std::exp(ms / 260.0))),
            1e-4f)
            << "its pace decays by the same spring";
    }
    EXPECT_TRUE(
        std::abs(ImeBubbleModel::WobbleAt(20, ImeBubbleModel::kWobbleAmp, ImeBubbleModel::kWobbleHz)) > 0.3f &&
        std::abs(std::abs(bubble.Step(touch + 50).wob) - std::abs(ImeBubbleModel::WobbleAt(50, ImeBubbleModel::kWobbleAmp, ImeBubbleModel::kWobbleHz))) < 0.2f)
        << "the frame's rock matches WobbleAt";
}

TEST(ImeBubbleTest, MergesChainExtendLifeAndStopAtTen)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    double now = 1200;
    for (int i = 0; i < 30; ++i, now += 100)
        EXPECT_TRUE(bubble.Fuse(now)) << "each state inside the life merges";
    EXPECT_TRUE(bubble.Fusions() > ImeBubbleModel::kMaxFusions && bubble.EndMs() > now &&
                bubble.EndMs() - 1000 >= ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + ImeBubbleModel::kBurstMs - 1)
        << "the last merge still owns the bubble";
    const auto grown = bubble.Step(bubble.PopAt() - 1);
    EXPECT_TRUE(std::abs(grown.grow - bubble.ScaleAt(ImeBubbleModel::kMaxFusions)) < 0.02f && grown.lobeCount == 0 && !bubble.Fuse(bubble.PopAt() + 100))
        << "size stops growing past ten merges";
}

TEST(ImeBubbleTest, BubbleMergedToTenLivesInWindow)
{
    ImeBubbleModel bubble = MakeMerged(1000, 12, 1100, 100.0);
    for (int i = 0; i < 12; ++i) {
        const auto start = bubble.Step(1100 + i * 100.0);
        ASSERT_TRUE(start.active && start.lobeCount > 0) << "each newcomer is a visible bubble";
        const auto& own = start.lobes[start.lobeCount - 1];
        EXPECT_TRUE(own.r > 0.5f && std::abs(own.y - (ImeBubbleModel::kH + ImeBubbleModel::kLobeBirthDip)) < 0.01f &&
                    std::abs(own.r - 0.30f * ImeBubbleModel::kStartRadius) < 0.01f)
            << "newcomer is born below the window at first bubble size";
    }
    for (int t = 1008; static_cast<double>(t) < bubble.EndMs(); t += 8) {
        if (const auto f = bubble.Step(static_cast<double>(t)); f.active)
            CheckFrameBounds(f, true);
    }
}

TEST(ImeBubbleTest, NewcomerKeepsFirstBubbleSize)
{
    ImeBubbleModel bubble = MakeMerged(1000, 4, 1150, 120.0);
    const double launch = 1150 + 4 * 120.0;
    EXPECT_TRUE(bubble.Fuse(launch)) << "one more switch merges";
    const auto atTouch = bubble.Step(launch + bubble.TouchMs());
    ASSERT_TRUE(atTouch.grow > 1.2f && atTouch.lobeCount >= 1) << "grown skin with active newcomer";
    const auto& own = atTouch.lobes[atTouch.lobeCount - 1];
    EXPECT_TRUE(std::abs(own.r - 0.55f * ImeBubbleModel::kStartRadius) < 0.5f && ImeBubbleModel::kRadius * atTouch.grow > ImeBubbleModel::kStartRadius + 5)
        << "touch radius stays the first bubble's rim";
}

TEST(ImeBubbleTest, UnmergedFloatIsStillAndPublishesOnce)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    for (int t = 1000 + static_cast<int>(ImeBubbleModel::kEmergeMs) + 40; static_cast<double>(t) < 1000 + ImeBubbleModel::kPopAt; t += 8) {
        const auto f = bubble.Step(static_cast<double>(t));
        EXPECT_TRUE(f.active && f.opacity == 1 && f.grow == 1 && f.lobeCount == 0 && f.beadCount == 0 && f.wob == 0) << "the frame is still";
    }
    const double fuseAt = 1000 + ImeBubbleModel::kPopAt - 300;
    EXPECT_TRUE(bubble.Fuse(fuseAt) && std::abs(bubble.Step(fuseAt + bubble.TouchMs() + 50).wob) > 0.3f) << "a merge gives wobble back";
}

TEST(ImeBubbleTest, MergeBornBelowRisesWobblesExtendsLife)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    constexpr double kFuseAt = 1200;
    EXPECT_TRUE(bubble.Mergeable(kFuseAt) && bubble.Fuse(kFuseAt) && !bubble.Mergeable(bubble.PopAt())) << "mergeable until pop";
    const double touch = kFuseAt + bubble.TouchMs();
    const auto first = bubble.Step(kFuseAt);
    ASSERT_TRUE(first.lobeCount == 1 && first.lobes[0].r > 2 && first.lobes[0].y - first.lobes[0].r >= ImeBubbleModel::kH - 0.5f)
        << "newcomer starts off the screen";
    float prevY = first.lobes[0].y;
    for (int t = static_cast<int>(kFuseAt) + 8; static_cast<double>(t) < touch; t += 8) {
        const auto f = bubble.Step(static_cast<double>(t));
        ASSERT_GE(f.lobeCount, 1);
        EXPECT_LE(f.lobes[0].y, prevY + 0.001f) << "the newcomer rises monotonically to the skin";
        prevY = f.lobes[0].y;
    }
    const auto later = bubble.Step(kFuseAt + 300);
    EXPECT_TRUE(later.lobes[0].r > 0.5f &&
                std::hypot(later.lobes[0].x - later.cx, later.lobes[0].y - later.cy) < std::hypot(first.lobes[0].x - first.cx, first.lobes[0].y - first.cy))
        << "it slides into the skin";
    EXPECT_TRUE(std::abs(bubble.Step(touch + 50).wob) > 0.3f && bubble.Step(kFuseAt + bubble.AbsorbMs() + 20).lobeCount == 0 &&
                std::abs(bubble.Step(touch + ImeBubbleModel::kWobbleMs + 40).wob) < 0.01f)
        << "touch rocks then settles";
    const double before = bubble.EndMs();
    EXPECT_TRUE(before - kFuseAt >= ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + ImeBubbleModel::kBurstMs - 1 && bubble.Fuse(2000) &&
                bubble.EndMs() > before)
        << "life extends on each merge";
}

TEST(ImeBubbleTest, NewcomerBornOffScreenAndOnlyRises)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    const auto born = bubble.Step(1201);
    ASSERT_TRUE(born.lobeCount == 1 && born.lobes[0].y - born.lobes[0].r >= ImeBubbleModel::kH - 0.5f && born.lobes[0].y + born.lobes[0].r > ImeBubbleModel::kH)
        << "born completely below window";
    float prevY = born.lobes[0].y;
    int frames = 0;
    for (int t = 1208; static_cast<double>(t) < 1200 + bubble.AbsorbMs(); t += 8) {
        const auto f = bubble.Step(static_cast<double>(t));
        if (f.lobeCount == 0)
            break;
        EXPECT_LE(f.lobes[0].y, prevY + 0.05f) << "the newcomer only ever rises";
        prevY = f.lobes[0].y;
        ++frames;
    }
    EXPECT_TRUE(frames > 0 && prevY < ImeBubbleModel::kCyRest + ImeBubbleModel::kRadius) << "climbed to the skin";
}

TEST(ImeBubbleTest, SlowRiseGivesWayToQuickApproach)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    auto avgSpeed = [&](double from, double to) {
        float prev = bubble.Step(1200 + from).lobes[0].y;
        double moved = 0;
        int n = 0;
        for (int ms = 8; from + ms <= to; ms += 8) {
            const float y = bubble.Step(1200 + from + ms).lobes[0].y;
            moved += std::abs(prev - y);
            prev = y;
            ++n;
        }
        return n ? static_cast<float>(moved / (n * 8.0)) : 0.f;
    };
    const float slow = avgSpeed(0, bubble.RiseEndMs());
    const float fast = avgSpeed(bubble.RiseEndMs(), bubble.TouchMs());
    EXPECT_TRUE(slow > 0 && fast >= 2.f * slow) << "fast approach is at least twice slow rise";
}

TEST(ImeBubbleTest, TouchPivotsSizeSquashAndWobble)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    const double touch = 1200 + bubble.TouchMs();
    EXPECT_TRUE(std::abs(bubble.TouchFrac() - 0.82) < 0.001 && std::abs(bubble.Step(touch - 1).grow - 1.f) < 1e-4f && bubble.Step(touch + 40).grow > 1.f &&
                std::abs(bubble.Step(touch - 1).wob) < 1e-6f && std::abs(bubble.Step(touch + 50).wob) > 0.3f)
        << "size and wobble pivot on touch";
    const float atTouch = bubble.Step(touch).scale / bubble.Step(touch).grow;
    const float before = bubble.Step(1200 + 0.3 * bubble.AbsorbMs()).scale / bubble.Step(1200 + 0.3 * bubble.AbsorbMs()).grow;
    const float after = bubble.Step(1200 + 0.95 * bubble.AbsorbMs()).scale / bubble.Step(1200 + 0.95 * bubble.AbsorbMs()).grow;
    EXPECT_TRUE(atTouch < before && atTouch < after) << "the hit compresses the skin deepest at the touch";
}

TEST(ImeBubbleTest, NewcomerWholeJourney)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200)) << "it merges";
    const double absorb = bubble.AbsorbMs();
    const auto away = bubble.Step(1200 + 0.02 * absorb);
    const auto within = bubble.Step(1200 + 0.78 * absorb);
    ASSERT_TRUE(away.lobeCount == 1 && away.lobes[0].y - away.lobes[0].r >= ImeBubbleModel::kH - 0.5f) << "it starts off the screen";
    ASSERT_GE(within.lobeCount, 1);
    EXPECT_TRUE(within.lobes[0].y - within.lobes[0].r >= 0 && within.lobes[0].y + within.lobes[0].r <= ImeBubbleModel::kH) << "wholly inside frame";
    EXPECT_LT(std::hypot(within.lobes[0].x - within.cx, within.lobes[0].y - within.cy), std::hypot(away.lobes[0].x - away.cx, away.lobes[0].y - away.cy))
        << "nearer the skin";
    EXPECT_TRUE(std::abs(bubble.Step(1200 + absorb - 0.5).lobes[0].r) < 1.f && bubble.Step(1200 + absorb + 1).lobeCount == 0) << "swallowed cleanly";
}

TEST(ImeBubbleTest, RapidMergesRiseTogetherAndFuseSideBySide)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    constexpr double kF1 = 1200;
    constexpr double kF2 = 1300;
    EXPECT_TRUE(bubble.Fuse(kF1) && bubble.Fuse(kF2)) << "both rapid states merge";
    const auto first = bubble.Step(kF1);
    const auto both = bubble.Step(kF2);
    EXPECT_TRUE(first.lobeCount == 1 && first.lobes[0].r > 2 && first.lobes[0].y - first.lobes[0].r >= ImeBubbleModel::kH - 0.5f) << "first rises";
    EXPECT_TRUE(both.lobeCount == 2 && both.lobes[1].y - both.lobes[1].r >= ImeBubbleModel::kH - 0.5f && both.lobes[1].y > both.lobes[0].y &&
                std::abs(both.lobes[0].x - both.lobes[1].x) > 0.01f)
        << "both rise side by side";
    const double touch1 = kF1 + bubble.TouchMs();
    const double touch2 = kF2 + bubble.TouchMs();
    EXPECT_TRUE(std::abs(bubble.Step(touch1 - 1).grow - 1.f) < 1e-4f && bubble.Step(touch1 + 40).grow > 1.f &&
                bubble.Step(touch2 - 1).grow > bubble.ScaleAt(2) && bubble.Step(touch2 + 40).grow > bubble.Step(touch2 - 1).grow &&
                std::abs(bubble.Step(kF2).grow - bubble.Step(kF2 - 1).grow) < 1e-6f)
        << "each touch adds its own step";
    ImeBubbleModel solo = MakeMerged(1000, 1, kF1, 0);
    for (int t = static_cast<int>(kF1) + 1; static_cast<double>(t) < bubble.PopAt(); t += 13)
        EXPECT_GE(bubble.Step(static_cast<double>(t)).grow, solo.Step(static_cast<double>(t)).grow - 1e-5f) << "second rise never takes first step back";
    float peak = 0;
    for (int ms = 0; ms <= 340; ms += 5)
        peak = std::max(peak, bubble.Step(touch1 + ms).grow);
    EXPECT_TRUE(peak > bubble.ScaleAt(2) + 0.05f && std::abs(bubble.Step(bubble.PopAt() - 1).grow - bubble.ScaleAt(3)) < 0.01f)
        << "overshoots then settles two steps larger";
}

TEST(ImeBubbleTest, TwoStatesSameMillisecondBothRise)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    EXPECT_TRUE(bubble.Fuse(1200) && bubble.Fuse(1200) && bubble.Fusions() == 3) << "both merge at same time";
    const auto both = bubble.Step(1200);
    ASSERT_EQ(both.lobeCount, 2) << "both newcomers rise";
    for (int i = 0; i < both.lobeCount; ++i) {
        EXPECT_TRUE(both.lobes[i].r > 1 && std::abs(both.lobes[i].u) < 1e-6f &&
                    std::abs(both.lobes[i].y - (ImeBubbleModel::kH + ImeBubbleModel::kLobeBirthDip)) < 0.01f)
            << "both launch below window";
    }
    const double touch = 1200 + bubble.TouchMs();
    EXPECT_TRUE(std::abs(bubble.Step(touch - 1).grow - 1.f) < 1e-4f && bubble.Step(touch + 1).grow > 1.f) << "both touches press at once";
    const auto hit = bubble.Step(touch);
    EXPECT_TRUE(std::abs(hit.scale / hit.grow - (1 - ImeBubbleModel::kCompression)) < 0.02f &&
                std::abs(bubble.Step(bubble.PopAt() - 1).grow - bubble.ScaleAt(3)) < 0.02f)
        << "two hits squash to the limit and settle at 3";
}

TEST(ImeBubbleTest, TenMergesTenNewcomersOneNewestAtATime)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    double now = 1200;
    for (int i = 1; i <= 10; ++i, now += 150) {
        EXPECT_TRUE(bubble.Fuse(now)) << "every switch before the burst merges";
        const auto own = bubble.Step(now + 1);
        ASSERT_TRUE(own.lobeCount >= 1 && own.lobeCount <= ImeBubbleModel::kMaxFrameLobes) << "frame carries newcomers";
        const auto& newest = own.lobes[own.lobeCount - 1];
        EXPECT_TRUE(newest.r > 1 && std::abs(newest.y - (ImeBubbleModel::kH + ImeBubbleModel::kLobeBirthDip)) < 0.01f) << "newest born below window at once";
    }
    const auto nearPop = bubble.Step(bubble.PopAt() - 1);
    EXPECT_TRUE(bubble.Fusions() == 11 && bubble.Step(now - 150 + 1).lobeCount == 6 &&
                std::abs(nearPop.grow - bubble.ScaleAt(ImeBubbleModel::kMaxFusions)) < 0.02f && nearPop.lobeCount == 0)
        << "ten merges reach cap and swallow before burst";
}

TEST(ImeBubbleTest, FrameCarriesNewestNewcomersModelCountsAll)
{
    ImeBubbleModel bubble = MakeMerged(1000, 8, 1200, 5.0);
    EXPECT_EQ(bubble.Fusions(), 9) << "the model counts them all";
    const auto f = bubble.Step(1240);
    const auto thirdU = static_cast<float>((1240 - (1200 + 2 * 5.0)) / bubble.AbsorbMs());
    const auto newestU = static_cast<float>((1240 - (1200 + 7 * 5.0)) / bubble.AbsorbMs());
    EXPECT_TRUE(f.lobeCount == ImeBubbleModel::kMaxFrameLobes && std::abs(f.lobes[0].u - thirdU) < 1e-5f &&
                std::abs(f.lobes[f.lobeCount - 1].u - newestU) < 1e-5f && f.lobes[0].u > f.lobes[f.lobeCount - 1].u &&
                std::abs(bubble.Step(bubble.PopAt() - 1).grow - bubble.ScaleAt(9)) < 0.02f)
        << "frame carries newest and counts all";
}

TEST(ImeBubbleTest, MeltStaysInsideSixParts)
{
    static_assert(ImeBubbleModel::kMaxMeltParts == 6, "the paint's own parts budget");
    for (int n = 0; n <= ImeBubbleModel::kMaxFrameLobes; ++n) {
        for (bool split : {false, true}) {
            const auto b = ImeBubbleModel::MeltFor(n, split);
            EXPECT_TRUE(b.skinParts >= 1 && b.skinParts <= 2 && b.lobes == ImeBubbleModel::DrawnLobes(n, split) && b.lobes >= 0 && b.lobes <= n &&
                        b.skinParts + b.lobes <= ImeBubbleModel::kMaxMeltParts &&
                        (n <= 4 ? b.lobes == n : b.lobes == ImeBubbleModel::kMaxMeltParts - b.skinParts) &&
                        (!split || b.skinParts != 1 || n >= ImeBubbleModel::kMaxMeltParts - 1))
                << "melt budget invariant";
        }
    }
    EXPECT_TRUE(ImeBubbleModel::DrawnLobes(0, true) == 0 && ImeBubbleModel::DrawnLobes(4, true) == 4 && ImeBubbleModel::DrawnLobes(5, true) == 5 &&
                ImeBubbleModel::DrawnLobes(6, true) == 5 && ImeBubbleModel::DrawnLobes(6, false) == 5)
        << "drawn lobe counts match budget";
}

TEST(ImeBubbleTest, TenRapidSwitchesStayInWindow)
{
    ImeBubbleModel bubble = MakeMerged(1000, 10, 1150, 120.0);
    EXPECT_EQ(bubble.Fusions(), 11) << "ten switches on top of the first bubble";
    for (int t = 1008; static_cast<double>(t) < bubble.EndMs(); t += 8) {
        if (const auto f = bubble.Step(static_cast<double>(t)); f.active)
            CheckFrameBounds(f, true);
    }
}

TEST(ImeBubbleTest, FoamThinsAwayWithLastSparkle)
{
    ImeBubbleModel bubble;
    bubble.Begin(1000);
    const double burstAt = 1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs;
    const int n = bubble.Step(burstAt + 4).beadCount;
    ASSERT_GE(n, ImeBubbleModel::kMinBeads) << "the burst has its foam";
    ASSERT_LE(n, ImeBubbleModel::kMaxBeads) << "beadCount stays within the beads array";
    float prev[ImeBubbleModel::kMaxBeads]{};
    float lastAlive[ImeBubbleModel::kMaxBeads]{};
    float peak[ImeBubbleModel::kMaxBeads]{};
    std::fill_n(prev, n, -1.f);
    for (int ms = 4; burstAt + ms < bubble.EndMs(); ms += 4) {
        const auto f = bubble.Step(burstAt + ms);
        if (!f.active)
            break;
        ASSERT_GE(f.beadCount, n) << "burst preserves beadCount while thinning";
        ASSERT_LE(f.beadCount, static_cast<int>(std::size(f.beads))) << "beadCount stays within the beads array";
        for (int i = 0; i < n; ++i) {
            const auto& bead = f.beads[i];
            EXPECT_LE(bead.r, (prev[i] < 0 ? 1e9f : prev[i] + 0.001f)) << "a drop only ever thins";
            if (bead.r > 0)
                lastAlive[i] = bead.r;
            peak[i] = std::max(peak[i], bead.glint);
            prev[i] = bead.r;
        }
    }
    for (int i = 0; i < n; ++i)
        EXPECT_TRUE(peak[i] > 0.3f && prev[i] == 0 && lastAlive[i] < 2.f) << "every drop sparkles, thins, and disappears";
}

TEST(ImeBubbleTest, BiggerBubbleThrowsMoreFoamAndScattersWider)
{
    const ImeBubbleModel defaults{};
    static_assert(ImeBubbleModel::kMinBeads == 9 && ImeBubbleModel::kMaxBeads == 30, "nine to thirty drops");
    EXPECT_TRUE(defaults.BeadsFor(1, 0) == ImeBubbleModel::kMinBeads && defaults.BeadsFor(1, 4) == 13 && defaults.BeadsFor(2, 2) == 18 &&
                defaults.BeadsFor(ImeBubbleModel::kMaxFusions, 0) == ImeBubbleModel::kMaxBeads &&
                defaults.BeadsFor(ImeBubbleModel::kMaxFusions, 4) == ImeBubbleModel::kMaxBeads)
        << "drop counts match formula";
    for (int fusions = 1; fusions <= ImeBubbleModel::kMaxFusions; ++fusions) {
        for (int roll = 0; roll <= 4; ++roll) {
            const int want = std::clamp(ImeBubbleModel::kMinBeads + std::min(roll, 4) + static_cast<int>((defaults.ScaleAt(fusions) - 1) * 40),
                                        ImeBubbleModel::kMinBeads, ImeBubbleModel::kMaxBeads);
            EXPECT_TRUE(defaults.BeadsFor(fusions, roll) == want && (fusions <= 1 || defaults.BeadsFor(fusions, roll) >= defaults.BeadsFor(fusions - 1, roll)))
                << "count is monotone and capped";
        }
    }
    EXPECT_TRUE(ImeBubbleModel::SpreadFor(ImeBubbleModel::kMaxBeads, 1.f) > ImeBubbleModel::SpreadFor(ImeBubbleModel::kMinBeads, 1.f) &&
                std::abs(ImeBubbleModel::SpreadFor(ImeBubbleModel::kMinBeads, 1.f) - 1.f) < 0.001f)
        << "more drops scatter wider";
    ImeBubbleModel plain;
    plain.Begin(1000);
    const int plainCount = plain.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + 10).beadCount;
    ImeBubbleModel fused = MakeMerged(1000, 9, 1150, 120.0);
    const auto burst = fused.Step(fused.PopAt() + ImeBubbleModel::kSwellMs + 10);
    EXPECT_TRUE(burst.beadCount > plainCount && burst.beadCount >= ImeBubbleModel::kMinBeads + 5) << "a merged bubble's skin holds more foam";
}

TEST(ImeBubbleTest, TenMergeFoamExceedsLoneBubble)
{
    ImeBubbleModel lone;
    lone.Begin(1000);
    const int loneCount = lone.Step(1000 + ImeBubbleModel::kPopAt + ImeBubbleModel::kSwellMs + 10).beadCount;
    ImeBubbleModel merged = MakeMerged(1000, 10, 1150, 120.0);
    const int mergedCount = merged.Step(merged.PopAt() + ImeBubbleModel::kSwellMs + 10).beadCount;
    EXPECT_TRUE(merged.Fusions() == 11 && mergedCount - loneCount >= 15 && mergedCount == ImeBubbleModel::kMaxBeads && loneCount >= ImeBubbleModel::kMinBeads &&
                loneCount <= 13)
        << "ten-merge foam reaches cap and exceeds lone";
}

TEST(ImeBubbleTest, FullerSwarmFliesFurther)
{
    auto meanReach = [](ImeBubbleModel& bubble) {
        const auto burst = bubble.Step(bubble.PopAt() + ImeBubbleModel::kSwellMs + 40);
        const float bx = ImeBubbleModel::kCx;
        const float by = ImeBubbleModel::kCyRest - ImeBubbleModel::kFloatRise;
        EXPECT_GE(burst.beadCount, 0) << "beadCount is non-negative";
        EXPECT_LE(burst.beadCount, static_cast<int>(std::size(burst.beads))) << "beadCount stays within the beads array";
        const int count = std::clamp(burst.beadCount, 0, static_cast<int>(std::size(burst.beads)));
        double sum = 0;
        for (int i = 0; i < count; ++i)
            sum += std::hypot(static_cast<double>(burst.beads[i].x - bx), static_cast<double>(burst.beads[i].y - by));
        return count > 0 ? sum / count : 0.0;
    };
    ImeBubbleModel lone;
    lone.Begin(1000);
    ImeBubbleModel merged = MakeMerged(1000, 10, 1150, 120.0);
    EXPECT_GT(meanReach(merged), meanReach(lone)) << "the merged swarm scatters further on the whole";
}

TEST(ImeBubbleTest, EveryDropGetsMeltShape)
{
    EXPECT_TRUE(ImeBubbleModel::kMaxMeltParts == 6 && ImeBubbleModel::ChunksFor(0) == 0 && ImeBubbleModel::ChunksFor(1) == 1 &&
                ImeBubbleModel::ChunksFor(6) == 1 && ImeBubbleModel::ChunksFor(7) == 2 && ImeBubbleModel::ChunksFor(30) == 5)
        << "one shape per six drops: 0/1/6/7/30 -> 0/1/1/2/5";
    for (int parts = 0; parts <= ImeBubbleModel::kMaxBeads; ++parts) {
        const int chunks = ImeBubbleModel::ChunksFor(parts);
        EXPECT_TRUE(chunks * ImeBubbleModel::kMaxMeltParts >= parts && (chunks == 0 || (chunks - 1) * ImeBubbleModel::kMaxMeltParts < parts) &&
                    chunks <= ImeBubbleModel::ChunksFor(ImeBubbleModel::kMaxBeads))
            << "chunks fit all drops with no empty shape";
    }
}

} // namespace
