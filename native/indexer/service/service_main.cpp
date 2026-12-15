// AtriumIndexer.exe entry point: Windows SCM service, --install, --uninstall, and --console modes.
#include "index_cache.h"
#include "index_protocol.h"
#include "ntfs_volume.h"
#include "pipe_server.h"
#include "service/indexer_log.h"
#include "volume_manager.h"

#include <windows.h>

#include <dbt.h>
#include <shlobj.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace {

using namespace atrium::index;

constexpr int kExitOk = 0;
constexpr int kExitNotElevated = 2;
constexpr int kExitFailure = 3;

struct ScopedScHandle {
    SC_HANDLE handle = nullptr;
    explicit ScopedScHandle(SC_HANDLE h) : handle(h) {}
    ~ScopedScHandle()
    {
        if (handle != nullptr)
            CloseServiceHandle(handle);
    }
    ScopedScHandle(const ScopedScHandle&) = delete;
    ScopedScHandle& operator=(const ScopedScHandle&) = delete;
};

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
std::mutex g_stopEventMutex;
HANDLE g_stopEvent = nullptr;
std::atomic<DWORD> g_checkPoint{1};
std::mutex g_activeManagerMutex;
VolumeManager* g_activeManager = nullptr;

void SignalGlobalStopEvent()
{
    std::lock_guard lock(g_stopEventMutex);
    if (g_stopEvent != nullptr)
        SetEvent(g_stopEvent);
}

struct ScopedConsoleCtrlHandler {
    PHANDLER_ROUTINE handler = nullptr;
    bool installed = false;
    explicit ScopedConsoleCtrlHandler(PHANDLER_ROUTINE fn) : handler(fn), installed(SetConsoleCtrlHandler(fn, TRUE) != FALSE) {}
    ~ScopedConsoleCtrlHandler()
    {
        if (installed)
            SetConsoleCtrlHandler(handler, FALSE);
    }
    ScopedConsoleCtrlHandler(const ScopedConsoleCtrlHandler&) = delete;
    ScopedConsoleCtrlHandler& operator=(const ScopedConsoleCtrlHandler&) = delete;
};

// GUID_DEVINTERFACE_VOLUME {53f5630d-b6bf-11d0-94f2-00a0c91efb8b}
constexpr GUID kGuidDevInterfaceVolume = {0x53f5630d, 0xb6bf, 0x11d0, {0x94, 0xf2, 0x00, 0xa0, 0xc9, 0x1e, 0xfb, 0x8b}};

void WriteStderrUtf8(std::wstring_view text)
{
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0)
        return;
    std::string utf8(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), utf8.data(), bytes, nullptr, nullptr);
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err != nullptr && err != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(err, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
}

std::wstring CurrentExePath()
{
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0)
            return {};
        if (len < buf.size()) {
            buf.resize(len);
            return buf;
        }
        if (buf.size() >= 32768)
            return {};
        buf.resize(buf.size() * 2);
    }
}

void ReportServiceState(DWORD state, DWORD exitCode = NO_ERROR, DWORD waitHintMs = 0)
{
    if (g_statusHandle == nullptr)
        return;
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwWin32ExitCode = exitCode;
    status.dwWaitHint = waitHintMs;
    if (state == SERVICE_RUNNING)
        status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    if (state == SERVICE_RUNNING || state == SERVICE_STOPPED)
        status.dwCheckPoint = 0;
    else
        status.dwCheckPoint = g_checkPoint.fetch_add(1, std::memory_order_relaxed);
    SetServiceStatus(g_statusHandle, &status);
}

