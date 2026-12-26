#ifndef Prefix
  #error Prefix is required
#endif
#ifndef BundleRuntimes
  #define BundleRuntimes 1
#endif
#ifndef IsArm64
  #define IsArm64 0
#endif
#if Int(IsArm64)
  #define SetupArchitecture "x86"
  #define AllowedArchitectures "arm64"
  #define InstallIn64BitMode "arm64"
  #define MinimumWindowsVersion "10.0.22000"
  #define UninstallIcon "tsf\fcitx5-arm64.dll"
  #define VCRedistFile "vc_redist.arm64.exe"
  #define WindowsAppRuntimeFile "WindowsAppRuntimeInstall-arm64.exe"
#else
  #define SetupArchitecture "x64"
  #define AllowedArchitectures "x64os"
  #define InstallIn64BitMode "x64os"
  #define MinimumWindowsVersion "10.0.17763"
  #define UninstallIcon "tsf\fcitx5-x86_64.dll"
  #define VCRedistFile "vc_redist.x64.exe"
  #define WindowsAppRuntimeFile "WindowsAppRuntimeInstall-x64.exe"
#endif
#if Int(BundleRuntimes)
  #ifndef Dependencies
    #error Dependencies is required
  #endif
#endif
#ifndef OutputDirectory
  #error OutputDirectory is required
#endif
#ifndef PackageVersion
  #define PackageVersion "0.1.0.0"
#endif
#ifndef PackageName
  #if Int(IsArm64)
    #define PackageName "Fcitx5-0.1.0-aarch64-setup"
  #else
    #define PackageName "Fcitx5-0.1.0-x86_64-setup"
  #endif
#endif
#ifndef RebootUpgrade
  #define RebootUpgrade 1
#endif
#ifndef RuntimeManifest
  #error RuntimeManifest is required
#endif
#ifndef RuntimeFiles
  #error RuntimeFiles is required
#endif

