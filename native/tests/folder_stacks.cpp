#include "shell/folder_stacks.h"

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

using namespace atrium;

namespace {

std::vector<StackFolder> WaitForSnapshot(FolderStackModel& model)
{
    std::vector<StackFolder> snap;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        snap = model.Snapshot();
        if (!snap.empty())
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return snap;
}

TEST(FolderStacksTest, NormalizeFolderPath)
{
    EXPECT_TRUE(NormalizeFolderPath(L"").empty()) << "empty path stays empty";
    EXPECT_TRUE(NormalizeFolderPath(L"   \t\r\n  ").empty()) << "whitespace-only path becomes empty";
    EXPECT_EQ(NormalizeFolderPath(L"  C:\\Users\\Alice\\  "), L"C:\\Users\\Alice") << "trims whitespace and trailing backslash";
    EXPECT_EQ(NormalizeFolderPath(L"C:\\Users\\Alice\\\\\\"), L"C:\\Users\\Alice") << "strips multiple trailing backslashes";
    EXPECT_EQ(NormalizeFolderPath(L"D:/Work/Projects/"), L"D:/Work/Projects") << "strips trailing forward slash";
    EXPECT_EQ(NormalizeFolderPath(L"C:\\"), L"C:\\") << "preserves drive root backslash";
    EXPECT_EQ(NormalizeFolderPath(L"C:\\\\\\"), L"C:\\") << "collapses extra slashes on drive root";
    EXPECT_EQ(NormalizeFolderPath(L"C:/"), L"C:/") << "preserves drive root forward slash";
    EXPECT_EQ(NormalizeFolderPath(L"\\\\?\\C:\\"), L"\\\\?\\C:\\") << "preserves extended drive root";
    EXPECT_EQ(NormalizeFolderPath(L"\\\\?\\C:\\dir "), L"\\\\?\\C:\\dir ") << "preserves trailing space in extended path";
    EXPECT_EQ(NormalizeFolderPath(L"\\\\?\\C:\\dir \\"), L"\\\\?\\C:\\dir ") << "strips trailing slash while keeping trailing space in extended path";
    EXPECT_EQ(NormalizeFolderPath(L"\\\\?\\UNC\\server\\share "), L"\\\\?\\UNC\\server\\share ") << "preserves trailing space in extended UNC path";
    EXPECT_EQ(NormalizeFolderPath(L"\\"), L"\\") << "preserves single root slash";
    EXPECT_EQ(NormalizeFolderPath(L"  \\\\server\\share\\  "), L"\\\\server\\share") << "strips trailing slash from UNC share";
}

TEST(FolderStacksTest, DedupeFolders)
{
    EXPECT_TRUE(DedupeFolders({}, 8).empty()) << "empty input yields empty output";
    EXPECT_TRUE(DedupeFolders({L"C:\\Temp"}, 0).empty()) << "maxCount 0 yields empty output";

    const std::vector<std::wstring> raw = {
        L"   ", L"  C:\\Users\\Docs\\ ", L"c:\\users\\docs", L"C:/Users/Docs/", L"D:\\Projects\\", L"C:\\Übung", L"c:\\übung\\", L"E:\\Extra",
    };
    const std::vector<std::wstring> deduped = DedupeFolders(raw, 8);
    ASSERT_EQ(deduped.size(), 4u) << "dedupe keeps 4 unique folders";
    EXPECT_TRUE(deduped[0] == L"C:\\Users\\Docs" && deduped[1] == L"D:\\Projects" && deduped[2] == L"C:\\Übung" && deduped[3] == L"E:\\Extra")
        << "dedupe preserves first normalized occurrence";

    const std::vector<std::wstring> trailingSpace = DedupeFolders({L"\\\\?\\C:\\dir ", L"\\\\?\\C:\\dir"}, 8);
    ASSERT_EQ(trailingSpace.size(), 2u) << "dedupe keeps trailing-space extended path distinct";
    EXPECT_TRUE(trailingSpace[0] == L"\\\\?\\C:\\dir " && trailingSpace[1] == L"\\\\?\\C:\\dir") << "dedupe keeps trailing-space extended path distinct";

    const std::vector<std::wstring> capped = DedupeFolders(raw, 2);
    ASSERT_EQ(capped.size(), 2u) << "dedupe truncates to maxCount";
    EXPECT_TRUE(capped[0] == L"C:\\Users\\Docs" && capped[1] == L"D:\\Projects") << "dedupe truncates to maxCount";
}

TEST(FolderStacksTest, ModelRemoteAndMissing)
{
    FolderStackModel model(nullptr, 0);
    model.SetFolders({L"\\\\nonexistent-server\\share\\docs\\", L"\\\\NONEXISTENT-SERVER\\SHARE\\DOCS", L"C:\\__atrium_missing_folder_test__\\"},
                     {L"\\\\nonexistent-server\\share\\deck.pptx", L"C:\\__atrium_missing_file_test__.pdf"}, 32);

    const std::vector<StackFolder> snap = WaitForSnapshot(model);

    ASSERT_EQ(snap.size(), 4u) << "model resolves folders and files";
    EXPECT_TRUE(snap[0].path == L"\\\\nonexistent-server\\share\\docs" && snap[0].name == L"docs" && !snap[0].missing && !snap[0].isFile &&
                snap[0].icon.Empty())
        << "remote path skips disk probe and uses tail segment";
    EXPECT_TRUE(snap[1].path == L"C:\\__atrium_missing_folder_test__" && snap[1].name == L"__atrium_missing_folder_test__" && snap[1].missing &&
                !snap[1].isFile)
        << "missing local path marks missing and keeps tail name";
    EXPECT_TRUE(snap[2].path == L"\\\\nonexistent-server\\share\\deck.pptx" && snap[2].name == L"deck" && !snap[2].missing && snap[2].isFile &&
                snap[2].icon.Empty())
        << "remote file strips extension and sets isFile";
    EXPECT_TRUE(snap[3].path == L"C:\\__atrium_missing_file_test__.pdf" && snap[3].name == L"__atrium_missing_file_test__" && snap[3].missing && snap[3].isFile)
        << "missing local file marks missing and strips extension";
}

TEST(FolderStacksTest, ModelTrailingSpace)
{
    FolderStackModel model(nullptr, 0);
    model.SetFolders({L"\\\\?\\C:\\__atrium_missing_space_dir "}, {L"\\\\?\\C:\\__atrium_missing_space_file "}, 32);

    const std::vector<StackFolder> snap = WaitForSnapshot(model);

    ASSERT_EQ(snap.size(), 2u) << "model resolves trailing-space extended entries";
    EXPECT_TRUE(snap[0].path == L"\\\\?\\C:\\__atrium_missing_space_dir " && snap[0].name == L"__atrium_missing_space_dir " && snap[0].missing &&
                !snap[0].isFile)
        << "extended folder path preserves trailing space in path and fallback name";
    EXPECT_TRUE(snap[1].path == L"\\\\?\\C:\\__atrium_missing_space_file " && snap[1].name == L"__atrium_missing_space_file " && snap[1].missing &&
                snap[1].isFile)
        << "extended file path preserves trailing space in path and stem";
}

TEST(FolderStacksTest, ShellFriendlyPath)
{
    const std::wstring longDrive = L"\\\\?\\C:\\" + std::wstring(260, L'a');
    const std::wstring longUnc = L"\\\\?\\UNC\\server\\share\\" + std::wstring(250, L'b');
    EXPECT_TRUE(ShellFriendlyPath(L"").empty()) << "empty path stays empty";
    EXPECT_EQ(ShellFriendlyPath(L"C:\\"), L"C:\\") << "preserves drive root C:\\";
    EXPECT_EQ(ShellFriendlyPath(L"D:/"), L"D:\\") << "converts D:/ to D:\\";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\E:\)"), L"E:\\") << R"(strips \\?\ from normal drive root)";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\UNC\server\share\)"), L"\\\\server\\share") << R"(strips \\?\UNC\ from normal UNC path)";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\C:\dir.\)"), LR"(\\?\C:\dir.)") << R"(preserves \\?\ when component ends with dot)";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\C:\dir )"), LR"(\\?\C:\dir )") << R"(preserves \\?\ and trailing space on final component)";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\C:\dir \sub)"), LR"(\\?\C:\dir \sub)") << R"(preserves \\?\ when component ends with space)";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\UNC\server\share.\)"), LR"(\\?\UNC\server\share.)") << R"(preserves \\?\UNC\ when component ends with dot)";
    EXPECT_EQ(ShellFriendlyPath(LR"(\\?\UNC\server\share )"), LR"(\\?\UNC\server\share )") << R"(preserves \\?\UNC\ and trailing space on final component)";
    EXPECT_EQ(ShellFriendlyPath(longDrive), longDrive) << R"(preserves \\?\ when stripped path >= MAX_PATH)";
    EXPECT_EQ(ShellFriendlyPath(longUnc), longUnc) << R"(preserves \\?\UNC\ when stripped path >= MAX_PATH)";
    EXPECT_EQ(ShellFriendlyPath(L"C:\\Users\\My Docs\\"), L"C:\\Users\\My Docs") << "trims trailing slash on My Docs";
    EXPECT_EQ(ShellFriendlyPath(L"D:\\Foo, Bar"), L"D:\\Foo, Bar") << "preserves comma path";
    EXPECT_EQ(ShellFriendlyPath(L"\\\\server\\share\\"), L"\\\\server\\share") << "trims trailing slash on UNC share";
}

