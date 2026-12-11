; Baton VR installer (Inno Setup 6).
;
; Setup.cmd builds everything into build\package (laid out exactly as installed) and
; compiles this script with:
;   ISCC.exe /DAppVersion=1.0 /DPackageDir=...\build\package /DHidHideExe=...\deps\HidHide_x64.exe
;            /DOutputDir=...\build\installer installer.iss
;
; What the installer does:
;   - installs build\package to C:\Program Files\Baton VR
;   - installs HidHide (required) if it is missing, from Nefarius' official installer,
;     unmodified and silently; the installation stops if that fails. The wizard shows it
;     as a ticked checkbox that cannot be unticked.
;   - registers the driver with SteamVR (vrpathreg) as the logged-in user
;   - moves old copies of the driver out of SteamVR\drivers
;   - Start menu shortcut, entry in Settings > Apps, upgrade over older versions
;   - uninstall asks whether to delete the settings and saved poses too (a silent
;     uninstall, as used for upgrades, always keeps them)
;
; Command line: the standard /SILENT, /VERYSILENT, /LOG, /NORESTART, plus
;   /NOHIDHIDE   skip HidHide (for IT departments that deploy it themselves)

#ifndef AppVersion
  #define AppVersion "1.0"
#endif
#ifndef PackageDir
  #define PackageDir "..\build\package"
#endif
#ifndef HidHideExe
  #define HidHideExe "..\deps\HidHide_x64.exe"
#endif
#ifndef OutputDir
  #define OutputDir "..\build\installer"
#endif

