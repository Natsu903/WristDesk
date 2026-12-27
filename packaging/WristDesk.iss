; Inno Setup 6 script for WristDesk
; Build examples:
;   Lite (online voice model download on first click):
;     ISCC.exe /DVcRedistPath="C:\path\to\vc_redist.x64.exe" packaging\WristDesk.iss
;   Full (offline pre-bundled SenseVoice INT8 model):
;     ISCC.exe /DVcRedistPath="C:\path\to\vc_redist.x64.exe" /DIncludeVoiceModel=1 packaging\WristDesk.iss

#define MyAppName "WristDesk"
#define MyAppNameEn "WristDesk"
#define MyAppVersion "1.4.0"
#define MyAppVersionFull "1.4.0.0"
#define MyAppId "{8E3C6F2A-7B41-4D95-9C1E-2F6A8B3D0E71}"
#define MyAppPublisher "WristDesk"
#define MyAppExeName "WristDesk.exe"
#define MyStageDir "..\out\stage"

[Setup]
AppId={{8E3C6F2A-7B41-4D95-9C1E-2F6A8B3D0E71}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\{#MyAppNameEn}
DefaultGroupName={#MyAppName}
AllowNoIcons=yes
UsePreviousAppDir=yes
UsePreviousGroup=yes
UsePreviousLanguage=yes
AppMutex=Local\WristDesk_SingleInstance_Mutex
LicenseFile=..\LICENSE
OutputDir=..\out\release
#ifdef IncludeVoiceModel
OutputBaseFilename=WristDesk-{#MyAppVersion}-Full-Setup
#else
OutputBaseFilename=WristDesk-{#MyAppVersion}-Setup
#endif
SetupIconFile=..\assets\icons\wristdesk.ico
UninstallDisplayIcon={app}\{#MyAppExeName}
UninstallDisplayName={#MyAppName}
#ifdef IncludeVoiceModel
Compression=lzma2/normal
#else
Compression=lzma2/ultra64
#endif
SolidCompression=yes
WizardStyle=modern
ShowLanguageDialog=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
CloseApplications=yes
CloseApplicationsFilter=WristDesk.exe,WristDeskDiag.exe,WristDeskSpikes.exe
RestartApplications=no
MinVersion=10.0.17763
VersionInfoVersion={#MyAppVersionFull}
VersionInfoProductName={#MyAppName}
VersionInfoProductVersion={#MyAppVersion}
VersionInfoDescription=WristDesk Setup
VersionInfoCopyright=PolyForm Noncommercial License 1.0.0

[Languages]
Name: "chinesesimplified"; MessagesFile: "ChineseSimplified.isl"
Name: "chinesetraditional"; MessagesFile: "ChineseTraditional.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[CustomMessages]
chinesesimplified.DiagToolIcon=输入诊断工具 (WristDeskDiag)
chinesetraditional.DiagToolIcon=輸入診斷工具 (WristDeskDiag)
english.DiagToolIcon=Input Diagnostics (WristDeskDiag)

chinesesimplified.ReadmeIcon=使用说明 (README)
chinesetraditional.ReadmeIcon=使用說明 (README)
english.ReadmeIcon=Documentation (README)

chinesesimplified.InstallingVcRedist=正在安装 Microsoft Visual C++ 运行库 (x64)...
chinesetraditional.InstallingVcRedist=正在安裝 Microsoft Visual C++ 執行階段 (x64)...
english.InstallingVcRedist=Installing Microsoft Visual C++ Redistributable (x64)...

chinesesimplified.LaunchAfterInstall=启动 WristDesk（请确认已启动 SteamVR）
chinesetraditional.LaunchAfterInstall=啟動 WristDesk（請確認已啟動 SteamVR）
english.LaunchAfterInstall=Launch WristDesk (make sure SteamVR is running)

chinesesimplified.UninstallDeleteDataPrompt=已自动移除 SteamVR 开机自启动与清单注册。%n%n是否同时删除用户配置与日志目录？%n%1
chinesetraditional.UninstallDeleteDataPrompt=已自動移除 SteamVR 開機自動啟動與清單註冊。%n%n是否同時刪除使用者設定與記錄資料夾？%n%1
english.UninstallDeleteDataPrompt=SteamVR auto-launch and manifest registration have been removed automatically.%n%nDo you also want to delete the user configuration and log folder?%n%1

chinesesimplified.RemovingOldVersion=正在卸载旧版本 WristDesk...
chinesetraditional.RemovingOldVersion=正在移除舊版本 WristDesk...
english.RemovingOldVersion=Removing previous WristDesk installation...

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#MyStageDir}\WristDesk.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\WristDeskDiag.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\WristDeskSpikes.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\openvr_api.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\rime.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\sherpa-onnx-c-api.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\onnxruntime.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\onnxruntime_providers_shared.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#MyStageDir}\wristdesk.vrmanifest"; DestDir: "{app}"; Flags: ignoreversion
#ifdef IncludeVoiceModel
Source: "{#MyStageDir}\assets\*"; DestDir: "{app}\assets"; Flags: ignoreversion recursesubdirs createallsubdirs
#else
Source: "{#MyStageDir}\assets\*"; DestDir: "{app}\assets"; Excludes: "asr\sense-voice\*"; Flags: ignoreversion recursesubdirs createallsubdirs
#endif
Source: "{#MyStageDir}\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
#ifdef VcRedistPath
Source: "{#VcRedistPath}"; DestDir: "{tmp}"; Flags: deleteafterinstall dontcopy noencryption
#endif

[Icons]
Name: "{group}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"
Name: "{group}\{cm:DiagToolIcon}"; Filename: "{app}\WristDeskDiag.exe"
Name: "{group}\{cm:ReadmeIcon}"; Filename: "{app}\README.md"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExeName}"; Tasks: desktopicon

[Run]
#ifdef VcRedistPath
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "{cm:InstallingVcRedist}"; Flags: waituntilterminated; Check: NeedsVCRedist
#endif
Filename: "{app}\{#MyAppExeName}"; Description: "{cm:LaunchAfterInstall}"; Flags: nowait postinstall skipifsilent unchecked runasoriginaluser

[Code]
function NeedsVCRedist(): Boolean;
var
  Installed, Major, Minor: Cardinal;
begin
  Result := True;
  if RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Installed', Installed) then
  begin
    if Installed = 1 then
    begin
      if RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Major', Major) and
         RegQueryDWordValue(HKLM64, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Minor', Minor) then
      begin
        if (Major > 14) or ((Major = 14) and (Minor >= 52)) then
          Result := False;
      end;
    end;
  end;
end;

function ExtractExePath(const CmdLine: String): String;
var
  S: String;
  P: Integer;
begin
  Result := '';
  S := TrimLeft(CmdLine);
  if S = '' then
    Exit;
  if S[1] = '"' then
  begin
    Delete(S, 1, 1);
    P := Pos('"', S);
    if P > 0 then
      Result := Copy(S, 1, P - 1)
    else
      Result := S;
  end
  else
  begin
    P := Pos('.exe', Lowercase(S));
    if P > 0 then
      Result := Copy(S, 1, P + 3)
    else
    begin
      P := Pos(' ', S);
      if P > 0 then
        Result := Copy(S, 1, P - 1)
      else
        Result := S;
    end;
  end;
end;

procedure StopRunningWristDeskProcesses();
var
  ResultCode: Integer;
begin
  Exec('taskkill.exe', '/F /T /IM WristDesk.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('taskkill.exe', '/F /T /IM WristDeskDiag.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('taskkill.exe', '/F /T /IM WristDeskSpikes.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

function IsLegacyOrExistingWristDesk(const SubKeyName, DisplayName: String): Boolean;
var
  LowerName: String;
begin
  Result := False;
  if CompareText(SubKeyName, '{8E3C6F2A-7B41-4D95-9C1E-2F6A8B3D0E71}_is1') = 0 then
  begin
    Result := True;
    Exit;
  end;

  LowerName := Lowercase(DisplayName);
  if Pos('(dev)', LowerName) > 0 then
    Exit;

  if (Pos('wristdesk', LowerName) > 0) or (Pos('腕景', DisplayName) > 0) then
    Result := True;
end;

procedure UninstallFromHive(const RootKey: Integer);
var
  BaseKey, FullKey, DisplayName, UninstCmd, ExePath: String;
  SubKeys: TArrayOfString;
  I, WaitCount, ResultCode: Integer;
begin
  BaseKey := 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall';
  if not RegGetSubkeyNames(RootKey, BaseKey, SubKeys) then
    Exit;

  for I := 0 to GetArrayLength(SubKeys) - 1 do
  begin
    FullKey := BaseKey + '\' + SubKeys[I];
    DisplayName := '';
    RegQueryStringValue(RootKey, FullKey, 'DisplayName', DisplayName);

    if IsLegacyOrExistingWristDesk(SubKeys[I], DisplayName) then
    begin
      Log(ExpandConstant('{cm:RemovingOldVersion}') + ' [' + SubKeys[I] + '] ' + DisplayName);

      UninstCmd := '';
      if not RegQueryStringValue(RootKey, FullKey, 'QuietUninstallString', UninstCmd) or (Trim(UninstCmd) = '') then
        RegQueryStringValue(RootKey, FullKey, 'UninstallString', UninstCmd);

      ExePath := ExtractExePath(UninstCmd);
      if (ExePath <> '') and FileExists(ExePath) then
      begin
        Exec(ExePath, '/VERYSILENT /SUPPRESSMSGBOXES /NORESTART', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);

        // Inno Setup uninstallers clone themselves into %TEMP%\_iu*.tmp and exit early.
        // Wait until the uninstall registry key disappears so cleanup completes before install.
        WaitCount := 0;
        while RegKeyExists(RootKey, FullKey) and (WaitCount < 40) do
        begin
          Sleep(200);
          WaitCount := WaitCount + 1;
        end;
        Sleep(400);
      end;

      // Remove any orphaned/broken uninstall entry so Windows "Installed Apps" stays clean.
      if RegKeyExists(RootKey, FullKey) then
        RegDeleteKeyIncludingSubkeys(RootKey, FullKey);
    end;
  end;
end;

procedure CleanupLegacyShortcuts();
var
  LegacyDir, LegacyLink: String;
begin
  LegacyDir := ExpandConstant('{commonprograms}\腕景 WristDesk');
  if DirExists(LegacyDir) then
    DelTree(LegacyDir, True, True, True);

  LegacyDir := ExpandConstant('{userprograms}\腕景 WristDesk');
  if DirExists(LegacyDir) then
    DelTree(LegacyDir, True, True, True);

  LegacyLink := ExpandConstant('{commondesktop}\腕景 WristDesk.lnk');
  if FileExists(LegacyLink) then
    DeleteFile(LegacyLink);

  LegacyLink := ExpandConstant('{userdesktop}\腕景 WristDesk.lnk');
  if FileExists(LegacyLink) then
    DeleteFile(LegacyLink);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopRunningWristDeskProcesses();
  if IsWin64 then
    UninstallFromHive(HKLM64);
  UninstallFromHive(HKLM32);
  if IsWin64 then
    UninstallFromHive(HKCU64);
  UninstallFromHive(HKCU32);
  CleanupLegacyShortcuts();
  Result := '';
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  #ifdef VcRedistPath
  if (CurStep = ssInstall) and NeedsVCRedist() then
  begin
    ExtractTemporaryFile('vc_redist.x64.exe');
  end;
  #endif
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ExePath, DataDir, Prompt: String;
  ResultCode: Integer;
begin
  if CurUninstallStep = usUninstall then
  begin
    StopRunningWristDeskProcesses();
    // On genuine user uninstall (not silent upgrade), automatically remove SteamVR auto-launch & manifest.
    if not UninstallSilent then
    begin
      ExePath := ExpandConstant('{app}\{#MyAppExeName}');
      if FileExists(ExePath) then
      begin
        Exec(ExePath, '--unregister-steamvr', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
      end;
    end;
  end
  else if (CurUninstallStep = usPostUninstall) and (not UninstallSilent) then
  begin
    DataDir := ExpandConstant('{localappdata}\WristDesk');
    if DirExists(DataDir) then
    begin
      Prompt := FmtMessage(CustomMessage('UninstallDeleteDataPrompt'), [DataDir]);
      if MsgBox(Prompt, mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
      begin
        DelTree(DataDir, True, True, True);
      end;
    end;
  end;
end;