void DispatchServiceDeviceEvent(DWORD eventType, LPVOID eventData)
{
    std::lock_guard lock(g_activeManagerMutex);
    if (g_activeManager == nullptr)
        return;

    const auto* hdr = static_cast<const DEV_BROADCAST_HDR*>(eventData);
    if (hdr != nullptr && hdr->dbch_devicetype == DBT_DEVTYP_VOLUME && hdr->dbch_size >= sizeof(DEV_BROADCAST_VOLUME)) {
        const auto* vol = reinterpret_cast<const DEV_BROADCAST_VOLUME*>(hdr);
        const DWORD mask = vol->dbcv_unitmask;
        for (int i = 0; i < 26; ++i) {
            if ((mask & (1u << static_cast<unsigned>(i))) == 0)
                continue;
            const auto letter = static_cast<wchar_t>(L'A' + i);
            if (eventType == DBT_DEVICEQUERYREMOVE)
                g_activeManager->NotifyVolumeQueryRemove(letter);
            else if (eventType == DBT_DEVICEQUERYREMOVEFAILED)
                g_activeManager->NotifyVolumeQueryRemoveFailed(letter);
            else if (eventType == DBT_DEVICEREMOVEPENDING || eventType == DBT_DEVICEREMOVECOMPLETE)
                g_activeManager->NotifyVolumeRemoved(letter);
            else if (eventType == DBT_DEVICEARRIVAL)
                g_activeManager->NotifyVolumeArrival();
        }
        return;
    }

    if (eventType == DBT_DEVICEARRIVAL || eventType == DBT_DEVICEREMOVECOMPLETE)
        g_activeManager->NotifyVolumeArrival();
}

DWORD WINAPI ServiceControlHandler(DWORD control, DWORD eventType, LPVOID eventData, LPVOID /*context*/)
{
    if (control == SERVICE_CONTROL_STOP || control == SERVICE_CONTROL_SHUTDOWN) {
        ReportServiceState(SERVICE_STOP_PENDING, NO_ERROR, 10000);
        SignalGlobalStopEvent();
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_DEVICEEVENT) {
        DispatchServiceDeviceEvent(eventType, eventData);
        return NO_ERROR;
    }
    if (control == SERVICE_CONTROL_INTERROGATE)
        return NO_ERROR;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType)
{
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT) {
        SignalGlobalStopEvent();
        return TRUE;
    }
    return FALSE;
}

QueryReplyMsg BuildQueryReply(const VolumeManager& mgr, const QueryRequestMsg& req, const QueryContext& ctx)
{
    QueryContext reqCtx = ctx;
    if ((req.flags & kQueryFlagSortNewest) != 0)
        reqCtx.sortMode = QuerySortMode::NewestFirst;
    const SearchResult sr = mgr.Query(req.text, req.maxResults, reqCtx);
    QueryReplyMsg reply;
    reply.requestId = req.requestId;
    reply.totalMatches = sr.totalMatches;
    reply.items.reserve(sr.items.size());
    for (const SearchHit& h : sr.items) {
        QueryReplyItem item;
        item.flags = h.folder ? kItemFlagFolder : 0u;
        item.size = h.size;
        item.lastWrite = h.lastWrite;
        item.fullPath = h.path;
        reply.items.push_back(std::move(item));
    }
    return reply;
}

bool WaitForServiceState(SC_HANDLE svc, DWORD desiredState, DWORD timeoutMs)
{
    HANDLE timer = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    bool reached = false;
    while (GetTickCount64() < deadline) {
        SERVICE_STATUS_PROCESS ssp{};
        DWORD bytes = 0;
        if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes))
            break;
        if (ssp.dwCurrentState == desiredState) {
            reached = true;
            break;
        }
        if (timer != nullptr)
            WaitForSingleObject(timer, 150);
    }
    if (timer != nullptr)
        CloseHandle(timer);
    return reached;
}

// The service's own copy, where only administrators write. A LocalSystem service must not run a
// binary its user can replace, and Atrium itself lives in a folder its user owns. The folder comes
// from the registry (not %ProgramFiles%, which the elevated caller's environment could point anywhere).
std::filesystem::path ServiceBinaryPath()
{
    PWSTR programFiles = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programFiles)) || programFiles == nullptr)
        return {};
    std::filesystem::path dir(programFiles);
    CoTaskMemFree(programFiles);
    return dir / L"Atrium" / L"Indexer" / L"AtriumIndexer.exe";
}

