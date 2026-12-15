#include "launch_args.h"
#include "log.h"
#include "shell/process_integrity.h"
#include "shell/wifi.h"
#include "win32_path.h"

#include <gtest/gtest.h>
#include <shellapi.h>

#include <chrono>
#include <string>
#include <vector>

using namespace atrium;

namespace {

TEST(CoreExitTest, CoreLaunchOptions)
{
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--data-dir", L"D:\\tests\\--exit-case"});
        EXPECT_FALSE(opt.exitRequested) << "--data-dir value with --exit-case must not set exitRequested";
        EXPECT_FALSE(opt.guard) << "--data-dir value with --exit-case must not set guard";
        EXPECT_FALSE(opt.uninstall) << "--data-dir value with --exit-case must not set uninstall";
        EXPECT_FALSE(opt.debugCapturable) << "--data-dir value with --exit-case must not set debugCapturable";
        EXPECT_TRUE(opt.readyEvent.empty()) << "--data-dir value with --exit-case must leave readyEvent empty";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--data-dir", L"D:\\tests\\--guard 123"});
        EXPECT_FALSE(opt.guard) << "--data-dir value containing --guard 123 must not trigger guard";
        EXPECT_EQ(opt.guardPid, 0u) << "--data-dir value containing --guard 123 must leave guardPid=0";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--data-dir", L"D:\\tests\\--debug-capturable"});
        EXPECT_FALSE(opt.debugCapturable) << "--data-dir value containing --debug-capturable must not enable capture";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--data-dir", L"--exit"});
        EXPECT_FALSE(opt.exitRequested) << "--data-dir followed by --exit must treat --exit as the path value";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--exit-case"});
        EXPECT_FALSE(opt.exitRequested) << "--exit-case must not match --exit";
    }
    {
        const CoreLaunchOptions standalone = ParseCoreLaunchOptions({L"Atrium.exe", L"--uninstall"});
        const CoreLaunchOptions withExtra = ParseCoreLaunchOptions({L"Atrium.exe", L"--uninstall", L"--extra"});
        EXPECT_TRUE(standalone.uninstall) << "standalone --uninstall must set uninstall";
        EXPECT_FALSE(withExtra.uninstall) << "--uninstall with extra arguments must not set uninstall";
    }
    {
        const CoreLaunchOptions missing = ParseCoreLaunchOptions({L"Atrium.exe", L"--guard"});
        const CoreLaunchOptions zero = ParseCoreLaunchOptions({L"Atrium.exe", L"--guard", L"0"});
        const CoreLaunchOptions trailing = ParseCoreLaunchOptions({L"Atrium.exe", L"--guard", L"12abc"});
        EXPECT_TRUE(missing.guard && missing.guardPid == 0) << "bare --guard must set guard=true and guardPid=0";
        EXPECT_TRUE(zero.guard && zero.guardPid == 0) << "--guard 0 must leave guardPid=0";
        EXPECT_TRUE(trailing.guard && trailing.guardPid == 0) << "--guard 12abc must leave guardPid=0";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions(
            {L"Atrium.exe", L"--guard", L"4242", L"--data-dir", L"D:\\tests\\--exit-case", L"--ready-event", L"Local\\Atrium.Update.Core.abc"});
        EXPECT_TRUE(opt.guard && opt.guardPid == 4242 && !opt.exitRequested && opt.readyEvent == L"Local\\Atrium.Update.Core.abc")
            << "--guard 4242 with --data-dir and --ready-event must parse all tokens accurately";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--exit"});
        EXPECT_TRUE(opt.exitRequested && !opt.replace) << "exact --exit token must set exitRequested";
    }
    {
        const CoreLaunchOptions opt = ParseCoreLaunchOptions({L"Atrium.exe", L"--replace"});
        EXPECT_TRUE(opt.replace && !opt.exitRequested) << "exact --replace token must set replace";
    }
    {
        EXPECT_FALSE(IsHigherIntegrityRid(SECURITY_MANDATORY_MEDIUM_RID, SECURITY_MANDATORY_MEDIUM_RID)) << "same RID must not count as higher integrity";
        EXPECT_FALSE(IsHigherIntegrityRid(SECURITY_MANDATORY_HIGH_RID, SECURITY_MANDATORY_MEDIUM_RID)) << "lower RID must not count as higher integrity";
        EXPECT_TRUE(IsHigherIntegrityRid(SECURITY_MANDATORY_MEDIUM_RID, SECURITY_MANDATORY_HIGH_RID)) << "high RID > medium RID must count as higher";
        EXPECT_FALSE(IsElevatedIntegrityRid(SECURITY_MANDATORY_MEDIUM_RID)) << "medium RID must not count as elevated";
        EXPECT_TRUE(IsElevatedIntegrityRid(SECURITY_MANDATORY_HIGH_RID)) << "high RID must count as elevated";
        EXPECT_NE(SelfIntegrityRid(), 0u) << "SelfIntegrityRid must be non-zero";
    }
}

