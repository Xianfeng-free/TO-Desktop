#include "shell/audio_meter.h"

#include "win32_path.h"

#include <windows.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <mmdeviceapi.h>

#include <winrt/base.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace atrium {

namespace {

constexpr uint64_t kSessionRefreshIntervalMs = 1000;
constexpr uint64_t kDeviceRetryMs = 1000;

struct ScopedHandle {
    HANDLE handle = nullptr;
    explicit ScopedHandle(HANDLE h) : handle(h) {}
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
    ~ScopedHandle()
    {
        if (handle)
            CloseHandle(handle);
    }
};

struct DeviceNotifyClient : winrt::implements<DeviceNotifyClient, IMMNotificationClient, IAgileObject> {
    explicit DeviceNotifyClient(std::shared_ptr<std::atomic<bool>> dirty) : dirty_(std::move(dirty)) {}

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR /*pwstrDeviceId*/, DWORD /*dwNewState*/) noexcept override
    {
        if (dirty_)
            dirty_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR /*pwstrDeviceId*/) noexcept override
    {
        if (dirty_)
            dirty_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR /*pwstrDeviceId*/) noexcept override
    {
        if (dirty_)
            dirty_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR /*pwstrDefaultDeviceId*/) noexcept override
    {
        if (flow == eRender && (role == eMultimedia || role == eConsole) && dirty_)
            dirty_->store(true, std::memory_order_release);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR /*pwstrDeviceId*/, const PROPERTYKEY /*key*/) noexcept override { return S_OK; }

private:
    std::shared_ptr<std::atomic<bool>> dirty_;
};

bool SessionMatchesApp(IAudioSessionControl2* control, const std::wstring& targetFolded, const std::wstring& targetStem)
{
    if (!control || targetFolded.empty() || control->IsSystemSoundsSession() == S_OK)
        return false;
    DWORD pid = 0;
    if (FAILED(control->GetProcessId(&pid)) || pid == 0)
        return false;
    const ScopedHandle process{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
    if (!process.handle)
        return false;
    // A packaged player's sound may come from another app of its package (Apple Music plays from
    // AMPLibraryAgent, "…!LibraryServer", while its media session is the window's "…!App"): the package counts.
    const std::wstring aumid = FoldCase(ProcessAumid(process.handle));
    const size_t bang = targetFolded.find(L'!');
    if (!aumid.empty() && (aumid == targetFolded || (bang != std::wstring::npos && aumid.compare(0, bang + 1, targetFolded, 0, bang + 1) == 0)))
        return true;
    const std::wstring path = FoldCase(ProcessImagePath(process.handle));
    if (path.empty())
        return false;
    if (path == targetFolded)
        return true;
    return !targetStem.empty() && ExeStemFolded(path) == targetStem;
}

std::wstring DeviceIdOf(IMMDevice* dev)
{
    if (!dev)
        return {};
    LPWSTR rawId = nullptr;
    if (FAILED(dev->GetId(&rawId)) || !rawId)
        return {};
    std::wstring id(rawId);
    CoTaskMemFree(rawId);
    return id;
}

std::wstring GetDefaultRenderDeviceId(IMMDeviceEnumerator* enumerator)
{
    if (!enumerator)
        return {};
    winrt::com_ptr<IMMDevice> dev;
    if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, dev.put()))) {
        if (FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, dev.put())))
            return {};
    }
    return DeviceIdOf(dev.get());
}

} // namespace

struct AudioPeakMeter::Impl {
    struct SessionEntry {
        winrt::com_ptr<IAudioSessionControl> control;
        winrt::com_ptr<IAudioMeterInformation> meter;
    };
    struct EndpointEntry {
        std::wstring id;
        bool isDefault = false;
        bool invalidated = false;
        winrt::com_ptr<IMMDevice> device;
        winrt::com_ptr<IAudioSessionManager2> sessionManager;
        winrt::com_ptr<IAudioMeterInformation> masterMeter;
        std::vector<SessionEntry> sessions;
    };

    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    winrt::com_ptr<DeviceNotifyClient> notifyClient;
    std::shared_ptr<std::atomic<bool>> deviceDirty = std::make_shared<std::atomic<bool>>(false);
    std::vector<EndpointEntry> endpoints;
    std::wstring cachedAppId;
    uint64_t lastRefreshMs = 0;
    uint64_t nextRetryMs = 0;
    std::optional<uint64_t> zeroSinceMs;

