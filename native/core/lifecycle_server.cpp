#include "lifecycle_server.h"

#include "host_messages.h"
#include "launch_args.h"
#include "log.h"
#include "posted.h"
#include "shell/pipe_io.h"
#include "utf8_util.h"
#include "win32_path.h"

#include <sddl.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <chrono>
#include <vector>

namespace json = winrt::Windows::Data::Json;

namespace atrium {

namespace {

constexpr DWORD kBuffer = 16 * 1024;
constexpr DWORD kMaxMessageBytes = 1024 * 1024;
constexpr DWORD kIoTimeoutMs = 5000;
constexpr DWORD kDrainTimeoutMs = 200;

std::string JsonStringify(const json::JsonObject& obj) { return WideToUtf8(std::wstring(obj.Stringify())); }

std::string ErrorReply(const wchar_t* error)
{
    json::JsonObject o;
    o.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(false));
    o.SetNamedValue(L"error", json::JsonValue::CreateStringValue(error));
    return JsonStringify(o);
}

std::string AcceptedReply()
{
    json::JsonObject o;
    o.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
    o.SetNamedValue(L"status", json::JsonValue::CreateStringValue(L"accepted"));
    return JsonStringify(o);
}

struct ScopedEvent {
    HANDLE handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~ScopedEvent()
    {
        if (handle)
            CloseHandle(handle);
    }
    ScopedEvent() = default;
    ScopedEvent(const ScopedEvent&) = delete;
    ScopedEvent& operator=(const ScopedEvent&) = delete;
};

DWORD RemainingMs(ULONGLONG deadlineMs)
{
    const ULONGLONG now = GetTickCount64();
    if (now >= deadlineMs)
        return 0;
    const ULONGLONG diff = deadlineMs - now;
    return diff > MAXDWORD ? MAXDWORD : static_cast<DWORD>(diff);
}

std::wstring FileBaseName(const std::wstring& path)
{
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool MatchesExpectedExecutable(HANDLE process, const std::wstring& expectedExePath)
{
    const std::wstring actual = ProcessImagePath(process);
    if (actual.empty())
        return false;
    if (expectedExePath.empty())
        return FoldCase(FileBaseName(actual)) == L"atrium.exe";
    if (expectedExePath.find_first_of(L"\\/") != std::wstring::npos)
        return FoldCase(actual) == FoldCase(expectedExePath);
    return FoldCase(FileBaseName(actual)) == FoldCase(expectedExePath);
}

bool VerifyPipeServerIdentity(HANDLE pipe, DWORD expectedPid, const std::wstring& expectedExePath)
{
    const auto& self = SelfSecurityContext();
    if (!self.valid)
        return false;
    ULONG serverPid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &serverPid) || serverPid == 0)
        return false;
    if (expectedPid != 0 && serverPid != expectedPid)
        return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, serverPid);
    if (!proc)
        return false;
    const ProcessSecurityContext server = QueryProcessSecurityContext(proc);
    const bool exeOk = MatchesExpectedExecutable(proc, expectedExePath);
    CloseHandle(proc);
    if (!server.valid || server.sessionId != self.sessionId)
        return false;
    if (_wcsicmp(server.userSid.c_str(), self.userSid.c_str()) != 0)
        return false;
    if (!exeOk)
        return false;
    return true;
}

bool ParseLifecycleReply(const std::string& raw, LifecycleReply& out)
{
    json::JsonObject o{nullptr};
    if (!json::JsonObject::TryParse(Utf8ToWide(raw), o))
        return false;
    out = {};
    if (o.HasKey(L"ok") && o.GetNamedValue(L"ok").ValueType() == json::JsonValueType::Boolean)
        out.ok = o.GetNamedBoolean(L"ok");
    if (o.HasKey(L"pong") && o.GetNamedValue(L"pong").ValueType() == json::JsonValueType::Boolean)
        out.pong = o.GetNamedBoolean(L"pong");
    if (o.HasKey(L"pid") && o.GetNamedValue(L"pid").ValueType() == json::JsonValueType::Number)
        out.pid = static_cast<DWORD>(o.GetNamedNumber(L"pid"));
    if (o.HasKey(L"canDeElevate") && o.GetNamedValue(L"canDeElevate").ValueType() == json::JsonValueType::Boolean)
        out.canDeElevate = o.GetNamedBoolean(L"canDeElevate");
    out.privilegeMode = std::wstring(o.GetNamedString(L"privilegeMode", L""));
    out.status = std::wstring(o.GetNamedString(L"status", L""));
    out.error = std::wstring(o.GetNamedString(L"error", L""));
    return true;
}

