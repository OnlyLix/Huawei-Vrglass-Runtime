# install-openxr.ps1 - make this copy the machine's OpenXR runtime.
#
#   .\install-openxr.ps1              (run as administrator)
#   .\install-openxr.ps1 -Uninstall
#
# What it does:
#   1. writes runtime\openxr_hwrx.json next to the dll (absolute path)
#   2. sets HKLM\SOFTWARE\Khronos\OpenXR\1\ActiveRuntime to that json
#   3. saves the previous value to active-runtime-backup.txt so -Uninstall can
#      put it back
#
# You do NOT need this just to play: every launch option route in README.txt
# uses XR_RUNTIME_JSON, which wins over the registry. Install it only when you
# want native OpenXR games started straight from Steam to find us by default.
param(
    [switch]$Uninstall
)

$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$rt = Join-Path $root 'runtime'
$manifest = Join-Path $rt 'openxr_hwrx.json'
$manifest32 = Join-Path $rt 'openxr_hwrx_x86.json'
$key = 'HKLM:\SOFTWARE\Khronos\OpenXR\1'
$key32 = 'HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1'
$backup = Join-Path $root 'active-runtime-backup.txt'

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host '[hwrx] administrator rights required: open PowerShell as administrator and run this script again'
    exit 1
}

if ($Uninstall) {
    if (Test-Path $backup) {
        $old = (Get-Content $backup -Raw).Trim()
        if ($old) {
            Set-ItemProperty -Path $key -Name 'ActiveRuntime' -Value $old
            Write-Host "[hwrx] ActiveRuntime restored to $old"
        } else {
            Remove-ItemProperty -Path $key -Name 'ActiveRuntime' -ErrorAction SilentlyContinue
            Write-Host '[hwrx] ActiveRuntime removed'
        }
    } else {
        Remove-ItemProperty -Path $key -Name 'ActiveRuntime' -ErrorAction SilentlyContinue
        Write-Host '[hwrx] ActiveRuntime removed (no backup)'
    }
    exit 0
}

$dll = Join-Path $rt 'openxr_monado.dll'
if (-not (Test-Path $dll)) { Write-Host "[hwrx] $dll missing"; exit 1 }
$dll32 = Join-Path $rt 'x86\openxr_monado.dll'

$json = @"
{
    "file_format_version": "1.0.0",
    "runtime": {
        "name": "Huawei XR (Monado)",
        "library_path": "$($dll -replace '\\', '\\')"
    }
}
"@
Set-Content -Path $manifest -Value $json -Encoding ascii
Write-Host "[hwrx] manifest: $manifest"
if (Test-Path $dll32) {
    $json32 = @"
{
    "file_format_version": "1.0.0",
    "runtime": {
        "name": "Huawei XR (Monado x86)",
        "library_path": "$($dll32 -replace '\\', '\\')"
    }
}
"@
    Set-Content -Path $manifest32 -Value $json32 -Encoding ascii
    Write-Host "[hwrx] manifest (32-bit): $manifest32"
}

if (-not (Test-Path $key)) {
    New-Item -Path $key -Force | Out-Null
}
$cur = (Get-ItemProperty -Path $key -Name 'ActiveRuntime' -ErrorAction SilentlyContinue).ActiveRuntime
$curOurs = ($cur -and ($cur -match 'openxr_hwrx\.json$|openxr_monado-dev\.json$'))
if (-not (Test-Path $backup)) {
    if (-not $curOurs) {
        Set-Content -Path $backup -Value ([string]$cur) -Encoding ascii
    } else {
        # Already pointing at our runtime (reinstall over an old copy, or a
        # stale path from one): remember SteamVR from env_paths.txt instead so
        # uninstall has a real runtime to restore.
        $ep = Join-Path $root 'env_paths.txt'
        if (Test-Path $ep) {
            foreach ($line in (Get-Content -LiteralPath $ep -Encoding UTF8)) {
                if ($line -match '^\s*steamvr\s*=\s*(.+?)\s*$') {
                    $sv = Join-Path $Matches[1] 'steamxr_win64.json'
                    if (Test-Path -LiteralPath $sv) {
                        Set-Content -Path $backup -Value $sv -Encoding ascii
                        Write-Host "[hwrx] backup: $sv"
                        break
                    }
                }
            }
        }
    }
}
Set-ItemProperty -Path $key -Name 'ActiveRuntime' -Value $manifest
Write-Host "[hwrx] ActiveRuntime = $manifest"
if (Test-Path $manifest32) {
    if (-not (Test-Path $key32)) {
        New-Item -Path $key32 -Force | Out-Null
    }
    Set-ItemProperty -Path $key32 -Name 'ActiveRuntime' -Value $manifest32
    Write-Host "[hwrx] ActiveRuntime (32-bit) = $manifest32"
}
Write-Host '[hwrx] done; start a game and it will use this runtime'