    Impl() = default;
    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    ~Impl()
    {
        ClearDevices();
        if (enumerator && notifyClient)
            enumerator->UnregisterEndpointNotificationCallback(notifyClient.get());
        notifyClient = nullptr;
        enumerator = nullptr;
    }

    void ClearDevices();
    bool EnsureDevices();
    void RefreshSessions(const std::wstring& appIdOrExe);
};

void AudioPeakMeter::Impl::ClearDevices()
{
    endpoints.clear();
    lastRefreshMs = 0;
}

bool AudioPeakMeter::Impl::EnsureDevices()
{
    if (deviceDirty->exchange(false, std::memory_order_acq_rel)) {
        ClearDevices();
        nextRetryMs = 0;
    }
    if (!endpoints.empty())
        return true;

    const uint64_t now = GetTickCount64();
    if (now < nextRetryMs)
        return false;

    if (!enumerator) {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(enumerator.put()))) || !enumerator) {
            nextRetryMs = now + kDeviceRetryMs;
            return false;
        }
        auto client = winrt::make_self<DeviceNotifyClient>(deviceDirty);
        if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(client.get())))
            notifyClient = std::move(client);
    }

    const std::wstring defaultId = GetDefaultRenderDeviceId(enumerator.get());
    winrt::com_ptr<IMMDeviceCollection> collection;
    if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, collection.put())) || !collection) {
        nextRetryMs = now + kDeviceRetryMs;
        return false;
    }
    UINT count = 0;
    if (FAILED(collection->GetCount(&count)))
        count = 0;
    for (UINT i = 0; i < count; ++i) {
        winrt::com_ptr<IMMDevice> dev;
        if (FAILED(collection->Item(i, dev.put())) || !dev)
            continue;
        winrt::com_ptr<IAudioSessionManager2> manager;
        if (FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_INPROC_SERVER, nullptr, manager.put_void())) || !manager)
            continue;
        winrt::com_ptr<IAudioMeterInformation> meter;
        if (FAILED(dev->Activate(__uuidof(IAudioMeterInformation), CLSCTX_INPROC_SERVER, nullptr, meter.put_void())) || !meter)
            continue;
        std::wstring id = DeviceIdOf(dev.get());
        const bool isDefault = !defaultId.empty() && id == defaultId;
        endpoints.push_back(EndpointEntry{std::move(id), isDefault, false, std::move(dev), std::move(manager), std::move(meter), {}});
    }
    if (endpoints.empty()) {
        nextRetryMs = now + kDeviceRetryMs;
        return false;
    }
    lastRefreshMs = 0;
    nextRetryMs = 0;
    return true;
}

void AudioPeakMeter::Impl::RefreshSessions(const std::wstring& appIdOrExe)
{
    for (EndpointEntry& ep : endpoints)
        ep.sessions.clear();
    cachedAppId = appIdOrExe;
    lastRefreshMs = GetTickCount64();

    if (appIdOrExe.empty())
        return;

    const std::wstring targetFolded = FoldCase(appIdOrExe);
    const std::wstring targetStem = ExeStemFolded(appIdOrExe);
    for (EndpointEntry& ep : endpoints) {
        if (ep.invalidated || !ep.sessionManager)
            continue;
        winrt::com_ptr<IAudioSessionEnumerator> sessions;
        const HRESULT enumHr = ep.sessionManager->GetSessionEnumerator(sessions.put());
        if (enumHr == AUDCLNT_E_DEVICE_INVALIDATED) {
            ep.invalidated = true;
            deviceDirty->store(true, std::memory_order_release);
            continue;
        }
        if (FAILED(enumHr) || !sessions)
            continue;

        int count = 0;
        sessions->GetCount(&count);
        for (int i = 0; i < count; ++i) {
            winrt::com_ptr<IAudioSessionControl> control;
            if (FAILED(sessions->GetSession(i, control.put())) || !control)
                continue;
            AudioSessionState state = AudioSessionStateExpired;
            if (FAILED(control->GetState(&state)) || state == AudioSessionStateExpired)
                continue;
            auto control2 = control.try_as<IAudioSessionControl2>();
            if (!SessionMatchesApp(control2.get(), targetFolded, targetStem))
                continue;
            if (auto meter = control.try_as<IAudioMeterInformation>())
                ep.sessions.push_back({std::move(control), std::move(meter)});
        }
    }
}

