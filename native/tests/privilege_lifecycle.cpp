#include "guard_process.h"
#include "launch_args.h"
#include "lifecycle_server.h"
#include "settings.h"
#include "settings_server.h"
#include "shell/process_integrity.h"
#include "utf8_util.h"
#include "win32_path.h"

#include <gtest/gtest.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace {

namespace json = winrt::Windows::Data::Json;
namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    explicit TempDir(const wchar_t* prefix)
    {
        wchar_t base[MAX_PATH]{};
        GetTempPathW(MAX_PATH, base);
        path = fs::path(base) / (std::wstring(prefix) + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::error_code ec;
        fs::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

struct HandleCloser {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~HandleCloser()
    {
        if (handle != INVALID_HANDLE_VALUE && handle != nullptr)
            CloseHandle(handle);
    }
    HandleCloser() = default;
    HandleCloser(const HandleCloser&) = delete;
    HandleCloser& operator=(const HandleCloser&) = delete;
};

struct LocalMemGuard {
    HLOCAL ptr = nullptr;
    ~LocalMemGuard()
    {
        if (ptr)
            LocalFree(ptr);
    }
    LocalMemGuard() = default;
    LocalMemGuard(const LocalMemGuard&) = delete;
    LocalMemGuard& operator=(const LocalMemGuard&) = delete;
};

struct StopThreadGuard {
    HANDLE stopEvent = nullptr;
    std::thread th;
    ~StopThreadGuard()
    {
        if (stopEvent)
            SetEvent(stopEvent);
        if (th.joinable())
            th.join();
    }
    StopThreadGuard() = default;
    StopThreadGuard(const StopThreadGuard&) = delete;
    StopThreadGuard& operator=(const StopThreadGuard&) = delete;
};

template<class Server> bool WaitReady(const Server& server)
{
    const ULONGLONG deadline = GetTickCount64() + 5000;
    while (!server.Ready()) {
        if (GetTickCount64() >= deadline)
            return false;
        std::this_thread::yield();
    }
    return true;
}

HANDLE ConnectMessagePipe(const std::wstring& pipeName)
{
    const ULONGLONG deadline = GetTickCount64() + 5000;
    for (;;) {
        HANDLE h = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD mode = PIPE_READMODE_MESSAGE;
            if (!SetNamedPipeHandleState(h, &mode, nullptr, nullptr)) {
                CloseHandle(h);
                return INVALID_HANDLE_VALUE;
            }
            return h;
        }
        const DWORD err = GetLastError();
        if (GetTickCount64() >= deadline)
            return INVALID_HANDLE_VALUE;
        if (err == ERROR_PIPE_BUSY || err == ERROR_FILE_NOT_FOUND)
            WaitNamedPipeW(pipeName.c_str(), 100);
        else
            return INVALID_HANDLE_VALUE;
    }
}

bool TransactJson(HANDLE pipe, const json::JsonObject& req, json::JsonObject& out)
{
    const std::string payload = atrium::WideToUtf8(std::wstring(req.Stringify()));
    DWORD written = 0;
    if (!WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) || written != payload.size())
        return false;
    std::string reply;
    std::string chunk(16 * 1024, '\0');
    for (;;) {
        DWORD read = 0;
        const bool ok = ReadFile(pipe, chunk.data(), static_cast<DWORD>(chunk.size()), &read, nullptr) != FALSE;
        const DWORD err = ok ? ERROR_SUCCESS : GetLastError();
        if (!ok && err != ERROR_MORE_DATA)
            return false;
        reply.append(chunk.data(), read);
        if (err != ERROR_MORE_DATA)
            break;
    }
    return json::JsonObject::TryParse(atrium::Utf8ToWide(reply), out);
}

