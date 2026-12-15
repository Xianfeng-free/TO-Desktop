#include "stage_excluded.h"

#include <gtest/gtest.h>

using namespace atrium;

namespace {

TEST(StageExcludedTest, ExecutableNameExcludesEveryInstallPath)
{
    EXPECT_TRUE(StageAppExcluded({L"wechat.exe"}, L"d:\\apps\\wechat\\wechat.exe")) << "the file name must match a full app key";
    EXPECT_TRUE(StageAppExcluded({L"wechat.exe"}, L"c:\\program files\\wechat\\wechat.exe")) << "another install path must match too";
}

TEST(StageExcludedTest, AumidsMatchByPrefix)
{
    EXPECT_TRUE(StageAppExcluded({L"microsoft.screensketch_"}, L"microsoft.screensketch_8wekyb3d8bbwe!app")) << "a package prefix must match its AUMID";
}

TEST(StageExcludedTest, WindowKeysMatchTheirApp)
{
    EXPECT_TRUE(StageAppExcluded({L"wechat.exe"}, L"d:\\apps\\wechat\\wechat.exe|2a4")) << "a per-window key must match by its app key";
    EXPECT_TRUE(StageAppExcluded({L"wechat.exe"}, L"d:\\apps\\wechat\\wechat.exe#pid:1234")) << "a per-instance messenger key must match by its base app key";
    EXPECT_TRUE(StageAppExcluded({L"wechat.exe"}, L"d:\\apps\\wechat\\wechat.exe#pid:1234|2a4")) << "a per-instance window key must match by its base app key";
    EXPECT_TRUE(StageAppExcluded({L"microsoft.screensketch_"}, L"microsoft.screensketch_8wekyb3d8bbwe!app|2a4"))
        << "a packaged window key must match its package prefix";
}

TEST(StageExcludedTest, CaseInsensitive)
{
    EXPECT_TRUE(StageAppExcluded({L"WeChat.EXE"}, L"D:\\Apps\\WeChat\\wechat.exe")) << "entries and app keys compare without case";
}

TEST(StageExcludedTest, FullPathEntryMatchesExactly)
{
    EXPECT_TRUE(StageAppExcluded({L"d:\\apps\\tool.exe"}, L"d:\\apps\\tool.exe")) << "a full key must match";
}

TEST(StageExcludedTest, FolderPrefixesRequireTrailingSeparator)
{
    EXPECT_TRUE(StageAppExcluded({L"c:\\games\\hero\\"}, L"c:\\games\\hero\\bin\\run.exe")) << "a trailing-backslash folder matches apps inside it";
    EXPECT_TRUE(StageAppExcluded({L"c:/games/hero/"}, L"c:/games/hero/bin/run.exe")) << "a trailing-slash folder matches apps inside it";
    EXPECT_FALSE(StageAppExcluded({L"c:\\app"}, L"c:\\application\\a.exe")) << "a non-folder non-underscore prefix must not match";
}

TEST(StageExcludedTest, UnrelatedAppsNotExcluded)
{
    EXPECT_FALSE(StageAppExcluded({L"wechat.exe"}, L"d:\\apps\\notepad.exe")) << "no substring or unrelated match";
    EXPECT_FALSE(StageAppExcluded({}, L"d:\\apps\\wechat.exe")) << "an empty list excludes nothing";
    EXPECT_FALSE(StageAppExcluded({L""}, L"d:\\apps\\wechat.exe")) << "an empty entry is ignored";
}

TEST(StageExcludedTest, DefaultsCoverWindowsScreenshotTools)
{
    const auto defaults = DefaultStageExcluded();
    EXPECT_TRUE(StageAppExcluded(defaults, L"c:\\windows\\system32\\snippingtool.exe")) << "Windows Snipping Tool";
    EXPECT_TRUE(StageAppExcluded(defaults, L"c:\\windows\\system32\\screenclippinghost.exe")) << "Screen Clipping Host";
    EXPECT_TRUE(StageAppExcluded(defaults, L"microsoft.screensketch_8wekyb3d8bbwe!app")) << "packaged Snipping Tool";
    EXPECT_FALSE(StageAppExcluded(defaults, L"d:\\apps\\wechat\\wechat.exe")) << "other screenshot tools are opt-in";
    EXPECT_FALSE(StageAppExcluded(defaults, L"c:\\windows\\notepad.exe")) << "ordinary apps stay managed";
}

TEST(StageExcludedTest, NonAsciiCaseFolding)
{
    EXPECT_TRUE(StageAppExcluded({L"C:\\Apps\\\u00c9diteur\\APP.exe"}, L"c:\\apps\\\u00e9diteur\\app.exe")) << "É and é are one letter in an app key";
}

} // namespace
