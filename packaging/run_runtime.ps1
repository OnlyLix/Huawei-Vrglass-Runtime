# Start the runtime the way the panel wants it: guard the display, stop the old
# instance gracefully, then pose host, service, desktop mode.
#
# Why the guard exists: our compositor takes the glasses panel in direct mode.
# If the previous instance is killed with TerminateProcess, the panel's DP sink
# can be left un-attachable, Windows drops it to CM_PROB_PHANTOM and even the
# official assistant stops working until the link is power cycled. So:
#   1. refuse to start when the panel is not on the desktop,
#   2. stop the old instance politely and give it time to release the output,
#   3. if the panel disappeared during the stop, recover it before continuing.
param(
	[switch]$SkipGuard,
	[switch]$Force,
	[int]$BootPanelPid = 0
)

# Everything below is located from this script's own folder, so the same file
# works from the dev tree (<monado>\tools\panel\run_runtime.ps1) and from the
# root of a copied package (<anywhere>\run_runtime.ps1) with no edit.
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

function Find-Root {
	$d1 = Split-Path -Parent $here
	$d2 = Split-Path -Parent $d1
	foreach ($c in @($here, $d1, $d2)) {
		if (Test-Path (Join-Path $c 'build\src\xrt\targets\service\monado-service.exe')) { return $c }
		if (Test-Path (Join-Path $c 'runtime\monado-service.exe')) { return $c }
	}
	return $d2
}

$M = Find-Root
$log = Join-Path $M 'panel_guard.log'

$portable = Test-Path (Join-Path $M 'runtime\monado-service.exe')
if ($portable) {
	$svc      = Join-Path $M 'runtime\monado-service.exe'
	$rtdir    = Join-Path $M 'runtime'
	$pose     = Join-Path $M 'runtime\posehost.exe'
	$manifest = Join-Path $M 'runtime\openxr_hwrx.json'
	$manifest32 = Join-Path $M 'runtime\openxr_hwrx_x86.json'
	$desk     = Join-Path $M 'tools\hwrx-desktop.exe'
	$ovl      = Join-Path $M 'tools\hwrx-overlay.exe'
	$reset    = Join-Path $M 'tools\hwrx-display-reset.ps1'
} else {
	$svc      = Join-Path $M 'build\src\xrt\targets\service\monado-service.exe'
	$rtdir    = Join-Path $M 'build\src\xrt\targets\service'
	$pose     = Join-Path $M 'fakehost\posehost.exe'
	$manifest = Join-Path $M 'build\openxr_monado-dev.json'
	$manifest32 = $manifest
	$desk     = Join-Path $M 'tools\desktop\hwrx-desktop.exe'
	$ovl      = Join-Path $M 'tools\overlay\hwrx-overlay.exe'
	$reset    = Join-Path $M 'tools\switch\hwrx-display-reset.ps1'
}

function Get-ProgramBases {
	$bases = New-Object System.Collections.Generic.List[string]
	foreach ($b in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
		if ($b -and -not $bases.Contains($b)) { $bases.Add($b) }
	}
	foreach ($drv in @(Get-PSDrive -PSProvider FileSystem -ErrorAction SilentlyContinue)) {
		if (-not $drv.Root -or $drv.Root -notmatch '^[A-Za-z]:\\$') { continue }
		foreach ($leaf in @('Program Files', 'Program Files (x86)')) {
			$b = Join-Path $drv.Root $leaf
			if (-not $bases.Contains($b)) { $bases.Add($b) }
		}
	}
	return $bases
}