TEST(PrivilegeLifecycleTest, IntegrityAndPrivilegeClassification)
{
    using namespace atrium;
    EXPECT_EQ(CompareIntegrity(0, SECURITY_MANDATORY_MEDIUM_RID), IntegrityRelation::Unknown) << "CompareIntegrity(0, medium) is Unknown";
    EXPECT_EQ(CompareIntegrity(SECURITY_MANDATORY_MEDIUM_RID, 0), IntegrityRelation::Unknown) << "CompareIntegrity(medium, 0) is Unknown";
    EXPECT_EQ(CompareIntegrity(SECURITY_MANDATORY_MEDIUM_RID, SECURITY_MANDATORY_HIGH_RID), IntegrityRelation::Lower)
        << "CompareIntegrity(medium, high) is Lower";
    EXPECT_EQ(CompareIntegrity(SECURITY_MANDATORY_HIGH_RID, SECURITY_MANDATORY_HIGH_RID), IntegrityRelation::Equal) << "CompareIntegrity(high, high) is Equal";
    EXPECT_EQ(CompareIntegrity(SECURITY_MANDATORY_HIGH_RID, SECURITY_MANDATORY_MEDIUM_RID), IntegrityRelation::Higher)
        << "CompareIntegrity(high, medium) is Higher";

    ProcessSecurityContext stdUser;
    stdUser.integrityRid = SECURITY_MANDATORY_MEDIUM_RID;
    stdUser.userSid = L"S-1-5-21-1000-1";
    stdUser.isElevated = false;
    stdUser.valid = true;

    ProcessSecurityContext elevSameUser;
    elevSameUser.integrityRid = SECURITY_MANDATORY_HIGH_RID;
    elevSameUser.userSid = L"S-1-5-21-1000-1";
    elevSameUser.isElevated = true;
    elevSameUser.valid = true;

    ProcessSecurityContext elevOtherUser;
    elevOtherUser.integrityRid = SECURITY_MANDATORY_HIGH_RID;
    elevOtherUser.userSid = L"S-1-5-21-1000-2";
    elevOtherUser.isElevated = true;
    elevOtherUser.valid = true;

    ProcessSecurityContext invalid;

    EXPECT_EQ(ClassifyPrivilegeMode(stdUser, stdUser), PrivilegeMode::Standard) << "Standard privilege mode classified";
    EXPECT_FALSE(CanDeElevateToShell(PrivilegeMode::Standard)) << "Standard cannot de-elevate";
    EXPECT_EQ(std::wstring(PrivilegeModeWireName(PrivilegeMode::Standard)), L"standard") << "Standard wire name";

    EXPECT_EQ(ClassifyPrivilegeMode(elevSameUser, stdUser), PrivilegeMode::ElevatedSplit) << "ElevatedSplit privilege mode classified";
    EXPECT_TRUE(CanDeElevateToShell(PrivilegeMode::ElevatedSplit)) << "ElevatedSplit can de-elevate";
    EXPECT_EQ(std::wstring(PrivilegeModeWireName(PrivilegeMode::ElevatedSplit)), L"elevated_split") << "ElevatedSplit wire name";

    EXPECT_EQ(ClassifyPrivilegeMode(elevSameUser, elevSameUser), PrivilegeMode::ElevatedUnified) << "ElevatedUnified privilege mode classified";
    EXPECT_FALSE(CanDeElevateToShell(PrivilegeMode::ElevatedUnified)) << "ElevatedUnified cannot de-elevate";
    EXPECT_EQ(std::wstring(PrivilegeModeWireName(PrivilegeMode::ElevatedUnified)), L"elevated_unified") << "ElevatedUnified wire name";

    EXPECT_EQ(ClassifyPrivilegeMode(elevOtherUser, stdUser), PrivilegeMode::CrossAccountElevated) << "CrossAccountElevated privilege mode classified";
    EXPECT_FALSE(CanDeElevateToShell(PrivilegeMode::CrossAccountElevated)) << "CrossAccountElevated cannot de-elevate";
    EXPECT_EQ(std::wstring(PrivilegeModeWireName(PrivilegeMode::CrossAccountElevated)), L"cross_account_elevated") << "CrossAccountElevated wire name";

    EXPECT_EQ(ClassifyPrivilegeMode(invalid, stdUser), PrivilegeMode::Unknown) << "Invalid self yields Unknown";
    EXPECT_EQ(ClassifyPrivilegeMode(elevSameUser, invalid), PrivilegeMode::Unknown) << "Invalid shell yields Unknown";
    EXPECT_FALSE(CanDeElevateToShell(PrivilegeMode::Unknown)) << "Unknown cannot de-elevate";
    EXPECT_EQ(std::wstring(PrivilegeModeWireName(PrivilegeMode::Unknown)), L"unknown") << "Unknown wire name";

    EXPECT_TRUE(SelfSecurityContext().valid) << "SelfSecurityContext is valid";
    if (GetShellWindow() != nullptr) {
        const ShellProcessIdentity shell = ResolveShellProcessIdentity();
        EXPECT_TRUE(shell.valid && shell.pid != 0) << "ResolveShellProcessIdentity succeeds when shell window exists";
        EXPECT_NE(CurrentPrivilegeMode(), PrivilegeMode::Unknown) << "CurrentPrivilegeMode is known when shell exists";
    }
}

