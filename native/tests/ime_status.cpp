#include "shell/ime_status.h"
#include "ui/menu_bar.h"

#include <gtest/gtest.h>

using namespace atrium;

namespace {

ImeStatus Status(DWORD layout, bool ime, bool open, bool native, bool upper = false)
{
    ImeStatus status;
    status.layout = layout;
    status.ime = ime;
    status.open = open;
    status.native = native;
    status.upper = upper;
    return status;
}

TEST(ImeStatusTest, Glyphs)
{
    EXPECT_EQ(ImeGlyph(Status(0x08040804, true, true, true)), L"中") << "Chinese composing shows 中";
    EXPECT_EQ(ImeGlyph(Status(0x04110411, true, true, true)), L"あ") << "Japanese composing shows あ";
    EXPECT_EQ(ImeGlyph(Status(0x04120412, true, true, true)), L"가") << "Korean composing shows 가";
    EXPECT_EQ(ImeGlyph(Status(0x04090409, false, false, false)), L"a") << "latin direct input shows a";
    EXPECT_EQ(ImeGlyph(Status(0x04090409, false, false, false, true)), L"A") << "a Shift capital shows A";
    ImeStatus caps = Status(0x08040804, true, true, true);
    caps.caps = caps.upper = true;
    EXPECT_EQ(ImeGlyph(caps), L"A") << "CapsLock over a native method types capital Latin";
    caps.upper = false;
    EXPECT_EQ(ImeGlyph(caps), L"中") << "Shift under CapsLock gives the script back";
}

TEST(ImeStatusTest, News)
{
    const ImeStatus zh = Status(0x08040804, true, true, true);
    const ImeStatus en = Status(0x08040804, true, true, false);
    EXPECT_FALSE(zh.SameAs(en)) << "a conversion state change is news";
    ImeStatus caps = zh;
    caps.caps = caps.upper = true;
    EXPECT_FALSE(zh.SameAs(caps)) << "CapsLock's latch is news";
    ImeStatus shift = en;
    shift.upper = true;
    EXPECT_TRUE(en.SameAs(shift)) << "a Shift held alone is not news";
    EXPECT_FALSE(Status(0x04090409, false, false, false).SameAs(Status(0x04070407, false, false, false))) << "a language switch is news";
}

TEST(ImeStatusTest, Watch)
{
    ImeWatch watch;
    const HWND a = reinterpret_cast<HWND>(1), b = reinterpret_cast<HWND>(2);
    const ImeStatus zh = Status(0x08040804, true, true, true);
    const ImeStatus en = Status(0x08040804, true, true, false);
    EXPECT_FALSE(watch.Update(a, zh)) << "the first read only seeds the baseline";
    EXPECT_FALSE(watch.Update(a, zh)) << "the same state never announces twice";
    EXPECT_TRUE(watch.Update(a, en)) << "a switch announces";
    EXPECT_FALSE(watch.State().native) << "the announced state is the newest one";
    EXPECT_TRUE(watch.Update(a, zh)) << "switching back announces too";
    EXPECT_FALSE(watch.Update(b, en)) << "another window brings its own state without news";
    EXPECT_TRUE(watch.State().layout == zh.layout && !watch.State().native) << "that window's state reseeded the baseline";
    ImeStatus stalled = en;
    stalled.reliable = false;
    EXPECT_FALSE(watch.Update(b, stalled)) << "a stalled read announces nothing";
}

TEST(ImeStatusTest, CarryForward)
{
    const ImeStatus last = Status(0x08040804, true, true, true);
    ImeStatus stalled = Status(0x08040804, true, false, false);
    stalled.reliable = false;
    ImeCarryForward(stalled, last);
    EXPECT_TRUE(stalled.open && stalled.native) << "a stalled read of the same layout carries the conversion state forward";
    ImeStatus other = Status(0x04090409, false, false, false);
    other.reliable = false;
    ImeCarryForward(other, last);
    EXPECT_TRUE(!other.open && !other.native) << "a different layout is not carried into";
}

TEST(ImeStatusTest, WakeKeys)
{
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_SHIFT, true, false, false)) << "Shift down wakes";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_SHIFT, false, false, false)) << "Shift up wakes for Chinese IME toggle";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_LSHIFT, false, false, false)) << "Left Shift up wakes";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_RSHIFT, false, false, false)) << "Right Shift up wakes";
    EXPECT_FALSE(ImeShouldWakeOnKey(VK_CONTROL, true, false, false)) << "Ctrl down alone does not wake";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_CONTROL, false, false, false)) << "Ctrl up wakes for IMEs that toggle on release";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_CAPITAL, true, false, false)) << "CapsLock down wakes";
    EXPECT_FALSE(ImeShouldWakeOnKey(VK_CAPITAL, false, false, false)) << "CapsLock up does not wake";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_KANA, true, false, false)) << "Kana/Hangul key down wakes";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_SPACE, true, true, false)) << "Win/Ctrl+Space down wakes";
    EXPECT_TRUE(ImeShouldWakeOnKey(VK_SPACE, true, false, true)) << "replayed Win+Space down wakes";
    EXPECT_FALSE(ImeShouldWakeOnKey(VK_SPACE, true, false, false)) << "plain Space does not wake";
    EXPECT_TRUE(!ImeShouldWakeOnKey('A', true, false, false) && !ImeShouldWakeOnKey('A', false, false, false)) << "typing keys never wake";
}

TEST(ImeStatusTest, MenuBarImeDecoupledFromDockImeStatus)
{
    const std::vector<std::wstring> withIme{L"ime", L"clock"};
    const std::vector<std::wstring> noIme{L"clock"};

    EXPECT_TRUE(MenuBarShowsIme(true, withIme));
    EXPECT_FALSE(MenuBarShowsIme(false, withIme));
    EXPECT_FALSE(MenuBarShowsIme(true, noIme));

    EXPECT_TRUE(ShouldEnableImeWatcher(false, false, true, withIme))
        << "#370-4: MenuBar IME item keeps ImeWatcher active even when Dock and s.imeStatus are off";
    EXPECT_TRUE(ShouldEnableImeWatcher(true, false, true, withIme)) << "#370-4: MenuBar IME item keeps ImeWatcher active even when Dock imeStatus is off";
    EXPECT_FALSE(ShouldEnableImeWatcher(true, false, true, noIme));
    EXPECT_FALSE(ShouldEnableImeWatcher(true, false, false, withIme));
    EXPECT_TRUE(ShouldEnableImeWatcher(true, true, false, noIme));
}

} // namespace
