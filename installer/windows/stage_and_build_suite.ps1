# LanVid & CrossLink Studio Suite — Atomic Single-Source-of-Truth Packager
# Copies freshly built Release binaries simultaneously into:
#   1) C:\dev\LanVid\Apps\ and C:\dev\LanVid\Apps\<Subfolder>\
#   2) <lanvid>\build-suite-windows\stage\<Subfolder>\
# Verifies 100% SHA-256 identity and PE RT_GROUP_ICON on all 8 desktop GUI executables
# BEFORE invoking Inno Setup (ISCC.exe).

param(
    [string]$RootDir    = "",
    [string]$AppVersion = "6.5.1",
    [string]$IsccPath   = ""
)

$ErrorActionPreference = "Stop"

if (-not $RootDir) {
    $RootDir = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
}

$LanvidDir = Join-Path $RootDir "lanvid"
$AppsDir   = Join-Path $RootDir "Apps"
$StageDir  = Join-Path $LanvidDir "build-suite-windows\stage"
$IssFile   = Join-Path $LanvidDir "installer\windows\lanvid_suite.iss"

if (-not $IsccPath) {
    $candidates = @(
        "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        "C:\Program Files\Inno Setup 6\ISCC.exe",
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe")
    )
    $IsccPath = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $IsccPath -and $env:LOCALAPPDATA) {
        $foundIscc = Get-ChildItem -Path (Join-Path $env:LOCALAPPDATA "Programs") -Filter "ISCC.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($foundIscc) { $IsccPath = $foundIscc.FullName }
    }
}
if (-not $IsccPath -or -not (Test-Path $IsccPath)) {
    throw "ISCC.exe not found. Pass -IsccPath explicitly."
}

function Resolve-BuildArtifact([string[]]$Candidates) {
    foreach ($c in $Candidates) {
        if (Test-Path $c) { return $c }
    }
    throw "Missing required Release artifact: $($Candidates -join ' OR ')"
}

function Copy-Verified([string]$Src, [string]$Dst, [string]$ExpectedHash) {
    $dir = Split-Path -Parent $Dst
    if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
    Copy-Item -Force -Path $Src -Destination $Dst
    $got = (Get-FileHash -Path $Dst -Algorithm SHA256).Hash
    if ($got -ne $ExpectedHash) {
        throw "SHA-256 mismatch staging $Dst (expected $ExpectedHash, got $got)"
    }
}

# Clean any obsolete StudioUI-only folders from Apps and Stage (ChronoControl is now native Win32/D2D!)
foreach ($base in @($AppsDir, $StageDir)) {
    foreach ($obs in @("ScreenCapture", "Installer", "Docs")) {
        $p = Join-Path $base $obs
        if (Test-Path $p) { Remove-Item -Recurse -Force $p -ErrorAction SilentlyContinue }
    }
}