// Stops the installed service, if any, and waits for its process to exit so its binary can be replaced in place.
bool StopInstalledService(SC_HANDLE scm)
{
    const ScopedScHandle svc(OpenServiceW(scm, kIndexerServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS));
    if (svc.handle == nullptr)
        return GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST;

    SERVICE_STATUS_PROCESS ssp{};
    DWORD bytes = 0;
    if (!QueryServiceStatusEx(svc.handle, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &bytes))
        return false;

    const DWORD oldPid = ssp.dwProcessId;
    if (ssp.dwCurrentState != SERVICE_STOPPED) {
        if (ssp.dwCurrentState != SERVICE_STOP_PENDING) {
            SERVICE_STATUS status{};
            if (!ControlService(svc.handle, SERVICE_CONTROL_STOP, &status)) {
                const DWORD err = GetLastError();
                if (err != ERROR_SERVICE_NOT_ACTIVE && err != ERROR_SERVICE_CANNOT_ACCEPT_CTRL)
                    return false;
            }
        }
        if (!WaitForServiceState(svc.handle, SERVICE_STOPPED, 20000))
            return false;
    }

    if (oldPid != 0) {
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, oldPid);
        if (proc != nullptr) {
            WaitForSingleObject(proc, 10000);
            CloseHandle(proc);
        }
    }
    return true;
}

