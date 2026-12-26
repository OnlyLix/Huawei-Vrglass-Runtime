# apply-openxr.ps1 - run by the scheduled task HwrxSetOpenXR (highest
# privileges), so hwrx-switch can flip HKLM\...\OpenXR\1\ActiveRuntime without
# a UAC prompt. Reads <root>\openxr.target written by hwrx-switch:
#
#   "runtime"  -> save the current 64/32-bit ActiveRuntime values once per
#                 session (active-runtime-session.txt), then point the 64-bit
#                 view at this copy's runtime\openxr_hwrx.json (x64 DLL) and the
#                 WOW6432Node 32-bit view at runtime\openxr_hwrx_x86.json (x86
#                 DLL). Repeated calls while the session is active keep the
#                 saved original values.
#   "restore"  -> restore both views from active-runtime-session.txt and delete
#                 that file. No backup = no-op (never clobbers another runtime).
#   "steamvr"  -> restore the session when present; otherwise legacy behaviour
#                 (active-runtime-backup.txt / env_paths.txt SteamVR path).
#   "clear"    -> remove ActiveRuntime from both views and discard the session.
#   anything else               -> set the 64-bit view verbatim (full json path).
# The log goes to <root>\openxr_target.log. Safe to run repeatedly.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$log = Join-Path $root 'openxr_target.log'
function Log([string]$m) {
    try { Add-Content -LiteralPath $log -Value ("{0} {1}" -f (Get-Date -Format 'HH:mm:ss'), $m) -Encoding UTF8 } catch { }
}
$keyPath = 'SOFTWARE\Khronos\OpenXR\1'
$tgtFile = Join-Path $root 'openxr.target'
$sessionFile = Join-Path $root 'active-runtime-session.txt'
$legacyBackup = Join-Path $root 'active-runtime-backup.txt'
$oursManifest = Join-Path $root 'runtime\openxr_hwrx.json'
$oursManifest32 = Join-Path $root 'runtime\openxr_hwrx_x86.json'

function Get-View([string]$viewName) {
    if ($viewName -eq 'Registry32') { $view = [Microsoft.Win32.RegistryView]::Registry32 }
    else { $view = [Microsoft.Win32.RegistryView]::Registry64 }
    try {
        $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, $view)
        try {
            $k = $base.OpenSubKey($keyPath, $false)
            if (-not $k) { return @{ Exists = $false; Value = '' } }
            $v = $k.GetValue('ActiveRuntime', $null)
            $k.Close()
            if ($null -eq $v) { return @{ Exists = $false; Value = '' } }
            return @{ Exists = $true; Value = [string]$v }
        } finally { $base.Close() }
    } catch { return @{ Exists = $false; Value = '' } }
}

function Set-View([string]$viewName, [bool]$exists, [string]$value) {
    if ($viewName -eq 'Registry32') { $view = [Microsoft.Win32.RegistryView]::Registry32 }
    else { $view = [Microsoft.Win32.RegistryView]::Registry64 }
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, $view)
    try {
        if ($exists) {
            $k = $base.CreateSubKey($keyPath)
            $k.SetValue('ActiveRuntime', $value, [Microsoft.Win32.RegistryValueKind]::String)
            $k.Close()
        } else {
            $k = $base.OpenSubKey($keyPath, $true)
            if ($k) {
                $k.DeleteValue('ActiveRuntime', $false)
                $k.Close()
            }
        }
    } finally { $base.Close() }
}

function Test-IsOurs([string]$v) {
    if (-not $v) { return $false }
    if ($v -match '(?i)(openxr_hwrx(?:_x86)?|openxr_monado-dev)\.json$') { return $true }
    try {
        $full = [IO.Path]::GetFullPath($v)
        if ($full -ieq [IO.Path]::GetFullPath($oursManifest)) { return $true }
        if ($full -ieq [IO.Path]::GetFullPath($oursManifest32)) { return $true }
    } catch { }
    return $false
}