TEST(PrivilegeLifecycleTest, PipeAndMutexAcls)
{
    using namespace atrium;
    KernelObjectSecurity invalid = KernelObjectSecurity::FromSddl(L"not-valid-sddl");
    EXPECT_TRUE(!invalid.Valid() && invalid.Get() == nullptr) << "invalid SDDL fails closed without returning a SECURITY_ATTRIBUTES";

    const std::wstring emptyPipeSddl = BuildSameUserPipeSddl(L"", true);
    EXPECT_TRUE(emptyPipeSddl.empty()) << "empty user SID produces empty pipe SDDL";

    KernelObjectSecurity pipeSec = KernelObjectSecurity::CreateSameUserPipe();
    ASSERT_TRUE(pipeSec.Valid() && pipeSec.Get() != nullptr) << "CreateSameUserPipe succeeds";

    const std::wstring pipeName = L"\\\\.\\pipe\\Atrium.AclTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    HandleCloser server;
    server.handle = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                     PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, pipeSec.Get());
    ASSERT_NE(server.handle, INVALID_HANDLE_VALUE) << "CreateNamedPipeW succeeds with same-user pipe ACL";

    PSID ownerSid = nullptr;
    PACL dacl = nullptr;
    LocalMemGuard sd;
    const DWORD secInfoErr =
        GetSecurityInfo(server.handle, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &ownerSid, nullptr, &dacl, nullptr, &sd.ptr);
    wchar_t* ownerSidTextRaw = nullptr;
    const bool converted = secInfoErr == ERROR_SUCCESS && ownerSid != nullptr && ConvertSidToStringSidW(ownerSid, &ownerSidTextRaw) != FALSE;
    LocalMemGuard ownerSidTextGuard;
    ownerSidTextGuard.ptr = ownerSidTextRaw;
    const bool ownerMatchesSelf = converted && ownerSidTextRaw != nullptr && _wcsicmp(ownerSidTextRaw, SelfSecurityContext().userSid.c_str()) == 0;
    EXPECT_TRUE(ownerMatchesSelf) << "pipe owner SID matches current user TokenUser SID";
    EXPECT_TRUE(secInfoErr == ERROR_SUCCESS && dacl != nullptr) << "pipe has explicit DACL";
    if (dacl) {
        ACL_SIZE_INFORMATION info{};
        EXPECT_TRUE(GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation) != FALSE && info.AceCount == 1)
            << "pipe DACL contains exactly one same-user ACE";
        LPVOID rawAce = nullptr;
        if (info.AceCount >= 1 && GetAce(dacl, 0, &rawAce)) {
            const auto* ace = reinterpret_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
            EXPECT_EQ(ace->Header.AceType, ACCESS_ALLOWED_ACE_TYPE) << "pipe ACE is ACCESS_ALLOWED";
            EXPECT_EQ(ace->Mask & GENERIC_ALL, 0U) << "pipe ACE does not grant GENERIC_ALL";
            EXPECT_EQ(ace->Mask & FILE_CREATE_PIPE_INSTANCE, 0U) << "pipe ACE does not grant FILE_CREATE_PIPE_INSTANCE";
            const DWORD required = FILE_GENERIC_READ | FILE_WRITE_DATA | FILE_WRITE_ATTRIBUTES;
            EXPECT_EQ(ace->Mask & required, required) << "pipe ACE grants required duplex client rights";
        }
    }

    HandleCloser hijacker;
    hijacker.handle = CreateNamedPipeW(pipeName.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                       PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 4096, 4096, 0, pipeSec.Get());
    EXPECT_EQ(hijacker.handle, INVALID_HANDLE_VALUE) << "second CreateNamedPipeW(FILE_FLAG_FIRST_PIPE_INSTANCE) is rejected";

    const std::wstring negMultiPipe = pipeName + L".NegMulti";
    constexpr DWORD kMultiOpenMode = PIPE_ACCESS_DUPLEX;
    constexpr DWORD kMultiPipeMode = PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS;
    HandleCloser negFirst;
    negFirst.handle = CreateNamedPipeW(negMultiPipe.c_str(), kMultiOpenMode, kMultiPipeMode, 2, 4096, 4096, 0, pipeSec.Get());
    EXPECT_NE(negFirst.handle, INVALID_HANDLE_VALUE) << "first multi-instance CreateNamedPipeW with tightened ACL succeeds";
    HandleCloser negSecond;
    negSecond.handle = CreateNamedPipeW(negMultiPipe.c_str(), kMultiOpenMode, kMultiPipeMode, 2, 4096, 4096, 0, pipeSec.Get());
    EXPECT_TRUE(negSecond.handle == INVALID_HANDLE_VALUE && GetLastError() == ERROR_ACCESS_DENIED)
        << "second identical CreateNamedPipeW(nMaxInstances=2) without FILE_CREATE_PIPE_INSTANCE is denied";

    const auto& selfCtx = SelfSecurityContext();
    std::wstring allowCreateSddl = L"D:P(A;;0x0012019F;;;" + selfCtx.userSid + L")";
    if (selfCtx.integrityRid >= SECURITY_MANDATORY_MEDIUM_RID)
        allowCreateSddl += L"S:(ML;;NW;;;ME)";
    KernelObjectSecurity allowCreateSec = KernelObjectSecurity::FromSddl(allowCreateSddl);
    EXPECT_TRUE(allowCreateSec.Valid()) << "FromSddl with FILE_CREATE_PIPE_INSTANCE (0x0012019F) succeeds";
    if (allowCreateSec.Valid()) {
        const std::wstring posMultiPipe = pipeName + L".PosMulti";
        HandleCloser posFirst;
        posFirst.handle = CreateNamedPipeW(posMultiPipe.c_str(), kMultiOpenMode, kMultiPipeMode, 2, 4096, 4096, 0, allowCreateSec.Get());
        EXPECT_NE(posFirst.handle, INVALID_HANDLE_VALUE) << "first multi-instance CreateNamedPipeW with FILE_CREATE_PIPE_INSTANCE succeeds";
        HandleCloser posSecond;
        posSecond.handle = CreateNamedPipeW(posMultiPipe.c_str(), kMultiOpenMode, kMultiPipeMode, 2, 4096, 4096, 0, allowCreateSec.Get());
        EXPECT_NE(posSecond.handle, INVALID_HANDLE_VALUE)
            << "second identical CreateNamedPipeW(nMaxInstances=2) with FILE_CREATE_PIPE_INSTANCE (0x0012019F) succeeds";
    }

    std::thread serverThread([srv = server.handle] {
        if (ConnectNamedPipe(srv, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            char buf[64]{};
            DWORD read = 0;
            if (ReadFile(srv, buf, sizeof(buf), &read, nullptr) && read > 0) {
                DWORD written = 0;
                WriteFile(srv, buf, read, &written, nullptr);
                FlushFileBuffers(srv);
            }
            DisconnectNamedPipe(srv);
        }
    });

    HandleCloser client;
    client.handle = ConnectMessagePipe(pipeName);
    if (client.handle == INVALID_HANDLE_VALUE)
        CancelSynchronousIo(serverThread.native_handle());
    EXPECT_NE(client.handle, INVALID_HANDLE_VALUE) << "duplex client connects to hardened pipe";
    if (client.handle != INVALID_HANDLE_VALUE) {
        const char msg[] = "hello";
        DWORD written = 0;
        EXPECT_TRUE(WriteFile(client.handle, msg, 5, &written, nullptr) != FALSE && written == 5) << "duplex client writes to hardened pipe";
        char reply[16]{};
        DWORD read = 0;
        EXPECT_TRUE(ReadFile(client.handle, reply, sizeof(reply), &read, nullptr) != FALSE && read == 5 && std::string(reply, read) == "hello")
            << "duplex client reads from hardened pipe";
    }
    serverThread.join();
}

