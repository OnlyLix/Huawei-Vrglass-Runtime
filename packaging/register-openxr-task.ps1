# register-openxr-task.ps1 - (re)create the elevated scheduled tasks used by
# the control centre:
#   HwrxSetOpenXR     - runs apply-openxr.ps1 (HKLM ActiveRuntime switch)
#   HwrxStopConflicts - runs stop-conflicts.ps1 (close elevated official
#                       assistant + SteamVR without a UAC prompt)
# hwrx-switch triggers HwrxSetOpenXR with schtasks /Run /TN HwrxSetOpenXR;
# hwrx-panel triggers HwrxStopConflicts with schtasks /Run /TN HwrxStopConflicts.
# Needs an elevated shell (the installer runs it after elevating itself).
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$apply = Join-Path $tools 'apply-openxr.ps1'
$stop = Join-Path $tools 'stop-conflicts.ps1'
if (-not (Test-Path -LiteralPath $apply)) { Write-Host "[hwrx] missing $apply"; exit 1 }
if (-not (Test-Path -LiteralPath $stop)) { Write-Host "[hwrx] missing $stop"; exit 1 }
$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$user = "$env:USERDOMAIN\$env:USERNAME"
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -Hidden `
    -MultipleInstances IgnoreNew -ExecutionTimeLimit (New-TimeSpan -Minutes 1)
$action = New-ScheduledTaskAction -Execute $ps -Argument ('-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "' + $apply + '"')
Register-ScheduledTask -TaskName 'HwrxSetOpenXR' -Action $action -Principal $principal -Settings $settings `
    -Description 'HWvrglass Runtime: switch OpenXR ActiveRuntime (called by hwrx-switch)' -Force | Out-Null
$action2 = New-ScheduledTaskAction -Execute $ps -Argument ('-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "' + $stop + '"')
Register-ScheduledTask -TaskName 'HwrxStopConflicts' -Action $action2 -Principal $principal -Settings $settings `
    -Description 'HWvrglass Runtime: close official assistant and SteamVR before starting runtime (called by hwrx-panel)' -Force | Out-Null
Write-Host "[hwrx] task HwrxSetOpenXR registered -> $apply"
Write-Host "[hwrx] task HwrxStopConflicts registered -> $stop"
exit 0