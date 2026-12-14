; LanVid & CrossLink Studio Suite — Unified Zero-Config Windows Installer (Inno Setup 6)
; Installs all LanVid & CrossLink apps, real obs-lanvid.dll OBS Studio plugin,
; CrossLink Virtual ASIO 64ch DAW driver, VC++ 2015-2022 Runtime, Windows Firewall rules,
; PATH/SDK env vars, Python .pth, and lanvid-doctor post-install verification.
;
; Silent CLI examples:
;   LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /TYPE=auto
;   LanVid-Suite-v3.1.0-Windows-x64-Setup.exe /VERYSILENT /COMPONENTS="monitor,intercom,obs,crosslink,crosslink_asio,sysconfig"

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
AppName=LanVid & CrossLink Studio Suite
AppVersion={#AppVersion}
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
CloseApplications=yes
ShowComponentSizes=yes
SetupIconFile=icons\lanvid_suite.ico
UninstallDisplayIcon={app}\Bin\lanvid_suite.ico

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"
#ifdef HasUkrainian
Name: "ukrainian"; MessagesFile: "compiler:Languages\Ukrainian.isl"
#endif

[Types]
Name: "auto";   Description: "Automatic Full Studio Install — All LanVid + CrossLink Components (Автоматично: усе разом)"
Name: "video";  Description: "LanVid Video Studio — Monitor + Sender + Intercom + OBS Plugin + Auto-Config"
Name: "audio";  Description: "CrossLink Audio Studio — CrossLink Controller + 64ch Virtual ASIO Driver + Auto-Config"
Name: "custom"; Description: "Manual Component Selection (Ручний вибір компонентів)"; Flags: iscustom

[Components]
Name: "monitor";        Description: "LanVid Monitor v{#AppVersion} — 3x3 9-Camera Multiview, Virtual Cameras (Slots 1-9) & CLI"; Types: auto video custom
#ifdef HasSender
Name: "sender";         Description: "LanVid Sender v{#AppVersion} — 9-Camera Physical Capture & LanVid Transmitter (ULLC-HE / LVSP)"; Types: auto video custom
#endif
Name: "intercom";       Description: "LanVid Intercom v{#AppVersion} — Full-Duplex Studio Intercom, Noise Suppressor & CLI"; Types: auto video custom
Name: "obs";            Description: "obs-lanvid v{#AppVersion} — OBS Studio Plugin (obs-lanvid.dll) & Control Center"; Types: auto video custom
Name: "crosslink";      Description: "CrossLink Controller — 64ch AoIP (CLAP v1), MIDI 2.0, Personal Monitor & Grid L2"; Types: auto audio custom
Name: "crosslink_asio"; Description: "CrossLink Virtual ASIO Driver (64 In / 64 Out for Ableton, Reaper, Cubase, FL Studio)"; Types: auto audio custom
Name: "sdk";            Description: "LanVid Video SDK + CrossLink Audio SDK (C/C++20, CMake, Python)"; Types: auto custom
Name: "android";        Description: "LanVid Camera Android APK v{#AppVersion} — Mobile Camera Installer (.apk)"; Types: auto custom
Name: "sysconfig";      Description: "Zero-Config OS Setup (VC++ Runtime, Windows Firewall UDP rules, PATH & lanvid-doctor)"; Types: auto video audio custom

[Tasks]
Name: "desktopicon"; Description: "Create Desktop shortcuts (Створити ярлики на робочому столі)"; GroupDescription: "Shortcuts:"
Name: "firewall";    Description: "Automatically configure ULLC QoS (DSCP 48 / QWAVE) and Windows Firewall ports (51220-51235, 5028-5029, 5000-5099, 5353)"; GroupDescription: "Zero-Config Network:"; Components: sysconfig
Name: "addpath";     Description: "Add LanVid CLI tools & lanvid-doctor to system PATH"; GroupDescription: "Zero-Config Environment:"; Components: sysconfig
Name: "envsdk";      Description: "Set LANVID_SDK_DIR and CROSSLINK_SDK_DIR environment variables"; GroupDescription: "Developer SDK:"; Components: sdk

[Files]
; 1. LanVid Monitor + Proprietary 9-Slot DirectShow Virtual Camera Driver (LanVidVirtualCam.dll)
Source: "{#StageDir}\Monitor\*"; Excludes: "LanVidVirtualCam.dll"; DestDir: "{app}\Monitor"; Components: monitor; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\Monitor\LanVidVirtualCam.dll"; DestDir: "{app}\Monitor"; Components: monitor; Flags: ignoreversion regserver 64bit restartreplace uninsrestartdelete

#ifdef HasSender
; 1b. LanVid Sender (9-Camera Physical Capture & LanVid Transmitter)
Source: "{#StageDir}\Sender\*"; DestDir: "{app}\Sender"; Components: sender; Flags: ignoreversion recursesubdirs createallsubdirs
#endif

; 2. LanVid Intercom
Source: "{#StageDir}\Intercom\*"; DestDir: "{app}\Intercom"; Components: intercom; Flags: ignoreversion recursesubdirs createallsubdirs

; 3. obs-lanvid Control Center + real OBS Studio Plugin DLL (global OBS 28-32+ path)
Source: "{#StageDir}\OBS\*"; DestDir: "{app}\OBS-LanVid"; Components: obs; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#StageDir}\OBSPlugin\*"; DestDir: "{commonappdata}\obs-studio\plugins\obs-lanvid"; Components: obs; Flags: ignoreversion recursesubdirs createallsubdirs skipifsourcedoesntexist

; 4. CrossLink Controller (excluding CrossLinkASIO.dll which is component-gated)
Source: "{#StageDir}\CrossLink\*"; Excludes: "CrossLinkASIO.dll"; DestDir: "{app}\CrossLink"; Components: crosslink; Flags: ignoreversion recursesubdirs createallsubdirs

; 5. CrossLink Virtual ASIO 64ch DAW Driver (auto COM-registered)
Source: "{#StageDir}\CrossLink\CrossLinkASIO.dll"; DestDir: "{app}\CrossLink"; Components: crosslink_asio; Flags: ignoreversion regserver 64bit restartreplace uninsrestartdelete

; 6. LanVid Video SDK + CrossLink Audio SDK
Source: "{#StageDir}\SDK\*"; DestDir: "{app}\SDK"; Components: sdk; Flags: ignoreversion recursesubdirs createallsubdirs

; 7. LanVid Camera Android APK + iOS instructions
Source: "{#StageDir}\Mobile\*"; DestDir: "{app}\Mobile"; Components: android; Flags: ignoreversion recursesubdirs createallsubdirs

; 8. CLI Wrappers, lanvid-doctor & optional VC++ Redistributable
Source: "{#StageDir}\Bin\*"; DestDir: "{app}\Bin"; Components: sysconfig; Flags: ignoreversion recursesubdirs createallsubdirs
#ifdef HasVCRedist
Source: "{#StageDir}\Redist\vc_redist.x64.exe"; DestDir: "{app}\Redist"; Components: sysconfig; Flags: ignoreversion
#endif

; Suite README
Source: "{#StageDir}\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
; Start Menu
Name: "{group}\LanVid Monitor"; Filename: "{app}\Monitor\LanVidMonitor.exe"; Components: monitor
#ifdef HasSender
Name: "{group}\LanVid Sender"; Filename: "{app}\Sender\LanVidSender.exe"; Components: sender
#endif
Name: "{group}\LanVid Intercom"; Filename: "{app}\Intercom\LanVidIntercom.exe"; Components: intercom
Name: "{group}\CrossLink Controller"; Filename: "{app}\CrossLink\CrossLinkController.exe"; Components: crosslink
Name: "{group}\LanVid OBS Control Center"; Filename: "{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"; Components: obs
Name: "{group}\LanVid Doctor (Перевірка системи)"; Filename: "powershell.exe"; Parameters: "-NoExit -NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\lanvid-doctor.ps1"""; IconFilename: "{app}\Bin\lanvid_doctor.ico"; Components: sysconfig
Name: "{group}\LanVid Camera (Mobile APK Folder)"; Filename: "{app}\Mobile"; Components: android
Name: "{group}\LanVid & CrossLink SDK Folder"; Filename: "{app}\SDK"; Components: sdk
Name: "{group}\Uninstall LanVid Suite"; Filename: "{uninstallexe}"

; Desktop
Name: "{autodesktop}\LanVid Monitor"; Filename: "{app}\Monitor\LanVidMonitor.exe"; Components: monitor; Tasks: desktopicon
#ifdef HasSender
Name: "{autodesktop}\LanVid Sender"; Filename: "{app}\Sender\LanVidSender.exe"; Components: sender; Tasks: desktopicon
#endif
Name: "{autodesktop}\LanVid Intercom"; Filename: "{app}\Intercom\LanVidIntercom.exe"; Components: intercom; Tasks: desktopicon
Name: "{autodesktop}\CrossLink Controller"; Filename: "{app}\CrossLink\CrossLinkController.exe"; Components: crosslink; Tasks: desktopicon
Name: "{autodesktop}\LanVid OBS Control Center"; Filename: "{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"; Components: obs; Tasks: desktopicon

[Registry]
Root: HKLM; Subkey: "SYSTEM\CurrentControlSet\Control\Session Manager\Environment"; ValueType: expandsz; ValueName: "LANVID_SDK_DIR"; ValueData: "{app}\SDK\LanVidSDK"; Components: sdk; Tasks: envsdk; Flags: uninsdeletevalue
Root: HKLM; Subkey: "SYSTEM\CurrentControlSet\Control\Session Manager\Environment"; ValueType: expandsz; ValueName: "CROSSLINK_SDK_DIR"; ValueData: "{app}\SDK\CrossLinkSDK"; Components: sdk; Tasks: envsdk; Flags: uninsdeletevalue

[Run]
; 1. Install Visual C++ 2015-2022 x64 Runtime silently if missing or outdated
#ifdef HasVCRedist
Filename: "{app}\Redist\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing Microsoft Visual C++ Runtime (x64)..."; Components: sysconfig; Check: NeedsVCRedist; Flags: waituntilterminated
#endif

; 2. Remove any duplicate legacy obs-lanvid.dll in Program Files\obs-studio so OBS loads only ProgramData copy
Filename: "cmd.exe"; Parameters: "/c if exist ""%ProgramFiles%\obs-studio\obs-plugins\64bit\obs-lanvid.dll"" del /f /q ""%ProgramFiles%\obs-studio\obs-plugins\64bit\obs-lanvid.dll"""; Components: obs; Flags: runhidden waituntilterminated

; 2b. ULLC receivers: C(t) DSCP 48 (NetQosPolicy for obs64.exe + LanVidMonitor.exe, UDP src 51220-51235),
;     qWAVE service Automatic, inbound UDP 51220-51235. Idempotent, safe on every upgrade.
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\setup_windows_qos_firewall.ps1"""; StatusMsg: "Configuring ULLC QoS (DSCP 48) and firewall..."; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated

; 3. Configure Windows Defender Firewall rules (UDP/TCP ports + per-app executables, profile=any so Public Wi-Fi never blocks cameras)
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP"""; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid & CrossLink Suite UDP"" dir=in action=allow protocol=UDP localport=5000,5004-5028,5099,5353,51220-51235 profile=any"; StatusMsg: "Configuring Windows Firewall for LanVid & CrossLink UDP..."; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP Out"""; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid & CrossLink Suite UDP Out"" dir=out action=allow protocol=UDP remoteport=5000,5004-5028,5099,5353,51220-51235 profile=any"; Components: sysconfig; Tasks: firewall; Flags: runhidden waituntilterminated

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
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - CrossLink"" dir=in action=allow program=""{app}\CrossLink\CrossLinkController.exe"" enable=yes profile=any"; Components: crosslink; Tasks: firewall; Flags: runhidden waituntilterminated

Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - OBS Control Center"""; Components: obs; Tasks: firewall; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""LanVid Suite - OBS Control Center"" dir=in action=allow program=""{app}\OBS-LanVid\lanvid_obs_ui_preview.exe"" enable=yes profile=any"; Components: obs; Tasks: firewall; Flags: runhidden waituntilterminated

; 4. Post-install interactive Doctor & Launch options
Filename: "powershell.exe"; Parameters: "-NoExit -NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\lanvid-doctor.ps1"" -InstallDir ""{app}"""; Description: "Run LanVid Doctor to verify everything is ready (Перевірити готовність системи)"; Components: sysconfig; Flags: nowait postinstall skipifsilent
Filename: "{app}\Monitor\LanVidMonitor.exe"; Description: "Launch LanVid Monitor"; Components: monitor; Flags: nowait postinstall skipifsilent unchecked
#ifdef HasSender
Filename: "{app}\Sender\LanVidSender.exe"; Description: "Launch LanVid Sender"; Components: sender; Flags: nowait postinstall skipifsilent unchecked
#endif
Filename: "{app}\CrossLink\CrossLinkController.exe"; Description: "Launch CrossLink Controller"; Components: crosslink; Flags: nowait postinstall skipifsilent unchecked

[UninstallRun]
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\Bin\setup_windows_qos_firewall.ps1"" -Uninstall"; Flags: runhidden waituntilterminated; RunOnceId: "DelUllcQos"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\Monitor\LanVidVirtualCam.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregLanVidVCam"
Filename: "{sys}\regsvr32.exe"; Parameters: "/u /s ""{app}\CrossLink\CrossLinkASIO.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregCrossLinkASIO"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwUdpIn"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite UDP Out"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwUdpOut"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Monitor"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwMon"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Sender"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwSnd"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid & CrossLink Suite LVSP TCP"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwLvspTcp"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - Intercom"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwInt"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - CrossLink"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwCL"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""LanVid Suite - OBS Control Center"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFwOBS"

[Code]
const
  EnvKey = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';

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

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addpath') then
    AddToSystemPath(ExpandConstant('{app}\Bin'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveFromSystemPath(ExpandConstant('{app}\Bin'));
end;
