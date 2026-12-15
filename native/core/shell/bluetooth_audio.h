// Paired Bluetooth audio devices (headphones, speakers): which they are, by their audio endpoints,
// and connecting or disconnecting them as Windows' Settings does. The calls block (the audio
// stack): run them on a worker thread with COM.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace atrium {

struct BluetoothAudioEndpoint {
    std::wstring container; // the device's container id, "{...}" in capitals
    std::wstring name;      // the endpoint's interface name, after the device
};

// The audio endpoints on a Bluetooth filter, connected or not.
std::vector<BluetoothAudioEndpoint> ListBluetoothAudio();
// Whether an endpoint is a device's: by container id, else by name.
bool BluetoothAudioMatches(const BluetoothAudioEndpoint& endpoint, const std::wstring& container, const std::wstring& name);
std::wstring BluetoothContainerText(const GUID& id);
// Asks every Bluetooth audio filter of the device to connect again or to let it go.
bool ConnectBluetoothAudio(const std::wstring& container, const std::wstring& name, bool connect);

} // namespace atrium
