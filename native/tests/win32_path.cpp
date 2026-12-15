#include "win32_path.h"

#include "shell/jump_list.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>

using namespace atrium;

namespace {

TEST(Win32PathTest, FoldCase)
{
    EXPECT_TRUE(FoldCase(L"").empty()) << "empty string stays empty";
    EXPECT_EQ(FoldCase(L"C:\\Program Files\\Atrium\\Atrium.EXE"), L"c:\\program files\\atrium\\atrium.exe") << "ASCII path folds to lowercase";
    EXPECT_EQ(FoldCase(L"ÄÖÜ"), L"äöü") << "non-ASCII Latin letters fold to lowercase";
    EXPECT_EQ(FoldCase(L"АБВГД"), L"абвгд") << "Cyrillic letters fold to lowercase";
}

TEST(Win32PathTest, ModuleAndProcessImagePaths)
{
    const std::wstring self = ModulePath();
    EXPECT_FALSE(self.empty()) << "ModulePath returns a non-empty path";
    EXPECT_TRUE(FoldCase(self).ends_with(L".exe")) << "ModulePath of test executable ends in .exe";
    EXPECT_EQ(FoldCase(ProcessImagePath(GetCurrentProcessId())), FoldCase(self)) << "ProcessImagePath(pid) matches ModulePath()";
    EXPECT_EQ(FoldCase(ProcessImagePath(GetCurrentProcess())), FoldCase(self)) << "ProcessImagePath(HANDLE) matches ModulePath()";
    EXPECT_TRUE(ProcessImagePath(HANDLE{}).empty()) << "ProcessImagePath(null) returns empty";
}

TEST(Win32PathTest, IsRemotePath)
{
    wchar_t winDir[MAX_PATH]{};
    const UINT winDirLen = GetWindowsDirectoryW(winDir, MAX_PATH);
    ASSERT_GE(winDirLen, 2u) << "GetWindowsDirectoryW returns a drive-rooted path";
    ASSERT_LT(winDirLen, UINT(MAX_PATH)) << "GetWindowsDirectoryW returns a drive-rooted path";
    ASSERT_EQ(winDir[1], L':') << "GetWindowsDirectoryW returns a drive-rooted path";
    const std::wstring sysDir(winDir, winDirLen);
    const wchar_t sysDrive = sysDir[0];
    const wchar_t lowerDrive = FoldCase(std::wstring(1, sysDrive))[0];
    EXPECT_TRUE(IsRemotePath(L"\\\\server\\share\\file.txt")) << "UNC path is remote";
    EXPECT_TRUE(IsRemotePath(L"\\\\?\\UNC\\server\\share\\file.txt")) << "extended uppercase UNC path is remote";
    EXPECT_TRUE(IsRemotePath(L"\\\\?\\unc\\server\\share")) << "extended lowercase UNC path is remote";
    EXPECT_FALSE(IsRemotePath(std::wstring(L"\\\\?\\") + sysDrive + L":\\Windows\\System32")) << "extended fixed drive backslash path is local";
    EXPECT_FALSE(IsRemotePath(std::wstring(L"\\\\?\\") + lowerDrive + L":/Users/test")) << "extended fixed drive forward-slash path is local";
    EXPECT_FALSE(IsRemotePath(std::wstring(L"\\\\.\\") + sysDrive + L":\\Windows\\System32")) << "device-namespace fixed drive path is local";
    EXPECT_FALSE(IsRemotePath(sysDir + L"\\System32")) << "regular fixed drive path is local";
    EXPECT_FALSE(IsRemotePath(L"\\\\.\\PhysicalDrive0")) << "device namespace path is not remote";
    EXPECT_FALSE(IsRemotePath(L"\\\\?\\Volume{00000000-0000-0000-0000-000000000000}\\file.txt")) << "volume GUID path is not remote";
    EXPECT_FALSE(IsRemotePath(L"")) << "empty path is not remote";
}

TEST(Win32PathTest, ParentDirectoryPath)
{
    EXPECT_EQ(ParentDirectoryPath(L"C:\\a.exe"), L"C:\\") << "ParentDirectoryPath preserves standard drive root backslash";
    EXPECT_EQ(ParentDirectoryPath(L"E:/b.exe"), L"E:/") << "ParentDirectoryPath preserves forward-slash drive root";
    EXPECT_EQ(ParentDirectoryPath(L"\\\\?\\F:\\c.exe"), L"\\\\?\\F:\\") << "ParentDirectoryPath preserves extended drive root backslash";
    EXPECT_EQ(ParentDirectoryPath(L"\\\\.\\G:\\d.exe"), L"\\\\.\\G:\\") << "ParentDirectoryPath preserves device drive root backslash";
    EXPECT_EQ(ParentDirectoryPath(L"D:\\Dir\\app.exe"), L"D:\\Dir") << "ParentDirectoryPath strips file name from directory path";
    EXPECT_TRUE(ParentDirectoryPath(L"relative.exe").empty()) << "ParentDirectoryPath returns empty for relative filename without slash";
}

TEST(Win32PathTest, TranslateNtDevicePath)
{
    const std::vector<atrium::DosDeviceDrive> drives = {
        {L"\\Device\\HarddiskVolume10", L'D'},
        {L"\\Device\\HarddiskVolume1", L'C'},
    };
    EXPECT_EQ(atrium::TranslateNtDevicePath(L"\\Device\\HarddiskVolume10\\Game\\Endfield.exe", drives), L"D:\\Game\\Endfield.exe")
        << "matches longest NT device prefix on component boundary and preserves casing";
    EXPECT_EQ(atrium::TranslateNtDevicePath(L"\\Device\\HarddiskVolume1\\Windows\\explorer.exe", drives), L"C:\\Windows\\explorer.exe")
        << "maps single-digit HarddiskVolume1 cleanly";
    EXPECT_EQ(atrium::TranslateNtDevicePath(L"\\device\\harddiskvolume1\\Mixed\\Case.EXE", drives), L"C:\\Mixed\\Case.EXE")
        << "matches NT prefix case-insensitively while preserving remainder casing";
    EXPECT_TRUE(atrium::TranslateNtDevicePath(L"\\Device\\HarddiskVolume100\\App.exe", drives).empty())
        << "does not partially match HarddiskVolume10 against HarddiskVolume100";
    EXPECT_EQ(atrium::TranslateNtDevicePath(L"\\Device\\Mup\\server\\share\\App.exe", drives), L"\\\\server\\share\\App.exe")
        << "translates MUP NT path to UNC path";
    EXPECT_EQ(atrium::TranslateNtDevicePath(L"\\??\\C:\\Games\\Endfield.exe", drives), L"C:\\Games\\Endfield.exe")
        << "translates DOS global device drive path cleanly";
    EXPECT_EQ(atrium::TranslateNtDevicePath(L"\\??\\UNC\\server\\share\\Game.exe", drives), L"\\\\server\\share\\Game.exe")
        << R"(translates \??\UNC\ path to absolute UNC path)";
    EXPECT_TRUE(atrium::TranslateNtDevicePath(L"\\??\\Volume{00000000-0000-0000-0000-000000000000}\\Game.exe", drives).empty())
        << R"(rejects unrepresentable \??\Volume{...} path)";
    EXPECT_TRUE(atrium::TranslateNtDevicePath(L"\\Device\\Mup\\;LanmanRedirector\\;Z:0\\server\\share\\App.exe", drives).empty())
        << "rejects unmappable MUP redirector-prefixed path";
    EXPECT_TRUE(atrium::TranslateNtDevicePath(L"\\Device\\UnknownVolume9\\app.exe", drives).empty()) << "returns empty for unmappable NT volume";
}

TEST(Win32PathTest, ProcessImagePathFromSystemPidMatchesModulePath)
{
    const std::wstring self = atrium::ModulePath();
    ASSERT_FALSE(self.empty());
    EXPECT_EQ(FoldCase(atrium::ProcessImagePathFromSystemPid(GetCurrentProcessId())), FoldCase(self))
        << "SystemProcessIdInformation translates current PID path to matching DOS ModulePath";
    EXPECT_TRUE(atrium::ProcessImagePathFromSystemPid(0).empty()) << "PID 0 yields empty path";
}

// An install folder moved behind a junction (#406): both paths resolve to the real file.
TEST(Win32PathTest, FinalPathFoldedThroughJunction)
{
    wchar_t temp[MAX_PATH];
    ASSERT_GT(GetTempPathW(MAX_PATH, temp), 0u);
    const std::wstring root = std::wstring(temp) + L"atrium-final-path-" + std::to_wstring(GetCurrentProcessId());
    const std::wstring real = root + L"\\Real", junction = root + L"\\Junction";
    ASSERT_TRUE(CreateDirectoryW(root.c_str(), nullptr));
    ASSERT_TRUE(CreateDirectoryW(real.c_str(), nullptr));
    const std::wstring exe = real + L"\\Weixin.exe";
    CloseHandle(CreateFileW(exe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    const std::wstring link = L"cmd /c mklink /J \"" + junction + L"\" \"" + real + L"\" >nul";
    const bool linked = _wsystem(link.c_str()) == 0;

    EXPECT_EQ(FinalPathFolded(L"C:\\No\\Such\\Folder\\App.EXE"), L"c:\\no\\such\\folder\\app.exe") << "a missing file keeps its folded path";
    const std::wstring realFinal = FinalPathFolded(exe);
    EXPECT_TRUE(realFinal.ends_with(L"\\real\\weixin.exe")) << "a real path resolves to itself, folded";
    if (linked)
        EXPECT_EQ(FinalPathFolded(junction + L"\\WEIXIN.exe"), realFinal) << "a path through the junction resolves to the real file";

    RemoveDirectoryW(junction.c_str());
    DeleteFileW(exe.c_str());
    RemoveDirectoryW(real.c_str());
    RemoveDirectoryW(root.c_str());
    EXPECT_TRUE(linked) << "mklink /J created the junction";
}

} // namespace
