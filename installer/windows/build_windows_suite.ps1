<#
.SYNOPSIS
  LanVid Suite Unified Windows x64 Installer Builder (Inno Setup 6).
  Compiles LanVid Video SDK, LanVid Monitor, LanVid Intercom, obs-lanvid, and bundles
  LanVid Camera Android APK into a single LanVid-Suite-v<VER>-Windows-x64-Setup.exe
  with Automatic Full Install and Manual Component Selection modes.
#>
param(
  [string]$MonitorDir = "",
  [string]$IntercomDir = "",
  [string]$ObsDir = "",
  [string]$AndroidApk = "",
  [string]$OutDir = "",
  [string]$Version = ""
)

$ErrorActionPreference = "Stop"

$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Version) {
  $cm = Get-Content (Join-Path $Root "CMakeLists.txt") -Raw
  if ($cm -match 'project\(lanvid VERSION ([0-9.]+)') { $Version = $Matches[1] } else { $Version = "3.1.0" }
}
if (-not $OutDir)      { $OutDir = Join-Path $Root "dist\suite" }
if (-not $MonitorDir)  { $MonitorDir = Join-Path (Split-Path -Parent $Root) "LanVid-Monitor" }
if (-not $IntercomDir) { $IntercomDir = Join-Path (Split-Path -Parent $Root) "LanVid-Intercom" }
if (-not $ObsDir)      { $ObsDir = Join-Path (Split-Path -Parent $Root) "obs-lanvid" }

foreach ($d in @($MonitorDir, $IntercomDir, $ObsDir)) {
  if (-not (Test-Path $d)) { throw "Required repository directory not found: $d" }
}

$BuildRoot = Join-Path $Root "build-suite-windows"
$Stage = Join-Path $BuildRoot "stage"
$SdkInstall = Join-Path $BuildRoot "sdk-install"
Remove-Item -Recurse -Force $BuildRoot -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $Stage, $OutDir, "$Stage\Monitor", "$Stage\Intercom", "$Stage\OBS", "$Stage\OBS\platforms", "$Stage\SDK", "$Stage\Mobile" | Out-Null

Write-Host "================================================================"
Write-Host "  Building LanVid Suite v$Version Unified Windows Installer"
Write-Host "================================================================"

# 1. Build & Install LanVid Video SDK
Write-Host "=== [1/5] Building LanVid Video SDK v$Version ==="
cmake -S $Root -B "$BuildRoot\sdk-build" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DLANVID_SDK_COMPONENTS=VIDEO `
  -DLANVID_SDK_CORE_ONLY=ON `
  -DLANVID_BUILD_SHARED=ON `
  -DLANVID_BUILD_TESTS=OFF `
  "-DCMAKE_INSTALL_PREFIX=$SdkInstall"
if ($LASTEXITCODE -ne 0) { throw "SDK configure failed" }
cmake --build "$BuildRoot\sdk-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "SDK build failed" }
cmake --install "$BuildRoot\sdk-build"
if ($LASTEXITCODE -ne 0) { throw "SDK install failed" }

# Stage SDK bundle (include, lib, bin, cmake, python, cpp, examples, README)
Copy-Item -Recurse -Force "$SdkInstall\*" "$Stage\SDK\"
New-Item -ItemType Directory -Force -Path "$Stage\SDK\python", "$Stage\SDK\cpp", "$Stage\SDK\examples" | Out-Null
Copy-Item "$Root\sdk\python\lanvid_sdk.py" "$Stage\SDK\python\"
Copy-Item "$Root\sdk\cpp\lanvid.hpp" "$Stage\SDK\cpp\"
if (Test-Path "$Root\sdk\examples\cpp_video_client") {
  Copy-Item -Recurse -Force "$Root\sdk\examples\cpp_video_client" "$Stage\SDK\examples\"
}
Copy-Item "$Root\sdk\README.md" "$Stage\SDK\"

# 2. Build & Test LanVid Monitor
Write-Host "=== [2/5] Building & Testing LanVid Monitor ==="
cmake -S $MonitorDir -B "$BuildRoot\monitor-build" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DLVM_BUILD_UI=ON `
  "-DLANVID_SDK_DIR=$SdkInstall"
if ($LASTEXITCODE -ne 0) { throw "LanVid Monitor configure failed" }
cmake --build "$BuildRoot\monitor-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "LanVid Monitor build failed" }
ctest --test-dir "$BuildRoot\monitor-build" --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "LanVid Monitor tests failed" }

Copy-Item "$BuildRoot\monitor-build\apps\monitor_ui\LanVidMonitor.exe" "$Stage\Monitor\"
Copy-Item "$BuildRoot\monitor-build\lanvid_monitor_cli.exe" "$Stage\Monitor\"
Get-ChildItem "$BuildRoot\monitor-build" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Monitor"
Get-ChildItem "$BuildRoot\monitor-build\apps\monitor_ui" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Monitor"
Get-ChildItem "$SdkInstall\bin" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Monitor"
Copy-Item "$MonitorDir\README.md" "$Stage\Monitor\"

# 3. Build & Test LanVid Intercom
Write-Host "=== [3/5] Building & Testing LanVid Intercom ==="
cmake -S $IntercomDir -B "$BuildRoot\intercom-build" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DLVI_BUILD_UI=ON `
  "-DLANVID_SDK_DIR=$SdkInstall"
