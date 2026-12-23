# stop.ps1 - hand the display over cleanly (same path as the control centre's
# "official assistant" button) and stop anything the supervisor missed.
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$sw = Join-Path $root 'tools\hwrx-switch.exe'
if (Test-Path $sw) {
    & $sw --to-official | Out-Null
    [Console]::Out.Flush()
    Write-Host '[hwrx] switched to official assistant (runtime stopped)'
    exit 0
}
Get-Process hwrx-desktop, hwrx-overlay, hwrx-3dof, hwrx-panel, posehost, monado-service -ErrorAction SilentlyContinue |
    Stop-Process -Force -ErrorAction SilentlyContinue
Write-Host '[hwrx] stopped'
