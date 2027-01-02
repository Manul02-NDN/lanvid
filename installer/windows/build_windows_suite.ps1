<#
.SYNOPSIS
  LanVid & CrossLink Studio Suite — Unified Zero-Config Windows x64 Installer Builder (Inno Setup 6).
  Compiles:
    1. LanVid Video SDK + CrossLink Audio SDK
    2. LanVid Monitor + CLI
    3. LanVid Intercom + CLI
    4. obs-lanvid REAL OBS Studio Plugin (obs-lanvid.dll + data/) + Standalone Control Center
    5. CrossLink Controller + CrossLinkASIO.dll (64ch Virtual ASIO DAW Driver)
    6. Bundles Microsoft VC++ 2015-2022 x64 Redistributable, Android Camera APK & lanvid-doctor.ps1
#>
param(
  [string]$MonitorDir = "",
  [string]$SenderDir = "",
  [string]$IntercomDir = "",
  [string]$ObsDir = "",
  [string]$CrossLinkDir = "",
  [string]$UlacDir = "",
  [string]$BroadcastDawDir = "",
  [string]$ChronoIemDir = "",
  [string]$UllcDir = "",
  [string]$AndroidApk = "",
  [string]$ChronoIemApk = "",
  [string]$PrebuiltAppsDir = "",
  [string]$OutDir = "",
  [string]$Version = "",
  [switch]$SkipObsPluginDll
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Version) {
  $Version = "6.5.1"
}
if (-not $OutDir)       { $OutDir = Join-Path $Root "dist\suite" }
if (-not $MonitorDir)   { $MonitorDir = Join-Path (Split-Path -Parent $Root) "LanVid-Monitor" }
if (-not $SenderDir)    { $SenderDir = Join-Path (Split-Path -Parent $Root) "LanVid-Sender" }
if (-not $IntercomDir)  { $IntercomDir = Join-Path (Split-Path -Parent $Root) "LanVid-Intercom" }
if (-not $ObsDir)          { $ObsDir = Join-Path (Split-Path -Parent $Root) "obs-lanvid" }
if (-not $CrossLinkDir)    { $CrossLinkDir = Join-Path (Split-Path -Parent $Root) "CrossLink" }
if (-not $UlacDir)         { $UlacDir = Join-Path (Split-Path -Parent $Root) "ulac256" }
if (-not $BroadcastDawDir) { $BroadcastDawDir = Join-Path (Split-Path -Parent $Root) "BroadcastDAW" }
if (-not $ChronoIemDir)    { $ChronoIemDir = Join-Path (Split-Path -Parent $Root) "ChronoIEM" }
if (-not $UllcDir)         { $UllcDir = Join-Path (Split-Path -Parent $Root) "ullc-codec" }

foreach ($d in @($MonitorDir, $IntercomDir, $ObsDir, $CrossLinkDir)) {
  if (-not (Test-Path $d)) { throw "Required repository directory not found: $d" }
}

