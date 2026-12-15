// Configuration Manager (CM_Register_Notification) wrappers for volume arrival/removal and non-blocking eject handle release.
#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <memory>

namespace atrium::index {

// Watches GUID_DEVINTERFACE_VOLUME arrival and removal events without requiring a window or service handle.
class VolumeInterfaceWatch {
public:
    VolumeInterfaceWatch();
    ~VolumeInterfaceWatch();

    VolumeInterfaceWatch(const VolumeInterfaceWatch&) = delete;
    VolumeInterfaceWatch& operator=(const VolumeInterfaceWatch&) = delete;

    // onChange(arrival): true on interface arrival, false on interface removal.
    bool Start(std::function<void(bool arrival)> onChange);
    void Stop();

    struct State;

private:
    std::unique_ptr<State> state_;
    void* regHandle_ = nullptr;
};

// Watches a specific open volume or directory handle for PnP query-remove / remove events.
// Declare DeviceHandleWatch BEFORE the RAII handle wrapper so C++ closes the handle BEFORE ~DeviceHandleWatch()
// signals handleClosedEvent and calls CM_Unregister_Notification (guaranteeing zero deadlock on Safe Eject).
class DeviceHandleWatch {
public:
    DeviceHandleWatch();
    ~DeviceHandleWatch();

    DeviceHandleWatch(const DeviceHandleWatch&) = delete;
    DeviceHandleWatch& operator=(const DeviceHandleWatch&) = delete;

    // Registers handle notification. On CM_NOTIFY_ACTION_DEVICEQUERYREMOVE, signals stopEventToSignal,
    // invokes onEvent(true, false), and waits briefly until NotifyHandleClosed() (or Stop()) is called.
    bool Start(HANDLE targetHandle, HANDLE stopEventToSignal, std::function<void(bool queryRemove, bool failed)> onEvent = {});

    // Call immediately AFTER CloseHandle(targetHandle) so any waiting query-remove callback returns promptly.
    void NotifyHandleClosed();

    // Unregisters the CM notification (must NOT be called from inside the callback itself).
    void Stop();

    bool QueryRemoveReceived() const;

    struct State;

private:
    std::unique_ptr<State> state_;
    void* regHandle_ = nullptr;
};

} // namespace atrium::index
