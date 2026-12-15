#include "shell/system_search.h"

#include <algorithm>
#include <gtest/gtest.h>

using namespace atrium;

namespace {

bool HasId(const std::vector<CatalogApp>& apps, const std::wstring& id)
{
    return std::ranges::any_of(apps, [&](const auto& app) { return app.id == id; });
}

CatalogApp SystemTool(const std::wstring& id)
{
    CatalogApp app{L"System tool", id, {}, L"C:\\Windows\\System32\\SystemPropertiesAdvanced.exe"};
    app.searchOnly = true;
    return app;
}

} // namespace

TEST(SystemSearchIdentityTest, PinnedIdSurvivesCatalogChange)
{
    const auto setting = SystemTool(L"system-setting:environment");
    std::vector<CatalogApp> first;
    MergeSystemSearchApps(first, {setting});
    EXPECT_TRUE(HasId(first, setting.id)) << "The first catalog resolves a saved system pin";

    CatalogApp shortcut{L"Environment shortcut", L"C:\\Tools\\Environment.lnk", {}, setting.target};
    std::vector<CatalogApp> refreshed{shortcut};
    MergeSystemSearchApps(refreshed, {setting});
    MergeSystemSearchApps(refreshed, {setting});
    EXPECT_TRUE(HasId(refreshed, setting.id)) << "Adding an equivalent ordinary shortcut preserves the pinned system ID";
    EXPECT_TRUE(HasId(refreshed, shortcut.id)) << "The ordinary shortcut keeps its own ID";
    EXPECT_TRUE(refreshed.size() == 2) << "Repeated merging retains each distinct ID exactly once";
    const auto saved = std::ranges::find_if(refreshed, [&](const auto& app) { return app.id == setting.id; });
    if (saved != refreshed.end()) {
        const auto request = CatalogLaunchRequest(*saved);
        EXPECT_TRUE(request.target == setting.target && request.parameters == setting.args) << "The preserved pin still resolves the original launch target";
    }
    DeduplicateSystemSearchResults(refreshed);
    EXPECT_TRUE(refreshed.size() == 1 && refreshed.front().id == shortcut.id) << "The ordinary shortcut represents the preserved system alias in search";
}

TEST(SystemSearchIdentityTest, BluetoothAliasesStayHidden)
{
    CatalogApp modern{L"Bluetooth devices", L"system-setting:AAA_SettingsPageDevices", {}, L"ms-settings:bluetooth"};
    modern.searchOnly = true;
    CatalogApp legacy{L"Bluetooth settings", L"system-setting:AAA_SettingsPagePCSystemBluetooth", {}, L"ms-settings:bluetooth"};
    legacy.searchOnly = true;
    const std::vector<CatalogApp> full{modern, legacy};
    auto results = full;
    DeduplicateSystemSearchResults(results);
    EXPECT_TRUE(results.size() == 1) << "Modern and legacy Bluetooth links represent one result";

    results = {legacy};
    FilterHiddenSystemSearchResults(results, full, {modern.id});
    EXPECT_TRUE(results.empty()) << "The legacy alias stays hidden even when the hidden modern name does not match the query";
    results = {modern};
    FilterHiddenSystemSearchResults(results, full, {legacy.id});
    EXPECT_TRUE(results.empty()) << "Hiding the legacy Bluetooth link also hides its modern alias";
    results = full;
    FilterHiddenSystemSearchResults(results, full, {L"missing-id"});
    EXPECT_TRUE(results.size() == 2) << "A missing hidden ID does not suppress unrelated results";
    results = {legacy};
    FilterHiddenSystemSearchResults(results, {}, {legacy.id});
    EXPECT_TRUE(results.empty()) << "An explicitly hidden result is removed even without a catalog entry";
}

