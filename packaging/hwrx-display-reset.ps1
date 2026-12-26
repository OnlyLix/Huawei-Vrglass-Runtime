# Recover the glasses panel when it fell out of the system (no DISPLAY2, no HWV0003).
#
# Root cause: the panel's DP receiver stays latched in the "output taken over" state.
# Windows then stops seeing a monitor on that DP link even though the GPU still drives
# it. A display-adapter reset alone is not enough - the VBUS on the Type-C link has to
# drop, and that only happens when the glasses' USB composite device is re-enumerated.
#
# Panel topology on this machine (verified via DEVPKEY_Device_Parent):
#   DISPLAY\HWV0003\5&27916936&1&UID4352  ->  PCI\VEN_10DE&DEV_2520...  (RTX 3060 Laptop)
#   DISPLAY\CMN1540\5&27916936&1&UID4354  ->  same parent (internal panel)
# The AMD Radeon iGPU (PCI\VEN_1002&DEV_1681) has no monitor attached at all, so cycling
# it recovers nothing. Win32_VideoController's per-adapter resolution field is stale on
# this box and must not be used to decide which adapter owns the glasses.
#
# Order of attempts:
#   1. stop our runtime politely (lets the compositor release the output),
#   2. cycle the glasses' USB composite device (real VBUS drop, re-negotiates DP alt mode),
#   3. cycle the NVIDIA adapter that owns the panel's DP output (needs admin),
#   4. report, and tell the user the 10 second unplug if that was not enough.
param([switch]$Quiet, [switch]$ProbeOnly)

# The log always lands next to the program that owns us, never in whatever
# folder we happened to be started from.
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$cands = @($here, (Split-Path -Parent $here), (Split-Path -Parent (Split-Path -Parent $here)))
$M = $cands | Where-Object {
	(Test-Path (Join-Path $_ 'build\src\xrt\targets\service\monado-service.exe')) -or
	(Test-Path (Join-Path $_ 'runtime\monado-service.exe'))
} | Select-Object -First 1
if (-not $M) { $M = $here }
$log = Join-Path $M 'display_reset.log'
Add-Type -AssemblyName System.Windows.Forms

function Say([string]$msg) {
	$line = '{0} {1}' -f (Get-Date -Format 'HH:mm:ss.fff'), $msg
	Add-Content -LiteralPath $log -Value $line -Encoding UTF8
	if (-not $Quiet) { Write-Host $line }
}

function Get-Panel {
	$dev = Get-PnpDevice -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceId -match 'DISPLAY\\HWV0003' -and $_.Present } | Select-Object -First 1
	$conn = Get-CimInstance -Namespace root\wmi -ClassName WmiMonitorConnectionParams -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceName -match 'HWV0003' } | Select-Object -First 1
	$screens = @([System.Windows.Forms.Screen]::AllScreens).Count
	[pscustomobject]@{
		Ok      = ($dev -ne $null -and $dev.Status -eq 'OK')
		Tech    = if ($conn) { [int]$conn.VideoOutputTechnology } else { -1 }
		Screens = $screens
	}
}

function Test-PanelFine($p) {
	# tech is logged for the record but not required: WMI occasionally drops the row
	# even while the panel is present, and the screen count is the harder evidence.
	return ($p.Ok -and $p.Screens -ge 2)
}

# Read-only probe used by hwrx-switch before it stops the official assistant:
# never stops a process, never touches a device. Exit 0 = panel is usable as a
# monitor right now, exit 3 = panel missing/phantom and the switch must not start.
if ($ProbeOnly) {
	$p = Get-Panel
	Say ("probe: ok={0} tech={1} screens={2}" -f $p.Ok, $p.Tech, $p.Screens)
	if (Test-PanelFine $p) { exit 0 }
	exit 3
}

function Wait-Panel([int]$seconds = 5) {
	# Hard ceiling: at most $seconds of polling, then report whatever we have.
	if ($seconds -lt 1) { $seconds = 1 }
	$deadline = (Get-Date).AddSeconds($seconds)
	while ((Get-Date) -lt $deadline) {
		$p = Get-Panel
		if (Test-PanelFine $p) { return $p }
		Start-Sleep -Milliseconds 400
	}
	return Get-Panel
}