HANDLE OpenLifecyclePipe(const std::wstring& pipeName, ULONGLONG deadlineMs, DWORD expectedPid, const std::wstring& expectedExePath)
{
    for (;;) {
        if (RemainingMs(deadlineMs) == 0)
            return INVALID_HANDLE_VALUE;
        HANDLE pipe = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                  SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION | FILE_FLAG_OVERLAPPED, nullptr);
        if (pipe != INVALID_HANDLE_VALUE) {
            if (!VerifyPipeServerIdentity(pipe, expectedPid, expectedExePath)) {
                CloseHandle(pipe);
                return INVALID_HANDLE_VALUE;
            }
            DWORD mode = PIPE_READMODE_MESSAGE;
            if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr)) {
                CloseHandle(pipe);
                return INVALID_HANDLE_VALUE;
            }
            return pipe;
        }
        const DWORD err = GetLastError();
        const DWORD remaining = RemainingMs(deadlineMs);
        if (remaining == 0)
            return INVALID_HANDLE_VALUE;
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(pipeName.c_str(), remaining > 100 ? 100 : remaining);
        } else if (err == ERROR_FILE_NOT_FOUND) {
            std::this_thread::sleep_for(std::chrono::milliseconds(remaining > 25 ? 25 : remaining));
        } else {
            return INVALID_HANDLE_VALUE;
        }
    }
}

} // namespace

std::wstring LifecyclePipeName()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return L"\\\\.\\pipe\\Atrium.Lifecycle." + std::to_wstring(session);
}

LifecycleServer::LifecycleServer(HWND host, std::wstring pipeName, LifecycleCallbacks callbacks)
    : host_(host),
      pipeName_(pipeName.empty() ? LifecyclePipeName() : std::move(pipeName)),
      callbacks_(std::move(callbacks)),
      quit_(CreateEventW(nullptr, TRUE, FALSE, nullptr))
{
    if (quit_)
        thread_ = std::thread([this] { Run(); });
}

LifecycleServer::~LifecycleServer()
{
    if (quit_)
        SetEvent(quit_);
    if (thread_.joinable())
        thread_.join();
    if (quit_)
        CloseHandle(quit_);
}

void LifecycleServer::Run()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    KernelObjectSecurity security = KernelObjectSecurity::CreateSameUserPipe();
    if (!security.Valid()) {
        Log(L"lifecycle: could not build pipe security descriptor (%lu); failing closed", GetLastError());
        winrt::uninit_apartment();
        return;
    }
    ScopedEvent connectEvent;
    if (!connectEvent.handle) {
        Log(L"lifecycle: could not create connect event (%lu)", GetLastError());
        winrt::uninit_apartment();
        return;
    }
    HANDLE pipe = INVALID_HANDLE_VALUE;
    while (WaitForSingleObject(quit_, 0) == WAIT_TIMEOUT) {
        if (pipe == INVALID_HANDLE_VALUE) {
            // First instance only: another process cannot pre-create our pipe name.
            pipe = CreateNamedPipeW(pipeName_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                    PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kBuffer, kBuffer, 0, security.Get());
            if (pipe == INVALID_HANDLE_VALUE) {
                Log(L"lifecycle: CreateNamedPipeW failed (%lu)", GetLastError());
                if (WaitForSingleObject(quit_, 2000) != WAIT_TIMEOUT)
                    break;
                continue;
            }
            ready_ = true;
        }
        OVERLAPPED ov{};
        ov.hEvent = connectEvent.handle;
        const PipeConnectResult conn = ConnectPipeOverlapped(pipe, ov, quit_);
        if (conn == PipeConnectResult::Cancelled)
            break;
        if (conn == PipeConnectResult::ClientClosedEarly)
            continue;
        if (conn == PipeConnectResult::Error) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        Serve(pipe);
    }
    if (pipe != INVALID_HANDLE_VALUE)
        CloseHandle(pipe);
    winrt::uninit_apartment();
}

void LifecycleServer::Serve(HANDLE pipe)
{
    PipeDisconnectGuard disconnect{pipe};
    ScopedEvent event;
    if (!event.handle)
        return;
    OVERLAPPED ov{};
    ov.hEvent = event.handle;

    std::string message;
    bool disconnected = false;
    DWORD lastErr = ERROR_SUCCESS;
    if (!ReadPipeMessageOverlappedTimed(pipe, ov, quit_, kIoTimeoutMs, kBuffer, kMaxMessageBytes, message, disconnected, &lastErr)) {
        if (lastErr == ERROR_INSUFFICIENT_BUFFER)
            Log(L"lifecycle: request exceeded 1 MB, disconnecting");
        return;
    }
    const std::string reply = Handle(message);
    if (WritePipeMessageOverlappedTimed(pipe, ov, quit_, kIoTimeoutMs, kMaxMessageBytes, reply))
        DrainPipeClientOverlapped(pipe, ov, quit_, kDrainTimeoutMs);
}

