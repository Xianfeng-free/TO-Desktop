#include "shell/taskbar_audio.h"

#include "win32_path.h"

#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <winrt/base.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace atrium {

bool AudioIdentityMatches(const AppProcessIdentity& session, std::span<const AppProcessIdentity> targets)
{
    return std::ranges::any_of(targets, [&](const AppProcessIdentity& target) {
        if (target.pid != 0) {
            if (session.pid != target.pid)
                return false;
            if (target.created != 0 && session.created != target.created)
                return false;
        }
        // Exact packaged app identity: never match a sibling app just because it shares an exe.
        if (target.aumid.find(L'!') != std::wstring::npos)
            return !session.aumid.empty() && _wcsicmp(session.aumid.c_str(), target.aumid.c_str()) == 0;
        return !session.exePath.empty() && !target.exePath.empty() && _wcsicmp(session.exePath.c_str(), target.exePath.c_str()) == 0;
    });
}

namespace {
struct Session {
    winrt::com_ptr<ISimpleAudioVolume> control;
    float volume = 0;
    BOOL muted = FALSE;
};

void ReadSessions(IMMDevice* device, std::span<const AppProcessIdentity> targets, std::vector<Session>& out, bool& failed)
{
    winrt::com_ptr<IAudioSessionManager2> manager;
    winrt::com_ptr<IAudioSessionEnumerator> sessions;
    int count = 0;
    if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER, nullptr, manager.put_void())) ||
        FAILED(manager->GetSessionEnumerator(sessions.put())) || FAILED(sessions->GetCount(&count))) {
        failed = true;
        return;
    }
    for (int i = 0; i < count; ++i) {
        winrt::com_ptr<IAudioSessionControl> base;
        if (FAILED(sessions->GetSession(i, base.put()))) {
            failed = true;
            continue;
        }
        auto control = base.try_as<IAudioSessionControl2>();
        AudioSessionState state = AudioSessionStateExpired;
        DWORD pid = 0;
        if (!control || control->IsSystemSoundsSession() != S_FALSE || FAILED(control->GetState(&state)) || state == AudioSessionStateExpired ||
            control->GetProcessId(&pid) != S_OK || !pid)
            continue; // Cross-process sessions do not have one unambiguous owner.
        winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
        if (!process)
            continue;
        FILETIME created{}, exited{}, kernel{}, user{};
        const ULONGLONG createdTicks =
            GetProcessTimes(process.get(), &created, &exited, &kernel, &user) ? ((ULONGLONG(created.dwHighDateTime) << 32) | created.dwLowDateTime) : 0;
        if (!AudioIdentityMatches({ProcessImagePath(process.get()), ProcessAumid(process.get()), pid, createdTicks}, targets))
            continue;
        Session session{base.try_as<ISimpleAudioVolume>()};
        if (!session.control || FAILED(session.control->GetMasterVolume(&session.volume)) || FAILED(session.control->GetMute(&session.muted))) {
            failed = true;
            continue;
        }
        out.push_back(std::move(session));
    }
}
} // namespace

