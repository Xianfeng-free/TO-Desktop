#include "bar.h"
#include "localization.h"
#include "ui/surface.h"

#include <algorithm>

namespace atrium {

void Bar::StopAppAudio()
{
    appAudio_.reset(); // join before input HWND destruction; queued notifications own no pointers
    audioRequest_ = 0;
    appVolumeWheel_.Reset();
    if (input_)
        KillTimer(input_, kAudioFeedbackTimer);
}

bool Bar::HandleAppAudio(const std::wstring& key, int delta, bool toggleMute)
{
    if (!settings_.taskbarAppVolume || key.empty() || IsEntry(key) || !audioTargets)
        return false;
    const auto item = std::ranges::find_if(items_, [&](const TaskItem& t) { return t.key == key; });
    if (item == items_.end())
        return false;
    if (!appAudio_)
        appAudio_ = std::make_unique<TaskbarAudio>(input_, WM_BAR_AUDIO);
    if (audioFeedbackKey_ != key) {
        HideTooltip();
    } else {
        KillTimer(input_, kTooltipTimer);
        KillTimer(input_, kAudioFeedbackTimer);
    }
    if (onPreviewClose)
        onPreviewClose();
    scene_.hoverKey = key;
    audioRequest_ = appAudio_->Submit(key, audioTargets(key), delta, toggleMute);
    if (!audioRequest_) {
        audioFeedbackKey_ = key;
        audioFeedbackText_ = Tr(L"Audio control unavailable");
        ShowTooltip();
        SetTimer(input_, kAudioFeedbackTimer, 1500, nullptr);
    }
    return true; // consume the gesture even if the app has no session
}

void Bar::ReceiveAppAudio()
{
    if (!appAudio_)
        return;
    const auto result = appAudio_->TakeResult();
    // UI feedback may be stale after leaving the icon; the completed write still
    // invalidates the mixer's snapshot, including partially successful writes.
    if (result && onAppAudioChanged)
        onAppAudioChanged();
    if (!result || result->request != audioRequest_ || !settings_.taskbarAppVolume || dragging_ || !pressed_.empty())
        return;
    POINT point{};
    GetCursorPos(&point);
    ScreenToClient(input_, &point);
    if (HitTest(LayoutPoint(point)) != result->key)
        return; // a slow audio device must not resurrect feedback after the pointer leaves
    audioFeedbackKey_ = result->key;
    switch (result->state) {
    case TaskbarAudioResult::State::NoSession: audioFeedbackText_ = Tr(L"No audio session"); break;
    case TaskbarAudioResult::State::Failed: audioFeedbackText_ = Tr(L"Audio control unavailable"); break;
    case TaskbarAudioResult::State::Ready:
        audioFeedbackText_ = result->muted ? TrFormat(L"Muted: %d%%", result->volume) : TrFormat(L"Volume: %d%%", result->volume);
        break;
    }
    ShowTooltip();
    SetTimer(input_, kAudioFeedbackTimer, 1500, nullptr);
}

} // namespace atrium