[Setup]
AppId={{0D07698A-591B-44B4-940F-BBD38AA62F0E}
AppName=Fcitx5
AppVersion={#PackageVersion}
AppPublisher=Fcitx5 Windows contributors
AppPublisherURL=https://github.com/fcitx/fcitx5
DefaultDirName={autopf}\Fcitx5
DefaultGroupName=Fcitx5
SetupArchitecture={#SetupArchitecture}
ArchitecturesAllowed={#AllowedArchitectures}
ArchitecturesInstallIn64BitMode={#InstallIn64BitMode}
MinVersion={#MinimumWindowsVersion}
PrivilegesRequired=admin
CloseApplications=no
RestartApplications=no
DisableProgramGroupPage=yes
DisableDirPage=yes
OutputDir={#OutputDirectory}
OutputBaseFilename={#PackageName}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
LicenseFile={#Prefix}\licenses\Fcitx5-Windows-LICENSE.txt
UninstallDisplayIcon={app}\{#UninstallIcon}
SetupLogging=yes
VersionInfoVersion={#PackageVersion}
Uninstallable=NormalInstall
CreateUninstallRegKey=NormalInstall
#ifdef SignToolCommand
SignTool=release $f
SignedUninstaller=yes
#endif

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "{#Prefix}\setup\Fcitx5Upgrade.exe"; Flags: dontcopy noencryption
Source: "{#RuntimeManifest}"; Flags: dontcopy noencryption
Source: "{#Prefix}\setup\Fcitx5Upgrade.exe"; DestDir: "{app}\setup\maintenance-host"; Flags: ignoreversion uninsrestartdelete; Check: NormalInstall
Source: "{#RuntimeManifest}"; DestDir: "{app}\setup"; DestName: "runtime-manifest.json"; Flags: ignoreversion uninsrestartdelete; Check: NormalInstall
#include RuntimeFiles
#if Int(BundleRuntimes)
Source: "{#Dependencies}\{#VCRedistFile}"; Flags: dontcopy
Source: "{#Dependencies}\{#VCRedistFile}"; DestDir: "{code:DependenciesDestination}"; Flags: ignoreversion; Check: CopyUpgradeDependencies
Source: "{#Dependencies}\{#WindowsAppRuntimeFile}"; DestDir: "{code:DependenciesDestination}"; Flags: ignoreversion uninsrestartdelete; Check: CopyRuntimeFiles
#endif

[Icons]
Name: "{group}\Fcitx5 Settings"; Filename: "{app}\settings\Fcitx5Settings.exe"; Check: NormalInstall
Name: "{group}\Uninstall Fcitx5"; Filename: "{app}\setup\maintenance-host\Fcitx5Upgrade.exe"; Parameters: "uninstall --prefix ""{app}"""; Check: NormalInstall

[Tasks]
Name: "loginstart"; Description: "Start Fcitx5 when I sign in (for modern apps)"; Flags: unchecked

[Registry]
Root: HKLM64; Subkey: "SOFTWARE\Fcitx5\Installer"; Flags: uninsdeletekey; Check: NormalInstall

[Code]
const
  InstallerKey = 'SOFTWARE\Fcitx5\Installer';
  UninstallKey = 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{0D07698A-591B-44B4-940F-BBD38AA62F0E}_is1';
var
  Helper: String;
  InstalledHelper: String;
  Maintenance: Boolean;
  Registered: Boolean;
  Configured: Boolean;
  Paused: Boolean;
  MachineOnly: Boolean;
  Pending: Boolean;
  HelperMode: Boolean;
  ModeKnown: Boolean;
  ExistingInstalled: Boolean;
  StageUpgrade: Boolean;
  StageOwned: Boolean;
  StageSealed: Boolean;
  StageSealAttempted: Boolean;
  StageSealError: Integer;
  LastHelperError: Integer;
  PostInstallError: Integer;

procedure DetectMode;
var
  StateText: AnsiString;
begin
  if not ModeKnown then begin
    ExistingInstalled := LoadStringFromFile(ExpandConstant('{app}\setup\install-state'), StateText) and
      (Trim(String(StateText)) = 'installed');
    StageUpgrade := ({#RebootUpgrade} <> 0) and
      FileExists(ExpandConstant('{app}\setup\managed-install')) and
      ExistingInstalled;
    ModeKnown := True;
  end;
end;

function NormalInstall: Boolean;
begin
  DetectMode;
  Result := not StageUpgrade;
end;

function CopyRuntimeFiles: Boolean;
begin
  Result := True;
end;

function CopyUpgradeDependencies: Boolean;
begin
  Result := StageUpgrade;
end;

function RuntimeDestination(Param: String): String;
begin
  DetectMode;
  if StageUpgrade then
    Result := ExpandConstant('{app}\setup\upgrades\current\payload')
  else
    Result := ExpandConstant('{app}');
end;

function DependenciesDestination(Param: String): String;
begin
  if StageUpgrade then
    Result := ExpandConstant('{app}\setup\upgrades\current\dependencies')
  else
    Result := ExpandConstant('{app}\setup');
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  { The app constant is initialized after wpSelectDir, even when that page is hidden. }
  if PageID = wpSelectTasks then
    DetectMode;
  Result := StageUpgrade and (PageID = wpSelectTasks);
end;

function RunHelper(Command: String; OriginalUser: Boolean): Integer;
var
  Success: Boolean;
begin
  if OriginalUser then
    Success := ExecAsOriginalUser(Helper, Command + ' --prefix ' + AddQuotes(ExpandConstant('{app}')),
      '', SW_HIDE, ewWaitUntilTerminated, Result)
  else
    Success := Exec(Helper, Command + ' --prefix ' + AddQuotes(ExpandConstant('{app}')),
      '', SW_HIDE, ewWaitUntilTerminated, Result);
  if not Success then Result := -1;
  Log(Format('Helper %s: %d', [Command, Result]));
end;

procedure RequireHelper(Command: String; OriginalUser: Boolean);
var
  Code: Integer;
begin
  Code := RunHelper(Command, OriginalUser);
  if Code <> 0 then begin
    LastHelperError := Code;
    RaiseException(Format('Fcitx5 %s failed (%d). See the setup and installer-helper logs.', [Command, Code]));
  end;
end;

procedure ResumeInstallation;
begin
  if Maintenance then begin
    if ExistingInstalled then
      RunHelper('clear-maintenance', False)
    else
      RunHelper('mark-pending', False);
    Maintenance := False;
  end;
  if Paused and not MachineOnly and FileExists(InstalledHelper) then begin
    Helper := InstalledHelper;
    RunHelper('resume-user', True);
    Paused := False;
  end;
end;

function InitializeSetup: Boolean;
begin
  MachineOnly := ExpandConstant('{param:MACHINEONLY|0}') = '1';
  Result := True;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code: Integer;
begin
  Result := '';
  DetectMode;
  if StageUpgrade then begin
    ExtractTemporaryFile('Fcitx5Upgrade.exe');
    ExtractTemporaryFile('{#PackageName}.runtime.json');
    Helper := ExpandConstant('{tmp}\Fcitx5Upgrade.exe');
    Code := RunHelper('begin-stage --manifest ' +
      AddQuotes(ExpandConstant('{tmp}\{#PackageName}.runtime.json')), False);
    if Code = 0 then
      StageOwned := True
    else
      Result := Format('Cannot prepare the Fcitx5 upgrade (%d). The current version has not been replaced. See the setup and installer-helper logs, or run the maintenance helper query-upgrade command for the current state.', [Code]);
    exit;
  end;
  InstalledHelper := ExpandConstant('{app}\setup\Fcitx5SetupHelper.exe');
  if FileExists(ExpandConstant('{app}\setup\maintenance-host\Fcitx5Upgrade.exe')) then
    InstalledHelper := ExpandConstant('{app}\setup\maintenance-host\Fcitx5Upgrade.exe');
  ExtractTemporaryFile('Fcitx5Upgrade.exe');
  Helper := ExpandConstant('{tmp}\Fcitx5Upgrade.exe');
  Code := RunHelper('preflight-machine', False);
  if Code <> 0 then begin
    NeedsRestart := Code = 3010;
    Result := Format('Cannot install Fcitx5 (%d). Check for conflicting registration, a pending upgrade/recovery, or files pending restart deletion.', [Code]);
    exit;
  end;
  if FileExists(ExpandConstant('{app}\setup\managed-install')) then begin
    if (not MachineOnly) and FileExists(InstalledHelper) then begin
      Helper := InstalledHelper;
      Code := RunHelper('pause-user', True);
      if Code = 0 then
        Paused := True
      else if ExistingInstalled then begin
        Result := Format('Cannot stop the existing Fcitx5 services (%d).', [Code]);
        exit;
      end else
        Log(Format('Ignoring pause-user failure (%d) while recovering an incomplete installation.', [Code]));
    end;
    Helper := ExpandConstant('{tmp}\Fcitx5Upgrade.exe');
    Code := RunHelper('set-maintenance', False);
    Maintenance := Code = 0;
    if Code = 0 then begin
      Sleep(3500);
      Code := RunHelper('inspect-locks', False);
    end;
    if Code <> 0 then begin
      ResumeInstallation;
      Result := Format('Fcitx5 files are still in use (%d). Close the applications using this input method, or sign out/restart and run Setup again.', [Code]);
      exit;
    end;
  end;
#if Int(BundleRuntimes)
  ExtractTemporaryFile('{#VCRedistFile}');
  if not Exec(ExpandConstant('{tmp}\{#VCRedistFile}'), '/install /quiet /norestart',
      '', SW_HIDE, ewWaitUntilTerminated, Code) then Code := -1;
  if (Code <> 0) and (Code <> 3010) and (Code <> 1638) then begin
    ResumeInstallation;
    Result := Format('Visual C++ runtime installation failed (%d).', [Code]);
  end;
  if Code = 3010 then NeedsRestart := True;
#endif
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  RollbackCode, UnregisterCode, PendingCode: Integer;
#if Int(BundleRuntimes)
  Code: Integer;
#endif
begin
  if CurStep = ssPostInstall then begin
    if StageUpgrade then
      exit;
    LastHelperError := 0;
    PostInstallError := 0;
    Helper := ExpandConstant('{app}\setup\Fcitx5SetupHelper.exe');
    try
      { Record uninstall routing before runtime and user setup so Start Menu and
        Settings uninstall entries stay functional even if post-install fails. }
      RegWriteStringValue(HKLM64, InstallerKey, 'NativeUninstaller', ExpandConstant('{uninstallexe}'));
      RegWriteStringValue(HKLM64, UninstallKey, 'UninstallString',
        AddQuotes(ExpandConstant('{app}\setup\maintenance-host\Fcitx5Upgrade.exe')) + ' uninstall --prefix ' + AddQuotes(ExpandConstant('{app}')));
      RegWriteStringValue(HKLM64, UninstallKey, 'QuietUninstallString',
        AddQuotes(ExpandConstant('{app}\setup\maintenance-host\Fcitx5Upgrade.exe')) + ' uninstall --silent --prefix ' + AddQuotes(ExpandConstant('{app}')));
      RequireHelper('register-machine', False);
      Registered := True;
      RequireHelper('clear-maintenance', False);
      Maintenance := False;
#if Int(BundleRuntimes)
      if not Exec(ExpandConstant('{app}\setup\{#WindowsAppRuntimeFile}'), '--quiet',
          '', SW_HIDE, ewWaitUntilTerminated, Code) then Code := -1;
      { A newer shared runtime is acceptable only when the user bootstrap probe succeeds. }
      if (Code <> 0) and (Code <> Integer($80073D06)) then begin
        LastHelperError := Code;
        RaiseException(Format('Windows App Runtime installation failed (%d).', [Code]));
      end;
#endif
      if not MachineOnly then begin
        Configured := True;
        RequireHelper('configure-user', True);
      end;
      if not MachineOnly then begin
        if WizardIsTaskSelected('loginstart') then
          RequireHelper('enable-login-start', True)
        else
          RequireHelper('disable-login-start', True);
      end;
      Maintenance := False;
      Paused := False;
      if MachineOnly then
        WizardForm.FinishedLabel.Caption := 'Fcitx5 files and DLL registration are installed. User initialization has not run (machine-only deployment).'
      else
        WizardForm.FinishedLabel.Caption := 'Fcitx5 is installed and enabled for your account.';
    except
      PostInstallError := LastHelperError;
      if PostInstallError = 0 then PostInstallError := 1;
      RollbackCode := 0;
      UnregisterCode := 0;
      PendingCode := 0;
      if Configured then begin
        RollbackCode := RunHelper('rollback-user', True);
        if RollbackCode <> 0 then
          Log(Format('User rollback failed (%d); preserving machine TSF registration for recovery.', [RollbackCode]));
      end;
      { Do not leave an enabled user TIP pointing at an unregistered COM server
        when rollback itself failed. Keep the machine registration and mark
        the installation pending so the next run enters managed recovery. }
      if Registered and (RollbackCode = 0) then begin
        UnregisterCode := RunHelper('unregister-machine', False);
        if UnregisterCode <> 0 then
          Log(Format('Machine TSF rollback failed (%d); preserving pending installation state.', [UnregisterCode]));
      end;
      PendingCode := RunHelper('mark-pending', False);
      if PendingCode <> 0 then
        Log(Format('Could not mark failed installation pending (%d).', [PendingCode]));
      Maintenance := False;
      Paused := False;
      RaiseException(GetExceptionMessage);
    end;
  end;
end;

procedure DeinitializeSetup;
begin
  if StageUpgrade then begin
    if StageOwned and not StageSealed then
      RunHelper('cancel-upgrade', False);
    exit;
  end;
  ResumeInstallation;
end;

function NeedRestart: Boolean;
begin
  { Inno calls this after copying files and before ssPostInstall. It handles
    callback exceptions without aborting, so retain failures for the finished
    page and exit code; DeinitializeSetup cancels an unsealed transaction. }
  if StageUpgrade and not StageSealAttempted then begin
    StageSealAttempted := True;
    StageSealError := RunHelper('seal-stage', False);
    StageSealed := StageSealError = 3010;
  end;
  { Silent staging never initiates a reboot, even without /NORESTART. }
  Result := StageSealed and not WizardSilent;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  { Inno sets its default finished label after ssPostInstall. }
  if (CurPageID = wpFinished) and StageUpgrade then begin
    if StageSealed then
      WizardForm.FinishedLabel.Caption := 'The Fcitx5 upgrade is ready. Restart Windows to complete it. You can continue using the current version until then.'
    else begin
      WizardForm.FinishedHeadingLabel.Caption := 'Cannot prepare the Fcitx5 upgrade';
      WizardForm.FinishedLabel.Caption := Format('Cannot finish preparing the Fcitx5 upgrade (%d). The current version has not been replaced. See the setup and installer-helper logs.', [StageSealError]);
    end;
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Code: Integer;
begin
  Result := True;
  if (CurPageID = wpFinished) and StageSealed and not WizardSilent and
      WizardForm.YesRadio.Visible and WizardForm.YesRadio.Checked then begin
    Helper := ExpandConstant('{app}\setup\maintenance-host\Fcitx5Upgrade.exe');
    Code := RunHelper('suspend-upgrade', False);
    if Code <> 0 then begin
      Result := False;
      MsgBox(Format('Cannot prepare Fcitx5 for restart (%d). Select restart later or retry. See the installer-helper log.', [Code]), mbError, MB_OK);
    end;
  end;
end;

function GetCustomSetupExitCode: Integer;
begin
  if StageSealed then
    Result := 3010
  else if StageSealAttempted then begin
    Result := StageSealError;
    if Result = 0 then Result := 1;
  end else if PostInstallError <> 0 then
    Result := PostInstallError
  else
    Result := 0;
end;

function InitializeUninstall: Boolean;
var
  Code: Integer;
begin
  HelperMode := ExpandConstant('{param:HELPER|0}') = '1';
  if HelperMode then begin
    Result := True;
    exit;
  end;
  Helper := ExpandConstant('{app}\setup\maintenance-host\Fcitx5Upgrade.exe');
  if FileExists(Helper) then begin
    Code := RunHelper('preflight-machine', False);
    if Code <> 0 then begin
      Result := False;
      if not UninstallSilent then
        MsgBox('A Fcitx5 upgrade or recovery is pending. Use the Fcitx5 uninstall entry or maintenance helper to resolve it before removing files.', mbError, MB_OK);
      exit;
    end;
  end;
  Helper := ExpandConstant('{tmp}\Fcitx5SetupHelper.exe');
  Result := CopyFile(ExpandConstant('{app}\setup\Fcitx5SetupHelper.exe'), Helper, True);
  if not Result then
    MsgBox('Cannot prepare the Fcitx5 uninstall helper. Program files were not removed.', mbError, MB_OK);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Code: Integer;
begin
  if CurUninstallStep = usUninstall then begin
    if not HelperMode then begin
      RequireHelper('set-maintenance', False);
      Sleep(3500);
      Code := RunHelper('inspect-locks', False);
      Pending := Code <> 0;
      RequireHelper('unregister-machine', False);
      RequireHelper('mark-pending', False);
    end;
  end;
  if CurUninstallStep = usPostUninstall then begin
    if Pending and not UninstallSilent then
      MsgBox('Fcitx5 has been unregistered. Some files are still in use. Signing out releases this session''s DLLs; restarting Windows completes automatic file cleanup. Save your work before signing out or restarting.', mbInformation, MB_OK);
  end;
end;

function UninstallNeedRestart: Boolean;
begin
  Result := Pending;
end;
