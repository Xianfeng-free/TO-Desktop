// Separate filtered desktop Shell view for active groups.
#pragma once

#include <windows.h>

#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace to {

class DesktopFence {
public:
    DesktopFence();
    ~DesktopFence();
    DesktopFence(const DesktopFence&) = delete;
    DesktopFence& operator=(const DesktopFence&) = delete;
    void SetPlan(std::vector<std::wstring> paths);

private:
    void Run();
    std::mutex mu_;
    std::vector<std::wstring> plan_;
    bool stop_ = false;
    HANDLE wake_ = nullptr;
    std::thread thread_;
};

} // namespace to