TaskbarAudioResult ChangeTaskbarAudio(std::span<const AppProcessIdentity> targets, int delta, bool toggleMute)
{
    TaskbarAudioResult result;
    if (targets.empty())
        return result;
    const std::vector<AppProcessIdentity> expanded = ExpandAppProcessTree(targets);
    if (expanded.empty())
        return result;
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    winrt::com_ptr<IMMDeviceCollection> devices;
    UINT count = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(enumerator.put()))) ||
        FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, devices.put())) || FAILED(devices->GetCount(&count))) {
        result.state = TaskbarAudioResult::State::Failed;
        return result;
    }
    std::vector<Session> sessions;
    bool failed = false;
    for (UINT i = 0; i < count; ++i) {
        winrt::com_ptr<IMMDevice> device;
        if (SUCCEEDED(devices->Item(i, device.put())))
            ReadSessions(device.get(), expanded, sessions, failed);
        else
            failed = true;
    }
    if (sessions.empty()) {
        result.state = failed ? TaskbarAudioResult::State::Failed : TaskbarAudioResult::State::NoSession;
        return result;
    }
    // One app may own several streams. Apply a relative change to each stream,
    // preserving their balance; mute toggles all to the same state.
    const bool mute = !std::ranges::all_of(sessions, [](const Session& s) { return s.muted != FALSE; });
    result.muted = true;
    for (auto& session : sessions) {
        if (toggleMute) {
            failed |= FAILED(session.control->SetMute(mute, nullptr));
        } else if (delta) {
            // As Windows' mixer: reaching zero mutes, turning up unmutes; turning down leaves a mute alone.
            const float level = std::clamp(session.volume + static_cast<float>(delta) / 100.f, 0.f, 1.f);
            if (FAILED(session.control->SetMasterVolume(level, nullptr)))
                failed = true;
            else if (level == 0 || (delta > 0 && session.muted))
                failed |= FAILED(session.control->SetMute(level == 0, nullptr));
        }
        // Read back instead of presenting a requested value as a successful write.
        failed |= FAILED(session.control->GetMasterVolume(&session.volume));
        failed |= FAILED(session.control->GetMute(&session.muted));
        result.volume = std::max(result.volume, static_cast<int>(std::lround(std::clamp(session.volume, 0.f, 1.f) * 100)));
        result.muted = result.muted && session.muted;
    }
    result.state = failed ? TaskbarAudioResult::State::Failed : TaskbarAudioResult::State::Ready;
    return result;
}

struct TaskbarAudio::Impl {
    struct Request {
        std::wstring key;
        std::vector<AppProcessIdentity> targets;
        int delta;
        bool toggleMute;
        unsigned long long id;
    };
    HWND notify;
    UINT message;
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Request> requests;
    std::optional<TaskbarAudioResult> result;
    unsigned long long next = 0;
    bool stopping = false;
    std::thread worker;

    Impl(HWND window, UINT msg) : notify(window), message(msg), worker([this] { Run(); }) {}
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl()
    {
        {
            std::scoped_lock lock(mutex);
            stopping = true;
            requests.clear();
        }
        wake.notify_one();
        worker.join();
    }
    void Run()
    {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            Request request;
            {
                std::unique_lock lock(mutex);
                wake.wait(lock, [&] { return stopping || !requests.empty(); });
                if (stopping)
                    break;
                request = std::move(requests.front());
                requests.pop_front();
            }
            TaskbarAudioResult value;
            value.state = TaskbarAudioResult::State::Failed;
            if (SUCCEEDED(hr))
                value = ChangeTaskbarAudio(request.targets, request.delta, request.toggleMute);
            value.key = std::move(request.key);
            value.request = request.id;
            {
                std::scoped_lock lock(mutex);
                if (stopping)
                    break;
                result = std::move(value);
            }
            PostMessageW(notify, message, 0, 0);
        }
        if (SUCCEEDED(hr))
            CoUninitialize();
    }
};

TaskbarAudio::TaskbarAudio(HWND notify, UINT message) : impl_(std::make_unique<Impl>(notify, message)) {}
TaskbarAudio::~TaskbarAudio() = default;

unsigned long long TaskbarAudio::Submit(std::wstring key, std::vector<AppProcessIdentity> targets, int delta, bool toggleMute)
{
    std::scoped_lock lock(impl_->mutex);
    if (impl_->requests.size() >= 64 || impl_->stopping)
        return 0;
    const auto id = ++impl_->next;
    impl_->requests.push_back({std::move(key), std::move(targets), delta, toggleMute, id});
    impl_->wake.notify_one();
    return id;
}

std::optional<TaskbarAudioResult> TaskbarAudio::TakeResult()
{
    std::scoped_lock lock(impl_->mutex);
    return std::exchange(impl_->result, std::nullopt);
}

} // namespace atrium
