#ifndef App
#error Expected App, Version, Payload, Output and AppIcon definitions
#endif
[Setup]
AppId=zybin7890.{#App}
AppName={#App}
AppVersion={#Version}
AppVerName={#App} {#Version}
AppPublisher=zybin7890
AppPublisherURL=https://github.com/zybin7890/{#App}
AppSupportURL=https://github.com/zybin7890/{#App}/issues
AppUpdatesURL=https://github.com/zybin7890/{#App}/releases
DefaultDirName={localappdata}\Programs\{#App}
DefaultGroupName={#App}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.22000
OutputDir={#Output}
OutputBaseFilename={#App}-{#Version}-win11-x64-setup
SetupIconFile={#AppIcon}
UninstallDisplayIcon={app}\{#App}.exe
WizardStyle=modern
WizardSizePercent=110
DisableProgramGroupPage=yes
DisableDirPage=no
LicenseFile={#Payload}\LICENSE
Compression=lzma2/normal
SolidCompression=yes
CloseApplications=yes
RestartApplications=no
UsePreviousTasks=yes
VersionInfoVersion={#Version}.0
VersionInfoProductName={#App}
VersionInfoDescription={#App} Setup

[Languages]
Name: "zhcn"; MessagesFile: "ChineseSimplified.isl"
Name: "en"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Excludes: "Data"; Flags: ignoreversion recursesubdirs createallsubdirs
#if App == "AstraZip"
Source: "{#Payload}\Data\AstraZip.ini"; DestDir: "{app}\Data"; Flags: onlyifdoesntexist uninsneveruninstall
#endif

[Icons]
Name: "{autoprograms}\{#App}"; Filename: "{app}\{#App}.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\{#App}"; Filename: "{app}\{#App}.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\{#App}.exe"; Description: "{cm:LaunchProgram,{#App}}"; Flags: nowait postinstall skipifsilent unchecked

#if App != "AstraLyrics"
[UninstallRun]
Filename: "{app}\{#App}.exe"; Parameters: "--remove-shell"; Flags: runhidden waituntilterminated skipifdoesntexist; RunOnceId: "RemoveOwnedShell"
#if App == "AstraZip"
Filename: "{app}\AstraZipThumbnailSetup.exe"; Parameters: "--disable .zip"; Flags: runhidden waituntilterminated skipifdoesntexist; RunOnceId: "RemoveOwnedZipThumbnails"
Filename: "{app}\AstraZipThumbnailSetup.exe"; Parameters: "--disable .cbz"; Flags: runhidden waituntilterminated skipifdoesntexist; RunOnceId: "RemoveOwnedCbzThumbnails"
#endif
#endif
