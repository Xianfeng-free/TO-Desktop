#include "shell/wifi.h"

#include "log.h"

#include <windows.h>
#include <wlanapi.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <cwctype>
#include <map>
#include <memory>
#include <optional>

namespace atrium {

namespace {

// One client handle per call; the API is cheap to open and this keeps every
// function usable from any thread.
class Wlan {
public:
    Wlan()
    {
        DWORD version = 0;
        openError_ = WlanOpenHandle(2, nullptr, &version, &handle_);
        if (openError_ != ERROR_SUCCESS)
            handle_ = nullptr;
    }
    ~Wlan()
    {
        if (list_)
            WlanFreeMemory(list_);
        if (handle_)
            WlanCloseHandle(handle_, nullptr);
    }
    Wlan(const Wlan&) = delete;
    Wlan& operator=(const Wlan&) = delete;
    HANDLE Handle() const { return handle_; }
    DWORD EnumInterfaces(std::vector<GUID>& out)
    {
        if (!handle_)
            return openError_;
        if (DWORD r = list_ ? ERROR_SUCCESS : WlanEnumInterfaces(handle_, nullptr, &list_); r != ERROR_SUCCESS)
            return r;
        for (DWORD i = 0; list_ && i < list_->dwNumberOfItems; ++i)
            out.push_back(list_->InterfaceInfo[i].InterfaceGuid);
        return ERROR_SUCCESS;
    }
    const WLAN_INTERFACE_INFO_LIST* InterfaceList()
    {
        if (!handle_)
            return nullptr;
        if (!list_ && WlanEnumInterfaces(handle_, nullptr, &list_) != ERROR_SUCCESS)
            return nullptr;
        return list_;
    }
    // The connected Wi-Fi interface, or the first if none is connected.
    const GUID* Interface()
    {
        if (!handle_)
            return nullptr;
        if (!list_ && WlanEnumInterfaces(handle_, nullptr, &list_) != ERROR_SUCCESS)
            return nullptr;
        if (!list_ || !list_->dwNumberOfItems)
            return nullptr;
        for (DWORD i = 0; i < list_->dwNumberOfItems; ++i)
            if (list_->InterfaceInfo[i].isState == wlan_interface_state_connected)
                return &list_->InterfaceInfo[i].InterfaceGuid;
        return &list_->InterfaceInfo[0].InterfaceGuid;
    }

private:
    HANDLE handle_ = nullptr;
    DWORD openError_ = ERROR_SUCCESS;
    WLAN_INTERFACE_INFO_LIST* list_ = nullptr;
};

std::string SsidBytes(const DOT11_SSID& s) { return {reinterpret_cast<const char*>(s.ucSSID), std::min<ULONG>(s.uSSIDLength, DOT11_SSID_MAX_LENGTH)}; }

std::wstring Ssid(const DOT11_SSID& s)
{
    const std::string bytes = SsidBytes(s);
    // SSIDs are bytes; nearly always UTF-8.
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()), nullptr, 0);
    UINT cp = n > 0 ? CP_UTF8 : CP_ACP;
    n = MultiByteToWideChar(cp, 0, bytes.data(), int(bytes.size()), nullptr, 0);
    std::wstring out(size_t(std::max(n, 0)), L'\0');
    MultiByteToWideChar(cp, 0, bytes.data(), int(bytes.size()), out.data(), n);
    return out;
}

} // namespace

std::wstring ResolveWifiSsid(std::wstring ssid, bool hasProfile, const wchar_t* profileName)
{
    if (ssid.empty() && hasProfile && profileName && profileName[0] != L'\0')
        return profileName;
    return ssid;
}

WifiState QueryWifi()
{
    WifiState s;
    Wlan w;
    const GUID* itf = w.Interface();
    if (!itf)
        return s;
    s.adapter = true;
    DWORD size = 0;
    WLAN_CONNECTION_ATTRIBUTES* conn = nullptr;
    if (WlanQueryInterface(w.Handle(), itf, wlan_intf_opcode_current_connection, nullptr, &size, reinterpret_cast<void**>(&conn), nullptr) == ERROR_SUCCESS &&
        conn) {
        if (conn->isState == wlan_interface_state_connected) {
            s.connected = true;
            s.ssid = ResolveWifiSsid(Ssid(conn->wlanAssociationAttributes.dot11Ssid), true, conn->strProfileName);
            s.signal = int(conn->wlanAssociationAttributes.wlanSignalQuality);
        }
        WlanFreeMemory(conn);
    }
    return s;
}