TEST(PrivilegeLifecycleTest, MutexAcl)
{
    using namespace atrium;
    KernelObjectSecurity mutexSec = KernelObjectSecurity::CreateSameUserMutex();
    ASSERT_TRUE(mutexSec.Valid() && mutexSec.Get() != nullptr) << "CreateSameUserMutex succeeds";
    const std::wstring mutexName = L"Local\\Atrium.MutexAclTest." + std::to_wstring(GetCurrentProcessId());
    HandleCloser mutex;
    mutex.handle = CreateMutexExW(mutexSec.Get(), mutexName.c_str(), CREATE_MUTEX_INITIAL_OWNER, MUTEX_ALL_ACCESS);
    ASSERT_NE(mutex.handle, nullptr) << "CreateMutexExW succeeds with same-user mutex ACL";
    PACL mDacl = nullptr;
    LocalMemGuard mSd;
    if (GetSecurityInfo(mutex.handle, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &mDacl, nullptr, &mSd.ptr) == ERROR_SUCCESS &&
        mDacl != nullptr) {
        LPVOID rawAce = nullptr;
        if (GetAce(mDacl, 0, &rawAce)) {
            const auto* ace = reinterpret_cast<const ACCESS_ALLOWED_ACE*>(rawAce);
            EXPECT_EQ(ace->Mask & GENERIC_ALL, 0U) << "mutex ACE does not grant GENERIC_ALL";
            EXPECT_EQ(ace->Mask & MUTEX_ALL_ACCESS, MUTEX_ALL_ACCESS) << "mutex ACE grants MUTEX_ALL_ACCESS";
        }
    }
}

