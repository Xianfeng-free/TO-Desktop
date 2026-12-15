#include "indexer_log.h"

#include "index_cache.h"

#include <windows.h>

#include <mutex>
#include <string>

namespace atrium::index {

namespace {

constexpr uint64_t kMaxLogBytes = 4ULL << 20;

std::mutex g_logMutex;
std::wstring g_logPath;
std::wstring g_backupPath;
HANDLE g_logHandle = INVALID_HANDLE_VALUE;
uint64_t g_logBytes = 0;
bool g_mirrorConsole = false;

std::string WideToUtf8(std::wstring_view wide)
{
    if (wide.empty())
        return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0)
        return {};
    std::string utf8(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

void OpenOrRotateLocked()
{
    if (g_logPath.empty())
        return;
    if (g_logHandle != INVALID_HANDLE_VALUE && g_logBytes <= kMaxLogBytes)
        return;
    if (g_logHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
        MoveFileExW(g_logPath.c_str(), g_backupPath.c_str(), MOVEFILE_REPLACE_EXISTING);
        g_logBytes = 0;
    } else {
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &data)) {
            const uint64_t size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
            if (size > kMaxLogBytes)
                MoveFileExW(g_logPath.c_str(), g_backupPath.c_str(), MOVEFILE_REPLACE_EXISTING);
            else
                g_logBytes = size;
        }
    }
    g_logHandle = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
}

} // namespace

void InitIndexerLog(std::wstring_view logDir, bool mirrorToConsole)
{
    std::lock_guard lock(g_logMutex);
    g_mirrorConsole = mirrorToConsole;
    if (g_logHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
    }
    g_logPath.clear();
    g_backupPath.clear();
    g_logBytes = 0;

    if (!logDir.empty()) {
        EnsureDirectoryTree(logDir);
        std::wstring base(logDir);
        while (!base.empty() && (base.back() == L'\\' || base.back() == L'/'))
            base.pop_back();
        g_logPath = base + L"\\indexer.log";
        g_backupPath = base + L"\\indexer.1.log";
        OpenOrRotateLocked();
    }
}

void WriteIndexerLog(std::wstring_view message)
{
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t prefix[64]{};
    swprintf_s(prefix, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu] ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
               GetCurrentThreadId());

    std::wstring line(prefix);
    line.append(message);
    line.push_back(L'\n');
    const std::string utf8 = WideToUtf8(line);
    if (utf8.empty())
        return;

    std::lock_guard lock(g_logMutex);
    if (g_mirrorConsole) {
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (out != nullptr && out != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            WriteFile(out, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
        }
    }
    if (!g_logPath.empty()) {
        OpenOrRotateLocked();
        if (g_logHandle != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (WriteFile(g_logHandle, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr))
                g_logBytes += written;
        }
    }
}

void CloseIndexerLog()
{
    std::lock_guard lock(g_logMutex);
    if (g_logHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_logHandle);
        g_logHandle = INVALID_HANDLE_VALUE;
    }
}

} // namespace atrium::index
