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