# Native binaries resolve some files on their own with a dev-tree default
# (dev tree ...). Point them at this package root so a copied package
# works anywhere without edits; in the dev tree these resolve to the same
# files as the defaults.
$env:HWRX_STATE_FILE = Join-Path $M 'hwrx.desktop.state'
$env:HWRX_CONFIG_JSON = Join-Path $M 'hwrx.config.json'
# Tell monado-service where posehost.exe lives: the 6DoF hot-plug restart in
# huawei_shm.c kills the old posehost and starts a new one, and without this
# it only looks next to monado-service.exe (which works in the portable
# package, where both sit in runtime\, but not in the dev tree where posehost
# is in fakehost\). Missing it left the head pose frozen after a kit replug.
$env:HWRX_POSEHOST_EXE = $pose
if ($portable) {
	# The loader manifest must name this copy's DLL, wherever the package lives.
	$dllJson = (Join-Path $rtdir 'openxr_monado.dll') -replace '\\', '\\'
	$mj = "{`r`n    `"file_format_version`": `"1.0.0`",`r`n    `"runtime`": {`r`n        `"name`": `"Huawei XR (Monado)`",`r`n        `"library_path`": `"$dllJson`"`r`n    }`r`n}`r`n"
	Set-Content -LiteralPath $manifest -Value $mj -Encoding ascii
}

function Write-Guard([string]$msg) {
	$line = '{0} {1}' -f (Get-Date -Format 'HH:mm:ss.fff'), $msg
	Add-Content -LiteralPath $log -Value $line -Encoding UTF8
	Write-Host $line
}

# 管理员权限保护：提升权限的进程里 Windows Vulkan loader 会忽略
# VK_DRIVER_FILES / VK_ICD_FILENAMES，只读 HKLM\SOFTWARE\Khronos\Vulkan\Drivers；
# 系统未注册驱动项时枚举不到任何设备，运行时会在 Vulkan 初始化失败并被看护
# 反复拉起。这里在停止任何旧进程之前直接拒绝启动，控制中心也会以普通权限为准。
$isElevated = $false
try {
	$isElevated = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
		[Security.Principal.WindowsBuiltInRole]::Administrator)
} catch {}
if ($isElevated) {
	Write-Guard 'blocked: 当前为管理员权限；Vulkan loader 会忽略显卡 ICD 配置，无法枚举显卡。请关闭控制中心并以普通权限重新打开。'
	Write-Host '当前为管理员权限：请关闭控制中心，改用普通权限重新打开后再启动运行时。'
	exit 8
}

# ---------------------------------------------------------------------------
# 日志容量上限
#
# 诊断日志（panel_guard / watch / switch / crash / oxr_err ...）都是"追加写、
# 永不轮转"的风格：一次运行几 KB，量不大，但没有上界就是长期隐患——尤其
# oxr_err.log，一旦开着 HWRX_OXR_DIAG 又有应用每帧报错，能到几 MB/分钟。
#
# 这里只在启动前做一次"超限就只留尾部"，不动任何写入方：写日志的进程
# 一行代码都不用改。裁剪时从第一个换行之后切，避免留下半行；被裁剪的文件
# 首行会写一条说明，排障时能看出"前面的内容被丢过"。
# ---------------------------------------------------------------------------
function Limit-Log([string]$path, [int]$maxKB = 1024, [int]$keepKB = 256) {
	if ([string]::IsNullOrEmpty($path)) { return }
	$item = Get-Item -LiteralPath $path -ErrorAction SilentlyContinue
	if ($null -eq $item) { return }
	if ($item.Length -le ([int64]$maxKB * 1024)) { return }

	$len = $item.Length
	$start = [Math]::Max([int64]0, $len - ([int64]$keepKB * 1024))
	$buf = $null
	$read = 0
	$fs = $null
	try {
		# 读的时候允许别人继续写（supervise 可能在别的会话里还开着这个文件）
		$fs = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
		[void]$fs.Seek($start, [IO.SeekOrigin]::Begin)
		$buf = New-Object byte[] ([int]($len - $start))
		while ($read -lt $buf.Length) {
			$k = $fs.Read($buf, $read, $buf.Length - $read)
			if ($k -le 0) { break }
			$read += $k
		}
	} catch {
		return
	} finally {
		if ($null -ne $fs) { $fs.Dispose() }
	}

	if ($read -le 0) { return }
	# 跳到第一个换行之后：0x0A 是单字节，从这里开始的 UTF-8 解码不会切坏汉字
	$off = 0
	for ($i = 0; $i -lt $read; $i++) {
		if ($buf[$i] -eq 10) { $off = $i + 1; break }
	}
	$body = [Text.Encoding]::UTF8.GetString($buf, $off, $read - $off)
	$stamp = Get-Date -Format 'yyyy-MM-dd HH:mm:ss'
	$head = '===== 日志已裁剪 ' + $stamp + '：原 ' + [math]::Round($len / 1KB, 0) + ' KB，仅保留尾部 ' + [math]::Round($keepKB / 1, 0) + ' KB =====' + "`r`n"
	try {
		[IO.File]::WriteAllText($path, ($head + $body), (New-Object Text.UTF8Encoding($false)))
	} catch {
		# 文件被独占（例如另一个会话正在写）就放弃这次裁剪，下次启动再试
	}
}

# 启动前统一过一遍。按"文件名 + 已知目录"找，而不是写死每个路径：这些日志
# 有的落在包根，有的落在自己 exe 旁边（hwrx-switch、hwrx-pcmode、hwrx-3dof），
# 目录列表取包根 + runtime\ + tools\ 及 tools\ 下每个工具目录，一次列目录就够，
# 不做全树递归（那要多花 100 ms 以上，直通运行时不值得）。
function Trim-Logs([string]$root) {
	# 需要限容的日志文件名。都在这里显式列出：不去猜"哪个 .log 是垃圾"，
	# 因为用户自己放的日志不该被我们裁掉。
	$logNames = @('panel_guard.log', 'watch.log', 'panel_pose.log', 'panel_runtime.log',
	              'panel_supervisor.log', 'panel_supervisor.err.log', 'panel_cf20.log',
	              'openxr_target.log', 'display_reset.log', 'hwrx_space.log',
	              'hwrx-pcmode.log', 'hwrx-3dof.log', 'hwrx-switch.log')
	$logDirs = New-Object System.Collections.Generic.List[string]
	foreach ($d in @($root, (Join-Path $root 'runtime'), (Join-Path $root 'tools'))) {
		if (Test-Path -LiteralPath $d) { $logDirs.Add($d) }
	}
	$toolDir = Join-Path $root 'tools'
	if (Test-Path -LiteralPath $toolDir) {
		foreach ($td in @(Get-ChildItem -LiteralPath $toolDir -Directory -ErrorAction SilentlyContinue)) {
			$logDirs.Add($td.FullName)
		}
	}
	foreach ($d in $logDirs) {
		foreach ($f in @(Get-ChildItem -LiteralPath $d -File -ErrorAction SilentlyContinue)) {
			if ($logNames -contains $f.Name) { Limit-Log $f.FullName }
		}
	}
}

# Note: Trim-Logs runs AFTER stopping the old instance (below). Several logs
# (watch.log, panel_runtime.log, panel_pose.log) are held open by the running
# processes, so trimming before they exit silently fails on every restart.

# ---------------------------------------------------------------------------
# OpenXR 默认运行时自愈
#
# Steam 直接启动的 OpenXR 游戏不看我们的环境变量，只看
# HKLM\SOFTWARE\Khronos\OpenXR\1\ActiveRuntime。装了另一个运行时后，那个值
# 会被它们改走，于是「运行时明明起来了，游戏却进了别人家」。
#
# 每次启动本运行时都读一遍 64 位与 32 位两个视图：
#   - 两个都是我们：什么都不做；
#   - 有一个不是我们：记日志，然后交给 hwrx-switch --sync-openxr 通过提权计划任务
#     写回（用户刚刚主动启动了我们的运行时，这一下属于「自愈」，不是抢）；
#   - 想关掉这个行为：hwrx.config.json 里写 "reclaim_on_openxr_start": false。
# 32 位视图是另一份物理键（WOW6432Node），只写 64 位时 32 位游戏仍旧进别人家。
# 开发树（没有 runtime\monado-service.exe）只报告，不写系统默认值。
# ---------------------------------------------------------------------------
function Read-ActiveRuntimeView([string]$view) {
	try {
		$base = [Microsoft.Win32.RegistryKey]::OpenBaseKey(
			[Microsoft.Win32.RegistryHive]::LocalMachine, $view)
		$k = $base.OpenSubKey('SOFTWARE\Khronos\OpenXR\1')
		if (-not $k) { $base.Close(); return '' }
		$v = $k.GetValue('ActiveRuntime', '')
		$k.Close(); $base.Close()
		if ($null -eq $v) { return '' }
		return [string]$v
	} catch { return '' }
}

function Test-IsOurs([string]$p, [string]$want) {
	if (-not $p) { return $false }
	try { return ([IO.Path]::GetFullPath($p) -ieq [IO.Path]::GetFullPath($want)) } catch { return $false }
}

function Get-LocalFlag {
	param([string]$key, [bool]$default)
	# 从 hwrx.config.json 里按名字找开关，不依赖它的层级结构：面板保存时会
	# 重写整个文件，把不认识的结构当成不存在比猜结构更安全。
	$f = Join-Path $M 'hwrx.config.json'
	if (-not (Test-Path $f)) { return $default }
	try {
		$txt = Get-Content -LiteralPath $f -Raw
		$cfgMatch = [regex]::Match($txt, '"' + [regex]::Escape($key) + '"\s*:\s*(true|false)')
		if ($cfgMatch.Success) { return ($cfgMatch.Groups[1].Value -eq 'true') }
	} catch { }
	return $default
}

function Invoke-OpenXrSelfHeal {
	$want = [IO.Path]::GetFullPath($manifest)
	$want32 = [IO.Path]::GetFullPath($manifest32)
	$v64 = Read-ActiveRuntimeView 'Registry64'
	$v32 = Read-ActiveRuntimeView 'Registry32'
	$o64 = Test-IsOurs $v64 $want
	$o32 = Test-IsOurs $v32 $want32
	$sess = Join-Path $M 'active-runtime-session.txt'
	if ($o64 -and $o32 -and (Test-Path -LiteralPath $sess)) {
		Write-Guard 'openxr: 64/32 两个视图都指向本副本且有会话快照，无需处理'
		return
	}
	if ($o64 -and $o32 -and -not (Test-Path -LiteralPath $sess)) {
		# Usually a previous session crashed before restoring: keep the
		# takeover and recreate the snapshot so this exit can restore too.
		Write-Guard 'openxr: 64/32 都是本副本但缺少会话快照，重建快照以便退出时还原'
	}
	Write-Guard ("openxr: 被改走 64={0} 32={1}" -f `
		$(if ($v64) { $v64 } else { '<未设置>' }), $(if ($v32) { $v32 } else { '<未设置>' }))

	if (-not $portable) {
		Write-Guard 'openxr: 开发树不写系统默认运行时（只报告），需要时用 hwrx-switch --sync-openxr 手动写'
		return
	}
	if (-not (Get-LocalFlag 'reclaim_on_openxr_start' $true)) {
		Write-Guard 'openxr: reclaim_on_openxr_start=false，按配置不自动改回'
		return
	}
	$sw = Join-Path $M 'tools\hwrx-switch.exe'
	if (-not (Test-Path $sw)) { $sw = Join-Path $M 'tools\switch\hwrx-switch.exe' }
	if (-not (Test-Path $sw)) {
		Write-Guard 'openxr: 找不到 hwrx-switch.exe，无法自愈（控制中心里有一键恢复按钮）'
		return
	}
	# GUI 子系统的 exe 用 & 调用不会等待，$LASTEXITCODE 也取不到本次的值；
	# 必须 Start-Process -Wait 后读 ExitCode。
	try {
		$sp = Start-Process -FilePath $sw -ArgumentList '--sync-openxr' -WindowStyle Hidden -PassThru -Wait
		$rc = $sp.ExitCode
	} catch {
		Write-Guard ("openxr: 启动 hwrx-switch 失败: {0}" -f $_.Exception.Message)
		return
	}
	$n64 = Read-ActiveRuntimeView 'Registry64'
	$n32 = Read-ActiveRuntimeView 'Registry32'
	Write-Guard ("openxr: 自愈 rc={0} 64={1} 32={2}" -f $rc,
		$(if ($n64) { $n64 } else { '<未设置>' }), $(if ($n32) { $n32 } else { '<未设置>' }))
	if ($rc -ne 0) {
		Write-Guard 'openxr: 自愈失败，多半是提权计划任务 HwrxSetOpenXR 不在；控制中心点「恢复为 VRGlass」'
	}
}

