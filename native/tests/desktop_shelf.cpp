#include "shell/desktop_shelf.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace to {

namespace {

struct TempShelfDir {
    std::filesystem::path root;

    explicit TempShelfDir(const wchar_t* tag)
    {
        root = std::filesystem::temp_directory_path() / (std::wstring(L"to-shelf-test-") + tag + L"-" + std::to_wstring(GetCurrentProcessId()));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root, ec);
    }

    ~TempShelfDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    TempShelfDir(const TempShelfDir&) = delete;
    TempShelfDir& operator=(const TempShelfDir&) = delete;
};

struct ShelfNotifyWindow {
    HWND hwnd = nullptr;
    ATOM atom = 0;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    static constexpr UINT kMsg = WM_APP + 50;
    std::atomic<int> notifications{0};

    ShelfNotifyWindow()
    {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = &Proc;
        wc.hInstance = instance;
        wc.lpszClassName = L"TOShelfNotifyTest";
        atom = RegisterClassExW(&wc);
        hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
    }

    ~ShelfNotifyWindow()
    {
        if (hwnd)
            DestroyWindow(hwnd);
        if (atom)
            UnregisterClassW(reinterpret_cast<LPCWSTR>(static_cast<ULONG_PTR>(atom)), instance);
    }

    ShelfNotifyWindow(const ShelfNotifyWindow&) = delete;
    ShelfNotifyWindow& operator=(const ShelfNotifyWindow&) = delete;

    void PumpFor(DWORD ms) const
    {
        const ULONGLONG deadline = GetTickCount64() + ms;
        for (;;) {
            MSG msg{};
            while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            const ULONGLONG now = GetTickCount64();
            if (now >= deadline)
                break;
            MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(std::min<ULONGLONG>(25, deadline - now)), QS_ALLINPUT);
        }
    }

private:
    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l)
    {
        if (m == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(l);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
            return TRUE;
        }
        auto* self = reinterpret_cast<ShelfNotifyWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (self && m == kMsg) {
            self->notifications.fetch_add(1, std::memory_order_relaxed);
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }
};

void WriteEmptyFile(const std::filesystem::path& p)
{
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << "x";
}

} // namespace

TEST(DesktopShelfTest, WorkerObservesTempDirectoryAndStopsCleanly)
{
    TempShelfDir tmp(L"worker");
    const std::filesystem::path dir1 = tmp.root / L"desk";
    std::filesystem::create_directories(dir1);
    WriteEmptyFile(dir1 / L"initial.txt");

    ShelfNotifyWindow win;
    ASSERT_NE(win.hwnd, nullptr);
    {
        DesktopShelf shelf(win.hwnd, ShelfNotifyWindow::kMsg, {dir1.wstring()});
        shelf.SetActive(true, 32);

        const ULONGLONG readyDeadline = GetTickCount64() + 4000;
        while (!shelf.Read() && GetTickCount64() < readyDeadline)
            win.PumpFor(20);
        ASSERT_TRUE(shelf.Read());
        win.PumpFor(30);

        const int beforeNotes = win.notifications.load(std::memory_order_relaxed);
        WriteEmptyFile(dir1 / L"added.txt");
        const ULONGLONG changeDeadline = GetTickCount64() + 4000;
        bool foundAdded = false;
        while (GetTickCount64() < changeDeadline) {
            win.PumpFor(25);
            const std::vector<ShelfItem> items = shelf.Latest();
            if (std::ranges::any_of(items, [](const ShelfItem& it) { return it.name == L"added.txt"; })) {
                foundAdded = true;
                // Latest() is published before PostMessage. Wait for both observations.
                if (win.notifications.load(std::memory_order_relaxed) > beforeNotes)
                    break;
            }
        }
        EXPECT_TRUE(foundAdded);
        EXPECT_GT(win.notifications.load(std::memory_order_relaxed), beforeNotes);
        shelf.SetActive(false, 32);
    }
}

} // namespace to
