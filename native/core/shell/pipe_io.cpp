#include "shell/pipe_io.h"

namespace atrium {

namespace {

void ResetOverlapped(OVERLAPPED& ov)
{
    HANDLE ev = ov.hEvent;
    ov = {};
    ov.hEvent = ev;
    if (ev)
        ResetEvent(ev);
}

DWORD RemainingTimeout(ULONGLONG deadline, DWORD totalTimeoutMs)
{
    if (totalTimeoutMs == INFINITE)
        return INFINITE;
    const ULONGLONG now = GetTickCount64();
    return now >= deadline ? 0 : static_cast<DWORD>(deadline - now);
}

bool IsDisconnectError(DWORD err) { return err == ERROR_BROKEN_PIPE || err == ERROR_PIPE_NOT_CONNECTED || err == ERROR_NO_DATA; }

bool ReadPipeChunkOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD remainingMs, std::string& buffer, DWORD& bytesOut, DWORD& errorOut,
                             bool& disconnectedOut)
{
    ResetOverlapped(ov);
    bytesOut = 0;
    if (ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &ov)) {
        errorOut = GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) ? ERROR_SUCCESS : GetLastError();
    } else {
        errorOut = GetLastError();
        if (errorOut == ERROR_IO_PENDING) {
            const bool ok = WaitPipeOverlapped(pipe, ov, quitEvent, remainingMs, bytesOut, errorOut);
            disconnectedOut = !ok && IsDisconnectError(errorOut);
            return ok;
        }
        if (errorOut == ERROR_MORE_DATA)
            errorOut = GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) ? ERROR_SUCCESS : GetLastError();
    }
    const bool ok = (errorOut == ERROR_SUCCESS || errorOut == ERROR_MORE_DATA);
    disconnectedOut = !ok && IsDisconnectError(errorOut);
    return ok;
}

} // namespace

bool WaitPipeOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, DWORD& bytesOut, DWORD& errorOut, bool* completedBeforeCancelOut)
{
    if (completedBeforeCancelOut)
        *completedBeforeCancelOut = false;
    HANDLE handles[2] = {ov.hEvent, quitEvent};
    const DWORD count = quitEvent ? 2U : 1U;
    const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, timeoutMs);
    if (wait != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &ov);
        const bool completed = GetOverlappedResult(pipe, &ov, &bytesOut, TRUE) != FALSE;
        const DWORD resErr = completed ? ERROR_SUCCESS : GetLastError();
        if (completedBeforeCancelOut)
            *completedBeforeCancelOut = completed;
        const DWORD cancelErr = (wait == WAIT_TIMEOUT) ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED;
        errorOut = (resErr == ERROR_OPERATION_ABORTED || completed) ? cancelErr : resErr;
        return false;
    }
    errorOut = GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) ? ERROR_SUCCESS : GetLastError();
    return errorOut == ERROR_SUCCESS || errorOut == ERROR_MORE_DATA;
}

PipeConnectResult ConnectPipeOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD* lastErrorOut)
{
    if (lastErrorOut)
        *lastErrorOut = ERROR_SUCCESS;
    if (quitEvent && WaitForSingleObject(quitEvent, 0) != WAIT_TIMEOUT) {
        if (lastErrorOut)
            *lastErrorOut = ERROR_OPERATION_ABORTED;
        return PipeConnectResult::Cancelled;
    }
    if (pipe == INVALID_HANDLE_VALUE || pipe == nullptr || !ov.hEvent) {
        if (lastErrorOut)
            *lastErrorOut = ERROR_INVALID_PARAMETER;
        return PipeConnectResult::Error;
    }
    ResetOverlapped(ov);
    if (ConnectNamedPipe(pipe, &ov))
        return PipeConnectResult::Connected;
    DWORD err = GetLastError();
    if (err == ERROR_PIPE_CONNECTED || err == ERROR_SUCCESS)
        return PipeConnectResult::Connected;
    if (err == ERROR_NO_DATA) {
        DisconnectNamedPipe(pipe);
        if (lastErrorOut)
            *lastErrorOut = err;
        return PipeConnectResult::ClientClosedEarly;
    }
    if (err == ERROR_IO_PENDING) {
        DWORD bytes = 0;
        bool completedBeforeCancel = false;
        if (WaitPipeOverlapped(pipe, ov, quitEvent, INFINITE, bytes, err, &completedBeforeCancel))
            return PipeConnectResult::Connected;
        if (completedBeforeCancel || err == ERROR_NO_DATA)
            DisconnectNamedPipe(pipe);
        if (err == ERROR_NO_DATA) {
            if (lastErrorOut)
                *lastErrorOut = err;
            return PipeConnectResult::ClientClosedEarly;
        }
        if (lastErrorOut)
            *lastErrorOut = err;
        return (err == ERROR_OPERATION_ABORTED || (quitEvent && WaitForSingleObject(quitEvent, 0) != WAIT_TIMEOUT)) ? PipeConnectResult::Cancelled :
                                                                                                                      PipeConnectResult::Error;
    }
    if (lastErrorOut)
        *lastErrorOut = err;
    return PipeConnectResult::Error;
}

