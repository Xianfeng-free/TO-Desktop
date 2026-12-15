// Medium-integrity desktop interaction agent IPC protocol, bounded validation, same-user pipe helpers, and restart policy.
#pragma once

#include "shell/process_integrity.h"
#include "shell/tray_host.h"

#include <windows.h>
#include <objbase.h>
#include <unknwn.h>
#include <winrt/base.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <deque>
#include <memory>
#include <ranges>
#include <string>
#include <unordered_set>
#include <vector>

namespace atrium {

inline constexpr size_t kMaxAgentMessageBytes = 2 * 1024 * 1024;
inline constexpr size_t kMaxAgentTrayIcons = 128;
inline constexpr int kMaxAgentIconDimension = 256;
inline constexpr size_t kMaxAgentDropPaths = 64;
inline constexpr size_t kMaxAgentPathLength = 4096;
inline constexpr size_t kMaxAgentPackageFamilyLength = 256;
inline constexpr size_t kMaxAgentDropBars = 64;

inline std::wstring DesktopAgentCommandPipeName(DWORD sessionId, DWORD corePid, uint64_t generation)
{
    return L"\\\\.\\pipe\\Atrium.DesktopAgent.Cmd." + std::to_wstring(sessionId) + L"." + std::to_wstring(corePid) + L"." + std::to_wstring(generation);
}

inline std::wstring DesktopAgentEventPipeName(DWORD sessionId, DWORD corePid, uint64_t generation)
{
    return L"\\\\.\\pipe\\Atrium.DesktopAgent.Evt." + std::to_wstring(sessionId) + L"." + std::to_wstring(corePid) + L"." + std::to_wstring(generation);
}

inline DWORD CurrentProcessSessionId()
{
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    return session;
}

inline uint64_t ParseInstanceGenerationText(const std::wstring& text)
{
    if (text.empty() || !std::ranges::all_of(text, [](wchar_t ch) { return ch >= L'0' && ch <= L'9'; }))
        return 0;
    wchar_t* end = nullptr;
    errno = 0;
    const unsigned long long val = std::wcstoull(text.c_str(), &end, 10);
    return (errno == 0 && end != text.c_str() && *end == L'\0') ? static_cast<uint64_t>(val) : 0;
}

struct AgentBarRect {
    uint64_t id = 0;
    RECT rect{};
    bool visible = false;
};

inline bool operator==(const AgentBarRect& a, const AgentBarRect& b) { return a.id == b.id && a.visible == b.visible && EqualRect(&a.rect, &b.rect) != FALSE; }

struct AgentDragOverResult {
    bool allow = false;
    std::wstring key;
};

struct AgentTrayIconDto {
    std::wstring key;
    uint64_t hwnd = 0;
    UINT uid = 0;
    UINT callback = 0;
    UINT version = 0;
    bool showTip = false;
    std::wstring tip;
    std::wstring exe;
    DWORD pid = 0;
    uint64_t imageVersion = 0;
    bool hidden = false;
    uint64_t added = 0;
    bool flashing = false;
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels;
    std::wstring packageFamily;
    bool imageIsFallback = false;
};

struct AgentTraySnapshot {
    std::vector<AgentTrayIconDto> icons;
    bool yielded = false;
    TrayHostYieldReason yieldReason = TrayHostYieldReason::None;
};

enum class AgentCommandType { Ping, SetTrayHosting, SetTrayPlaces, TraySend, TrayHover, SyncDropBars, Quit };

struct AgentCommandMessage {
    AgentCommandType type = AgentCommandType::Ping;
    bool hosting = false;
    RECT anchor{};
    std::wstring key;
    tray::HostAction action = tray::HostAction::Left;
    POINT at{};
    RECT cell{};
    std::vector<AgentBarRect> bars;
};

struct AgentCommandReply {
    bool ok = false;
    DWORD pid = 0;
    uint64_t generation = 0;
    HostSendStatus sendStatus = HostSendStatus::NotSent;
    bool higherIntegrity = false;
    std::wstring error;
};

enum class AgentEventType { TraySnapshot, TrayYield, DragOver, DragLeave, Drop };

struct AgentEventMessage {
    AgentEventType type = AgentEventType::TraySnapshot;
    AgentTraySnapshot snapshot;
    bool yielded = false;
    TrayHostYieldReason yieldReason = TrayHostYieldReason::None;
    POINT pt{};
    std::wstring key;
    std::vector<std::wstring> paths;
};

struct AgentEventReply {
    bool ok = false;
    bool allow = false;
    std::wstring key;
    std::wstring error;
};

inline bool IsValidAgentTrayIconDto(const AgentTrayIconDto& icon)
{
    if (icon.key.empty() || icon.key.size() > kMaxAgentPathLength || icon.tip.size() > kMaxAgentPathLength || icon.exe.size() > kMaxAgentPathLength ||
        icon.packageFamily.size() > kMaxAgentPackageFamilyLength)
        return false;
    if (icon.width == 0 && icon.height == 0)
        return icon.pixels.empty();
    if (icon.width <= 0 || icon.height <= 0 || icon.width > kMaxAgentIconDimension || icon.height > kMaxAgentIconDimension)
        return false;
    return icon.pixels.size() == static_cast<size_t>(icon.width) * static_cast<size_t>(icon.height) * 4;
}

inline bool IsValidAgentDropPayload(const std::wstring& key, const std::vector<std::wstring>& paths)
{
    if (key.empty() || key.size() > kMaxAgentPathLength || paths.empty() || paths.size() > kMaxAgentDropPaths)
        return false;
    return std::ranges::all_of(paths, [](const std::wstring& p) { return !p.empty() && p.size() <= kMaxAgentPathLength; });
}

std::string SerializeAgentCommand(const AgentCommandMessage& msg);
bool ValidateAndParseAgentCommand(const std::string& raw, AgentCommandMessage& out);
std::string SerializeAgentCommandReply(const AgentCommandReply& reply);
bool ValidateAndParseAgentCommandReply(const std::string& raw, AgentCommandReply& out);

std::string SerializeAgentEvent(const AgentEventMessage& msg);
bool ValidateAndParseAgentEvent(const std::string& raw, AgentEventMessage& out);
std::string SerializeAgentEventReply(const AgentEventReply& reply);
bool ValidateAndParseAgentEventReply(const std::string& raw, AgentEventReply& out);

// Pure restart & degraded-mode supervisor policy for the Medium desktop agent.
struct DesktopAgentSupervisorPolicy {
    static constexpr int kMaxRestartAttempts = 3;
    static constexpr ULONGLONG kHealthyResetMs = 30000;
    static constexpr std::array<ULONGLONG, kMaxRestartAttempts> kBackoffMs{500, 1500, 4000};

