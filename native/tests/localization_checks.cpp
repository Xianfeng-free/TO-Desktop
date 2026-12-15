// Checks the source-language fallback, a locale lookup, context fallback and
// the legacy Chinese data bridge. Run from the repository's test build so
// LocaleDir() can find locales/ by walking up.
#include "localization.h"
#include "localization_format.h"

#include <gtest/gtest.h>

#include <atomic>
#include <string>
#include <thread>

using namespace atrium;

namespace {

TEST(LocalizationTest, FallbacksAndLegacyAliases)
{
    SetLanguage(L"en");
    EXPECT_EQ(std::wstring(Tr(L"Open")), L"Open") << "the English key is the fallback";
    EXPECT_EQ(std::wstring(Tr(L"设置")), L"Settings") << "legacy OS/data names still bridge to English";

    SetLanguage(L"zh-Hans");
    EXPECT_EQ(std::wstring(Tr(L"Open")), L"打开");
    EXPECT_EQ(std::wstring(Tr(L"Open", L"menu")), L"打开") << "an absent context falls back to the plain key";
    EXPECT_EQ(std::wstring(Tr(L"设置")), L"设置");
    EXPECT_EQ(TrPlural(L"{0} test items", 2), L"2 项测试");

    SetLanguage(L"xx-missing");
    EXPECT_EQ(std::wstring(Tr(L"Open")), L"Open") << "an unknown locale falls back to English";
}

TEST(LocalizationTest, PointerStabilityAcrossLanguageSwitches)
{
    SetLanguage(L"zh-Hans");
    const wchar_t* saved = Tr(L"Could not write %s: %s (error %lu)");
    const std::wstring expected = saved;
    for (int i = 0; i < 50; ++i) {
        EXPECT_FALSE(SetLanguage(L"zh-Hans")) << "same-language application is a no-op";
        EXPECT_EQ(Tr(L"Could not write %s: %s (error %lu)"), saved) << "no-op settings reuse the same immutable strings";
        SetLanguage(L"en");
        EXPECT_EQ(std::wstring(saved), expected) << "pointers remain valid after a language switch";
        SetLanguage(L"zh-Hans");
    }
}

TEST(LocalizationTest, ContextsPluralsPrintfAndSecurity)
{
    SetLanguage(L"x-test");
    EXPECT_EQ(std::wstring(Tr(L"Open")), L"Aç") << "non-Chinese resources load";
    EXPECT_EQ(std::wstring(Tr(L"Open", L"menu")), L"Menüyü aç") << "contexts survive legacy aliases";
    EXPECT_EQ(std::wstring(Tr(L"打开", L"menu")), L"Menüyü aç") << "contexts survive legacy aliases";
    EXPECT_EQ(std::wstring(Tr(L"Open", L"absent")), L"Aç") << "contexts fall back to base keys";
    EXPECT_EQ(std::wstring(Tr(L"Empty")), L"Empty") << "empty translations fall back";
    EXPECT_EQ(std::wstring(Tr(L"Nul")), L"Nul") << "embedded NUL translations fall back";
    EXPECT_EQ(TrFormat(L"Read %s: %lu", L"file", 7ul), L"Read file: 7") << "wrong translated printf order falls back to English";
    EXPECT_EQ(TrFormat(L"Count %d", 5), L"Count 5") << "%n never reaches the CRT";
    EXPECT_EQ(TrFormat(L"Amount %.0f", 5.0), L"Amount 5") << "a translation cannot introduce huge precision";
    EXPECT_NE(TrFormat(L"Stars %*.*f", 6, 2, 1.25).find(L"1.25"), std::wstring::npos) << "width/precision arguments survive fallback";
    EXPECT_EQ(TrPlural(L"{0} files", 1), L"ONE 1") << "plural branches work";
    EXPECT_EQ(TrPlural(L"{0} files", 2), L"OTHER 2") << "plural branches work";
    EXPECT_EQ(TrPlural(L"{0} files", 2, L"menu"), L"MENU OTHER 2") << "plural contexts work";
    EXPECT_EQ(TrPlural(L"{0} and {0}", 2), L"2 / 2") << "all count occurrences are replaced";
    EXPECT_EQ(TrPlural(L"{{{0}}} files", 2), L"{2} test") << "escaped braces stay literal";
    EXPECT_EQ(TrPlural(L"{0} bad", 2), L"2 bad") << "invalid plurals fall back";
    EXPECT_EQ(TrPlural(L"{0} incomplete", 1), L"1 incomplete") << "invalid plurals fall back";

    SetLanguage(L"x-malformed");
    EXPECT_EQ(LanguageTag(), L"en") << "malformed resources do not retain a partial locale";
    EXPECT_EQ(std::wstring(Tr(L"Open")), L"Open") << "malformed resources do not retain a partial locale";

    SetLanguage(L"x-bom");
    EXPECT_EQ(std::wstring(Tr(L"Open")), L"BOM loaded") << "UTF-8 BOM resources load correctly";

    SetLanguage(L"../../x-test");
    EXPECT_EQ(LanguageTag(), L"en") << "language tags cannot traverse directories";

    SetLanguage(L"ZH-hans");
    EXPECT_EQ(LanguageTag(), L"zh-Hans") << "language tags and zh aliases are normalized";

    EXPECT_TRUE(localization::PrintfMatches(L"%*.*f %%", L"%*.*f %%")) << "printf stars and literal percent work";
    EXPECT_FALSE(localization::PrintfMatches(L"%s %lu", L"%lu %s")) << "printf type order is rejected";
    EXPECT_FALSE(localization::PrintfTokens(L"%2$s").has_value()) << "unsupported positional arguments are rejected";
}

TEST(LocalizationTest, ConcurrentReadsAndLanguageSwitches)
{
    SetLanguage(L"en");
    std::atomic_bool good = true;
    std::atomic_bool ready = false;
    std::thread reader([&] {
        ready = true;
        for (int i = 0; i < 3000; ++i) {
            const std::wstring text = Tr(L"Open");
            if (text != L"Open" && text != L"打开" && text != L"Aç")
                good = false;
            if (TrFormat(L"Count %d", 5) != L"Count 5")
                good = false;
        }
    });
    while (!ready)
        std::this_thread::yield();
    for (int i = 0; i < 1500; ++i)
        SetLanguage(i % 3 == 0 ? L"en" : i % 3 == 1 ? L"zh-Hans" : L"x-test");
    reader.join();
    EXPECT_TRUE(good) << "concurrent formatting and settings changes keep valid text";
}

} // namespace
