<#
.SYNOPSIS
  Idempotent Windows network setup for LanVid ULLC receivers (OBS plug-in + LanVid Monitor), run by the
  LanVid Suite installer (elevated) or by hand from an elevated PowerShell.

.DESCRIPTION
  1. NetQosPolicy "LanVid Ct CS6 OBS" / "LanVid Ct CS6 Monitor": UDP from the ULLC receive pool
     (source ports 51220-51235) of obs64.exe / LanVidMonitor.exe leaves with DSCP 48 (CS6). This is the camera
     feedback C(t). Non-elevated processes get DSCP 56 from qWAVE's QOSTrafficTypeControl and
     QOSSetOutgoingDSCPValue(48) works only elevated, so the policy is what makes C(t) CS6 for normal users.
  2. Service QWAVE (Quality Windows Audio Video Experience): StartupType Automatic, started.
  3. Windows Firewall: inbound UDP 51220-51235 (Private/Domain) for the ULLC camera streams.

  Every step first compares with what is there and changes only what differs, so re-running is a no-op.
  -Uninstall removes the two policies and the firewall rule (the QWAVE start type is left as it is).

.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File setup_windows_qos_firewall.ps1
  powershell -NoProfile -ExecutionPolicy Bypass -File setup_windows_qos_firewall.ps1 -Uninstall
#>
[CmdletBinding()]
param(
    [switch]$Uninstall,
    [switch]$CheckOnly,
    [int]$PortStart = 51220,
    [int]$PortEnd = 51235,
    [int]$Dscp = 48
)
$ErrorActionPreference = "Stop"

$policies = @(
    @{ Name = "LanVid Ct CS6 OBS";         App = "obs64.exe";           Dscp = $Dscp; SrcStart = $PortStart; SrcEnd = $PortEnd },
    @{ Name = "LanVid Ct CS6 Monitor";     App = "LanVidMonitor.exe";   Dscp = $Dscp; SrcStart = $PortStart; SrcEnd = $PortEnd },
    @{ Name = "LanVid ULLC CS6 Sender";    App = "LanVidSender.exe";    Dscp = $Dscp; SrcStart = 0;          SrcEnd = 0 },
    @{ Name = "CrossLink Studio EF AoIP";  App = "CrossLinkStudio.exe"; Dscp = 46;    SrcStart = 0;          SrcEnd = 0 },
    @{ Name = "CrossLink Node EF AoIP";    App = "crosslink_node.exe";  Dscp = 46;    SrcStart = 0;          SrcEnd = 0 },
    @{ Name = "BroadcastDAW EF AoIP";      App = "BroadcastDAW.exe";    Dscp = 46;    SrcStart = 0;          SrcEnd = 0 },
    @{ Name = "LanVid Intercom EF Audio";  App = "LanVidIntercom.exe";  Dscp = 46;    SrcStart = 0;          SrcEnd = 0 }
)
$fwName      = "LanVid ULLC UDP $PortStart-$PortEnd"
$fwLvspUdp   = "LanVid LVSP Discovery UDP 5028"
$fwLvspTcp   = "LanVid LVSP Control TCP 5029-5037"
$fwUlacUdpIn = "ChronoOS & CrossLink ULAC-256 AoIP/MIDI2/CSPL2 UDP In"
$fwUlacUdpOut= "ChronoOS & CrossLink ULAC-256 AoIP/MIDI2/CSPL2 UDP Out"
$changed = 0

function Say([string]$m) { Write-Host "[lanvid-qos] $m" }

if ($CheckOnly) {
    $missing = 0
    foreach ($p in $policies) {
        $cur = Get-NetQosPolicy -Name $p.Name -ErrorAction SilentlyContinue
        if ($cur) { Say "OK NetQosPolicy '$($p.Name)' (DSCP $($cur.DSCPAction))" }
        else      { Say "MISSING NetQosPolicy '$($p.Name)'"; $missing++ }
    }
    foreach ($rn in @($fwName, $fwLvspUdp, $fwLvspTcp, $fwUlacUdpIn, $fwUlacUdpOut)) {
        if (Get-NetFirewallRule -DisplayName $rn -ErrorAction SilentlyContinue) { Say "OK Firewall '$rn'" }
        else { Say "MISSING Firewall '$rn'"; $missing++ }
    }
    Say ("CheckOnly complete (missing={0})" -f $missing)
    exit 0
}

