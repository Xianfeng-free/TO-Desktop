#include "settings.h"
#include "shell/desktop_shelf.h"
#include "shell/media_session.h"
#include "ui/desktop_widgets.h"
#include "ui/widget_internal.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

namespace to {

namespace {
void PumpBriefStaMessages(DWORD ms);
}

struct DesktopWidgetsTestAccess {
    static bool Enabled(const DesktopWidgets& dw) { return dw.enabled_; }
    static size_t WidgetCount(const DesktopWidgets& dw) { return dw.widgets_.size(); }
    static bool HasMediaWatcher(const DesktopWidgets& dw) { return dw.media_ != nullptr; }
    static bool HasShelf(const DesktopWidgets& dw) { return dw.shelf_ != nullptr; }
    static bool HasHooks(const DesktopWidgets& dw) { return dw.hook_ || dw.minHook_ || dw.showHook_ || dw.uncloakHook_; }
    static bool ShowsFile(const DesktopWidgets& dw, const std::wstring& name)
    {
        return std::ranges::any_of(dw.shelfItems_, [&](const auto& item) { return item.stored && item.name == name; });
    }
    // Use the buttons from the real paint pass and exercise the non-editable mouse path.
    static void PressWater(DesktopWidgets& dw, WidgetSize size, bool add)
    {
        auto& w = *dw.widgets_.front();
        ASSERT_EQ(w.kind, WidgetKind::Water);
        ASSERT_TRUE(w.surface);
        if (w.size != size)
            dw.Resize(w, size);
        ASSERT_EQ(w.size, size);
        const float scale = w.surface->Scale();
        w.hits.clear();
        w.surface->Invalidate();
        for (int i = 0; w.hits.empty() && i < 50; ++i)
            PumpBriefStaMessages(20);
        const auto button = std::ranges::find(w.hits, add ? L"water:add" : L"water:undo", &WidgetHit::id);
        ASSERT_NE(button, w.hits.end());
        const auto rect = button->rect;
        const int x = int((rect.left + rect.right) * scale / 2);
        const int y = int((rect.top + rect.bottom) * scale / 2);
        const auto location = MAKELPARAM(x, y);
        LRESULT result{};
        ASSERT_TRUE(dw.Message(w, WM_LBUTTONDOWN, MK_LBUTTON, location, result));
        EXPECT_FALSE(w.resizing);
        ASSERT_TRUE(dw.Message(w, WM_LBUTTONUP, 0, location, result));
    }
    static void ExerciseColumn(DesktopWidgets& dw)
    {
        ASSERT_EQ(dw.widgets_.size(), 3u);
        auto& top = *dw.widgets_[0];
        auto& middle = *dw.widgets_[1];
        auto& bottom = *dw.widgets_[2];
        const auto* display = dw.FindActiveDisplay(top.display);
        ASSERT_TRUE(display);
        const float scale = WidgetDisplayScale(*display);
        auto pixels = [&](float dip) { return LONG(std::lround(dip * scale)); };
        auto position = [](const auto& w) { return w.glideMs ? w.glideTo : w.surface->Rect(); };
        auto adjacent = [&](auto& box) {
            auto r = position(top);
            OffsetRect(&r, 0, pixels(60));
            r.bottom = r.top + pixels(40);
            return dw.DockFoldedShelf(box, r, {r.left + 5, r.top + 5});
        };

        // A dragged open box must not link, nor should a folded one dock to an open box.
        EXPECT_FALSE(adjacent(middle));
        dw.ToggleShelf(top);
        EXPECT_FALSE(adjacent(middle));
        dw.ToggleShelf(middle);
        dw.ToggleShelf(bottom);
        EXPECT_EQ(bottom.content.stackOrder, 3);
        EXPECT_EQ(position(bottom).top - position(top).top, pixels(120));
        EXPECT_TRUE(dw.Fits(*display, top.col, top.row + 1, WidgetSize::Small, nullptr));
        dw.ToggleShelf(top);
        EXPECT_EQ(position(middle).top - position(top).top, pixels(180));
        EXPECT_EQ(position(bottom).top - position(top).top, pixels(240));
        EXPECT_FALSE(dw.Fits(*display, top.col, top.row + 1, WidgetSize::Small, nullptr));
        dw.ToggleShelf(top);
        EXPECT_EQ(position(bottom).top - position(top).top, pixels(120));
        // Insert just after the top, then persist the order with the middle expanded.
        ASSERT_TRUE(adjacent(bottom));
        dw.RefitToGrid(false);
        EXPECT_EQ(bottom.content.stackOrder, 2);
        EXPECT_EQ(middle.content.stackOrder, 3);
        dw.ToggleShelf(bottom);
        EXPECT_EQ(position(middle).top - position(top).top, pixels(240));
    }

