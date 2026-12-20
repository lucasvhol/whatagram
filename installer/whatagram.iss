; SPDX-License-Identifier: GPL-3.0-or-later
#ifndef MyAppVersion
  #define MyAppVersion "1.4.0"
#endif
#ifndef MySourceDir
  #define MySourceDir "..\dist\Whatagram-" + MyAppVersion
#endif

[Setup]
AppId={{6B1F3C52-8E0D-4C4B-9A43-2F2D6E7A9C11}
AppName=Whatagram
AppVersion={#MyAppVersion}
AppVerName=Whatagram {#MyAppVersion}
VersionInfoVersion={#MyAppVersion}.0
VersionInfoProductName=Whatagram
AppPublisher=Whatagram
AppPublisherURL=https://github.com/lucasvhol/whatagram
AppSupportURL=https://github.com/lucasvhol/whatagram
AppUpdatesURL=https://github.com/lucasvhol/whatagram/releases
DefaultDirName={autopf}\Whatagram
DefaultGroupName=Whatagram
AllowNoIcons=yes
LicenseFile=..\LICENSE
OutputDir=..\dist
OutputBaseFilename=Whatagram-{#MyAppVersion}-x64-Setup
SetupIconFile=..\app\Resources\whatagram.ico
UninstallDisplayIcon={app}\Whatagram.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
CloseApplications=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#MySourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Whatagram"; Filename: "{app}\Whatagram.exe"
Name: "{group}\{cm:UninstallProgram,Whatagram}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Whatagram"; Filename: "{app}\Whatagram.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\Whatagram.exe"; Description: "{cm:LaunchProgram,Whatagram}"; Flags: nowait postinstall skipifsilent
; An update from inside the app installs silently: open the new version. As
; the user, also when the install itself is elevated.
Filename: "{app}\Whatagram.exe"; Parameters: "--restarted"; Flags: nowait runasoriginaluser skipifnotsilent; Check: RelaunchAfterUpdate

[Code]
// The app's updater passes /RESTARTAPPLICATIONS. Windows itself restarts
// only apps that registered for it, and Whatagram does not.
function RelaunchAfterUpdate(): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), '/RESTARTAPPLICATIONS') = 0 then
      Result := True;
end;

// "Remove my data" on uninstall: asked, default No, never in silent mode.
// Whatagram.exe --remove-data deletes each account's keys from Windows
// Credential Manager and then %LOCALAPPDATA%\Whatagram (chats, media,
// settings, logs); it runs while the exe is still installed.
procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  ResultCode: Integer;
  RunEntry: String;
begin
  if CurUninstallStep = usUninstall then
  begin
    // An autostart entry that starts this copy would point at nothing.
    if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Whatagram', RunEntry)
      and (Pos(Lowercase(ExpandConstant('{app}')), Lowercase(RunEntry)) > 0) then
      RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', 'Whatagram');
    if (not UninstallSilent()) and
      (MsgBox('Also delete your Whatagram data on this computer?' + #13#10#13#10 +
        'This removes the chat archive, downloaded media, settings and logs, and the keys that protect them. ' +
        'Your chats stay on your phone. Choose No to keep them for a later reinstall.',
        mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES) then
    begin
      if not Exec(ExpandConstant('{app}\Whatagram.exe'), '--remove-data', '', SW_HIDE, ewWaitUntilTerminated, ResultCode)
        or (ResultCode <> 0) then
        MsgBox('Whatagram could not delete all of its data (code ' + IntToStr(ResultCode) + '). ' +
          'You can delete the folder ' + ExpandConstant('{localappdata}\Whatagram') + ' yourself.',
          mbError, MB_OK);
    end;
  end;
end;