function Get-PanelState {
	# Returns a small object describing whether the glasses panel is a normal
	# monitor right now. 原生 USB-C / DisplayPort 链路报告 tech=10，
	# 使用 HDMI 转 Type-C 转接时同一块 HWV0003 面板会报告 tech=5（HDMI），
	# 两者都属于正常挂载的显示器，不能只认 DisplayPort。
	# 同一块眼镜在换卡/转接后可能留下多个 DISPLAY\HWV0003 实例，其中旧实例
	# 是 CM_PROB_PHANTOM，不能直接取第一个；优先取 Status=OK 的现役实例。
	$devs = @(Get-PnpDevice -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceId -match 'DISPLAY\\HWV0003' })
	$dev = $devs | Where-Object { $_.Status -eq 'OK' } | Select-Object -First 1
	if (-not $dev) {
		$dev = $devs | Where-Object { $_.Problem -ne 'CM_PROB_PHANTOM' } | Select-Object -First 1
	}
	if (-not $dev) { $dev = $devs | Select-Object -First 1 }
	$conn = Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorConnectionParams -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceName -match 'HWV0003' } | Select-Object -First 1
	$screens = @([System.Windows.Forms.Screen]::AllScreens)
	[pscustomobject]@{
		Present = ($dev -ne $null -and $dev.Status -eq 'OK')
		Problem = if ($dev) { $dev.Problem } else { 'missing' }
		Tech    = if ($conn) { [int]$conn.VideoOutputTechnology } else { -1 }
		Active  = if ($conn) { [bool]$conn.Active } else { $false }
		Screens = $screens.Count
	}
}

function Test-PanelReady {
	# 眼镜面板已正常挂在桌面上即可启动。不同显卡/转接方式（NVIDIA/AMD、原生 DP、
	# HDMI/DP 转 Type-C、AMD 驱动 WMI 缺项等）报告的 VideoOutputTechnology 可能
	# 为 4/5/10/11，也可能缺失（-1）或其它值；这里不再用输出技术白名单误杀
	# 正常挂载的面板。若 PnP 只残留 CM_PROB_PHANTOM 旧实例，但 WMI 连接参数明确
	# 报告该面板 Active=True（AMD 独显/转接环境可能出现），也视为在位。
	# 是否真正作为活动显示输出由后续 --check-output 校验。
	param($Panel)
	if ($null -eq $Panel) { return $false }
	if ($Panel.Present) { return $true }
	return [bool]$Panel.Active
}

function Restore-PanelViaAssistant {
	# After a runtime hijack (e.g. SteamVR took ActiveRuntime) the glasses panel
	# can drop off the bus as CM_PROB_PHANTOM. A display reset does not bring it
	# back, but starting the official assistant re-enumerates HWV0003; once the
	# monitor is back we close the assistant again and continue with our stack.
	$cands = New-Object System.Collections.ArrayList
	$epFile = Join-Path $M 'env_paths.txt'
	if (Test-Path -LiteralPath $epFile) {
		foreach ($line in (Get-Content -LiteralPath $epFile -Encoding UTF8)) {
			$i = $line.IndexOf('=')
			if ($i -gt 0 -and $line.Substring(0, $i).Trim() -eq 'assistant') {
				$v = $line.Substring($i + 1).Trim()
				if ($v) { [void]$cands.Add((Join-Path $v 'HwPCVRAssistant.exe')) }
			}
		}
	}
	if ($env:HWRX_ASSISTANT_DIR) { [void]$cands.Add((Join-Path $env:HWRX_ASSISTANT_DIR 'HwPCVRAssistant.exe')) }
	[void]$cands.Add((Join-Path $M 'official\HwPCVR Assistant\HwPCVRAssistant.exe'))
	[void]$cands.Add((Join-Path $M 'HwPCVR Assistant\HwPCVRAssistant.exe'))
	$asst = $null
	foreach ($c in $cands) {
		if ($c -and (Test-Path -LiteralPath $c)) { $asst = $c; break }
	}
	if (-not $asst) {
		Write-Guard 'panel recovery: official assistant not found'
		return $false
	}
	if (Get-Process HwPCVRAssistant -ErrorAction SilentlyContinue) {
		Write-Guard 'panel recovery: HwPCVRAssistant already running, leaving it alone'
		return $false
	}
	# 熔断：同一控制中心会话（BootPanelPid 不变）最多自动拉起官方助手一次。
	# 控制中心 keeper 会周期性重启 run_runtime.ps1；若面板确实不可用（拔线、
	# Present=False 且 Active=False 等），没有熔断就会每轮都拉起官方助手形成死循环。
	$recoveryGuard = Join-Path $M 'panel_recovery_guard.txt'
	if ($BootPanelPid -gt 0 -and (Test-Path -LiteralPath $recoveryGuard)) {
		$lastGuard = ''
		try { $lastGuard = ([string](Get-Content -LiteralPath $recoveryGuard -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)).Trim() } catch { }
		if ($lastGuard -like ("{0} *" -f $BootPanelPid)) {
			Write-Guard ("panel recovery: skipped (already attempted for control centre pid {0})" -f $BootPanelPid)
			return $false
		}
	}
	if ($BootPanelPid -gt 0) {
		try {
			[System.IO.File]::WriteAllText($recoveryGuard, ("{0} {1:o}" -f $BootPanelPid, (Get-Date)), (New-Object System.Text.UTF8Encoding($false)))
		} catch { }
	}
	Write-Guard ("panel recovery: starting official assistant to re-enumerate panel: {0}" -f $asst)
	try {
		$ap = Start-Process -FilePath $asst -WorkingDirectory (Split-Path -Parent $asst) -PassThru
	} catch {
		Write-Guard ("panel recovery: assistant start failed: {0}" -f $_.Exception.Message)
		return $false
	}
	$deadline = (Get-Date).AddMilliseconds(12000)
	$ok = $false
	while ((Get-Date) -lt $deadline) {
		Start-Sleep -Milliseconds 400
		$p = Get-PanelState
		if (Test-PanelReady $p) { $ok = $true; break }
	}
	if ($ok) { Start-Sleep -Milliseconds 800 }
	Get-Process HwPCVRAssistant -ErrorAction SilentlyContinue | ForEach-Object {
		try { [void]$_.CloseMainWindow() } catch { }
	}
	Start-Sleep -Milliseconds 600
	Get-Process HwPCVRAssistant -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
	Start-Sleep -Milliseconds 1500
	$p = Get-PanelState
	Write-Guard ("panel recovery: enumerated={0} present={1} tech={2} problem={3}" -f $ok, $p.Present, $p.Tech, $p.Problem)
	$ready = Test-PanelReady $p
	if ($ready -and $BootPanelPid -gt 0) {
		try { Remove-Item -LiteralPath $recoveryGuard -Force -ErrorAction SilentlyContinue } catch { }
	}
	return $ready
}