if ($LASTEXITCODE -ne 0) { throw "LanVid Intercom configure failed" }
cmake --build "$BuildRoot\intercom-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "LanVid Intercom build failed" }
ctest --test-dir "$BuildRoot\intercom-build" --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "LanVid Intercom tests failed" }

Copy-Item "$BuildRoot\intercom-build\apps\intercom_ui\LanVidIntercom.exe" "$Stage\Intercom\"
Copy-Item "$BuildRoot\intercom-build\lanvid_intercom_cli.exe" "$Stage\Intercom\"
Get-ChildItem "$BuildRoot\intercom-build" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Intercom"
Get-ChildItem "$BuildRoot\intercom-build\apps\intercom_ui" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Intercom"
Get-ChildItem "$SdkInstall\bin" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\Intercom"
Copy-Item "$IntercomDir\README.md" "$Stage\Intercom\"

# 4. Build & Test obs-lanvid Control Center (with live LanVid SDK)
Write-Host "=== [4/5] Building & Testing obs-lanvid Control Center ==="
$Qt6Dir = Join-Path $ObsDir ".deps\qt6"
if (-not (Test-Path "$Qt6Dir\bin\Qt6Core.dll")) {
  New-Item -ItemType Directory -Force -Path $Qt6Dir | Out-Null
  $qtZip = Join-Path $BuildRoot "qt6.zip"
  Invoke-WebRequest -Uri "https://github.com/obsproject/obs-deps/releases/download/2025-07-11/windows-deps-qt6-2025-07-11-x64.zip" -OutFile $qtZip
  Expand-Archive -Path $qtZip -DestinationPath $Qt6Dir -Force
}

cmake -S $ObsDir -B "$BuildRoot\obs-build" -G Ninja `
  -DCMAKE_BUILD_TYPE=RelWithDebInfo `
  "-DCMAKE_PREFIX_PATH=$Qt6Dir" `
  -DOBS_LANVID_BUILD_PLUGIN=OFF `
  -DOBS_LANVID_BUILD_PREVIEW=ON `
  -DOBS_LANVID_ENABLE_SDK=ON `
  -DOBS_LANVID_BUILD_TESTS=ON `
  "-DLANVID_SDK_DIR=$SdkInstall"
if ($LASTEXITCODE -ne 0) { throw "obs-lanvid configure failed" }
cmake --build "$BuildRoot\obs-build" --parallel
if ($LASTEXITCODE -ne 0) { throw "obs-lanvid build failed" }
$env:PATH = "$Qt6Dir\bin;$SdkInstall\bin;$env:PATH"
ctest --test-dir "$BuildRoot\obs-build" --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "obs-lanvid tests failed" }

Copy-Item "$BuildRoot\obs-build\lanvid_obs_ui_preview.exe" "$Stage\OBS\"
Copy-Item "$Qt6Dir\bin\Qt6Core.dll", "$Qt6Dir\bin\Qt6Gui.dll", "$Qt6Dir\bin\Qt6Widgets.dll" "$Stage\OBS\"
if (Test-Path "$Qt6Dir\plugins\platforms\qwindows.dll") {
  Copy-Item "$Qt6Dir\plugins\platforms\qwindows.dll" "$Stage\OBS\platforms\"
}
Get-ChildItem "$SdkInstall\bin" -Filter "*.dll" -ErrorAction SilentlyContinue | Copy-Item -Destination "$Stage\OBS"
Copy-Item "$ObsDir\README.md" "$Stage\OBS\"

# 5. Stage Mobile APK + Suite README & Compile Inno Setup 6
Write-Host "=== [5/5] Staging Mobile APK & Compiling Inno Setup 6 ==="
if ($AndroidApk -and (Test-Path $AndroidApk)) {
  Copy-Item $AndroidApk "$Stage\Mobile\LanVid-Camera-v$Version-android.apk"
}
@"
LanVid Camera Mobile Apps (v$Version)
=====================================
- Android APK: LanVid-Camera-v$Version-android.apk (transfer to Android device and install)
- iOS App Store: https://apps.apple.com/us/app/lanvid-camera/id6839672027
- Support: https://manul02-ndn.github.io/lanvid/support.html
"@ | Set-Content -Path "$Stage\Mobile\README_MOBILE.txt" -Encoding UTF8

Copy-Item "$Root\installer\README.md" "$Stage\README.md"

$Iscc = "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if (-not (Test-Path $Iscc)) {
  $found = Get-Command iscc -ErrorAction SilentlyContinue
  if ($found) { $Iscc = $found.Source } else { throw "Inno Setup 6 (ISCC.exe) not found." }
}

$IssArgs = @(
  "/DAppVersion=$Version",
  "/DStageDir=$Stage",
  "/DOutDir=$OutDir"
)
$UkIsl = Join-Path (Split-Path -Parent $Iscc) "Languages\Ukrainian.isl"
if (Test-Path $UkIsl) {
  $IssArgs += "/DHasUkrainian=1"
}
$IssArgs += (Join-Path $PSScriptRoot "lanvid_suite.iss")

& $Iscc @IssArgs
if ($LASTEXITCODE -ne 0) { throw "ISCC failed with exit code $LASTEXITCODE" }

$SetupExe = Join-Path $OutDir "LanVid-Suite-v$Version-Windows-x64-Setup.exe"
Write-Host "[OK] Windows Unified Installer created: $SetupExe ($((Get-Item $SetupExe).Length) bytes)"