TEST(PrivilegeLifecycleTest, LifecycleAndSettingsServers)
{
    using namespace atrium;
    TempDir temp(L"atrium-lifecycle-test-");
    const fs::path cfgPath = temp.path / L"settings.json";
    Settings initial;
    ASSERT_TRUE(SaveSettingsTo(cfgPath.wstring(), initial)) << "seed temp settings.json";

    const std::wstring settingsPipe =
        L"\\\\.\\pipe\\Atrium.Settings.LifecycleTest." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());
    const std::wstring lifecyclePipe =
        L"\\\\.\\pipe\\Atrium.Lifecycle.Test." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetTickCount64());

    SettingsServer settingsServer(nullptr, initial, settingsPipe, cfgPath.wstring());
    ASSERT_TRUE(WaitReady(settingsServer)) << "SettingsServer becomes ready";

    // Hold a SettingsServer client connection open across all LifecycleServer checks.
    HandleCloser settingsClient;
    settingsClient.handle = ConnectMessagePipe(settingsPipe);
    ASSERT_NE(settingsClient.handle, INVALID_HANDLE_VALUE) << "SettingsServer client connects";
    {
        json::JsonObject getReq;
        getReq.SetNamedValue(L"op", json::JsonValue::CreateStringValue(L"get"));
        json::JsonObject state{nullptr};
        ASSERT_TRUE(TransactJson(settingsClient.handle, getReq, state)) << "SettingsServer get succeeds";
        const PrivilegeMode expectedMode = CurrentPrivilegeMode();
        EXPECT_EQ(state.GetNamedString(L"privilegeMode", L""), PrivilegeModeWireName(expectedMode)) << "SettingsServer get reports expected privilegeMode";
        EXPECT_TRUE(state.HasKey(L"canDeElevate") && state.GetNamedBoolean(L"canDeElevate") == CanDeElevateToShell(expectedMode))
            << "SettingsServer get reports expected canDeElevate";
    }

    std::atomic<PrivilegeMode> simulatedMode{PrivilegeMode::Standard};
    std::wstring openedPage;
    std::atomic<int> quitCount{0};
    std::atomic<int> restartCount{0};
    std::atomic<int> notifyUpdateCount{0};

    LifecycleServer lifecycleServer(nullptr, lifecyclePipe,
                                    LifecycleCallbacks{
                                        .onOpenSettings = [&](const std::wstring& page) { openedPage = page; },
                                        .onQuit = [&] { quitCount.fetch_add(1); },
                                        .onRestartStandard =
                                            [&] {
                                                restartCount.fetch_add(1);
                                                return true;
                                            },
                                        .onNotifyUpdateReady = [&] { notifyUpdateCount.fetch_add(1); },
                                        .privilegeModeProvider = [&] { return simulatedMode.load(); },
                                    });
    ASSERT_TRUE(WaitReady(lifecycleServer)) << "LifecycleServer becomes ready";

    const std::wstring selfExe = ModulePath();
    const DWORD selfPid = GetCurrentProcessId();

    LifecycleReply pingReply;
    EXPECT_TRUE(SendLifecycleCommand(L"ping", {}, &pingReply, lifecyclePipe, 2000, selfPid, selfExe) && pingReply.ok && pingReply.pong &&
                pingReply.pid == selfPid && pingReply.privilegeMode == L"standard" && !pingReply.canDeElevate)
        << "LifecycleServer ping succeeds with SQOS + server identity verification while SettingsServer client is open";
    LifecycleReply exeOnlyReply;
    EXPECT_TRUE(SendLifecycleCommand(L"ping", {}, &exeOnlyReply, lifecyclePipe, 2000, 0, selfExe) && exeOnlyReply.ok && exeOnlyReply.pong)
        << "LifecycleServer ping succeeds when verifying expectedExePath without explicit PID";
    const std::wstring otherDirSameExe = L"C:\\OtherDir\\" + fs::path(selfExe).filename().wstring();
    for (const auto& [expPid, expPath, msg] : std::vector<std::tuple<DWORD, std::wstring, const char*>>{
             {selfPid + 1, selfExe, "SendLifecycleCommand rejects mismatched expectedPid before sending request"},
             {0, L"C:\\invalid\\NotAtrium.exe", "SendLifecycleCommand rejects mismatched expectedExePath before sending request"},
             {0, L"", "SendLifecycleCommand rejects non-Atrium.exe server when expectedExePath defaults to Atrium.exe"},
             {selfPid, L"C:\\invalid\\NotAtrium.exe", "SendLifecycleCommand rejects matching expectedPid when expectedExePath mismatches"},
             {selfPid, L"", "SendLifecycleCommand rejects matching expectedPid on non-Atrium.exe server when expectedExePath is empty"},
             {0, otherDirSameExe, "SendLifecycleCommand rejects different-directory path with matching basename when expectedPid=0"},
             {selfPid, otherDirSameExe, "SendLifecycleCommand rejects different-directory path with matching basename even when expectedPid == selfPid"},
         }) {
        LifecycleReply rejected;
        EXPECT_FALSE(SendLifecycleCommand(L"ping", {}, &rejected, lifecyclePipe, 500, expPid, expPath)) << msg;
    }

    LifecycleReply openReply;
    EXPECT_TRUE(SendLifecycleCommand(L"open-settings", L"widgets", &openReply, lifecyclePipe, 2000, selfPid, selfExe) && openReply.ok &&
                openReply.status == L"accepted" && openedPage == L"widgets")
        << "LifecycleServer open-settings dispatches page";

    for (const wchar_t* badPage : {L"widgets --evil", L"widgets\" --x", L"../about", L"a\tb"}) {
        LifecycleReply badReply;
        EXPECT_TRUE(SendLifecycleCommand(L"open-settings", badPage, &badReply, lifecyclePipe, 2000, selfPid, selfExe) && !badReply.ok &&
                    badReply.error == L"invalid_page")
            << "LifecycleServer open-settings rejects invalid page ID";
        EXPECT_EQ(openedPage, L"widgets") << "rejected open-settings does not invoke callback";
    }

    LifecycleReply zeroTimeoutReply;
    const int notifyBeforeZeroTimeout = notifyUpdateCount.load();
    EXPECT_TRUE(!SendLifecycleCommand(L"notify-update-ready", {}, &zeroTimeoutReply, lifecyclePipe, 0, selfPid, selfExe) &&
                notifyUpdateCount.load() == notifyBeforeZeroTimeout)
        << "SendLifecycleCommand with timeoutMs=0 fails cleanly without sending request to ready server";

    LifecycleReply notifyReply;
    EXPECT_TRUE(SendLifecycleCommand(L"notify-update-ready", {}, &notifyReply, lifecyclePipe, 2000, selfPid, selfExe) && notifyReply.ok &&
                notifyReply.status == L"accepted" && notifyUpdateCount.load() == 1)
        << "LifecycleServer notify-update-ready dispatches callback";

    LifecycleReply denyRestart;
    EXPECT_TRUE(SendLifecycleCommand(L"restart-standard", {}, &denyRestart, lifecyclePipe, 2000, selfPid, selfExe) && !denyRestart.ok &&
                denyRestart.error == L"cannot_deelevate" && restartCount.load() == 0)
        << "LifecycleServer rejects restart-standard when not ElevatedSplit";

    simulatedMode.store(PrivilegeMode::ElevatedSplit);
    LifecycleReply splitPing;
    EXPECT_TRUE(SendLifecycleCommand(L"ping", {}, &splitPing, lifecyclePipe, 2000, selfPid, selfExe) && splitPing.ok &&
                splitPing.privilegeMode == L"elevated_split" && splitPing.canDeElevate)
        << "LifecycleServer ping reflects ElevatedSplit canDeElevate=true";

    LifecycleReply allowRestart;
    EXPECT_TRUE(SendLifecycleCommand(L"restart-standard", {}, &allowRestart, lifecyclePipe, 2000, selfPid, selfExe) && allowRestart.ok &&
                allowRestart.status == L"accepted" && restartCount.load() == 1 && quitCount.load() == 1)
        << "LifecycleServer allows restart-standard in ElevatedSplit and signals quit";

    LifecycleReply quitReply;
    EXPECT_TRUE(SendLifecycleCommand(L"quit", {}, &quitReply, lifecyclePipe, 2000, selfPid, selfExe) && quitReply.ok && quitReply.status == L"accepted" &&
                quitCount.load() == 2)
        << "LifecycleServer quit replies accepted immediately while SettingsServer client remains open";
}

