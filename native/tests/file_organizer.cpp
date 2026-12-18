#include "shell/file_organizer.h"
#include "settings.h"
#include <gtest/gtest.h>
#include <windows.h>
#include <objbase.h>
#include <winrt/Windows.Data.Json.h>
#include <fstream>
#include <algorithm>
#include <winrt/Windows.Foundation.Collections.h>

namespace to {
namespace {
namespace fs = std::filesystem;
using Path = fs::path;
using namespace winrt::Windows::Data::Json;

struct FileOrganizerTest : testing::Test {
    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Path base, desk, root, data;
    void SetUp() override
    {
        GUID id{};
        wchar_t guid[40]{};
        ASSERT_EQ(CoCreateGuid(&id), S_OK);
        ASSERT_TRUE(StringFromGUID2(id, guid, 40));
        base = fs::temp_directory_path() / guid;
        ASSERT_TRUE(fs::create_directory(base));
        desk = base / L"Desktop";
        root = base / L"收纳";
        data = base / L"State";
        fs::create_directory(desk);
        fs::create_directory(data);
    }
    void TearDown() override
    {
        if (!base.empty() && base.parent_path() == fs::temp_directory_path() && base.filename().wstring().size() == 38) {
            std::error_code ec;
            fs::remove_all(base, ec);
        }
        if (SUCCEEDED(com))
            CoUninitialize();
    }
    std::wstring Rules(bool automatic = true, bool drawings = false)
    {
        auto config = JsonObject::Parse(
            LR"({"cells":[{"name":"文档","patterns":"docx, *.step, 图纸*"},{"name":"包","patterns":"*.tar.gz,7z"},{"name":"第二","patterns":"STEP"}]})");
        config.SetNamedValue(L"root", JsonValue::CreateStringValue(root.wstring()));
        config.SetNamedValue(L"automatic", JsonValue::CreateBooleanValue(automatic));
        if (drawings)
            config.GetNamedArray(L"cells").Append(JsonObject::Parse(LR"({"name":"图纸","patterns":"*.xyz"})"));
        return std::wstring(config.Stringify());
    }
    void Apply(bool automatic = true, bool drawings = false)
    {
        ASSERT_TRUE(WriteTextFile((data / L"organizer-rules.json").wstring(), Rules(automatic, drawings)));
    }
    void File(const Path& name, const std::string& content = "sample")
    {
        std::ofstream f(name, std::ios::binary);
        ASSERT_TRUE(f << content);
    }
    static FileRequest Move(std::wstring path, std::wstring cell)
    {
        FileRequest r;
        r.action = FileRequest::Action::MoveToCell;
        r.path = std::move(path);
        r.cell = std::move(cell);
        return r;
    }
    static FileRequest RestoreOne(std::wstring path)
    {
        FileRequest r;
        r.action = FileRequest::Action::RestoreOne;
        r.path = std::move(path);
        return r;
    }
    static FileRequest RestoreAll()
    {
        FileRequest r;
        r.action = FileRequest::Action::RestoreAll;
        return r;
    }
    static FileRequest Rename(std::wstring from, std::wstring to)
    {
        FileRequest r;
        r.action = FileRequest::Action::RenameCell;
        r.oldCell = std::move(from);
        r.cell = std::move(to);
        return r;
    }
};

TEST_F(FileOrganizerTest, ParseCellsPatternsAndOrder)
{
    auto r = FileRules::Parse(Rules());
    EXPECT_EQ(r.Cell(L"one.Step"), L"文档");
    EXPECT_EQ(r.Cell(L"two.TAR.GZ"), L"包");
    EXPECT_EQ(r.Cell(L"图纸42.xyz"), L"文档");
    EXPECT_EQ(r.Cell(L"图纸"), L"文档"); // patterns match the whole name
    EXPECT_TRUE(r.Cell(L"unknown.xyz").empty());
    std::ranges::reverse(r.rules.begin(), r.rules.end());
    EXPECT_EQ(r.Cell(L"one.Step"), L"第二");
    auto malformed = Rules();
    malformed.replace(malformed.find(L"文档"), 2, L"..");
    EXPECT_ANY_THROW(FileRules::Parse(malformed));
    // An earlier rules file (category rules with a catch-all bucket) still reads as cells.
    auto legacy = JsonObject::Parse(LR"({"rules":[{"name":"旧","patterns":"docx"}],"fallback":true,"other":"其他"})");
    legacy.SetNamedValue(L"root", JsonValue::CreateStringValue(root.wstring()));
    legacy.SetNamedValue(L"automatic", JsonValue::CreateBooleanValue(true));
    auto old = FileRules::Parse(std::wstring(legacy.Stringify()));
    EXPECT_EQ(old.Cell(L"a.docx"), L"旧");
    EXPECT_EQ(old.Cell(L"anything.zip"), L"其他");
    EXPECT_FALSE(ValidCellName(L"a/b"));
    EXPECT_FALSE(ValidCellName(L"CON"));
}

TEST_F(FileOrganizerTest, MoveFilesAndShortcutsIntoTheirCells)
{
    FileOrganizer o(desk, data);
    File(desk / L"a.docx");
    File(desk / L"b.7z");
    File(desk / L"d.xyz");
    for (const auto* name : {L"a.LNK", L"c.URL", L"b.ExE"})
        File(desk / name);
    File(desk / L"readme");
    for (const auto* name : {L".ignore", L"~$edit.docx", L"Desktop.ini"})
        File(desk / name);
    File(desk / L"hidden.txt");
    File(desk / L"system.txt");
    ASSERT_TRUE(SetFileAttributesW((desk / L"hidden.txt").c_str(), FILE_ATTRIBUTE_HIDDEN));
    ASSERT_TRUE(SetFileAttributesW((desk / L"system.txt").c_str(), FILE_ATTRIBUTE_SYSTEM));
    fs::create_directory(desk / L"folder");
    File(desk / L"folder" / L"keep.docx");
    Apply();
    EXPECT_EQ(o.Sync(true).size(), 2u); // a.docx and b.7z match; d.xyz and the shortcuts match no cell
    EXPECT_FALSE(fs::exists(desk / L"a.docx"));
    EXPECT_TRUE(fs::exists(root / L"文档" / L"a.docx"));
    EXPECT_TRUE(fs::exists(desk / L"a.LNK")); // only explicit drops move shortcuts
    EXPECT_TRUE(fs::exists(desk / L"folder" / L"keep.docx"));
    Apply(true, true);
    o.Sync(true);
    EXPECT_TRUE(fs::exists(root / L"图纸" / L"d.xyz"));
    const auto old = root;
    root = base / L"我的收纳";
    Apply(true, true);
    EXPECT_EQ(o.Sync(true).size(), 3u);
    EXPECT_FALSE(fs::exists(old / L"图纸" / L"d.xyz"));
    EXPECT_TRUE(fs::exists(root / L"图纸" / L"d.xyz"));
    Apply(true, false);
    o.Sync(true);
    EXPECT_FALSE(fs::exists(desk / L"d.xyz")); // removing a cell leaves its files in the folder
    EXPECT_TRUE(fs::exists(root / L"图纸" / L"d.xyz"));
    o.Close();
    EXPECT_FALSE(fs::exists(desk / L"a.docx")); // closing the boxes keeps the desktop clean
}

TEST_F(FileOrganizerTest, ExplicitDropMovesIntoTheBoxFolder)
{
    Apply(false);
    FileOrganizer o(desk, data);
    File(desk / L"note.txt");
    File(desk / L"tool.lnk");
    EXPECT_TRUE(o.Sync(true).empty());
    EXPECT_EQ(o.Sync(true, {Move((desk / L"note.txt").wstring(), L"工作"), Move((desk / L"tool.lnk").wstring(), L"工作")}).size(), 2u);
    EXPECT_FALSE(fs::exists(desk / L"note.txt"));
    EXPECT_FALSE(fs::exists(desk / L"tool.lnk"));
    EXPECT_TRUE(fs::exists(root / L"工作" / L"note.txt"));
    EXPECT_TRUE(fs::exists(root / L"工作" / L"tool.lnk"));
    // Dragging a stored file onto another box moves it between the folders.
    o.Sync(true, {Move((root / L"工作" / L"note.txt").wstring(), L"资料")});
    EXPECT_TRUE(fs::exists(root / L"资料" / L"note.txt"));
    EXPECT_FALSE(fs::exists(root / L"工作" / L"note.txt"));
    EXPECT_EQ(o.Sync(true, {RestoreOne((root / L"资料" / L"note.txt").wstring())}).size(), 1u);
    EXPECT_TRUE(fs::exists(desk / L"note.txt"));
    // Folders go in too (with everything inside) and come back as one.
    fs::create_directories(desk / L"项目" / L"子目录");
    File(desk / L"项目" / L"子目录" / L"plan.txt");
    o.Sync(true, {Move((desk / L"项目").wstring(), L"工作")});
    EXPECT_FALSE(fs::exists(desk / L"项目"));
    EXPECT_TRUE(fs::exists(root / L"工作" / L"项目" / L"子目录" / L"plan.txt"));
    o.Sync(true, {RestoreOne((root / L"工作" / L"项目").wstring())});
    EXPECT_TRUE(fs::exists(desk / L"项目" / L"子目录" / L"plan.txt"));
    EXPECT_FALSE(fs::exists(root / L"工作" / L"项目"));
    o.Sync(true, {RestoreAll()});
    EXPECT_TRUE(fs::exists(desk / L"tool.lnk"));
}

TEST_F(FileOrganizerTest, RenameCellMovesFolderAndRule)
{
    FileOrganizer o(desk, data);
    File(desk / L"a.docx");
    Apply();
    ASSERT_EQ(o.Sync(true).size(), 1u);
    o.Sync(true, {Rename(L"文档", L"工作")});
    EXPECT_TRUE(fs::exists(root / L"工作" / L"a.docx"));
    EXPECT_FALSE(fs::exists(root / L"文档"));
    EXPECT_EQ(o.Sync(true).size(), 1u);
    // The rule followed the name: a new document still lands in the renamed box.
    File(desk / L"b.docx");
    EXPECT_EQ(o.Sync(true).size(), 2u);
    EXPECT_TRUE(fs::exists(root / L"工作" / L"b.docx"));
    // Renaming onto a cell that already exists merges into it.
    o.Sync(true, {Rename(L"工作", L"第二")});
    EXPECT_FALSE(fs::exists(root / L"工作"));
    EXPECT_TRUE(fs::exists(root / L"第二" / L"a.docx"));
}

TEST_F(FileOrganizerTest, RestoreExcludesAndAutomaticSwitch)
{
    Apply(false);
    FileOrganizer o(desk, data);
    File(desk / L"a.docx");
    EXPECT_TRUE(o.Sync(true).empty());
    Apply();
    ASSERT_EQ(o.Sync(true).size(), 1u);
    EXPECT_TRUE(o.Sync(true, {RestoreOne((root / L"文档" / L"a.docx").wstring())}).empty());
    EXPECT_TRUE(fs::exists(desk / L"a.docx"));
    EXPECT_TRUE(o.Sync(true).empty()); // a manually restored file is not collected again this session
    File(desk / L"new.7z");
    EXPECT_EQ(o.Sync(true).size(), 1u);
    EXPECT_TRUE(o.Sync(true, {RestoreAll()}).empty());
    EXPECT_TRUE(fs::exists(desk / L"a.docx"));
    EXPECT_TRUE(fs::exists(desk / L"new.7z"));
}

TEST_F(FileOrganizerTest, RejectInvalidRootAndSkipLocked)
{
    File(desk / L"a.docx");
    root = desk;
    Apply();
    FileOrganizer o(desk, data);
    EXPECT_TRUE(o.Sync(true).empty());
    root = base / L"not-folder";
    File(root);
    Apply();
    EXPECT_TRUE(o.Sync(true).empty());
    root = base / L"valid";
    Apply();
    auto* f = CreateFileW((desk / L"a.docx").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    ASSERT_NE(f, INVALID_HANDLE_VALUE);
    EXPECT_TRUE(o.Sync(true).empty());
    CloseHandle(f);
    EXPECT_TRUE(o.Sync(true).empty());
    EXPECT_TRUE(fs::exists(desk / L"a.docx"));
}

TEST_F(FileOrganizerTest, UntrackedFilesAreShownButOnlyExplicitRestoreMovesThem)
{
    fs::create_directories(root / L"existing");
    File(root / L"existing" / L"keep.txt");
    File(root / L"existing" / L"take.txt");
    Apply();
    FileOrganizer o(desk, data);
    EXPECT_EQ(o.Sync(true).size(), 2u);
    EXPECT_EQ(o.Sync(true, {RestoreOne((root / L"existing" / L"take.txt").wstring())}).size(), 1u);
    EXPECT_TRUE(fs::exists(desk / L"take.txt"));
    o.Close();
    EXPECT_TRUE(fs::exists(root / L"existing" / L"keep.txt"));
}

TEST_F(FileOrganizerTest, CorruptJournalNeverTriggersMoves)
{
    File(desk / L"a.docx");
    Apply();
    const auto journal = (data / L"desktop-organizer-state.txt").wstring();
    ASSERT_TRUE(WriteTextFile(journal, L"TO1\ntruncated"));
    FileOrganizer o(desk, data);
    EXPECT_TRUE(o.Sync(true).empty());
    EXPECT_TRUE(fs::exists(desk / L"a.docx"));
    EXPECT_EQ(ReadTextFile(journal), L"TO1\ntruncated");
}

TEST_F(FileOrganizerTest, RecoverInterruptedMove)
{
    File(desk / L"d.xyz");
    Apply(true, true);
    FileOrganizer o(desk, data);
    ASSERT_EQ(o.Sync(true).size(), 1u);
    auto journal = (data / L"desktop-organizer-state.txt").wstring();
    auto text = ReadTextFile(journal);
    ASSERT_FALSE(text.empty());
    auto next = root / L"第二" / L"d.xyz";
    fs::create_directories(next.parent_path());
    text.pop_back();
    ASSERT_TRUE(WriteTextFile(journal, text + next.wstring() + L"\n")); // the target of the interrupted move
    fs::rename(root / L"图纸" / L"d.xyz", next);                         // the move happened; the journal was not rewritten
    FileOrganizer recovered(desk, data);
    const auto files = recovered.Sync(true);
    EXPECT_TRUE(std::ranges::find(files, next) != files.end());
    EXPECT_TRUE(fs::exists(next));
    EXPECT_FALSE(fs::exists(root / L"图纸" / L"d.xyz"));
}

} // namespace
} // namespace to
