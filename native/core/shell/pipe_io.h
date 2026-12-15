// Overlapped named-pipe connection, message framing, and disconnect helpers.
#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

namespace atrium {

struct PipeDisconnectGuard {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    explicit PipeDisconnectGuard(HANDLE p) : pipe(p) {}
    ~PipeDisconnectGuard()
    {
        if (pipe != INVALID_HANDLE_VALUE && pipe != nullptr)
            DisconnectNamedPipe(pipe);
    }
    PipeDisconnectGuard(const PipeDisconnectGuard&) = delete;
    PipeDisconnectGuard& operator=(const PipeDisconnectGuard&) = delete;
};

enum class PipeConnectResult {
    Connected,
    ClientClosedEarly, // ERROR_NO_DATA: DisconnectNamedPipe already called inside helper; reuse same pipe handle
    Cancelled,         // quitEvent signaled
    Error,             // fatal pipe error; caller should close & recreate
};

bool WaitPipeOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, DWORD& bytesOut, DWORD& errorOut,
                        bool* completedBeforeCancelOut = nullptr);
PipeConnectResult ConnectPipeOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD* lastErrorOut = nullptr);
bool ReadPipeMessageOverlappedTimed(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, DWORD chunkBytes, size_t maxBytes, std::string& messageOut,
                                    bool& disconnectedOut, DWORD* lastErrorOut = nullptr);
bool WritePipeMessageOverlappedTimed(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, size_t maxBytes, const std::string& message,
                                     bool* writeMayHaveSentOut = nullptr, DWORD* lastErrorOut = nullptr);
void DrainPipeClientOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs);

} // namespace atrium
