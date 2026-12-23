# register-openxr-task.ps1 - (re)create the scheduled task HwrxSetOpenXR that
# runs apply-openxr.ps1 with highest privileges. hwrx-switch triggers it with
#   schtasks /Run /TN HwrxSetOpenXR
# so it can flip HKLM\...\OpenXR\1\ActiveRuntime without a UAC prompt.
# Needs an elevated shell (the installer runs it after elevating itself).
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$apply = Join-Path $tools 'apply-openxr.ps1'
if (-not (Test-Path -LiteralPath $apply)) { Write-Host "[hwrx] missing $apply"; exit 1 }
$ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
$user = "$env:USERDOMAIN\$env:USERNAME"
$action = New-ScheduledTaskAction -Execute $ps -Argument ('-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "' + $apply + '"')
$principal = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -Hidden `
    -MultipleInstances IgnoreNew -ExecutionTimeLimit (New-TimeSpan -Minutes 1)
Register-ScheduledTask -TaskName 'HwrxSetOpenXR' -Action $action -Principal $principal -Settings $settings `
    -Description 'HWvrglass Runtime: switch OpenXR ActiveRuntime (called by hwrx-switch)' -Force | Out-Null
Write-Host "[hwrx] task HwrxSetOpenXR registered -> $apply"
exit 0