TEST(SystemSearchIdentityTest, OrdinaryRepresentatives)
{
    auto system = SystemTool(L"system-setting:environment");
    auto ordinary = system;
    ordinary.id = L"C:\\Tools\\First.lnk";
    ordinary.aumid = L"Desktop.Tool.Metadata";
    ordinary.searchOnly = false;
    auto secondOrdinary = ordinary;
    secondOrdinary.id = L"C:\\Tools\\Second.lnk";
    std::vector<CatalogApp> results{system, ordinary, secondOrdinary};
    DeduplicateSystemSearchResults(results);
    EXPECT_TRUE(results.size() == 2 && results[0].id == ordinary.id && results[1].id == secondOrdinary.id)
        << "Ordinary entries suppress earlier system aliases without deduplicating independent shortcuts";

    const std::vector<CatalogApp> full{system, ordinary, secondOrdinary};
    results = full;
    FilterHiddenSystemSearchResults(results, full, {ordinary.id});
    EXPECT_TRUE(results.size() == 1 && results.front().id == secondOrdinary.id)
        << "Hiding one ordinary shortcut hides its system aliases but preserves a separately listed ordinary shortcut";
}

TEST(SystemSearchIdentityTest, DistinctLaunches)
{
    auto first = SystemTool(L"system-setting:first");
    first.args = L"/Profile One";
    first.workDir = L"C:\\First";
    auto equivalent = first;
    equivalent.id = L"system-setting:equivalent";
    equivalent.target = L"c:/windows/system32/SYSTEMPROPERTIESADVANCED.EXE";
    equivalent.workDir = L"c:/FIRST";
    auto otherDirectory = first;
    otherDirectory.id = L"system-setting:other-directory";
    otherDirectory.workDir = L"C:\\Second";
    auto otherArguments = first;
    otherArguments.id = L"system-setting:other-arguments";
    otherArguments.args = L"/Profile one";
    const std::vector<CatalogApp> full{first, equivalent, otherDirectory, otherArguments};
    auto results = full;
    DeduplicateSystemSearchResults(results);
    EXPECT_TRUE(results.size() == 3 && HasId(results, otherDirectory.id) && HasId(results, otherArguments.id))
        << "Different working directories and case-sensitive arguments identify distinct actions";
    results = full;
    FilterHiddenSystemSearchResults(results, full, {first.id});
    EXPECT_TRUE(results.size() == 2 && HasId(results, otherDirectory.id) && HasId(results, otherArguments.id))
        << "Hiding an action does not hide another working directory or argument list";
}

TEST(SystemSearchIdentityTest, FallbackRepresentatives)
{
    CatalogApp fallback{L"Registry Editor", L"C:\\Windows\\regedit.exe", {}, L"C:\\Windows\\regedit.exe"};
    fallback.searchOnly = true;
    auto shortcut = fallback;
    shortcut.id = L"C:\\Tools\\Registry Editor.lnk";
    shortcut.name = L"注册表编辑器";
    shortcut.target = L"c:\\windows\\REGEDIT.EXE";
    shortcut.workDir = L"c:/WINDOWS";
    const std::vector<CatalogApp> full{fallback, shortcut};
    auto results = full;
    DeduplicateSystemSearchResults(results);
    EXPECT_TRUE(results.size() == 1 && results.front().id == shortcut.id)
        << "An explicit parent working directory equals the default and the localized shortcut replaces an earlier fallback";
    results = {shortcut, fallback};
    DeduplicateSystemSearchResults(results);
    EXPECT_TRUE(results.size() == 1 && results.front().id == shortcut.id) << "The localized shortcut stays preferred when its fallback sorts later";

    auto setting = shortcut;
    setting.id = L"system-setting:Classic_registry";
    results = {fallback, setting};
    DeduplicateSystemSearchResults(results);
    EXPECT_TRUE(results.size() == 1 && results.front().id == setting.id) << "An OS settings entry also takes priority over an earlier executable fallback";

    results = {fallback};
    FilterHiddenSystemSearchResults(results, full, {shortcut.id});
    EXPECT_TRUE(results.empty()) << "Hiding the localized shortcut also hides its default-directory fallback";
    results = {shortcut};
    FilterHiddenSystemSearchResults(results, full, {fallback.id});
    EXPECT_TRUE(results.empty()) << "An older hidden fallback also hides its explicit-parent localized alias";
}