AudioPeakMeter::AudioPeakMeter() : impl_(std::make_unique<Impl>()) {}
AudioPeakMeter::~AudioPeakMeter() { Reset(); }
AudioPeakMeter::AudioPeakMeter(AudioPeakMeter&&) noexcept = default;
AudioPeakMeter& AudioPeakMeter::operator=(AudioPeakMeter&&) noexcept = default;

void AudioPeakMeter::ResetSilence()
{
    if (impl_)
        impl_->zeroSinceMs.reset();
}

void AudioPeakMeter::Reset()
{
    if (!impl_)
        return;
    impl_->ClearDevices();
    if (impl_->enumerator && impl_->notifyClient)
        impl_->enumerator->UnregisterEndpointNotificationCallback(impl_->notifyClient.get());
    impl_->notifyClient = nullptr;
    impl_->enumerator = nullptr;
    impl_->cachedAppId.clear();
    impl_->nextRetryMs = 0;
    impl_->zeroSinceMs.reset();
    impl_->deviceDirty->store(false, std::memory_order_release);
}

float AudioPeakMeter::Sample(const std::wstring& appIdOrExe, bool activePlaying)
{
    if (!impl_)
        return 0.0f;
    if (appIdOrExe != impl_->cachedAppId)
        impl_->zeroSinceMs.reset();
    if (!impl_->EnsureDevices()) {
        if (!activePlaying)
            impl_->zeroSinceMs.reset();
        return 0.0f;
    }

    const uint64_t now = GetTickCount64();
    if (appIdOrExe != impl_->cachedAppId || impl_->lastRefreshMs == 0 || (now - impl_->lastRefreshMs) >= kSessionRefreshIntervalMs)
        impl_->RefreshSessions(appIdOrExe);

    bool hasActiveAppSession = false;
    float maxPeak = 0.0f;
    for (Impl::EndpointEntry& ep : impl_->endpoints) {
        if (ep.invalidated)
            continue;
        for (const Impl::SessionEntry& s : ep.sessions) {
            AudioSessionState state = AudioSessionStateExpired;
            const HRESULT stateHr = s.control->GetState(&state);
            if (stateHr == AUDCLNT_E_DEVICE_INVALIDATED) {
                ep.invalidated = true;
                impl_->deviceDirty->store(true, std::memory_order_release);
                break;
            }
            // Only count currently Active WASAPI sessions so an Inactive session left behind
            // after switching a player to ASIO/Exclusive never masks another endpoint or fallback.
            if (FAILED(stateHr) || state != AudioSessionStateActive)
                continue;
            hasActiveAppSession = true;
            float peak = 0.0f;
            const HRESULT peakHr = s.meter->GetPeakValue(&peak);
            if (peakHr == AUDCLNT_E_DEVICE_INVALIDATED) {
                ep.invalidated = true;
                impl_->deviceDirty->store(true, std::memory_order_release);
                break;
            }
            if (SUCCEEDED(peakHr) && std::isfinite(peak))
                maxPeak = std::max(maxPeak, peak);
        }
    }

    if (!hasActiveAppSession) {
        for (Impl::EndpointEntry& ep : impl_->endpoints) {
            if (ep.invalidated || !ep.masterMeter)
                continue;
            float peak = 0.0f;
            const HRESULT hr = ep.masterMeter->GetPeakValue(&peak);
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED) {
                ep.invalidated = true;
                impl_->deviceDirty->store(true, std::memory_order_release);
                continue;
            }
            if (SUCCEEDED(hr) && std::isfinite(peak))
                maxPeak = std::max(maxPeak, peak);
        }
    }

    return EvaluateAsioFallback(activePlaying, hasActiveAppSession, maxPeak, now, impl_->zeroSinceMs);
}

} // namespace atrium