function Stop-Graceful([string]$name, [int]$waitMs = 1500) {
	$procs = @(Get-Process -Name $name -ErrorAction SilentlyContinue)
	if ($procs.Count -eq 0) { return }
	foreach ($p in $procs) {
		# No /F: asks the app to close so its cleanup (and the compositor's
		# release of the direct-mode output) can actually run.
		& taskkill.exe /pid $p.Id 2>$null | Out-Null
	}
	$deadline = (Get-Date).AddMilliseconds($waitMs)
	while ((Get-Date) -lt $deadline) {
		if (@(Get-Process -Name $name -ErrorAction SilentlyContinue).Count -eq 0) { return }
		Start-Sleep -Milliseconds 100
	}
	Get-Process -Name $name -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
	Start-Sleep -Milliseconds 250
}

Add-Type -AssemblyName System.Windows.Forms

# 显示输出必须由用户显式选择并保存；必须在任何面板恢复/拉起官方助手之前拦住，
# 否则未选择时面板校验失败会先启动官方助手，控制中心再重启运行时，形成反复
# 打开官方助手的循环。默认空，不做自动识别。
$displaySel = $env:XRT_COMPOSITOR_MONITOR
if ([string]::IsNullOrWhiteSpace($displaySel)) {
	$cfgEarly = Join-Path $M 'hwrx.config.json'
	if (-not (Test-Path -LiteralPath $cfgEarly)) { $cfgEarly = Join-Path $M 'packaging\hwrx.config.json' }
	if (Test-Path -LiteralPath $cfgEarly) {
		try {
			$cjEarly = Get-Content -LiteralPath $cfgEarly -Raw -Encoding UTF8 | ConvertFrom-Json
			if ($cjEarly.compositor -and $cjEarly.compositor.display_output) {
				$displaySel = [string]$cjEarly.compositor.display_output
			}
		} catch {}
	}
}
if ([string]::IsNullOrWhiteSpace($displaySel)) {
	Write-Guard 'display output not selected: compositor.display_output is empty'
	Write-Host '尚未选择显示输出：请打开控制中心，在「显示」页选择显示输出并保存后再启动运行时。'
	exit 6
}

$panel = Get-PanelState
Write-Guard ("start requested: panel present={0} problem={1} tech={2} active={3} screens={4}" -f `
	$panel.Present, $panel.Problem, $panel.Tech, $panel.Active, $panel.Screens)

if (-not $SkipGuard) {
	if (Get-Process HwPCVRAssistant -ErrorAction SilentlyContinue) {
		Write-Guard 'guard: HwPCVRAssistant.exe is running and owns the panel, refusing to start'
		Write-Host '官方助手正在运行并占着面板，请先从顶栏切到 OpenXR，或关闭助手后再启动。'
		exit 2
	}
	if (-not (Test-PanelReady $panel)) {
		if (Restore-PanelViaAssistant) { $panel = Get-PanelState }
	}
	if (-not (Test-PanelReady $panel)) {
		Write-Guard 'guard: panel is not an attached monitor (DisplayPort/HDMI), refusing to start'
		Write-Host '眼镜面板当前没有作为显示器挂在桌面上（Direct mode 残留、链路未协商或转接器未识别），已拒绝启动以免黑屏。'
		Write-Host '请检查 HDMI/DP 转 Type-C 转接器与眼镜供电，或断开眼镜 USB-C 10 秒再插上后重试。'
		exit 3
	}
}

# 启动前校验保存的显示输出是否仍然存在且处于活动/HMD 路径中。
# 使用控制中心同一套 QueryDisplayConfig 逻辑，避免选错或显示器失效时先停掉旧进程、
# 再让合成器启动失败而被守护进程反复拉起。
$panelCheck = Join-Path $M 'tools\panel\hwrx-panel.exe'
if (-not (Test-Path -LiteralPath $panelCheck)) { $panelCheck = Join-Path $M 'tools\hwrx-panel.exe' }
if (Test-Path -LiteralPath $panelCheck) {
	$chkOut = Join-Path $M 'display_output_check.log'
	$chkText = ''
	$chkRc = -1
	try {
		$cp = Start-Process -FilePath $panelCheck -ArgumentList @('--check-output', $displaySel) `
			-Wait -PassThru -WindowStyle Hidden -RedirectStandardOutput $chkOut
		$chkRc = $cp.ExitCode
		if (Test-Path -LiteralPath $chkOut) {
			$chkText = [string](Get-Content -LiteralPath $chkOut -Raw -Encoding UTF8 -ErrorAction SilentlyContinue)
			if ($chkText) { $chkText = $chkText.Trim() }
		}
	} catch {
		Write-Guard ("display output precheck: helper failed: {0}" -f $_.Exception.Message)
	}
	if ($chkRc -eq 7) {
		Write-Guard ("display output validation failed: {0}" -f $chkText)
		Write-Host '已保存的显示输出当前不可用或已变化：请打开控制中心，在「显示」页重新选择并保存后再启动运行时。'
		exit 7
	}
	if ($chkRc -eq 0) {
		Write-Guard ("display output validated: {0}" -f $chkText)
	} elseif ($chkRc -ge 0) {
		Write-Guard ("display output precheck: unexpected exit={0} detail={1}" -f $chkRc, $chkText)
	}
}

# Stop the old instance politely. The compositor releases the panel on a clean
# shutdown; TerminateProcess does not.
Stop-Graceful 'hwrx-desktop'
Stop-Graceful 'hwrx-watch' 800
Stop-Graceful 'hwrx-overlay'
Stop-Graceful 'monado-service' 2000
Stop-Graceful 'posehost' 1200
Stop-Graceful 'hwrx-3dof' 900
Stop-Graceful 'hwrx-fusion' 900
# One control centre only: a survivor from the previous session would sit next
# to the new one (two "OpenVR" windows on the desktop at the same time).
# When panel.exe --boot is the orchestrator it is already showing the startup
# status, so keep that exact PID alive across the runtime start.
$bootPanelAlive = $false
if ($BootPanelPid -gt 0) {
	$bootPanelAlive = ($null -ne (Get-Process -Id $BootPanelPid -ErrorAction SilentlyContinue))
}
if (-not $bootPanelAlive) {
	Stop-Graceful 'hwrx-panel' 1500
}
Start-Sleep -Milliseconds 400

# The old instance has let go of its logs by now; trim before the new one opens
# them again.
Trim-Logs $M

