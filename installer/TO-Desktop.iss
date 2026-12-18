; TO桌面助手 (TO-Desktop) — Inno Setup 6 安装脚本
; 编译: ISCC.exe TO-Desktop.iss
; 产物: dist\TO桌面助手-Setup-<版本>-x64.exe

#define AppName "TO桌面助手"
#define AppVersion "1.2.0"
#define AppPublisher "TO"
#define AppUrl "https://github.com/Xianfeng-free/TO-Desktop"
#define PackageDir AddBackslash(SourcePath) + "..\dist\TO"
#define ReleaseDir AddBackslash(SourcePath) + "..\dist"
#define LegacyProduct "TO桌面助手"

[Setup]
AppId={{B7E4C2A1-5F3D-4A8B-9C6E-1D2F3A4B5C60}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppUrl}
AppSupportURL={#AppUrl}/issues
AppUpdatesURL={#AppUrl}/releases
VersionInfoVersion={#AppVersion}.0
VersionInfoCompany={#AppPublisher}
VersionInfoDescription={#AppName} 安装程序
DefaultDirName={localappdata}\Programs\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir={#ReleaseDir}
OutputBaseFilename=TO桌面助手-Setup-{#AppVersion}-x64
SetupIconFile=..\assets\to.ico
UninstallDisplayIcon={app}\TO.exe
UninstallDisplayName={#AppName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.19041
CloseApplications=force
RestartApplications=no
AllowNoIcons=yes

[Languages]
Name: "cn"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加任务："; Flags: checkedonce
Name: "autostart"; Description: "开机时自动启动 TO"; GroupDescription: "附加任务："
Name: "delolddata"; Description: "删除旧版「TO桌面助手」的配置数据（新版无法沿用，约 10 MB）"; GroupDescription: "附加任务："; Flags: unchecked

[Files]
Source: "{#PackageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\TO.exe"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\TO.exe"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "TO"; ValueData: """{app}\TO.exe"""; Flags: uninsdeletevalue; Tasks: autostart

[Run]
Filename: "{app}\TO.exe"; Description: "立即启动 {#AppName}"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{%windir}\System32\taskkill.exe"; Parameters: "/F /IM TO.Settings.exe /T"; Flags: runhidden; RunOnceId: killsettings
Filename: "{%windir}\System32\taskkill.exe"; Parameters: "/F /IM TO.conf.exe /T"; Flags: runhidden; RunOnceId: killconf
Filename: "{%windir}\System32\taskkill.exe"; Parameters: "/F /IM TO.exe /T"; Flags: runhidden; RunOnceId: killto

[UninstallDelete]
Type: filesandordirs; Name: "{app}\Settings"
Type: filesandordirs; Name: "{app}\locales"

[Code]
const
  UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall';
  LegacyPrefix = '{#LegacyProduct}';
  LegacySuffix = '-desktop-assistant';

function KillByName(const ExeName: String): Boolean;
var
  ResultCode: Integer;
begin
  Result := Exec(ExpandConstant('{%windir}\System32\taskkill.exe'), '/F /IM "' + ExeName + '" /T',
                 '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

{ Runs every uninstaller registered under HKCU whose DisplayName starts with the legacy product
  name: 1.4.0 registers as "TO桌面助手 1.4.0", and old previews may use the bare name. }
function UninstallLegacyByRegistry(): Boolean;
var
  Keys: TArrayOfString;
  I: Integer;
  DisplayName, UninstallString, ExePath, Params: String;
  QuoteEnd, ResultCode: Integer;
begin
  Result := False;
  if not RegGetSubkeyNames(HKCU, UninstallKey, Keys) then
    Exit;
  for I := 0 to GetArrayLength(Keys) - 1 do
  begin
    DisplayName := '';
    UninstallString := '';
    if not RegQueryStringValue(HKCU, UninstallKey + '\' + Keys[I], 'DisplayName', DisplayName) then
      Continue;
    if Pos(LegacyPrefix, DisplayName) <> 1 then
      Continue;
    if not RegQueryStringValue(HKCU, UninstallKey + '\' + Keys[I], 'UninstallString', UninstallString) then
      Continue;
    ExePath := UninstallString;
    Params := '';
    if (Length(ExePath) > 0) and (ExePath[1] = '"') then
    begin
      Delete(ExePath, 1, 1);
      QuoteEnd := Pos('"', ExePath);
      if QuoteEnd > 0 then
      begin
        Params := Trim(Copy(ExePath, QuoteEnd + 1, Length(ExePath)));
        ExePath := Copy(ExePath, 1, QuoteEnd - 1);
      end;
    end
    else
    begin
      QuoteEnd := Pos(' ', ExePath);
      if QuoteEnd > 0 then
      begin
        Params := Trim(Copy(ExePath, QuoteEnd + 1, Length(ExePath)));
        ExePath := Copy(ExePath, 1, QuoteEnd - 1);
      end;
    end;
    if not FileExists(ExePath) then
      Continue;
    { /S is the electron-builder NSIS silent switch; keep any original arguments. }
    if Pos('/S', Uppercase(Params)) = 0 then
      Params := Trim(Params + ' /S');
    Log('旧版卸载: ' + ExePath + ' ' + Params);
    Exec(ExePath, Params, '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Result := True;
  end;
end;

{ The pre-install sweep: stop the old app, run its uninstaller, clear stale entries. }
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  LegacyDirs: array[0..1] of String;
  I: Integer;
  LegacyUninst: String;
  ResultCode: Integer;
  StaleLocation: String;
begin
  Result := '';
  NeedsRestart := False;

  KillByName('{#LegacyProduct}.exe');
  KillByName('TO.exe');
  KillByName('TO.Settings.exe');

  { electron-builder installs under the package name; a manual build may use the product name. }
  LegacyDirs[0] := ExpandConstant('{localappdata}\Programs\to-desktop-assistant');
  LegacyDirs[1] := ExpandConstant('{localappdata}\Programs\{#LegacyProduct}');
  for I := 0 to 1 do
  begin
    LegacyUninst := LegacyDirs[I] + '\Uninstall {#LegacyProduct}.exe';
    if not FileExists(LegacyUninst) then
      Continue;
    Log('旧版卸载程序: ' + LegacyUninst);
    Exec(LegacyUninst, '/S /currentuser', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
    Sleep(1500);
    { Anything the uninstaller left behind would clash with the new files. }
    if DirExists(LegacyDirs[I]) then
    begin
      Log('清理旧版残留目录: ' + LegacyDirs[I]);
      DelTree(LegacyDirs[I], True, True, True);
    end;
  end;
  UninstallLegacyByRegistry();

  { A dev copy can leave an 'Uninstall\TO' entry pointing at a folder that is gone. }
  if RegQueryStringValue(HKCU, UninstallKey + '\TO', 'InstallLocation', StaleLocation) then
    if (StaleLocation <> '') and not DirExists(StaleLocation) then
    begin
      Log('清理失效条目: ' + StaleLocation);
      RegDeleteKeyIncludingSubkeys(HKCU, UninstallKey + '\TO');
    end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  OldData: array[0..2] of String;
  I: Integer;
begin
  if CurStep <> ssPostInstall then
    Exit;
  if not WizardIsTaskSelected('delolddata') then
    Exit;
  { The Electron 1.4.0 kept its config in Roaming\<productName>; earlier builds used the package
    name. None of it is readable by the new app, so this is opt-in only. }
  OldData[0] := ExpandConstant('{userappdata}\{#LegacyProduct}');
  OldData[1] := ExpandConstant('{userappdata}\to-desktop-assistant');
  OldData[2] := ExpandConstant('{localappdata}\to-desktop-assistant');
  for I := 0 to 2 do
    if DirExists(OldData[I]) then
    begin
      Log('删除旧版配置: ' + OldData[I]);
      DelTree(OldData[I], True, True, True);
    end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
  begin
    { The 增强搜索 service needs administrator rights and is left for the user to remove. }
    if RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\TOIndexer') then
      MsgBox('TO 的“增强搜索”服务仍在运行，需要以管理员身份执行：' + #13#10 +
             'TOIndexer.exe --uninstall' + #13#10 + #13#10 +
             '不执行也不影响本次卸载，只是索引服务会继续留在系统里。',
             mbInformation, MB_OK);
  end;
end;

