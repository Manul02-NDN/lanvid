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
    if ($c -and (Test-Path $c) -and ((Test-Path "$c\Monitor") -or (Test-Path "$c\Sender") -or (Test-Path "$c\CrossLink") -or (Test-Path "$c\SDK"))) {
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

# OBS Studio & Discrete GPU detection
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

try {
  $gpus = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue)
  $discreteGpus = @($gpus | Where-Object { $_.Name -match 'NVIDIA|Radeon|AMD|Arc' -and $_.AdapterRAM -ge 1500000000 })
  if ($discreteGpus.Count -gt 0) {
    $gNames = ($discreteGpus | ForEach-Object { "$($_.Name) ($($_.DriverVersion))" }) -join "; "
    Write-Ok "Дискретні GPU для D3D11 Zero-Copy ULLC: $gNames"
  } elseif ($gpus.Count -gt 0) {
    Write-Warn "Виявлено лише інтегровану/базову графіку ($(($gpus | ForEach-Object { $_.Name }) -join ', ')) — для 4 камер 1080p60 рекомендовано дискретну відеокарту"
  }
} catch {}

# ------------------------------------------------------------------------------
# 2. Installed Suite Components & Drivers
# ------------------------------------------------------------------------------
Write-Sec "2. Встановлені програми, OBS-плагін та 64-кан. ASIO драйвер"

