#include "settings.h"
#include "shell/desktop_agent_client.h"
#include "shell/desktop_agent_host.h"
#include "shell/desktop_agent_ipc.h"
#include "shell/pipe_io.h"

#include <gtest/gtest.h>
#include <windows.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/base.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <ranges>
#include <string>
#include <thread>
#include <vector>

using namespace atrium;

namespace {

std::wstring UniquePipe(const wchar_t* tag, uint64_t suffix)
{
    return L"\\\\.\\pipe\\Atrium.DesktopAgent.SchedTest." + std::wstring(tag) + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(suffix);
}

template<class Pred> bool WaitUntil(Pred&& pred, DWORD timeoutMs = 4000)
{
    for (const ULONGLONG deadline = GetTickCount64() + timeoutMs; GetTickCount64() < deadline;) {
        if (pred())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    return pred();
}

struct StopThreadGuard {
    HANDLE stopEvent = nullptr;
    std::thread th;
    ~StopThreadGuard() { StopAndJoin(); }
    void StopAndJoin()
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

struct EventSetGuard {
    HANDLE event = nullptr;
    explicit EventSetGuard(HANDLE ev = nullptr) : event(ev) {}
    ~EventSetGuard()
    {
        if (event)
            SetEvent(event);
    }
    EventSetGuard(const EventSetGuard&) = delete;
    EventSetGuard& operator=(const EventSetGuard&) = delete;
};

std::vector<uint8_t> MakePatternBytes(size_t count, uint8_t seed)
{
    std::vector<uint8_t> out(count);
    for (size_t i = 0; i < count; ++i)
        out[i] = static_cast<uint8_t>((i * 37 + seed) & 0xFF);
    return out;
}

HostIcon MakeTestIcon(const std::wstring& key, int dim, uint64_t imageVer, uint64_t added, const std::wstring& tip, std::vector<uint8_t> pixels)
{
    HostIcon ic;
    ic.key = key;
    ic.hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x1000 + added));
    ic.uid = static_cast<UINT>(added);
    ic.pid = 2000 + static_cast<DWORD>(added);
    ic.tip = tip;
    ic.exe = L"app.exe";
    ic.imageVersion = imageVer;
    ic.added = added;
    if (dim > 0 && !pixels.empty())
        ic.image = std::make_shared<const IconImage>(dim, dim, std::move(pixels));
    return ic;
}

template<class Handler> std::thread StartMockEvtServer(const std::wstring& evtPipe, HANDLE stop, HANDLE ready, Handler onMessage)
{
    return std::thread([evtPipe, stop, ready, onMessage = std::move(onMessage)]() mutable {
        const winrt::handle srv{CreateSameUserNamedPipeServer(evtPipe)};
        const winrt::handle ev{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        if (srv.get() == INVALID_HANDLE_VALUE || !ev)
            return;
        SetEvent(ready);
        OVERLAPPED ov{};
        ov.hEvent = ev.get();
        while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
            if (ConnectPipeOverlapped(srv.get(), ov, stop) != PipeConnectResult::Connected)
                continue;
            PipeDisconnectGuard guard{srv.get()};
            while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT) {
                std::string raw;
                bool disc = false;
                if (!ReadPipeMessageOverlappedTimed(srv.get(), ov, stop, INFINITE, 32 * 1024, kMaxAgentMessageBytes, raw, disc))
                    break;
                const std::string reply = onMessage(raw);
                if (!WritePipeMessageOverlappedTimed(srv.get(), ov, stop, 2000, kMaxAgentMessageBytes, reply))
                    break;
            }
        }
    });
}

bool TryGetSnapshotWithTip(std::mutex& mu, const std::vector<AgentTraySnapshot>& snaps, const std::wstring& tip, AgentTraySnapshot& out)
{
    std::lock_guard lock(mu);
    for (const auto& s : std::views::reverse(snaps)) {
        if (s.icons.size() == 1 && s.icons[0].tip == tip) {
            out = s;
            return true;
        }
    }
    return false;
}

TEST(DesktopAgentSchedTest, IsolatedDataDir)
{
    const std::wstring dataDir = DataDirectory();
    EXPECT_TRUE(!dataDir.empty() && dataDir.ends_with(L"desktop_agent_sched")) << "DataDirectory() ends with desktop_agent_sched";
}