# Killing the previous instance is exactly the moment the panel can go phantom.
# Check, and recover instead of starting blind.
$panel = Get-PanelState
if (-not (Test-PanelReady $panel)) {
	Write-Guard ("panel lost after stop: present={0} problem={1} tech={2} screens={3}" -f `
		$panel.Present, $panel.Problem, $panel.Tech, $panel.Screens)
	$reset = Join-Path $M 'tools\switch\hwrx-display-reset.ps1'
	if (-not (Test-Path $reset)) { $reset = Join-Path $M 'tools\hwrx-display-reset.ps1' }
	if (Test-Path $reset) {
		& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $reset -Quiet | Out-Null
		$panel = Get-PanelState
		Write-Guard ("after reset: present={0} problem={1} tech={2}" -f $panel.Present, $panel.Problem, $panel.Tech)
	}
	if (-not (Test-PanelReady $panel)) {
		if (Restore-PanelViaAssistant) { $panel = Get-PanelState }
	}
	if ((-not (Test-PanelReady $panel)) -and -not $Force) {
		Write-Guard 'guard: panel still missing, aborting start (use -Force to override)'
		Write-Host '面板没回来，已中止启动。断开眼镜 USB-C 10 秒再插上，然后重试。'
		exit 4
	}
}

# Component locations written by the installer (env_paths.txt at the runtime
# root): assistant=<官方助手目录> 6dof=<6DoF 驱动目录> steamvr=<SteamVR 目录>.
# The dev tree does not have this file; every lookup below still falls back to
# the official folder bundled in the package when it is absent.
$envPaths = @{}
$epFile = Join-Path $M 'env_paths.txt'
if (Test-Path -LiteralPath $epFile) {
	foreach ($line in (Get-Content -LiteralPath $epFile -Encoding UTF8)) {
		$i = $line.IndexOf('=')
		if ($i -gt 0) {
			$k = $line.Substring(0, $i).Trim()
			$v = $line.Substring($i + 1).Trim()
			if ($k -and $v) { $envPaths[$k] = $v }
		}
	}
}
$epAssistant = $envPaths['assistant']
$epSixDof = $envPaths['6dof']
if ($epSixDof -and -not $env:HWRX_6DOF_DIR) { $env:HWRX_6DOF_DIR = $epSixDof }
Write-Guard ("env_paths: assistant={0} 6dof={1} steamvr={2}" -f `
	$epAssistant, $epSixDof, $envPaths['steamvr'])

function Invoke-PanelWake {
# Light the glasses. The official assistant runs DisableDirectMode() when it
# closes, which puts the panel back into direct mode: DISPLAY2 stays as a
# monitor object but the panel is dark, and no HID command can undo it on this
# unit. The vendor counterpart is Hmd.dll's setPCMode(), so call that first
# (hwrx-pcmode). hwrx-light stays as the old HID attempt / last resort.
$pcmode = Join-Path $M 'tools\light\hwrx-pcmode.exe'
if (-not (Test-Path $pcmode)) { $pcmode = Join-Path $M 'tools\hwrx-pcmode.exe' }
if (Test-Path $pcmode) {
	$hmdCandidates = @(
		(Join-Path $M 'official\HwPCVR Assistant\pcCastScreen\Hmd.dll'),
		(Join-Path $M 'official\pcCastScreen\Hmd.dll'),
		(Join-Path $M '..\suite\official\HwPCVR Assistant\pcCastScreen\Hmd.dll'),
		(Join-Path $M '..\suite\official\pcCastScreen\Hmd.dll')
	)
	$adFile = Join-Path $M 'assistant_dir.txt'
	if (Test-Path -LiteralPath $adFile) {
		$ad = (Get-Content -LiteralPath $adFile -Encoding UTF8 -TotalCount 1)
		if ($ad) {
			$ad = $ad.Trim()
			$hmdCandidates = @(
				(Join-Path $ad 'pcCastScreen\Hmd.dll'),
				(Join-Path $ad 'steamVRDriver\huaweiVR\bin\win64\Hmd.dll')
			) + $hmdCandidates
		}
	}
	if ($epAssistant) {
		$hmdCandidates = @(
			(Join-Path $epAssistant 'pcCastScreen\Hmd.dll'),
			(Join-Path $epAssistant 'steamVRDriver\huaweiVR\bin\win64\Hmd.dll')
		) + $hmdCandidates
	}
	foreach ($b in Get-ProgramBases) {
		$hmdCandidates += @(
			(Join-Path $b 'pcCastScreen\Hmd.dll'),
			(Join-Path $b 'HwPCVR Assistant\pcCastScreen\Hmd.dll'),
			(Join-Path $b 'HwPCVR Assistant\steamVRDriver\huaweiVR\bin\win64\Hmd.dll')
		)
	}
	$hmd = $hmdCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
	# Pass the path through the environment: Start-Process joins the argument
	# array with spaces and does not quote, so a path with a space ("HwPCVR
	# Assistant") used to arrive truncated and LoadLibrary failed with 126.
	$pmArgs = @()
	if ($hmd) {
		$env:HWRX_HMD = $hmd
		$pmArgs = @('--hmd', ('"' + $hmd + '"'))
	}
	$pm = Start-Process -FilePath $pcmode -ArgumentList $pmArgs -WindowStyle Hidden -PassThru
	if ($pm.WaitForExit(15000)) { Write-Guard ("pcmode: exit={0} hmd={1}" -f $pm.ExitCode, ($hmd -replace '.*official', 'official')) }
	else { Write-Guard 'pcmode: still busy after 15 s, going on' }
} else {
	Write-Guard 'pcmode: helper missing'
}

$light = Join-Path $M 'tools\light\hwrx-light.exe'
if (-not (Test-Path $light)) { $light = Join-Path $M 'tools\hwrx-light.exe' }
if (Test-Path $light) {
	$lp = Start-Process -FilePath $light -ArgumentList '--timeout', '6' -WindowStyle Hidden -PassThru
	if ($lp.WaitForExit(15000)) {
		Write-Guard ("light: exit={0}" -f $lp.ExitCode)
		# The control centre home page reads the tail of panel_light.log; record
		# the result of this launch wake so it does not show a stale timeout.
		try {
			$lgtLog = Join-Path $M 'panel_light.log'
			$lgtLine = if ($lp.ExitCode -eq 0) { '[{0:HH:mm:ss}] [light] OK: runtime wake exit=0' -f (Get-Date) } else { '[{0:HH:mm:ss}] [light] TIMEOUT: runtime wake exit={1}' -f (Get-Date), $lp.ExitCode }
			Add-Content -LiteralPath $lgtLog -Value $lgtLine -Encoding UTF8
		} catch { }
	}
	else { Write-Guard 'light: still busy after 15 s, going on' }
} else {
	Write-Guard 'light: helper missing, panel may stay dark'
}

}

# Wake the panel, then verify it is still an attached monitor (DisplayPort or HDMI) before
# starting the compositor. The HWV0003 panel can drop to CM_PROB_PHANTOM right
# after a mode change / service stop (also after a runtime hijack); starting the
# official assistant once re-enumerates it. Re-run pcmode+light after recovery.
Invoke-PanelWake
$panel = Get-PanelState
if (-not (Test-PanelReady $panel)) {
	Write-Guard ("panel lost after wake: present={0} problem={1} tech={2}; trying assistant recovery" -f $panel.Present, $panel.Problem, $panel.Tech)
	if (Restore-PanelViaAssistant) {
		Invoke-PanelWake
		$panel = Get-PanelState
	}
}
if (-not (Test-PanelReady $panel)) {
	Write-Guard ("guard: panel still missing after wake/recovery: present={0} problem={1} tech={2}; aborting start" -f $panel.Present, $panel.Problem, $panel.Tech)
	Write-Host '眼镜面板没有作为显示器挂到桌面上，已中止启动；请断开眼镜 USB-C 10 秒再插上后重试。'
	exit 5
}
# Apply hwrx.config.json -> process environment without depending on Python.
# The packaged runtime ships runtime\envmap.txt; the dev tree ships packaging\envmap.txt.
$cfgPath = Join-Path $M 'hwrx.config.json'
if (-not (Test-Path -LiteralPath $cfgPath)) { $cfgPath = Join-Path $M 'packaging\hwrx.config.json' }
$mapPath = @(
	(Join-Path $M 'runtime\envmap.txt'),
	(Join-Path $M 'packaging\envmap.txt')
) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if ((Test-Path -LiteralPath $cfgPath) -and $mapPath) {
	try {
		$cfgJson = Get-Content -LiteralPath $cfgPath -Raw -Encoding UTF8 | ConvertFrom-Json
		foreach ($line in Get-Content -LiteralPath $mapPath -Encoding UTF8) {
			$line = $line.Trim()
			if (-not $line -or $line.StartsWith('#')) { continue }
			$p = $line.Split('|')
			if ($p.Count -lt 4) { continue }
			$secProp = $cfgJson.PSObject.Properties[$p[0]]
			if (-not $secProp -or $null -eq $secProp.Value) { continue }
			$valProp = $secProp.Value.PSObject.Properties[$p[1]]
			if (-not $valProp) { continue }
			$v = $valProp.Value
			if ($null -eq $v) { continue }
			$kind = $p[3].Trim()
			$val = $null
			switch ($kind) {
				'flag'     { if ($v) { $val = '1' } }
				'flag_inv' { if (-not $v) { $val = '1' } }
				'bool'     { $val = if ($v) { '1' } else { '0' } }
				'num'      { try { $val = ([double]$v).ToString('0.######', [Globalization.CultureInfo]::InvariantCulture) } catch { $val = $null } }
				default    { $val = [string]$v }
			}
			if ($null -eq $val) { continue }
			if ([string]::IsNullOrWhiteSpace([string]$val)) { continue }
			# Existing shell env wins, matching hwrx_config.py. Exception:
			# HWRX_COMPAT_MODE is driven by the saved control-centre switch, so
			# a stale value inherited by a runtime restart must not pin it on.
			if ($p[2] -ne 'HWRX_COMPAT_MODE') {
				$cur = [Environment]::GetEnvironmentVariable($p[2], 'Process')
				if ($null -ne $cur) { continue }
			}
			[Environment]::SetEnvironmentVariable($p[2], $val, 'Process')
		}
		# Derived: output_mode direct/extended/exclusive -> EXCLUSIVE/WINDOWED (same
		# rule as tools\hwrx_config.py). exclusive 是开发者选项里的实验档：
		# 先按直连铺好无边框全屏，再交给合成器申请应用控制型真独占全屏。
		$om = ''
		if ($cfgJson.compositor -and $cfgJson.compositor.output_mode) {
			$om = ([string]$cfgJson.compositor.output_mode).Trim().ToLower()
		}
		if ($om -eq 'direct' -or $om -eq 'extended' -or $om -eq 'exclusive') {
			$direct = ($om -eq 'direct' -or $om -eq 'exclusive')
			if (-not $env:XRT_COMPOSITOR_EXCLUSIVE) {
				$env:XRT_COMPOSITOR_EXCLUSIVE = if ($direct) { '1' } else { '0' }
			}
			if (-not $env:XRT_COMPOSITOR_WINDOWED) {
				$env:XRT_COMPOSITOR_WINDOWED = if ($direct) { '0' } else { '1' }
			}
			if ($om -eq 'exclusive') {
				# 独占全屏（实验）固定组合：应用控制型真独占 + 运行时抑制预览窗 +
				# 会话期间强制保持输出窗口在前台。仅开发者模式可选。
				if (-not $env:HWRX_FSE_APP_CONTROLLED) {
					$env:HWRX_FSE_APP_CONTROLLED = '1'
				}
				if (-not $env:HWRX_KEEP_FOREGROUND) {
					$env:HWRX_KEEP_FOREGROUND = 'session'
				}
			}
		}
	} catch {
		Write-Guard ("config: failed to apply {0}: {1}" -f $cfgPath, $_.Exception.Message)
	}
} else {
	Write-Guard 'config: hwrx.config.json or envmap.txt missing, env not applied'
}

$env:XR_RUNTIME_JSON = $manifest
if (-not $env:XRT_COMPOSITOR_LOG) { $env:XRT_COMPOSITOR_LOG = 'info' }

# 显示输出必须由用户在控制中心「显示」页显式选择并保存；默认空，不做自动识别。
# 这里提前拦住，避免眼镜被停用/改回到错误显示器；选了但当前不可用的情况由
# 合成器初始化时再次严格校验并失败，不会静默改用其他显示器。
if ([string]::IsNullOrWhiteSpace($env:XRT_COMPOSITOR_MONITOR)) {
	Write-Guard 'display output not selected: XRT_COMPOSITOR_MONITOR is empty'
	Write-Host '尚未选择显示输出：请打开控制中心，在「显示」页选择显示输出并保存后再启动运行时。'
	exit 6
}

# 让 Vulkan 与用户选中的显示输出落在同一张显卡上。显示输出标识里带有适配器
# 的 PnP 路径（PCI/VEN_xxxx&DEV_xxxx...），从显示适配器类键的 VulkanDriverName
# 读出该显卡自己的 Vulkan ICD，并只对本次运行时进程设置 VK_DRIVER_FILES。
# 这样既不会把两张显卡的 ICD 同时塞给加载器（本机双 ICD 会返回 VK_INCOMPLETE），
# 也能在系统 Khronos\Vulkan\Drivers 注册缺失时正常枚举到所选显卡。
function Resolve-SelectedAdapterVulkanIcd([string]$token) {
	if ([string]::IsNullOrWhiteSpace($token)) { return '' }
	$m = [regex]::Match($token, 'VEN_([0-9A-Fa-f]{4})&DEV_([0-9A-Fa-f]{4})')
	if (-not $m.Success) { return '' }
	$venDev = 'VEN_' + $m.Groups[1].Value + '&DEV_' + $m.Groups[2].Value
	$cls = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}'
	foreach ($k in @(Get-ChildItem -LiteralPath $cls -ErrorAction SilentlyContinue)) {
		$p = Get-ItemProperty -LiteralPath $k.PSPath -ErrorAction SilentlyContinue
		if (-not $p -or -not $p.MatchingDeviceId) { continue }
		if ($p.MatchingDeviceId -notmatch $venDev) { continue }
		$icd = [string]$p.VulkanDriverName
		if ($icd -and (Test-Path -LiteralPath $icd)) {
			$wow = [string]$p.VulkanDriverNameWoW
			if ($wow -and (Test-Path -LiteralPath $wow)) {
				$script:SelectedAdapterVulkanIcd32 = $wow
			}
			return $icd
		}
	}
	return ''
}