std::string LifecycleServer::Handle(const std::string& request)
{
    json::JsonObject o{nullptr};
    if (!json::JsonObject::TryParse(Utf8ToWide(request), o) || !o.HasKey(L"cmd"))
        return ErrorReply(L"malformed_request");
    const std::wstring cmd(o.GetNamedString(L"cmd", L""));
    const PrivilegeMode mode = callbacks_.privilegeModeProvider ? callbacks_.privilegeModeProvider() : CurrentPrivilegeMode();

    if (cmd == L"ping") {
        json::JsonObject r;
        r.SetNamedValue(L"ok", json::JsonValue::CreateBooleanValue(true));
        r.SetNamedValue(L"pong", json::JsonValue::CreateBooleanValue(true));
        r.SetNamedValue(L"pid", json::JsonValue::CreateNumberValue(double(GetCurrentProcessId())));
        r.SetNamedValue(L"privilegeMode", json::JsonValue::CreateStringValue(PrivilegeModeWireName(mode)));
        r.SetNamedValue(L"canDeElevate", json::JsonValue::CreateBooleanValue(CanDeElevateToShell(mode)));
        return JsonStringify(r);
    }
    if (cmd == L"open-settings") {
        std::wstring page;
        if (o.HasKey(L"page")) {
            const auto v = o.GetNamedValue(L"page");
            if (v.ValueType() != json::JsonValueType::String)
                return ErrorReply(L"invalid_page");
            page = v.GetString();
            if (!page.empty() && !IsValidSettingsPageId(page))
                return ErrorReply(L"invalid_page");
        }
        if (callbacks_.onOpenSettings)
            callbacks_.onOpenSettings(page);
        else if (host_)
            PostMessageW(host_, WM_OPEN_SETTINGS, 0, 0);
        return AcceptedReply();
    }
    if (cmd == L"quit") {
        // Post asynchronously and reply immediately so ShutdownApp can join our worker thread cleanly.
        if (callbacks_.onQuit)
            callbacks_.onQuit();
        else if (host_)
            PostMessageW(host_, WM_CLOSE, 0, 0);
        return AcceptedReply();
    }
    if (cmd == L"notify-update-ready") {
        if (callbacks_.onNotifyUpdateReady)
            callbacks_.onNotifyUpdateReady();
        else if (host_)
            PostMessageW(host_, WM_UPDATE_READY, 0, 0);
        return AcceptedReply();
    }
    if (cmd == L"restart-standard") {
        if (!CanDeElevateToShell(mode))
            return ErrorReply(L"cannot_deelevate");
        if (!callbacks_.onRestartStandard)
            return ErrorReply(L"not_configured");
        if (!callbacks_.onRestartStandard())
            return ErrorReply(L"restart_failed");
        if (callbacks_.onQuit)
            callbacks_.onQuit();
        else if (host_)
            PostMessageW(host_, WM_CLOSE, 0, 0);
        return AcceptedReply();
    }
    return ErrorReply(L"unknown_command");
}

bool SendLifecycleCommand(const std::wstring& cmd, const std::wstring& page, LifecycleReply* replyOut, const std::wstring& pipeName, DWORD timeoutMs,
                          DWORD expectedPid, const std::wstring& expectedExePath)
{
    if (replyOut)
        *replyOut = {};
    const ULONGLONG deadlineMs = GetTickCount64() + timeoutMs;
    const std::wstring target = pipeName.empty() ? LifecyclePipeName() : pipeName;
    HANDLE pipe = OpenLifecyclePipe(target, deadlineMs, expectedPid, expectedExePath);
    if (pipe == INVALID_HANDLE_VALUE)
        return false;

    ScopedEvent event;
    if (!event.handle) {
        CloseHandle(pipe);
        return false;
    }

    json::JsonObject req;
    req.SetNamedValue(L"cmd", json::JsonValue::CreateStringValue(cmd));
    if (!page.empty())
        req.SetNamedValue(L"page", json::JsonValue::CreateStringValue(page));
    const std::string payload = JsonStringify(req);

    OVERLAPPED ov{};
    ov.hEvent = event.handle;
    const DWORD writeTimeout = RemainingMs(deadlineMs);
    if (writeTimeout == 0 || !WritePipeMessageOverlappedTimed(pipe, ov, nullptr, writeTimeout, kMaxMessageBytes, payload)) {
        CloseHandle(pipe);
        return false;
    }

    const DWORD readTimeout = RemainingMs(deadlineMs);
    std::string reply;
    bool disconnected = false;
    if (readTimeout == 0 || !ReadPipeMessageOverlappedTimed(pipe, ov, nullptr, readTimeout, kBuffer, kMaxMessageBytes, reply, disconnected)) {
        CloseHandle(pipe);
        return false;
    }
    CloseHandle(pipe);

    LifecycleReply parsed;
    if (!ParseLifecycleReply(reply, parsed))
        return false;
    if (replyOut)
        *replyOut = std::move(parsed);
    return true;
}

} // namespace atrium