TEST(DesktopAgentSchedTest, InFlightRetryCoalescesBitmapBuilds)
{
    const std::wstring cmdPipe = UniquePipe(L"RetryCoalesceCmd", 1);
    const std::wstring evtPipe = UniquePipe(L"RetryCoalesceEvt", 1);
    const winrt::handle stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle evtReady{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle hostReady{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle retryInFlightEvt{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle burstDoneEvt{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ASSERT_TRUE(stop && evtReady && hostReady && retryInFlightEvt && burstDoneEvt) << "create retry coalesce events";

    const std::vector<uint8_t> initPixels = MakePatternBytes(64ULL * 64ULL * 4ULL, 11);
    const std::vector<uint8_t> finalPixels = MakePatternBytes(64ULL * 64ULL * 4ULL, 73);
    std::mutex srcMu;
    std::mutex rxMu;
    std::vector<HostIcon> srcIcons{MakeTestIcon(L"hwnd:42:1", 64, 101, 1, L"InitialTip", initPixels)};
    std::vector<AgentTraySnapshot> receivedSnapshots;
    std::atomic_int snapshotBuildCalls{0};
    std::atomic_int attemptNum{0};

    StopThreadGuard mockEvtGuard;
    mockEvtGuard.stopEvent = stop.get();
    EventSetGuard burstGuard(burstDoneEvt.get());
    mockEvtGuard.th = StartMockEvtServer(evtPipe, stop.get(), evtReady.get(), [&](const std::string& raw) {
        AgentEventMessage evt;
        if (!ValidateAndParseAgentEvent(raw, evt) || evt.type != AgentEventType::TraySnapshot)
            return SerializeAgentEventReply(AgentEventReply{true});
        const int n = attemptNum.fetch_add(1) + 1;
        if (n <= 2)
            return SerializeAgentEventReply(AgentEventReply{false, false, {}, L"reject_into_cooldown"});
        if (n == 3) {
            SetEvent(retryInFlightEvt.get());
            HANDLE waitHandles[2] = {burstDoneEvt.get(), stop.get()};
            WaitForMultipleObjects(2, waitHandles, FALSE, 4000);
            return SerializeAgentEventReply(AgentEventReply{true});
        }
        {
            std::lock_guard lock(rxMu);
            receivedSnapshots.push_back(std::move(evt.snapshot));
        }
        return SerializeAgentEventReply(AgentEventReply{true});
    });
    ASSERT_EQ(WaitForSingleObject(evtReady.get(), 3000), WAIT_OBJECT_0) << "RetryCoalesce mock Evt server ready";

    std::function<void()> pushSnap;
    DesktopAgentHostOptions opts;
    opts.cmdPipeOverride = cmdPipe;
    opts.evtPipeOverride = evtPipe;
    opts.stopEvent = stop.get();
    opts.onReadyForTest = [&](auto s, const auto&) {
        pushSnap = std::move(s);
        SetEvent(hostReady.get());
    };
    opts.snapshotSourceForTest = [&](std::vector<HostIcon>& icons, bool& yielded, TrayHostYieldReason& yieldReason) {
        snapshotBuildCalls.fetch_add(1);
        std::lock_guard lock(srcMu);
        icons = srcIcons;
        yielded = false;
        yieldReason = TrayHostYieldReason::None;
    };

    std::atomic<int> exitCode{-1};
    StopThreadGuard hostGuard;
    hostGuard.stopEvent = stop.get();
    hostGuard.th = std::thread([&] { exitCode.store(RunDesktopAgentWithOptions(GetCurrentProcessId(), 801, GetModuleHandleW(nullptr), opts)); });
    ASSERT_TRUE(WaitForSingleObject(hostReady.get(), 4000) == WAIT_OBJECT_0 && pushSnap) << "RetryCoalesce host ready";

    pushSnap();
    ASSERT_EQ(WaitForSingleObject(retryInFlightEvt.get(), 4000), WAIT_OBJECT_0) << "post-cooldown retry TraySnapshot entered gated in-flight ACK";
    {
        std::lock_guard lock(srcMu);
        srcIcons[0].tip = L"FinalCoalescedTip";
        srcIcons[0].imageVersion = 999;
        srcIcons[0].image = std::make_shared<const IconImage>(64, 64, finalPixels);
    }
    const int callsBeforeBurst = snapshotBuildCalls.load();
    for (int i = 0; i < 20; ++i) {
        pushSnap();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    std::string syncRaw;
    AgentCommandReply syncReply;
    EXPECT_TRUE(SendNamedPipeOneShot(cmdPipe, SerializeAgentCommand(AgentCommandMessage{AgentCommandType::SyncDropBars}), syncRaw, 2000, stop.get()) &&
                ValidateAndParseAgentCommandReply(syncRaw, syncReply) && syncReply.ok)
        << "STA FIFO fence SyncDropBars drained all 20 queued kMsgTraySnapshot messages";
    EXPECT_EQ(snapshotBuildCalls.load(), callsBeforeBurst) << "zero redundant snapshot builds during in-flight ACK burst";

    SetEvent(burstDoneEvt.get());
    AgentTraySnapshot finalSnap;
    const bool gotFinal = WaitUntil([&] { return TryGetSnapshotWithTip(rxMu, receivedSnapshots, L"FinalCoalescedTip", finalSnap); }, 4000);
    EXPECT_TRUE(gotFinal) << "received FinalCoalescedTip snapshot after in-flight burst";
    EXPECT_LE(snapshotBuildCalls.load(), callsBeforeBurst + 1) << "post-ACK coalesced rebuild ran at most once";
    EXPECT_TRUE(finalSnap.icons.size() == 1 && finalSnap.icons[0].tip == L"FinalCoalescedTip" && finalSnap.icons[0].imageVersion == 999 &&
                finalSnap.icons[0].width == 64 && finalSnap.icons[0].height == 64 && finalSnap.icons[0].pixels == finalPixels)
        << "final coalesced snapshot preserved exact 64x64 pixels, tip, and imageVersion 999";

    mockEvtGuard.StopAndJoin();
    hostGuard.StopAndJoin();
    EXPECT_EQ(exitCode.load(), 0) << "RetryCoalesce host exited cleanly";
}

TEST(DesktopAgentSchedTest, YieldAfterQueuedSnapshotNotOverwritten)
{
    const std::wstring cmdPipe = UniquePipe(L"YieldOrderCmd", 2);
    const std::wstring evtPipe = UniquePipe(L"YieldOrderEvt", 2);
    const winrt::handle stop{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle hostReady{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle firstInFlightEvt{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    const winrt::handle releaseGateEvt{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    ASSERT_TRUE(stop && hostReady && firstInFlightEvt && releaseGateEvt) << "create YieldOrder events";

    std::atomic_int hookCalls{0};
    std::atomic_int handledCount{0};
    std::atomic_int sourceCalls{0};
    DesktopAgentClientOptions clientOpts;
    clientOpts.corePid = GetCurrentProcessId();
    clientOpts.generation = 802;
    clientOpts.evtPipeOverride = evtPipe;
    clientOpts.launchSupervisor = false;
    clientOpts.allowUnboundTestEvtPeer = true;
    clientOpts.allowSameProcessPeer = true;
    clientOpts.allowElevatedTestPeer = true;
    clientOpts.onBeforeHandleEventForTest = [&] {
        if (hookCalls.fetch_add(1) == 0) {
            SetEvent(firstInFlightEvt.get());
            WaitForSingleObject(releaseGateEvt.get(), 4000);
        }
        handledCount.fetch_add(1);
    };

    DesktopAgentClient client({}, clientOpts);
    EventSetGuard releaseGuard(releaseGateEvt.get());
    ASSERT_TRUE(WaitUntil([&] { return client.EvtServerReady(); })) << "YieldOrder client Evt server ready";

    std::mutex srcMu;
    std::vector<HostIcon> srcIcons{MakeTestIcon(L"hwnd:77:1", 16, 201, 1, L"Small", MakePatternBytes(16ULL * 16ULL * 4ULL, 5))};
    bool srcYielded = false;
    TrayHostYieldReason srcReason = TrayHostYieldReason::None;

    std::function<void()> pushSnap;
    std::function<void()> pushYield;
    DesktopAgentHostOptions hostOpts;
    hostOpts.cmdPipeOverride = cmdPipe;
    hostOpts.evtPipeOverride = evtPipe;
    hostOpts.stopEvent = stop.get();
    hostOpts.onReadyForTest = [&](auto s, auto y) {
        pushSnap = std::move(s);
        pushYield = std::move(y);
        SetEvent(hostReady.get());
    };
    hostOpts.snapshotSourceForTest = [&](std::vector<HostIcon>& icons, bool& yielded, TrayHostYieldReason& yieldReason) {
        std::lock_guard lock(srcMu);
        icons = srcIcons;
        yielded = srcYielded;
        yieldReason = srcReason;
        sourceCalls.fetch_add(1);
    };

    std::atomic<int> exitCode{-1};
    StopThreadGuard hostGuard;
    hostGuard.stopEvent = stop.get();
    hostGuard.th = std::thread([&] { exitCode.store(RunDesktopAgentWithOptions(GetCurrentProcessId(), 802, GetModuleHandleW(nullptr), hostOpts)); });
    ASSERT_TRUE(WaitForSingleObject(hostReady.get(), 4000) == WAIT_OBJECT_0 && pushSnap && pushYield) << "YieldOrder host ready";

    pushYield();
    ASSERT_EQ(WaitForSingleObject(firstInFlightEvt.get(), 4000), WAIT_OBJECT_0) << "first event in flight and paused before HandleEvent";

    const int callsBeforeSnap = sourceCalls.load();
    pushSnap();
    EXPECT_TRUE(WaitUntil([&] { return sourceCalls.load() > callsBeforeSnap; })) << "STA PushTraySnapshot queued while event #1 in flight";
    std::this_thread::sleep_for(std::chrono::milliseconds(15));

    {
        std::lock_guard lock(srcMu);
        srcYielded = true;
        srcReason = TrayHostYieldReason::OtherProcess;
    }
    const int callsBeforeYield = sourceCalls.load();
    pushYield();
    EXPECT_TRUE(WaitUntil([&] { return sourceCalls.load() > callsBeforeYield; })) << "STA PushTrayYield queued after TraySnapshot";
    std::this_thread::sleep_for(std::chrono::milliseconds(15));

    SetEvent(releaseGateEvt.get());
    EXPECT_TRUE(WaitUntil([&] { return handledCount.load() >= 3 && client.Yielded() && client.YieldReason() == TrayHostYieldReason::OtherProcess; }, 4000))
        << "client processed all 3 queued events and preserved newer TrayYield";

    hostGuard.StopAndJoin();
    client.Shutdown();
    EXPECT_EQ(exitCode.load(), 0) << "YieldOrder host exited cleanly";
}

} // namespace