std::vector<WifiConnection> QueryConnectedWifi()
{
    std::vector<WifiConnection> out;
    Wlan w;
    const WLAN_INTERFACE_INFO_LIST* list = w.InterfaceList();
    for (DWORD i = 0; list && i < list->dwNumberOfItems; ++i) {
        const GUID& g = list->InterfaceInfo[i].InterfaceGuid;
        DWORD sz = 0;
        WLAN_CONNECTION_ATTRIBUTES* c = nullptr;
        if (list->InterfaceInfo[i].isState != wlan_interface_state_connected ||
            WlanQueryInterface(w.Handle(), &g, wlan_intf_opcode_current_connection, nullptr, &sz, reinterpret_cast<void**>(&c), nullptr) != ERROR_SUCCESS || !c)
            continue;
        if (c->isState == wlan_interface_state_connected)
            out.push_back({g, ResolveWifiSsid(Ssid(c->wlanAssociationAttributes.dot11Ssid), true, c->strProfileName),
                           int(c->wlanAssociationAttributes.wlanSignalQuality)});
        WlanFreeMemory(c);
    }
    return out;
}

bool QueryWifiRadioState(bool& present, bool& on)
{
    present = false;
    on = false;
    Wlan w;
    const WLAN_INTERFACE_INFO_LIST* list = w.InterfaceList();
    if (!list)
        return false;
    present = list->dwNumberOfItems > 0;
    for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
        const WLAN_INTERFACE_INFO& info = list->InterfaceInfo[i];
        DWORD size = 0;
        WLAN_RADIO_STATE* rs = nullptr;
        bool itfOn = false;
        if (WlanQueryInterface(w.Handle(), &info.InterfaceGuid, wlan_intf_opcode_radio_state, nullptr, &size, reinterpret_cast<void**>(&rs), nullptr) ==
                ERROR_SUCCESS &&
            rs) {
            const DWORD phys = std::min<DWORD>(rs->dwNumberOfPhys, DWORD(std::size(rs->PhyRadioState)));
            for (DWORD p = 0; p < phys; ++p) {
                const WLAN_PHY_RADIO_STATE& phy = rs->PhyRadioState[p];
                if (phy.dot11HardwareRadioState == dot11_radio_state_on && phy.dot11SoftwareRadioState == dot11_radio_state_on) {
                    itfOn = true;
                    break;
                }
            }
            WlanFreeMemory(rs);
        } else {
            itfOn = info.isState != wlan_interface_state_not_ready;
        }
        on = on || itfOn;
    }
    return true;
}

bool SetWifiRadioState(bool on)
{
    Wlan w;
    const WLAN_INTERFACE_INFO_LIST* list = w.InterfaceList();
    if (!list || list->dwNumberOfItems == 0)
        return false;
    bool anyOk = false;
    for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
        const GUID& guid = list->InterfaceInfo[i].InterfaceGuid;
        std::vector<DWORD> phyIndices;
        DWORD size = 0;
        WLAN_RADIO_STATE* rs = nullptr;
        if (WlanQueryInterface(w.Handle(), &guid, wlan_intf_opcode_radio_state, nullptr, &size, reinterpret_cast<void**>(&rs), nullptr) == ERROR_SUCCESS &&
            rs) {
            const DWORD phys = std::min<DWORD>(rs->dwNumberOfPhys, DWORD(std::size(rs->PhyRadioState)));
            for (DWORD p = 0; p < phys; ++p)
                phyIndices.push_back(rs->PhyRadioState[p].dwPhyIndex);
            WlanFreeMemory(rs);
        }
        if (phyIndices.empty())
            phyIndices.push_back(0);
        for (DWORD phyIndex : phyIndices) {
            WLAN_PHY_RADIO_STATE phy{};
            phy.dwPhyIndex = phyIndex;
            phy.dot11SoftwareRadioState = on ? dot11_radio_state_on : dot11_radio_state_off;
            const DWORD sr = WlanSetInterface(w.Handle(), &guid, wlan_intf_opcode_radio_state, sizeof(phy), &phy, nullptr);
            if (sr == ERROR_SUCCESS)
                anyOk = true;
            else
                Log(L"wifi: WlanSetInterface radio state (%s, phy %lu) failed: %lu", on ? L"on" : L"off", phyIndex, sr);
        }
    }
    return anyOk;
}

