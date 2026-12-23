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
	[switch]$Force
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
	$desk     = Join-Path $M 'tools\hwrx-desktop.exe'
	$ovl      = Join-Path $M 'tools\hwrx-overlay.exe'
	$reset    = Join-Path $M 'tools\hwrx-display-reset.ps1'
} else {
	$svc      = Join-Path $M 'build\src\xrt\targets\service\monado-service.exe'
	$rtdir    = Join-Path $M 'build\src\xrt\targets\service'
	$pose     = Join-Path $M 'fakehost\posehost.exe'
	$manifest = Join-Path $M 'build\openxr_monado-dev.json'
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

function Get-PanelState {
	# Returns a small object describing whether the glasses panel is a normal
	# monitor right now. tech=10 = external DisplayPort, which is what a working
	# HWV0003 reports.
	$dev = Get-PnpDevice -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceId -match 'DISPLAY\\HWV0003' } | Select-Object -First 1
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

$panel = Get-PanelState
Write-Guard ("start requested: panel present={0} problem={1} tech={2} active={3} screens={4}" -f `
	$panel.Present, $panel.Problem, $panel.Tech, $panel.Active, $panel.Screens)

if (-not $SkipGuard) {
	if (Get-Process HwPCVRAssistant -ErrorAction SilentlyContinue) {
		Write-Guard 'guard: HwPCVRAssistant.exe is running and owns the panel, refusing to start'
		Write-Host '官方助手正在运行并占着面板，请先从顶栏切到 OpenXR，或关闭助手后再启动。'
		exit 2
	}
	if (-not $panel.Present -or $panel.Tech -ne 10) {
		Write-Guard 'guard: panel is not an attached DisplayPort monitor, refusing to start'
		Write-Host '眼镜面板当前没有作为显示器挂在桌面上（Direct mode 残留或链路未协商），已拒绝启动以免黑屏。'
		Write-Host '先跑 tools\switch\hwrx-display-reset.ps1，或断开眼镜 USB-C 10 秒再插上。'
		exit 3
	}
}

# Stop the old instance politely. The compositor releases the panel on a clean
# shutdown; TerminateProcess does not.
Stop-Graceful 'hwrx-desktop'
Stop-Graceful 'hwrx-overlay'
Stop-Graceful 'monado-service' 2000
Stop-Graceful 'posehost' 1200
Stop-Graceful 'hwrx-3dof' 900
# One control centre only: a survivor from the previous session would sit next
# to the new one (two "OpenVR" windows on the desktop at the same time).
Stop-Graceful 'hwrx-panel' 1500
Start-Sleep -Milliseconds 400

# Killing the previous instance is exactly the moment the panel can go phantom.
# Check, and recover instead of starting blind.
$panel = Get-PanelState
if (-not $panel.Present -or $panel.Tech -ne 10) {
	Write-Guard ("panel lost after stop: present={0} problem={1} tech={2} screens={3}" -f `
		$panel.Present, $panel.Problem, $panel.Tech, $panel.Screens)
	$reset = Join-Path $M 'tools\switch\hwrx-display-reset.ps1'
	if (-not (Test-Path $reset)) { $reset = Join-Path $M 'tools\hwrx-display-reset.ps1' }
	if (Test-Path $reset) {
		& powershell.exe -NoProfile -ExecutionPolicy Bypass -File $reset -Quiet | Out-Null
		$panel = Get-PanelState
		Write-Guard ("after reset: present={0} problem={1} tech={2}" -f $panel.Present, $panel.Problem, $panel.Tech)
	}
	if (-not $panel.Present -and -not $Force) {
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
	if ($lp.WaitForExit(15000)) { Write-Guard ("light: exit={0}" -f $lp.ExitCode) }
	else { Write-Guard 'light: still busy after 15 s, going on' }
} else {
	Write-Guard 'light: helper missing, panel may stay dark'
}

$pyCmd = Get-Command python -ErrorAction SilentlyContinue
$py = if ($pyCmd) { $pyCmd.Source } else { $null }
$cfgTool = Join-Path $M 'tools\hwrx_config.py'
if ($py -and (Test-Path $py) -and (Test-Path $cfgTool)) {
	$cfg = & $py $cfgTool 2>$null
	if ($LASTEXITCODE -eq 0 -and $cfg) { Invoke-Expression ($cfg -join "`n") }
	else { Write-Guard ("config: hwrx_config.py failed rc={0}, env from hwrx.config.json NOT applied" -f $LASTEXITCODE) }
} elseif (Test-Path (Join-Path $M 'runtime\envmap.txt')) {
	# Portable copy on a machine without our Python: read the same config straight
	# from the JSON, using the key->environment table that ships with the runtime.
	$mapPath = Join-Path $M 'runtime\envmap.txt'
	$cfgPath = Join-Path $M 'hwrx.config.json'
	if (Test-Path $cfgPath) {
		try {
			$cfgJson = Get-Content $cfgPath -Raw | ConvertFrom-Json
			foreach ($line in Get-Content $mapPath) {
				if (-not $line -or $line.StartsWith('#')) { continue }
				$p = $line.Split('|')
				if ($p.Count -lt 4) { continue }
				$sec = $cfgJson.($p[0])
				if (-not $sec) { continue }
				$v = $sec.($p[1])
				if ($null -eq $v) { continue }
				switch ($p[3]) {
					'flag'     { if (-not $v) { continue }; $val = '1' }
					'flag_inv' { if ($v) { continue }; $val = '1' }
					'bool'     { $val = if ($v) { '1' } else { '0' } }
					'num'      { $val = [string]([double]$v) }
					default    { $val = [string]$v }
				}
				[Environment]::SetEnvironmentVariable($p[2], $val, 'Process')
			}
			# Derived: output_mode direct/extended -> EXCLUSIVE/WINDOWED (same
			# rule as tools\hwrx_config.py).
			$om = ''
			if ($cfgJson.compositor -and $cfgJson.compositor.output_mode) {
				$om = ([string]$cfgJson.compositor.output_mode).Trim().ToLower()
			}
			if ($om -eq 'direct' -or $om -eq 'extended') {
				$direct = ($om -eq 'direct')
				if (-not $env:XRT_COMPOSITOR_EXCLUSIVE) {
					[Environment]::SetEnvironmentVariable('XRT_COMPOSITOR_EXCLUSIVE', $(if ($direct) { '1' } else { '0' }), 'Process')
				}
				if (-not $env:XRT_COMPOSITOR_WINDOWED) {
					[Environment]::SetEnvironmentVariable('XRT_COMPOSITOR_WINDOWED', $(if ($direct) { '0' } else { '1' }), 'Process')
				}
			}
		} catch { }
	}
}

$env:XR_RUNTIME_JSON = $manifest
if (-not $env:XRT_COMPOSITOR_LOG) { $env:XRT_COMPOSITOR_LOG = 'info' }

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

Write-Guard ("service env: HUAWEI_DISABLE={0} XRT_COMPOSITOR_COMPUTE={1} svc={2}" -f `
	$env:HUAWEI_DISABLE, $env:XRT_COMPOSITOR_COMPUTE, ($svc -replace '.*\\monado\\', ''))

$svcProc = Start-Process -FilePath $svc -WorkingDirectory $rtdir -WindowStyle Hidden `
	-RedirectStandardError (Join-Path $M 'panel_runtime.log') -PassThru

# Control centre: the runtime side has exactly one way out - the "OpenVR" row
# in this window, which stops the runtime and brings the assistant back. Without
# it the user is stuck in runtime mode with no button at all, so start it here.
$panel = Join-Path $M 'tools\panel\hwrx-panel.exe'
if (-not (Test-Path $panel)) { $panel = Join-Path $M 'tools\hwrx-panel.exe' }
$panelProc = $null
if (Test-Path $panel) {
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

# 托管交给独立进程：本脚本必须立刻返回，切换器是阻塞调用它的（VR->XR 就靠它）。
# 守护进程等 monado-service 退出后，把本次拉起来的 posehost / 桌面镜像 / 控制中心
# 按 PID 收掉——服务被点 X 优雅退出时也不会留下残留。只认自己的 PID。
if ($svcProc) {
	$sup = Join-Path $PSScriptRoot 'supervise_runtime.ps1'
	$extra = @($poseProc, $dof3Proc, $ovlDeskProc, $ovlMenuProc, $panelProc) | Where-Object { $_ } | ForEach-Object { $_.Id }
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
		Start-Process $psHost -ArgumentList @(
			'-NoProfile','-ExecutionPolicy','Bypass','-WindowStyle','Hidden','-File',$sup,
			'-ServiceId', $svcProc.Id, '-ExtraPids', ($extra -join ',')
		) -WindowStyle Hidden `
			-RedirectStandardOutput (Join-Path $M 'panel_supervisor.log') `
			-RedirectStandardError (Join-Path $M 'panel_supervisor.err.log') | Out-Null
	}
}
