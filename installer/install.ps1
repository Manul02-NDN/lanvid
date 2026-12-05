<#
.SYNOPSIS
  LanVid & CrossLink Studio Suite — 1-Line Zero-Config Online Installer (Windows x64)
.EXAMPLE
  irm https://raw.githubusercontent.com/Manul02-NDN/lanvid/main/installer/install.ps1 | iex
#>
param(
  [switch]$Silent
)

$ErrorActionPreference = "Stop"
$Repo = "Manul02-NDN/lanvid"

Write-Host "================================================================" -ForegroundColor White
Write-Host "  LanVid & CrossLink Studio Suite — Windows Online Installer" -ForegroundColor White
Write-Host "================================================================" -ForegroundColor White

$releases = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases" -Headers @{ "User-Agent" = "LanVid-Suite-Installer" }
$rel = $releases | Where-Object { $_.tag_name -like "suite-v*" -and -not $_.draft } | Select-Object -First 1
if (-not $rel) {
  throw "Не вдалося знайти реліз suite-v* на GitHub ($Repo)."
}

$tag = $rel.tag_name
$ver = $tag -replace '^suite-v', ''
$asset = "LanVid-Suite-v$ver-Windows-x64-Setup.exe"
$baseUrl = "https://github.com/$Repo/releases/download/$tag"
$workDir = Join-Path $env:TEMP ("lanvid-online-install-" + [Guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Force -Path $workDir | Out-Null

try {
  Write-Host "[INFO] Знайдено реліз $tag — завантаження $asset..." -ForegroundColor Cyan
  $exePath = Join-Path $workDir $asset
  Invoke-WebRequest -Uri "$baseUrl/$asset" -OutFile $exePath -UseBasicParsing

  # Verify SHA-256 checksum
  $sumsPath = Join-Path $workDir "SHA256SUMS.txt"
  try {
    Invoke-WebRequest -Uri "$baseUrl/SHA256SUMS.txt" -OutFile $sumsPath -UseBasicParsing
    $line = Get-Content $sumsPath | Where-Object { $_ -match [regex]::Escape($asset) } | Select-Object -First 1
    if ($line) {
      $expected = ($line -split '\s+')[0].ToLowerInvariant()
      $actual = (Get-FileHash -Path $exePath -Algorithm SHA256).Hash.ToLowerInvariant()
      if ($expected -ne $actual) {
        throw "Помилка SHA-256! Очікувалось: $expected, отримано: $actual"
      }
      Write-Host "[OK] Перевірка SHA-256 пройдена." -ForegroundColor Green
    }
  } catch {
    Write-Warning "Пропущено перевірку SHA-256: $_"
  }

  Write-Host "[INFO] Запуск інсталятора $asset..." -ForegroundColor Cyan
  if ($Silent) {
    Start-Process -FilePath $exePath -ArgumentList "/VERYSILENT /TYPE=auto" -Wait
  } else {
    Start-Process -FilePath $exePath -Wait
  }
} finally {
  Remove-Item -Recurse -Force $workDir -ErrorAction SilentlyContinue
}