$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Write-Error "setup_windows_qos_firewall.ps1 must run elevated (Administrator)."
    exit 2
}

if ($Uninstall) {
    foreach ($p in $policies) {
        if (Get-NetQosPolicy -Name $p.Name -ErrorAction SilentlyContinue) {
            Remove-NetQosPolicy -Name $p.Name -Confirm:$false
            Say "removed NetQosPolicy '$($p.Name)'"
        }
    }
    foreach ($rn in @($fwName, $fwLvspUdp, $fwLvspTcp, "LanVid LVSP Control TCP 5029", $fwUlacUdpIn, $fwUlacUdpOut)) {
        if (Get-NetFirewallRule -DisplayName $rn -ErrorAction SilentlyContinue) {
            Remove-NetFirewallRule -DisplayName $rn
            Say "removed firewall rule '$rn'"
        }
    }
    exit 0
}

# 0. Remove legacy November LanVidGridDSP scheduled task if present
$legacyTask = Get-ScheduledTask -TaskName "LanVidGridDSP" -ErrorAction SilentlyContinue
if ($legacyTask) {
    Stop-ScheduledTask -TaskName "LanVidGridDSP" -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName "LanVidGridDSP" -Confirm:$false -ErrorAction SilentlyContinue
    Say "removed obsolete scheduled task 'LanVidGridDSP'"
    $changed++
}

