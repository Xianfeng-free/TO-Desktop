// Manual integration probe: creates two silent sessions owned by this executable.
// Never selects another program or changes endpoint master volume.
#include "shell/taskbar_audio.h"
#include "shell/audio_devices.h"
#include "ui/control_center.h"
#include "win32_path.h"

#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>
#include <winrt/base.h>

#include <cmath>
#include <functional>
#include <iostream>

using namespace atrium;

namespace atrium {
// Exercise the real panel's worker/message path off-screen, without taking focus.
struct ControlCenterAudioProbe {
    static void Prepare(ControlCenter& panel)
    {
        panel.page_ = ControlCenter::Page::Sound;
        const int x = GetSystemMetrics(SM_XVIRTUALSCREEN) - 1000;
        const int y = GetSystemMetrics(SM_YVIRTUALSCREEN) - 1000;
        panel.surface_.Show({x, y, x + 400, y + 600}, false, {x, y}, false);
        SetTimer(panel.surface_.Hwnd(), ControlCenter::kAudioRefreshTimer, 500, nullptr);
        panel.AudioChanged();
    }
    static void BlockSlowQueries(ControlCenter& panel, HANDLE release)
    {
        panel.slowWorker_.Post({}, [release] { WaitForSingleObject(release, INFINITE); });
    }
    static bool Shows(const ControlCenter& panel, const std::wstring& key, int volume, bool muted)
    {
        return std::ranges::any_of(panel.apps_, [&](const AudioApp& app) { return app.key == key && app.volume == volume && app.muted == muted; });
    }
    static void Drag(ControlCenter& panel, bool active) { panel.dragging_ = active ? L"app:0" : L""; }
};
} // namespace atrium