# 把最终生效的单显卡 Vulkan ICD 写到运行时目录与安装根（UTF-8 无 BOM）。
# openxr_monado.dll 在标准 OpenXR 应用的 xrCreateInstance 入口读取它，为应用
# 进程自身设置同样的 VK_DRIVER_FILES/VK_ICD_FILENAMES；启动器也在子进程环境块
# 中使用它。这样标准 OpenXR 应用无需全局环境变量或 Windows 高性能设置，也不
# 会被其它 Vulkan 程序/切换显示输出后的陈旧环境变量污染。
function Write-ActiveGpuInfo([string]$icdPath, [string]$token, [string]$icd32Path) {
	$targets = @()
	if ($rtdir) { $targets += (Join-Path $rtdir 'hwrx.active_gpu.txt') }
	if ($M) { $targets += (Join-Path $M 'hwrx.active_gpu.txt') }
	if ([string]::IsNullOrWhiteSpace($icdPath)) {
		foreach ($f in $targets) {
			if (Test-Path -LiteralPath $f) {
				try { Remove-Item -LiteralPath $f -Force -ErrorAction SilentlyContinue } catch { }
			}
		}
		return
	}
	$safeToken = ([string]$token) -replace "[\r\n]", ' '
	$lines = @("icd=$icdPath")
	if (-not [string]::IsNullOrWhiteSpace($icd32Path)) { $lines += "icd32=$icd32Path" }
	$lines += "display=$safeToken"
	$text = ($lines -join "`r`n") + "`r`n"
	$enc = New-Object System.Text.UTF8Encoding($false)
	foreach ($f in $targets) {
		try { [System.IO.File]::WriteAllText($f, $text, $enc) } catch {
			Write-Guard ("vulkan: 写入 active GPU 状态失败: {0} ({1})" -f $f, $_.Exception.Message)
		}
	}
}