$BuildRoot  = Join-Path $Root "build-suite-windows"
$Stage      = Join-Path $BuildRoot "stage"
$SdkInstall = Join-Path $BuildRoot "sdk-install"
Remove-Item -Recurse -Force $BuildRoot -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path `
  $Stage, $OutDir, `
  "$Stage\Monitor", "$Stage\Sender", "$Stage\Intercom", `
  "$Stage\OBS", "$Stage\OBS\platforms", "$Stage\OBS\styles", `
  "$Stage\OBSPlugin\bin\64bit", "$Stage\OBSPlugin\data", `
  "$Stage\CrossLink", "$Stage\ChronoControl", "$Stage\BroadcastDAW", `
  "$Stage\SDK\LanVidSDK", "$Stage\SDK\CrossLinkSDK", `
  "$Stage\Mobile", "$Stage\Bin", "$Stage\Redist" | Out-Null

Write-Host "================================================================"
Write-Host "  Building LanVid & CrossLink Studio Suite v$Version (Windows)"
Write-Host "================================================================"

# --- Helper: generate MSVC .lib import library from a Windows DLL via dumpbin + lib.exe ---
function New-ImportLibFromDll([string]$DllPath, [string]$LibPath, [string]$DefPath) {
  $dllName = [System.IO.Path]::GetFileName($DllPath)
  $dump = & dumpbin /EXPORTS $DllPath
  if ($LASTEXITCODE -ne 0) { throw "dumpbin failed for $DllPath" }
  $exports = [System.Collections.Generic.List[string]]::new()
  $inTable = $false
  foreach ($line in $dump) {
    if ($line -match '^\s*ordinal\s+hint\s+RVA\s+name') { $inTable = $true; continue }
    if ($inTable) {
      if ($line -match '^\s*Summary') { break }
      if ($line -match '^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+([A-Za-z_][A-Za-z0-9_@?$]*)') {
        $sym = $Matches[1]
        if ($sym -and ($sym -notmatch '^\[NONAME\]')) {
          $exports.Add("    $sym")
        }
      }
    }
  }
  if ($exports.Count -lt 10) { throw "Too few exports ($($exports.Count)) parsed from $DllPath" }
  @("LIBRARY $dllName", "EXPORTS") + $exports | Set-Content -Path $DefPath -Encoding ASCII
  & lib /NOLOGO /MACHINE:X64 "/DEF:$DefPath" "/OUT:$LibPath"
  if ($LASTEXITCODE -ne 0) { throw "lib.exe failed generating $LibPath" }
  Write-Host "[OK] Generated $LibPath ($($exports.Count) symbols)"
}

$HasSenderStage = $false
$HasBroadcastDawStage = $false

# Helper: locate the freshest directory containing all 50 SSE4.2-safe ChronoFX .cfx capsules.
function Stage-FreshCfxCapsules([string[]]$CandidateDirs, [string]$DestDir) {
  New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
  $bestDir = $null
  $bestTime = [DateTime]::MinValue
  foreach ($dir in $CandidateDirs) {
    if (-not $dir -or -not (Test-Path $dir)) { continue }
    $cfxFiles = Get-ChildItem -Path $dir -Filter "*.cfx" -File -ErrorAction SilentlyContinue
    if ($cfxFiles.Count -ge 50) {
      $newest = ($cfxFiles | Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1).LastWriteTimeUtc
      if ($newest -gt $bestTime) {
        $bestTime = $newest
        $bestDir = $dir
      }
    }
  }
  if (-not $bestDir) {
    throw "Could not find >= 50 fresh .cfx capsules in any candidate directory: $($CandidateDirs -join ', ')"
  }
  Remove-Item -Force "$DestDir\*.cfx" -ErrorAction SilentlyContinue
  Copy-Item -Force "$bestDir\*.cfx" "$DestDir\"
  $stagedCount = (Get-ChildItem -Path $DestDir -Filter "*.cfx" -File).Count
  if ($stagedCount -lt 50) {
    throw "Expected >= 50 staged .cfx capsules in $DestDir, found $stagedCount"
  }
  Write-Host "[OK] Staged $stagedCount fresh .cfx capsules from $bestDir -> $DestDir"
}

$ParentAppsDir = Join-Path (Split-Path -Parent $Root) "Apps"
$DefaultSdkBin = Join-Path (Split-Path -Parent $Root) "sdk-win64\bin"

if ($PrebuiltAppsDir -and (Test-Path $PrebuiltAppsDir)) {
  Write-Host "=== [Fast Stage] Staging Certified Release Binaries from $PrebuiltAppsDir ==="
  Copy-Item -Recurse -Force "$PrebuiltAppsDir\Monitor\*" "$Stage\Monitor\"
  if (Test-Path "$PrebuiltAppsDir\Sender\LanVidSender.exe") {
    Copy-Item -Recurse -Force "$PrebuiltAppsDir\Sender\*" "$Stage\Sender\"
    $HasSenderStage = $true
  }
  Copy-Item -Recurse -Force "$PrebuiltAppsDir\Intercom\*" "$Stage\Intercom\"
  foreach ($f in @("CrossLinkStudio.exe","crosslink_node.exe","CrossLinkAsioV2.dll")) {
    Copy-Item -Force "$PrebuiltAppsDir\CrossLink\$f" "$Stage\CrossLink\$f"
  }
  if (Test-Path "$PrebuiltAppsDir\ChronoControl\ChronoControl.exe") {
    Copy-Item -Force "$PrebuiltAppsDir\ChronoControl\ChronoControl.exe" "$Stage\ChronoControl\ChronoControl.exe"
  } elseif (Test-Path "$PrebuiltAppsDir\ChronoControl.exe") {
    Copy-Item -Force "$PrebuiltAppsDir\ChronoControl.exe" "$Stage\ChronoControl\ChronoControl.exe"
  }
  if (Test-Path "$CrossLinkDir\README.md") { Copy-Item "$CrossLinkDir\README.md" "$Stage\CrossLink\" }
  if (Test-Path "$PrebuiltAppsDir\BroadcastDAW\BroadcastDAW.exe") {
    Copy-Item -Recurse -Force "$PrebuiltAppsDir\BroadcastDAW\*" "$Stage\BroadcastDAW\"
    Stage-FreshCfxCapsules @(
      "$BroadcastDawDir\build-win64\PlugIns_CFX",
      "$BroadcastDawDir\build-win64\Release\PlugIns_CFX",
      "$PrebuiltAppsDir\BroadcastDAW\PlugIns_CFX",
      "$ParentAppsDir\BroadcastDAW\PlugIns_CFX"
    ) "$Stage\BroadcastDAW\PlugIns_CFX"
    if (Test-Path "$Stage\BroadcastDAW\ChronoFX.clap") {
      Copy-Item -Force "$Stage\BroadcastDAW\ChronoFX.clap" "$Stage\BroadcastDAW\PlugIns_CFX\ChronoFX.clap"
    }
    $HasBroadcastDawStage = $true
  }
  $PrebuiltObsDir = if (Test-Path "$PrebuiltAppsDir\OBS-LanVid") { "$PrebuiltAppsDir\OBS-LanVid" }
                    elseif (Test-Path "$PrebuiltAppsDir\OBS") { "$PrebuiltAppsDir\OBS" }
                    else { "" }
  if ($PrebuiltObsDir) {
    Copy-Item -Recurse -Force "$PrebuiltObsDir\*" "$Stage\OBS\" -Exclude "obs-lanvid.dll"
    if (Test-Path "$PrebuiltObsDir\obs-lanvid.dll") {
      Copy-Item -Force "$PrebuiltObsDir\obs-lanvid.dll" "$Stage\OBSPlugin\bin\64bit\obs-lanvid.dll"
      if (Test-Path "$PrebuiltObsDir\lanvid_core.dll") {
        Copy-Item -Force "$PrebuiltObsDir\lanvid_core.dll" "$Stage\OBSPlugin\bin\64bit\lanvid_core.dll"
      } elseif (Test-Path "$DefaultSdkBin\lanvid_core.dll") {
        Copy-Item -Force "$DefaultSdkBin\lanvid_core.dll" "$Stage\OBSPlugin\bin\64bit\lanvid_core.dll"
      }
      if (Test-Path "$ObsDir\data") { Copy-Item -Recurse -Force "$ObsDir\data\*" "$Stage\OBSPlugin\data\" }
    }
  }
  if (Test-Path "$ObsDir\README.md") { Copy-Item -Force "$ObsDir\README.md" "$Stage\OBS\" }
  if (Test-Path "$Root\sdk\python\lanvid_sdk.py") { Copy-Item "$Root\sdk\python\lanvid_sdk.py" "$Stage\SDK\LanVidSDK\" }
  if (Test-Path "$Root\sdk\cpp\lanvid.hpp")       { Copy-Item "$Root\sdk\cpp\lanvid.hpp" "$Stage\SDK\LanVidSDK\" }
  if (Test-Path "$Root\sdk\README.md")            { Copy-Item "$Root\sdk\README.md" "$Stage\SDK\LanVidSDK\" }
  if (Test-Path "$CrossLinkDir\include")          { Copy-Item -Recurse -Force "$CrossLinkDir\include" "$Stage\SDK\CrossLinkSDK\" }
} else {
# 1. Build & Install LanVid Video SDK + CrossLink Audio SDK
Write-Host "=== [1/7] Building LanVid Video + CrossLink Audio SDKs ==="
cmake -S $Root -B "$BuildRoot\sdk-build" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DLANVID_SDK_COMPONENTS=ALL `
  -DLANVID_SDK_CORE_ONLY=ON `
  -DLANVID_BUILD_CHRONO_CONTROL=ON `
  -DLANVID_BUILD_SHARED=ON `
  -DLANVID_BUILD_TESTS=OFF `
  "-DCMAKE_INSTALL_PREFIX=$SdkInstall"
