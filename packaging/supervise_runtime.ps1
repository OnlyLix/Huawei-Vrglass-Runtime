param(
    [Parameter(Mandatory = $true)][int]$ServiceId,
    [string]$ExtraPids = ''
)
# 运行时守护：等 monado-service 退出（不管是切换器强杀，还是用户点窗口 X
# 触发的优雅退出），再把本次启动的 posehost / 桌面镜像 / 控制中心按 PID 收掉。
# 单独成一个进程，是为了让 run_runtime.ps1 自己立刻返回——切换器是阻塞调用它的，
# 脚本不返回会把 VR→XR 的移交一直拖到超时。
# 位置有两种：开发树 <monado>\tools\panel\ 与便携包根 <pkg>\（run_runtime.ps1 在根）。
function Find-Root {
    $p = $PSScriptRoot
    for ($i = 0; $i -lt 4 -and $p; $i++) {
        if (Test-Path (Join-Path $p 'build\src\xrt\targets\service\monado-service.exe')) { return $p }
        if (Test-Path (Join-Path $p 'runtime\monado-service.exe')) { return $p }
        $p = Split-Path -Parent $p
    }
    return (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent)
}
$M = Find-Root
$guard = Join-Path $M 'panel_guard.log'

function Note([string]$msg) {
    $line = '{0:HH:mm:ss.fff} {1}' -f (Get-Date), $msg
    Add-Content -Path $guard -Value $line -Encoding UTF8 -ErrorAction SilentlyContinue
}

while (Get-Process -Id $ServiceId -ErrorAction SilentlyContinue) {
    Start-Sleep -Milliseconds 500
}

$killed = @()
foreach ($raw in ($ExtraPids -split ',')) {
    if (-not $raw) { continue }
    $id = 0
    if (-not [int]::TryParse($raw, [ref]$id)) { continue }
    if (Get-Process -Id $id -ErrorAction SilentlyContinue) {
        Stop-Process -Id $id -Force -ErrorAction SilentlyContinue
        $killed += $id
    }
}
# 不管 monado-service 是被切换器优雅停掉、被强杀还是自己崩溃，运行时段结束
# 后都把启动前保存的 OpenXR ActiveRuntime（64/32 两个视图）还原，避免我们退出
# 后系统默认运行时还停在已关闭的本运行时上，也避免盖掉用户原来的运行时。
# hwrx-switch --restore-runtime 在会话备份不存在时是 no-op，和 panel/切换器的
# restore 并发调用也安全。
$sw = Join-Path $M 'tools\hwrx-switch.exe'
if (-not (Test-Path -LiteralPath $sw)) { $sw = Join-Path $M 'tools\switch\hwrx-switch.exe' }
if (Test-Path -LiteralPath $sw) {
    try {
        $sp = Start-Process -FilePath $sw -ArgumentList '--restore-runtime' -WindowStyle Hidden -PassThru -Wait
        Note ("active runtime restore: hwrx-switch --restore-runtime rc={0}" -f $sp.ExitCode)
    } catch {
        Note ("active runtime restore: failed to launch hwrx-switch: {0}" -f $_.Exception.Message)
    }
}
Note ("service exited: posehost / desktop / panel stopped (supervisor; service={0} killed={1})" -f $ServiceId, ($killed -join ' '))