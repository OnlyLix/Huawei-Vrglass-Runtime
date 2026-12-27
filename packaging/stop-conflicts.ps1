# stop-conflicts.ps1 - elevated helper run by scheduled task HwrxStopConflicts.
# The official HwPCVR Assistant is manifested requireAdministrator, so a
# non-elevated taskkill gets Access Denied. The control centre invokes this
# through schtasks /Run /TN HwrxStopConflicts (highest privileges) so it can
# close the assistant and SteamVR before starting our runtime.
$ErrorActionPreference = 'SilentlyContinue'
$log = Join-Path $PSScriptRoot 'stop-conflicts.log'
function Write-Log([string]$m) {
    try {
        $line = ('[{0:HH:mm:ss.fff}] {1}' -f (Get-Date), $m)
        Add-Content -LiteralPath $log -Value $line -Encoding UTF8
    } catch { }
}

# The control centre also uses this already-registered elevated task to run
# the "Light Glasses" USB reconnect helper: clicking the button drops a marker
# next to this script, then runs HwrxStopConflicts. Handle that request first.
$req = Join-Path $PSScriptRoot 'cycle-glasses.req'
if (Test-Path -LiteralPath $req) {
    Remove-Item -LiteralPath $req -Force -ErrorAction SilentlyContinue
    $cycle = Join-Path $PSScriptRoot 'light_panel.ps1'
    Write-Log 'cycle-glasses request'
    if (Test-Path -LiteralPath $cycle) {
        $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
        & $ps -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File $cycle
        Write-Log ('cycle-glasses exit=' + $LASTEXITCODE)
    } else {
        Write-Log 'cycle-glasses helper missing'
    }
    exit 0
}
$names = @('HwPCVRAssistant', 'vrserver', 'vrmonitor', 'vrcompositor', 'vrdashboard', 'vrwebhelper')
Write-Log 'requested'
# Ask nicely first so the assistant can release the display panel cleanly.
foreach ($n in $names) {
    Get-Process -Name $n -ErrorAction SilentlyContinue | ForEach-Object {
        try { [void]$_.CloseMainWindow() } catch { }
    }
}
Start-Sleep -Milliseconds 600
# Then force whatever is still alive.
foreach ($n in $names) {
    Get-Process -Name $n -ErrorAction SilentlyContinue | ForEach-Object {
        try {
            Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
            Write-Log ("force stopped {0} pid={1}" -f $n, $_.Id)
        } catch { }
    }
}
for ($i = 0; $i -lt 60; $i++) {
    $alive = @()
    foreach ($n in $names) {
        if (Get-Process -Name $n -ErrorAction SilentlyContinue) { $alive += $n }
    }
    if ($alive.Count -eq 0) { break }
    Start-Sleep -Milliseconds 100
}
$left = @()
foreach ($n in $names) {
    if (Get-Process -Name $n -ErrorAction SilentlyContinue) { $left += $n }
}
# Any other registered OpenXR runtime stack: collect install folders from
# HKLM Khronos OpenXR AvailableRuntimes + ActiveRuntime (64 and 32-bit views)
# and stop every process running from those folders, excluding our own tree.
# This covers runtimes we do not know by name (Oculus, Virtual Desktop,
# PICO, Varjo, another Monado, VectorXR, OXFR Bridge, ...).
$root = $PSScriptRoot
for ($i = 0; $i -lt 4; $i++) {
    if ((Test-Path -LiteralPath (Join-Path $root 'hwrx.config.json')) -or
        (Test-Path -LiteralPath (Join-Path $root 'runtime\monado-service.exe'))) { break }
    $parent = Split-Path -Parent $root
    if (-not $parent -or $parent -eq $root) { break }
    $root = $parent
}
$rtDirs = New-Object System.Collections.ArrayList
$availKeys = @(
    'HKLM:\SOFTWARE\Khronos\OpenXR\1\AvailableRuntimes',
    'HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1\AvailableRuntimes'
)
foreach ($k in $availKeys) {
    $item = Get-Item -LiteralPath $k -ErrorAction SilentlyContinue
    if ($item) {
        foreach ($n in $item.GetValueNames()) {
            if (-not $n) { continue }
            if ($n.ToLower().StartsWith($root.ToLower() + '\')) { continue }
            $d = Split-Path -Parent $n
            if ($d -and (-not $rtDirs.Contains($d))) { [void]$rtDirs.Add($d) }
        }
    }
}
foreach ($k in @('HKLM:\SOFTWARE\Khronos\OpenXR\1', 'HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1')) {
    $v = (Get-ItemProperty -LiteralPath $k -Name ActiveRuntime -ErrorAction SilentlyContinue).ActiveRuntime
    if ($v -and (-not $v.ToLower().StartsWith($root.ToLower() + '\'))) {
        $d = Split-Path -Parent $v
        if ($d -and (-not $rtDirs.Contains($d))) { [void]$rtDirs.Add($d) }
    }
}
foreach ($d in $rtDirs) {
    $pre = $d.TrimEnd('\') + '\'
    Get-Process -ErrorAction SilentlyContinue | ForEach-Object {
        $path = $null
        try { $path = $_.Path } catch { }
        if ($path -and ($path.ToLower().StartsWith($pre.ToLower())) -and
            (-not $path.ToLower().StartsWith($root.ToLower() + '\'))) {
            try {
                Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
                Write-Log ("force stopped other OpenXR runtime {0} pid={1} ({2})" -f $_.ProcessName, $_.Id, $d)
            } catch { }
        }
    }
}
# Runtime takeover block list (blocked-runtimes.txt, written by hwrx-guard.exe
# and editable from the control centre). Stop matching processes before the
# runtime starts, including wildcard rules (directory + '*').
$blockFile = Join-Path $root 'blocked-runtimes.txt'
if (Test-Path -LiteralPath $blockFile) {
    $lines = Get-Content -LiteralPath $blockFile -Encoding UTF8 -ErrorAction SilentlyContinue
    foreach ($line in $lines) {
        if (-not $line) { continue }
        $t = $line.TrimStart([char]0xFEFF)
        if ($t.Trim().Length -eq 0 -or $t.TrimStart().StartsWith('#')) { continue }
        $f = $line.Split("`t")
        if ($f.Length -lt 2) { continue }
        $bdir = $f[0].Trim().TrimEnd('\')
        $bexe = $f[1].Trim()
        if (-not $bexe) { continue }
        $pre = if ($bdir -and $bdir -ne '*') { ($bdir + '\').ToLower() } else { '' }
        Get-Process -ErrorAction SilentlyContinue | ForEach-Object {
            $bp = $null
            try { $bp = $_.Path } catch { }
            if (-not $bp) { return }
            $bpl = $bp.ToLower()
            if ($bpl.StartsWith($root.ToLower() + '\')) { return }
            $pn = $_.ProcessName + '.exe'
            $hit = $false
            if ($bexe -eq '*') {
                if ($pre -and $bpl.StartsWith($pre)) { $hit = $true }
            } elseif ($pn -ieq $bexe) {
                if (-not $pre -or $bpl.StartsWith($pre)) { $hit = $true }
            }
            if ($hit) {
                try {
                    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
                    Write-Log ("blocklist stopped {0} pid={1} ({2})" -f $pn, $_.Id, $bdir)
                } catch { }
            }
        }
    }
}

# Make sure the elevated per-user HwrxGuard task exists and (when the runtime
# is already alive) is running. Registration needs admin, which this task has.
$guardExe = Join-Path $root 'tools\guard\hwrx-guard.exe'
if (Test-Path -LiteralPath $guardExe) {
    & schtasks.exe /Query /TN HwrxGuard 2>$null | Out-Null
    if ($LASTEXITCODE -ne 0) {
        try {
            $sid = [System.Security.Principal.WindowsIdentity]::GetCurrent().User.Value
            $xmlPath = Join-Path $env:TEMP ('hwrx-guard-' + $PID + '.xml')
            $xml = @"
<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.2" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <Principals>
    <Principal id="Author">
      <UserId>$sid</UserId>
      <LogonType>InteractiveToken</LogonType>
      <RunLevel>HighestAvailable</RunLevel>
    </Principal>
  </Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <AllowHardTerminate>true</AllowHardTerminate>
    <StartWhenAvailable>true</StartWhenAvailable>
    <RunOnlyIfNetworkAvailable>false</RunOnlyIfNetworkAvailable>
    <IdleSettings>
      <StopOnIdleEnd>false</StopOnIdleEnd>
      <RestartOnIdle>false</RestartOnIdle>
    </IdleSettings>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Enabled>true</Enabled>
    <Hidden>false</Hidden>
    <RunOnlyIfIdle>false</RunOnlyIfIdle>
    <WakeToRun>false</WakeToRun>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <Priority>7</Priority>
  </Settings>
  <Actions Context="Author">
    <Exec>
      <Command>"$guardExe"</Command>
      <Arguments>--root "$root"</Arguments>
    </Exec>
  </Actions>
</Task>
"@
            Set-Content -LiteralPath $xmlPath -Value $xml -Encoding Unicode
            & schtasks.exe /Create /TN HwrxGuard /XML $xmlPath /F 2>$null | Out-Null
            Write-Log ("guard task registered rc={0}" -f $LASTEXITCODE)
            Remove-Item -LiteralPath $xmlPath -Force -ErrorAction SilentlyContinue
        } catch {
            Write-Log ("guard task register failed: " + $_.Exception.Message)
        }
    } else {
        Write-Log 'guard task already registered'
    }
    if (Get-Process monado-service -ErrorAction SilentlyContinue) {
        & schtasks.exe /Run /TN HwrxGuard 2>$null | Out-Null
        Write-Log ("guard task start rc={0}" -f $LASTEXITCODE)
    }
}
if ($left.Count -eq 0) { Write-Log 'done: no conflicts running' }
else { Write-Log ('done: still running ' + ($left -join ',')) }
exit 0