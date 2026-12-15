#include "device_notify.h"

#include <cfgmgr32.h>

#include <utility>

namespace atrium::index {

namespace {

// GUID_DEVINTERFACE_VOLUME {53f5630d-b6bf-11d0-94f2-00a0c91efb8b}
constexpr GUID kGuidDevInterfaceVolume = {0x53f5630d, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};
constexpr DWORD kQueryRemoveCloseWaitMs = 4000;

} // namespace

struct VolumeInterfaceWatch::State {
    std::function<void(bool)> onChange;
};

namespace {

DWORD CALLBACK VolumeInterfaceCallback(HCMNOTIFICATION /*notify*/, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA /*eventData*/,
                                       DWORD /*eventDataSize*/)
{
    auto* state = static_cast<VolumeInterfaceWatch::State*>(context);
    if (state == nullptr || !state->onChange)
        return ERROR_SUCCESS;
    if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEARRIVAL)
        state->onChange(true);
    else if (action == CM_NOTIFY_ACTION_DEVICEINTERFACEREMOVAL)
        state->onChange(false);
    return ERROR_SUCCESS;
}

} // namespace

VolumeInterfaceWatch::VolumeInterfaceWatch() = default;

VolumeInterfaceWatch::~VolumeInterfaceWatch() { Stop(); }

bool VolumeInterfaceWatch::Start(std::function<void(bool arrival)> onChange)
{
    Stop();
    if (!onChange)
        return false;

    auto state = std::make_unique<State>();
    state->onChange = std::move(onChange);

    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEINTERFACE;
    filter.u.DeviceInterface.ClassGuid = kGuidDevInterfaceVolume;

    HCMNOTIFICATION reg = nullptr;
    const CONFIGRET cr = CM_Register_Notification(&filter, state.get(), VolumeInterfaceCallback, &reg);
    if (cr != CR_SUCCESS || reg == nullptr)
        return false;

    state_ = std::move(state);
    regHandle_ = reg;
    return true;
}

void VolumeInterfaceWatch::Stop()
{
    if (regHandle_ != nullptr) {
        CM_Unregister_Notification(static_cast<HCMNOTIFICATION>(regHandle_));
        regHandle_ = nullptr;
    }
    state_.reset();
}

struct DeviceHandleWatch::State {
    HANDLE stopEvent = nullptr;
    HANDLE handleClosedEvent = nullptr;
    std::atomic<bool> queryRemoveSeen{false};
    std::function<void(bool queryRemove, bool failed)> onEvent;

    State() = default;
    State(const State&) = delete;
    State& operator=(const State&) = delete;
    ~State()
    {
        if (handleClosedEvent != nullptr) {
            CloseHandle(handleClosedEvent);
            handleClosedEvent = nullptr;
        }
    }
};

namespace {

DWORD CALLBACK DeviceHandleCallback(HCMNOTIFICATION /*notify*/, PVOID context, CM_NOTIFY_ACTION action, PCM_NOTIFY_EVENT_DATA /*eventData*/,
                                    DWORD /*eventDataSize*/)
{
    auto* state = static_cast<DeviceHandleWatch::State*>(context);
    if (state == nullptr)
        return ERROR_SUCCESS;

    if (action == CM_NOTIFY_ACTION_DEVICEQUERYREMOVE) {
        state->queryRemoveSeen.store(true, std::memory_order_release);
        if (state->stopEvent != nullptr)
            SetEvent(state->stopEvent);
        if (state->onEvent)
            state->onEvent(true, false);
        if (state->handleClosedEvent != nullptr)
            WaitForSingleObject(state->handleClosedEvent, kQueryRemoveCloseWaitMs);
        return ERROR_SUCCESS;
    }
    if (action == CM_NOTIFY_ACTION_DEVICEQUERYREMOVEFAILED) {
        if (state->onEvent)
            state->onEvent(false, true);
        return ERROR_SUCCESS;
    }
    if (action == CM_NOTIFY_ACTION_DEVICEREMOVEPENDING || action == CM_NOTIFY_ACTION_DEVICEREMOVECOMPLETE) {
        if (state->stopEvent != nullptr)
            SetEvent(state->stopEvent);
        if (state->onEvent)
            state->onEvent(false, false);
        return ERROR_SUCCESS;
    }
    return ERROR_SUCCESS;
}

} // namespace

DeviceHandleWatch::DeviceHandleWatch() = default;

DeviceHandleWatch::~DeviceHandleWatch() { Stop(); }

bool DeviceHandleWatch::Start(HANDLE targetHandle, HANDLE stopEventToSignal, std::function<void(bool queryRemove, bool failed)> onEvent)
{
    Stop();
    if (targetHandle == nullptr || targetHandle == INVALID_HANDLE_VALUE)
        return false;

    auto state = std::make_unique<State>();
    state->stopEvent = stopEventToSignal;
    state->handleClosedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    state->onEvent = std::move(onEvent);
    if (state->handleClosedEvent == nullptr)
        return false;

    CM_NOTIFY_FILTER filter{};
    filter.cbSize = sizeof(filter);
    filter.FilterType = CM_NOTIFY_FILTER_TYPE_DEVICEHANDLE;
    filter.u.DeviceHandle.hTarget = targetHandle;

    HCMNOTIFICATION reg = nullptr;
    const CONFIGRET cr = CM_Register_Notification(&filter, state.get(), DeviceHandleCallback, &reg);
    if (cr != CR_SUCCESS || reg == nullptr)
        return false;

    state_ = std::move(state);
    regHandle_ = reg;
    return true;
}

void DeviceHandleWatch::NotifyHandleClosed()
{
    if (state_ && state_->handleClosedEvent != nullptr)
        SetEvent(state_->handleClosedEvent);
}

void DeviceHandleWatch::Stop()
{
    NotifyHandleClosed();
    if (regHandle_ != nullptr) {
        CM_Unregister_Notification(static_cast<HCMNOTIFICATION>(regHandle_));
        regHandle_ = nullptr;
    }
    state_.reset();
}

bool DeviceHandleWatch::QueryRemoveReceived() const { return state_ && state_->queryRemoveSeen.load(std::memory_order_acquire); }

} // namespace atrium::index