    int failures = 0;
    bool exhausted = false;
    bool restartScheduled = false;
    ULONGLONG lastFailureAt = 0;
    ULONGLONG healthySince = 0;
    ULONGLONG nextRetryAt = 0;

    void Reset()
    {
        failures = 0;
        exhausted = false;
        restartScheduled = false;
        lastFailureAt = 0;
        healthySince = 0;
        nextRetryAt = 0;
    }

    void RecordHealthy(ULONGLONG nowMs)
    {
        if (healthySince == 0)
            healthySince = nowMs;
        if (nowMs >= healthySince && nowMs - healthySince >= kHealthyResetMs) {
            failures = 0;
            exhausted = false;
            restartScheduled = false;
        }
    }

    // Returns true if a restart should be scheduled, false when attempts are exhausted (degraded mode).
    bool RecordFailure(ULONGLONG nowMs)
    {
        healthySince = 0;
        lastFailureAt = nowMs;
        if (exhausted || failures >= kMaxRestartAttempts) {
            exhausted = true;
            restartScheduled = false;
            return false;
        }
        const ULONGLONG delay = kBackoffMs[static_cast<size_t>(failures)];
        ++failures;
        nextRetryAt = nowMs + delay;
        restartScheduled = true;
        return true;
    }

    void MarkRestartDispatched() { restartScheduled = false; }

    bool ShouldRestart(ULONGLONG nowMs) const { return !exhausted && restartScheduled && nowMs >= nextRetryAt; }