TEST(FolderStacksTest, FormatExplorerFolderArg)
{
    EXPECT_TRUE(FormatExplorerFolderArg(L"").empty()) << "empty path produces empty arg";
    EXPECT_EQ(FormatExplorerFolderArg(L"C:\\"), L"C:\\") << "#249: drive root C:\\ stays unquoted without doubled slash";
    EXPECT_EQ(FormatExplorerFolderArg(L"D:/"), L"D:\\") << "#249: forward-slash drive root normalizes to D:\\";
    EXPECT_EQ(FormatExplorerFolderArg(LR"(\\?\E:\)"), L"E:\\") << R"(#249: extended drive root strips \\?\ and stays unquoted)";
    EXPECT_EQ(FormatExplorerFolderArg(LR"(\\?\UNC\server\share\)"), L"\"\\\\server\\share\"") << R"(#249: extended UNC path strips \\?\UNC\ and stays quoted)";
    EXPECT_EQ(FormatExplorerFolderArg(LR"(\\?\C:\dir.\)"), L"\"\\\\?\\C:\\dir.\"") << R"(#249: trailing-dot extended path keeps \\?\ and stays quoted)";
    EXPECT_EQ(FormatExplorerFolderArg(LR"(\\?\C:\dir )"), L"\"\\\\?\\C:\\dir \"") << R"(trailing-space extended path keeps \\?\ and trailing space quoted)";
    EXPECT_EQ(FormatExplorerFolderArg(L"C:\\Users\\My Docs\\"), L"\"C:\\Users\\My Docs\"") << "quoted folder trims trailing slash";
    EXPECT_EQ(FormatExplorerFolderArg(L"D:\\Foo, Bar"), L"\"D:\\Foo, Bar\"") << "comma path stays quoted";
    EXPECT_EQ(FormatExplorerFolderArg(L"\\\\server\\share\\"), L"\"\\\\server\\share\"") << "UNC share stays quoted";
}

} // namespace
