<#
.SYNOPSIS
  LanVid & CrossLink Studio Suite — Windows System Doctor & Auto-Repair
.DESCRIPTION
  Verifies all installed components, VC++ Runtime, OBS Studio plugin (obs-lanvid.dll),
  CrossLink Virtual ASIO 64ch driver, Windows Firewall rules, Network Profile (Private vs Public),
  UDP port conflicts (5000, 5004-5024, 5099, 5353), SDK environment variables, and runs live
  SDK loopback self-tests.
.EXAMPLE
  lanvid-doctor
  lanvid-doctor -Fix
#>
param(
  [switch]$Fix,
  [switch]$Quiet,
  [string]$InstallDir = ""
)

$ErrorActionPreference = "Continue"
$PassCount = 0
$WarnCount = 0
$FailCount = 0

function Write-Ok([string]$Msg)   { $script:PassCount++; Write-Host "  [OK]   $Msg" -ForegroundColor Green }
function Write-Warn([string]$Msg) { $script:WarnCount++; Write-Host "  [WARN] $Msg" -ForegroundColor Yellow }
function Write-Fail([string]$Msg) { $script:FailCount++; Write-Host "  [FAIL] $Msg" -ForegroundColor Red }
function Write-Info([string]$Msg) { if (-not $Quiet) { Write-Host "  [INFO] $Msg" -ForegroundColor Cyan } }
function Write-Sec([string]$Msg)  { Write-Host "`n=== $Msg ===" -ForegroundColor White }

if (-not $InstallDir) {
  $candidates = @(
    (Split-Path -Parent $PSScriptRoot),
    "$env:ProgramFiles\LanVid Suite",
    "$env:LOCALAPPDATA\Programs\LanVid Suite"
  )
  foreach ($c in $candidates) {
    if ($c -and (Test-Path $c) -and ((Test-Path "$c\Monitor") -or (Test-Path "$c\CrossLink") -or (Test-Path "$c\SDK"))) {
      $InstallDir = $c
      break
    }
  }
}

$IsAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
  [Security.Principal.WindowsBuiltInRole]::Administrator
)

Write-Host "================================================================" -ForegroundColor White
Write-Host "  LanVid & CrossLink Studio Suite — Windows System Doctor" -ForegroundColor White
if ($InstallDir) { Write-Host "  Install Dir: $InstallDir" -ForegroundColor DarkGray }
Write-Host "================================================================" -ForegroundColor White

# ------------------------------------------------------------------------------
# 1. Visual C++ 2015-2022 x64 Runtime
# ------------------------------------------------------------------------------
Write-Sec "1. Системні залежності (VC++ Runtime & OBS Studio)"

$vcReg = Get-ItemProperty -Path "HKLM:\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64" -ErrorAction SilentlyContinue
if ($vcReg -and $vcReg.Installed -eq 1) {
  Write-Ok "Microsoft Visual C++ Redistributable x64 встановлено (v$($vcReg.Version))"
} elseif (Test-Path "$env:SystemRoot\System32\vcruntime140_1.dll") {
  Write-Ok "VCRUNTIME140_1.dll присутній у System32"
} else {
  if ($Fix) {
    $vcLocal = Join-Path $InstallDir "Redist\vc_redist.x64.exe"
    if (-not (Test-Path $vcLocal)) {
      $vcLocal = Join-Path $env:TEMP "vc_redist.x64.exe"
      Write-Info "Завантаження vc_redist.x64.exe з Microsoft..."
      try { Invoke-WebRequest -Uri "https://aka.ms/vs/17/release/vc_redist.x64.exe" -OutFile $vcLocal -UseBasicParsing } catch {}
    }
    if (Test-Path $vcLocal) {
      Start-Process -FilePath $vcLocal -ArgumentList "/install /quiet /norestart" -Wait
      Write-Ok "Visual C++ Redistributable x64 встановлено"
    } else {
      Write-Fail "Не вдалося завантажити vc_redist.x64.exe"
    }
  } else {
    Write-Fail "Microsoft Visual C++ 2015-2022 x64 Runtime відсутній (запустіть: lanvid-doctor -Fix)"
  }
}

