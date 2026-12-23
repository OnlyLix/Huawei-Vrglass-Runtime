# apply-openxr.ps1 - run by the scheduled task HwrxSetOpenXR (highest
# privileges), so hwrx-switch can flip HKLM\...\OpenXR\1\ActiveRuntime without
# a UAC prompt. Reads <root>\openxr.target written by hwrx-switch:
#   "runtime"  -> this copy's runtime\openxr_hwrx.json (created on demand)
#   "steamvr"  -> the value saved in active-runtime-backup.txt, else
#                 env_paths.txt steamvr=\...\steamxr_win64.json, else removed
#   "clear"    -> remove the value
#   anything else               -> set verbatim (a full path to a json)
# The log goes to <root>\openxr_target.log. Safe to run repeatedly.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$log = Join-Path $root 'openxr_target.log'
function Log([string]$m) {
    try { Add-Content -LiteralPath $log -Value ("{0} {1}" -f (Get-Date -Format 'HH:mm:ss'), $m) -Encoding UTF8 } catch { }
}
$key = 'HKLM:\SOFTWARE\Khronos\OpenXR\1'
$tgtFile = Join-Path $root 'openxr.target'
try {
    $target = ''
    if (Test-Path -LiteralPath $tgtFile) {
        # hwrx-switch writes ASCII now; older builds may have written UTF-16.
        $bytes = [System.IO.File]::ReadAllBytes($tgtFile)
        if ($bytes.Length -ge 2 -and $bytes[0] -eq 0xFF -and $bytes[1] -eq 0xFE) {
            $target = [System.Text.Encoding]::Unicode.GetString($bytes, 2, $bytes.Length - 2)
        } else {
            $target = [System.Text.Encoding]::Default.GetString($bytes)
        }
    }
    $target = $target.Trim([char]0, ' ', "`r", "`n", "`t")
    if (-not (Test-Path -LiteralPath $key)) { New-Item -Path $key -Force | Out-Null }
    $value = $null   # $null = remove the value
    switch ($target) {
        'clear' { $value = $null; break }
        'runtime' {
            $manifest = Join-Path $root 'runtime\openxr_hwrx.json'
            $dll = Join-Path $root 'runtime\openxr_monado.dll'
            if (-not (Test-Path -LiteralPath $manifest)) {
                if (-not (Test-Path -LiteralPath $dll)) { throw "runtime dll missing: $dll" }
                $json = "{`r`n    `"file_format_version`": `"1.0.0`",`r`n    `"runtime`": {`r`n        `"name`": `"Huawei XR (Monado)`",`r`n        `"library_path`": `"$($dll -replace '\\', '\\')`"`r`n    }`r`n}`r`n"
                Set-Content -LiteralPath $manifest -Value $json -Encoding ascii
            }
            $value = $manifest
            break
        }
        'steamvr' {
            $backup = Join-Path $root 'active-runtime-backup.txt'
            $cur = ''
            try { $cur = [string](Get-ItemProperty -Path $key -Name 'ActiveRuntime' -ErrorAction SilentlyContinue).ActiveRuntime } catch { }
            $candidates = @()
            if (Test-Path -LiteralPath $backup) {
                $b = (Get-Content -LiteralPath $backup -Raw -ErrorAction SilentlyContinue)
                if ($b) { $candidates += $b.Trim() }
            }
            $ep = Join-Path $root 'env_paths.txt'
            if (Test-Path -LiteralPath $ep) {
                foreach ($line in (Get-Content -LiteralPath $ep -Encoding UTF8)) {
                    if ($line -match '^\s*steamvr\s*=\s*(.+?)\s*$') {
                        $candidates += (Join-Path $Matches[1] 'steamxr_win64.json')
                    }
                }
            }
            # never "restore" our own manifest back into place
            $ours = @((Join-Path $root 'runtime\openxr_hwrx.json'), (Join-Path $root 'build\openxr_monado-dev.json'),
                      (Join-Path $root 'build\src\xrt\targets\openxr\openxr_monado-dev.json'))
            $value = $candidates | Where-Object {
                $_ -and ($ours -notcontains $_) -and ($_ -notmatch 'openxr_monado-dev\.json$|openxr_hwrx\.json$')
            } | Select-Object -First 1
            if (-not $value) { $value = $null }
            break
        }
        default {
            if ($target) { $value = $target }
            break
        }
    }
    if ($value) {
        Set-ItemProperty -Path $key -Name 'ActiveRuntime' -Value $value
        Log "target='$target' -> ActiveRuntime = $value"
    } else {
        Remove-ItemProperty -Path $key -Name 'ActiveRuntime' -ErrorAction SilentlyContinue
        Log "target='$target' -> ActiveRuntime removed"
    }
} catch {
    Log ("target='{0}' FAILED: {1}" -f $target, $_.Exception.Message)
    exit 1
}
exit 0