function Get-SteamFallback([int]$bits) {
    if (Test-Path -LiteralPath $legacyBackup) {
        $b = (Get-Content -LiteralPath $legacyBackup -Raw -ErrorAction SilentlyContinue)
        if ($b) { $b = $b.Trim() }
        if ($b -and -not (Test-IsOurs $b)) {
            if ($bits -eq 64) { return $b }
            $b32 = $b -replace '(?i)steamxr_win64\.json$', 'steamxr_win32.json'
            if ($b32 -ne $b -and (Test-Path -LiteralPath $b32)) { return $b32 }
            if ($b -match '(?i)win32\.json$') { return $b }
        }
    }
    $ep = Join-Path $root 'env_paths.txt'
    if (Test-Path -LiteralPath $ep) {
        foreach ($line in (Get-Content -LiteralPath $ep -Encoding UTF8)) {
            if ($line -match '^\s*steamvr\s*=\s*(.+?)\s*$') {
                $cand = Join-Path $Matches[1] ("steamxr_win{0}.json" -f $bits)
                if (Test-Path -LiteralPath $cand) { return $cand }
            }
        }
    }
    return ''
}

function Read-Session {
    $res = @{}
    if (-not (Test-Path -LiteralPath $sessionFile)) { return $res }
    try { $lines = @(Get-Content -LiteralPath $sessionFile -Encoding UTF8) } catch { return @{} }
    if ($lines.Count -lt 1 -or $lines[0].Trim() -ne 'v1') { return @{} }
    foreach ($ln in $lines) {
        if ($ln -match '^(64|32)\|([01])\|(.*)$') {
            $res[$Matches[1]] = @{ Exists = ($Matches[2] -eq '1'); Value = [string]$Matches[3] }
        }
    }
    if ($res.ContainsKey('64') -and $res.ContainsKey('32')) { return $res }
    return @{}
}

function Write-Session($s64, $s32) {
    $lines = @(
        'v1',
        ('64|{0}|{1}' -f [int][bool]$s64.Exists, [string]$s64.Value),
        ('32|{0}|{1}' -f [int][bool]$s32.Exists, [string]$s32.Value)
    )
    Set-Content -LiteralPath $sessionFile -Value $lines -Encoding UTF8
}

function Restore-Session($s) {
    Set-View 'Registry64' ([bool]$s['64'].Exists) ([string]$s['64'].Value)
    Set-View 'Registry32' ([bool]$s['32'].Exists) ([string]$s['32'].Value)
    Remove-Item -LiteralPath $sessionFile -Force -ErrorAction SilentlyContinue
}

