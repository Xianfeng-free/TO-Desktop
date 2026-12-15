#include "shell/radios.h"

#include "log.h"
#include "shell/bluetooth_audio.h"
#include "shell/monitor_brightness.h"
#include "shell/wifi.h"

#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Devices.Radios.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <algorithm>

namespace atrium {

using namespace winrt;
using namespace winrt::Windows::Devices;

namespace {

constexpr wchar_t kContainerProperty[] = L"System.Devices.Aep.ContainerId";

BluetoothKind KindOf(const Bluetooth::BluetoothDevice& dev) { return BluetoothKindOfClass(dev.ClassOfDevice().RawValue()); }
BluetoothKind KindOf(const Bluetooth::BluetoothLEDevice& dev) { return BluetoothKindOfAppearance(dev.Appearance().RawValue()); }

template<typename DeviceT> void CollectBluetoothDevices(bool lowEnergy, std::vector<BluetoothDevice>& raw)
{
    const auto properties = winrt::single_threaded_vector<winrt::hstring>({kContainerProperty});
    for (const auto& d : Enumeration::DeviceInformation::FindAllAsync(DeviceT::GetDeviceSelectorFromPairingState(true), properties).get()) {
        BluetoothDevice b;
        b.name = std::wstring(d.Name());
        b.lowEnergy = lowEnergy;
        const winrt::Windows::Foundation::IInspectable read = d.Properties().TryLookup(kContainerProperty);
        const auto container = read.try_as<winrt::Windows::Foundation::IReference<winrt::guid>>();
        if (container) {
            const winrt::guid value = container.Value();
            b.container = BluetoothContainerText(reinterpret_cast<const GUID&>(value));
        }
        try {
            if (auto dev = DeviceT::FromIdAsync(d.Id()).get()) {
                b.connected = dev.ConnectionStatus() == Bluetooth::BluetoothConnectionStatus::Connected;
                b.kind = KindOf(dev);
            }
        } catch (const winrt::hresult_error& error) {
            Log(L"radios: reading %s Bluetooth device state failed (0x%08X)", lowEnergy ? L"LE" : L"classic", unsigned(error.code()));
        }
        raw.push_back(std::move(b));
    }
}

// Which devices have audio endpoints, and the batteries of the connected ones.
void AddAudioAndBatteries(std::vector<BluetoothDevice>& devices)
{
    const std::vector<BluetoothAudioEndpoint> audio = ListBluetoothAudio();
    const std::vector<BluetoothBattery> batteries = ReadBluetoothBatteries();
    for (BluetoothDevice& d : devices) {
        d.audio = std::ranges::any_of(audio, [&](const BluetoothAudioEndpoint& e) { return BluetoothAudioMatches(e, d.container, d.name); });
        if (d.audio && d.kind == BluetoothKind::Other)
            d.kind = BluetoothKind::Headset;
        const auto battery = std::ranges::find_if(batteries, [&](const BluetoothBattery& b) { return b.name == d.name; });
        if (d.connected && battery != batteries.end())
            d.battery = battery->percent;
    }
}

} // namespace

RadioState QueryRadios()
{
    RadioState s;
    try {
        for (const Radios::Radio& r : Radios::Radio::GetRadiosAsync().get()) {
            const bool on = r.State() == Radios::RadioState::On;
            if (r.Kind() == Radios::RadioKind::WiFi) {
                s.wifiPresent = true;
                s.wifiOn = s.wifiOn || on;
            } else if (r.Kind() == Radios::RadioKind::Bluetooth) {
                s.btPresent = true;
                s.btOn = s.btOn || on;
            }
        }
    } catch (const winrt::hresult_error& error) {
        Log(L"radios: reading the radios failed (0x%08X)", unsigned(error.code()));
    }
    if (!s.wifiPresent)
        QueryWifiRadioState(s.wifiPresent, s.wifiOn);
    return s;
}

bool SetRadio(bool bluetooth, bool on)
{
    bool allowed = false;
    bool ok = false;
    try {
        allowed = Radios::Radio::RequestAccessAsync().get() == Radios::RadioAccessStatus::Allowed;
        if (allowed) {
            for (const Radios::Radio& r : Radios::Radio::GetRadiosAsync().get())
                if (r.Kind() == (bluetooth ? Radios::RadioKind::Bluetooth : Radios::RadioKind::WiFi))
                    ok = r.SetStateAsync(on ? Radios::RadioState::On : Radios::RadioState::Off).get() == Radios::RadioAccessStatus::Allowed || ok;
        }
    } catch (const winrt::hresult_error& error) {
        Log(L"radios: switching the radio failed (0x%08X)", unsigned(error.code()));
        if (!bluetooth && SetWifiRadioState(on)) {
            Log(L"radios: Wi-Fi %s via WLAN fallback", on ? L"on" : L"off");
            return true;
        }
        return false;
    }
    if (!bluetooth && (!allowed || !ok)) {
        if (SetWifiRadioState(on)) {
            Log(L"radios: Wi-Fi %s via WLAN fallback", on ? L"on" : L"off");
            return true;
        }
    }
    if (!allowed) {
        Log(L"radios: access to the radios was refused");
        return false;
    }
    Log(L"radios: %s %s %s", bluetooth ? L"Bluetooth" : L"Wi-Fi", on ? L"on" : L"off", ok ? L"done" : L"refused");
    return ok;
}

std::vector<BluetoothDevice> ListBluetooth()
{
    std::vector<BluetoothDevice> raw;
    try {
        // Classic devices (headsets, keyboards, phones), then Bluetooth LE.
        CollectBluetoothDevices<Bluetooth::BluetoothDevice>(false, raw);
        CollectBluetoothDevices<Bluetooth::BluetoothLEDevice>(true, raw);
    } catch (const winrt::hresult_error& error) {
        Log(L"radios: listing Bluetooth devices failed (0x%08X)", unsigned(error.code()));
    }
    std::vector<BluetoothDevice> out;
    for (const BluetoothDevice& b : raw) {
        if (b.name.empty())
            continue;
        auto it = std::ranges::find_if(out, [&](const BluetoothDevice& existing) { return existing.name == b.name; });
        if (it == out.end()) {
            out.push_back(b);
            continue;
        }
        it->connected |= b.connected;
        if (it->container.empty())
            it->container = b.container;
        if (it->kind == BluetoothKind::Other)
            it->kind = b.kind;
    }
    try {
        AddAudioAndBatteries(out);
    } catch (const winrt::hresult_error& error) {
        Log(L"radios: reading Bluetooth audio failed (0x%08X)", unsigned(error.code()));
    }
    std::ranges::stable_sort(out, [](const BluetoothDevice& a, const BluetoothDevice& b) { return a.connected > b.connected; });
    return out;
}

BluetoothKind BluetoothKindOfClass(uint32_t classOfDevice)
{
    const uint32_t major = (classOfDevice >> 8) & 0x1F, minor = (classOfDevice >> 2) & 0x3F;
    switch (major) {
    case 2: return BluetoothKind::Phone;
    case 4: return BluetoothKind::Headset; // audio / video
    case 5: { // peripheral: keyboard or pointing device in the minor class's top bits, a gamepad in the rest
        const uint32_t input = minor >> 4, type = minor & 0x0F;
        if (input == 2)
            return BluetoothKind::Mouse;
        if (input != 0)
            return BluetoothKind::Keyboard;
        if (type == 1 || type == 2)
            return BluetoothKind::Gamepad;
        return type == 5 ? BluetoothKind::Pen : BluetoothKind::Other; // digitizer tablet
    }
    default: return BluetoothKind::Other;
    }
}

BluetoothKind BluetoothKindOfAppearance(uint16_t appearance)
{
    const uint16_t category = appearance >> 6, sub = appearance & 0x3F;
    if (category == 0x01)
        return BluetoothKind::Phone;
    if (category == 0x0F) { // human interface device
        switch (sub) {
        case 1: return BluetoothKind::Keyboard;
        case 2: return BluetoothKind::Mouse;
        case 3:
        case 4: return BluetoothKind::Gamepad;
        case 7: return BluetoothKind::Pen;
        default: return BluetoothKind::Other;
        }
    }
    return category == 0x21 || category == 0x25 ? BluetoothKind::Headset : BluetoothKind::Other; // audio sink, wearable audio
}

int GetBrightness() { return AggregateBrightness(QueryDisplayBrightnesses()); }

bool SetBrightness(int percent)
{
    std::vector<DisplayBrightness> targets = QueryCachedDisplayBrightnesses();
    if (SetAllDisplaysBrightness(targets, percent)) {
        UpdateCachedDisplayBrightness(percent);
        return true;
    }
    if (std::ranges::any_of(targets, [](const DisplayBrightness& d) { return d.brightness >= 0; })) {
        InvalidateDisplayBrightnessCache();
        targets = QueryCachedDisplayBrightnesses(true);
        if (SetAllDisplaysBrightness(targets, percent)) {
            UpdateCachedDisplayBrightness(percent);
            return true;
        }
    }
    return false;
}

} // namespace atrium
