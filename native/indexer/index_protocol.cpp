#include "index_protocol.h"

#include <array>
#include <cstring>
#include <cwchar>
#include <limits>

namespace atrium::index {

namespace {

constexpr size_t kWireHeaderBytes = 12;

struct ScopedWinHandle {
    HANDLE handle = nullptr;
    explicit ScopedWinHandle(HANDLE h) : handle(h) {}
    ~ScopedWinHandle()
    {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
    ScopedWinHandle(const ScopedWinHandle&) = delete;
    ScopedWinHandle& operator=(const ScopedWinHandle&) = delete;
};

class WireWriter {
public:
    explicit WireWriter(std::vector<uint8_t>& out) : out_(out) { out_.clear(); }

    void WriteU16(uint16_t v) { AppendBytes(&v, sizeof(v)); }
    void WriteU32(uint32_t v) { AppendBytes(&v, sizeof(v)); }
    void WriteU64(uint64_t v) { AppendBytes(&v, sizeof(v)); }

    void WriteHeader(MessageType type, uint32_t payloadBytes)
    {
        WriteU32(kWireHeaderVersion);
        WriteU16(static_cast<uint16_t>(type));
        WriteU16(0);
        WriteU32(payloadBytes);
    }

    void WriteWString(const std::wstring& s)
    {
        const auto chars = static_cast<uint32_t>(s.size());
        WriteU32(chars);
        if (chars > 0)
            AppendBytes(s.data(), static_cast<size_t>(chars) * sizeof(wchar_t));
    }

private:
    void AppendBytes(const void* ptr, size_t n)
    {
        const size_t prev = out_.size();
        out_.resize(prev + n);
        std::memcpy(out_.data() + prev, ptr, n);
    }

    std::vector<uint8_t>& out_;
};

class WireReader {
public:
    WireReader(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    bool ReadU16(uint16_t& v) { return ReadPod(v); }
    bool ReadU32(uint32_t& v) { return ReadPod(v); }
    bool ReadU64(uint64_t& v) { return ReadPod(v); }

    bool ReadWString(uint32_t maxChars, std::wstring& out)
    {
        uint32_t chars = 0;
        if (!ReadU32(chars) || chars > maxChars)
            return false;
        if (chars > Remaining() / sizeof(wchar_t))
            return false;
        const size_t byteLen = static_cast<size_t>(chars) * sizeof(wchar_t);
        out.resize(chars);
        if (byteLen > 0)
            std::memcpy(out.data(), data_ + pos_, byteLen);
        pos_ += byteLen;
        return true;
    }

    bool AtEnd() const { return pos_ == size_; }
    size_t Remaining() const { return size_ - pos_; }

private:
    template<class T> bool ReadPod(T& out)
    {
        if (sizeof(T) > Remaining())
            return false;
        std::memcpy(&out, data_ + pos_, sizeof(T));
        pos_ += sizeof(T);
        return true;
    }

    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
    size_t pos_ = 0;
};

bool ValidateWireHeader(WireReader& reader, MessageType expectedType)
{
    uint32_t version = 0;
    uint16_t typeRaw = 0;
    uint16_t reserved = 0;
    uint32_t payloadBytes = 0;
    if (!reader.ReadU32(version) || !reader.ReadU16(typeRaw) || !reader.ReadU16(reserved) || !reader.ReadU32(payloadBytes))
        return false;
    if (version != kWireHeaderVersion || reserved != 0 || typeRaw != static_cast<uint16_t>(expectedType))
        return false;
    return payloadBytes == reader.Remaining();
}

void ResetOverlapped(OVERLAPPED& ov)
{
    HANDLE ev = ov.hEvent;
    ov = {};
    ov.hEvent = ev;
    if (ev != nullptr)
        ResetEvent(ev);
}

bool WaitOverlappedPipe(HANDLE pipe, OVERLAPPED& ov, HANDLE stopEvent, DWORD timeoutMs, DWORD& bytesOut, DWORD& errorOut)
{
    HANDLE handles[2] = {ov.hEvent, stopEvent};
    const DWORD count = stopEvent != nullptr ? 2u : 1u;
    const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, timeoutMs);
    if (wait != WAIT_OBJECT_0) {
        CancelIoEx(pipe, &ov);
        GetOverlappedResult(pipe, &ov, &bytesOut, TRUE);
        errorOut = (wait == WAIT_TIMEOUT) ? ERROR_TIMEOUT : ERROR_OPERATION_ABORTED;
        return false;
    }
    if (GetOverlappedResult(pipe, &ov, &bytesOut, FALSE)) {
        errorOut = ERROR_SUCCESS;
        return true;
    }
    errorOut = GetLastError();
    return errorOut == ERROR_MORE_DATA;
}

DWORD RemainingMs(ULONGLONG deadline, DWORD totalTimeoutMs)
{
    if (totalTimeoutMs == INFINITE)
        return INFINITE;
    const ULONGLONG now = GetTickCount64();
    return now >= deadline ? 0u : static_cast<DWORD>(deadline - now);
}

bool ReadPipeChunk(HANDLE pipe, OVERLAPPED& ov, HANDLE stopEvent, DWORD remainingMs, std::vector<uint8_t>& chunk, DWORD& bytesOut, DWORD& errOut)
{
    ResetOverlapped(ov);
    bytesOut = 0;
    if (ReadFile(pipe, chunk.data(), static_cast<DWORD>(chunk.size()), nullptr, &ov)) {
        errOut = GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) ? ERROR_SUCCESS : GetLastError();
        return errOut == ERROR_SUCCESS || errOut == ERROR_MORE_DATA;
    }
    errOut = GetLastError();
    if (errOut == ERROR_IO_PENDING)
        return WaitOverlappedPipe(pipe, ov, stopEvent, remainingMs, bytesOut, errOut);
    if (errOut == ERROR_MORE_DATA) {
        errOut = GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) ? ERROR_SUCCESS : GetLastError();
        return errOut == ERROR_SUCCESS || errOut == ERROR_MORE_DATA;
    }
    return false;
}

} // namespace