void RemoveServiceBinary()
{
    const std::filesystem::path target = ServiceBinaryPath();
    if (target.empty())
        return;
    if (!DeleteFileW(target.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
        MoveFileExW(target.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT); // still running: gone at the next start
    RemoveDirectoryW(target.parent_path().c_str());
    RemoveDirectoryW(target.parent_path().parent_path().c_str()); // \Atrium, if nothing else is in it
}

int RunInstall()
{
    if (!IsProcessElevated()) {
        WriteStderrUtf8(L"AtriumIndexer --install requires administrator privileges.\n");
        return kExitNotElevated;
    }

    const std::wstring exePath = CurrentExePath();
    const std::filesystem::path target = ServiceBinaryPath();
    if (exePath.empty() || target.empty())
        return kExitFailure;

    const ScopedScHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE | SC_MANAGER_CONNECT));
    if (scm.handle == nullptr)
        return kExitFailure;
    if (!StopInstalledService(scm.handle)) {
        WriteStderrUtf8(L"AtriumIndexer --install could not stop the existing service.\n");
        return kExitFailure;
    }
    DWORD copyErr = ERROR_SUCCESS;
    if (!ReplaceBinaryFileAtomically(exePath, target.wstring(), &copyErr)) {
        WriteStderrUtf8(L"AtriumIndexer --install could not replace the service binary in Program Files (error=" + std::to_wstring(copyErr) + L").\n");
        return kExitFailure;
    }
    // Preserve compatible cache files across upgrades; remove only caches from incompatible format versions.
    PruneIncompatibleCacheFiles(DefaultCacheDirectory());
    const std::wstring binPath = L"\"" + target.wstring() + L"\" --service";

    ScopedScHandle svc(CreateServiceW(scm.handle, kIndexerServiceName, kIndexerServiceDisplayName, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS,
                                      SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, binPath.c_str(), nullptr, nullptr, nullptr, nullptr, nullptr));
    if (svc.handle == nullptr) {
        if (GetLastError() != ERROR_SERVICE_EXISTS)
            return kExitFailure;
        svc.handle = OpenServiceW(scm.handle, kIndexerServiceName, SERVICE_ALL_ACCESS);
        if (svc.handle == nullptr)
            return kExitFailure;
        if (!ChangeServiceConfigW(svc.handle, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL, binPath.c_str(), nullptr, nullptr, nullptr,
                                  nullptr, nullptr, kIndexerServiceDisplayName)) {
            return kExitFailure;
        }
    }

    SERVICE_DELAYED_AUTO_START_INFO delayed{};
    delayed.fDelayedAutostart = TRUE;
    ChangeServiceConfig2W(svc.handle, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);

    wchar_t descText[] = L"Indexes local disks for instant file search in Atrium Desktop.";
    SERVICE_DESCRIPTIONW desc{};
    desc.lpDescription = descText;
    ChangeServiceConfig2W(svc.handle, SERVICE_CONFIG_DESCRIPTION, &desc);

    SC_ACTION actions[3] = {
        {SC_ACTION_RESTART, 5000},
        {SC_ACTION_RESTART, 15000},
        {SC_ACTION_RESTART, 60000},
    };
    SERVICE_FAILURE_ACTIONSW failure{};
    failure.dwResetPeriod = 86400;
    failure.cActions = 3;
    failure.lpsaActions = actions;
    ChangeServiceConfig2W(svc.handle, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);

    if (!StartServiceW(svc.handle, 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        return kExitFailure;
    if (!WaitForServiceState(svc.handle, SERVICE_RUNNING, 15000))
        return kExitFailure;
    return kExitOk;
}

int RunUninstall()
{
    if (!IsProcessElevated()) {
        WriteStderrUtf8(L"AtriumIndexer --uninstall requires administrator privileges.\n");
        return kExitNotElevated;
    }

    const ScopedScHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (scm.handle == nullptr)
        return kExitFailure;

    const ScopedScHandle svc(OpenServiceW(scm.handle, kIndexerServiceName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE));
    if (svc.handle != nullptr) {
        SERVICE_STATUS status{};
        ControlService(svc.handle, SERVICE_CONTROL_STOP, &status);
        WaitForServiceState(svc.handle, SERVICE_STOPPED, 15000);
        if (!DeleteService(svc.handle) && GetLastError() != ERROR_SERVICE_MARKED_FOR_DELETE)
            return kExitFailure;
    } else if (GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) {
        return kExitFailure;
    }

    RemoveServiceBinary();
    const std::wstring dataDir = DefaultCacheDirectory();
    if (!dataDir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(std::filesystem::path(dataDir), ec);
    }
    return kExitOk;
}

int RunIndexerEngine(const VolumeManagerConfig& vmConfig, bool isService, const std::wstring& logDir)
{
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    InitIndexerLog(logDir, !isService);
    WriteIndexerLog(std::wstring(isService ? L"AtriumIndexer starting in service mode (build=" : L"AtriumIndexer starting in console mode (build=") +
                    std::to_wstring(kIndexerBuild) + L", protocol=" + std::to_wstring(kProtocolVersion) + L").");

    HANDLE localStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (localStopEvent == nullptr) {
        CloseIndexerLog();
        return kExitFailure;
    }
    {
        std::lock_guard lock(g_stopEventMutex);
        g_stopEvent = localStopEvent;
    }

    VolumeManagerConfig cfg = vmConfig;
    cfg.logFn = [](std::wstring_view msg) { WriteIndexerLog(msg); };
    VolumeManager manager(std::move(cfg));

    PipeServerConfig pipeCfg;
    pipeCfg.pipeName = kIndexerPipeName;
    pipeCfg.useProductionSecurity = true;
    pipeCfg.workerCount = 4;
    pipeCfg.onQuery = [&manager](const QueryRequestMsg& req, const QueryContext& ctx) { return BuildQueryReply(manager, req, ctx); };
    pipeCfg.onStatus = [&manager]() { return manager.GetStatus(); };
    pipeCfg.onOpened = [&manager](const OpenedRequestMsg& msg, const QueryContext& ctx) { manager.NoteOpened(msg.path, ctx); };
    pipeCfg.logFn = [](std::wstring_view msg) { WriteIndexerLog(msg); };

    PipeServer server(std::move(pipeCfg));
    DWORD pipeErr = ERROR_SUCCESS;
    if (!server.Start(&pipeErr)) {
        WriteIndexerLog(L"Failed to create named pipe (win32Error=" + std::to_wstring(pipeErr) + L").");
        {
            std::lock_guard lock(g_stopEventMutex);
            g_stopEvent = nullptr;
        }
        CloseHandle(localStopEvent);
        CloseIndexerLog();
        return kExitFailure;
    }

    manager.Start();
    HDEVNOTIFY devNotify = nullptr;
    if (isService) {
        {
            std::lock_guard lock(g_activeManagerMutex);
            g_activeManager = &manager;
        }
        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        filter.dbcc_classguid = kGuidDevInterfaceVolume;
        devNotify = RegisterDeviceNotificationW(g_statusHandle, &filter, DEVICE_NOTIFY_SERVICE_HANDLE);
        ReportServiceState(SERVICE_RUNNING);
    }

    WaitForSingleObject(localStopEvent, INFINITE);
    WriteIndexerLog(L"Shutdown signal received; stopping pipe server and volume workers.");

    if (devNotify != nullptr)
        UnregisterDeviceNotification(devNotify);
    {
        std::lock_guard lock(g_activeManagerMutex);
        g_activeManager = nullptr;
    }
    if (isService) {
        ReportServiceState(SERVICE_STOP_PENDING, NO_ERROR, 10000);
        HANDLE stopDoneEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (stopDoneEvent != nullptr) {
            std::thread stopThread([&server, &manager, stopDoneEvent] {
                server.Stop();
                manager.Stop();
                SetEvent(stopDoneEvent);
            });
            while (WaitForSingleObject(stopDoneEvent, 2000) == WAIT_TIMEOUT)
                ReportServiceState(SERVICE_STOP_PENDING, NO_ERROR, 10000);
            stopThread.join();
            CloseHandle(stopDoneEvent);
        } else {
            server.Stop();
            manager.Stop();
        }
    } else {
        server.Stop();
        manager.Stop();
    }
    {
        std::lock_guard lock(g_stopEventMutex);
        g_stopEvent = nullptr;
    }
    CloseHandle(localStopEvent);
    WriteIndexerLog(L"AtriumIndexer stopped cleanly.");
    CloseIndexerLog();
    return kExitOk;
}

void WINAPI ServiceMain(DWORD /*argc*/, LPWSTR* /*argv*/)
{
    g_statusHandle = RegisterServiceCtrlHandlerExW(kIndexerServiceName, ServiceControlHandler, nullptr);
    if (g_statusHandle == nullptr)
        return;

    ReportServiceState(SERVICE_START_PENDING, NO_ERROR, 5000);
    VolumeManagerConfig cfg;
    cfg.cacheDir = DefaultCacheDirectory();
    const IndexerServiceConfig svcCfg = LoadIndexerServiceConfig(cfg.cacheDir);
    cfg.useCache = true;
    cfg.allowCreateJournal = true;
    cfg.backgroundIoPriority = true;
    cfg.trimWorkingSetWhenReady = true;
    cfg.indexRemovableVolumes = svcCfg.indexRemovableVolumes;

    const int rc = RunIndexerEngine(cfg, true, cfg.cacheDir);
    ReportServiceState(SERVICE_STOPPED, rc == kExitOk ? NO_ERROR : ERROR_GEN_FAILURE);
}

int RunConsole(int argc, wchar_t** argv)
{
    if (!IsProcessElevated()) {
        WriteStderrUtf8(L"AtriumIndexer --console requires administrator privileges for NTFS access.\n");
        return kExitNotElevated;
    }

    SetConsoleOutputCP(CP_UTF8);
    const ScopedConsoleCtrlHandler ctrlHandler(ConsoleCtrlHandler);

    VolumeManagerConfig cfg;
    cfg.cacheDir = DefaultCacheDirectory();
    const IndexerServiceConfig svcCfg = LoadIndexerServiceConfig(cfg.cacheDir);
    cfg.useCache = true;
    cfg.allowCreateJournal = true;
    cfg.backgroundIoPriority = true;
    cfg.trimWorkingSetWhenReady = true;
    cfg.indexRemovableVolumes = svcCfg.indexRemovableVolumes;
    std::wstring logDir = cfg.cacheDir;

    for (int i = 2; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--no-cache") {
            cfg.useCache = false;
        } else if (arg == L"--no-removable") {
            cfg.indexRemovableVolumes = false;
        } else if (arg == L"--removable") {
            cfg.indexRemovableVolumes = true;
        } else if (arg == L"--read-only") {
            cfg.useCache = false;
            cfg.allowCreateJournal = false;
            logDir.clear();
        } else if (arg == L"--cache-dir" && i + 1 < argc) {
            cfg.cacheDir = argv[++i];
            if (logDir == DefaultCacheDirectory())
                logDir = cfg.cacheDir;
        } else if (arg == L"--log-dir" && i + 1 < argc) {
            logDir = argv[++i];
        }
    }

    return RunIndexerEngine(cfg, false, logDir);
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) {
        WriteStderrUtf8(L"Usage: AtriumIndexer.exe [--install | --uninstall | --service | --console]\n");
        return kExitFailure;
    }

    const std::wstring_view mode(argv[1]);
    if (mode == L"--install")
        return RunInstall();
    if (mode == L"--uninstall")
        return RunUninstall();
    if (mode == L"--console")
        return RunConsole(argc, argv);
    if (mode == L"--service") {
        wchar_t svcName[] = L"AtriumIndexer";
        SERVICE_TABLE_ENTRYW table[2] = {{svcName, ServiceMain}, {nullptr, nullptr}};
        return StartServiceCtrlDispatcherW(table) ? kExitOk : kExitFailure;
    }

    WriteStderrUtf8(L"Unknown option. Use --install, --uninstall, --service, or --console.\n");
    return kExitFailure;
}
