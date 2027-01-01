#define AppName "WeType Skin Manager"
#define AppVersion "0.1.3"
#define AppPublisher "Sakurapole"
#define AppExe "WeTypeSkinMgr.exe"

#ifndef TargetArch
  #define TargetArch "x64"
#endif
#if TargetArch == "arm64"
  #define BuildRoot "..\build-arm64"
  #define AllowedArch "arm64"
#elif TargetArch == "x64"
  #define BuildRoot "..\build"
  #define AllowedArch "x64compatible"
#else
  #error Unsupported target architecture
#endif

[Setup]
AppId={{C5BCA767-591E-4EA4-9D31-71D4976D0C11}
AppName={#AppName}
AppVersion={#AppVersion}
AppPublisher={#AppPublisher}
DefaultDirName={localappdata}\Programs\WeType Skin Manager
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=commandline
ArchitecturesAllowed={#AllowedArch}
ArchitecturesInstallIn64BitMode={#AllowedArch}
OutputDir={#BuildRoot}\installer
OutputBaseFilename=WeTypeSkinMgr-{#AppVersion}-{#TargetArch}-setup
WizardStyle=modern
WizardImageFile=assets\wetypeskin-installer-panel.bmp
WizardImageStretch=no
WizardImageBackColor=$66CCFF
SetupIconFile=assets\wetypeskin-installer.ico
UninstallDisplayIcon={app}\{#AppExe}
Compression=lzma2
SolidCompression=yes
CloseApplications=force
RestartApplications=no
Uninstallable=yes
ShowLanguageDialog=no
DisableWelcomePage=no
ChangesAssociations=no
ChangesEnvironment=no
VersionInfoVersion={#AppVersion}.0
VersionInfoCompany={#AppPublisher}
VersionInfoDescription={#AppName} Setup ({#TargetArch})
VersionInfoProductName={#AppName}

[Languages]
Name: "chinesesimp"; MessagesFile: "languages\ChineseSimplified.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; GroupDescription: "附加快捷方式："; Flags: unchecked
Name: "launchafterinstall"; Description: "安装完成后启动 {#AppName}"; GroupDescription: "安装后："; Flags: checkedonce

[Files]
Source: "{#BuildRoot}\bin\{#AppExe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildRoot}\bin\WeTypeSkinHook.dll"; DestDir: "{app}"; Flags: ignoreversion
#if TargetArch == "arm64"
Source: "{#BuildRoot}\bin\x64\WeTypeSkinHost.exe"; DestDir: "{app}\x64"; Flags: ignoreversion
Source: "{#BuildRoot}\bin\x64\WeTypeSkinHook.dll"; DestDir: "{app}\x64"; Flags: ignoreversion
#endif
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\QUICK_START.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#BuildRoot}\imgui\LICENSE.txt"; DestDir: "{app}"; DestName: "LICENSE-ImGui.txt"; Flags: ignoreversion
Source: "..\skins\.gitkeep"; DestDir: "{app}\skins"; DestName: ".gitkeep"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon
Name: "{autoprograms}\卸载 {#AppName}"; Filename: "{uninstallexe}"; Languages: chinesesimp

[Run]
Filename: "{app}\{#AppExe}"; Description: "启动 {#AppName}"; Flags: postinstall nowait skipifsilent runasoriginaluser; Tasks: launchafterinstall

[UninstallRun]
Filename: "{app}\{#AppExe}"; Parameters: "--remove-autostart ""{app}"""; Flags: runhidden waituntilterminated skipifdoesntexist; RunOnceId: "RemoveAutoStartForThisInstall"

[Code]
function FindWritableDirectory(const StartDirectory: String): String;
var
  Candidate: String;
begin
  Candidate := RemoveBackslashUnlessRoot(StartDirectory);
  while (Candidate <> '') and not DirExists(Candidate) do
  begin
    Candidate := ExtractFileDir(Candidate);
  end;
  Result := Candidate;
end;

function CanWriteProbe(const Directory: String): Boolean;
var
  ProbeFile: String;
begin
  Result := False;
  if Directory = '' then
    exit;
  ProbeFile := AddBackslash(Directory) + 'wetypeskin-write-test.tmp';
  if not SaveStringToFile(ProbeFile, 'write test', False) then
    exit;
  DeleteFile(ProbeFile);
  Result := True;
end;

function NeedsElevation: Boolean;
var
  ProbeDirectory: String;
begin
  if DirExists(WizardDirValue) then
    ProbeDirectory := WizardDirValue
  else
    ProbeDirectory := FindWritableDirectory(ExtractFileDir(WizardDirValue));
  Result := not CanWriteProbe(ProbeDirectory);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  ErrorCode: Integer;
  Parameters: String;
begin
  Result := '';
  if not NeedsElevation then
    exit;

  if MsgBox('所选目录需要管理员权限。现在以管理员身份重新启动安装程序吗？' + #13#10 + WizardDirValue,
       mbConfirmation, MB_YESNO) <> IDYES then
  begin
    Result := '请选择当前用户可写的安装目录，或重新运行安装程序。';
    exit;
  end;

  Parameters := '/DIR=' + AddQuotes(WizardDirValue) + ' /ALLUSERS';
  if not ShellExec('runas', ExpandConstant('{srcexe}'), Parameters, '', SW_SHOWNORMAL,
       ewNoWait, ErrorCode) then
  begin
    Result := '无法启动提升权限的安装程序。若在 UAC 提示中选择了“否”，请重新运行安装程序。';
    exit;
  end;

  Result := '已请求管理员权限。请在新的安装程序窗口中继续。';
end;