TEST(PrivilegeLifecycleTest, LifecyclePausedAndStalledCases)
{
    using namespace atrium;
    const std::wstring selfExe = ModulePath();
    const DWORD selfPid = GetCurrentProcessId();

    // P1-4: paused client that writes ping and never reads reply must not stall LifecycleServer teardown.
    {
        const std::wstring pausedPipe = L"\\\\.\\pipe\\Atrium.Lifecycle.PausedTest." + std::to_wstring(selfPid) + L"." + std::to_wstring(GetTickCount64());
        auto pausedServer = std::make_unique<LifecycleServer>(nullptr, pausedPipe);
        ASSERT_TRUE(WaitReady(*pausedServer)) << "Paused-client LifecycleServer becomes ready";
        HandleCloser pausedClient;
        pausedClient.handle = ConnectMessagePipe(pausedPipe);
        EXPECT_NE(pausedClient.handle, INVALID_HANDLE_VALUE) << "Paused client connects to LifecycleServer";
        if (pausedClient.handle != INVALID_HANDLE_VALUE) {
            const char pingPayload[] = R"({"cmd":"ping"})";
            DWORD written = 0;
            EXPECT_NE(WriteFile(pausedClient.handle, pingPayload, static_cast<DWORD>(sizeof(pingPayload) - 1), &written, nullptr), FALSE)
                << "Paused client writes ping without reading reply";
            HandleCloser pauseTimer;
            pauseTimer.handle = CreateWaitableTimerW(nullptr, TRUE, nullptr);
            if (pauseTimer.handle) {
                LARGE_INTEGER due{};
                due.QuadPart = -30LL * 10000LL; // 30 ms relative
                if (SetWaitableTimer(pauseTimer.handle, &due, 0, nullptr, nullptr, FALSE))
                    WaitForSingleObject(pauseTimer.handle, 30);
            }
        }
        const ULONGLONG stopStart = GetTickCount64();
        pausedServer.reset();
        const ULONGLONG stopElapsed = GetTickCount64() - stopStart;
        EXPECT_LT(stopElapsed, 500ULL) << "LifecycleServer teardown completes in < 500ms even with paused unread client";
    }

    // P1-5: stalled mock pipe server must be aborted inside bounded overlapped timeoutMs.
    KernelObjectSecurity pipeSec = KernelObjectSecurity::CreateSameUserPipe();
    ASSERT_TRUE(pipeSec.Valid()) << "CreateSameUserPipe succeeds for stalled mock server";
    const std::wstring stalledPipe = L"\\\\.\\pipe\\Atrium.Lifecycle.StalledTest." + std::to_wstring(selfPid) + L"." + std::to_wstring(GetTickCount64());
    HandleCloser mockSrv;
    mockSrv.handle = CreateNamedPipeW(stalledPipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                      PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0, pipeSec.Get());
    ASSERT_NE(mockSrv.handle, INVALID_HANDLE_VALUE) << "Stalled mock pipe created";
    HandleCloser stopEvent;
    stopEvent.handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ASSERT_NE(stopEvent.handle, nullptr) << "stopEvent created";

    StopThreadGuard mockThread;
    mockThread.stopEvent = stopEvent.handle;
    mockThread.th = std::thread([srv = mockSrv.handle, stop = stopEvent.handle] {
        HandleCloser ovEvent;
        ovEvent.handle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ovEvent.handle)
            return;
        OVERLAPPED ov{};
        ov.hEvent = ovEvent.handle;
        bool connected = ConnectNamedPipe(srv, &ov) != FALSE;
        if (!connected && GetLastError() == ERROR_PIPE_CONNECTED)
            connected = true;
        else if (!connected && GetLastError() == ERROR_IO_PENDING) {
            HANDLE hs[] = {ov.hEvent, stop};
            DWORD unused = 0;
            if (WaitForMultipleObjects(2, hs, FALSE, 2000) == WAIT_OBJECT_0)
                connected = GetOverlappedResult(srv, &ov, &unused, FALSE) != FALSE;
            else
                CancelIoEx(srv, &ov);
        }
        if (connected) {
            ResetEvent(ov.hEvent);
            char buf[256]{};
            DWORD read = 0;
            if (!ReadFile(srv, buf, sizeof(buf), &read, &ov) && GetLastError() == ERROR_IO_PENDING) {
                HANDLE hs[] = {ov.hEvent, stop};
                if (WaitForMultipleObjects(2, hs, FALSE, 2000) != WAIT_OBJECT_0)
                    CancelIoEx(srv, &ov);
            }
            // Intentionally stall without writing a reply until test signals stop.
            WaitForSingleObject(stop, 2000);
            DisconnectNamedPipe(srv);
        }
    });

    const ULONGLONG reqStart = GetTickCount64();
    LifecycleReply stalledReply;
    const bool sent = SendLifecycleCommand(L"ping", {}, &stalledReply, stalledPipe, 150, selfPid, selfExe);
    const ULONGLONG reqElapsed = GetTickCount64() - reqStart;
    EXPECT_TRUE(!sent && reqElapsed < 400) << "SendLifecycleCommand aborts stalled mock pipe server within < 400ms";
}