    static void VerifyColumnReload(DesktopWidgets& dw)
    {
        ASSERT_EQ(dw.widgets_.size(), 3u);
        auto& top = *dw.widgets_[0];
        auto& middle = *dw.widgets_[1];
        auto& bottom = *dw.widgets_[2];
        EXPECT_EQ(bottom.content.stackOrder, 2);
        EXPECT_FALSE(bottom.content.rolledUp);
        EXPECT_FLOAT_EQ(middle.stackOffset, 240);
        dw.RemoveNow(bottom);
        EXPECT_FLOAT_EQ(middle.stackOffset, 60);
        EXPECT_EQ(top.OccupiedRows(), 1);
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

TEST(DesktopWidgetsLifecycleTest, ShelfColumnCollapseDockAndReload)
{
    const auto dir = DataDirectory();
    if (dir.find(L"desktop_widgets_lifecycle") == std::wstring::npos)
        GTEST_SKIP() << "Requires isolated widget data";
    ASSERT_TRUE(WriteTextFile(dir + L"\\widgets.json", LR"({"widgets":[
        {"kind":"deskbox","groupTitle":"One","size":"small","col":0,"row":0},
        {"kind":"deskbox","groupTitle":"Two","size":"small","col":0,"row":1},
        {"kind":"deskbox","groupTitle":"Three","size":"small","col":0,"row":2}
    ]})"));
    DesktopWidgets dw(GetModuleHandleW(nullptr));
    dw.SetEnabled(true);
    DesktopWidgetsTestAccess::ExerciseColumn(dw);
    dw.SetEnabled(false);
    dw.SetEnabled(true);
    DesktopWidgetsTestAccess::VerifyColumnReload(dw);
    dw.SetEnabled(false);
}

TEST(DesktopWidgetsLifecycleTest, WaterButtonsPersistInAllSizes)
{
    const auto dir = DataDirectory();
    if (dir.find(L"desktop_widgets_lifecycle") == std::wstring::npos)
        GTEST_SKIP() << "Requires isolated widget data";
    ASSERT_TRUE(WriteTextFile(dir + L"\\water.json", LR"({"20240229":4})"));
    ASSERT_TRUE(WriteTextFile(dir + L"\\widgets.json", LR"({"widgets":[{"kind":"water","size":"medium","col":0,"row":0}]})"));
    DesktopWidgets widgets(GetModuleHandleW(nullptr));
    widgets.SetEnabled(true);
    ASSERT_EQ(DesktopWidgetsTestAccess::WidgetCount(widgets), 1u);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    for (auto size : {WidgetSize::Medium, WidgetSize::Small, WidgetSize::Large}) {
        DesktopWidgetsTestAccess::PressWater(widgets, size, true);
        EXPECT_EQ(WaterWeek(now).cups.back(), 1);
        EXPECT_EQ(WaterWeek(SYSTEMTIME{2024, 3, 5, 1}).cups[5], 4);
        EXPECT_EQ(WaterWeek(now).cups.back(), 1); // read back from disk after a day switch
        DesktopWidgetsTestAccess::PressWater(widgets, size, false);
        DesktopWidgetsTestAccess::PressWater(widgets, size, false);
        EXPECT_EQ(WaterWeek(now).cups.back(), 0);
    }
    const SYSTEMTIME march{2024, 3, 5, 1};
    EXPECT_EQ(WaterWeek(march).cups[5], 4);
    ASSERT_TRUE(ChangeWater(WaterAction::RaiseGoal, now));
    EXPECT_EQ(WaterWeek(now).goal, 9);
    EXPECT_NE(ReadTextFile(dir + L"\\water.json").find(L"\"goal\":9"), std::wstring::npos);
    widgets.SetEnabled(false);
}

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
    ASSERT_TRUE(WriteTextFile(dir + L"\\organizer-rules.json",
                              LR"({"automatic":true,"cells":[{"name":"Docs","patterns":"docx"}],"root":")" + store.generic_wstring() + LR"("})"));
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
