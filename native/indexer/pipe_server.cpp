#include "pipe_server.h"

#include <sddl.h>
#include <userenv.h>

#include <algorithm>
#include <utility>

namespace atrium::index {

namespace {

constexpr DWORD kPipeBufferBytes = 64u * 1024u;
constexpr DWORD kPipeIoTimeoutMs = 15000;
constexpr DWORD kPipeMaxInstances = 16;

struct ScopedWinHandle {
    HANDLE handle = INVALID_HANDLE_VALUE;
    explicit ScopedWinHandle(HANDLE h) : handle(h) {}
    ~ScopedWinHandle()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            CloseHandle(handle);
    }
    ScopedWinHandle(const ScopedWinHandle&) = delete;
    ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;
    bool Valid() const { return handle != INVALID_HANDLE_VALUE && handle != nullptr; }
};

struct ScopedRevertImpersonation {
    bool active = false;
    explicit ScopedRevertImpersonation(HANDLE pipe) : active(ImpersonateNamedPipeClient(pipe) != FALSE) {}
    ~ScopedRevertImpersonation()
    {
        if (active)
            RevertToSelf();
    }
    ScopedRevertImpersonation(const ScopedRevertImpersonation&) = delete;
    ScopedRevertImpersonation& operator=(const ScopedRevertImpersonation&) = delete;
};

std::wstring QueryProfilesRootDir()
{
    DWORD len = 0;
    GetProfilesDirectoryW(nullptr, &len);
    if (len == 0)
        return L"C:\\Users";
    std::wstring dir(len, L'\0');
    if (!GetProfilesDirectoryW(dir.data(), &len))
        return L"C:\\Users";
    while (!dir.empty() && dir.back() == L'\0')
        dir.pop_back();
    return dir;
}

struct ImpersonatedClientInfo {
    std::wstring profileDir;
    std::wstring sidString;
};

ImpersonatedClientInfo QueryImpersonatedClientInfo()
{
    ImpersonatedClientInfo info;
    HANDLE rawToken = nullptr;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, FALSE, &rawToken))
        return info;
    const ScopedWinHandle token(rawToken);

    DWORD dirLen = 0;
    GetUserProfileDirectoryW(token.handle, nullptr, &dirLen);
    if (dirLen > 0) {
        std::wstring dir(dirLen, L'\0');
        if (GetUserProfileDirectoryW(token.handle, dir.data(), &dirLen)) {
            while (!dir.empty() && dir.back() == L'\0')
                dir.pop_back();
            info.profileDir = std::move(dir);
        }
    }

    DWORD needed = 0;
    GetTokenInformation(token.handle, TokenUser, nullptr, 0, &needed);
    if (needed >= sizeof(TOKEN_USER)) {
        std::vector<uint8_t> buf(needed);
        if (GetTokenInformation(token.handle, TokenUser, buf.data(), needed, &needed)) {
            const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
            LPWSTR sidRaw = nullptr;
            if (user->User.Sid != nullptr && ConvertSidToStringSidW(user->User.Sid, &sidRaw) && sidRaw != nullptr) {
                info.sidString = sidRaw;
                LocalFree(sidRaw);
            }
        }
    }
    return info;
}

enum class ConnectOutcome { Connected, Cancelled, Retry, Error };

ConnectOutcome ConnectOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE stopEvent)
{
    if (WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT)
        return ConnectOutcome::Cancelled;
    HANDLE ev = ov.hEvent;
    ov = {};
    ov.hEvent = ev;
    ResetEvent(ev);

    if (ConnectNamedPipe(pipe, &ov))
        return ConnectOutcome::Connected;
    const DWORD err = GetLastError();
    if (err == ERROR_PIPE_CONNECTED)
        return ConnectOutcome::Connected;
    if (err == ERROR_NO_DATA) {
        DisconnectNamedPipe(pipe);
        return ConnectOutcome::Retry;
    }
    if (err != ERROR_IO_PENDING)
        return ConnectOutcome::Error;

    HANDLE handles[2] = {ev, stopEvent};
    const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
    if (wait != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &ov);
        DWORD ignored = 0;
        if (GetOverlappedResult(pipe, &ov, &ignored, TRUE))
            DisconnectNamedPipe(pipe);
        return ConnectOutcome::Cancelled;
    }
    DWORD ignored = 0;
    if (GetOverlappedResult(pipe, &ov, &ignored, FALSE))
        return ConnectOutcome::Connected;
    if (GetLastError() == ERROR_NO_DATA) {
        DisconnectNamedPipe(pipe);
        return ConnectOutcome::Retry;
    }
    return ConnectOutcome::Error;
}

} // namespace