TEST(PrivilegeLifecycleTest, GuardInstanceGeneration)
{
    using namespace atrium;
    TempDir temp(L"atrium-guard-gen-test-");
    const std::wstring genPath = (temp.path / L"instance.gen").wstring();

    EXPECT_EQ(ReadInstanceGeneration(genPath), 0ULL) << "missing generation file reads as 0";
    const std::optional<uint64_t> g1 = AdvanceInstanceGeneration(genPath);
    if (!g1) {
        ADD_FAILURE() << "first AdvanceInstanceGeneration writes 1";
        return;
    }
    EXPECT_TRUE(*g1 == 1 && ReadInstanceGeneration(genPath) == 1 && ActiveInstanceGeneration() == 1) << "first AdvanceInstanceGeneration writes 1";
    const std::optional<uint64_t> g2 = AdvanceInstanceGeneration(genPath);
    if (!g2) {
        ADD_FAILURE() << "second AdvanceInstanceGeneration writes 2";
        return;
    }
    EXPECT_TRUE(*g2 == 2 && ReadInstanceGeneration(genPath) == 2 && ActiveInstanceGeneration() == 2) << "second AdvanceInstanceGeneration writes 2";

    // Persisting to a directory path fails cleanly and leaves ActiveInstanceGeneration unchanged.
    const std::optional<uint64_t> failed = AdvanceInstanceGeneration(temp.path.wstring());
    EXPECT_TRUE(!failed.has_value() && ActiveInstanceGeneration() == 2 && ReadInstanceGeneration(genPath) == 2)
        << "AdvanceInstanceGeneration fails cleanly without advancing in-memory generation on disk failure";

    EXPECT_TRUE(ShouldGuardUndoLeftover(*g2, ReadInstanceGeneration(genPath))) << "matching generation allows guard undo";
    EXPECT_FALSE(ShouldGuardUndoLeftover(*g1, ReadInstanceGeneration(genPath))) << "stale generation skips guard undo";
    EXPECT_TRUE(ShouldGuardUndoLeftover(0, ReadInstanceGeneration(genPath))) << "legacy zero generation allows guard undo";
    EXPECT_TRUE(ShouldGuardUndoLeftover(*g2, 0)) << "missing active generation allows guard undo";
}

TEST(PrivilegeLifecycleTest, DesktopAgentLaunchArgs)
{
    using namespace atrium;
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--desktop-agent", L"4242", L"--agent-gen", L"99"});
        EXPECT_TRUE(opt.desktopAgent && opt.desktopAgentCorePid == 4242 && opt.desktopAgentGeneration == 99 && !opt.guard && opt.guardPid == 0)
            << "--desktop-agent 4242 --agent-gen 99 parses cleanly";
    }
    {
        const CoreLaunchOptions opt =
            ParseCoreLaunchOptions({L"Atrium.exe", L"--data-dir", L"D:\\tests\\--desktop-agent 111", L"--desktop-agent", L"4242", L"--agent-gen", L"99"});
        EXPECT_TRUE(opt.desktopAgent && opt.desktopAgentCorePid == 4242 && opt.desktopAgentGeneration == 99)
            << "--desktop-agent and --agent-gen parse cleanly when combined with --data-dir";
    }
    {
        const CoreLaunchOptions inDataDir = ParseCoreLaunchOptions({L"Atrium.exe", L"--data-dir", L"D:\\tests\\--desktop-agent 111 --agent-gen 7"});
        EXPECT_TRUE(!inDataDir.desktopAgent && inDataDir.desktopAgentCorePid == 0 && inDataDir.desktopAgentGeneration == 0)
            << "--data-dir value containing --desktop-agent must not trigger desktopAgent";
    }
    {
        const CoreLaunchOptions missing = ParseCoreLaunchOptions({L"Atrium.exe", L"--desktop-agent"});
        const CoreLaunchOptions zero = ParseCoreLaunchOptions({L"Atrium.exe", L"--desktop-agent", L"0"});
        const CoreLaunchOptions badDigits = ParseCoreLaunchOptions({L"Atrium.exe", L"--desktop-agent", L"12abc"});
        const CoreLaunchOptions nextFlag = ParseCoreLaunchOptions({L"Atrium.exe", L"--desktop-agent", L"--exit"});
        EXPECT_TRUE(missing.desktopAgent && missing.desktopAgentCorePid == 0) << "bare --desktop-agent leaves desktopAgentCorePid=0";
        EXPECT_TRUE(zero.desktopAgent && zero.desktopAgentCorePid == 0) << "--desktop-agent 0 leaves desktopAgentCorePid=0";
        EXPECT_TRUE(badDigits.desktopAgent && badDigits.desktopAgentCorePid == 0) << "--desktop-agent 12abc leaves desktopAgentCorePid=0";
        EXPECT_TRUE(nextFlag.desktopAgent && nextFlag.desktopAgentCorePid == 0 && nextFlag.exitRequested)
            << "--desktop-agent followed by --exit leaves desktopAgentCorePid=0 and parses --exit";
    }
    {
        const CoreLaunchOptions zeroGen = ParseCoreLaunchOptions({L"Atrium.exe", L"--agent-gen", L"0"});
        const CoreLaunchOptions negGen = ParseCoreLaunchOptions({L"Atrium.exe", L"--agent-gen", L"-1"});
        const CoreLaunchOptions badGen = ParseCoreLaunchOptions({L"Atrium.exe", L"--agent-gen", L"99xyz"});
        const CoreLaunchOptions trailingGen = ParseCoreLaunchOptions({L"Atrium.exe", L"--agent-gen"});
        const CoreLaunchOptions guardGen = ParseCoreLaunchOptions({L"Atrium.exe", L"--guard", L"4242", L"--guard-gen", L"77"});
        EXPECT_EQ(zeroGen.desktopAgentGeneration, 0ULL) << "--agent-gen 0 parses as 0";
        EXPECT_EQ(negGen.desktopAgentGeneration, 0ULL) << "--agent-gen -1 leaves desktopAgentGeneration=0";
        EXPECT_EQ(badGen.desktopAgentGeneration, 0ULL) << "--agent-gen 99xyz leaves desktopAgentGeneration=0";
        EXPECT_EQ(trailingGen.desktopAgentGeneration, 0ULL) << "trailing --agent-gen leaves desktopAgentGeneration=0";
        EXPECT_TRUE(guardGen.guard && guardGen.guardPid == 4242 && guardGen.guardGeneration == 77) << "--guard-gen 77 parses guardGeneration";
    }
}