function Show-View($v) {
    if ($v.Exists -and $v.Value) { return $v.Value }
    if ($v.Exists) { return '(set, empty)' }
    return '(unset)'
}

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

    if ($target -eq 'runtime') {
        $manifest = $oursManifest
        $manifest32 = $oursManifest32
        $dll = Join-Path $root 'runtime\openxr_monado.dll'
        $dll32 = Join-Path $root 'runtime\x86\openxr_monado.dll'
        if (-not (Test-Path -LiteralPath $manifest)) {
            if (-not (Test-Path -LiteralPath $dll)) { throw "runtime dll missing: $dll" }
            $json = "{`r`n    `"file_format_version`": `"1.0.0`",`r`n    `"runtime`": {`r`n        `"name`": `"Huawei XR (Monado)`",`r`n        `"library_path`": `"$($dll -replace '\\', '\\')`"`r`n    }`r`n}`r`n"
            Set-Content -LiteralPath $manifest -Value $json -Encoding ascii
        }
        if (-not (Test-Path -LiteralPath $manifest32)) {
            if (-not (Test-Path -LiteralPath $dll32)) { throw "x86 runtime dll missing: $dll32" }
            $json32 = "{`r`n    `"file_format_version`": `"1.0.0`",`r`n    `"runtime`": {`r`n        `"name`": `"Huawei XR (Monado x86)`",`r`n        `"library_path`": `"$($dll32 -replace '\\', '\\')`"`r`n    }`r`n}`r`n"
            Set-Content -LiteralPath $manifest32 -Value $json32 -Encoding ascii
        }

        $cur64 = Get-View 'Registry64'
        $cur32 = Get-View 'Registry32'
        $session = Read-Session
        $anyOurs = (Test-IsOurs $cur64.Value) -or (Test-IsOurs $cur32.Value)
        $svcRunning = (@(Get-Process -Name 'monado-service' -ErrorAction SilentlyContinue).Count -gt 0)
        if ($session.Count -lt 2 -or -not ($anyOurs -or $svcRunning)) {
            # First takeover of this session (or a stale backup from a crashed
            # older session while another runtime is now active): snapshot the
            # real current values. A view already pointing at us is not an
            # original value; fall back to the install-time SteamVR backup.
            $s64 = @{ Exists = [bool]$cur64.Exists; Value = [string]$cur64.Value }
            if (Test-IsOurs $cur64.Value) {
                $fb = Get-SteamFallback 64
                if ($fb) { $s64 = @{ Exists = $true; Value = $fb } } else { $s64 = @{ Exists = $false; Value = '' } }
            }
            $s32 = @{ Exists = [bool]$cur32.Exists; Value = [string]$cur32.Value }
            if (Test-IsOurs $cur32.Value) {
                $fb = Get-SteamFallback 32
                if ($fb) { $s32 = @{ Exists = $true; Value = $fb } } else { $s32 = @{ Exists = $false; Value = '' } }
            }
            Write-Session $s64 $s32
            Log ("target='runtime' snapshot 64={0} 32={1}" -f (Show-View $s64), (Show-View $s32))
        } else {
            Log ("target='runtime' keeping session snapshot 64={0} 32={1}" -f (Show-View $session['64']), (Show-View $session['32']))
        }

        Set-View 'Registry64' $true $manifest
        Set-View 'Registry32' $true $manifest32
        Log ("target='runtime' -> ActiveRuntime 64 = {0}" -f $manifest)
        Log ("target='runtime' -> ActiveRuntime 32 = {0}" -f $manifest32)
        exit 0
    }

    if ($target -eq 'restore') {
        $session = Read-Session
        if ($session.Count -eq 2) {
            Restore-Session $session
            Log ("target='restore' -> 64={0} 32={1}" -f (Show-View $session['64']), (Show-View $session['32']))
        } else {
            Log "target='restore' -> no active session backup"
        }
        exit 0
    }

    if ($target -eq 'clear') {
        Set-View 'Registry64' $false ''
        Set-View 'Registry32' $false ''
        Remove-Item -LiteralPath $sessionFile -Force -ErrorAction SilentlyContinue
        Log "target='clear' -> ActiveRuntime removed (64+32)"
        exit 0
    }

    if ($target -eq 'steamvr') {
        $session = Read-Session
        if ($session.Count -eq 2) {
            Restore-Session $session
            Log ("target='steamvr' -> restored session 64={0} 32={1}" -f (Show-View $session['64']), (Show-View $session['32']))
            exit 0
        }
        # Legacy path (no session snapshot): put the recorded SteamVR runtime
        # back into both views when one is known.
        $v64 = Get-SteamFallback 64
        if ($v64) { Set-View 'Registry64' $true $v64 }
        else { Set-View 'Registry64' $false '' }
        $v32 = Get-SteamFallback 32
        if ($v32) { Set-View 'Registry32' $true $v32 }
        Log ("target='steamvr' -> 64={0} 32={1}" -f $(if ($v64) { $v64 } else { '(unset)' }), $(if ($v32) { $v32 } else { '(unchanged)' }))
        exit 0
    }

    $value = ''
    if ($target) { $value = $target }
    if ($value) {
        Set-View 'Registry64' $true $value
        Log "target='verbatim' -> ActiveRuntime 64 = $value"
    } else {
        Set-View 'Registry64' $false ''
        Log "target='' -> ActiveRuntime 64 removed"
    }
} catch {
    Log ("target='{0}' FAILED: {1}" -f $target, $_.Exception.Message)
    exit 1
}
exit 0