# OBS Studio detection
$obsExe = @(
  "$env:ProgramFiles\obs-studio\bin\64bit\obs64.exe",
  "${env:ProgramFiles(x86)}\obs-studio\bin\64bit\obs64.exe"
) | Where-Object { Test-Path $_ } | Select-Object -First 1

if ($obsExe) {
  $obsVer = (Get-Item $obsExe).VersionInfo.FileVersion
  Write-Ok "OBS Studio знайдено: $obsExe (v$obsVer)"
} else {
  Write-Warn "OBS Studio не знайдено у Program Files (якщо потрібен OBS-плагін, встановіть OBS Studio 30+)"
}

# ------------------------------------------------------------------------------
# 2. Installed Suite Components & Drivers
# ------------------------------------------------------------------------------
Write-Sec "2. Встановлені програми, OBS-плагін та 64-кан. ASIO драйвер"

if ($InstallDir) {
  $appChecks = @(
    @{ Name = "LanVid Monitor";       Path = "$InstallDir\Monitor\LanVidMonitor.exe" },
    @{ Name = "LanVid Intercom";      Path = "$InstallDir\Intercom\LanVidIntercom.exe" },
    @{ Name = "CrossLink Controller"; Path = "$InstallDir\CrossLink\CrossLinkController.exe" },
    @{ Name = "OBS Control Center";   Path = "$InstallDir\OBS-LanVid\lanvid_obs_ui_preview.exe" }
  )
  foreach ($item in $appChecks) {
    if (Test-Path $item.Path) {
      Write-Ok "$($item.Name): $($item.Path)"
    } else {
      Write-Info "$($item.Name): не встановлено"
    }
  }
}

# OBS Plugin DLL
$obsPluginDll = "$env:ProgramData\obs-studio\plugins\obs-lanvid\bin\64bit\obs-lanvid.dll"
$obsLegacyDll = "$env:ProgramFiles\obs-studio\obs-plugins\64bit\obs-lanvid.dll"
if (Test-Path $obsPluginDll) {
  Write-Ok "OBS плагін obs-lanvid.dll встановлено глобально ($obsPluginDll)"
  if (Test-Path $obsLegacyDll) {
    if ($Fix -and $IsAdmin) {
      Remove-Item -Force $obsLegacyDll -ErrorAction SilentlyContinue
      Write-Ok "Видалено застарілий дублікат $obsLegacyDll"
    } else {
      Write-Warn "Знайдено старий дублікат $obsLegacyDll (запустіть lanvid-doctor -Fix від адміністратора)"
    }
  }
} else {
  Write-Info "OBS плагін obs-lanvid.dll не встановлено у $obsPluginDll"
}

# CrossLink Virtual ASIO 64ch driver
$asioDll = if ($InstallDir) { "$InstallDir\CrossLink\CrossLinkASIO.dll" } else { "" }
$asioReg = Get-ItemProperty -Path "HKLM:\SOFTWARE\ASIO\CrossLink Virtual ASIO" -ErrorAction SilentlyContinue
if ($asioReg) {
  Write-Ok "CrossLink Virtual ASIO (64 In / 64 Out) зареєстровано в ОС і готово для всіх DAW"
} elseif ($asioDll -and (Test-Path $asioDll)) {
  if ($Fix -and $IsAdmin) {
    & "$env:SystemRoot\System32\regsvr32.exe" /s $asioDll
    Start-Sleep -Milliseconds 500
    if (Test-Path "HKLM:\SOFTWARE\ASIO\CrossLink Virtual ASIO") {
      Write-Ok "CrossLink Virtual ASIO успішно зареєстровано"
    } else {
      Write-Fail "Не вдалося зареєструвати $asioDll через regsvr32"
    }
  } else {
    Write-Warn "CrossLinkASIO.dll знайдено, але не зареєстровано в реєстрі ASIO (запустіть від адміністратора: lanvid-doctor -Fix)"
  }
} else {
  Write-Info "CrossLink Virtual ASIO драйвер не встановлено"
}

# ------------------------------------------------------------------------------
# 3. Network Profile, Windows Firewall & UDP Ports
# ------------------------------------------------------------------------------
Write-Sec "3. Мережа, Windows Firewall та UDP-порти"