std::vector<WifiNetwork> MergeWifiNetworks(std::vector<WifiNetwork> networks)
{
    std::map<std::wstring, WifiNetwork> bySsid;
    for (WifiNetwork& n : networks) {
        if (n.ssid.empty())
            continue;
        auto [it, inserted] = bySsid.emplace(n.ssid, n);
        if (inserted)
            continue;
        WifiNetwork& m = it->second;
        const int sig = std::max(m.signal, n.signal);
        const int auth = m.auth ? m.auth : n.auth, cipher = m.auth ? m.cipher : n.cipher;
        std::string bytes = m.ssidBytes.empty() ? n.ssidBytes : m.ssidBytes;
        if (n.connected && !m.connected) {
            m = std::move(n);
        } else if (n.connected == m.connected && m.profile.empty() && !n.profile.empty()) {
            n.ssid = m.ssid;
            m = std::move(n);
        } else {
            m.secured |= n.secured;
        }
        m.signal = sig;
        if (!m.auth)
            m.auth = auth, m.cipher = cipher;
        if (m.ssidBytes.empty())
            m.ssidBytes = std::move(bytes);
    }
    std::vector<WifiNetwork> out;
    out.reserve(bySsid.size());
    for (auto& [ssid, n] : bySsid)
        out.push_back(std::move(n));
    std::ranges::sort(out, [](const WifiNetwork& a, const WifiNetwork& b) { return a.connected != b.connected ? a.connected : a.signal > b.signal; });
    return out;
}

WifiListStatus ClassifyWifiListStatus(int interfaceCount, bool anySuccess, bool anyAccessDenied, DWORD enumError)
{
    if (enumError != ERROR_SUCCESS)
        return enumError == ERROR_ACCESS_DENIED ? WifiListStatus::AccessDenied : WifiListStatus::Error;
    if (interfaceCount <= 0)
        return WifiListStatus::NoAdapter;
    if (anySuccess)
        return WifiListStatus::Ok;
    return anyAccessDenied ? WifiListStatus::AccessDenied : WifiListStatus::Error;
}

WifiListSummary ClassifyWifiListRead(int interfaceCount, bool anyConnOk, bool anyListOk, bool anyAccessDenied, bool anyListDenied, DWORD enumError)
{
    WifiListSummary summary;
    summary.status = ClassifyWifiListStatus(interfaceCount, anyConnOk || anyListOk, anyAccessDenied || anyListDenied, enumError);
    summary.listAccessDenied = enumError == ERROR_SUCCESS && interfaceCount > 0 && !anyListOk && anyListDenied;
    return summary;
}

