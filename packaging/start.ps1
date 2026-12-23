# start.ps1 - compatibility wrapper.  The real startup path (guard, pcmode,
# posehost, monado-service, hwrx-3dof, panel, overlay desktop+menu) lives in
# run_runtime.ps1.
#   .\start.ps1                 start the runtime stack
#   .\start.ps1 -Game 620980   also launch that Steam app id
param(
    [int]$Game = 0,
    [switch]$NoDesktop
)
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'run_runtime.ps1')
if ($LASTEXITCODE -ne 0) { Write-Host "[hwrx] run_runtime failed ($LASTEXITCODE)"; exit $LASTEXITCODE }
if ($Game -gt 0) { Start-Process "steam://rungameid/$Game" }
Write-Host '[hwrx] ready'
