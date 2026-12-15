// Bluetooth audio devices connected and disconnected as Windows' Settings does: each audio endpoint
// of a paired headset or speaker hangs off a Bluetooth audio filter (A2DP, hands-free), whose
// KSPROPSETID_BtAudio one-shot properties connect the device again or let it go.
#include "shell/bluetooth_audio.h"

#include "log.h"

#include <windows.h>
#include <propsys.h> // before functiondiscoverykeys_devpkey.h, which needs its DEFINE_PROPERTYKEY

#include <devicetopology.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <winrt/base.h>

#include <algorithm>
#include <cwctype>

namespace atrium {

namespace {

// KSPROPSETID_BtAudio and its KSPROPERTY_ONESHOT_RECONNECT / _DISCONNECT (ksmedia.h).
constexpr GUID kBtAudioSet = {0x7fa06c40, 0xb8f6, 0x4c7e, {0x85, 0x56, 0xe8, 0xc3, 0x3a, 0x12, 0xe5, 0x4d}};
constexpr ULONG kOneShotReconnect = 0, kOneShotDisconnect = 1;
// DEVPKEY_Device_ContainerId: the endpoints of one device share it with the device.
constexpr PROPERTYKEY kContainerId = {{0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}}, 2};

std::wstring Upper(std::wstring s)
{
    std::ranges::transform(s, s.begin(), [](wchar_t ch) { return wchar_t(std::towupper(ch)); });
    return s;
}

// The filters Windows' Bluetooth audio drivers make (BTHENUM: A2DP, BTHHFENUM: hands-free, BTHLE*: LE audio).
bool IsBluetoothFilter(const std::wstring& id) { return Upper(id).find(L"BTH") != std::wstring::npos; }

std::wstring ReadText(IPropertyStore* store, const PROPERTYKEY& key)
{
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring out;
    if (SUCCEEDED(store->GetValue(key, &v))) {
        if (v.vt == VT_LPWSTR && v.pwszVal)
            out = v.pwszVal;
        else if (v.vt == VT_CLSID && v.puuid)
            out = BluetoothContainerText(*v.puuid);
    }
    PropVariantClear(&v);
    return out;
}

struct Filter {
    BluetoothAudioEndpoint endpoint;
    std::wstring id; // the filter's device id
};

std::vector<Filter> Filters(IMMDeviceEnumerator* devices)
{
    std::vector<Filter> out;
    winrt::com_ptr<IMMDeviceCollection> all;
    UINT n = 0;
    if (FAILED(devices->EnumAudioEndpoints(eAll, DEVICE_STATE_ACTIVE | DEVICE_STATE_UNPLUGGED, all.put())) || FAILED(all->GetCount(&n)))
        return out;
    for (UINT i = 0; i < n; ++i) {
        winrt::com_ptr<IMMDevice> endpoint;
        winrt::com_ptr<IDeviceTopology> topology;
        winrt::com_ptr<IConnector> connector;
        LPWSTR filter = nullptr;
        if (FAILED(all->Item(i, endpoint.put())) || FAILED(endpoint->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, topology.put_void())) ||
            FAILED(topology->GetConnector(0, connector.put())) || FAILED(connector->GetDeviceIdConnectedTo(&filter)) || !filter)
            continue;
        Filter f;
        f.id = filter;
        CoTaskMemFree(filter);
        if (!IsBluetoothFilter(f.id))
            continue;
        winrt::com_ptr<IPropertyStore> store;
        if (SUCCEEDED(endpoint->OpenPropertyStore(STGM_READ, store.put()))) {
            f.endpoint.container = ReadText(store.get(), kContainerId);
            f.endpoint.name = ReadText(store.get(), PKEY_DeviceInterface_FriendlyName);
        }
        out.push_back(std::move(f));
    }
    return out;
}

winrt::com_ptr<IMMDeviceEnumerator> Devices()
{
    winrt::com_ptr<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(devices.put()))))
        return nullptr;
    return devices;
}

} // namespace

std::wstring BluetoothContainerText(const GUID& id)
{
    wchar_t text[40] = {};
    return StringFromGUID2(id, text, 40) ? Upper(text) : std::wstring();
}

bool BluetoothAudioMatches(const BluetoothAudioEndpoint& endpoint, const std::wstring& container, const std::wstring& name)
{
    if (!container.empty() && !endpoint.container.empty())
        return Upper(endpoint.container) == Upper(container);
    // No container to go by: the interface is named after the device ("WH-1000XM4", "WH-1000XM4 Hands-Free").
    return !name.empty() && Upper(endpoint.name).starts_with(Upper(name));
}

std::vector<BluetoothAudioEndpoint> ListBluetoothAudio()
{
    std::vector<BluetoothAudioEndpoint> out;
    if (winrt::com_ptr<IMMDeviceEnumerator> devices = Devices())
        for (Filter& f : Filters(devices.get()))
            out.push_back(std::move(f.endpoint));
    return out;
}

bool ConnectBluetoothAudio(const std::wstring& container, const std::wstring& name, bool connect)
{
    winrt::com_ptr<IMMDeviceEnumerator> devices = Devices();
    if (!devices)
        return false;
    bool any = false;
    std::vector<std::wstring> done;
    for (const Filter& f : Filters(devices.get())) {
        if (!BluetoothAudioMatches(f.endpoint, container, name) || std::ranges::find(done, f.id) != done.end())
            continue;
        done.push_back(f.id);
        winrt::com_ptr<IMMDevice> filter;
        winrt::com_ptr<IKsControl> control;
        if (FAILED(devices->GetDevice(f.id.c_str(), filter.put())) || FAILED(filter->Activate(__uuidof(IKsControl), CLSCTX_ALL, nullptr, control.put_void())))
            continue;
        KSPROPERTY p{};
        p.Set = kBtAudioSet;
        p.Id = connect ? kOneShotReconnect : kOneShotDisconnect;
        p.Flags = KSPROPERTY_TYPE_GET;
        ULONG returned = 0;
        const HRESULT hr = control->KsProperty(&p, sizeof(p), nullptr, 0, &returned);
        if (SUCCEEDED(hr))
            any = true;
        else
            Log(L"bluetooth: %s an audio filter failed (0x%08X)", connect ? L"connecting" : L"disconnecting", unsigned(hr));
    }
    Log(L"bluetooth: %s audio device: %s", connect ? L"connect" : L"disconnect", any ? L"asked" : L"no filter answered");
    return any;
}

} // namespace atrium