namespace {

struct InterfaceReadFlags {
    bool anyConnOk = false;
    bool anyListOk = false;
    bool anyAccessDenied = false;
    bool anyListDenied = false;
    DWORD lastErr = ERROR_SUCCESS;
};

struct ScanWaitState {
    HANDLE doneEvent = nullptr;
    std::vector<GUID> guids;
    std::unique_ptr<std::atomic<uint8_t>[]> done;
    ScanWaitState() = default;
    ScanWaitState(const ScanWaitState&) = delete;
    ScanWaitState& operator=(const ScanWaitState&) = delete;
    ~ScanWaitState()
    {
        if (doneEvent)
            CloseHandle(doneEvent);
    }
};

void WINAPI WifiScanNotifyCallback(PWLAN_NOTIFICATION_DATA data, PVOID ctx)
{
    if (!data || !ctx || data->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM)
        return;
    if (data->NotificationCode != wlan_notification_acm_scan_complete && data->NotificationCode != wlan_notification_acm_scan_fail &&
        data->NotificationCode != wlan_notification_acm_interface_removal)
        return;
    auto* state = static_cast<ScanWaitState*>(ctx);
    bool allDone = true;
    for (size_t i = 0; i < state->guids.size(); ++i) {
        if (IsEqualGUID(state->guids[i], data->InterfaceGuid))
            state->done[i].store(1, std::memory_order_release);
        if (state->done[i].load(std::memory_order_acquire) == 0)
            allDone = false;
    }
    if (allDone && state->doneEvent)
        SetEvent(state->doneEvent);
}

class WlanNotifyGuard {
public:
    WlanNotifyGuard(HANDLE wlan, WLAN_NOTIFICATION_CALLBACK callback, void* context) : wlan_(wlan)
    {
        if (!wlan_ || !context)
            return;
        DWORD prev = 0;
        const DWORD r = WlanRegisterNotification(wlan_, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, callback, context, nullptr, &prev);
        registered_ = (r == ERROR_SUCCESS);
    }
    ~WlanNotifyGuard()
    {
        // Synchronous unregister waits for any running callback before stack state is destroyed.
        if (registered_ && wlan_)
            WlanRegisterNotification(wlan_, WLAN_NOTIFICATION_SOURCE_NONE, TRUE, nullptr, nullptr, nullptr, nullptr);
    }
    WlanNotifyGuard(const WlanNotifyGuard&) = delete;
    WlanNotifyGuard& operator=(const WlanNotifyGuard&) = delete;
    bool Registered() const { return registered_; }

private:
    HANDLE wlan_ = nullptr;
    bool registered_ = false;
};

bool WaitForScanCompletion(HANDLE wlan, const std::vector<GUID>& itfs, HANDLE stopEvent, InterfaceReadFlags& flags, ScanWaitState& waitState)
{
    waitState.doneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    waitState.guids = itfs;
    waitState.done = std::make_unique<std::atomic<uint8_t>[]>(itfs.size());
    for (size_t i = 0; i < itfs.size(); ++i)
        waitState.done[i].store(0, std::memory_order_relaxed);
    WlanNotifyGuard notifyGuard(wlan, WifiScanNotifyCallback, waitState.doneEvent ? &waitState : nullptr);

    bool anyScanOk = false;
    for (size_t i = 0; i < itfs.size(); ++i) {
        if (const DWORD sr = WlanScan(wlan, &itfs[i], nullptr, nullptr, nullptr); sr == ERROR_SUCCESS) {
            anyScanOk = true;
        } else {
            waitState.done[i].store(1, std::memory_order_release);
            flags.lastErr = sr;
            if (sr == ERROR_ACCESS_DENIED)
                flags.anyAccessDenied = true;
        }
    }
    if (!anyScanOk)
        return false;
    if (notifyGuard.Registered() && waitState.doneEvent) {
        bool allDone = true;
        for (size_t i = 0; i < itfs.size(); ++i) {
            if (waitState.done[i].load(std::memory_order_acquire) == 0) {
                allDone = false;
                break;
            }
        }
        if (allDone)
            return false;
        HANDLE handles[2] = {waitState.doneEvent, stopEvent};
        const DWORD count = stopEvent ? 2u : 1u;
        const DWORD waitRes = WaitForMultipleObjects(count, handles, FALSE, 4500);
        return stopEvent && waitRes == WAIT_OBJECT_0 + 1;
    }
    HANDLE waitEvent = stopEvent ? stopEvent : CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const bool stopped = waitEvent && WaitForSingleObject(waitEvent, 3500) == WAIT_OBJECT_0;
    if (!stopEvent && waitEvent)
        CloseHandle(waitEvent);
    return stopped;
}

void ReadInterface(HANDLE h, const GUID& guid, std::vector<WifiNetwork>& raw, InterfaceReadFlags& flags)
{
    auto noteConn = [&](DWORD r) {
        flags.anyAccessDenied |= (r == ERROR_ACCESS_DENIED);
        flags.lastErr = r;
    };
    auto noteList = [&](DWORD r) {
        flags.anyListDenied |= (r == ERROR_ACCESS_DENIED);
        flags.lastErr = r;
    };
    DWORD size = 0;
    WLAN_CONNECTION_ATTRIBUTES* conn = nullptr;
    DWORD qr = WlanQueryInterface(h, &guid, wlan_intf_opcode_current_connection, nullptr, &size, reinterpret_cast<void**>(&conn), nullptr);
    if (qr == ERROR_SUCCESS && conn) {
        if (conn->isState == wlan_interface_state_connected) {
            std::wstring ssid = ResolveWifiSsid(Ssid(conn->wlanAssociationAttributes.dot11Ssid), true, conn->strProfileName);
            if (!ssid.empty()) {
                flags.anyConnOk = true;
                raw.push_back({std::move(ssid), conn->strProfileName, int(conn->wlanAssociationAttributes.wlanSignalQuality),
                               conn->wlanSecurityAttributes.bSecurityEnabled != FALSE, true, guid, int(conn->wlanSecurityAttributes.dot11AuthAlgorithm),
                               int(conn->wlanSecurityAttributes.dot11CipherAlgorithm), SsidBytes(conn->wlanAssociationAttributes.dot11Ssid)});
            }
        }
        WlanFreeMemory(conn);
    } else if (qr != ERROR_INVALID_STATE) {
        noteConn(qr);
    }
    WLAN_AVAILABLE_NETWORK_LIST* list = nullptr;
    DWORD lr = WlanGetAvailableNetworkList(h, &guid, WLAN_AVAILABLE_NETWORK_INCLUDE_ALL_MANUAL_HIDDEN_PROFILES, nullptr, &list);
    if (lr == ERROR_SUCCESS && list) {
        flags.anyListOk = true;
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
            const WLAN_AVAILABLE_NETWORK& a = list->Network[i];
            const bool hasProfile = (a.dwFlags & WLAN_AVAILABLE_NETWORK_HAS_PROFILE) != 0;
            if (std::wstring ssid = ResolveWifiSsid(Ssid(a.dot11Ssid), hasProfile, a.strProfileName); !ssid.empty())
                raw.push_back({std::move(ssid), hasProfile ? a.strProfileName : L"", int(a.wlanSignalQuality), a.bSecurityEnabled != FALSE,
                               (a.dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) != 0, guid, int(a.dot11DefaultAuthAlgorithm), int(a.dot11DefaultCipherAlgorithm),
                               SsidBytes(a.dot11Ssid)});
        }
        WlanFreeMemory(list);
    } else {
        noteList(lr);
    }
}

} // namespace