std::wstring BuildIndexerPipeSddl()
{
    static_assert((kIndexerPipeClientAccess & GENERIC_ALL) == 0);
    static_assert((kIndexerPipeClientAccess & FILE_CREATE_PIPE_INSTANCE) == 0);
    return L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x0012019B;;;IU)(A;;0x0012019B;;;AU)S:(ML;;NW;;;ME)";
}

namespace {

// The running AtriumIndexer service's process id, 0 when it is not installed or not running.
DWORD IndexerServiceProcessId()
{
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm == nullptr)
        return 0;
    DWORD pid = 0;
    if (SC_HANDLE svc = OpenServiceW(scm, kIndexerServiceName, SERVICE_QUERY_STATUS)) {
        SERVICE_STATUS_PROCESS ssp{};
        DWORD bytes = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes) && ssp.dwCurrentState == SERVICE_RUNNING &&
            (ssp.dwServiceFlags & SERVICE_RUNS_IN_SYSTEM_PROCESS) == 0)
            pid = ssp.dwProcessId;
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return pid;
}

bool ParseUint32Decimal(const wchar_t* text, size_t maxChars, uint32_t& out)
{
    if (text == nullptr || maxChars == 0 || text[0] == L'\0')
        return false;
    uint64_t value = 0;
    size_t digits = 0;
    for (size_t i = 0; i < maxChars && text[i] != L'\0'; ++i) {
        const wchar_t c = text[i];
        if (c < L'0' || c > L'9')
            return false;
        value = value * 10ULL + static_cast<uint64_t>(c - L'0');
        if (value > (std::numeric_limits<uint32_t>::max)())
            return false;
        ++digits;
    }
    if (digits == 0)
        return false;
    out = static_cast<uint32_t>(value);
    return true;
}