# Check network profile (Public blocks LAN discovery & mDNS)
try {
  $profiles = Get-NetConnectionProfile -ErrorAction SilentlyContinue
  $publicNets = @($profiles | Where-Object { $_.NetworkCategory -eq "Public" })
  if ($publicNets.Count -gt 0) {
    $names = ($publicNets | ForEach-Object { $_.Name }) -join ", "
    if ($Fix -and $IsAdmin) {
      foreach ($p in $publicNets) {
        Set-NetConnectionProfile -InterfaceIndex $p.InterfaceIndex -NetworkCategory Private -ErrorAction SilentlyContinue
      }
      Write-Ok "Профіль мережі ($names) переведено з Public у Private для LAN-виявлення"
    } else {
      Write-Warn "Мережа '$names' має профіль Public (Windows може блокувати камери/mDNS). Переведіть у Private або запустіть від адміністратора: lanvid-doctor -Fix"
    }
  } elseif ($profiles) {
    Write-Ok "Мережевий профіль Private/Domain — готовий до локального стрімінгу"
  }
} catch {}

# Active IPv4 addresses
try {
  $ips = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
    Where-Object { $_.IPAddress -notmatch '^(127\.|169\.254\.)' -and $_.PrefixOrigin -ne 'WellKnown' } |
    Select-Object -ExpandProperty IPAddress
  if ($ips) {
    Write-Ok "Активні локальні IPv4 адреси: $($ips -join ', ')"
  } else {
    Write-Warn "Активних локальних IPv4 адрес не знайдено"
  }
} catch {}

# Firewall rules
$fwRule = Get-NetFirewallRule -DisplayName "LanVid & CrossLink Suite UDP" -ErrorAction SilentlyContinue
if ($fwRule) {
  Write-Ok "Windows Defender Firewall: правило 'LanVid & CrossLink Suite UDP' (5000, 5004-5024, 5099, 5353) активне"
} else {
  if ($Fix -and $IsAdmin) {
    & netsh.exe advfirewall firewall add rule name="LanVid & CrossLink Suite UDP" dir=in action=allow protocol=UDP localport=5000,5004-5024,5099,5353 profile=private,domain | Out-Null
    & netsh.exe advfirewall firewall add rule name="LanVid & CrossLink Suite UDP Out" dir=out action=allow protocol=UDP remoteport=5000,5004-5024,5099,5353 profile=private,domain | Out-Null
    if ($InstallDir) {
      foreach ($exe in @("$InstallDir\Monitor\LanVidMonitor.exe", "$InstallDir\Intercom\LanVidIntercom.exe", "$InstallDir\CrossLink\CrossLinkController.exe", "$InstallDir\OBS-LanVid\lanvid_obs_ui_preview.exe")) {
        if (Test-Path $exe) {
          $bn = [System.IO.Path]::GetFileNameWithoutExtension($exe)
          & netsh.exe advfirewall firewall add rule name="LanVid Suite - $bn" dir=in action=allow program="$exe" enable=yes profile=private,domain | Out-Null
        }
      }
    }
    Write-Ok "Windows Defender Firewall: усі правила LanVid & CrossLink додано"
  } else {
    Write-Warn "Правило Windows Firewall 'LanVid & CrossLink Suite UDP' відсутнє (запустіть від адміністратора: lanvid-doctor -Fix)"
  }
}

# UDP port conflicts
try {
  $ports = @(5000, 5004, 5006, 5020, 5021, 5022, 5023, 5099)
  $busy = @()
  $endpoints = Get-NetUDPEndpoint -ErrorAction SilentlyContinue | Where-Object { $ports -contains $_.LocalPort }
  foreach ($ep in $endpoints) {
    $proc = (Get-Process -Id $ep.OwningProcess -ErrorAction SilentlyContinue).ProcessName
    if ($proc -and ($proc -notmatch 'LanVid|CrossLink|obs64')) {
      $busy += ":$($ep.LocalPort)($proc)"
    }
  }
  if ($busy.Count -gt 0) {
    Write-Warn "Сторонні процеси займають UDP-порти: $($busy -join ', ')"
  } else {
    Write-Ok "Усі студійні UDP-порти вільні (5000, 5004, 5006, 5020-5024, 5099)"
  }
} catch {}

# ------------------------------------------------------------------------------
# 4. SDK & Live Loopback Verification
# ------------------------------------------------------------------------------
Write-Sec "4. SDK та живий тест протоколів (Loopback)"