WifiListResult ListWifi(bool rescan, HANDLE stopEvent)
{
    WifiListResult result;
    if (stopEvent && WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0)
        return result;
    // Declared before `Wlan` so callback state outlives WlanCloseHandle even if unregister fails.
    ScanWaitState scanWaitState;
    Wlan w;
    std::vector<GUID> itfs;
    DWORD enumErr = w.EnumInterfaces(itfs);
    InterfaceReadFlags flags;
    flags.lastErr = enumErr;
    if (enumErr == ERROR_SUCCESS && !itfs.empty()) {
        if (rescan && WaitForScanCompletion(w.Handle(), itfs, stopEvent, flags, scanWaitState))
            return result;
        std::vector<WifiNetwork> raw;
        for (const GUID& guid : itfs)
            ReadInterface(w.Handle(), guid, raw, flags);
        result.networks = MergeWifiNetworks(std::move(raw));
    }
    const WifiListSummary summary =
        ClassifyWifiListRead(int(itfs.size()), flags.anyConnOk, flags.anyListOk, flags.anyAccessDenied, flags.anyListDenied, enumErr);
    result.status = summary.status;
    result.listAccessDenied = summary.listAccessDenied;
    DWORD logErr = result.status == WifiListStatus::Ok ? (result.listAccessDenied ? ERROR_ACCESS_DENIED : ERROR_SUCCESS) :
                                                         (result.status == WifiListStatus::AccessDenied ? ERROR_ACCESS_DENIED : flags.lastErr);
    static std::atomic<uint64_t> lastLogged{~uint64_t{0}};
    if (uint64_t key = (uint64_t(result.status) << 33) | (uint64_t(result.listAccessDenied ? 1 : 0) << 32) | uint64_t(logErr); lastLogged.exchange(key) != key)
        Log(L"wifi: list status=%d listDenied=%d err=%lu", int(result.status), result.listAccessDenied ? 1 : 0, logErr);
    return result;
}

