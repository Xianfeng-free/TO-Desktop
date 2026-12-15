// Launches from the bar that join the stage once their window arrives, not whichever app
// opens next. Several can wait at once (A, then B, added before either window shows); each
// lasts ten seconds, ends when its window has joined, and all end when the stage changes.
#pragma once

#include <algorithm>
#include <climits>
#include <cstdint>
#include <map>
#include <string>

namespace atrium {

enum class StageAdoptAction { Up, Adopt, Wait, Drop };

// Pure decision for a stage window during AdoptMinimized:
// - windows off the managed monitor (including iconic ones whose normal placement is on another
//   display) are dropped so a stage never adopts another display's minimize;
// - iconic windows on the managed monitor are adopted unless still restoring from an unpark.
inline StageAdoptAction DecideStageAdopt(bool parked, bool visible, bool iconic, bool onMonitor, bool inUp, bool restoring)
{
    (void)inUp;
    if (parked || !visible || !onMonitor)
        return StageAdoptAction::Drop;
    if (!iconic)
        return StageAdoptAction::Up;
    if (restoring)
        return StageAdoptAction::Wait;
    return StageAdoptAction::Adopt;
}

// Restoring a picked strip window keeps it out of re-adoption while its outbound flight
// (`flyingFromStrip`) is active, and for `settleMs` after restore is dispatched.
inline bool ShouldWaitStageRestore(bool hasRestoringEntry, uint64_t ageMs, uint64_t settleMs, bool flyingFromStrip)
{
    return flyingFromStrip || (hasRestoringEntry && ageMs <= settleMs);
}

inline uint64_t StagePictureRetryMs(int misses)
{
    if (misses <= 0)
        return 5000;
    if (misses == 1)
        return 700;
    if (misses == 2)
        return 1500;
    return 5000;
}

// Whether KeepPicture should request a snapshot now:
// - once a picture exists, keep the steady-state 1500 ms settle and 1500 ms / 20 s refresh;
// - before the first picture exists, take it after 300 ms (200 ms near caption buttons) and
//   retry failed/blank captures with backoff.
inline bool ShouldTakeStagePicture(bool hasPicture, bool titleBar, int misses, uint64_t frontAgeMs, uint64_t pictureAgeMs)
{
    if (hasPicture)
        return frontAgeMs >= 1500 && pictureAgeMs >= (titleBar ? 1500ULL : 20000ULL);
    const uint64_t firstDelay = titleBar ? 200ULL : 300ULL;
    if (frontAgeMs < firstDelay)
        return false;
    if (pictureAgeMs == ULLONG_MAX)
        return true;
    return pictureAgeMs >= StagePictureRetryMs(misses);
}

inline bool IsStageUpdaterStem(std::wstring_view stem)
{
    if (stem.empty())
        return false;
    constexpr const wchar_t* kExact[] = {L"updater",  L"update", L"autoupdate", L"autoupdater", L"googleupdate", L"edgeupdate", L"microsoftedgeupdate",
                                         L"squirrel", L"ninite", L"winget",     L"wuauclt",     L"usoclient",    L"msiexec"};
    if (std::ranges::any_of(kExact, [&](const wchar_t* name) { return stem == name; }))
        return true;
    constexpr const wchar_t* kSuffixes[] = {L"updater", L"autoupdate", L"_update", L"-update", L".update"};
    return std::ranges::any_of(kSuffixes, [&](const wchar_t* suffix) { return stem.ends_with(suffix); });
}

inline bool ShouldParkStageWindow(bool parked, bool visible, bool iconic, bool onMonitor, bool transient, bool fillsScreen, bool enabled,
                                  bool auxiliaryUpdater = false)
{
    return !parked && visible && !iconic && onMonitor && !transient && !fillsScreen && enabled && !auxiliaryUpdater;
}

class StageOpenIntent {
public:
    void Arm(const std::wstring& app, uint64_t now) { apps_[app] = now + 10000; }
    void Cancel() { apps_.clear(); }
    void Done(const std::wstring& app) { apps_.erase(app); }
    bool Matches(const std::wstring& app, uint64_t now)
    {
        std::erase_if(apps_, [&](const auto& item) { return now >= item.second; });
        return apps_.contains(app);
    }

private:
    std::map<std::wstring, uint64_t> apps_;
};

} // namespace atrium