bool QueryIndexerBuildString(const void* verBlock, uint16_t lang, uint16_t codepage, uint32_t& buildOut)
{
    std::array<wchar_t, 64> subBlock{};
    swprintf_s(subBlock.data(), subBlock.size(), L"\\StringFileInfo\\%04x%04x\\IndexerBuild", lang, codepage);
    void* valPtr = nullptr;
    UINT valLen = 0;
    if (!VerQueryValueW(verBlock, subBlock.data(), &valPtr, &valLen) || valPtr == nullptr || valLen == 0)
        return false;
    return ParseUint32Decimal(static_cast<const wchar_t*>(valPtr), valLen, buildOut);
}

} // namespace

uint32_t ReadIndexerBuildFromExecutable(std::wstring_view exePath)
{
    if (exePath.empty())
        return 0;
    const std::wstring path(exePath);
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &handle);
    if (size == 0)
        return 0;
    std::vector<uint8_t> block(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, block.data()))
        return 0;

    struct LangCodePage {
        WORD language = 0;
        WORD codePage = 0;
    };
    void* transPtr = nullptr;
    UINT transBytes = 0;
    if (VerQueryValueW(block.data(), L"\\VarFileInfo\\Translation", &transPtr, &transBytes) && transPtr != nullptr && transBytes >= sizeof(LangCodePage)) {
        const size_t count = transBytes / sizeof(LangCodePage);
        const auto* entries = static_cast<const LangCodePage*>(transPtr);
        for (size_t i = 0; i < count; ++i) {
            uint32_t build = 0;
            if (QueryIndexerBuildString(block.data(), entries[i].language, entries[i].codePage, build))
                return build;
        }
    }

    uint32_t fallbackBuild = 0;
    if (QueryIndexerBuildString(block.data(), 0x0804, 0x04B0, fallbackBuild) || QueryIndexerBuildString(block.data(), 0x0409, 0x04B0, fallbackBuild))
        return fallbackBuild;

    void* fixedPtr = nullptr;
    UINT fixedLen = 0;
    if (VerQueryValueW(block.data(), L"\\", &fixedPtr, &fixedLen) && fixedPtr != nullptr && fixedLen >= sizeof(VS_FIXEDFILEINFO)) {
        const auto* fixed = static_cast<const VS_FIXEDFILEINFO*>(fixedPtr);
        return LOWORD(fixed->dwFileVersionLS);
    }
    return 0;
}

bool VerifyPipeServerIsSystem(HANDLE pipeHandle)
{
    if (pipeHandle == nullptr || pipeHandle == INVALID_HANDLE_VALUE)
        return false;
    ULONG serverPid = 0;
    if (!GetNamedPipeServerProcessId(pipeHandle, &serverPid) || serverPid == 0)
        return false;
    // The AtriumIndexer service's own process: only an administrator registers a service, and anyone may
    // ask the service manager which process runs it. (A user cannot open a LocalSystem process's token,
    // so that check below only decides for an elevated client.)
    if (const DWORD servicePid = IndexerServiceProcessId(); servicePid != 0)
        return servicePid == serverPid;
    const ScopedWinHandle proc(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, serverPid));
    if (proc.handle == nullptr)
        return false;
    HANDLE rawToken = nullptr;
    if (!OpenProcessToken(proc.handle, TOKEN_QUERY, &rawToken))
        return false;
    const ScopedWinHandle token(rawToken);

    DWORD needed = 0;
    GetTokenInformation(token.handle, TokenUser, nullptr, 0, &needed);
    if (needed < sizeof(TOKEN_USER))
        return false;
    std::vector<uint8_t> buf(needed);
    if (!GetTokenInformation(token.handle, TokenUser, buf.data(), needed, &needed))
        return false;
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
    return user->User.Sid != nullptr && IsWellKnownSid(user->User.Sid, WinLocalSystemSid) != FALSE;
}

bool EncodeQueryRequest(const QueryRequestMsg& msg, std::vector<uint8_t>& out)
{
    if (msg.text.size() > kMaxQueryTextChars)
        return false;
    const size_t payloadBytes = sizeof(uint32_t) * 4 + msg.text.size() * sizeof(wchar_t);
    if (kWireHeaderBytes + payloadBytes > kMaxWireMessageBytes)
        return false;
    out.reserve(kWireHeaderBytes + payloadBytes);
    WireWriter w(out);
    w.WriteHeader(MessageType::QueryRequest, static_cast<uint32_t>(payloadBytes));
    w.WriteU32(msg.requestId);
    w.WriteU32(msg.maxResults);
    w.WriteU32(msg.flags);
    w.WriteWString(msg.text);
    return true;
}