function Stop-Name([string]$name, [int]$waitMs = 1500) {
	$procs = @(Get-Process -Name $name -ErrorAction SilentlyContinue)
	if ($procs.Count -eq 0) { return }
	foreach ($p in $procs) { & taskkill.exe /pid $p.Id 2>$null | Out-Null }
	$deadline = (Get-Date).AddMilliseconds($waitMs)
	while ((Get-Date) -lt $deadline) {
		if (@(Get-Process -Name $name -ErrorAction SilentlyContinue).Count -eq 0) { return }
		Start-Sleep -Milliseconds 100
	}
	Get-Process -Name $name -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
}

# Step 2: drop VBUS by re-enumerating the glasses' USB composite device (PID 1092, the
# display/audio branch). The 6DoF kit is PID 3A09 and must stay untouched.
function Reset-Usb {
	$dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceId -match '^USB\\VID_12D1&PID_1092\\' } | Select-Object -First 1
	if (-not $dev) {
		Say 'usb composite device not found, skipping'
		return $false
	}
	try {
		Say ("cycling usb composite: {0}" -f $dev.InstanceId)
		Disable-PnpDevice -InstanceId $dev.InstanceId -Confirm:$false -ErrorAction Stop
		Start-Sleep -Seconds 3
		Enable-PnpDevice -InstanceId $dev.InstanceId -Confirm:$false -ErrorAction Stop
	} catch {
		Say ("usb cycle failed: {0}" -f $_.Exception.Message)
		Say 'this step needs an elevated shell; continuing without it'
		return $false
	}
	$null = Wait-Panel 5
	return $true
}

# Step 3: cycle the adapter that actually owns the panel's DP output (VEN_10DE = NVIDIA).
function Reset-Adapter {
	$gpus = @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue |
		Where-Object { $_.InstanceId -match 'VEN_10DE' -and $_.Status -eq 'OK' })
	if ($gpus.Count -eq 0) {
		Say 'nvidia adapter not found, skipping'
		return
	}
	foreach ($gpu in $gpus) {
		try {
			Say ("cycling panel adapter: {0}" -f $gpu.FriendlyName)
			Disable-PnpDevice -InstanceId $gpu.InstanceId -Confirm:$false -ErrorAction Stop
			Start-Sleep -Seconds 2
			Enable-PnpDevice -InstanceId $gpu.InstanceId -Confirm:$false -ErrorAction Stop
		} catch {
			Say ("adapter cycle failed: {0}" -f $_.Exception.Message)
			Say 'this step needs an elevated shell; continuing without it'
		}
	}
	$null = Wait-Panel 5
}

Say '--- display reset requested ---'
$panel = Get-Panel
Say ("before stop: ok={0} tech={1} screens={2}" -f $panel.Ok, $panel.Tech, $panel.Screens)
if (Test-PanelFine $panel) {
	# Nothing to recover. Leave the runtime alone instead of killing it for nothing.
	Say 'panel already fine, nothing to recover'
	exit 0
}

foreach ($n in 'hwrx-desktop', 'monado-service', 'posehost', 'hwrx-panel') { Stop-Name $n }
Start-Sleep -Milliseconds 500

$panel = Get-Panel
Say ("after stop: ok={0} tech={1} screens={2}" -f $panel.Ok, $panel.Tech, $panel.Screens)
if (Test-PanelFine $panel) {
	Say 'panel already fine, nothing to recover'
	exit 0
}

if (Reset-Usb) {
	$panel = Get-Panel
	Say ("after usb cycle: ok={0} tech={1} screens={2}" -f $panel.Ok, $panel.Tech, $panel.Screens)
	if (Test-PanelFine $panel) {
		Say 'panel recovered by usb re-enumeration'
		exit 0
	}
}

Reset-Adapter
$panel = Get-Panel
Say ("after adapter cycle: ok={0} tech={1} screens={2}" -f $panel.Ok, $panel.Tech, $panel.Screens)
if (Test-PanelFine $panel) {
	Say 'panel recovered by adapter restart'
	exit 0
}

Say ("panel still missing: ok={0} tech={1} screens={2}" -f $panel.Ok, $panel.Tech, $panel.Screens)
if (-not $Quiet) {
	Write-Host ''
	Write-Host '面板还没回来。软件层已经做完了，剩下的是物理层：'
	Write-Host '  1) 拔掉眼镜的 USB-C，等 10 秒（让面板 VBUS 断电、DP 接收器复位）'
	Write-Host '  2) 用原装线直插支持 DP 的 C 口，不要经过集线器'
	Write-Host '  3) 再跑一次本脚本，或直接启动官方助手点亮'
}
exit 1
