; LanVid Suite Unified Windows Installer (Inno Setup 6)
; Supports BOTH Automatic (1-click Full Install) AND Manual Component Selection (Custom checkboxes),
; plus silent CLI flags: /VERYSILENT /TYPE=auto or /COMPONENTS="monitor,intercom,obs,sdk,android"

#ifndef AppVersion
  #define AppVersion "3.1.0"
#endif
#ifndef StageDir
  #define StageDir "..\..\build-suite-windows\stage"
#endif
#ifndef OutDir
  #define OutDir "..\..\dist\suite"
#endif

[Setup]
AppId={{7D5E4C9A-1B3E-4C2A-8F6D-9E0A4B3C2D1E}
AppName=LanVid Suite
AppVersion={#AppVersion}
AppVerName=LanVid Suite v{#AppVersion}
AppPublisher=LanVid Project (Manul02-NDN)
AppPublisherURL=https://github.com/Manul02-NDN/lanvid
AppSupportURL=https://manul02-ndn.github.io/lanvid/support.html
DefaultDirName={autopf}\LanVid Suite
DefaultGroupName=LanVid Suite
OutputDir={#OutDir}
OutputBaseFilename=LanVid-Suite-v{#AppVersion}-Windows-x64-Setup
Compression=lzma2/ultra64
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
DisableProgramGroupPage=yes
ChangesEnvironment=yes
PrivilegesRequiredOverridesAllowed=dialog
ShowComponentSizes=yes

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
#ifdef HasUkrainian
Name: "ukrainian"; MessagesFile: "compiler:Languages\Ukrainian.isl"
#endif

[Types]
Name: "auto";   Description: "Automatic Full Install — All LanVid Components (Автоматично: усе разом)"
Name: "studio"; Description: "Studio Desktop — Monitor + Intercom + OBS Control Center"
Name: "custom"; Description: "Manual Component Selection (Ручний вибір компонентів)"; Flags: iscustom

[Components]
Name: "monitor";  Description: "LanVid Monitor v{#AppVersion} — Native Studio Video Monitor & CLI"; Types: auto studio custom
Name: "intercom"; Description: "LanVid Intercom v{#AppVersion} — Full-Duplex Studio Intercom, Noise Suppressor & CLI"; Types: auto studio custom
Name: "obs";      Description: "obs-lanvid v{#AppVersion} — OBS Control Center & Live LanVid UI"; Types: auto studio custom
Name: "sdk";      Description: "LanVid Video SDK v{#AppVersion} — C/C++20, CMake (LanVidSDK), Python lanvid_sdk"; Types: auto
Name: "android";  Description: "LanVid Camera Android APK v{#AppVersion} — Mobile Camera Installer (.apk)"; Types: auto

[Tasks]
Name: "desktopicon"; Description: "Create Desktop shortcuts (Створити ярлики на робочому столі)"; GroupDescription: "Shortcuts:"
Name: "envsdk";      Description: "Set LANVID_SDK_DIR environment variable for CMake/Visual Studio"; GroupDescription: "Developer SDK:"; Components: sdk

[Files]
; 1. LanVid Monitor
Source: "{#StageDir}\Monitor\*"; DestDir: "{app}\Monitor"; Components: monitor; Flags: ignoreversion recursesubdirs createallsubdirs

; 2. LanVid Intercom
Source: "{#StageDir}\Intercom\*"; DestDir: "{app}\Intercom"; Components: intercom; Flags: ignoreversion recursesubdirs createallsubdirs

; 3. obs-lanvid Control Center (and optional OBS plugin DLL if staged)
Source: "{#StageDir}\OBS\*"; DestDir: "{app}\OBS-LanVid"; Components: obs; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\OBSPlugin\*"; DestDir: "{commonappdata}\obs-studio\plugins\obs-lanvid"; Components: obs; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

; 4. LanVid Video SDK
Source: "{#StageDir}\SDK\*"; DestDir: "{app}\SDK"; Components: sdk; Flags: ignoreversion recursesubdirs createallsubdirs

; 5. LanVid Camera Android APK + iOS instructions
Source: "{#StageDir}\Mobile\*"; DestDir: "{app}\Mobile"; Components: android; Flags: ignoreversion recursesubdirs createallsubdirs

; Suite README
Source: "{#StageDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
; Start Menu
Name: "{group}\LanVid Monitor"; Filename: "{app}\Monitor\LanVidMonitor.exe"; Components: monitor
Name: "{group}\LanVid Intercom"; Filename: "{app}\Intercom\LanVidIntercom.exe"; Components: intercom
Name: "{group}\LanVid OBS Control Center"; Filename: "{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"; Components: obs
Name: "{group}\LanVid Camera (Mobile APK Folder)"; Filename: "{app}\Mobile"; Components: android
Name: "{group}\LanVid Video SDK Folder"; Filename: "{app}\SDK"; Components: sdk
Name: "{group}\Uninstall LanVid Suite"; Filename: "{uninstallexe}"

; Desktop
Name: "{autodesktop}\LanVid Monitor"; Filename: "{app}\Monitor\LanVidMonitor.exe"; Components: monitor; Tasks: desktopicon
Name: "{autodesktop}\LanVid Intercom"; Filename: "{app}\Intercom\LanVidIntercom.exe"; Components: intercom; Tasks: desktopicon
Name: "{autodesktop}\LanVid OBS Control Center"; Filename: "{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"; Components: obs; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Environment"; ValueType: expandsz; ValueName: "LANVID_SDK_DIR"; ValueData: "{app}\SDK"; Components: sdk; Tasks: envsdk; Flags: uninsdeletevalue

[Run]
Filename: "{app}\Monitor\LanVidMonitor.exe"; Description: "Launch LanVid Monitor"; Components: monitor; Flags: nowait postinstall skipifsilent unchecked
Filename: "{app}\Intercom\LanVidIntercom.exe"; Description: "Launch LanVid Intercom"; Components: intercom; Flags: nowait postinstall skipifsilent unchecked
