#include "render/music_bars.h"
#include "shell/audio_meter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <tuple>

using namespace atrium;

namespace {

// Runs `bars` for `ms` in 16 ms frames; true if the last frame still moved.
bool RunAnimation(MusicBars& bars, float peak, bool playing, float intensity, int ms)
{
    bool moving = false;
    for (int t = 0; t < ms; t += 16)
        moving = bars.Step(peak, playing, intensity, 16);
    return moving;
}

TEST(MusicBarsTest, LoudnessAndStillWaveform)
{
    EXPECT_EQ(MusicBars::Loudness(0.f), 0.f) << "silence is no loudness";
    EXPECT_EQ(MusicBars::Loudness(1.f), 1.f) << "full scale is full loudness";
    EXPECT_EQ(MusicBars::Loudness(0.0039f), 0.f) << "48 dB down is silence";
    const float half = MusicBars::Loudness(0.0631f); // -24 dB
    EXPECT_GT(half, 0.49f) << "loudness is linear in decibels";
    EXPECT_LT(half, 0.51f) << "loudness is linear in decibels";

    MusicBars bars;
    for (size_t i = 0; i < MusicBars::kCount; ++i)
        EXPECT_EQ(bars.Height(i), MusicBars::StillHeight(i)) << "a new entry shows the still waveform";
    EXPECT_FALSE(bars.Step(0.f, false, 1.f, 16)) << "paused from the start: nothing moves";
    EXPECT_GT(MusicBars::StillHeight(2), MusicBars::StillHeight(0)) << "the still waveform is tallest in the middle";
    EXPECT_GT(MusicBars::StillHeight(2), MusicBars::StillHeight(4)) << "the still waveform is tallest in the middle";
}

TEST(MusicBarsTest, PlayingMotionAndPauseSettle)
{
    MusicBars bars;
    EXPECT_TRUE(RunAnimation(bars, 0.7f, true, 1.f, 600)) << "playing music keeps the bars moving";
    EXPECT_GT(bars.Level(), 0.8f) << "the level reaches a loud peak within 0.6 s";
    float low = 1.f, high = 0.f;
    for (int t = 0; t < 3000; t += 16) {
        bars.Step(0.7f, true, 1.f, 16);
        for (size_t i = 0; i < MusicBars::kCount; ++i) {
            EXPECT_GE(bars.Height(i), MusicBars::kRest - 0.001f) << "bars stay inside the icon";
            EXPECT_LE(bars.Height(i), 1.f) << "bars stay inside the icon";
            low = std::min(low, bars.Height(2));
            high = std::max(high, bars.Height(2));
        }
    }
    EXPECT_GT(high - low, 0.2f) << "the middle bar swings with the music";
    bool apart = false;
    for (int t = 0; t < 1000 && !apart; t += 16) {
        bars.Step(0.7f, true, 1.f, 16);
        apart = std::abs(bars.Height(1) - bars.Height(3)) > 0.08f;
    }
    EXPECT_TRUE(apart) << "bars move on their own rhythms, not in step";

    MusicBars quiet;
    RunAnimation(quiet, 0.01f, true, 1.f, 2000);
    float quietTop = 0.f;
    for (size_t i = 0; i < MusicBars::kCount; ++i)
        quietTop = std::max(quietTop, quiet.Height(i));
    EXPECT_LT(quietTop, 0.6f) << "quiet music moves the bars a little";

    EXPECT_FALSE(RunAnimation(bars, 0.7f, false, 1.f, 2500)) << "paused: the bars settle and stop asking for frames";
    for (size_t i = 0; i < MusicBars::kCount; ++i)
        EXPECT_LT(std::abs(bars.Height(i) - MusicBars::StillHeight(i)), 0.005f) << "paused: the bars rest in the still waveform";
    EXPECT_FALSE(RunAnimation(bars, 0.7f, true, 0.f, 2500)) << "motion off: playing music leaves the bars still";
}

TEST(MusicBarsTest, LongFrameAndInvalidInputs)
{
    MusicBars jumpy;
    EXPECT_TRUE(jumpy.Step(0.9f, true, 1.f, 5000)) << "a long frame is clamped, never a jump past the target";
    for (size_t i = 0; i < MusicBars::kCount; ++i)
        EXPECT_LE(jumpy.Height(i), 1.f) << "a long frame keeps the bars inside the icon";

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    EXPECT_EQ(MusicBars::Loudness(qnan), 0.f) << "NaN peak produces zero loudness";
    EXPECT_EQ(MusicBars::Loudness(inf), 0.f) << "+Inf peak produces zero loudness";
    EXPECT_EQ(MusicBars::Loudness(-inf), 0.f) << "-Inf peak produces zero loudness";
    EXPECT_EQ(MusicBars::Loudness(-0.5f), 0.f) << "negative peak produces zero loudness";

    MusicBars bad;
    bad.Step(qnan, true, 1.f, 16.0);
    bad.Step(inf, true, inf, inf);
    bad.Step(0.5f, true, qnan, qnan);
    EXPECT_TRUE(std::isfinite(bad.Level())) << "level stays finite after NaN/Inf inputs";
    for (size_t i = 0; i < MusicBars::kCount; ++i) {
        EXPECT_TRUE(std::isfinite(bad.Height(i))) << "heights stay finite and bounded after NaN/Inf inputs";
        EXPECT_GE(bad.Height(i), MusicBars::kRest) << "heights stay finite and bounded after NaN/Inf inputs";
        EXPECT_LE(bad.Height(i), 1.f) << "heights stay finite and bounded after NaN/Inf inputs";
    }
    EXPECT_FALSE(RunAnimation(bad, 0.f, false, 1.f, 2500)) << "bars settle normally after NaN/Inf inputs";
}

TEST(MusicBarsTest, MusicFeedAndSilenceTransitions)
{
    MusicFeed feed;
    EXPECT_EQ(feed.EffectivePeak(), 0.f) << "EffectivePeak starts at zero";
    feed.peak.store(0.6f);
    EXPECT_EQ(feed.EffectivePeak(), 0.6f) << "EffectivePeak returns peak when loop is off";
    feed.peak.store(0.f);
    feed.loop.store(true);
    EXPECT_EQ(feed.EffectivePeak(), 0.35f) << "EffectivePeak returns 0.35 when loop is on even with zero peak";

    MusicBars silent;
    EXPECT_TRUE(RunAnimation(silent, 0.7f, true, 1.f, 600)) << "loud playback starts moving";
    EXPECT_FALSE(RunAnimation(silent, 0.f, true, 1.f, 2500)) << "playing during silence settles and stops asking for frames";
    EXPECT_EQ(silent.Level(), 0.f) << "playing during silence snaps level to zero";
    for (size_t i = 0; i < MusicBars::kCount; ++i)
        EXPECT_LT(std::abs(silent.Height(i) - MusicBars::kRest), 0.003f) << "playing during silence settles heights to kRest";
    EXPECT_TRUE(silent.Step(0.5f, true, 1.f, 0.5)) << "sound returning from silence immediately moves even on a 0.5 ms step";

    MusicBars subtleQuiet;
    bool subtleMovedEveryFrame = true;
    for (int t = 0; t < 200; ++t)
        subtleMovedEveryFrame = subtleMovedEveryFrame && subtleQuiet.Step(0.00631f, true, 0.55f, 16);
    EXPECT_TRUE(subtleMovedEveryFrame) << "quiet -44 dB playback with subtle motion keeps moving without dropping frames";
    EXPECT_TRUE(subtleQuiet.Step(0.00631f, true, 0.55f, 0.5)) << "quiet -44 dB playback with subtle motion keeps moving without dropping frames";

    MusicBars pausedAfterLoud;
    EXPECT_TRUE(RunAnimation(pausedAfterLoud, 0.8f, true, 1.f, 600)) << "loud playback animates before pausing";
    EXPECT_FALSE(RunAnimation(pausedAfterLoud, 0.8f, false, 1.f, 2500)) << "pausing after loud playback settles and stops";
    for (size_t i = 0; i < MusicBars::kCount; ++i)
        EXPECT_LT(std::abs(pausedAfterLoud.Height(i) - MusicBars::StillHeight(i)), 0.005f) << "pausing after loud playback settles to StillHeight";
}

TEST(MusicBarsTest, MusicOnlyFrameCadence)
{
    EXPECT_FALSE(ShouldThrottleMusicOnlyFrame(-1.0)) << "negative elapsed time is never throttled";
    EXPECT_TRUE(ShouldThrottleMusicOnlyFrame(0.0)) << "elapsed time below 13 ms is throttled";
    EXPECT_TRUE(ShouldThrottleMusicOnlyFrame(12.99)) << "elapsed time below 13 ms is throttled";
    EXPECT_FALSE(ShouldThrottleMusicOnlyFrame(13.0)) << "exactly 13 ms is allowed";
    for (const auto& [hz, periodMs, expectedEveryTicks] :
         {std::tuple{60, 1000.0 / 60.0, 1}, std::tuple{120, 1000.0 / 120.0, 2}, std::tuple{144, 1000.0 / 144.0, 2}, std::tuple{240, 1000.0 / 240.0, 4}}) {
        double lastPresent = 0.0;
        int presents = 0;
        int ticksSincePresent = 0;
        for (int tick = 1; tick <= 24; ++tick) {
            const double now = tick * periodMs;
            ++ticksSincePresent;
            if (!ShouldThrottleMusicOnlyFrame(now - lastPresent)) {
                EXPECT_EQ(ticksSincePresent, expectedEveryTicks)
                    << (hz == 144 ? "144 Hz presents on every 2nd tick (72 fps)" : "refresh rate locks onto expected integer tick divisor");
                lastPresent = now;
                ticksSincePresent = 0;
                ++presents;
            }
        }
        EXPECT_EQ(presents, 24 / expectedEveryTicks) << "full cadence cycle presents expected frame count";
    }
    EXPECT_FALSE(ShouldThrottleMusicOnlyFrame(2.0 * (1000.0 / 144.0) - 0.5))
        << "144 Hz two-tick cadence absorbs -0.5 ms compositor jitter without slipping to 48 fps";
}

TEST(MusicBarsTest, AsioSilenceFallback)
{
    std::optional<uint64_t> zeroSince;
    // Active WASAPI app session never triggers ASIO silence fallback.
    EXPECT_EQ(EvaluateAsioFallback(true, true, 0.0f, 1000, zeroSince), 0.0f) << "active WASAPI session stays at real zero without starting fallback timer";
    EXPECT_FALSE(zeroSince.has_value()) << "active WASAPI session stays at real zero without starting fallback timer";
    EXPECT_EQ(EvaluateAsioFallback(true, true, 0.0f, 5000, zeroSince), 0.0f) << "active WASAPI session never enables synthetic fallback after 1500 ms";
    EXPECT_FALSE(zeroSince.has_value()) << "active WASAPI session never enables synthetic fallback after 1500 ms";

    // Inactive WASAPI session + continuous ~0 master peak switches to 0.35f after 1500 ms.
    EXPECT_EQ(EvaluateAsioFallback(true, false, 0.0f, 1000, zeroSince), 0.0f) << "playing without active session arms silence timer at t=1000";
    EXPECT_EQ(zeroSince, std::optional<uint64_t>{1000}) << "playing without active session arms silence timer at t=1000";
    EXPECT_EQ(EvaluateAsioFallback(true, false, kAudioMeterSilenceThreshold, 2499, zeroSince), kAudioMeterSilenceThreshold)
        << "near-zero silence before 1500 ms stays at real peak";
    EXPECT_EQ(EvaluateAsioFallback(true, false, 0.0f, 2500, zeroSince), kAudioMeterAsioFallbackPeak)
        << "continuous silence >= 1500 ms enables 0.35f ASIO fallback";

    // Real non-zero audio or stopping resets the silence timer.
    EXPECT_EQ(EvaluateAsioFallback(true, false, 0.42f, 2600, zeroSince), 0.42f) << "non-zero peak returns real level and clears silence timer";
    EXPECT_FALSE(zeroSince.has_value()) << "non-zero peak returns real level and clears silence timer";
    EXPECT_EQ(EvaluateAsioFallback(true, false, 0.0f, 3000, zeroSince), 0.0f) << "silence timer restarts from scratch after real audio";
    EXPECT_EQ(zeroSince, std::optional<uint64_t>{3000}) << "silence timer restarts from scratch after real audio";
    EXPECT_EQ(EvaluateAsioFallback(false, false, 0.0f, 5000, zeroSince), 0.0f) << "stopped playback clears silence timer";
    EXPECT_FALSE(zeroSince.has_value()) << "stopped playback clears silence timer";
    EXPECT_EQ(EvaluateAsioFallback(true, false, std::numeric_limits<float>::quiet_NaN(), 6000, zeroSince), 0.0f) << "NaN peak is sanitized to zero";
    EXPECT_EQ(zeroSince, std::optional<uint64_t>{6000}) << "NaN peak is sanitized to zero";
}

} // namespace
