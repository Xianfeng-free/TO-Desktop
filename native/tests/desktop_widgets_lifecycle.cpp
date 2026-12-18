#include "settings.h"
#include "shell/desktop_shelf.h"
#include "shell/media_session.h"
#include "ui/desktop_widgets.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace to {

struct DesktopWidgetsTestAccess {
    static bool Enabled(const DesktopWidgets& dw) { return dw.enabled_; }
    static size_t WidgetCount(const DesktopWidgets& dw) { return dw.widgets_.size(); }
    static bool HasMediaWatcher(const DesktopWidgets& dw) { return dw.media_ != nullptr; }
    static bool HasShelf(const DesktopWidgets& dw) { return dw.shelf_ != nullptr; }
    static bool HasHooks(const DesktopWidgets& dw) { return dw.hook_ || dw.minHook_ || dw.showHook_ || dw.uncloakHook_; }
    static bool ShowsFile(const DesktopWidgets& dw, const std::wstring& name)
    {
        for (const auto& item : dw.shelfItems_)
            if (item.stored && item.name == name)
                return true;
        return false;
    }
    static HWND Host(const DesktopWidgets& dw) { return dw.host_; }
};

namespace {

void PumpBriefStaMessages(DWORD ms)
{
    const ULONGLONG deadline = GetTickCount64() + ms;
    for (;;) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline)
            break;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(std::min<ULONGLONG>(20, deadline - now)), QS_ALLINPUT);
    }
}

} // namespace

TEST(DesktopWidgetsLifecycleTest, SetEnabledFalseStopsSourcesAndDestroysCleanly)
{
    const std::wstring dir = DataDirectory();
    if (dir.find(L"desktop_widgets_lifecycle") == std::wstring::npos)
        GTEST_SKIP() << "Requires isolated --development --data-dir desktop_widgets_lifecycle";

    const std::filesystem::path widgetsPath = std::filesystem::path(dir) / L"widgets.json";
    {
        std::ofstream f(widgetsPath, std::ios::binary | std::ios::trunc);
        f << R"({"widgets":[{"kind":"music","size":"medium","col":0,"row":0},{"kind":"deskbox","size":"large","col":2,"row":0,"groupTitle":"Docs"}]})";
        ASSERT_TRUE(f.good());
    }

    ASSERT_FALSE(DataDirectoryArgs().empty());
    namespace fs = std::filesystem;
    auto desk = fs::path(dir) / L"Desktop";
    auto store = fs::path(dir) / L"Storage";
    fs::create_directories(desk);
    auto sample = std::to_wstring(GetCurrentProcessId()) + L".docx";
    std::ofstream(desk / sample) << "test";
    ASSERT_TRUE(WriteTextFile(dir + L"\\organizer-rules.json", LR"({"automatic":true,"cells":[{"name":"Docs","patterns":"docx"}],"root":")" +
                                                                   store.generic_wstring() + LR"("})"));
    DesktopWidgets widgets(GetModuleHandleW(nullptr));
    ASSERT_NE(DesktopWidgetsTestAccess::Host(widgets), nullptr);

    widgets.SetEnabled(true);
    const auto deadline = GetTickCount64() + 5000;
    while (!DesktopWidgetsTestAccess::ShowsFile(widgets, sample) && GetTickCount64() < deadline)
        PumpBriefStaMessages(40);
    EXPECT_TRUE(DesktopWidgetsTestAccess::ShowsFile(widgets, sample));
    EXPECT_FALSE(fs::exists(desk / sample));
    EXPECT_TRUE(fs::exists(store / L"Docs" / sample));
    EXPECT_TRUE(DesktopWidgetsTestAccess::Enabled(widgets));
    EXPECT_EQ(DesktopWidgetsTestAccess::WidgetCount(widgets), 2u);
    EXPECT_TRUE(DesktopWidgetsTestAccess::HasMediaWatcher(widgets));
    EXPECT_TRUE(DesktopWidgetsTestAccess::HasShelf(widgets));
    EXPECT_TRUE(DesktopWidgetsTestAccess::HasHooks(widgets));

    widgets.SetEnabled(false);
    EXPECT_FALSE(DesktopWidgetsTestAccess::Enabled(widgets));
    EXPECT_EQ(DesktopWidgetsTestAccess::WidgetCount(widgets), 0u);
    EXPECT_FALSE(DesktopWidgetsTestAccess::HasMediaWatcher(widgets));
    EXPECT_FALSE(DesktopWidgetsTestAccess::HasHooks(widgets));
    // Calling SetEnabled(false) a second time must remain an idempotent no-op.
    widgets.SetEnabled(false);
    // Turning the widgets off keeps the organized files in their folders.
    PumpBriefStaMessages(400);
    EXPECT_FALSE(fs::exists(desk / sample));
    EXPECT_TRUE(fs::exists(store / L"Docs" / sample));
    fs::remove(store / L"Docs" / sample);
}

} // namespace to