namespace {
bool PumpUntil(const std::function<bool()>& ready)
{
    const auto deadline = GetTickCount64() + 3000;
    while (GetTickCount64() < deadline) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (ready())
            return true;
        MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    return ready();
}

struct UnblockOnExit {
    explicit UnblockOnExit(HANDLE signal) : signal_(signal) {}
    ~UnblockOnExit() { SetEvent(signal_); }
    UnblockOnExit(const UnblockOnExit&) = delete;
    UnblockOnExit& operator=(const UnblockOnExit&) = delete;

private:
    HANDLE signal_;
};

void CheckMixerSync(const std::vector<AppProcessIdentity>& target, const std::function<void(bool, const char*)>& check)
{
    const auto key = FoldCase(ModulePath());
    SetAppVolume(key, 40);
    winrt::handle release(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    winrt::check_bool(static_cast<bool>(release));
    ControlCenter panel(GetModuleHandleW(nullptr));
    UnblockOnExit unblock(release.get());
    ControlCenterAudioProbe::Prepare(panel);
    check(PumpUntil([&] { return ControlCenterAudioProbe::Shows(panel, key, 40, false); }), "off-screen mixer displays its actual session volume");
    ControlCenterAudioProbe::BlockSlowQueries(panel, release.get());
    ChangeTaskbarAudio(target, 2, false);
    panel.AudioChanged();
    check(PumpUntil([&] { return ControlCenterAudioProbe::Shows(panel, key, 42, false); }), "taskbar volume refresh reaches mixer while slow queries block");
    ChangeTaskbarAudio(target, 0, true);
    panel.AudioChanged();
    check(PumpUntil([&] { return ControlCenterAudioProbe::Shows(panel, key, 42, true); }), "taskbar mute refresh reaches mixer");
    SetAppVolume(key, 65); // another audio client; exercise the panel's periodic read without a taskbar notification
    check(PumpUntil([&] { return ControlCenterAudioProbe::Shows(panel, key, 65, false); }), "external volume and unmute changes reach mixer by timer");
    ControlCenterAudioProbe::Drag(panel, true);
    ChangeTaskbarAudio(target, 7, false);
    panel.AudioChanged();
    PumpUntil([&] { return ControlCenterAudioProbe::Shows(panel, key, 72, false); });
    check(ControlCenterAudioProbe::Shows(panel, key, 65, false), "background read does not fight a held mixer slider");
    ControlCenterAudioProbe::Drag(panel, false);
    check(PumpUntil([&] { return ControlCenterAudioProbe::Shows(panel, key, 72, false); }), "mixer catches up after the slider is released");
}
} // namespace

int main()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    winrt::com_ptr<IMMDevice> device;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(enumerator.put()))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put()))) {
        std::cout << "SKIP: no default render device\n";
        return 77;
    }
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        std::cout << (ok ? "PASS: " : "FAIL: ") << name << '\n';
        if (!ok)
            ++failures;
    };
    winrt::com_ptr<IAudioClient> clients[2];
    winrt::com_ptr<ISimpleAudioVolume> volumes[2];
    for (int i = 0; i < 2; ++i) {
        winrt::check_hresult(device->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr, clients[i].put_void()));
        WAVEFORMATEX* format = nullptr;
        winrt::check_hresult(clients[i]->GetMixFormat(&format));
        GUID session{};
        winrt::check_hresult(CoCreateGuid(&session));
        const HRESULT hr = clients[i]->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 1000000, 0, format, &session);
        CoTaskMemFree(format);
        winrt::check_hresult(hr);
        winrt::check_hresult(clients[i]->GetService(IID_PPV_ARGS(volumes[i].put())));
        winrt::check_hresult(volumes[i]->SetMasterVolume(i ? 0.7f : 0.3f, nullptr));
        winrt::check_hresult(volumes[i]->SetMute(FALSE, nullptr));
    }
    winrt::com_ptr<IAudioEndpointVolume> master;
    winrt::check_hresult(device->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_INPROC_SERVER, nullptr, master.put_void()));
    float before = 0, after = 0;
    BOOL muteBefore = FALSE, muteAfter = FALSE;
    winrt::check_hresult(master->GetMasterVolumeLevelScalar(&before));
    winrt::check_hresult(master->GetMute(&muteBefore));
    const std::vector<AppProcessIdentity> target{{ModulePath(), {}}};
    auto change = [&](int delta, bool toggle = false) { return ChangeTaskbarAudio(target, delta, toggle); };
    auto result = change(2);
    float low = 0;
    winrt::check_hresult(volumes[0]->GetMasterVolume(&low));
    check(result.state == TaskbarAudioResult::State::Ready && result.volume == 72 && std::abs(low - 0.32f) < 0.001f,
          "two-point step adjusts both real sessions and preserves balance");
    result = change(7);
    check(result.volume == 79, "custom seven-point step reaches real sessions");
    result = change(0, true);
    check(result.muted && result.volume == 79, "mute all sessions without losing volume");
    result = change(0, true);
    check(!result.muted && result.volume == 79, "unmute all sessions");
    result = change(-100);
    check(result.muted && result.volume == 0, "lower clamp and automatic mute");
    result = change(10);
    check(!result.muted && result.volume == 10, "scroll from zero unmutes");
    result = change(200);
    check(!result.muted && result.volume == 100, "upper clamp");
    const std::vector<AppProcessIdentity> missing{{L"Z:\\AtriumMissingAudioProbe.exe", {}}};
    result = ChangeTaskbarAudio(missing, -10, false);
    check(result.state == TaskbarAudioResult::State::NoSession && change(0).volume == 100, "missing target never falls back to other audio");
    const HWND notify = CreateWindowExW(0, L"STATIC", L"Atrium Audio Probe", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    winrt::check_bool(notify != nullptr);
    {
        TaskbarAudio worker(notify, WM_APP);
        worker.Submit(L"probe", target, -10, false);
        const auto id = worker.Submit(L"probe", target, -10, false);
        const ULONGLONG deadline = GetTickCount64() + 5000;
        bool received = false;
        while (GetTickCount64() < deadline) {
            const auto value = worker.TakeResult();
            if (value && value->request == id) {
                received = value->state == TaskbarAudioResult::State::Ready && value->volume == 80;
                break;
            }
            const auto now = GetTickCount64();
            if (now >= deadline)
                break;
            MsgWaitForMultipleObjectsEx(0, nullptr, static_cast<DWORD>(deadline - now), QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
            MSG message{};
            while (PeekMessageW(&message, notify, WM_APP, WM_APP, PM_REMOVE)) {
                // Completion data lives in the worker mailbox, not in window-message pointers.
            }
        }
        check(received, "worker serializes consecutive wheel requests");
    }
    DestroyWindow(notify);
    CheckMixerSync(target, check);
    winrt::check_hresult(master->GetMasterVolumeLevelScalar(&after));
    winrt::check_hresult(master->GetMute(&muteAfter));
    check(before == after && muteBefore == muteAfter, "system master volume and mute unchanged");
    return failures ? 1 : 0;
}
