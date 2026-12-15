// The control centre's Wi-Fi and Bluetooth pages at work: a network's row opens (as on Windows'
// quick settings) to join it, with its password when it has one, to disconnect or to forget it; an
// audio device's row connects or disconnects it (shell/bluetooth_audio), the rest open Settings.
#include "ui/control_center.h"

#include "localization.h"
#include "log.h"
#include "shell/bluetooth_audio.h"
#include "ui/control_layout.h"

#include <imm.h>

#include <algorithm>

namespace atrium {

namespace {

using control::kRowH;
constexpr size_t kKeyMax = 64; // a WPA key's longest (64 hex digits)
constexpr ULONGLONG kBluetoothPatience = 15000;

} // namespace

const WifiNetwork* ControlCenter::OpenNetwork() const
{
    if (wifiOpen_.empty())
        return nullptr;
    const auto it = std::ranges::find_if(networks_, [&](const WifiNetwork& n) { return n.ssid == wifiOpen_; });
    return it == networks_.end() ? nullptr : &*it;
}

// A new network with a password, or a saved one whose password Windows refused.
bool ControlCenter::WifiNeedsKey(const WifiNetwork& n) const
{
    return !n.connected && (WifiJoinKind(n) == WifiJoin::Password || (wifiAskKey_ && WifiJoinKind(n) == WifiJoin::Saved && n.secured));
}

float ControlCenter::WifiOpenH() const
{
    const WifiNetwork* n = OpenNetwork();
    if (!n)
        return 0;
    return kRowH + (WifiNeedsKey(*n) ? kRowH : 0) + (wifiError_.empty() ? 0 : 20);
}

bool ControlCenter::WantsKeys() const
{
    const WifiNetwork* n = OpenNetwork();
    return surface_.Visible() && page_ == Page::Wifi && n && WifiNeedsKey(*n) && wifiJoining_.empty();
}

void ControlCenter::Typing(bool on)
{
    if (on == typing_)
        return;
    typing_ = on;
    caretOn_ = true;
    const HWND h = surface_.Hwnd();
    if (!h)
        return;
    // A password goes in as typed: no input method composes it.
    ImmAssociateContextEx(h, nullptr, on ? 0 : IACE_DEFAULT);
    const UINT blink = GetCaretBlinkTime();
    if (on && blink != INFINITE)
        SetTimer(h, kCaretTimer, std::max(100u, blink), nullptr);
    else
        KillTimer(h, kCaretTimer);
}

// A row opens (and another closes); pressed again, it closes.
void ControlCenter::OpenWifiRow(const std::wstring& ssid)
{
    if (ssid == wifiOpen_) {
        wifiOpen_.clear();
    } else {
        wifiOpen_ = ssid;
        wifiAskKey_ = wifiKeyShown_ = false;
        wifiAuto_ = true;
        listReveal_[size_t(List::Wifi)] = true; // the open row in view
    }
    wifiKey_.clear();
    wifiError_.clear();
    Typing(WantsKeys());
    surface_.Invalidate();
}

void ControlCenter::Join()
{
    const WifiNetwork* n = OpenNetwork();
    if (!n || !wifiJoining_.empty() || n->connected)
        return;
    const bool key = WifiNeedsKey(*n);
    if (key && !WifiKeyValid(*n, wifiKey_)) {
        wifiError_ = Tr(L"This password does not fit this network");
        surface_.Invalidate();
        return;
    }
    wifiJoining_ = n->ssid;
    wifiError_.clear();
    Typing(false);
    wifiWorker_.Post({}, [this, net = *n, k = key ? wifiKey_ : std::wstring(), a = wifiAuto_] {
        const WifiJoinResult r = JoinWifi(net, k, a, stopEvent_);
        PostResult(WM_CC_JOINED, [&] { joinSlot_.emplace(net.ssid, r); });
    });
    surface_.Invalidate();
}

void ControlCenter::OnJoined()
{
    auto r = TakeResult(joinSlot_);
    if (!r)
        return;
    const auto& [ssid, result] = *r;
    if (ssid == wifiJoining_)
        wifiJoining_.clear();
    if (ssid == wifiOpen_) {
        if (result == WifiJoinResult::Connected) {
            wifiOpen_.clear(), wifiKey_.clear();
        } else if (result == WifiJoinResult::BadKey) {
            wifiAskKey_ = true;
            wifiError_ = Tr(L"The password is incorrect");
        } else if (result == WifiJoinResult::Failed) {
            wifiError_ = Tr(L"Couldn't connect to this network");
        }
    }
    Log(L"control: joined: %d", int(result));
    Typing(WantsKeys());
    if (!surface_.Visible())
        return;
    Scan(false);
    if (onChanged)
        onChanged();
    surface_.Invalidate();
}

bool ControlCenter::ActivateWifi(const std::wstring& id)
{
    if (id.starts_with(L"net:")) {
        const size_t i = size_t(std::stoul(id.substr(4)));
        if (i < networks_.size())
            OpenWifiRow(networks_[i].ssid);
        return true;
    }
    if (!id.starts_with(L"w:"))
        return false;
    const WifiNetwork* n = OpenNetwork();
    if (!n)
        return true;
    if (id == L"w:join") {
        Join();
    } else if (id == L"w:cancel") {
        OpenWifiRow(wifiOpen_);
    } else if (id == L"w:auto") {
        wifiAuto_ = !wifiAuto_;
    } else if (id == L"w:show") {
        wifiKeyShown_ = !wifiKeyShown_;
    } else if (id == L"w:disconnect") {
        WifiOp(*n, false, 1500);
        OpenWifiRow(wifiOpen_);
    } else if (id == L"w:forget") {
        wifiWorker_.Post({}, [this, net = *n] {
            ForgetWifi(net);
            PostResult(WM_CC_JOINED, [&] { joinSlot_.emplace(net.ssid, WifiJoinResult::Canceled); }); // read the list again
        });
        OpenWifiRow(wifiOpen_);
    } else if (id == L"w:system") { // an account to sign in with: Windows' own list
        Close();
        OpenUri(L"ms-availablenetworks:");
        return true;
    }
    surface_.Invalidate();
    return true;
}

void ControlCenter::PasteKey()
{
    if (!OpenClipboard(surface_.Hwnd()))
        return;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto* text = static_cast<const wchar_t*>(GlobalLock(h))) {
            std::wstring line = text;
            GlobalUnlock(h);
            line = line.substr(0, line.find_first_of(L"\r\n"));
            wifiKey_ = (wifiKey_ + line).substr(0, kKeyMax);
        }
    }
    CloseClipboard();
}