[Setup]
AppId={{39C3F794-23BF-4DB1-A724-954A7C244196}
AppName=Baton VR
AppVersion={#AppVersion}
AppVerName=Baton VR {#AppVersion}
AppPublisher=Baton
AppPublisherURL=https://github.com/Tosh2002/baton-vr
AppSupportURL=https://github.com/Tosh2002/baton-vr/issues
DefaultDirName={autopf}\Baton VR
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
LicenseFile=..\LICENSE
SetupIconFile=..\icon.ico
UninstallDisplayIcon={app}\ui\BatonVR.exe
UninstallDisplayName=Baton VR
WizardStyle=modern
OutputDir={#OutputDir}
OutputBaseFilename=Baton-VR-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
; Restart Manager: offers to close programs that use the installed files.
CloseApplications=yes
RestartApplications=no

[Files]
Source: "{#PackageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs
; HidHide's official installer: unpacked to a temporary folder only when needed.
Source: "{#HidHideExe}"; DestName: "HidHide_x64.exe"; Flags: dontcopy

[InstallDelete]
; Remove the previous version's files first, so no stale file survives an update.
Type: filesandordirs; Name: "{app}\ui"
Type: filesandordirs; Name: "{app}\bin"
Type: filesandordirs; Name: "{app}\resources"
Type: filesandordirs; Name: "{app}\tools"
Type: files; Name: "{app}\Uninstall.cmd"

[Tasks]
; Shown only when HidHide is missing. Always ticked: the checkbox is locked in CurPageChanged.
Name: "hidhide"; Description: "Install HidHide by Nefarius (required: hides the controller from games while it drives VR)"; Check: NeedHidHide

[Icons]
Name: "{autoprograms}\Baton VR"; Filename: "{app}\ui\BatonVR.exe"; WorkingDir: "{app}\ui"

[Run]
Filename: "steam://rungameid/250820"; Description: "Start SteamVR"; Flags: shellexec postinstall nowait skipifsilent unchecked runasoriginaluser

[UninstallRun]
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; \
    Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\tools\steamvr.ps1"" unregister -AppDir ""{app}"""; \
    Flags: runhidden waituntilterminated; RunOnceId: "UnregisterSteamVR"

[Code]
var
  HidHideJustInstalled: Boolean;

function HasParam(const Name: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), Name) = 0 then
      Result := True;
end;

function HidHideInstalled: Boolean;
begin
  Result := RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\HidHide');
end;

function NeedHidHide: Boolean;
begin
  Result := not HidHideInstalled and not HasParam('/NOHIDHIDE');
end;

// Locks the HidHide checkbox: ticked and greyed out, so it cannot be unticked.
procedure CurPageChanged(CurPageID: Integer);
var
  I: Integer;
begin
  if CurPageID <> wpSelectTasks then Exit;
  for I := 0 to WizardForm.TasksList.Items.Count - 1 do
    if Pos('HidHide', WizardForm.TasksList.ItemCaption[I]) > 0 then
    begin
      WizardForm.TasksList.Checked[I] := True;
      WizardForm.TasksList.ItemEnabled[I] := False;
    end;
end;

function ProcessRunning(const Name: String): Boolean;
var
  Locator, Service, Found: Variant;
begin
  Result := False;
  try
    Locator := CreateOleObject('WbemScripting.SWbemLocator');
    Service := Locator.ConnectServer('.', 'root\CIMV2');
    Found := Service.ExecQuery('SELECT ProcessId FROM Win32_Process WHERE Name="' + Name + '"');
    Result := Found.Count > 0;
  except
  end;
end;

function SteamVRRunning: Boolean;
begin
  Result := ProcessRunning('vrserver.exe') or ProcessRunning('vrmonitor.exe') or
            ProcessRunning('BatonVR.exe');
end;

procedure CloseSteamVR;
var
  Code: Integer;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'),
       '/F /IM vrserver.exe /IM vrmonitor.exe /IM vrcompositor.exe /IM vrdashboard.exe ' +
       '/IM vrwebhelper.exe /IM vrstartup.exe /IM BatonVR.exe',
       '', SW_HIDE, ewWaitUntilTerminated, Code);
  Sleep(2000);
end;

// False when the user does not want SteamVR closed.
function EnsureSteamVRClosed(Silent: Boolean): Boolean;
begin
  Result := True;
  if not SteamVRRunning then Exit;
  if not Silent then
    if MsgBox('SteamVR or Baton VR is running. It will be closed now.',
              mbConfirmation, MB_OKCANCEL) = IDCANCEL then
    begin
      Result := False;
      Exit;
    end;
  CloseSteamVR;
end;

function PowerShell: String;
begin
  Result := ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe');
end;

function HelperArgs(const Action: String): String;
begin
  Result := '-NoProfile -ExecutionPolicy Bypass -File "' + ExpandConstant('{app}\tools\steamvr.ps1') +
            '" ' + Action + ' -AppDir "' + ExpandConstant('{app}') + '"';
end;

// Runs an older installation's uninstaller (the earlier Inno setup) and waits.
procedure RemoveOldInstaller;
var
  Cmd: String;
  Code: Integer;
  Found: Boolean;
  OldKeys: array[0..1] of String;
  I: Integer;
begin
  // The earlier Inno setup, and Xbox to Knuckles (this app's name before Baton VR).
  // A silent uninstall keeps settings; SteamVR registration moves them to Baton VR.
  OldKeys[0] := 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\XboxKnucklesVRDriver_is1';
  OldKeys[1] := 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{E211FB79-237C-422B-9D79-74CEA69F538E}_is1';
  for I := 0 to 1 do
  begin
    Found := RegQueryStringValue(HKLM64, OldKeys[I], 'UninstallString', Cmd);
    if not Found then Found := RegQueryStringValue(HKLM32, OldKeys[I], 'UninstallString', Cmd);
    if Found then
    begin
      StringChangeEx(Cmd, '"', '', True);
      Exec(Cmd, '/VERYSILENT /NORESTART /SUPPRESSMSGBOXES', '', SW_HIDE, ewWaitUntilTerminated, Code);
    end;
  end;
  // Entries left by Setup.cmd developer installs, which install without this installer.
  RegDeleteKeyIncludingSubkeys(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\BatonVR');
  RegDeleteKeyIncludingSubkeys(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\XboxToKnuckles');
end;

function InstallHidHide: String;
var
  Code: Integer;
begin
  Result := '';
  ExtractTemporaryFile('HidHide_x64.exe');
  if not Exec(ExpandConstant('{tmp}\HidHide_x64.exe'), '/exenoui /qn /norestart', '',
              SW_SHOW, ewWaitUntilTerminated, Code) then
    Code := -1;
  // 3010 / 1641: installed, restart required.
  if ((Code = 0) or (Code = 3010) or (Code = 1641)) and HidHideInstalled then
    HidHideJustInstalled := True
  else
    Result := 'HidHide could not be installed (error ' + IntToStr(Code) + ').' + #13#10#13#10 +
              'Baton VR needs HidHide by Nefarius, so games do not react to your ' +
              'controller while it drives VR. Nothing was changed on this PC. Install HidHide ' +
              'from github.com/nefarius/HidHide, then run this setup again.';
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not EnsureSteamVRClosed(WizardSilent) then
  begin
    Result := 'Setup was cancelled. Close SteamVR, then run setup again.';
    Exit;
  end;
  RemoveOldInstaller;
  if NeedHidHide then
  begin
    Result := InstallHidHide;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
begin
  if CurStep <> ssPostInstall then Exit;
  // As administrator: old copies out of SteamVR\drivers, old OpenXR layer.
  Exec(PowerShell, HelperArgs('clean'), '', SW_HIDE, ewWaitUntilTerminated, Code);
  // As the logged-in user: SteamVR's driver list is per user.
  if not ExecAsOriginalUser(PowerShell, HelperArgs('register'), '', SW_HIDE, ewWaitUntilTerminated, Code) then
    Code := 1;
  if Code <> 0 then
    SuppressibleMsgBox('Baton VR is installed, but it could not be registered with SteamVR' +
                       ' (error ' + IntToStr(Code) + ').' + #13#10#13#10 +
                       'Start SteamVR once, close it, and run this setup again.',
                       mbError, MB_OK, IDOK);
end;

function NeedRestart: Boolean;
begin
  // HidHide's driver works properly only after a restart.
  Result := HidHideJustInstalled;
end;

function InitializeUninstall: Boolean;
begin
  Result := EnsureSteamVRClosed(UninstallSilent);
end;

// Settings (HKCU\Software\BatonVR, including saved poses and input settings) and
// logs (%LOCALAPPDATA%\BatonVR). Kept unless the user chooses to delete them.
// A silent uninstall (used when upgrading) never deletes them.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep <> usPostUninstall then Exit;
  if UninstallSilent then Exit;
  if MsgBox('Do you also want to delete your Baton VR settings and saved poses?' + #13#10#13#10 +
            'Choose No to keep them for a later reinstall.',
            mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
  begin
    RegDeleteKeyIncludingSubkeys(HKCU, 'Software\BatonVR');
    DelTree(ExpandConstant('{localappdata}\BatonVR'), True, True, True);
  end;
end;