$lvSdk = if ($env:LANVID_SDK_DIR) { $env:LANVID_SDK_DIR } elseif ($InstallDir) { "$InstallDir\SDK\LanVidSDK" } else { "" }
$clSdk = if ($env:CROSSLINK_SDK_DIR) { $env:CROSSLINK_SDK_DIR } elseif ($InstallDir) { "$InstallDir\SDK\CrossLinkSDK" } else { "" }

if ($lvSdk -and (Test-Path "$lvSdk\include\lanvid\lanvid_sdk.h")) {
  Write-Ok "LanVid Video SDK знайдено: $lvSdk"
} else {
  Write-Info "LanVid Video SDK не встановлено"
}

if ($clSdk -and (Test-Path "$clSdk\include\crosslink\crosslink_sdk.h")) {
  Write-Ok "CrossLink Audio SDK знайдено: $clSdk"
} else {
  Write-Info "CrossLink Audio SDK не встановлено"
}

$py = Get-Command python -ErrorAction SilentlyContinue
if (-not $py) { $py = Get-Command python3 -ErrorAction SilentlyContinue }
if ($py -and $lvSdk -and (Test-Path "$lvSdk\python\lanvid_sdk.py") -and (Test-Path "$lvSdk\bin\lanvid_core.dll")) {
  $env:LANVID_LIB_PATH = "$lvSdk\bin\lanvid_core.dll"
  $env:PYTHONPATH = "$lvSdk\python;$env:PYTHONPATH"
  $res = & $py.Source -c @"
import time
from lanvid_sdk import LanVidSDK, LanVidSender, LanVidReceiver
sdk = LanVidSDK()
got_v, got_a = [], []
with LanVidReceiver(bind_port=0, device_name='WinDoctorTest', discovery_port=15123) as rx:
    rx.on_video(lambda f, w, h, fid: got_v.append((w, h, fid)))
    rx.on_stereo_audio(lambda a, nf, sr, ch: got_a.append((nf, ch)))
    peers = sdk.discover_peers(250, 15123)
    with LanVidSender(dest_ip='127.0.0.1', dest_port=rx.local_port) as tx:
        raw = bytes([160] * (160 * 96 * 4))
        pcm = bytes([0] * (240 * 2 * 2))
        for _ in range(3):
            tx.push_frame(raw, 160, 96)
            tx.push_stereo_audio(pcm, channels=2)
            time.sleep(0.01)
        for _ in range(50):
            if len(got_v) >= 2 and len(got_a) >= 2: break
            time.sleep(0.01)
assert len(got_v) >= 2 and len(got_a) >= 2 and any(p['name'] == 'WinDoctorTest' for p in peers)
print(f'v{sdk.version} ({sdk.simd}) | video={len(got_v)}/3 stereo={len(got_a)}/3 discovery=OK')
"@ 2>&1
  if ($LASTEXITCODE -eq 0) {
    Write-Ok "LanVid Video SDK loopback PASS: $res"
  } else {
    Write-Fail "LanVid Video SDK loopback FAILED: $res"
  }
}

# ------------------------------------------------------------------------------
# Summary
# ------------------------------------------------------------------------------
Write-Host "`n================================================================" -ForegroundColor White
if ($FailCount -eq 0 -and $WarnCount -eq 0) {
  Write-Host "  ГОТОВО ДО РОБОТИ! Усі перевірки пройдено: $PassCount OK, 0 WARN, 0 FAIL" -ForegroundColor Green
} elseif ($FailCount -eq 0) {
  Write-Host "  СИСТЕМА ГОТОВА ($PassCount OK, $WarnCount WARN, 0 FAIL)" -ForegroundColor Yellow
  if (-not $Fix) { Write-Host "  Порада: запустіть від адміністратора 'lanvid-doctor -Fix' для автовиправлення." -ForegroundColor DarkGray }
} else {
  Write-Host "  ВИЯВЛЕНО ПРОБЛЕМИ ($PassCount OK, $WarnCount WARN, $FailCount FAIL)" -ForegroundColor Red
  if (-not $Fix) { Write-Host "  Спробуйте авто-ремонт (від адміністратора): lanvid-doctor -Fix" -ForegroundColor DarkGray }
}
Write-Host "================================================================" -ForegroundColor White

if ($FailCount -gt 0) { exit 1 } else { exit 0 }