$script:SelectedAdapterVulkanIcd32 = ''
if ([string]::IsNullOrWhiteSpace($env:VK_DRIVER_FILES) -and [string]::IsNullOrWhiteSpace($env:VK_ICD_FILENAMES)) {
	$selIcd = Resolve-SelectedAdapterVulkanIcd ([string]$env:XRT_COMPOSITOR_MONITOR)
	if ($selIcd) {
		$env:VK_DRIVER_FILES = $selIcd
		$env:VK_ICD_FILENAMES = $selIcd
		Write-Guard ("vulkan: 按所选显示输出绑定单显卡 ICD: {0}" -f (Split-Path -Leaf $selIcd))
	} else {
		Write-Guard 'vulkan: 未能从所选显示输出解析到显卡 Vulkan ICD，交给加载器默认枚举'
	}
} else {
	Write-Guard ("vulkan: 沿用外部设置的 ICD 环境变量 VK_DRIVER_FILES={0} VK_ICD_FILENAMES={1}" -f `
		[string]$env:VK_DRIVER_FILES, [string]$env:VK_ICD_FILENAMES)
}
$effectiveIcd = ''
foreach ($envVal in @([string]$env:VK_DRIVER_FILES, [string]$env:VK_ICD_FILENAMES)) {
	if ([string]::IsNullOrWhiteSpace($envVal)) { continue }
	foreach ($part in ($envVal -split ';')) {
		$cand = $part.Trim()
		if ($cand -and (Test-Path -LiteralPath $cand)) { $effectiveIcd = $cand; break }
	}
	if ($effectiveIcd) { break }
}
Write-ActiveGpuInfo $effectiveIcd ([string]$env:XRT_COMPOSITOR_MONITOR) $script:SelectedAdapterVulkanIcd32
Write-Guard ("vulkan: active GPU state = {0} / x86={1}" -f `
	$(if ($effectiveIcd) { Split-Path -Leaf $effectiveIcd } else { '<none>' }), `
	$(if ($script:SelectedAdapterVulkanIcd32) { Split-Path -Leaf $script:SelectedAdapterVulkanIcd32 } else { '<none>' }))
# P2 诊断：记录进程权限与最终环境变量。
Write-Guard ("vulkan: elevated={0} VK_DRIVER_FILES={1} VK_ICD_FILENAMES={2}" -f `
	$isElevated, [string]$env:VK_DRIVER_FILES, [string]$env:VK_ICD_FILENAMES)

# Belt and braces: the control centre rewrites hwrx.config.json from its own
# copy on exit and has been seen putting driver.disable back to true, which
# silently drops us onto the simulated headset (1280x720, no tracking, no
# rotation). The runtime cannot be useful without the real driver, so pin it
# here after the config has been applied.
$env:HUAWEI_DISABLE = '0'

if (Test-Path $pose) {
	$poseProc = Start-Process -FilePath $pose -WorkingDirectory (Split-Path $pose) `
		-WindowStyle Hidden -RedirectStandardError (Join-Path $M 'panel_pose.log') -PassThru
	Start-Sleep -Seconds 2
}

# Glasses-only 3DoF publisher (P0-1): reads the glasses' own IMU through Hmd.dll
# and publishes Local\HuaweiXR_Pose3D. The driver picks it up only while the
# 6DoF kit is absent, so it is safe to keep running with the kit plugged in and
# hot-unplugging the kit works without restarting the stack.
$dof3 = Join-Path $M 'tools\3dof\hwrx-3dof.exe'
if (-not $env:HWRX_HMD_DIR) {
	$hdCandidates = @(
		(Join-Path $M 'official\pcCastScreen'),
		(Join-Path $M 'official\HwPCVR Assistant\pcCastScreen')
	)
	if ($epSixDof) {
		$hdCandidates = @((Join-Path $epSixDof 'bin\win64')) + $hdCandidates
	}
	if ($epAssistant) {
		$hdCandidates = @(
			(Join-Path $epAssistant 'pcCastScreen'),
			(Join-Path $epAssistant 'steamVRDriver\huaweiVR\bin\win64')
		) + $hdCandidates
	}
	$adFile = Join-Path $M 'assistant_dir.txt'
	if (Test-Path -LiteralPath $adFile) {
		$ad = (Get-Content -LiteralPath $adFile -Encoding UTF8 -TotalCount 1)
		if ($ad) {
			$ad = $ad.Trim()
			$hdCandidates = @(
				(Join-Path $ad 'pcCastScreen'),
				(Join-Path $ad 'steamVRDriver\huaweiVR\bin\win64')
			) + $hdCandidates
		}
	}
	foreach ($b in Get-ProgramBases) {
		$hdCandidates += @(
			(Join-Path $b 'pcCastScreen'),
			(Join-Path $b 'HwPCVR Assistant\pcCastScreen'),
			(Join-Path $b 'HwPCVR Assistant\steamVRDriver\huaweiVR\bin\win64')
		)
	}
	foreach ($hd in $hdCandidates) {
		if (Test-Path (Join-Path $hd 'Hmd.dll')) { $env:HWRX_HMD_DIR = $hd; break }
	}
}
$dof3Proc = $null
if (Test-Path $dof3) {
	$dof3Proc = Start-Process -FilePath $dof3 -ArgumentList 'run' -WorkingDirectory (Split-Path $dof3) `
		-WindowStyle Hidden -PassThru
} else {
	Write-Guard '3dof: hwrx-3dof.exe missing, glasses-only 3DoF falls back to legacy block'
}

# Optional CF20 BLE fixed-position 3DoF helper. Starts only when cf20.enabled
# was mapped to HWRX_CF20_ENABLE=1 by the config loader (envmap.txt); default off.
$fusionProc = $null
$cf20Enabled = ($env:HWRX_CF20_ENABLE -eq '1' -or $env:HWRX_CF20_ENABLE -eq 'true')
if ($cf20Enabled) {
	$fusion = Join-Path $M 'tools\fusion\hwrx-fusion.exe'
	if (Test-Path $fusion) {
		$fusionProc = Start-Process -FilePath $fusion -WorkingDirectory (Split-Path $fusion) `
			-WindowStyle Hidden -RedirectStandardError (Join-Path $M 'panel_cf20.log') -PassThru
		Write-Guard ("cf20: hwrx-fusion started pid={0}" -f $fusionProc.Id)
	} else {
		Write-Guard ("cf20: enabled but helper missing: {0}" -f $fusion)
	}
}

Write-Guard ("service env: HUAWEI_DISABLE={0} XRT_COMPOSITOR_COMPUTE={1} svc={2}" -f `
	$env:HUAWEI_DISABLE, $env:XRT_COMPOSITOR_COMPUTE, ($svc -replace '.*\\monado\\', ''))

# 默认运行时被改走过，游戏就进别人家；用户按下「OpenXR」这一下顺手自愈。
Invoke-OpenXrSelfHeal

$svcProc = Start-Process -FilePath $svc -WorkingDirectory $rtdir -WindowStyle Hidden `
	-RedirectStandardError (Join-Path $M 'panel_runtime.log') -PassThru

# 会话看门狗：应用挂死/崩溃时，运行时本身不该跟着背锅。它只做两件事——把
# 「谁在什么时候不响应了」写进 watch.log，以及在配置允许时结束那个挂死的应用，
# 让用户回到能按键的空闲视图。它不重启运行时、不抢默认运行时。
$watchProc = $null
$watchExe = Join-Path $M 'tools\hwrx-watch.exe'
if (-not (Test-Path $watchExe)) { $watchExe = Join-Path $M 'tools\watch\hwrx-watch.exe' }
if ((Get-LocalFlag 'watch_enabled' $true) -and (Test-Path $watchExe)) {
	$wArgs = @('--service-pid', $svcProc.Id, '--log', (Join-Path $M 'watch.log'))
	$stallMs = 3000
	$cf = Join-Path $M 'hwrx.config.json'
	if (Test-Path $cf) {
		# Note: PowerShell variables are case-insensitive - do NOT name this $m,
		# it would overwrite $M (the package root) and break every later path.
		$watchMatch = [regex]::Match((Get-Content -LiteralPath $cf -Raw), '"watch_stall_ms"\s*:\s*(\d+)')
		if ($watchMatch.Success) { $stallMs = [int]$watchMatch.Groups[1].Value }
	}
	$wArgs += @('--stall-ms', "$stallMs")
	if (Get-LocalFlag 'watch_kill_hung_app' $false) { $wArgs += '--kill-hung-app' }
	$watchProc = Start-Process -FilePath $watchExe -ArgumentList $wArgs -WindowStyle Hidden -PassThru
	Write-Guard ("watch: 已启动 pid={0} stall={1}ms kill_hung={2}" -f $watchProc.Id, $stallMs,
		(Get-LocalFlag 'watch_kill_hung_app' $false))
} else {
	Write-Guard ("watch: 未启动（exe={0} enabled={1}）" -f (Test-Path $watchExe), (Get-LocalFlag 'watch_enabled' $true))
}

# Control centre: the runtime side has exactly one way out - the "OpenVR" row
# in this window, which stops the runtime and brings the assistant back. Without
# it the user is stuck in runtime mode with no button at all, so start it here.
$panel = Join-Path $M 'tools\panel\hwrx-panel.exe'
if (-not (Test-Path $panel)) { $panel = Join-Path $M 'tools\hwrx-panel.exe' }
$panelProc = $null
if ($bootPanelAlive) {
	$panelProc = Get-Process -Id $BootPanelPid -ErrorAction SilentlyContinue
	Write-Guard ("panel: keeping the boot control centre pid={0}" -f $BootPanelPid)
} elseif (Test-Path $panel) {
	$panelProc = Start-Process -FilePath $panel -WorkingDirectory (Split-Path $panel) -PassThru
} else {
	Write-Guard 'panel: control centre exe missing, no OpenVR button'
}

# Standalone overlay sessions (hwrx-overlay.exe): desktop mirror and runtime
# menu are resident; the calibration space is spawned on demand by the menu.
# They retry their OpenXR init until the runtime answers, so starting them now
# is safe.
$ovlDeskProc = $null
$ovlMenuProc = $null
if (Test-Path $ovl) {
	$ovlDeskProc = Start-Process -FilePath $ovl -ArgumentList 'desktop' -WorkingDirectory (Split-Path $ovl) -WindowStyle Hidden -PassThru
	$ovlMenuProc = Start-Process -FilePath $ovl -ArgumentList 'menu' -WorkingDirectory (Split-Path $ovl) -WindowStyle Hidden -PassThru
} else {
	Write-Guard ("overlay exe missing: {0}" -f $ovl)
}

Write-Guard 'started posehost + monado-service + overlay desktop/menu'

# Runtime takeover guard: an already-registered elevated scheduled task
# (HwrxGuard) is preferred; fall back to a direct process when the task has
# not been registered yet (e.g. fresh portable copy). The guard reloads the
# block list whenever a new monado-service session appears, and exits by
# itself a few seconds after monado-service goes away.
try {
	$guardExe = Join-Path $M 'tools\guard\hwrx-guard.exe'
	& schtasks.exe /Query /TN HwrxGuard 2>$null | Out-Null
	if ($LASTEXITCODE -eq 0) {
		& schtasks.exe /Run /TN HwrxGuard 2>$null | Out-Null
		Write-Guard ("guard: HwrxGuard task started rc={0}" -f $LASTEXITCODE)
	} elseif (Test-Path -LiteralPath $guardExe) {
		$gp = Start-Process -FilePath $guardExe -ArgumentList @('--root', "`"$M`"") -WindowStyle Hidden -PassThru
		Write-Guard ("guard: started directly pid={0} (HwrxGuard task not registered)" -f $gp.Id)
	} else {
		Write-Guard 'guard: hwrx-guard.exe missing, runtime is not guarded'
	}
} catch {
	Write-Guard ("guard: launch failed: {0}" -f $_.Exception.Message)
}