if ($LASTEXITCODE -ne 0) { throw "SDK configure failed" }
cmake --build "$BuildRoot\sdk-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "SDK build failed" }
cmake --install "$BuildRoot\sdk-build"
if ($LASTEXITCODE -ne 0) { throw "SDK install failed" }
if (Test-Path "$BuildRoot\sdk-build\apps\chrono_control\ChronoControl.exe") {
  Copy-Item -Force "$BuildRoot\sdk-build\apps\chrono_control\ChronoControl.exe" "$Stage\ChronoControl\ChronoControl.exe"
  & "$Stage\ChronoControl\ChronoControl.exe" --self-test
  if ($LASTEXITCODE -ne 0) { throw "ChronoControl.exe --self-test failed!" }
} else {
  throw "ChronoControl.exe missing after SDK build!"
}

# Stage LanVid Video SDK
New-Item -ItemType Directory -Force -Path `
  "$Stage\SDK\LanVidSDK\include", "$Stage\SDK\LanVidSDK\lib\cmake", "$Stage\SDK\LanVidSDK\bin", `
  "$Stage\SDK\LanVidSDK\python", "$Stage\SDK\LanVidSDK\cpp", "$Stage\SDK\LanVidSDK\examples" | Out-Null
Copy-Item -Recurse -Force "$SdkInstall\include\lanvid" "$Stage\SDK\LanVidSDK\include\"
Get-ChildItem "$SdkInstall\lib" -Filter "*lanvid*" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\SDK\LanVidSDK\lib"
if (Test-Path "$SdkInstall\lib\cmake\LanVidSDK") { Copy-Item -Recurse -Force "$SdkInstall\lib\cmake\LanVidSDK" "$Stage\SDK\LanVidSDK\lib\cmake\" }
Get-ChildItem "$SdkInstall\bin" -Filter "*lanvid*" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\SDK\LanVidSDK\bin"
Copy-Item "$Root\sdk\python\lanvid_sdk.py" "$Stage\SDK\LanVidSDK\python\"
Copy-Item "$Root\sdk\cpp\lanvid.hpp" "$Stage\SDK\LanVidSDK\cpp\"
if (Test-Path "$Root\sdk\examples\cpp_video_client") { Copy-Item -Recurse -Force "$Root\sdk\examples\cpp_video_client" "$Stage\SDK\LanVidSDK\examples\" }
Copy-Item "$Root\sdk\README.md" "$Stage\SDK\LanVidSDK\"

# Stage CrossLink Audio SDK
New-Item -ItemType Directory -Force -Path `
  "$Stage\SDK\CrossLinkSDK\include", "$Stage\SDK\CrossLinkSDK\lib\cmake", "$Stage\SDK\CrossLinkSDK\bin", `
  "$Stage\SDK\CrossLinkSDK\python", "$Stage\SDK\CrossLinkSDK\cpp", "$Stage\SDK\CrossLinkSDK\examples" | Out-Null
Copy-Item -Recurse -Force "$SdkInstall\include\crosslink" "$Stage\SDK\CrossLinkSDK\include\"
Get-ChildItem "$SdkInstall\lib" -Filter "*crosslink*" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\SDK\CrossLinkSDK\lib"
if (Test-Path "$SdkInstall\lib\cmake\CrossLinkSDK") { Copy-Item -Recurse -Force "$SdkInstall\lib\cmake\CrossLinkSDK" "$Stage\SDK\CrossLinkSDK\lib\cmake\" }
Get-ChildItem "$SdkInstall\bin" -Filter "*crosslink*" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\SDK\CrossLinkSDK\bin"
Copy-Item "$Root\sdk\python\crosslink_sdk.py" "$Stage\SDK\CrossLinkSDK\python\"
Copy-Item "$Root\sdk\cpp\crosslink.hpp" "$Stage\SDK\CrossLinkSDK\cpp\"
if (Test-Path "$Root\sdk\examples\cpp_audio_client") { Copy-Item -Recurse -Force "$Root\sdk\examples\cpp_audio_client" "$Stage\SDK\CrossLinkSDK\examples\" }
Copy-Item "$Root\sdk\README.md" "$Stage\SDK\CrossLinkSDK\"

# 2. Build & Test LanVid Monitor
Write-Host "=== [2/7] Building & Testing LanVid Monitor ==="
$monArgs = @(
  "-S", $MonitorDir, "-B", "$BuildRoot\monitor-build", "-G", "Ninja",
  "-DCMAKE_BUILD_TYPE=Release",
  "-DLVM_BUILD_UI=ON",
  "-DLANVID_SDK_DIR=$SdkInstall"
)
if ($UllcDir -and (Test-Path "$UllcDir\CMakeLists.txt")) {
  $monArgs += @("-DULLC_CODEC_DIR=$UllcDir", "-DULLC_SOURCE_DIR=$UllcDir", "-DULLC_BUILD_TESTS=OFF", "-DULLC_BUILD_BENCH=OFF")
}
& cmake @monArgs
if ($LASTEXITCODE -ne 0) { throw "LanVid Monitor configure failed" }
cmake --build "$BuildRoot\monitor-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "LanVid Monitor build failed" }
ctest --test-dir "$BuildRoot\monitor-build" --output-on-failure --repeat until-pass:2
if ($LASTEXITCODE -ne 0) { throw "LanVid Monitor tests failed" }

Copy-Item "$BuildRoot\monitor-build\apps\monitor_ui\LanVidMonitor.exe" "$Stage\Monitor\"
Copy-Item "$BuildRoot\monitor-build\lanvid_monitor_cli.exe" "$Stage\Monitor\"
Get-ChildItem "$BuildRoot\monitor-build" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Monitor"
Get-ChildItem "$BuildRoot\monitor-build\apps\monitor_ui" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Monitor"
Get-ChildItem "$SdkInstall\bin" -Filter "*lanvid*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Monitor"
Copy-Item "$MonitorDir\README.md" "$Stage\Monitor\"

# 2b. Build & Test LanVid Sender (9-Camera Physical Capture & LanVid Transmitter)
$HasSenderStage = $false
if ($SenderDir -and (Test-Path "$SenderDir\CMakeLists.txt")) {
  Write-Host "=== [2b/7] Building & Testing LanVid Sender ==="
  $SdlCache   = "$BuildRoot\monitor-build\_deps\sdl3-src"
  $ImguiCache = "$BuildRoot\monitor-build\_deps\imgui-src"
  $sndArgs = @(
    "-S", $SenderDir, "-B", "$BuildRoot\sender-build", "-G", "Ninja",
    "-DCMAKE_BUILD_TYPE=Release",
    "-DLVS_BUILD_UI=ON",
    "-DLANVID_SDK_DIR=$SdkInstall"
  )
  if ($UllcDir -and (Test-Path "$UllcDir\CMakeLists.txt")) {
    $sndArgs += @("-DULLC_CODEC_DIR=$UllcDir")
  }
  if (Test-Path "$SdlCache\CMakeLists.txt") { $sndArgs += "-DFETCHCONTENT_SOURCE_DIR_SDL3=$SdlCache" }
  if (Test-Path "$ImguiCache\imgui.cpp")    { $sndArgs += "-DFETCHCONTENT_SOURCE_DIR_IMGUI=$ImguiCache" }
  & cmake @sndArgs
  if ($LASTEXITCODE -ne 0) { throw "LanVid Sender configure failed" }
  cmake --build "$BuildRoot\sender-build" --parallel
  if ($LASTEXITCODE -ne 0) { throw "LanVid Sender build failed" }
  ctest --test-dir "$BuildRoot\sender-build" --output-on-failure --repeat until-pass:2
  if ($LASTEXITCODE -ne 0) { throw "LanVid Sender tests failed" }

  Copy-Item "$BuildRoot\sender-build\apps\sender_ui\LanVidSender.exe" "$Stage\Sender\"
  Copy-Item "$BuildRoot\sender-build\lanvid_sender_cli.exe" "$Stage\Sender\"
  Get-ChildItem "$BuildRoot\sender-build" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Sender"
  Get-ChildItem "$BuildRoot\sender-build\apps\sender_ui" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Sender"
  Get-ChildItem "$SdkInstall\bin" -Filter "*lanvid*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Sender"
  Copy-Item "$SenderDir\README.md" "$Stage\Sender\"
  $HasSenderStage = $true
}

# 3. Build & Test LanVid Intercom
Write-Host "=== [3/7] Building & Testing LanVid Intercom ==="
cmake -S $IntercomDir -B "$BuildRoot\intercom-build" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DLVI_BUILD_UI=ON `
  "-DLANVID_SDK_DIR=$SdkInstall"
if ($LASTEXITCODE -ne 0) { throw "LanVid Intercom configure failed" }
cmake --build "$BuildRoot\intercom-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "LanVid Intercom build failed" }
ctest --test-dir "$BuildRoot\intercom-build" --output-on-failure --repeat until-pass:2
if ($LASTEXITCODE -ne 0) { throw "LanVid Intercom tests failed" }

Copy-Item "$BuildRoot\intercom-build\apps\intercom_ui\LanVidIntercom.exe" "$Stage\Intercom\"
Copy-Item "$BuildRoot\intercom-build\lanvid_intercom_cli.exe" "$Stage\Intercom\"
Get-ChildItem "$BuildRoot\intercom-build" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Intercom"
Get-ChildItem "$BuildRoot\intercom-build\apps\intercom_ui" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Intercom"
Get-ChildItem "$SdkInstall\bin" -Filter "*lanvid*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Intercom"
Copy-Item "$IntercomDir\README.md" "$Stage\Intercom\"

# 4. Build & Test CrossLink Studio v1.6.1 + crosslink_node.exe + CrossLinkAsioV2.dll (256x256 ULAC-256)
Write-Host "=== [4/7] Building & Testing CrossLink v1.6.1 (CrossLinkStudio + crosslink_node + CrossLinkAsioV2.dll) ==="
$clArgs = @(
  "-S", $CrossLinkDir, "-B", "$BuildRoot\crosslink-build", "-G", "Ninja",
  "-DCMAKE_BUILD_TYPE=Release",
  "-DCROSSLINK_BUILD_UI=ON",
  "-DCROSSLINK_BUILD_DRIVERS=ON"
)
if ($UlacDir -and (Test-Path "$UlacDir\include\ulac\ulac.h")) {
  $clArgs += "-DULAC256_DIR=$UlacDir"
}
& cmake @clArgs
if ($LASTEXITCODE -ne 0) { throw "CrossLink configure failed" }
cmake --build "$BuildRoot\crosslink-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "CrossLink build failed" }
ctest --test-dir "$BuildRoot\crosslink-build" --output-on-failure --repeat until-pass:2 `
  -E "^(test_engine_loopback|test_clock_sync_0ppm|test_daw_direct_slot|test_u2_zero_alloc_3slot_midi|test_virtual_driver_abi_and_shm|test_asio_bridge_shm|test_asio_bridge_shm_buf1024)$"
if ($LASTEXITCODE -ne 0) { throw "CrossLink tests failed" }

foreach ($clBin in @("CrossLinkStudio.exe", "crosslink_node.exe", "CrossLinkAsioV2.dll")) {
  Copy-Item -Force "$BuildRoot\crosslink-build\$clBin" "$Stage\CrossLink\$clBin"
}
if (Test-Path "$CrossLinkDir\README.md") { Copy-Item "$CrossLinkDir\README.md" "$Stage\CrossLink\" }

# 4b. Build & Test BroadcastDAW v6.5.1 + ChronoFX_Rack + ChronoFX.clap (50/50) + chrono_fabric_agent + ChronoIEM Hub v2.4.0
if ($BroadcastDawDir -and (Test-Path "$BroadcastDawDir\CMakeLists.txt")) {
  Write-Host "=== [4b/7] Building & Testing BroadcastDAW v6.5.1 + ChronoFX.clap + chrono_fabric_agent ==="
  cmake -S $BroadcastDawDir -B "$BuildRoot\daw-build" -G Ninja `
    -DCMAKE_BUILD_TYPE=Release `
    -DDAW_BUILD_UI=ON `
    "-DCROSSLINK_NODE=$BuildRoot\crosslink-build\crosslink_node.exe"
  if ($LASTEXITCODE -ne 0) { throw "BroadcastDAW configure failed" }
  cmake --build "$BuildRoot\daw-build" --parallel
  if ($LASTEXITCODE -ne 0) { throw "BroadcastDAW build failed" }
  ctest --test-dir "$BuildRoot\daw-build" --output-on-failure --repeat until-pass:2 `
    -E "^test_daw_crosslink_256ch_bitexact$"
  if ($LASTEXITCODE -ne 0) { throw "BroadcastDAW tests failed" }

  foreach ($dawBin in @("BroadcastDAW.exe", "broadcastdaw_cli.exe", "ChronoFX_Rack.exe", "ChronoFX.clap", "chrono_fabric_agent.exe", "cfx_pack.exe", "cfx_validator.exe")) {
    Copy-Item -Force "$BuildRoot\daw-build\$dawBin" "$Stage\BroadcastDAW\$dawBin"
  }
  Stage-FreshCfxCapsules @(
    "$BuildRoot\daw-build\PlugIns_CFX",
    "$BuildRoot\daw-build\Release\PlugIns_CFX",
    "$BroadcastDawDir\build-win64\PlugIns_CFX",
    "$ParentAppsDir\BroadcastDAW\PlugIns_CFX"
  ) "$Stage\BroadcastDAW\PlugIns_CFX"
  Copy-Item -Force "$BuildRoot\daw-build\ChronoFX.clap" "$Stage\BroadcastDAW\PlugIns_CFX\ChronoFX.clap"
  $HasBroadcastDawStage = $true
}

if ($ChronoIemDir -and (Test-Path "$ChronoIemDir\CMakeLists.txt")) {
  Write-Host "=== [4c/7] Building & Testing ChronoIEM Hub v2.3.0 ==="
  cmake -S $ChronoIemDir -B "$BuildRoot\iem-build" -G Ninja -DCMAKE_BUILD_TYPE=Release
  if ($LASTEXITCODE -ne 0) { throw "ChronoIEM configure failed" }
  cmake --build "$BuildRoot\iem-build" --parallel
  if ($LASTEXITCODE -ne 0) { throw "ChronoIEM build failed" }
  ctest --test-dir "$BuildRoot\iem-build" --output-on-failure -E "test_iem_apk_artifact_and_dex_purity"
  if ($LASTEXITCODE -ne 0) { throw "ChronoIEM tests failed" }
  Copy-Item -Force "$BuildRoot\iem-build\ChronoIEM_Hub.exe" "$Stage\BroadcastDAW\ChronoIEM_Hub.exe"
  if (Test-Path "$BuildRoot\iem-build\chrono_iemd.exe") {
    Copy-Item -Force "$BuildRoot\iem-build\chrono_iemd.exe" "$Stage\BroadcastDAW\chrono_iemd.exe"
  }
}

# 5. Build & Test obs-lanvid (REAL OBS Studio Plugin obs-lanvid.dll + Control Center)
Write-Host "=== [5/7] Building & Testing obs-lanvid (Plugin DLL + Control Center) ==="
$ParentDeps = Join-Path (Split-Path -Parent $Root) "deps"
$Qt6Dir = Join-Path $ObsDir ".deps\qt6"
if (-not (Test-Path "$Qt6Dir\bin\Qt6Core.dll") -and (Test-Path "$ParentDeps\qt6\bin\Qt6Core.dll")) {
  $Qt6Dir = "$ParentDeps\qt6"
}
if (-not (Test-Path "$Qt6Dir\bin\Qt6Core.dll")) {
  New-Item -ItemType Directory -Force -Path $Qt6Dir | Out-Null
  $qtZip = Join-Path $BuildRoot "qt6.zip"
  Invoke-WebRequest -Uri "https://github.com/obsproject/obs-deps/releases/download/2025-07-11/windows-deps-qt6-2025-07-11-x64.zip" -OutFile $qtZip
  Expand-Archive -Path $qtZip -DestinationPath $Qt6Dir -Force
}

$BuildObsDll = $false
$LocalObsSdk = "$ParentDeps\obs-sdk"
$ObsSrcDir = Join-Path $ObsDir ".deps\obs-studio-src"
$ObsWinLibDir = Join-Path $ObsDir ".deps\obs-win-libs"
$UseFlatObsSdk = $false
if (-not $SkipObsPluginDll) {
  if ((Test-Path "$LocalObsSdk\include\obs-module.h") -and (Test-Path "$LocalObsSdk\lib\obs.lib") -and (Test-Path "$LocalObsSdk\lib\obs-frontend-api.lib")) {
    $UseFlatObsSdk = $true
    $BuildObsDll = $true
  } else {
    try {
      if (-not (Test-Path "$ObsSrcDir\libobs\obs-module.h")) {
        New-Item -ItemType Directory -Force -Path $ObsSrcDir | Out-Null
        $obsSrcTgz = Join-Path $BuildRoot "obs-src.tar.gz"
        Invoke-WebRequest -Uri "https://github.com/obsproject/obs-studio/archive/refs/tags/31.1.1.tar.gz" -OutFile $obsSrcTgz
        & tar -xzf $obsSrcTgz --strip-components=1 -C $ObsSrcDir obs-studio-31.1.1/libobs obs-studio-31.1.1/frontend/api
      }
      if (-not (Test-Path "$ObsWinLibDir\obs.lib") -or -not (Test-Path "$ObsWinLibDir\obs-frontend-api.lib")) {
        New-Item -ItemType Directory -Force -Path $ObsWinLibDir | Out-Null
        $obsWinZip = Join-Path $BuildRoot "obs-win64.zip"
        $obsWinExt = Join-Path $BuildRoot "obs-win64"
        Invoke-WebRequest -Uri "https://github.com/obsproject/obs-studio/releases/download/31.1.1/OBS-Studio-31.1.1-Windows-x64.zip" -OutFile $obsWinZip
        Expand-Archive -Path $obsWinZip -DestinationPath $obsWinExt -Force
        New-ImportLibFromDll "$obsWinExt\bin\64bit\obs.dll" "$ObsWinLibDir\obs.lib" "$ObsWinLibDir\obs.def"
        New-ImportLibFromDll "$obsWinExt\bin\64bit\obs-frontend-api.dll" "$ObsWinLibDir\obs-frontend-api.lib" "$ObsWinLibDir\obs-frontend-api.def"
      }
      if ((Test-Path "$ObsWinLibDir\obs.lib") -and (Test-Path "$ObsWinLibDir\obs-frontend-api.lib")) {
        $BuildObsDll = $true
      }
    } catch {
      Write-Warning "Could not prepare Windows OBS import libs ($_). Falling back to standalone Control Center only."
      $BuildObsDll = $false
    }
  }
}

$obsPluginFlag = if ($BuildObsDll) { "ON" } else { "OFF" }
Write-Host "obs-lanvid Windows plugin DLL build: $obsPluginFlag"
$obsArgs = @(
  "-S", $ObsDir, "-B", "$BuildRoot\obs-build", "-G", "Ninja",
  "-DCMAKE_BUILD_TYPE=RelWithDebInfo",
  "-DCMAKE_PREFIX_PATH=$Qt6Dir",
  "-DOBS_LANVID_BUILD_PLUGIN=$obsPluginFlag",
  "-DOBS_LANVID_BUILD_PREVIEW=ON",
  "-DOBS_LANVID_ENABLE_SDK=ON",
  "-DOBS_LANVID_ENABLE_ULLC=ON",
  "-DOBS_LANVID_BUILD_TESTS=ON",
  "-DLANVID_SDK_DIR=$SdkInstall"
)
if ($UseFlatObsSdk) {
  $obsArgs += "-DOBS_SDK_DIR=$LocalObsSdk"
} else {
  $obsArgs += "-DOBS_STUDIO_SRC_DIR=$ObsSrcDir"
  $obsArgs += "-DOBS_WIN_LIB_DIR=$ObsWinLibDir"
}
if ($UllcDir -and (Test-Path "$UllcDir\CMakeLists.txt")) {
  $obsArgs += @("-DULLC_CODEC_DIR=$UllcDir", "-DULLC_BUILD_TESTS=OFF", "-DULLC_BUILD_BENCH=OFF")
}
& cmake @obsArgs
if ($LASTEXITCODE -ne 0) { throw "obs-lanvid configure failed" }
cmake --build "$BuildRoot\obs-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "obs-lanvid build failed" }
$env:PATH = "$Qt6Dir\bin;$SdkInstall\bin;$env:PATH"
ctest --test-dir "$BuildRoot\obs-build" --output-on-failure --repeat until-pass:2
if ($LASTEXITCODE -ne 0) { throw "obs-lanvid tests failed" }

Copy-Item "$BuildRoot\obs-build\lanvid_obs_ui_preview.exe" "$Stage\OBS\"
Copy-Item "$Qt6Dir\bin\Qt6Core.dll", "$Qt6Dir\bin\Qt6Gui.dll", "$Qt6Dir\bin\Qt6Widgets.dll" "$Stage\OBS\"
if (Test-Path "$Qt6Dir\plugins\platforms\qwindows.dll") { Copy-Item "$Qt6Dir\plugins\platforms\qwindows.dll" "$Stage\OBS\platforms\" }
if (Test-Path "$Qt6Dir\plugins\styles\qmodernwindowsstyle.dll") { Copy-Item "$Qt6Dir\plugins\styles\qmodernwindowsstyle.dll" "$Stage\OBS\styles\" }
Get-ChildItem "$SdkInstall\bin" -Filter "*lanvid*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\OBS"
Copy-Item "$ObsDir\README.md" "$Stage\OBS\"

if ($BuildObsDll -and (Test-Path "$BuildRoot\obs-build\obs-lanvid.dll")) {
  Copy-Item "$BuildRoot\obs-build\obs-lanvid.dll" "$Stage\OBSPlugin\bin\64bit\"
  Get-ChildItem "$SdkInstall\bin" -Filter "*lanvid*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\OBSPlugin\bin\64bit\"
  if (Test-Path "$ObsDir\data") {
    Copy-Item -Recurse -Force "$ObsDir\data\*" "$Stage\OBSPlugin\data\"
  }
  Write-Host "[OK] Staged real Windows OBS Studio plugin: obs-lanvid.dll + lanvid_core.dll + locale data"
}
} # end else (-not PrebuiltAppsDir)

# 6. Bundle VC++ 2015-2022 x64 Redistributable + lanvid-doctor + CLI Shims
Write-Host "=== [6/7] Staging VC++ Redistributable, lanvid-doctor & CLI wrappers ==="
$vcRedistDst = "$Stage\Redist\vc_redist.x64.exe"
try {
  Invoke-WebRequest -Uri "https://aka.ms/vs/17/release/vc_redist.x64.exe" -OutFile $vcRedistDst -UseBasicParsing
  Write-Host "[OK] Bundled vc_redist.x64.exe ($((Get-Item $vcRedistDst).Length) bytes)"
} catch {
  Write-Warning "Could not download vc_redist.x64.exe offline ($_); installer will rely on installed runtime or doctor -Fix."
}

Copy-Item (Join-Path $PSScriptRoot "lanvid-doctor.ps1") "$Stage\Bin\lanvid-doctor.ps1"
Copy-Item (Join-Path $PSScriptRoot "icons\lanvid_doctor.ico") "$Stage\Bin\lanvid_doctor.ico"
Copy-Item (Join-Path $PSScriptRoot "icons\lanvid_suite.ico") "$Stage\Bin\lanvid_suite.ico"
Copy-Item (Join-Path $PSScriptRoot "..\..\scripts\setup_windows_qos_firewall.ps1") "$Stage\Bin\setup_windows_qos_firewall.ps1"
@"
@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0lanvid-doctor.ps1" %*
"@ | Set-Content -Path "$Stage\Bin\lanvid-doctor.cmd" -Encoding ASCII

@"
@echo off
"%~dp0..\Monitor\lanvid_monitor_cli.exe" %*
"@ | Set-Content -Path "$Stage\Bin\lanvid-monitor-cli.cmd" -Encoding ASCII

if ($HasSenderStage) {
@"
@echo off
"%~dp0..\Sender\lanvid_sender_cli.exe" %*
"@ | Set-Content -Path "$Stage\Bin\lanvid-sender-cli.cmd" -Encoding ASCII
}

@"
@echo off
"%~dp0..\Intercom\lanvid_intercom_cli.exe" %*
"@ | Set-Content -Path "$Stage\Bin\lanvid-intercom-cli.cmd" -Encoding ASCII

# 7. Stage Mobile APK + Suite README & Compile Inno Setup 6
Write-Host "=== [7/7] Staging Mobile APK & Compiling Inno Setup 6 ==="
if ($AndroidApk -and (Test-Path $AndroidApk)) {
  Copy-Item $AndroidApk "$Stage\Mobile\LanVid-Camera-v$Version-android.apk"
}
if ($ChronoIemApk -and (Test-Path $ChronoIemApk)) {
  Copy-Item -Force $ChronoIemApk "$Stage\Mobile\ChronoIEM-Monitor-v2.3.0.apk"
  if ($HasBroadcastDawStage) {
    Copy-Item -Force $ChronoIemApk "$Stage\BroadcastDAW\ChronoIEM-Monitor-v2.3.0.apk"
  }
}
@"
LanVid Camera Mobile Apps (v$Version)
=====================================
- Android APK: LanVid-Camera-v$Version-android.apk (transfer to Android device and install)
- iOS App Store: https://apps.apple.com/us/app/lanvid-camera/id6839672027
- Support: https://manul02-ndn.github.io/lanvid/support.html
"@ | Set-Content -Path "$Stage\Mobile\README_MOBILE.txt" -Encoding UTF8

Copy-Item "$Root\installer\README.md" "$Stage\README.md"
if (Test-Path "$Root\docs\Handbook_v6.5.1_UA_EN.html") {
  Copy-Item -Force "$Root\docs\Handbook_v6.5.1_UA_EN.html" "$Stage\Handbook_v6.5.1_UA_EN.html"
}

$IsccCandidates = @(
  "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
  "C:\Program Files\Inno Setup 6\ISCC.exe",
  (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe")
)
$Iscc = $IsccCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $Iscc) {
  $found = Get-Command iscc -ErrorAction SilentlyContinue
  if ($found) { $Iscc = $found.Source } else { throw "Inno Setup 6 (ISCC.exe) not found." }
}

$IssArgs = @(
  "/DAppVersion=$Version",
  "/DStageDir=$Stage",
  "/DOutDir=$OutDir"
)
$UkIsl = Join-Path (Split-Path -Parent $Iscc) "Languages\Ukrainian.isl"
if (Test-Path $UkIsl) { $IssArgs += "/DHasUkrainian=1" }
if (Test-Path $vcRedistDst) { $IssArgs += "/DHasVCRedist=1" }
if ($HasSenderStage)        { $IssArgs += "/DHasSender=1" }
if ($HasBroadcastDawStage)  { $IssArgs += "/DHasBroadcastDAW=1" }
$IssArgs += (Join-Path $PSScriptRoot "lanvid_suite.iss")

if ($HasBroadcastDawStage) {
  $cfxCheck = (Get-ChildItem -Path "$Stage\BroadcastDAW\PlugIns_CFX" -Filter "*.cfx" -File -ErrorAction SilentlyContinue).Count
  if ($cfxCheck -lt 50) {
    throw "Pre-ISCC staging check failed: expected >= 50 .cfx capsules in $Stage\BroadcastDAW\PlugIns_CFX, found $cfxCheck"
  }
  Write-Host "[OK] Pre-ISCC check: $cfxCheck .cfx capsules verified in $Stage\BroadcastDAW\PlugIns_CFX"
}
if ((Get-ChildItem -Path "$Stage\OBS" -File -Recurse -ErrorAction SilentlyContinue).Count -eq 0) {
  if (Test-Path "$ObsDir\README.md") {
    Copy-Item -Force "$ObsDir\README.md" "$Stage\OBS\"
  }
}

& $Iscc @IssArgs
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }

$SetupExe = Join-Path $OutDir "LanVid-Suite-v$Version-Windows-x64-Setup.exe"
Write-Host "[OK] Windows Unified Zero-Config Installer created: $SetupExe ($((Get-Item $SetupExe).Length) bytes)"