bool EncodeStatusRequest(std::vector<uint8_t>& out)
{
    out.reserve(kWireHeaderBytes);
    WireWriter w(out);
    w.WriteHeader(MessageType::StatusRequest, 0);
    return true;
}

bool EncodeOpenedRequest(const OpenedRequestMsg& msg, std::vector<uint8_t>& out)
{
    if (msg.path.empty() || msg.path.size() > kMaxPathChars)
        return false;
    const size_t payloadBytes = sizeof(uint32_t) + msg.path.size() * sizeof(wchar_t);
    if (kWireHeaderBytes + payloadBytes > kMaxWireMessageBytes)
        return false;
    out.reserve(kWireHeaderBytes + payloadBytes);
    WireWriter w(out);
    w.WriteHeader(MessageType::OpenedRequest, static_cast<uint32_t>(payloadBytes));
    w.WriteWString(msg.path);
    return true;
}

bool EncodeClientHello(const ClientHelloMsg& msg, std::vector<uint8_t>& out)
{
    constexpr uint32_t kPayload = sizeof(uint32_t);
    out.reserve(kWireHeaderBytes + kPayload);
    WireWriter w(out);
    w.WriteHeader(MessageType::ClientHello, kPayload);
    w.WriteU32(msg.protocolVersion);
    return true;
}

bool EncodeQueryReply(const QueryReplyMsg& msg, std::vector<uint8_t>& out)
{
    if (msg.items.size() > kMaxQueryResults)
        return false;
    size_t payloadBytes = sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint32_t);
    for (const QueryReplyItem& item : msg.items) {
        if (item.fullPath.size() > kMaxPathChars)
            return false;
        const size_t itemBytes = sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint64_t) + sizeof(uint32_t) + item.fullPath.size() * sizeof(wchar_t);
        if (payloadBytes > kMaxWireMessageBytes - kWireHeaderBytes - itemBytes)
            return false;
        payloadBytes += itemBytes;
    }

    out.reserve(kWireHeaderBytes + payloadBytes);
    WireWriter w(out);
    w.WriteHeader(MessageType::QueryReply, static_cast<uint32_t>(payloadBytes));
    w.WriteU32(msg.requestId);
    w.WriteU64(msg.totalMatches);
    w.WriteU32(static_cast<uint32_t>(msg.items.size()));
    for (const QueryReplyItem& item : msg.items) {
        w.WriteU32(item.flags);
        w.WriteU64(item.size);
        w.WriteU64(item.lastWrite);
        w.WriteWString(item.fullPath);
    }
    return true;
}

bool EncodeStatusReply(const StatusReplyMsg& msg, std::vector<uint8_t>& out, uint32_t wireProtocol)
{
    constexpr uint32_t kPayloadV1 = sizeof(uint32_t) + sizeof(uint32_t) + sizeof(uint64_t) + sizeof(uint32_t);
    constexpr uint32_t kPayloadV2 = kPayloadV1 + sizeof(uint32_t) + sizeof(uint32_t);
    const bool extended = wireProtocol >= 2u;
    const uint32_t payload = extended ? kPayloadV2 : kPayloadV1;
    out.reserve(kWireHeaderBytes + payload);
    WireWriter w(out);
    w.WriteHeader(MessageType::StatusReply, payload);
    w.WriteU32(static_cast<uint32_t>(msg.state));
    w.WriteU32(msg.volumes);
    w.WriteU64(msg.files);
    w.WriteU32(msg.lastError);
    if (extended) {
        w.WriteU32(msg.protocolVersion);
        w.WriteU32(msg.serviceBuild);
    }
    return true;
}