    ULONGLONG NextDelayMs() const
    {
        if (exhausted)
            return 0;
        const size_t idx = failures > 0 ? static_cast<size_t>(failures - 1) : 0;
        return kBackoffMs[idx < kMaxRestartAttempts ? idx : static_cast<size_t>(kMaxRestartAttempts - 1)];
    }
};

struct AgentPeerIdentity {
    DWORD pid = 0;
    FILETIME creationTime{};
    std::wstring imagePath;
    ProcessSecurityContext security;
    bool valid = false;
};

class RateLimitedLogGate {
public:
    explicit RateLimitedLogGate(ULONGLONG intervalMs = 5000) : intervalMs_(intervalMs) {}
    bool Allow(ULONGLONG nowMs, uint64_t& suppressedOut)
    {
        suppressedOut = 0;
        if (hasLogged_ && nowMs - lastLogMs_ < intervalMs_) {
            ++suppressed_;
            return false;
        }
        suppressedOut = suppressed_;
        suppressed_ = 0;
        lastLogMs_ = nowMs;
        hasLogged_ = true;
        return true;
    }
    void Reset() { hasLogged_ = false, lastLogMs_ = 0, suppressed_ = 0; }

private:
    ULONGLONG intervalMs_ = 5000;
    ULONGLONG lastLogMs_ = 0;
    uint64_t suppressed_ = 0;
    bool hasLogged_ = false;
};

inline HostIcon ConvertDtoToHostIcon(const AgentTrayIconDto& dto, const std::shared_ptr<const IconImage>& cachedImage)
{
    HostIcon icon;
    icon.key = dto.key, icon.hwnd = reinterpret_cast<HWND>(static_cast<uintptr_t>(dto.hwnd)), icon.uid = dto.uid;
    icon.callback = dto.callback, icon.version = dto.version, icon.showTip = dto.showTip, icon.tip = dto.tip;
    icon.exe = dto.exe, icon.packageFamily = dto.packageFamily, icon.pid = dto.pid, icon.imageVersion = dto.imageVersion;
    icon.hidden = dto.hidden, icon.added = dto.added, icon.imageIsFallback = dto.imageIsFallback;
    if (dto.width > 0 && dto.height > 0 && !dto.pixels.empty())
        icon.image = std::make_shared<const IconImage>(dto.width, dto.height, dto.pixels);
    else if (dto.imageVersion != 0)
        icon.image = cachedImage;
    return icon;
}

class TraySnapshotAckState {
public:
    void Reset()
    {
        confirmedSession_ = 0;
        confirmedVersions_.clear();
    }

    bool IsConfirmed(uint64_t evtSession, uint64_t imageVersion)
    {
        if (confirmedSession_ != evtSession) {
            confirmedSession_ = evtSession;
            confirmedVersions_.clear();
        }
        return imageVersion != 0 && confirmedVersions_.contains(imageVersion);
    }

    void RecordAck(uint64_t evtSession, const AgentTraySnapshot& snapshot, bool ackOk)
    {
        if (!ackOk)
            return;
        if (confirmedSession_ != evtSession) {
            confirmedSession_ = evtSession;
            confirmedVersions_.clear();
        }
        std::unordered_set<uint64_t> next;
        for (const auto& icon : snapshot.icons) {
            if (icon.imageVersion != 0 && (!icon.pixels.empty() || confirmedVersions_.contains(icon.imageVersion)))
                next.insert(icon.imageVersion);
        }
        confirmedVersions_ = std::move(next);
    }

    bool HasUnconfirmedWithEmptyPixels(uint64_t evtSession, const AgentTraySnapshot& snapshot)
    {
        return std::ranges::any_of(snapshot.icons, [&](const AgentTrayIconDto& icon) {
            return icon.imageVersion != 0 && icon.pixels.empty() && !IsConfirmed(evtSession, icon.imageVersion);
        });
    }

private:
    uint64_t confirmedSession_ = 0;
    std::unordered_set<uint64_t> confirmedVersions_;
};

inline AgentTrayIconDto BuildAgentTrayIconDto(const HostIcon& src, ULONGLONG nowMs, uint64_t evtSession, size_t rawPixelBudget, size_t& pixelBudgetUsed,
                                              TraySnapshotAckState& ackState, bool& deferredBitmapOut)
{
    AgentTrayIconDto dto;
    dto.key = src.key, dto.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(src.hwnd));
    dto.uid = src.uid, dto.callback = src.callback, dto.version = src.version, dto.showTip = src.showTip;
    dto.tip = (src.tip.size() <= kMaxAgentPathLength) ? src.tip : std::wstring{};
    dto.exe = (src.exe.size() <= kMaxAgentPathLength) ? src.exe : std::wstring{};
    dto.pid = src.pid, dto.imageVersion = src.imageVersion;
    dto.hidden = src.hidden, dto.added = src.added, dto.flashing = src.flash.until > nowMs;
    dto.packageFamily = (src.packageFamily.size() <= kMaxAgentPackageFamilyLength) ? src.packageFamily : std::wstring{};
    dto.imageIsFallback = src.imageIsFallback;
    if (src.image && !src.image->Empty() && src.imageVersion != 0) {
        const size_t byteSize = src.image->ByteSize();
        const bool dimsOk = src.image->width > 0 && src.image->height > 0 && src.image->width <= kMaxAgentIconDimension &&
                            src.image->height <= kMaxAgentIconDimension &&
                            byteSize == static_cast<size_t>(src.image->width) * static_cast<size_t>(src.image->height) * 4;
        if (!dimsOk) {
            dto.imageVersion = 0;
        } else if (!ackState.IsConfirmed(evtSession, src.imageVersion)) {
            if (pixelBudgetUsed + byteSize <= rawPixelBudget) {
                dto.width = src.image->width, dto.height = src.image->height, dto.pixels = src.image->Bytes();
                pixelBudgetUsed += byteSize;
            } else {
                deferredBitmapOut = true;
            }
        }
    } else {
        dto.imageVersion = 0;
    }
    return dto;
}

