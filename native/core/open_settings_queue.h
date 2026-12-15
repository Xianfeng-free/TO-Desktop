// Synchronized open-settings request queue and host-window message dispatcher.
#pragma once

#include "host_messages.h"

#include <windows.h>

#include <deque>
#include <mutex>
#include <string>

namespace atrium {

struct OpenSettingsRequest {
    bool quiet = false;
    std::wstring page;
};

class OpenSettingsQueue {
public:
    static constexpr size_t kMaxPending = 32;

    void Attach(HWND host)
    {
        std::lock_guard lock(mu_);
        host_ = host;
    }

    void DetachAndClear()
    {
        std::lock_guard lock(mu_);
        host_ = nullptr;
        pending_.clear();
    }

    bool Enqueue(const std::wstring& page)
    {
        std::lock_guard lock(mu_);
        if (!host_)
            return false;
        if (pending_.size() >= kMaxPending)
            pending_.pop_front();
        pending_.push_back(OpenSettingsRequest{!page.empty(), page});
        return PostMessageW(host_, WM_OPEN_SETTINGS_QUEUED, 0, 0) != FALSE;
    }

    std::deque<OpenSettingsRequest> TakeAll()
    {
        std::deque<OpenSettingsRequest> out;
        std::lock_guard lock(mu_);
        out.swap(pending_);
        return out;
    }

private:
    std::mutex mu_;
    HWND host_ = nullptr;
    std::deque<OpenSettingsRequest> pending_;
};

template<class OpenFn> bool DispatchOpenSettingsMessage(UINT msg, OpenSettingsQueue& queue, OpenFn&& open)
{
    if (msg == WM_OPEN_SETTINGS) {
        open(false, nullptr);
        return true;
    }
    if (msg == WM_OPEN_SETTINGS_QUEUED) {
        for (const OpenSettingsRequest& req : queue.TakeAll()) {
            const wchar_t* target = req.page.empty() ? nullptr : req.page.c_str();
            open(req.quiet, target);
        }
        return true;
    }
    return false;
}

} // namespace atrium