// Esc closes the open row, then the page; while a password is typed the keys are the field's.
bool ControlCenter::HandleKey(UINT m, WPARAM w)
{
    if (m == WM_KEYDOWN) {
        if (w == VK_ESCAPE && page_ == Page::Wifi && !wifiOpen_.empty()) {
            OpenWifiRow(wifiOpen_);
            return true;
        }
        if (typing_ && w == VK_BACK)
            return true; // WM_CHAR follows
        if (w == VK_ESCAPE || (w == VK_BACK && page_ != Page::Main))
            return (page_ != Page::Main && !alone_ ? ShowPage(Page::Main) : Close()), true;
        return false;
    }
    if (!typing_)
        return false;
    const auto ch = wchar_t(w);
    if (ch == L'\r')
        Join();
    else if (ch == L'\b' && !wifiKey_.empty())
        wifiKey_.pop_back();
    else if (ch == 0x7F) // Ctrl+Backspace
        wifiKey_.clear();
    else if (ch == 0x16) // Ctrl+V
        PasteKey();
    else if (ch >= 0x20 && wifiKey_.size() < kKeyMax)
        wifiKey_ += ch;
    caretOn_ = true;
    surface_.Invalidate();
    return true;
}

void ControlCenter::ToggleBluetooth(size_t index)
{
    const BluetoothDevice d = devices_[index];
    if (btBusy_.contains(d.name))
        return;
    btBusy_[d.name] = {!d.connected, GetTickCount64()};
    btFailed_.clear();
    slowWorker_.Post({}, [this, d] {
        const bool answered = ConnectBluetoothAudio(d.container, d.name, !d.connected);
        PostResult(WM_CC_BT_DONE, [&] { btDone_.emplace_back(d.name, answered); });
    });
    surface_.Invalidate();
}

void ControlCenter::OnBluetoothDone()
{
    for (const auto& [name, answered] : TakeResult(btDone_))
        if (!answered) {
            btBusy_.erase(name);
            btFailed_ = name;
        }
    if (!surface_.Visible())
        return;
    ReadRadios(true);
    SetTimer(surface_.Hwnd(), kRadioRefreshTimer, 1500, nullptr);
    surface_.Invalidate();
}

void ControlCenter::SettleBluetooth()
{
    const ULONGLONG now = GetTickCount64();
    for (auto it = btBusy_.begin(); it != btBusy_.end();) {
        const auto d = std::ranges::find_if(devices_, [&](const BluetoothDevice& x) { return x.name == it->first; });
        const bool there = d != devices_.end() && d->connected == it->second.first;
        if (!there && now - it->second.second <= kBluetoothPatience) {
            ++it;
            continue;
        }
        if (!there)
            btFailed_ = it->first;
        it = btBusy_.erase(it);
    }
}

} // namespace atrium
