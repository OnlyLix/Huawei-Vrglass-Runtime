# light_panel.ps1 - "Light Glasses" button in the control centre.
#
# The glasses stay powered on the hub even when plugged/unplugged in software
# (PnP disable and IOCTL_USB_HUB_CYCLE_PORT do not cut VBUS; only a physical
# unplug does). The black-screen state is the panel sitting in a display-sleep
# latch: Windows reports DISPLAY2 at 3200x1600@90 but the panel is dark, and a
# physical replug wakes it by re-initialising the display mode.
#
# So this helper wakes the panel without cutting power:
#   1. stop our runtime if it is running (it cannot hold the panel in direct
#      mode across a display mode change);
#   2. run Hmd.dll setPCMode() (official assistant's PC-mode switch);
#   3. run hwrx-light: send the PID_107E HID PC-mode feature report
#      (04 02 0E 01), toggle the panel mode 90Hz -> 70Hz -> 90Hz to wake the
#      display latch, apply EXTEND and force 3200x1600@90.
#
# Runs elevated through the existing HwrxStopConflicts scheduled task (triggered
# by hwrx-panel); can also be started directly from an elevated shell.
param(
    [int]$Timeout = 20
)
$ErrorActionPreference = 'SilentlyContinue'

$tools = $PSScriptRoot
$root = $tools
for ($i = 0; $i -lt 4; $i++) {
    if ((Test-Path -LiteralPath (Join-Path $root 'hwrx.config.json')) -or
        (Test-Path -LiteralPath (Join-Path $root 'runtime\monado-service.exe')) -or
        (Test-Path -LiteralPath (Join-Path $root 'build\src\xrt\targets\service\monado-service.exe'))) {
        break
    }
    $parent = Split-Path -Parent $root
    if (-not $parent -or $parent -eq $root) { break }
    $root = $parent
}

$log = Join-Path $root 'panel_light.log'
function Say([string]$m) {
    $line = '[{0:HH:mm:ss}] {1}' -f (Get-Date), $m
    try { Add-Content -LiteralPath $log -Value $line -Encoding UTF8 } catch { }
    try { Write-Host $line } catch { }
}
function Find-Tool([string]$relA, [string]$relB) {
    $a = Join-Path $root $relA
    if (Test-Path -LiteralPath $a) { return $a }
    $b = Join-Path $root $relB
    if (Test-Path -LiteralPath $b) { return $b }
    return $null
}

# Fresh run: do not let a previous run's OK line be read as this run's result.
try { if (Test-Path -LiteralPath $log) { Clear-Content -LiteralPath $log -ErrorAction Stop } } catch { }
Say 'light: start'

# 1. Our compositor cannot hold the panel across a display mode change.
#    Stop the runtime politely (keeping this control centre alive) if running.
if (Get-Process -Name 'monado-service' -ErrorAction SilentlyContinue) {
    $sw = Find-Tool 'tools\hwrx-switch.exe' 'tools\switch\hwrx-switch.exe'
    if ($sw) {
        Say 'light: stopping runtime before panel wake'
        & $sw --cleanup-runtime --keep-panel *>> $log
        Say ('light: cleanup exit={0}' -f $LASTEXITCODE)
    } else {
        Say 'light: hwrx-switch.exe missing, stopping monado-service/posehost'
        Get-Process -Name 'monado-service', 'posehost', 'hwrx-overlay', 'hwrx-desktop' -ErrorAction SilentlyContinue |
            ForEach-Object { try { $_.CloseMainWindow() | Out-Null } catch { } }
        Start-Sleep -Milliseconds 700
        Get-Process -Name 'monado-service', 'posehost', 'hwrx-overlay', 'hwrx-desktop' -ErrorAction SilentlyContinue |
            ForEach-Object { try { Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue } catch { } }
    }
    Start-Sleep -Milliseconds 800
}

# 2. Official assistant sequence: Hmd.dll setPCMode(), then hwrx-light.
Say 'light: official light sequence (pcmode -> hwrx-light)'

$pcm = Find-Tool 'tools\light\hwrx-pcmode.exe' 'tools\hwrx-pcmode.exe'
if ($pcm) {
    $hmd = $null
    $adFile = Join-Path $root 'assistant_dir.txt'
    if (Test-Path -LiteralPath $adFile) {
        $ad = (Get-Content -LiteralPath $adFile -Encoding UTF8 -TotalCount 1)
        if ($ad) {
            $ad = $ad.Trim()
            foreach ($c in @((Join-Path $ad 'pcCastScreen\Hmd.dll'),
                             (Join-Path $ad 'steamVRDriver\huaweiVR\bin\win64\Hmd.dll'))) {
                if (Test-Path -LiteralPath $c) { $hmd = $c; break }
            }
        }
    }
    if (-not $hmd) {
        $epFile = Join-Path $root 'env_paths.txt'
        if (Test-Path -LiteralPath $epFile) {
            $line = Get-Content -LiteralPath $epFile -Encoding UTF8 | Where-Object { $_ -match '^assistant=' } | Select-Object -First 1
            if ($line) {
                $ad = $line.Substring($line.IndexOf('=') + 1).Trim()
                foreach ($c in @((Join-Path $ad 'pcCastScreen\Hmd.dll'),
                                 (Join-Path $ad 'steamVRDriver\huaweiVR\bin\win64\Hmd.dll'))) {
                    if (Test-Path -LiteralPath $c) { $hmd = $c; break }
                }
            }
        }
    }
    if ($hmd) {
        $env:HWRX_HMD = $hmd
        Say ('light: pcmode using Hmd.dll={0}' -f $hmd)
    } else {
        Remove-Item Env:HWRX_HMD -ErrorAction SilentlyContinue
    }
    & $pcm --quiet *>> $log
    Say ('light: pcmode exit={0}' -f $LASTEXITCODE)
} else {
    Say 'light: hwrx-pcmode.exe missing, relying on hwrx-light'
}

$light = Find-Tool 'tools\light\hwrx-light.exe' 'tools\hwrx-light.exe'
if (-not $light) {
    Say '[light] TIMEOUT: hwrx-light.exe missing'
    exit 7
}
& $light --timeout $Timeout *>> $log
$code = $LASTEXITCODE
if ($code -eq 0) {
    Say '[light] OK: panel awake at 3200x1600@90'
} else {
    Say ('[light] TIMEOUT: exit={0}' -f $code)
}
exit $code