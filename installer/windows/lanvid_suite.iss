; LanVid & CrossLink Studio Suite — Unified Zero-Config Windows Installer (Inno Setup 6)
; Installs all LanVid & CrossLink apps, real obs-lanvid.dll OBS Studio plugin,
; CrossLink Virtual ASIO 64ch DAW driver, VC++ 2015-2022 Runtime, Windows Firewall rules,
; PATH/SDK env vars, Python .pth, and lanvid-doctor post-install verification.
;
; Silent CLI examples:
;   LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /TYPE=auto
;   LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /COMPONENTS="monitor,intercom,obs,crosslink,crosslink_asio,sysconfig"

#ifndef AppVersion
  #define AppVersion "6.5.1"
#endif
#ifndef StageDir
  #define StageDir "..\..\build-suite-windows\stage"
#endif
#ifndef OutDir
  #define OutDir "..\..\dist\suite"
#endif

[Setup]
AppId={{7D5E4C9A-1B3E-4C2A-8F6D-9E0A4B3C2D1E}
AppName=LanVid & CrossLink Studio Suite
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}.0
AppVerName=LanVid & CrossLink Studio Suite v{#AppVersion}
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
PrivilegesRequired=admin
CloseApplications=no
RestartApplications=no
ShowComponentSizes=yes
SetupIconFile=icons\lanvid_suite.ico
UninstallDisplayIcon={app}\Bin\lanvid_suite.ico

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
#ifdef HasUkrainian
Name: "ukrainian"; MessagesFile: "compiler:Languages\Ukrainian.isl"
#endif

[Types]
Name: "auto";   Description: "Automatic Full Studio Install — All LanVid + CrossLink ULAC-256 + BroadcastDAW Components (Автоматично: усе разом)"
Name: "video";  Description: "LanVid Video Studio — Monitor + Sender + Intercom + OBS Plugin + Auto-Config"
Name: "audio";  Description: "CrossLink & BroadcastDAW Audio Studio — CrossLink Studio v1.6.1 + BroadcastDAW v6.5.1 + ChronoControl v2.4.1 + ChronoFX.clap (50/50) + CFAB2 Fabric Agent + ChronoIEM v2.4.0"
Name: "custom"; Description: "Manual Component Selection (Ручний вибір компонентів)"; Flags: iscustom

[Components]
Name: "monitor";        Description: "LanVid Monitor v{#AppVersion} — 3x3 9-Camera Multiview, Virtual Cameras (Slots 1-9) & CLI"; Types: auto video custom
#ifdef HasSender
Name: "sender";         Description: "LanVid Sender v{#AppVersion} — 9-Camera Physical Capture & LanVid Transmitter (ULLC-HE / LVSP)"; Types: auto video custom
#endif
Name: "intercom";       Description: "LanVid Intercom v{#AppVersion} — Full-Duplex Studio Intercom, Noise Suppressor & CLI"; Types: auto video custom
Name: "obs";            Description: "obs-lanvid v2.5.0 — OBS Studio Plugin (obs-lanvid.dll 256-ch Tap + 4-Slot ChronoFX .cfx Filter + ChronoAV Lip-Sync) & Control Center"; Types: auto video custom
Name: "crosslink";      Description: "CrossLink Studio v1.6.1 + crosslink_node — 256x256 ULAC-256 AoIP, Auto-LAN CFAB1, LAN MIDI2 Hub & 0.50ms Stage IEM"; Types: auto audio custom
Name: "chrono_control"; Description: "ChronoControl v2.4.1 — Студійний пульт сервера ChronoOS v2.4.1 (Xeon Stagebox, 256x256 Matrix, 50 CFX, IEM, RF64)"; Types: auto audio custom
#ifdef HasBroadcastDAW
Name: "broadcast_daw";  Description: "BroadcastDAW v6.5.1 + ChronoFX Rack v1.0 + ChronoFX.clap (50/50) + chrono_fabric_agent (CFAB2) + ChronoIEM Hub v2.4.0 + Android APK"; Types: auto audio custom
#endif
Name: "crosslink_asio"; Description: "CrossLink ASIO (ULAC-256) Driver — CrossLinkAsioV2.dll (256x256 + 64ch Legacy CLSID Proxy for REAPER/Cubase/Ableton)"; Types: auto audio custom
Name: "sdk";            Description: "LanVid Video SDK + CrossLink Audio SDK (C/C++20, CMake, Python)"; Types: auto custom
Name: "android";        Description: "LanVid Camera Android APK — Mobile Camera Installer (.apk)"; Types: auto custom
Name: "sysconfig";      Description: "Zero-Config OS Setup (VC++ Runtime, Windows Firewall UDP/TCP rules, QoS DSCP 46/48, PATH & lanvid-doctor)"; Types: auto video audio custom

[Tasks]
Name: "desktopicon"; Description: "Create Desktop shortcuts (Створити ярлики на робочому столі)"; GroupDescription: "Shortcuts:"
Name: "firewall";    Description: "Automatically configure QoS (DSCP 46 EF / 48 CS6) and Windows Firewall ports (50209-50221, 50300, 50305, 51220-51235, 5000-5099, 5353)"; GroupDescription: "Zero-Config Network:"; Components: sysconfig
Name: "addpath";     Description: "Add LanVid CLI tools & lanvid-doctor to system PATH"; GroupDescription: "Zero-Config Environment:"; Components: sysconfig
Name: "envsdk";      Description: "Set LANVID_SDK_DIR and CROSSLINK_SDK_DIR environment variables"; GroupDescription: "Developer SDK:"; Components: sdk
Name: "diagnostics"; Description: "Збирати локальні технічні діагностичні дані (до 8 МБ, без впливу на продуктивність) / Collect local technical diagnostics (<= 8 MB, zero RT impact)"; GroupDescription: "Діагностичні дані та покращення стабільності / Diagnostics & Stability Improvement:"

[InstallDelete]
; Clean obsolete legacy 64-ch binaries, stale StudioUI-only shortcuts, and duplicate user-desktop links
Type: files; Name: "{app}\CrossLink\CrossLinkController.exe"
Type: files; Name: "{app}\CrossLink\CrossLinkASIO.dll"
Type: files; Name: "{app}\CrossLink\lanvid_dsp_server.exe"
Type: files; Name: "{group}\CrossLink Controller.lnk"
Type: files; Name: "{group}\LanVid Doctor (Перевірка системи).lnk"
Type: files; Name: "{autodesktop}\CrossLink Controller.lnk"
Type: files; Name: "{autodesktop}\LanVid Screen Capture.lnk"
Type: files; Name: "{autodesktop}\LanVid Studio Installer.lnk"
Type: files; Name: "{userdesktop}\ChronoControl.lnk"
Type: files; Name: "{userdesktop}\BroadcastDAW.lnk"
Type: files; Name: "{userdesktop}\ChronoFX Studio Rack.lnk"
Type: files; Name: "{userdesktop}\ChronoIEM Hub.lnk"
Type: files; Name: "{userdesktop}\CrossLink Studio.lnk"
Type: files; Name: "{userdesktop}\LanVid Monitor.lnk"
Type: files; Name: "{userdesktop}\LanVid Intercom.lnk"
Type: files; Name: "{userdesktop}\LanVid Sender.lnk"
Type: files; Name: "{userdesktop}\LanVid OBS Control Center.lnk"

[Files]
; 1. LanVid Monitor + Proprietary 9-Slot DirectShow Virtual Camera Driver (LanVidVirtualCam.dll)
Source: "{#StageDir}\Monitor\*"; Excludes: "LanVidVirtualCam.dll"; DestDir: "{app}\Monitor"; Components: monitor; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs
Source: "{#StageDir}\Monitor\LanVidVirtualCam.dll"; DestDir: "{app}\Monitor"; Components: monitor; Flags: ignoreversion regserver 64bit restartreplace uninsrestartdelete

#ifdef HasSender
; 1b. LanVid Sender (9-Camera Physical Capture & LanVid Transmitter)
Source: "{#StageDir}\Sender\*"; DestDir: "{app}\Sender"; Components: sender; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs
#endif

; 2. LanVid Intercom
Source: "{#StageDir}\Intercom\*"; DestDir: "{app}\Intercom"; Components: intercom; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs

; 3. obs-lanvid Control Center + real OBS Studio Plugin DLL (global OBS 28-32+ path)
Source: "{#StageDir}\OBS\*"; DestDir: "{app}\OBS-LanVid"; Components: obs; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs skipifsourcedoesntexist
Source: "{#StageDir}\OBSPlugin\*"; DestDir: "{commonappdata}\obs-studio\plugins\obs-lanvid"; Components: obs; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs skipifsourcedoesntexist

; 4. CrossLink Studio v1.2.0 + crosslink_node (excluding CrossLinkAsioV2.dll which is component-gated)
Source: "{#StageDir}\CrossLink\*"; Excludes: "CrossLinkAsioV2.dll,CrossLinkASIO.dll,CrossLinkController.exe"; DestDir: "{app}\CrossLink"; Components: crosslink; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs

; 4a. ChronoControl v2.3.1 (Native Win32 + Direct2D Desktop Console for ChronoOS Xeon Stagebox)
Source: "{#StageDir}\ChronoControl\*"; DestDir: "{app}\ChronoControl"; Components: chrono_control; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs skipifsourcedoesntexist

#ifdef HasBroadcastDAW
; 4b. BroadcastDAW v6.5.1 + ChronoFX Studio Rack v1.0 + ChronoFX.clap (50/50) + chrono_fabric_agent + ChronoIEM Hub v2.4.0 + 50 .cfx Capsules
Source: "{#StageDir}\BroadcastDAW\*"; Excludes: "PlugIns_CFX\*.cfx"; DestDir: "{app}\BroadcastDAW"; Components: broadcast_daw; Flags: ignoreversion restartreplace uninsrestartdelete recursesubdirs createallsubdirs
Source: "{#StageDir}\BroadcastDAW\PlugIns_CFX\*.cfx"; DestDir: "{app}\BroadcastDAW\PlugIns_CFX"; Components: broadcast_daw; Flags: ignoreversion
Source: "{#StageDir}\BroadcastDAW\ChronoFX.clap"; DestDir: "{commoncf64}\CLAP"; Components: broadcast_daw; Flags: ignoreversion restartreplace uninsrestartdelete skipifsourcedoesntexist
Source: "{#StageDir}\BroadcastDAW\ChronoFX.clap"; DestDir: "{app}\BroadcastDAW\PlugIns_CFX"; Components: broadcast_daw; Flags: ignoreversion restartreplace uninsrestartdelete skipifsourcedoesntexist
#endif

; 5. CrossLink ASIO (ULAC-256) 256x256 + 64ch Legacy CLSID Proxy DAW Driver (auto COM-registered)
Source: "{#StageDir}\CrossLink\CrossLinkAsioV2.dll"; DestDir: "{app}\CrossLink"; Components: crosslink_asio; Flags: ignoreversion regserver 64bit restartreplace uninsrestartdelete

; 6. LanVid Video SDK + CrossLink Audio SDK
Source: "{#StageDir}\SDK\*"; DestDir: "{app}\SDK"; Components: sdk; Flags: ignoreversion recursesubdirs createallsubdirs

; 7. LanVid Camera Android APK + iOS instructions
Source: "{#StageDir}\Mobile\*"; DestDir: "{app}\Mobile"; Components: android; Flags: ignoreversion recursesubdirs createallsubdirs

; 8. CLI Wrappers, lanvid-doctor & optional VC++ Redistributable
Source: "{#StageDir}\Bin\*"; DestDir: "{app}\Bin"; Components: sysconfig; Flags: ignoreversion recursesubdirs createallsubdirs
#ifdef HasVCRedist
Source: "{#StageDir}\Redist\vc_redist.x64.exe"; DestDir: "{app}\Redist"; Components: sysconfig; Flags: ignoreversion
#endif

; Suite README & Offline Bilingual Handbook (UA / EN)
Source: "{#StageDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#StageDir}\Handbook_v6.5.1_UA_EN.html"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
; Start Menu
Name: "{group}\LanVid Monitor"; Filename: "{app}\Monitor\LanVidMonitor.exe"; Components: monitor
#ifdef HasSender
Name: "{group}\LanVid Sender"; Filename: "{app}\Sender\LanVidSender.exe"; Components: sender
#endif
Name: "{group}\LanVid Intercom"; Filename: "{app}\Intercom\LanVidIntercom.exe"; Components: intercom
Name: "{group}\CrossLink Studio"; Filename: "{app}\CrossLink\CrossLinkStudio.exe"; Components: crosslink
Name: "{group}\ChronoControl"; Filename: "{app}\ChronoControl\ChronoControl.exe"; Components: chrono_control
#ifdef HasBroadcastDAW
Name: "{group}\BroadcastDAW"; Filename: "{app}\BroadcastDAW\BroadcastDAW.exe"; Components: broadcast_daw
Name: "{group}\ChronoFX Studio Rack"; Filename: "{app}\BroadcastDAW\ChronoFX_Rack.exe"; Components: broadcast_daw
Name: "{group}\ChronoIEM Hub"; Filename: "{app}\BroadcastDAW\ChronoIEM_Hub.exe"; Components: broadcast_daw
#endif
Name: "{group}\LanVid OBS Control Center"; Filename: "{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"; Components: obs
Name: "{group}\LanVid Doctor"; Filename: "powershell.exe"; Parameters: "-NoExit -NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\lanvid-doctor.ps1"""; IconFilename: "{app}\Bin\lanvid_doctor.ico"; Components: sysconfig
Name: "{group}\LanVid Camera (Mobile APK Folder)"; Filename: "{app}\Mobile"; Components: android
Name: "{group}\LanVid & CrossLink SDK Folder"; Filename: "{app}\SDK"; Components: sdk
Name: "{group}\LanVid Studio Handbook (UA-EN)"; Filename: "{app}\Handbook_v6.5.1_UA_EN.html"
Name: "{group}\Uninstall LanVid Suite"; Filename: "{uninstallexe}"

; Desktop (Public\Desktop only — zero duplicates in User\Desktop)
Name: "{autodesktop}\LanVid Monitor"; Filename: "{app}\Monitor\LanVidMonitor.exe"; Components: monitor; Tasks: desktopicon
#ifdef HasSender
Name: "{autodesktop}\LanVid Sender"; Filename: "{app}\Sender\LanVidSender.exe"; Components: sender; Tasks: desktopicon
#endif
Name: "{autodesktop}\LanVid Intercom"; Filename: "{app}\Intercom\LanVidIntercom.exe"; Components: intercom; Tasks: desktopicon
Name: "{autodesktop}\CrossLink Studio"; Filename: "{app}\CrossLink\CrossLinkStudio.exe"; Components: crosslink; Tasks: desktopicon
Name: "{autodesktop}\ChronoControl"; Filename: "{app}\ChronoControl\ChronoControl.exe"; Components: chrono_control; Tasks: desktopicon
#ifdef HasBroadcastDAW
Name: "{autodesktop}\BroadcastDAW"; Filename: "{app}\BroadcastDAW\BroadcastDAW.exe"; Components: broadcast_daw; Tasks: desktopicon
Name: "{autodesktop}\ChronoFX Studio Rack"; Filename: "{app}\BroadcastDAW\ChronoFX_Rack.exe"; Components: broadcast_daw; Tasks: desktopicon
Name: "{autodesktop}\ChronoIEM Hub"; Filename: "{app}\BroadcastDAW\ChronoIEM_Hub.exe"; Components: broadcast_daw; Tasks: desktopicon
#endif
Name: "{autodesktop}\LanVid OBS Control Center"; Filename: "{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"; Components: obs; Tasks: desktopicon

[Registry]
Root: HKLM; Subkey: "SYSTEM\CurrentControlSet\Control\Session Manager\Environment"; ValueType: expandsz; ValueName: "LANVID_SDK_DIR"; ValueData: "{app}\SDK\LanVidSDK"; Components: sdk; Tasks: envsdk; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SYSTEM\CurrentControlSet\Control\Session Manager\Environment"; ValueType: expandsz; ValueName: "CROSSLINK_SDK_DIR"; ValueData: "{app}\SDK\CrossLinkSDK"; Components: sdk; Tasks: envsdk; Flags: uninsdeletevalue

[Run]
; 1. Install Visual C++ 2015-2022 x64 Runtime silently if missing or outdated
#ifdef HasVCRedist
Filename: "{app}\Redist\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing Microsoft Visual C++ Runtime (x64)..."; Components: sysconfig; Check: NeedsVCRedist; Flags: waituntilterminated
#endif

; 2. Update/clean any duplicate obs-lanvid.dll in Program Files\obs-studio so OBS loads only the canonical ProgramData v3.4.0 plugin
Filename: "cmd.exe"; Parameters: "/c if exist ""%ProgramFiles%\obs-studio\obs-plugins\64bit\obs-lanvid.dll"" del /f /q ""%ProgramFiles%\obs-studio\obs-plugins\64bit\obs-lanvid.dll"""; Components: obs; Flags: runhidden waituntilterminated

; 2a. Remove obsolete legacy LanVidGridDSP scheduled task if present
Filename: "schtasks.exe"; Parameters: "/Delete /TN ""LanVidGridDSP"" /F"; Components: sysconfig; Flags: runhidden waituntilterminated

; 2b. Unified QoS (DSCP 46 EF for AoIP + DSCP 48 CS6 for ULLC Video), qWAVE Automatic, and Firewall rules
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\setup_windows_qos_firewall.ps1"""; StatusMsg: "Configuring QoS (DSCP 46/48) and Windows Firewall..."; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated

; 3. Configure Windows Defender Firewall rules (UDP/TCP ports + per-app executables, profile=any)
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP"""; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid & CrossLink Suite UDP"" dir=in action=allow protocol=UDP localport=5000-5037,5099,5353,50209-50221,50300,50305,51220-51235 profile=any"; StatusMsg: "Configuring Windows Firewall for LanVid, CrossLink, CFAB2, CMON2 & ChronoOS UDP..."; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP Out"""; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid & CrossLink Suite UDP Out"" dir=out action=allow protocol=UDP remoteport=5000-5037,5099,5353,50209-50221,50300,50305,51220-51235 profile=any"; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated

Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Monitor"""; Components: monitor; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - Monitor"" dir=in action=allow program=""{app}\Monitor\LanVidMonitor.exe"" enable=yes profile=any"; Components: monitor; Tasks: firewall; Flags: runhidden waituntilterminated

#ifdef HasSender
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Sender"""; Components: sender; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - Sender"" dir=in action=allow program=""{app}\Sender\LanVidSender.exe"" enable=yes profile=any"; Components: sender; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite LVSP TCP"""; Components: sender; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid & CrossLink Suite LVSP TCP"" dir=in action=allow protocol=TCP localport=5029-5044 profile=any"; Components: sender; Tasks: firewall; Flags: runhidden waituntilterminated
#endif

Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Intercom"""; Components: intercom; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - Intercom"" dir=in action=allow program=""{app}\Intercom\LanVidIntercom.exe"" enable=yes profile=any"; Components: intercom; Tasks: firewall; Flags: runhidden waituntilterminated

Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - CrossLink"""; Components: crosslink; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - CrossLink"" dir=in action=allow program=""{app}\CrossLink\CrossLinkStudio.exe"" enable=yes profile=any"; Components: crosslink; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - CrossLink Node"""; Components: crosslink; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - CrossLink Node"" dir=in action=allow program=""{app}\CrossLink\crosslink_node.exe"" enable=yes profile=any"; Components: crosslink; Tasks: firewall; Flags: runhidden waituntilterminated

#ifdef HasBroadcastDAW
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - BroadcastDAW"""; Components: broadcast_daw; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - BroadcastDAW"" dir=in action=allow program=""{app}\BroadcastDAW\BroadcastDAW.exe"" enable=yes profile=any"; Components: broadcast_daw; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - ChronoFabricAgent"""; Components: broadcast_daw; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - ChronoFabricAgent"" dir=in action=allow program=""{app}\BroadcastDAW\chrono_fabric_agent.exe"" enable=yes profile=any"; Components: broadcast_daw; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - ChronoIEM Hub"""; Components: broadcast_daw; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - ChronoIEM Hub"" dir=in action=allow program=""{app}\BroadcastDAW\ChronoIEM_Hub.exe"" enable=yes profile=any"; Components: broadcast_daw; Tasks: firewall; Flags: runhidden waituntilterminated
#endif

Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - OBS Control Center"""; Components: obs; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - OBS Control Center"" dir=in action=allow program=""{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"" enable=yes profile=any"; Components: obs; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - ChronoControl"""; Components: chrono_control; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - ChronoControl"" dir=in action=allow program=""{app}\ChronoControl\ChronoControl.exe"" enable=yes profile=any"; Components: chrono_control; Tasks: firewall; Flags: runhidden waituntilterminated

; 4. Post-install interactive Doctor & Launch options
Filename: "powershell.exe"; Parameters: "-NoExit -NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\lanvid-doctor.ps1"" -InstallDir ""{app}"""; Description: "Run LanVid Doctor to verify everything is ready (Перевірити готовність системи)"; Components: sysconfig; Flags: nowait postinstall skipifsilent
Filename: "{app}\Monitor\LanVidMonitor.exe"; Description: "Launch LanVid Monitor"; Components: monitor; Flags: nowait postinstall skipifsilent unchecked
#ifdef HasSender
Filename: "{app}\Sender\LanVidSender.exe"; Description: "Launch LanVid Sender"; Components: sender; Flags: nowait postinstall skipifsilent unchecked
#endif
Filename: "{app}\CrossLink\CrossLinkStudio.exe"; Description: "Launch CrossLink Studio"; Components: crosslink; Flags: nowait postinstall skipifsilent unchecked
#ifdef HasBroadcastDAW
Filename: "{app}\BroadcastDAW\BroadcastDAW.exe"; Description: "Launch BroadcastDAW"; Components: broadcast_daw; Flags: nowait postinstall skipifsilent unchecked
#endif

[UninstallRun]
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\setup_windows_qos_firewall.ps1"" -Uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "DelUllcQos"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\Monitor\LanVidVirtualCam.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregLanVidVCam"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\CrossLink\CrossLinkAsioV2.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregCrossLinkASIO"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwUdpIn"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP Out"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwUdpOut"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Monitor"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwMon"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Sender"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwSnd"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite LVSP TCP"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwLvspTcp"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Intercom"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwInt"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - CrossLink"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwCL"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - CrossLink Node"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwCLNode"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - BroadcastDAW"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwDAW"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - ChronoFabricAgent"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwCFAB2"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - ChronoIEM Hub"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwIEM"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - OBS Control Center"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwOBS"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - ChronoControl"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwChronoCtrl"

[Code]
const
  EnvKey = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';

var
  DiagConsentPage: TInputOptionWizardPage;

procedure InitializeWizard();
begin
  DiagConsentPage := CreateInputOptionPage(
    wpSelectTasks,
    'Діагностичні дані та покращення стабільності / Diagnostics & Stability Improvement',
    'Прозорий локальний запис технічної діагностики (0% аудіо/відео контенту, 0 зовнішніх серверів)',
    'LanVid та ChronoOS можуть вести локальний кільцевий буфер діагностики (до 8 МБ): параметри CPU/GPU/аудіо, статистику затримок, XRUN, помилки та Crash BlackBox.' + #13#10 +
    'Жоден аудіо- чи відеоконтент, паролі або персональні дані НІКОЛИ не записуються і не надсилаються на зовнішні сервери. Звіт (.lvdiag) експортується лише вручну.' + #13#10#13#10 +
    'LanVid & ChronoOS can record local technical diagnostics (up to 8 MB): CPU/GPU/audio hardware parameters, latency stats, XRUNs, errors, and Crash BlackBox. Zero audio/video content, zero passwords, zero external servers.',
    False, False);
  DiagConsentPage.Add('Збирати локальні технічні діагностичні дані (до 8 МБ, без впливу на продуктивність) / Collect local technical diagnostics (<= 8 MB, zero performance impact)');
  DiagConsentPage.Values[0] := True;
end;

procedure WriteDiagnosticsPolicy();
var
  PolicyDir, PolicyFile, EnabledVal, Content: String;
begin
  PolicyDir := ExpandConstant('{localappdata}\LanVid');
  ForceDirectories(PolicyDir);
  PolicyFile := PolicyDir + '\diagnostics_policy.ini';
  if (DiagConsentPage <> nil) and DiagConsentPage.Values[0] and WizardIsTaskSelected('diagnostics') then
    EnabledVal := '1'
  else
    EnabledVal := '0';
  Content :=
    '[diagnostics]' + #13#10 +
    'enabled=' + EnabledVal + #13#10 +
    'consent_shown=1' + #13#10 +
    'quota_mb=8' + #13#10;
  SaveStringToFile(PolicyFile, Content, False);
end;

function NeedsVCRedist(): Boolean;
var
  Installed: Cardinal;
  Bld: Cardinal;
begin
  Result := True;
  if RegQueryDWordValue(HKLM, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Installed', Installed) then
  begin
    if (Installed = 1) and RegQueryDWordValue(HKLM, 'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64', 'Bld', Bld) then
    begin
      if Bld >= 32000 then
        Result := False;
    end;
  end;
end;

procedure AddToSystemPath(NewDir: String);
var
  OrigPath: String;
begin
  if not RegQueryStringValue(HKLM, EnvKey, 'Path', OrigPath) then
    OrigPath := '';
  if Pos(';' + Uppercase(NewDir) + ';', ';' + Uppercase(OrigPath) + ';') > 0 then
    Exit;
  if (OrigPath <> '') and (OrigPath[Length(OrigPath)] <> ';') then
    OrigPath := OrigPath + ';';
  RegWriteExpandStringValue(HKLM, EnvKey, 'Path', OrigPath + NewDir);
end;

procedure RemoveFromSystemPath(OldDir: String);
var
  OrigPath, UpperOrig, UpperOld: String;
  P: Integer;
begin
  if not RegQueryStringValue(HKLM, EnvKey, 'Path', OrigPath) then
    Exit;
  UpperOrig := ';' + Uppercase(OrigPath) + ';';
  UpperOld := ';' + Uppercase(OldDir) + ';';
  P := Pos(UpperOld, UpperOrig);
  if P > 0 then
  begin
    Delete(OrigPath, P, Length(OldDir) + 1);
    while (Length(OrigPath) > 0) and (OrigPath[Length(OrigPath)] = ';') do
      Delete(OrigPath, Length(OrigPath), 1);
    RegWriteExpandStringValue(HKLM, EnvKey, 'Path', OrigPath);
  end;
end;

procedure LaunchRequestedApp();
var
  RelApp, FullPath: String;
  ResultCode: Integer;
begin
  RelApp := ExpandConstant('{param:LAUNCH_APP|}');
  if (RelApp = '') or (Pos('..', RelApp) > 0) or (Pos(':', RelApp) > 0) then
    Exit;
  FullPath := ExpandConstant('{app}\') + RelApp;
  if FileExists(FullPath) then
    ExecAsOriginalUser(FullPath, '', ExtractFileDir(FullPath), SW_SHOWNORMAL, ewNoWait, ResultCode);
end;

procedure PurgeStalePendingRenames();
var
  PsCmd: String;
  ResultCode: Integer;
begin
  { Guard against reboot rollback: remove stale PendingFileRenameOperations entries targeting LanVid Suite or Inno isRS-*.tmp }
  PsCmd :=
    '-NoProfile -ExecutionPolicy Bypass -Command "' +
    '$k=''HKLM:\SYSTEM\CurrentControlSet\Control\Session Manager'';' +
    '$v=(Get-ItemProperty $k -Name PendingFileRenameOperations -EA SilentlyContinue).PendingFileRenameOperations;' +
    'if($v){' +
      '$keep=@();' +
      'for($i=0;$i -lt $v.Length;$i+=2){' +
        '$s=$v[$i]; $d=if($i+1 -lt $v.Length){$v[$i+1]}else{''''};' +
        'if($s -match ''LanVid Suite|isRS-\d+\.tmp'' -or $d -match ''LanVid Suite''){' +
          'if($s -match ''isRS-\d+\.tmp|is-[A-Z0-9]+\.tmp''){' +
            '$p=$s -replace ''^!\?\?\\|^\*\d+\\\?\?\\|^\?\?\\'','''';' +
            'Remove-Item -LiteralPath $p -Force -EA SilentlyContinue' +
          '}' +
        '}else{$keep+=$s;$keep+=$d}' +
      '};' +
      'if($keep.Count -gt 0){Set-ItemProperty $k -Name PendingFileRenameOperations -Value ([string[]]$keep) -Type MultiString}' +
      'else{Remove-ItemProperty $k -Name PendingFileRenameOperations -EA SilentlyContinue}' +
    '};' +
    'Get-ChildItem ''C:\Program Files\LanVid Suite'' -Recurse -EA SilentlyContinue | Where-Object {$_.Name -match ''^is-.*\.tmp$|\.staged$''} | Remove-Item -Force -EA SilentlyContinue"';
  Exec('powershell.exe', PsCmd, '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    if WizardIsTaskSelected('addpath') then
      AddToSystemPath(ExpandConstant('{app}\Bin'));
    WriteDiagnosticsPolicy();
    PurgeStalePendingRenames();
    LaunchRequestedApp();
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveFromSystemPath(ExpandConstant('{app}\Bin'));
end;