TEST(PrivilegeLifecycleTest, GuardAgentPidFile)
{
    using namespace atrium;
    TempDir temp(L"atrium-agent-pid-test-");
    const std::wstring pidPath = (temp.path / L"agent.pid").wstring();

    EXPECT_EQ(ReadAgentPid(pidPath), 0U) << "missing agent.pid reads as 0";
    EXPECT_FALSE(WriteAgentPid(0, pidPath)) << "WriteAgentPid(0) is rejected";
    EXPECT_FALSE(WriteAgentPid(4242, L"")) << "WriteAgentPid with empty path is rejected";
    EXPECT_EQ(ReadAgentPid(L""), 0U) << "ReadAgentPid with empty path reads as 0";

    EXPECT_TRUE(WriteAgentPid(4242, pidPath)) << "WriteAgentPid(4242) succeeds in temp path";
    EXPECT_EQ(ReadAgentPid(pidPath), 4242U) << "ReadAgentPid returns written PID 4242";

    EXPECT_TRUE(WriteAgentPid(9876, pidPath)) << "WriteAgentPid(9876) overwrites existing agent.pid";
    EXPECT_EQ(ReadAgentPid(pidPath), 9876U) << "ReadAgentPid returns overwritten PID 9876";

    EXPECT_TRUE(WriteTextFile(pidPath, L"not-a-pid")) << "seed invalid agent.pid contents";
    EXPECT_EQ(ReadAgentPid(pidPath), 0U) << "invalid agent.pid contents read as 0";

    EXPECT_TRUE(WriteTextFile(pidPath, L"99999999999")) << "seed out-of-range DWORD agent.pid contents";
    EXPECT_EQ(ReadAgentPid(pidPath), 0U) << "out-of-range DWORD agent.pid contents read as 0";

    ClearAgentPid(pidPath);
    EXPECT_TRUE(ReadAgentPid(pidPath) == 0 && !fs::exists(pidPath)) << "ClearAgentPid removes agent.pid";
    ClearAgentPid(pidPath);
    EXPECT_EQ(ReadAgentPid(pidPath), 0U) << "ClearAgentPid on missing file stays 0";
}

TEST(PrivilegeLifecycleTest, SettingsPageIdValidationAndLaunchArgs)
{
    using namespace atrium;
    EXPECT_TRUE(IsValidSettingsPageId(L"widgets"));
    EXPECT_TRUE(IsValidSettingsPageId(L"bar_1"));
    EXPECT_TRUE(IsValidSettingsPageId(L"about-update"));
    EXPECT_TRUE(IsValidSettingsPageId(std::wstring(32, L'a')));

    EXPECT_FALSE(IsValidSettingsPageId(L""));
    EXPECT_FALSE(IsValidSettingsPageId(std::wstring(33, L'a')));
    EXPECT_FALSE(IsValidSettingsPageId(L"widgets --evil"));
    EXPECT_FALSE(IsValidSettingsPageId(L"widgets\t"));
    EXPECT_FALSE(IsValidSettingsPageId(L"\"widgets\""));
    EXPECT_FALSE(IsValidSettingsPageId(L"a/b"));
    EXPECT_FALSE(IsValidSettingsPageId(L"a\\b"));
    EXPECT_FALSE(IsValidSettingsPageId(L"\u4E2D\u6587"));

    EXPECT_EQ(FormatSettingsLaunchArgs(L"widgets", L""), L"--page widgets");
    EXPECT_EQ(FormatSettingsLaunchArgs(L"about-update", L" --data-dir C:\\atrium "), L"--page about-update --data-dir C:\\atrium");
    EXPECT_EQ(FormatSettingsLaunchArgs(nullptr, L" --data-dir C:\\atrium "), L"--data-dir C:\\atrium");
    EXPECT_EQ(FormatSettingsLaunchArgs(L"", L""), L"");
    EXPECT_EQ(FormatSettingsLaunchArgs(L"widgets --data-dir C:\\evil", L"--data-dir C:\\safe"), L"--data-dir C:\\safe")
        << "FormatSettingsLaunchArgs strips injected CLI flags from page";
    EXPECT_EQ(FormatSettingsLaunchArgs(L"widgets\" --evil", L""), L"") << "FormatSettingsLaunchArgs drops quoted injection attempt";
}

} // namespace
