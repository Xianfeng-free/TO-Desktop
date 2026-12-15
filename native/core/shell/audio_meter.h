// WASAPI peak meter for the Now Playing indicator.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace atrium {

inline constexpr float kAudioMeterSilenceThreshold = 0.0001f;
inline constexpr float kAudioMeterAsioFallbackPeak = 0.35f;
inline constexpr uint64_t kAudioMeterAsioFallbackDelayMs = 1500;

// Evaluates ASIO / exclusive-mode silence fallback: when `playing` is true with no active
// WASAPI app session and continuous near-zero peak for >= 1500 ms, returns 0.35f; otherwise
// returns the clamped real peak and clears `zeroSinceMs`.
inline float EvaluateAsioFallback(bool playing, bool hasActiveAppSession, float maxPeak, uint64_t nowMs, std::optional<uint64_t>& zeroSinceMs)
{
    const float clamped = std::isfinite(maxPeak) ? std::clamp(maxPeak, 0.0f, 1.0f) : 0.0f;
    if (!playing || hasActiveAppSession || clamped > kAudioMeterSilenceThreshold) {
        zeroSinceMs.reset();
        return clamped;
    }
    if (!zeroSinceMs)
        zeroSinceMs = nowMs;
    return (nowMs >= *zeroSinceMs && (nowMs - *zeroSinceMs) >= kAudioMeterAsioFallbackDelayMs) ? kAudioMeterAsioFallbackPeak : clamped;
}

// Samples normalized audio peak levels (0.0..1.0) on the caller's MTA thread,
// matching a target playback app by AUMID or executable name across all active
// render endpoints, with master and ASIO/exclusive-mode silence fallback.
class AudioPeakMeter {
public:
    AudioPeakMeter();
    ~AudioPeakMeter();
    AudioPeakMeter(const AudioPeakMeter&) = delete;
    AudioPeakMeter& operator=(const AudioPeakMeter&) = delete;
    AudioPeakMeter(AudioPeakMeter&&) noexcept;
    AudioPeakMeter& operator=(AudioPeakMeter&&) noexcept;

    float Sample(const std::wstring& appIdOrExe, bool activePlaying = true);
    void ResetSilence();
    void Reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atrium