bool ConnectWifi(const WifiNetwork& network)
{
    if (network.profile.empty())
        return false;
    Wlan w;
    const GUID* itf = !IsEqualGUID(network.interfaceGuid, GUID{}) ? &network.interfaceGuid : w.Interface();
    if (!itf)
        return false;
    WLAN_CONNECTION_PARAMETERS p{};
    p.wlanConnectionMode = wlan_connection_mode_profile;
    p.strProfile = network.profile.c_str();
    p.dot11BssType = dot11_BSS_type_any;
    DWORD r = WlanConnect(w.Handle(), itf, &p, nullptr);
    Log(L"wifi: connect to a saved network: %lu", r);
    return r == ERROR_SUCCESS;
}

bool DisconnectWifi(const GUID* interfaceGuid)
{
    Wlan w;
    const GUID* itf = interfaceGuid && !IsEqualGUID(*interfaceGuid, GUID{}) ? interfaceGuid : w.Interface();
    DWORD r = itf ? WlanDisconnect(w.Handle(), itf, nullptr) : ERROR_NOT_FOUND;
    Log(L"wifi: disconnect: %lu", r);
    return r == ERROR_SUCCESS;
}

namespace {

// What a profile says of a network's security; none for what Atrium does not write (802.1X and the like).
struct AuthSpec {
    const wchar_t* authentication;
    const wchar_t* encryption;
    bool key; // a password to enter
    bool wep;
};

constexpr int kAuthWpa3Sae = 9, kAuthOwe = 10; // DOT11_AUTH_ALGO_WPA3_SAE, DOT11_AUTH_ALGO_OWE (newer SDKs only)

std::optional<AuthSpec> AuthOf(const WifiNetwork& n)
{
    const bool tkip = n.cipher == DOT11_CIPHER_ALGO_TKIP;
    const bool wep = n.cipher == DOT11_CIPHER_ALGO_WEP || n.cipher == DOT11_CIPHER_ALGO_WEP40 || n.cipher == DOT11_CIPHER_ALGO_WEP104;
    switch (n.auth) {
    case DOT11_AUTH_ALGO_80211_OPEN: return wep ? AuthSpec{L"open", L"WEP", true, true} : AuthSpec{L"open", L"none", false, false};
    case DOT11_AUTH_ALGO_80211_SHARED_KEY: return AuthSpec{L"shared", L"WEP", true, true};
    case DOT11_AUTH_ALGO_WPA_PSK: return AuthSpec{L"WPAPSK", tkip ? L"TKIP" : L"AES", true, false};
    case DOT11_AUTH_ALGO_RSNA_PSK: return AuthSpec{L"WPA2PSK", tkip ? L"TKIP" : L"AES", true, false};
    case kAuthWpa3Sae: return AuthSpec{L"WPA3SAE", L"AES", true, false};
    case kAuthOwe: return AuthSpec{L"OWE", L"AES", false, false};
    default: return std::nullopt;
    }
}

bool AllHex(const std::wstring& s)
{
    return std::ranges::all_of(s, [](wchar_t ch) { return std::iswxdigit(ch) != 0; });
}
bool Printable(const std::wstring& s)
{
    return std::ranges::all_of(s, [](wchar_t ch) { return ch >= 0x20 && ch < 0x7F; });
}

std::wstring XmlText(const std::wstring& s)
{
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        switch (ch) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        case L'\'': out += L"&apos;"; break;
        default: out += ch; break;
        }
    }
    return out;
}

// Waiting for Windows' answer to one connection (the profile's).
struct JoinWait {
    HANDLE done = nullptr;
    std::wstring profile;
    std::atomic<DWORD> reason{0};
    std::atomic<bool> connected{false};
    JoinWait() = default;
    JoinWait(const JoinWait&) = delete;
    JoinWait& operator=(const JoinWait&) = delete;
    ~JoinWait()
    {
        if (done)
            CloseHandle(done);
    }
};