TEST(CoreExitTest, SettingsLaunchArgs)
{
    const std::wstring devArgs = L" --development --data-dir \"D:\\dev\\--exit-case\"";
    EXPECT_TRUE(FormatSettingsLaunchArgs(nullptr, L"").empty()) << "nullptr page + empty dev args must be empty";
    EXPECT_TRUE(FormatSettingsLaunchArgs(L"", L"").empty()) << "empty page + empty dev args must be empty";
    EXPECT_EQ(FormatSettingsLaunchArgs(L"widgets", L""), L"--page widgets") << "widgets + empty dev args must format --page widgets";
    EXPECT_EQ(FormatSettingsLaunchArgs(nullptr, devArgs), L"--development --data-dir \"D:\\dev\\--exit-case\"")
        << "nullptr page + dev args must trim leading space";
    EXPECT_EQ(FormatSettingsLaunchArgs(L"", devArgs), L"--development --data-dir \"D:\\dev\\--exit-case\"") << "empty page + dev args must trim leading space";
    EXPECT_EQ(FormatSettingsLaunchArgs(L"widgets", devArgs), L"--page widgets --development --data-dir \"D:\\dev\\--exit-case\"")
        << "widgets + dev args must join with a single space";

    const std::wstring backslashArgs = FormatSettingsLaunchArgs(L"widgets", L" --development --data-dir \"C:\\\\\"");
    const std::wstring cmdLine = L"\"Atrium.Settings.exe\" " + backslashArgs;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmdLine.c_str(), &argc);
    const bool roundTripOk = argv && argc == 6 && std::wstring(argv[1]) == L"--page" && std::wstring(argv[2]) == L"widgets" &&
                             std::wstring(argv[3]) == L"--development" && std::wstring(argv[4]) == L"--data-dir" && std::wstring(argv[5]) == L"C:\\";
    if (argv)
        LocalFree(static_cast<HLOCAL>(argv));
    EXPECT_TRUE(roundTripOk) << "FormatSettingsLaunchArgs with escaped trailing backslash must round-trip through CommandLineToArgvW";
}

TEST(CoreExitTest, ExecutableWindowMatching)
{
    const std::wstring self = ModulePath();
    ASSERT_FALSE(self.empty()) << "ModulePath must succeed";

    const std::wstring className = L"AtriumCoreExitTest_" + std::to_wstring(GetCurrentProcessId());
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = instance;
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = className.c_str();
    ASSERT_NE(RegisterClassExW(&wc), 0) << "RegisterClassExW must succeed";

    HWND hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, className.c_str(), L"CoreExitTest", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if (!hwnd) {
        UnregisterClassW(className.c_str(), instance);
        FAIL() << "CreateWindowExW must succeed";
    }

    const std::wstring otherPath = L"C:\\NonExistent\\OtherDir\\Atrium.exe";
    EXPECT_FALSE(SameExecutableWindow(nullptr)) << "null window must not match";
    EXPECT_TRUE(SameExecutableWindow(hwnd)) << "window owned by current exe must match ModulePath()";
    EXPECT_TRUE(SameExecutableWindow(hwnd, self)) << "window owned by current exe must match explicit self path";
    EXPECT_FALSE(SameExecutableWindow(hwnd, otherPath)) << "window must not match a different executable path";
    EXPECT_EQ(FindWindowForExecutable(className.c_str()), hwnd) << "FindWindowForExecutable must find matching window";
    EXPECT_EQ(FindWindowForExecutable(className.c_str(), otherPath), nullptr) << "FindWindowForExecutable must skip windows belonging to other executables";
    EXPECT_EQ(FindWindowForExecutable(L"AtriumCoreExitMissingClass"), nullptr) << "FindWindowForExecutable must return nullptr when class is absent";

    DestroyWindow(hwnd);
    UnregisterClassW(className.c_str(), instance);
    EXPECT_EQ(FindWindowForExecutable(className.c_str()), nullptr) << "destroyed window must not be found";
}

TEST(CoreExitTest, ListWifiCanceledSkipsSleep)
{
    HANDLE canceled = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    ASSERT_NE(canceled, nullptr) << "CreateEventW must succeed";
    const auto t0 = std::chrono::steady_clock::now();
    const std::vector<WifiNetwork> nets = ListWifi(true, canceled).networks;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CloseHandle(canceled);
    EXPECT_TRUE(nets.empty()) << "ListWifi(true, signaled) must return empty without 3.5s sleep";
    EXPECT_LT(ms, 1000) << "ListWifi(true, signaled) must return empty without 3.5s sleep";
}

TEST(CoreExitTest, ZShutdownLogStopsBackgroundLoggingCleanly)
{
    Log(L"core_exit: shutdown check");
    ShutdownLog();
    ShutdownLog();
    Log(L"core_exit: after shutdown");
    SUCCEED();
}

} // namespace