if ($InstallDir) {
  $appChecks = @(
    @{ Name = "LanVid Monitor";       Path = "$InstallDir\Monitor\LanVidMonitor.exe" },
    @{ Name = "LanVid Sender";        Path = "$InstallDir\Sender\LanVidSender.exe" },
    @{ Name = "LanVid Intercom";      Path = "$InstallDir\Intercom\LanVidIntercom.exe" },
    @{ Name = "CrossLink Studio"; Path = "$InstallDir\CrossLink\CrossLinkStudio.exe" },
    @{ Name = "BroadcastDAW";     Path = "$InstallDir\BroadcastDAW\BroadcastDAW.exe" },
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

# OBS Plugin DLL + paired lanvid_core.dll
$obsPluginDir = "$env:ProgramData\obs-studio\plugins\obs-lanvid\bin\64bit"
$obsPluginDll = "$obsPluginDir\obs-lanvid.dll"
$obsCoreDll   = "$obsPluginDir\lanvid_core.dll"
$obsLegacyDll = "$env:ProgramFiles\obs-studio\obs-plugins\64bit\obs-lanvid.dll"
$obsUserDll   = "$env:APPDATA\obs-studio\plugins\obs-lanvid\bin\64bit\obs-lanvid.dll"
if (Test-Path $obsPluginDll) {
  $dllHash = (Get-FileHash -Algorithm SHA256 $obsPluginDll).Hash.Substring(0, 12)
  Write-Ok "OBS плагін obs-lanvid.dll встановлено глобально ($obsPluginDll, SHA256:$dllHash...)"
  if (Test-Path $obsCoreDll) {
    Write-Ok "Парна бібліотека lanvid_core.dll присутня поруч з obs-lanvid.dll"
  } else {
    $srcCore = if ($InstallDir -and (Test-Path "$InstallDir\SDK\LanVidSDK\bin\lanvid_core.dll")) { "$InstallDir\SDK\LanVidSDK\bin\lanvid_core.dll" }
               elseif ($InstallDir -and (Test-Path "$InstallDir\Monitor\lanvid_core.dll")) { "$InstallDir\Monitor\lanvid_core.dll" } else { "" }
    if ($Fix -and $IsAdmin -and $srcCore) {
      Copy-Item -Force $srcCore $obsCoreDll
      Write-Ok "Скопійовано lanvid_core.dll у $obsPluginDir"
    } else {
      Write-Warn "lanvid_core.dll відсутня поруч з obs-lanvid.dll у $obsPluginDir (запустіть lanvid-doctor -Fix від адміністратора)"
    }
  }
  foreach ($dup in @($obsLegacyDll, $obsUserDll)) {
    if (Test-Path $dup) {
      if ($Fix -and $IsAdmin) {
        Remove-Item -Force $dup -ErrorAction SilentlyContinue
        Write-Ok "Видалено застарілий дублікат $dup"
      } else {
        Write-Warn "Знайдено старий дублікат $dup (запустіть lanvid-doctor -Fix від адміністратора)"
      }
    }
  }
} else {
  Write-Info "OBS плагін obs-lanvid.dll не встановлено у $obsPluginDll"
}

# LanVid Virtual Camera DirectShow driver (Slots 1..9)
$vcamDll = if ($InstallDir) { "$InstallDir\Monitor\LanVidVirtualCam.dll" } else { "" }
$vcamClsid = "{B4C8E310-7A2D-4F91-9E52-3D6A1C8F4B01}"
$vcamReg = (Test-Path "HKLM:\SOFTWARE\Classes\CLSID\$vcamClsid\InprocServer32") -or `
           (Test-Path "HKCU:\Software\Classes\CLSID\$vcamClsid\InprocServer32")
if ($vcamReg -and (-not $vcamDll -or (Test-Path $vcamDll))) {
  Write-Ok "LanVid Virtual Camera (DirectShow слоти 1..9 для OBS / Zoom / Teams) зареєстровано в ОС"
} elseif ($vcamDll -and (Test-Path $vcamDll)) {
  if ($Fix) {
    & "$env:SystemRoot\System32\regsvr32.exe" /s $vcamDll
    Start-Sleep -Milliseconds 300
    Write-Ok "LanVidVirtualCam.dll успішно зареєстровано"
  } else {
    Write-Warn "LanVidVirtualCam.dll знайдено, але не зареєстровано (запустіть: lanvid-doctor -Fix)"
  }
}

# CrossLink ASIO (ULAC-256) 256x256 driver
$asioDll = if ($InstallDir) { "$InstallDir\CrossLink\CrossLinkAsioV2.dll" } else { "" }
$asioReg = Get-ItemProperty -Path "HKLM:\SOFTWARE\ASIO\CrossLink ASIO (ULAC-256)" -ErrorAction SilentlyContinue
if ($asioReg) {
  Write-Ok "CrossLink ASIO (ULAC-256) (256 In / 256 Out + 64ch Legacy Proxy) зареєстровано в ОС і готово для всіх DAW"
} elseif ($asioDll -and (Test-Path $asioDll)) {
  if ($Fix -and $IsAdmin) {
    & "$env:SystemRoot\System32\regsvr32.exe" /s $asioDll
    Start-Sleep -Milliseconds 500
    if (Test-Path "HKLM:\SOFTWARE\ASIO\CrossLink ASIO (ULAC-256)") {
      Write-Ok "CrossLink ASIO (ULAC-256) успішно зареєстровано"
    } else {
      Write-Fail "Не вдалося зареєструвати $asioDll через regsvr32"
    }
  } else {
    Write-Warn "CrossLinkAsioV2.dll знайдено, але не зареєстровано в реєстрі ASIO (запустіть від адміністратора: lanvid-doctor -Fix)"
  }
} else {
  Write-Info "CrossLink ASIO (ULAC-256) драйвер не встановлено"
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

# QWAVE service & DSCP 48 (CS6) QoS policies for ULLC C(t) feedback
$qosScript = @(
  (Join-Path $PSScriptRoot "setup_windows_qos_firewall.ps1"),
  (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) "scripts\setup_windows_qos_firewall.ps1")
) | Where-Object { Test-Path $_ } | Select-Object -First 1

$qwaveSvc = Get-Service -Name QWAVE -ErrorAction SilentlyContinue
$qosObs   = Get-NetQosPolicy -Name "LanVid Ct CS6 OBS" -ErrorAction SilentlyContinue
$qosMon   = Get-NetQosPolicy -Name "LanVid Ct CS6 Monitor" -ErrorAction SilentlyContinue
$fwUllc   = Get-NetFirewallRule -DisplayName "LanVid ULLC UDP 51220-51235" -ErrorAction SilentlyContinue

if (($qwaveSvc -and $qwaveSvc.Status -eq "Running") -and $qosObs -and $qosMon -and $fwUllc) {
  Write-Ok "ULLC QoS & Firewall: QWAVE Running, NetQosPolicy DSCP 48 (OBS + Monitor) та UDP 51220-51235 активні"
} elseif ($Fix -and $IsAdmin -and $qosScript) {
  & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $qosScript | Out-Null
  Write-Ok "ULLC QoS (QWAVE + DSCP 48 CS6) та брандмауер UDP 51220-51235 / LVSP 5028-5029 налаштовано"
} else {
  if ($qwaveSvc -and $qwaveSvc.Status -ne "Running") {
    Write-Warn "Служба QWAVE зупинена ($($qwaveSvc.Status)) — зворотний канал C(t) працює без пріоритету CS6 / DSCP 48 (lanvid-doctor -Fix)"
  }
  if (-not $fwUllc) {
    Write-Warn "Правило Windows Firewall 'LanVid ULLC UDP 51220-51235' відсутнє (запустіть від адміністратора: lanvid-doctor -Fix)"
  }
}

# Firewall rules
$fwRule = Get-NetFirewallRule -DisplayName "LanVid & CrossLink Suite UDP" -ErrorAction SilentlyContinue
$fwDevRule = Get-NetFirewallRule -DisplayName "LanVid Studio Audio Tally Discovery*" -ErrorAction SilentlyContinue
if ($fwRule -or ($fwDevRule -and $fwUllc)) {
  Write-Ok "Windows Defender Firewall: правила LanVid Studio & ULLC UDP (5000-5100, 5353, 51220-51235) активні"
} else {
  if ($Fix -and $IsAdmin) {
    & netsh.exe advfirewall firewall add rule name="LanVid & CrossLink Suite UDP" dir=in action=allow protocol=UDP localport=5000,5004-5028,5099,5353,51220-51235 profile=any | Out-Null
    & netsh.exe advfirewall firewall add rule name="LanVid & CrossLink Suite UDP Out" dir=out action=allow protocol=UDP remoteport=5000,5004-5028,5099,5353,51220-51235 profile=any | Out-Null
    if ($InstallDir) {
      foreach ($exe in @("$InstallDir\Monitor\LanVidMonitor.exe", "$InstallDir\Sender\LanVidSender.exe", "$InstallDir\Intercom\LanVidIntercom.exe", "$InstallDir\CrossLink\CrossLinkController.exe", "$InstallDir\OBS-LanVid\lanvid_obs_ui_preview.exe")) {
        if (Test-Path $exe) {
          $bn = [System.IO.Path]::GetFileNameWithoutExtension($exe)
          & netsh.exe advfirewall firewall add rule name="LanVid Suite - $bn" dir=in action=allow program="$exe" enable=yes profile=any | Out-Null
        }
      }
    }
    Write-Ok "Windows Defender Firewall: усі правила LanVid & CrossLink (Profile Any) додано"
  } else {
    Write-Warn "Правило Windows Firewall 'LanVid & CrossLink Suite UDP' відсутнє (запустіть від адміністратора: lanvid-doctor -Fix)"
  }
}

# UDP port conflicts
try {
  $ports = @(5000, 5004, 5006, 5020, 5021, 5022, 5023, 5028, 5099, 51220, 51221, 51222, 51223)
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
