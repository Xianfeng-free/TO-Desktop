// Named-pipe server for \\.\pipe\AtriumIndexer with client impersonation and privacy context resolution.
#pragma once

#include "index_protocol.h"
#include "query.h"

#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace atrium::index {

struct PipeServerConfig {
    std::wstring pipeName = kIndexerPipeName;
    bool useProductionSecurity = true;
    size_t workerCount = 4;
    DWORD idleTimeoutMs = 15000;
    std::function<QueryReplyMsg(const QueryRequestMsg&, const QueryContext&)> onQuery;
    std::function<StatusReplyMsg()> onStatus;
    std::function<void(const OpenedRequestMsg&, const QueryContext&)> onOpened;
    std::function<void(std::wstring_view)> logFn;
};

class PipeServer {
public:
    explicit PipeServer(PipeServerConfig config);
    ~PipeServer();

    PipeServer(const PipeServer&) = delete;
    PipeServer& operator=(const PipeServer&) = delete;

    bool Start(DWORD* errorOut = nullptr);
    void Stop();

private:
    HANDLE CreatePipeInstance(bool firstInstance, PSECURITY_DESCRIPTOR sd, DWORD* errorOut) const;
    void RunWorker(HANDLE initialPipe);
    void ServeConnectedClient(HANDLE pipe, OVERLAPPED& ov) const;
    bool HandleRequestMessage(HANDLE pipe, OVERLAPPED& ov, const std::vector<uint8_t>& raw, std::optional<QueryContext>& cachedPrivacyCtx,
                              uint32_t& clientProtocol) const;
    QueryContext ResolveClientPrivacyContext(HANDLE pipe) const;

    PipeServerConfig config_;
    HANDLE stopEvent_ = nullptr;
    PSECURITY_DESCRIPTOR sd_ = nullptr;
    std::vector<std::thread> workers_;
    bool running_ = false;
};

} // namespace atrium::index