void WINAPI JoinNotifyCallback(PWLAN_NOTIFICATION_DATA data, PVOID ctx)
{
    if (!data || !ctx || data->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM)
        return;
    const DWORD code = data->NotificationCode;
    if ((code != wlan_notification_acm_connection_complete && code != wlan_notification_acm_connection_attempt_fail) || !data->pData ||
        data->dwDataSize < sizeof(WLAN_CONNECTION_NOTIFICATION_DATA))
        return;
    const auto* c = static_cast<const WLAN_CONNECTION_NOTIFICATION_DATA*>(data->pData);
    auto* wait = static_cast<JoinWait*>(ctx);
    if (_wcsicmp(c->strProfileName, wait->profile.c_str()) != 0)
        return;
    wait->reason.store(c->wlanReasonCode);
    wait->connected.store(code == wlan_notification_acm_connection_complete && c->wlanReasonCode == WLAN_REASON_CODE_SUCCESS);
    SetEvent(wait->done);
}

// Without notifications: whether the network is the one connected a few seconds on.
WifiJoinResult PollJoin(const std::wstring& ssid, HANDLE stopEvent)
{
    for (int i = 0; i < 20; ++i) {
        HANDLE pause = stopEvent ? stopEvent : GetCurrentProcess(); // the process: never signalled while it runs
        if (WaitForSingleObject(pause, 1000) == WAIT_OBJECT_0)
            return WifiJoinResult::Canceled;
        const std::vector<WifiConnection> now = QueryConnectedWifi();
        if (std::ranges::any_of(now, [&](const WifiConnection& c) { return c.ssid == ssid; }))
            return WifiJoinResult::Connected;
    }
    return WifiJoinResult::Failed;
}

WifiJoinResult WaitForJoin(JoinWait& wait, HANDLE stopEvent, bool needsKey)
{
    HANDLE handles[2] = {wait.done, stopEvent};
    const DWORD r = WaitForMultipleObjects(stopEvent ? 2u : 1u, handles, FALSE, 25000);
    if (stopEvent && r == WAIT_OBJECT_0 + 1)
        return WifiJoinResult::Canceled;
    if (r != WAIT_OBJECT_0) {
        Log(L"wifi: join timed out");
        return WifiJoinResult::Failed;
    }
    if (wait.connected.load())
        return WifiJoinResult::Connected;
    const DWORD reason = wait.reason.load();
    Log(L"wifi: join failed, reason 0x%lX", reason);
    // The security's own failures (the 4-way handshake, a key refused): the password is wrong.
    return needsKey && reason >= WLAN_REASON_CODE_MSMSEC_BASE && reason <= WLAN_REASON_CODE_MSMSEC_END ? WifiJoinResult::BadKey : WifiJoinResult::Failed;
}

} // namespace

WifiJoin WifiJoinKind(const WifiNetwork& n)
{
    if (!n.profile.empty())
        return WifiJoin::Saved;
    const std::optional<AuthSpec> spec = AuthOf(n);
    if (!spec || n.ssidBytes.empty())
        return WifiJoin::System;
    return spec->key ? WifiJoin::Password : WifiJoin::Open;
}

bool WifiKeyValid(const WifiNetwork& n, const std::wstring& key)
{
    const std::optional<AuthSpec> spec = AuthOf(n);
    if (!spec || !spec->key)
        return key.empty();
    if (spec->wep)
        return ((key.size() == 5 || key.size() == 13) && Printable(key)) || ((key.size() == 10 || key.size() == 26) && AllHex(key));
    return (key.size() >= 8 && key.size() <= 63 && Printable(key)) || (key.size() == 64 && AllHex(key));
}

