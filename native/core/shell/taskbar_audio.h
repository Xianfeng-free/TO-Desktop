// Per-app taskbar gestures. All Core Audio calls run on one MTA worker.
#pragma once

#include "shell/app_processes.h"

#include <windows.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace atrium {

bool AudioIdentityMatches(const AppProcessIdentity& session, std::span<const AppProcessIdentity> targets);

struct TaskbarAudioResult {
    std::wstring key;
    unsigned long long request = 0;
    enum class State { Ready, NoSession, Failed } state = State::NoSession;
    int volume = 0;
    bool muted = false;
};

// Caller initializes COM (MTA). Zero delta reads only unless toggleMute is set.
TaskbarAudioResult ChangeTaskbarAudio(std::span<const AppProcessIdentity> targets, int delta, bool toggleMute);

class TaskbarAudio {
public:
    TaskbarAudio(HWND notify, UINT message);
    ~TaskbarAudio();
    TaskbarAudio(const TaskbarAudio&) = delete;
    TaskbarAudio& operator=(const TaskbarAudio&) = delete;
    // Returns zero if the bounded queue is full. No UI or COM objects cross threads.
    unsigned long long Submit(std::wstring key, std::vector<AppProcessIdentity> targets, int delta, bool toggleMute);
    std::optional<TaskbarAudioResult> TakeResult();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace atrium