inline AgentEventMessage BuildAgentTraySnapshotEvent(const std::vector<HostIcon>& icons, bool yielded, TrayHostYieldReason yieldReason, ULONGLONG nowMs,
                                                     uint64_t evtSession, size_t rawPixelBudget, TraySnapshotAckState& ackState, bool& deferredBitmapOut,
                                                     size_t maxMessageBytes = kMaxAgentMessageBytes, std::string* serializedOut = nullptr)
{
    AgentEventMessage msg;
    msg.type = AgentEventType::TraySnapshot, msg.snapshot.yielded = yielded, msg.snapshot.yieldReason = yieldReason;
    deferredBitmapOut = false;
    size_t pixelBudgetUsed = 0;
    msg.snapshot.icons.reserve((std::min)(icons.size(), kMaxAgentTrayIcons));
    for (const HostIcon& src : icons) {
        if (msg.snapshot.icons.size() >= kMaxAgentTrayIcons)
            break;
        if (!src.key.empty() && src.key.size() <= kMaxAgentPathLength)
            msg.snapshot.icons.push_back(BuildAgentTrayIconDto(src, nowMs, evtSession, rawPixelBudget, pixelBudgetUsed, ackState, deferredBitmapOut));
    }
    // Over the size limit despite the pixel budget: the last pictures wait for the next snapshot, then the last icons.
    std::string payload = SerializeAgentEvent(msg);
    for (; payload.size() > maxMessageBytes && !msg.snapshot.icons.empty(); payload = SerializeAgentEvent(msg)) {
        const auto withPixels =
            std::ranges::find_if(std::views::reverse(msg.snapshot.icons), [](const AgentTrayIconDto& icon) { return !icon.pixels.empty(); });
        if (withPixels != std::views::reverse(msg.snapshot.icons).end()) {
            withPixels->width = 0, withPixels->height = 0, withPixels->pixels.clear();
            deferredBitmapOut = true;
        } else {
            msg.snapshot.icons.pop_back();
        }
    }
    if (serializedOut)
        *serializedOut = std::move(payload);
    return msg;
}

HANDLE CreateSameUserNamedPipeServer(const std::wstring& pipeName, DWORD bufferSize = 64 * 1024);
bool VerifyNamedPipeClientSameUser(HANDLE pipe);
bool VerifyNamedPipePeerProcess(HANDLE pipe, bool isServerSide, const std::wstring& expectedImagePath, bool requireNonElevated, AgentPeerIdentity& out,
                                winrt::handle* procOut = nullptr);
bool ConnectNamedPipeOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent);
bool ReadPipeMessageTimed(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, DWORD timeoutMs, std::string& messageOut, bool& disconnectedOut,
                          DWORD* lastErrorOut = nullptr);
inline bool ReadPipeMessageOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, std::string& messageOut, bool& disconnectedOut,
                                      DWORD* lastErrorOut = nullptr)
{
    return ReadPipeMessageTimed(pipe, ov, quitEvent, INFINITE, messageOut, disconnectedOut, lastErrorOut);
}
bool WritePipeMessageOverlapped(HANDLE pipe, OVERLAPPED& ov, HANDLE quitEvent, const std::string& message, DWORD* lastErrorOut = nullptr);
HANDLE ConnectSameUserPipeClient(const std::wstring& pipeName, DWORD timeoutMs, HANDLE quitEvent = nullptr);
bool SendPipeRequestOverlapped(HANDLE pipe, const std::string& request, std::string& replyOut, DWORD timeoutMs, HANDLE quitEvent = nullptr,
                               bool* writeCompletedOut = nullptr, DWORD* lastErrorOut = nullptr);
bool SendNamedPipeOneShot(const std::wstring& pipeName, const std::string& request, std::string& replyOut, DWORD timeoutMs, HANDLE quitEvent = nullptr);

} // namespace atrium