PipeServer::PipeServer(PipeServerConfig config) : config_(std::move(config)) {}

PipeServer::~PipeServer() { Stop(); }

HANDLE PipeServer::CreatePipeInstance(bool firstInstance, PSECURITY_DESCRIPTOR sd, DWORD* errorOut) const
{
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = sd;
    sa.bInheritHandle = FALSE;

    DWORD openMode = PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED;
    if (firstInstance)
        openMode |= FILE_FLAG_FIRST_PIPE_INSTANCE;
    const DWORD pipeMode = PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;

    HANDLE h =
        CreateNamedPipeW(config_.pipeName.c_str(), openMode, pipeMode, kPipeMaxInstances, kPipeBufferBytes, kPipeBufferBytes, 0, sd != nullptr ? &sa : nullptr);
    if (h == INVALID_HANDLE_VALUE && errorOut != nullptr)
        *errorOut = GetLastError();
    return h;
}

bool PipeServer::Start(DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (running_)
        return true;

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEvent_ == nullptr) {
        if (errorOut)
            *errorOut = GetLastError();
        return false;
    }

    if (config_.useProductionSecurity) {
        const std::wstring sddl = BuildIndexerPipeSddl();
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd_, nullptr) || sd_ == nullptr) {
            if (errorOut)
                *errorOut = GetLastError();
            Stop();
            return false;
        }
    }

    // Create the first instance upfront with FILE_FLAG_FIRST_PIPE_INSTANCE so squatting fails immediately.
    HANDLE firstPipe = CreatePipeInstance(true, sd_, errorOut);
    if (firstPipe == INVALID_HANDLE_VALUE) {
        Stop();
        return false;
    }

    const size_t count = std::clamp<size_t>(config_.workerCount, 1, kPipeMaxInstances);
    workers_.reserve(count);
    workers_.emplace_back([this, firstPipe] { RunWorker(firstPipe); });
    for (size_t i = 1; i < count; ++i)
        workers_.emplace_back([this] { RunWorker(INVALID_HANDLE_VALUE); });
    running_ = true;
    return true;
}

void PipeServer::Stop()
{
    if (stopEvent_ != nullptr)
        SetEvent(stopEvent_);
    for (std::thread& w : workers_) {
        if (w.joinable())
            w.join();
    }
    workers_.clear();
    if (stopEvent_ != nullptr) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    if (sd_ != nullptr) {
        LocalFree(sd_);
        sd_ = nullptr;
    }
    running_ = false;
}

QueryContext PipeServer::ResolveClientPrivacyContext(HANDLE pipe) const
{
    QueryContext ctx;
    ctx.enforcePrivacy = true;
    ctx.profilesRootDir = QueryProfilesRootDir();
    {
        const ScopedRevertImpersonation impersonate(pipe);
        if (impersonate.active) {
            ImpersonatedClientInfo clientInfo = QueryImpersonatedClientInfo();
            ctx.userProfileDir = std::move(clientInfo.profileDir);
            ctx.clientSid = std::move(clientInfo.sidString);
        }
    }
    return ctx;
}