# 1. Policy-based QoS: DSCP 48 (CS6) for ULLC Video + DSCP 46 (EF) for ULAC-256 AoIP / CrossLink / BroadcastDAW / Intercom
foreach ($p in $policies) {
    $cur = Get-NetQosPolicy -Name $p.Name -ErrorAction SilentlyContinue
    $hasPorts = ($p.SrcStart -gt 0 -and $p.SrcEnd -ge $p.SrcStart)
    $ok = $cur -and ($cur.AppPathName -eq $p.App) -and ("$($cur.IPProtocol)" -eq "UDP") -and
          ($cur.DSCPAction -eq $p.Dscp) -and ("$($cur.NetworkProfile)" -eq "All") -and
          ((-not $hasPorts) -or ($cur.IPSrcPortStart -eq $p.SrcStart -and $cur.IPSrcPortEnd -eq $p.SrcEnd))
    if ($ok) { Say "NetQosPolicy '$($p.Name)' already set"; continue }
    if ($cur) { Remove-NetQosPolicy -Name $p.Name -Confirm:$false }
    if ($hasPorts) {
        New-NetQosPolicy -Name $p.Name -AppPathNameMatchCondition $p.App -IPProtocolMatchCondition UDP `
            -IPSrcPortStartMatchCondition $p.SrcStart -IPSrcPortEndMatchCondition $p.SrcEnd `
            -DSCPAction $p.Dscp -NetworkProfile All | Out-Null
        Say "NetQosPolicy '$($p.Name)': $($p.App) UDP src $($p.SrcStart)-$($p.SrcEnd) -> DSCP $($p.Dscp)"
    } else {
        New-NetQosPolicy -Name $p.Name -AppPathNameMatchCondition $p.App -IPProtocolMatchCondition UDP `
            -DSCPAction $p.Dscp -NetworkProfile All | Out-Null
        Say "NetQosPolicy '$($p.Name)': $($p.App) UDP -> DSCP $($p.Dscp)"
    }
    $changed++
}

# 2. qWAVE: the QOS2 flow API the receivers use for CS6 / traffic types.
$svc = Get-Service -Name QWAVE -ErrorAction SilentlyContinue
if ($svc) {
    if ("$($svc.StartType)" -ne "Automatic") { Set-Service -Name QWAVE -StartupType Automatic; Say "QWAVE -> Automatic"; $changed++ }
    else { Say "QWAVE already Automatic" }
    if ($svc.Status -ne "Running") { Start-Service -Name QWAVE; Say "QWAVE started"; $changed++ }
} else {
    Say "QWAVE service not present on this edition (DSCP via NetQosPolicy still applies)"
}

# 3. Inbound UDP for the ULLC camera streams + LVSP discovery/control (Profile Any so Public Wi-Fi profiles never block cameras).
$rule = Get-NetFirewallRule -DisplayName $fwName -ErrorAction SilentlyContinue
$want = "$PortStart-$PortEnd"
$ruleOk = $false
if ($rule -and @($rule).Count -eq 1) {
    $pf = $rule | Get-NetFirewallPortFilter
    $ruleOk = ($rule.Enabled -eq "True") -and ("$($rule.Direction)" -eq "Inbound") -and ("$($rule.Action)" -eq "Allow") -and
              ("$($pf.Protocol)" -eq "UDP") -and ("$($pf.LocalPort)" -eq $want) -and ("$($rule.Profile)" -eq "Any")
}
if ($ruleOk) {
    Say "firewall rule '$fwName' already set"
} else {
    if ($rule) { Remove-NetFirewallRule -DisplayName $fwName }
    New-NetFirewallRule -DisplayName $fwName -Direction Inbound -Action Allow -Protocol UDP -LocalPort $want `
        -Profile Any -Description "LanVid ULLC camera streams (OBS plug-in + LanVid Monitor receive pool)" | Out-Null
    Say "firewall rule '$fwName': inbound UDP $want (Profile Any)"
    $changed++
}

$lvspRules = @(
    @{ Name = $fwLvspUdp;    Dir = "Inbound";  Proto = "UDP"; Local = @("5028");                           Remote = "Any";                            Desc = "LanVid LVSP camera discovery probe UDP 5028" },
    @{ Name = $fwLvspTcp;    Dir = "Outbound"; Proto = "TCP"; Local = "Any";                               Remote = @("5029-5037");                    Desc = "LanVid LVSP camera control & remote settings TCP 5029-5037" },
    @{ Name = $fwUlacUdpIn;  Dir = "Inbound";  Proto = "UDP"; Local = @("50209-50218","50300","50305");    Remote = "Any";                            Desc = "ChronoOS & CrossLink ULAC-256 AoIP, CSPL2, CIEM2, LAN MIDI2, CLNK v2 Discovery" },
    @{ Name = $fwUlacUdpOut; Dir = "Outbound"; Proto = "UDP"; Local = "Any";                               Remote = @("50209-50218","50300","50305"); Desc = "ChronoOS & CrossLink ULAC-256 AoIP, CSPL2, CIEM2, LAN MIDI2, CLNK v2 Outbound" }
)
foreach ($lr in $lvspRules) {
    $r = Get-NetFirewallRule -DisplayName $lr.Name -ErrorAction SilentlyContinue
    $okLr = $false
    if ($r -and @($r).Count -eq 1) {
        $pf = $r | Get-NetFirewallPortFilter
        $okLr = ($r.Enabled -eq "True") -and ("$($r.Direction)" -eq $lr.Dir) -and ("$($r.Action)" -eq "Allow") -and
                ("$($pf.Protocol)" -eq $lr.Proto) -and ("$($r.Profile)" -eq "Any")
    }
    if ($okLr) {
        Say "firewall rule '$($lr.Name)' already set"
    } else {
        if ($r) { Remove-NetFirewallRule -DisplayName $lr.Name }
        if ($lr.Dir -eq "Inbound") {
            New-NetFirewallRule -DisplayName $lr.Name -Direction Inbound -Action Allow -Protocol $lr.Proto `
                -LocalPort $lr.Local -Profile Any -Description $lr.Desc | Out-Null
        } else {
            New-NetFirewallRule -DisplayName $lr.Name -Direction Outbound -Action Allow -Protocol $lr.Proto `
                -RemotePort $lr.Remote -Profile Any -Description $lr.Desc | Out-Null
        }
        Say "firewall rule '$($lr.Name)' configured (Profile Any)"
        $changed++
    }
}

Say ("done, {0} change(s)" -f $changed)
exit 0
