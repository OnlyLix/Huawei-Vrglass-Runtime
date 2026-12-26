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
if ($left.Count -eq 0) { Write-Log 'done: no conflicts running' }
else { Write-Log ('done: still running ' + ($left -join ',')) }
exit 0