bool PeekMessageType(const uint8_t* data, size_t size, MessageType& typeOut)
{
    if (!data || size < kWireHeaderBytes || size > kMaxWireMessageBytes)
        return false;
    WireReader r(data, size);
    uint32_t version = 0;
    uint16_t typeRaw = 0;
    uint16_t reserved = 0;
    uint32_t payloadBytes = 0;
    if (!r.ReadU32(version) || !r.ReadU16(typeRaw) || !r.ReadU16(reserved) || !r.ReadU32(payloadBytes))
        return false;
    if (version != kWireHeaderVersion || reserved != 0 || payloadBytes != r.Remaining())
        return false;
    switch (static_cast<MessageType>(typeRaw)) {
    case MessageType::QueryRequest:
    case MessageType::StatusRequest:
    case MessageType::OpenedRequest:
    case MessageType::ClientHello:
    case MessageType::QueryReply:
    case MessageType::StatusReply: typeOut = static_cast<MessageType>(typeRaw); return true;
    }
    return false;
}

bool DecodeQueryRequest(const uint8_t* data, size_t size, QueryRequestMsg& out)
{
    out = {};
    if (!data || size < kWireHeaderBytes || size > kMaxWireMessageBytes)
        return false;
    WireReader r(data, size);
    if (!ValidateWireHeader(r, MessageType::QueryRequest))
        return false;
    if (!r.ReadU32(out.requestId) || !r.ReadU32(out.maxResults) || !r.ReadU32(out.flags) || !r.ReadWString(kMaxQueryTextChars, out.text))
        return false;
    return r.AtEnd();
}

bool DecodeStatusRequest(const uint8_t* data, size_t size)
{
    if (!data || size != kWireHeaderBytes)
        return false;
    WireReader r(data, size);
    return ValidateWireHeader(r, MessageType::StatusRequest) && r.AtEnd();
}

bool DecodeOpenedRequest(const uint8_t* data, size_t size, OpenedRequestMsg& out)
{
    out = {};
    if (!data || size < kWireHeaderBytes + sizeof(uint32_t) || size > kMaxWireMessageBytes)
        return false;
    WireReader r(data, size);
    if (!ValidateWireHeader(r, MessageType::OpenedRequest))
        return false;
    if (!r.ReadWString(kMaxPathChars, out.path) || out.path.empty())
        return false;
    return r.AtEnd();
}

bool DecodeClientHello(const uint8_t* data, size_t size, ClientHelloMsg& out)
{
    out = {};
    if (!data || size < kWireHeaderBytes + sizeof(uint32_t) || size > kMaxWireMessageBytes)
        return false;
    WireReader r(data, size);
    if (!ValidateWireHeader(r, MessageType::ClientHello))
        return false;
    if (!r.ReadU32(out.protocolVersion) || out.protocolVersion == 0)
        return false;
    // Allow trailing extension bytes from future clients.
    return true;
}

bool DecodeQueryReply(const uint8_t* data, size_t size, QueryReplyMsg& out)
{
    out = {};
    if (!data || size < kWireHeaderBytes || size > kMaxWireMessageBytes)
        return false;
    WireReader r(data, size);
    if (!ValidateWireHeader(r, MessageType::QueryReply))
        return false;
    uint32_t itemCount = 0;
    if (!r.ReadU32(out.requestId) || !r.ReadU64(out.totalMatches) || !r.ReadU32(itemCount))
        return false;
    if (itemCount > kMaxQueryResults)
        return false;

    out.items.reserve(itemCount);
    for (uint32_t i = 0; i < itemCount; ++i) {
        QueryReplyItem item;
        if (!r.ReadU32(item.flags) || !r.ReadU64(item.size) || !r.ReadU64(item.lastWrite) || !r.ReadWString(kMaxPathChars, item.fullPath))
            return false;
        out.items.push_back(std::move(item));
    }
    return r.AtEnd();
}