bool ReadPipeMessageOverlappedTimed(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, DWORD chunkBytes, size_t maxBytes, std::string& messageOut,
                                    bool& disconnectedOut, DWORD* lastErrorOut)
{
    auto setError = [lastErrorOut](DWORD err) {
        if (lastErrorOut)
            *lastErrorOut = err;
        return false;
    };
    messageOut.clear();
    disconnectedOut = false;
    setError(ERROR_SUCCESS);
    if (pipe == INVALID_HANDLE_VALUE || pipe == nullptr || !ov.hEvent || chunkBytes == 0 || maxBytes == 0)
        return setError(ERROR_INVALID_PARAMETER);

    const ULONGLONG deadline = (timeoutMs == INFINITE) ? 0 : (GetTickCount64() + timeoutMs);
    std::string buffer(chunkBytes, '\0');
    DWORD error = ERROR_SUCCESS;

    do {
        if (quitEvent && WaitForSingleObject(quitEvent, 0) != WAIT_TIMEOUT)
            return setError(ERROR_OPERATION_ABORTED);
        DWORD bytes = 0;
        if (!ReadPipeChunkOverlapped(pipe, ov, quitEvent, RemainingTimeout(deadline, timeoutMs), buffer, bytes, error, disconnectedOut))
            return setError(error);
        if (error == ERROR_MORE_DATA && bytes == 0)
            return setError(ERROR_INVALID_DATA);
        if (bytes > maxBytes || messageOut.size() > maxBytes - bytes)
            return setError(ERROR_INSUFFICIENT_BUFFER);
        messageOut.append(buffer.data(), bytes);
        if (error == ERROR_MORE_DATA && timeoutMs != INFINITE && RemainingTimeout(deadline, timeoutMs) == 0)
            return setError(ERROR_TIMEOUT);
    } while (error == ERROR_MORE_DATA);

    return messageOut.empty() ? setError(ERROR_NO_DATA) : true;
}

bool WritePipeMessageOverlappedTimed(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, size_t maxBytes, const std::string& message,
                                     bool* writeMayHaveSentOut, DWORD* lastErrorOut)
{
    if (writeMayHaveSentOut)
        *writeMayHaveSentOut = false;
    if (lastErrorOut)
        *lastErrorOut = ERROR_SUCCESS;
    if (pipe == INVALID_HANDLE_VALUE || pipe == nullptr || !ov.hEvent) {
        if (lastErrorOut)
            *lastErrorOut = ERROR_INVALID_PARAMETER;
        return false;
    }
    if (message.size() > maxBytes || message.size() > MAXDWORD) {
        if (lastErrorOut)
            *lastErrorOut = ERROR_INSUFFICIENT_BUFFER;
        return false;
    }

    ResetOverlapped(ov);
    DWORD bytes = 0;
    if (WriteFile(pipe, message.data(), static_cast<DWORD>(message.size()), nullptr, &ov)) {
        if (!GetOverlappedResult(pipe, &ov, &bytes, FALSE)) {
            if (lastErrorOut)
                *lastErrorOut = GetLastError();
            return false;
        }
    } else {
        DWORD error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            if (lastErrorOut)
                *lastErrorOut = error;
            return false;
        }
        bool completedBeforeCancel = false;
        if (!WaitPipeOverlapped(pipe, ov, quitEvent, timeoutMs, bytes, error, &completedBeforeCancel)) {
            if (writeMayHaveSentOut)
                *writeMayHaveSentOut = (completedBeforeCancel || bytes > 0 || (error != ERROR_TIMEOUT && error != ERROR_OPERATION_ABORTED));
            if (lastErrorOut)
                *lastErrorOut = error;
            return false;
        }
    }

    if (writeMayHaveSentOut)
        *writeMayHaveSentOut = true;
    if (bytes != message.size()) {
        if (lastErrorOut)
            *lastErrorOut = ERROR_WRITE_FAULT;
        return false;
    }
    return true;
}

void DrainPipeClientOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs)
{
    if (pipe == INVALID_HANDLE_VALUE || pipe == nullptr || !ov.hEvent)
        return;
    const ULONGLONG deadline = (timeoutMs == INFINITE) ? 0 : (GetTickCount64() + timeoutMs);
    char drain[64]{};
    for (;;) {
        if (quitEvent && WaitForSingleObject(quitEvent, 0) != WAIT_TIMEOUT)
            return;
        const DWORD remaining = RemainingTimeout(deadline, timeoutMs);
        if (remaining == 0)
            return;
        ResetOverlapped(ov);
        if (ReadFile(pipe, drain, sizeof(drain), nullptr, &ov))
            continue;
        DWORD error = GetLastError();
        if (error == ERROR_MORE_DATA)
            continue;
        if (error != ERROR_IO_PENDING)
            return;
        DWORD bytes = 0;
        if (!WaitPipeOverlapped(pipe, ov, quitEvent, remaining, bytes, error))
            return;
    }
}

} // namespace atrium