$Artifacts = @(
    @{ Name="lanvid_core.dll";           Src=@("$RootDir\sdk-win64\bin\lanvid_core.dll");                                                            AppsSub=@("BroadcastDAW","CrossLink","Monitor","Intercom","Sender","OBS-LanVid"); StageSub=@("BroadcastDAW","CrossLink","Monitor","Intercom","Sender","OBS","OBSPlugin\bin\64bit") },
    @{ Name="crosslink_core.dll";        Src=@("$RootDir\sdk-win64\bin\crosslink_core.dll");                                                         AppsSub=@("CrossLink");    StageSub=@("CrossLink") },
    @{ Name="BroadcastDAW.exe";          Src=@("$RootDir\BroadcastDAW\build-win64\Release\BroadcastDAW.exe","$RootDir\BroadcastDAW\build-win64\BroadcastDAW.exe"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW"); Gui=$true },
    @{ Name="ChronoFX_Rack.exe";         Src=@("$RootDir\BroadcastDAW\build-win64\Release\ChronoFX_Rack.exe","$RootDir\BroadcastDAW\build-win64\ChronoFX_Rack.exe"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW"); Gui=$true },
    @{ Name="ChronoFX.clap";             Src=@("$RootDir\BroadcastDAW\build-win64\Release\ChronoFX.clap","$RootDir\BroadcastDAW\build-win64\ChronoFX.clap"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW") },
    @{ Name="chrono_fabric_agent.exe";   Src=@("$RootDir\BroadcastDAW\build-win64\Release\chrono_fabric_agent.exe","$RootDir\BroadcastDAW\build-win64\chrono_fabric_agent.exe"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW") },
    @{ Name="broadcastdaw_cli.exe";      Src=@("$RootDir\BroadcastDAW\build-win64\Release\broadcastdaw_cli.exe","$RootDir\BroadcastDAW\build-win64\broadcastdaw_cli.exe"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW") },
    @{ Name="cfx_pack.exe";              Src=@("$RootDir\BroadcastDAW\build-win64\Release\cfx_pack.exe","$RootDir\BroadcastDAW\build-win64\cfx_pack.exe"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW") },
    @{ Name="cfx_validator.exe";         Src=@("$RootDir\BroadcastDAW\build-win64\Release\cfx_validator.exe","$RootDir\BroadcastDAW\build-win64\cfx_validator.exe"); AppsSub=@("BroadcastDAW"); StageSub=@("BroadcastDAW") },
    @{ Name="ChronoIEM_Hub.exe";         Src=@("$RootDir\ChronoIEM\build\Release\ChronoIEM_Hub.exe","$RootDir\ChronoIEM\build\ChronoIEM_Hub.exe");   AppsSub=@("BroadcastDAW","ChronoIEM"); StageSub=@("BroadcastDAW"); Gui=$true },
    @{ Name="chrono_iemd.exe";           Src=@("$RootDir\ChronoIEM\build\Release\chrono_iemd.exe","$RootDir\ChronoIEM\build\chrono_iemd.exe");       AppsSub=@("BroadcastDAW","ChronoIEM"); StageSub=@("BroadcastDAW") },
    @{ Name="CrossLinkStudio.exe";       Src=@("$RootDir\CrossLink\build-win64\Release\CrossLinkStudio.exe","$RootDir\CrossLink\build-win64\CrossLinkStudio.exe"); AppsSub=@("CrossLink"); StageSub=@("CrossLink"); Gui=$true },
    @{ Name="crosslink_node.exe";        Src=@("$RootDir\CrossLink\build-win64\Release\crosslink_node.exe","$RootDir\CrossLink\build-win64\crosslink_node.exe"); AppsSub=@("CrossLink"); StageSub=@("CrossLink") },
    @{ Name="CrossLinkAsioV2.dll";       Src=@("$RootDir\CrossLink\build-win64\Release\CrossLinkAsioV2.dll","$RootDir\CrossLink\build-win64\CrossLinkAsioV2.dll"); AppsSub=@("CrossLink"); StageSub=@("CrossLink") },
    @{ Name="LanVidMonitor.exe";         Src=@("$RootDir\LanVid-Monitor\build-win64\apps\monitor_ui\Release\LanVidMonitor.exe","$RootDir\LanVid-Monitor\build-win64\apps\monitor_ui\LanVidMonitor.exe"); AppsSub=@("Monitor"); StageSub=@("Monitor"); Gui=$true },
    @{ Name="lanvid_monitor_core.dll";   Src=@("$RootDir\LanVid-Monitor\build-win64\Release\lanvid_monitor_core.dll","$RootDir\LanVid-Monitor\build-win64\lanvid_monitor_core.dll"); AppsSub=@("Monitor"); StageSub=@("Monitor") },
    @{ Name="LanVidVirtualCam.dll";      Src=@("$RootDir\LanVid-Monitor\build-win64\Release\LanVidVirtualCam.dll","$RootDir\LanVid-Monitor\build-win64\LanVidVirtualCam.dll"); AppsSub=@("Monitor"); StageSub=@("Monitor") },
    @{ Name="lanvid_monitor_cli.exe";    Src=@("$RootDir\LanVid-Monitor\build-win64\Release\lanvid_monitor_cli.exe","$RootDir\LanVid-Monitor\build-win64\lanvid_monitor_cli.exe"); AppsSub=@("Monitor"); StageSub=@("Monitor") },
    @{ Name="LanVidIntercom.exe";        Src=@("$RootDir\LanVid-Intercom\build-win64\apps\intercom_ui\Release\LanVidIntercom.exe","$RootDir\LanVid-Intercom\build-win64\apps\intercom_ui\LanVidIntercom.exe"); AppsSub=@("Intercom"); StageSub=@("Intercom"); Gui=$true },
    @{ Name="lanvid_intercom_core.dll";  Src=@("$RootDir\LanVid-Intercom\build-win64\Release\lanvid_intercom_core.dll","$RootDir\LanVid-Intercom\build-win64\lanvid_intercom_core.dll"); AppsSub=@("Intercom"); StageSub=@("Intercom") },
    @{ Name="lanvid_intercom_cli.exe";   Src=@("$RootDir\LanVid-Intercom\build-win64\Release\lanvid_intercom_cli.exe","$RootDir\LanVid-Intercom\build-win64\lanvid_intercom_cli.exe"); AppsSub=@("Intercom"); StageSub=@("Intercom") },
    @{ Name="LanVidSender.exe";          Src=@("$RootDir\LanVid-Sender\build-win64\apps\sender_ui\Release\LanVidSender.exe","$RootDir\LanVid-Sender\build-win64\apps\sender_ui\LanVidSender.exe"); AppsSub=@("Sender"); StageSub=@("Sender"); Gui=$true },
    @{ Name="lanvid_sender_core.dll";    Src=@("$RootDir\LanVid-Sender\build-win64\Release\lanvid_sender_core.dll","$RootDir\LanVid-Sender\build-win64\lanvid_sender_core.dll"); AppsSub=@("Sender"); StageSub=@("Sender") },
    @{ Name="lanvid_sender_cli.exe";     Src=@("$RootDir\LanVid-Sender\build-win64\Release\lanvid_sender_cli.exe","$RootDir\LanVid-Sender\build-win64\lanvid_sender_cli.exe"); AppsSub=@("Sender"); StageSub=@("Sender") },
    @{ Name="obs-lanvid.dll";            Src=@("$RootDir\obs-lanvid\build-win64\Release\obs-lanvid.dll","$RootDir\obs-lanvid\build-win64\obs-lanvid.dll"); AppsSub=@("OBS-LanVid"); StageSub=@("OBS","OBSPlugin\bin\64bit") },
    @{ Name="lanvid_obs_ui_preview.exe"; Src=@("$RootDir\obs-lanvid\build-win64\Release\lanvid_obs_ui_preview.exe","$RootDir\obs-lanvid\build-win64\lanvid_obs_ui_preview.exe"); AppsSub=@("OBS-LanVid"); StageSub=@("OBS"); Gui=$true },
    @{ Name="ChronoControl.exe";         Src=@("$RootDir\lanvid\build-win64\apps\chrono_control\Release\ChronoControl.exe","$RootDir\lanvid\build-win64\apps\chrono_control\ChronoControl.exe"); AppsSub=@("ChronoControl"); StageSub=@("ChronoControl"); Gui=$true }
)

Write-Host "=== [1/4] Atomic Staging (Apps + Stage) with SHA-256 Verification ==="
$GuiStaged = @()
foreach ($a in $Artifacts) {
    $src = Resolve-BuildArtifact $a.Src
    $sha = (Get-FileHash -Path $src -Algorithm SHA256).Hash
    Copy-Verified $src (Join-Path $AppsDir $a.Name) $sha
    foreach ($s in $a.AppsSub)  { Copy-Verified $src (Join-Path (Join-Path $AppsDir $s) $a.Name) $sha }
    foreach ($s in $a.StageSub) { Copy-Verified $src (Join-Path (Join-Path $StageDir $s) $a.Name) $sha }
    if ($a.Gui) { $GuiStaged += @{ Name=$a.Name; Path=(Join-Path $AppsDir $a.Name); Sha=$sha.Substring(0,16) } }
    Write-Host ("  OK {0,-26} SHA={1}" -f $a.Name, $sha.Substring(0,16))
}

# Sync 50 .cfx capsules
$CfxSrc = "$RootDir\BroadcastDAW\build-win64\PlugIns_CFX"
if (Test-Path $CfxSrc) {
    $cfxFiles = Get-ChildItem $CfxSrc -Filter *.cfx
    foreach ($dstDir in @("$AppsDir\PlugIns_CFX", "$AppsDir\BroadcastDAW\PlugIns_CFX", "$StageDir\BroadcastDAW\PlugIns_CFX")) {
        New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
        foreach ($f in $cfxFiles) { Copy-Item -Force $f.FullName (Join-Path $dstDir $f.Name) }
    }
    Write-Host ("  OK Synced {0} .cfx capsules" -f $cfxFiles.Count)
}

# Sync verified mobile APKs into Stage\Mobile and Stage\BroadcastDAW if present
$CamApkSrc = Resolve-BuildArtifact @(
    "$AppsDir\Releases\v6.4.0\LanVid-Camera-v6.4.0.apk",
    "$AppsDir\Mobile\LanVid-Camera-v6.4.0.apk",
    "$StageDir\Mobile\LanVid-Camera-v$AppVersion-android.apk"
)
New-Item -ItemType Directory -Force -Path "$StageDir\Mobile" | Out-Null
Remove-Item -Force "$StageDir\Mobile\LanVid-Camera-*.apk" -ErrorAction SilentlyContinue
Copy-Item -Force $CamApkSrc "$StageDir\Mobile\LanVid-Camera-v$AppVersion-android.apk"

$IemApkSrc = @(
    "$AppsDir\Releases\v6.4.0\ChronoIEM-Monitor-v6.4.0.apk",
    "$AppsDir\Mobile\ChronoIEM-Monitor-v6.4.0.apk",
    "$RootDir\ChronoIEM\dist\ChronoIEM-Monitor-v2.3.0.apk"
) | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($IemApkSrc) {
    Copy-Item -Force $IemApkSrc "$StageDir\Mobile\ChronoIEM-Monitor-v2.3.0.apk"
    Copy-Item -Force $IemApkSrc "$StageDir\BroadcastDAW\ChronoIEM-Monitor-v2.3.0.apk"
}
if (Test-Path "$LanvidDir\include\lanvid\suite_auto_updater.hpp") {
    New-Item -ItemType Directory -Force -Path "$StageDir\SDK\CrossLinkSDK\include\lanvid" | Out-Null
    Copy-Item -Force "$LanvidDir\include\lanvid\suite_auto_updater.hpp" "$StageDir\SDK\CrossLinkSDK\include\lanvid\suite_auto_updater.hpp"
}
if (Test-Path "$LanvidDir\README.md") {
    Copy-Item -Force "$LanvidDir\README.md" "$StageDir\README.md"
}
if (Test-Path "$LanvidDir\docs\Handbook_v6.5.1_UA_EN.html") {
    Copy-Item -Force "$LanvidDir\docs\Handbook_v6.5.1_UA_EN.html" "$StageDir\Handbook_v6.5.1_UA_EN.html"
    Copy-Item -Force "$LanvidDir\docs\Handbook_v6.5.1_UA_EN.html" "$AppsDir\Handbook_v6.5.1_UA_EN.html"
}

Write-Host "=== [2/4] Verifying Embedded PE RT_GROUP_ICON on all 9 GUI Executables ==="
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class PeIconProbe {
    private delegate bool EnumResNameProc(IntPtr hModule, IntPtr lpszType, IntPtr lpszName, IntPtr lParam);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr LoadLibraryExW(string lpFileName, IntPtr hFile, uint dwFlags);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool FreeLibrary(IntPtr hModule);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool EnumResourceNamesW(IntPtr hModule, IntPtr lpszType, EnumResNameProc lpEnumFunc, IntPtr lParam);
    public static int CountGroupIcons(string path) {
        IntPtr h = LoadLibraryExW(path, IntPtr.Zero, 0x00000002u);
        if (h == IntPtr.Zero) return -1;
        int count = 0;
        EnumResourceNamesW(h, new IntPtr(14), (m, t, n, p) => { count++; return true; }, IntPtr.Zero);
        FreeLibrary(h);
        return count;
    }
}
"@

$missingIcons = 0
foreach ($g in $GuiStaged) {
    $cnt = [PeIconProbe]::CountGroupIcons($g.Path)
    Write-Host ("  ICON {0,-26} RT_GROUP_ICON={1}  SHA={2}" -f $g.Name, $cnt, $g.Sha)
    if ($cnt -le 0) { $missingIcons++ }
}
if ($missingIcons -gt 0) {
    throw "ABORTED: $missingIcons GUI executables are missing RT_GROUP_ICON!"
}

Write-Host "=== [3/4] Compiling Inno Setup Installer (CloseApplications=no) ==="
Push-Location (Join-Path $LanvidDir "installer\windows")
try {
    & $IsccPath "/DAppVersion=$AppVersion" "/DHasBroadcastDAW=1" "/DHasSender=1" $IssFile
    if ($LASTEXITCODE -ne 0) { throw "ISCC.exe failed with exit code $LASTEXITCODE" }
} finally {
    Pop-Location
}

$SetupExe = Join-Path $LanvidDir ("dist\suite\LanVid-Suite-v{0}-Windows-x64-Setup.exe" -f $AppVersion)
if (-not (Test-Path $SetupExe)) { throw "Expected installer not found: $SetupExe" }
$SetupHash = (Get-FileHash -Path $SetupExe -Algorithm SHA256).Hash
Write-Host ("=== [4/4] BUILT: {0} ({1:N2} MB, SHA={2}) ===" -f $SetupExe, ((Get-Item $SetupExe).Length / 1MB), $SetupHash.Substring(0,16))
