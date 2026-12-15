#include "open_settings_queue.h"

#include <gtest/gtest.h>

#include <atomic>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace atrium {

namespace {

struct HiddenMessageWindow {
    HWND hwnd = nullptr;
    ATOM atom = 0;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    OpenSettingsQueue queue;
    std::vector<std::pair<bool, std::wstring>> dispatched;

    HiddenMessageWindow()
    {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = &Proc;
        wc.hInstance = instance;
        wc.lpszClassName = L"AtriumOpenSettingsQueueTestWindow";
        atom = RegisterClassExW(&wc);
        hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, instance, this);
        if (hwnd)
            queue.Attach(hwnd);
    }

    ~HiddenMessageWindow()
    {
        if (hwnd)
            DestroyWindow(hwnd);
        if (atom)
            UnregisterClassW(reinterpret_cast<LPCWSTR>(static_cast<ULONG_PTR>(atom)), instance);
    }

    HiddenMessageWindow(const HiddenMessageWindow&) = delete;
    HiddenMessageWindow& operator=(const HiddenMessageWindow&) = delete;

    void PumpAll(DWORD maxWaitMs = 200)
    {
        const ULONGLONG deadline = GetTickCount64() + maxWaitMs;
        for (;;) {
            MSG msg{};
            while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (GetTickCount64() >= deadline)
                break;
            if (!PeekMessageW(&msg, hwnd, 0, 0, PM_NOREMOVE))
                break;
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
        auto* self = reinterpret_cast<HiddenMessageWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (!self)
            return DefWindowProcW(h, m, w, l);
        if (m == WM_DESTROY) {
            self->queue.DetachAndClear();
            self->hwnd = nullptr;
            return 0;
        }
        if (DispatchOpenSettingsMessage(m, self->queue,
                                        [self](bool quiet, const wchar_t* target) { self->dispatched.emplace_back(quiet, target ? target : L""); }))
            return 0;
        return DefWindowProcW(h, m, w, l);
    }
};

} // namespace

TEST(OpenSettingsQueueTest, ExternalOpenIgnoresUntrustedLParam)
{
    HiddenMessageWindow win;
    ASSERT_NE(win.hwnd, nullptr);
    EXPECT_TRUE(win.queue.Enqueue(L"about"));
    // Cross-process WM_OPEN_SETTINGS must ignore arbitrary wParam/lParam pointers and leave queued pages intact.
    SendMessageW(win.hwnd, WM_OPEN_SETTINGS, 0x1234, static_cast<LPARAM>(0x0000DEAD0001LL));
    ASSERT_EQ(win.dispatched.size(), 1u);
    EXPECT_FALSE(win.dispatched[0].first);
    EXPECT_TRUE(win.dispatched[0].second.empty());

    win.PumpAll();
    ASSERT_EQ(win.dispatched.size(), 2u);
    EXPECT_TRUE(win.dispatched[1].first);
    EXPECT_EQ(win.dispatched[1].second, L"about");
}

TEST(OpenSettingsQueueTest, TwoQueuedRequestsDoNotTriggerThirdLaunch)
{
    HiddenMessageWindow win;
    ASSERT_NE(win.hwnd, nullptr);
    EXPECT_TRUE(win.queue.Enqueue(L"widgets"));
    EXPECT_TRUE(win.queue.Enqueue(L""));
    win.PumpAll();
    ASSERT_EQ(win.dispatched.size(), 2u);
    EXPECT_EQ(win.dispatched[0], (std::pair<bool, std::wstring>{true, L"widgets"}));
    EXPECT_EQ(win.dispatched[1], (std::pair<bool, std::wstring>{false, L""}));
}

TEST(OpenSettingsQueueTest, EnforcesBoundByEvictingOldest)
{
    HiddenMessageWindow win;
    ASSERT_NE(win.hwnd, nullptr);
    constexpr size_t kTotal = OpenSettingsQueue::kMaxPending + 8;
    for (size_t i = 0; i < kTotal; ++i)
        EXPECT_TRUE(win.queue.Enqueue(L"p" + std::to_wstring(i)));
    win.PumpAll();
    ASSERT_EQ(win.dispatched.size(), OpenSettingsQueue::kMaxPending);
    EXPECT_EQ(win.dispatched.front().second, L"p8");
    EXPECT_EQ(win.dispatched.back().second, L"p" + std::to_wstring(kTotal - 1));
}

TEST(OpenSettingsQueueTest, ConcurrentProducersRaceDestroyWindowCleanly)
{
    for (int round = 0; round < 10; ++round) {
        HiddenMessageWindow win;
        ASSERT_NE(win.hwnd, nullptr);
        std::atomic<bool> go{false};
        std::atomic<bool> stop{false};
        std::vector<std::thread> threads;
        threads.reserve(4);
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&, t] {
                while (!go.load(std::memory_order_acquire))
                    std::this_thread::yield();
                for (int i = 0; i < 64 && !stop.load(std::memory_order_relaxed); ++i)
                    win.queue.Enqueue(L"t" + std::to_wstring(t) + L"_" + std::to_wstring(i));
            });
        }
        go.store(true, std::memory_order_release);
        std::this_thread::yield();
        DestroyWindow(win.hwnd);
        stop.store(true, std::memory_order_release);
        for (auto& th : threads)
            th.join();
        EXPECT_FALSE(win.queue.Enqueue(L"after_destroy"));
        EXPECT_TRUE(win.queue.TakeAll().empty());
    }
}

} // namespace atrium
