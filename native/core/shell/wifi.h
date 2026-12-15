// Wi-Fi through the native WLAN API (wlanapi): the current connection and its
// signal, the networks in range, joining one (with its saved profile, or a new
// profile for an open network or one with a password), disconnecting and
// forgetting. Networks that sign in with an account (802.1X) are left to the
// system's network list. Calls block (scanning takes seconds): call them from a
// worker thread.
#pragma once

#include <windows.h>

#include <string>
#include <vector>

namespace atrium {

struct WifiState {
    bool adapter = false;   // a Wi-Fi interface exists
    bool connected = false;
    std::wstring ssid;
    int signal = 0;         // 0..100
};

struct WifiConnection {
    GUID interfaceGuid{};
    std::wstring ssid;
    int signal = -1;        // 0..100, or -1 unknown
};

struct WifiNetwork {
    std::wstring ssid;
    std::wstring profile;   // saved profile name; empty: none
    int signal = 0;         // 0..100
    bool secured = false;
    bool connected = false;
    GUID interfaceGuid{};
    int auth = 0;          // DOT11_AUTH_ALGORITHM as in range (0: unknown)
    int cipher = 0;        // DOT11_CIPHER_ALGORITHM
    std::string ssidBytes; // the SSID as broadcast: a new profile names it so
};

// How a network is joined: with its saved profile, open, with a password, or only through
// Windows' own list (an account to sign in with, or a security Atrium does not write).
enum class WifiJoin { Saved, Open, Password, System };
WifiJoin WifiJoinKind(const WifiNetwork& n);
// Whether `key` can be the network's password (WPA: 8 to 63 characters or 64 hex digits; WEP: 5 or 13
// characters, 10 or 26 hex digits).
bool WifiKeyValid(const WifiNetwork& n, const std::wstring& key);
// The WLAN profile (XML) that joins `n`, named `name`, with `key` (none for an open network); empty
// when Atrium cannot write one.
std::wstring WifiProfileXml(const WifiNetwork& n, const std::wstring& name, const std::wstring& key, bool autoConnect);

enum class WifiJoinResult { Connected, BadKey, Failed, Canceled };

enum class WifiListStatus { Ok, NoAdapter, AccessDenied, Error };

struct WifiListResult {
    WifiListStatus status = WifiListStatus::Ok;
    bool listAccessDenied = false;
    std::vector<WifiNetwork> networks;
};

struct WifiListSummary {
    WifiListStatus status = WifiListStatus::Ok;
    bool listAccessDenied = false;
};

WifiState QueryWifi();
std::vector<WifiConnection> QueryConnectedWifi();
bool QueryWifiRadioState(bool& present, bool& on);
bool SetWifiRadioState(bool on);
std::wstring ResolveWifiSsid(std::wstring ssid, bool hasProfile, const wchar_t* profileName);
std::vector<WifiNetwork> MergeWifiNetworks(std::vector<WifiNetwork> networks);
WifiListStatus ClassifyWifiListStatus(int interfaceCount, bool anySuccess, bool anyAccessDenied, DWORD enumError = ERROR_SUCCESS);
WifiListSummary ClassifyWifiListRead(int interfaceCount, bool anyConnOk, bool anyListOk, bool anyAccessDenied, bool anyListDenied,
                                     DWORD enumError = ERROR_SUCCESS);
// Networks in range across all adapters, strongest first, one entry per SSID.
WifiListResult ListWifi(bool rescan, HANDLE stopEvent = nullptr);
bool ConnectWifi(const WifiNetwork& network);
// Joins `n` and waits (at most 25 s, or until `stopEvent`) for Windows' answer: with its saved profile,
// or, given a key (or for an open network), with a profile written for it first. A profile written
// here that did not connect is removed again.
WifiJoinResult JoinWifi(const WifiNetwork& n, const std::wstring& key, bool autoConnect, HANDLE stopEvent = nullptr);
bool DisconnectWifi(const GUID* interfaceGuid = nullptr);
// Removes the saved profile (Windows disconnects if it is in use).
bool ForgetWifi(const WifiNetwork& n);

} // namespace atrium