std::wstring WifiProfileXml(const WifiNetwork& n, const std::wstring& name, const std::wstring& key, bool autoConnect)
{
    const std::optional<AuthSpec> spec = AuthOf(n);
    if (!spec || n.ssidBytes.empty() || name.empty() || (spec->key && !WifiKeyValid(n, key)))
        return {};
    std::wstring hex;
    for (const unsigned char ch : n.ssidBytes) {
        constexpr wchar_t kDigits[] = L"0123456789ABCDEF";
        hex += kDigits[ch >> 4];
        hex += kDigits[ch & 15];
    }
    std::wstring x = L"<?xml version=\"1.0\"?>\r\n<WLANProfile xmlns=\"http://www.microsoft.com/networking/WLAN/profile/v1\"><name>" + XmlText(name) +
                     L"</name><SSIDConfig><SSID><hex>" + hex + L"</hex><name>" + XmlText(n.ssid) +
                     L"</name></SSID></SSIDConfig><connectionType>ESS</connectionType><connectionMode>" + (autoConnect ? L"auto" : L"manual") +
                     L"</connectionMode><MSM><security><authEncryption><authentication>" + spec->authentication + L"</authentication><encryption>" +
                     spec->encryption + L"</encryption><useOneX>false</useOneX></authEncryption>";
    if (spec->key) {
        const bool raw = spec->wep || key.size() == 64;
        x += L"<sharedKey><keyType>" + std::wstring(raw ? L"networkKey" : L"passPhrase") + L"</keyType><protected>false</protected><keyMaterial>" +
             XmlText(key) + L"</keyMaterial></sharedKey>";
        if (spec->wep)
            x += L"<keyIndex>0</keyIndex>";
    }
    return x + L"</security></MSM></WLANProfile>";
}

WifiJoinResult JoinWifi(const WifiNetwork& n, const std::wstring& key, bool autoConnect, HANDLE stopEvent)
{
    // Declared before `Wlan` so callback state outlives WlanCloseHandle even if unregister fails.
    JoinWait wait;
    Wlan w;
    const GUID* itf = !IsEqualGUID(n.interfaceGuid, GUID{}) ? &n.interfaceGuid : w.Interface();
    if (!itf)
        return WifiJoinResult::Failed;
    const bool fresh = n.profile.empty();
    const std::wstring profile = fresh ? n.ssid : n.profile;
    if (fresh || !key.empty()) { // a new network, or a saved one's password changed
        const std::wstring xml = WifiProfileXml(n, profile, key, autoConnect);
        DWORD reason = 0;
        const DWORD r = xml.empty() ? DWORD(ERROR_NOT_SUPPORTED) : WlanSetProfile(w.Handle(), itf, 0, xml.c_str(), nullptr, TRUE, nullptr, &reason);
        if (r != ERROR_SUCCESS) {
            Log(L"wifi: writing a profile failed: %lu (reason 0x%lX)", r, reason);
            return WifiJoinResult::Failed;
        }
    }
    wait.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wait.profile = profile;
    const std::optional<AuthSpec> spec = AuthOf(n);
    WifiJoinResult result = WifiJoinResult::Failed;
    {
        WlanNotifyGuard guard(w.Handle(), JoinNotifyCallback, wait.done ? &wait : nullptr);
        WLAN_CONNECTION_PARAMETERS p{};
        p.wlanConnectionMode = wlan_connection_mode_profile;
        p.strProfile = profile.c_str();
        p.dot11BssType = dot11_BSS_type_any;
        const DWORD r = WlanConnect(w.Handle(), itf, &p, nullptr);
        Log(L"wifi: join (%s profile): %lu", fresh ? L"a new" : L"the saved", r);
        if (r == ERROR_SUCCESS)
            result = guard.Registered() ? WaitForJoin(wait, stopEvent, spec && spec->key) : PollJoin(n.ssid, stopEvent);
    }
    if (fresh && result != WifiJoinResult::Connected)
        WlanDeleteProfile(w.Handle(), itf, profile.c_str(), nullptr);
    return result;
}

bool ForgetWifi(const WifiNetwork& n)
{
    if (n.profile.empty())
        return false;
    Wlan w;
    const GUID* itf = !IsEqualGUID(n.interfaceGuid, GUID{}) ? &n.interfaceGuid : w.Interface();
    const DWORD r = itf ? WlanDeleteProfile(w.Handle(), itf, n.profile.c_str(), nullptr) : DWORD(ERROR_NOT_FOUND);
    Log(L"wifi: forget a saved network: %lu", r);
    return r == ERROR_SUCCESS;
}

} // namespace atrium