bool PipeServer::HandleRequestMessage(HANDLE pipe, OVERLAPPED& ov, const std::vector<uint8_t>& raw, std::optional<QueryContext>& cachedPrivacyCtx,
                                      uint32_t& clientProtocol) const
{
    MessageType type{};
    if (!PeekMessageType(raw.data(), raw.size(), type))
        return true;

    if (type == MessageType::ClientHello) {
        ClientHelloMsg hello{};
        if (DecodeClientHello(raw.data(), raw.size(), hello))
            clientProtocol = std::clamp(hello.protocolVersion, kProtocolVersionV1, kProtocolVersion);
        return true;
    }

    std::vector<uint8_t> replyBytes;
    if (type == MessageType::StatusRequest) {
        if (!DecodeStatusRequest(raw.data(), raw.size()))
            return true;
        StatusReplyMsg status = config_.onStatus ? config_.onStatus() : StatusReplyMsg{};
        status.protocolVersion = clientProtocol;
        if (!EncodeStatusReply(status, replyBytes, clientProtocol))
            return false;
        return SendPipeMessage(pipe, ov, stopEvent_, kPipeIoTimeoutMs, replyBytes);
    }

    if (type == MessageType::OpenedRequest) {
        OpenedRequestMsg opened;
        if (!DecodeOpenedRequest(raw.data(), raw.size(), opened))
            return true;
        if (!cachedPrivacyCtx.has_value())
            cachedPrivacyCtx = ResolveClientPrivacyContext(pipe);
        if (config_.onOpened)
            config_.onOpened(opened, *cachedPrivacyCtx);
        return true;
    }

    if (type == MessageType::QueryRequest) {
        QueryRequestMsg req;
        if (!DecodeQueryRequest(raw.data(), raw.size(), req))
            return true;
        if (!cachedPrivacyCtx.has_value())
            cachedPrivacyCtx = ResolveClientPrivacyContext(pipe);
        QueryReplyMsg reply;
        if (config_.onQuery)
            reply = config_.onQuery(req, *cachedPrivacyCtx);
        else
            reply.requestId = req.requestId;
        if (!EncodeQueryReply(reply, replyBytes))
            return false;
        return SendPipeMessage(pipe, ov, stopEvent_, kPipeIoTimeoutMs, replyBytes);
    }
    return true;
}

void PipeServer::ServeConnectedClient(HANDLE pipe, OVERLAPPED& ov) const
{
    std::vector<uint8_t> raw;
    std::optional<QueryContext> cachedPrivacyCtx;
    uint32_t clientProtocol = kProtocolVersionV1;
    const DWORD idleTimeout = config_.idleTimeoutMs > 0 ? config_.idleTimeoutMs : kPipeIoTimeoutMs;

    while (WaitForSingleObject(stopEvent_, 0) == WAIT_TIMEOUT) {
        DWORD err = ERROR_SUCCESS;
        if (!ReceivePipeMessage(pipe, ov, stopEvent_, idleTimeout, raw, &err))
            break;
        if (!HandleRequestMessage(pipe, ov, raw, cachedPrivacyCtx, clientProtocol))
            break;
    }
    DisconnectNamedPipe(pipe);
}

void PipeServer::RunWorker(HANDLE initialPipe)
{
    const ScopedWinHandle ioEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!ioEvent.Valid()) {
        if (initialPipe != INVALID_HANDLE_VALUE)
            CloseHandle(initialPipe);
        return;
    }

    HANDLE pipe = initialPipe;
    OVERLAPPED ov{};
    ov.hEvent = ioEvent.handle;

    while (WaitForSingleObject(stopEvent_, 0) == WAIT_TIMEOUT) {
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = CreatePipeInstance(false, sd_, nullptr);
            if (pipe == INVALID_HANDLE_VALUE) {
                WaitForSingleObject(stopEvent_, 200);
                continue;
            }
        }

        const ConnectOutcome outcome = ConnectOverlapped(pipe, ov, stopEvent_);
        if (outcome == ConnectOutcome::Cancelled)
            break;
        if (outcome == ConnectOutcome::Retry)
            continue;
        if (outcome == ConnectOutcome::Error) {
            CloseHandle(pipe);
            pipe = INVALID_HANDLE_VALUE;
            continue;
        }
        ServeConnectedClient(pipe, ov);
    }

    if (pipe != INVALID_HANDLE_VALUE)
        CloseHandle(pipe);
}

} // namespace atrium::index