bool DecodeStatusReply(const uint8_t* data, size_t size, StatusReplyMsg& out)
{
    out = {};
    if (!data || size < kWireHeaderBytes || size > kMaxWireMessageBytes)
        return false;
    WireReader r(data, size);
    if (!ValidateWireHeader(r, MessageType::StatusReply))
        return false;
    uint32_t stateRaw = 0;
    if (!r.ReadU32(stateRaw) || !r.ReadU32(out.volumes) || !r.ReadU64(out.files) || !r.ReadU32(out.lastError))
        return false;
    if (stateRaw > static_cast<uint32_t>(IndexerState::Ready))
        return false;
    out.state = static_cast<IndexerState>(stateRaw);
    if (r.AtEnd()) {
        // Legacy v1 service reply: no build/protocol suffix.
        out.protocolVersion = kProtocolVersionV1;
        out.serviceBuild = 0;
        return true;
    }
    if (r.Remaining() < sizeof(uint32_t) * 2u)
        return false;
    if (!r.ReadU32(out.protocolVersion) || !r.ReadU32(out.serviceBuild) || out.protocolVersion == 0)
        return false;
    // Allow future trailing fields when wire protocol evolves.
    return true;
}

bool SendPipeMessage(HANDLE pipe, OVERLAPPED& ov, HANDLE stopEvent, DWORD timeoutMs, const std::vector<uint8_t>& msg, DWORD* errorOut)
{
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE || ov.hEvent == nullptr || msg.empty() || msg.size() > kMaxWireMessageBytes) {
        if (errorOut)
            *errorOut = ERROR_INVALID_PARAMETER;
        return false;
    }

    ResetOverlapped(ov);
    DWORD written = 0;
    DWORD err = ERROR_SUCCESS;
    if (WriteFile(pipe, msg.data(), static_cast<DWORD>(msg.size()), nullptr, &ov)) {
        if (!GetOverlappedResult(pipe, &ov, &written, FALSE))
            err = GetLastError();
    } else {
        err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            if (!WaitOverlappedPipe(pipe, ov, stopEvent, timeoutMs, written, err)) {
                if (errorOut)
                    *errorOut = err;
                return false;
            }
        }
    }
    if (err != ERROR_SUCCESS || written != msg.size()) {
        if (errorOut)
            *errorOut = err != ERROR_SUCCESS ? err : ERROR_WRITE_FAULT;
        return false;
    }
    return true;
}

bool ReceivePipeMessage(HANDLE pipe, OVERLAPPED& ov, HANDLE stopEvent, DWORD timeoutMs, std::vector<uint8_t>& msgOut, DWORD* errorOut)
{
    auto fail = [errorOut](DWORD err) {
        if (errorOut)
            *errorOut = err;
        return false;
    };
    msgOut.clear();
    if (errorOut)
        *errorOut = ERROR_SUCCESS;
    if (pipe == nullptr || pipe == INVALID_HANDLE_VALUE || ov.hEvent == nullptr)
        return fail(ERROR_INVALID_PARAMETER);

    std::vector<uint8_t> chunk(16u * 1024u);
    const ULONGLONG deadline = timeoutMs == INFINITE ? 0 : (GetTickCount64() + timeoutMs);
    DWORD err = ERROR_SUCCESS;

    do {
        if (stopEvent != nullptr && WaitForSingleObject(stopEvent, 0) != WAIT_TIMEOUT)
            return fail(ERROR_OPERATION_ABORTED);
        DWORD readBytes = 0;
        if (!ReadPipeChunk(pipe, ov, stopEvent, RemainingMs(deadline, timeoutMs), chunk, readBytes, err))
            return fail(err);
        if (readBytes > kMaxWireMessageBytes - msgOut.size())
            return fail(ERROR_INSUFFICIENT_BUFFER);
        msgOut.insert(msgOut.end(), chunk.begin(), chunk.begin() + readBytes);
        if (err == ERROR_MORE_DATA && timeoutMs != INFINITE && RemainingMs(deadline, timeoutMs) == 0)
            return fail(ERROR_TIMEOUT);
    } while (err == ERROR_MORE_DATA);

    return msgOut.empty() ? fail(ERROR_NO_DATA) : true;
}

} // namespace atrium::index