# 托管交给独立进程：本脚本必须立刻返回，切换器是阻塞调用它的（VR->XR 就靠它）。
# 守护进程等 monado-service 退出后，把本次拉起来的 posehost / 桌面镜像等按 PID
# 收掉——服务被点 X 优雅退出时也不会留下残留。控制中心（hwrx-panel）不交给
# 守护进程收：只要控制中心还开着，它就负责保持运行时存活并在服务意外退出后
# 自动拉起；用户点 X / OpenVR 时由控制中心自己清理并关闭。
if ($svcProc) {
	$sup = Join-Path $PSScriptRoot 'supervise_runtime.ps1'
	$supObjs = @($poseProc, $dof3Proc, $fusionProc, $ovlDeskProc, $ovlMenuProc, $watchProc)
	$extra = $supObjs | Where-Object { $_ } | ForEach-Object { $_.Id }
	if (Test-Path $sup) {
		# 守护进程必须用「当前这个 PowerShell 宿主」启动：机器上不一定装了
		# PowerShell 7（pwsh 不在系统 PATH 里），写死 pwsh 会启动失败，留下
		# hwrx-3dof 等后台进程、安装目录删不掉。这里取当前进程的 exe 路径，
		# 是 powershell.exe 就用 powershell.exe，是 pwsh 就用 pwsh。
		$psHost = $null
		try { $psHost = (Get-Process -Id $PID).Path } catch { }
		if (-not $psHost) { $psHost = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe' }
		# 必须重定向：否则守护进程会继承本脚本的标准输出管道，调用方（切换器
		# 是阻塞调用 run_runtime.ps1 的）会一直等到守护进程退出，VR->XR 就拖成 200 s。
		$supArgs = @(
			'-NoProfile','-ExecutionPolicy','Bypass','-WindowStyle','Hidden','-File',$sup,
			'-ServiceId', $svcProc.Id, '-ExtraPids', ($extra -join ',')
		)
		if ($panelProc) {
			$supArgs += @('-PanelPid', $panelProc.Id)
		}
		Start-Process $psHost -ArgumentList $supArgs -WindowStyle Hidden `
			-RedirectStandardOutput (Join-Path $M 'panel_supervisor.log') `
			-RedirectStandardError (Join-Path $M 'panel_supervisor.err.log') | Out-Null
	}
}
