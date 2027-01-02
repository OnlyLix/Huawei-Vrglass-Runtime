# HWvrglass-Runtime "反馈信息详情" collector.
# Runs without administrator rights; writes a readable UTF-8 report next to
# the install root (feedback text only, no passwords or serial numbers).
param([string]$OutPath = "")

$ErrorActionPreference = "SilentlyContinue"
$toolDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent $toolDir
if ([string]::IsNullOrEmpty($OutPath)) {
    $OutPath = Join-Path $root "反馈信息详情.txt"
}

$sb = New-Object System.Text.StringBuilder
function Add-Line([string]$line) { [void]$sb.AppendLine($line) }
function Add-Section([string]$title) {
    Add-Line ""
    Add-Line ("=" * 72)
    Add-Line ("【" + $title + "】")
    Add-Line ("=" * 72)
}
function Add-KeyValue([string]$k, $v) {
    if ($null -eq $v) { $v = "(空)" }
    Add-Line ($k + ": " + [string]$v)
}
function Add-LogTail([string]$rel, [int]$lines, [string]$mode = "all") {
    $p = Join-Path $root $rel
    Add-Line ("--- " + $rel + " ---")
    if (-not (Test-Path -LiteralPath $p)) {
        Add-Line "(文件不存在)"
        return
    }
    try {
        $arr = $null
        if ($mode -eq "noclock") {
            $arr = Get-Content -LiteralPath $p -Tail 2500 -Encoding UTF8 -ErrorAction Stop | Where-Object { $_ -notmatch "CTRTRACE" } | Select-Object -Last $lines
        } else {
            $arr = Get-Content -LiteralPath $p -Tail $lines -Encoding UTF8 -ErrorAction Stop
        }
        if ($arr -and $arr.Count -gt 0) {
            foreach ($ln in $arr) { Add-Line ([string]$ln) }
        } else {
            Add-Line "(空)"
        }
    } catch {
        Add-Line ("读取失败: " + $_.Exception.Message)
    }
}

Add-Line "HWvrglass-Runtime 反馈信息详情"
Add-Line ("生成时间: " + (Get-Date -Format "yyyy-MM-dd HH:mm:ss zzz"))
Add-Line ("安装目录: " + $root)
Add-Line ("采集脚本: " + $MyInvocation.MyCommand.Path)

# ---------------------------------------------------------------- basic info
Add-Section "一、系统与硬件概况"
try {
    $os = Get-CimInstance Win32_OperatingSystem
    if ($os) {
        Add-KeyValue "操作系统" ($os.Caption + " " + $os.Version + " (Build " + $os.BuildNumber + ")")
        Add-KeyValue "系统架构" $os.OSArchitecture
    }
} catch { Add-Line ("读取操作系统信息失败: " + $_.Exception.Message) }
try {
    $cs = Get-CimInstance Win32_ComputerSystem
    if ($cs) {
        Add-KeyValue "整机厂商/型号" ([string]$cs.Manufacturer + " / " + [string]$cs.Model)
        Add-KeyValue "物理内存(GB)" ([math]::Round($cs.TotalPhysicalMemory / 1GB, 1))
    }
} catch { Add-Line ("读取整机信息失败: " + $_.Exception.Message) }
try {
    $cpus = @(Get-CimInstance Win32_Processor)
    foreach ($cpu in $cpus) {
        Add-KeyValue "处理器" ([string]$cpu.Name + " / 核心 " + $cpu.NumberOfCores + " / 线程 " + $cpu.NumberOfLogicalProcessors)
    }
} catch { Add-Line ("读取处理器信息失败: " + $_.Exception.Message) }

# ---------------------------------------------------------------- runtime version/files
Add-Section "二、运行时版本与关键文件"
$verFiles = @(
    "runtime\openxr_monado.dll",
    "runtime\x86\openxr_monado.dll",
    "tools\hwrx-panel.exe",
    "tools\hwrx-overlay.exe",
    "runtime\monado-service.exe",
    "runtime\posehost.exe",
    "uninstall.exe",
    "OpenXR.exe"
)
foreach ($rf in $verFiles) {
    $fp = Join-Path $root $rf
    if (Test-Path -LiteralPath $fp) {
        $fi = Get-Item -LiteralPath $fp
        $fv = ""
        try { $fv = $fi.VersionInfo.FileVersion } catch { }
        Add-Line ("[OK] " + $rf + " | 大小=" + $fi.Length + " | 修改=" + $fi.LastWriteTime.ToString("yyyy-MM-dd HH:mm:ss") + " | 版本=" + $fv)
    } else {
        Add-Line ("[缺失] " + $rf)
    }
}
$chg = Join-Path $root "CHANGELOG.txt"
if (Test-Path -LiteralPath $chg) {
    Add-Line "--- CHANGELOG.txt 前 25 行 ---"
    Get-Content -LiteralPath $chg -TotalCount 25 -Encoding UTF8 | ForEach-Object { Add-Line ([string]$_) }
}

# ---------------------------------------------------------------- GPUs + display
Add-Section "三、显示适配器与显卡驱动"
try {
    $vcs = @(Get-CimInstance Win32_VideoController)
    Add-KeyValue "Win32_VideoController 数量" $vcs.Count
    foreach ($vc in $vcs) {
        Add-Line ("显卡: " + $vc.Name)
        Add-Line ("  PNPDeviceID=" + $vc.PNPDeviceID + " | Status=" + $vc.Status + " | 驱动版本=" + $vc.DriverVersion + " | 驱动日期=" + $vc.DriverDate)
        Add-Line ("  AdapterCompatibility=" + $vc.AdapterCompatibility + " | VideoProcessor=" + $vc.VideoProcessor)
    }
} catch { Add-Line ("读取 Win32_VideoController 失败: " + $_.Exception.Message) }
try {
    $displays = @(Get-PnpDevice -Class Display -PresentOnly)
    Add-Line "--- PnP Display 设备 ---"
    foreach ($d in $displays) {
        Add-Line ("Status=" + $d.Status + " | Problem=" + $d.Problem + " | " + $d.FriendlyName + " | " + $d.InstanceId)
    }
} catch { Add-Line ("Get-PnpDevice Display 失败: " + $_.Exception.Message) }

Add-Line "--- 显示适配器类注册表 VulkanDriverName / VulkanDriverNameWoW ---"
$cls = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}"
foreach ($k in @(Get-ChildItem -LiteralPath $cls -ErrorAction SilentlyContinue)) {
    if ($k.PSChildName -notmatch "^\d{4}$") { continue }
    $p = Get-ItemProperty -LiteralPath $k.PSPath -ErrorAction SilentlyContinue
    if (-not $p) { continue }
    if (-not $p.MatchingDeviceId -and -not $p.VulkanDriverName) { continue }
    Add-Line ("[" + $k.PSChildName + "] " + [string]$p.DriverDesc + " | " + [string]$p.MatchingDeviceId + " | Provider=" + [string]$p.ProviderName + " | DriverVersion=" + [string]$p.DriverVersion)
    $v64 = [string]$p.VulkanDriverName
    $v32 = [string]$p.VulkanDriverNameWoW
    if ($v64) { Add-Line ("  VulkanDriverName   = " + $v64 + " | exists=" + (Test-Path -LiteralPath $v64)) } else { Add-Line "  VulkanDriverName   = (未设置)" }
    if ($v32) { Add-Line ("  VulkanDriverNameWoW= " + $v32 + " | exists=" + (Test-Path -LiteralPath $v32)) } else { Add-Line "  VulkanDriverNameWoW= (未设置)" }
}

Add-Line "--- Khronos Vulkan 驱动注册表 ---"
foreach ($kp in @("HKLM:\SOFTWARE\Khronos\Vulkan\Drivers", "HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers")) {
    Add-Line ("[" + $kp + "]")
    if (-not (Test-Path -LiteralPath $kp)) { Add-Line "  (键不存在)"; continue }
    $item = Get-ItemProperty -LiteralPath $kp
    $names = @($item.PSObject.Properties | Where-Object { $_.Name -notmatch "^PS" })
    if ($names.Count -eq 0) { Add-Line "  (空)"; continue }
    foreach ($n in $names) {
        Add-Line ("  " + $n.Name + " | 启用值=" + $n.Value + " | exists=" + (Test-Path -LiteralPath $n.Name))
    }
}

Add-Line "--- 当前激活的 OpenXR ActiveRuntime 注册表 ---"
foreach ($rp in @("HKCU:\Software\Khronos\OpenXR\1", "HKLM:\SOFTWARE\Khronos\OpenXR\1", "HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1")) {
    if (Test-Path -LiteralPath $rp) {
        $ri = Get-ItemProperty -LiteralPath $rp
        $vals = @($ri.PSObject.Properties | Where-Object { $_.Name -notmatch "^PS" } | ForEach-Object { $_.Name + "=" + $_.Value })
        Add-Line ("[" + $rp + "] " + ($vals -join " | "))
    } else {
        Add-Line ("[" + $rp + "] (键不存在)")
    }
}

$qdcSource = @'
using System;
using System.Text;
using System.Runtime.InteropServices;

namespace HwrxFeedback {
    [StructLayout(LayoutKind.Sequential)]
    public struct LUID { public uint LowPart; public int HighPart; }

    [StructLayout(LayoutKind.Sequential)]
    public struct DISPLAYCONFIG_DEVICE_INFO_HEADER {
        public int type;
        public uint size;
        public LUID adapterId;
        public uint id;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DISPLAYCONFIG_SOURCE_DEVICE_NAME {
        public DISPLAYCONFIG_DEVICE_INFO_HEADER header;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string viewGdiDeviceName;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DISPLAYCONFIG_TARGET_DEVICE_NAME {
        public DISPLAYCONFIG_DEVICE_INFO_HEADER header;
        public uint flags;
        public uint outputTechnology;
        public ushort edidManufactureId;
        public ushort edidProductCodeId;
        public uint connectorInstance;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)] public string monitorFriendlyDeviceName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string monitorDevicePath;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct DISPLAYCONFIG_PATH_SOURCE_INFO {
        public LUID adapterId;
        public uint id;
        public uint modeInfoIdx;
        public uint statusFlags;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct DISPLAYCONFIG_PATH_TARGET_INFO {
        public LUID adapterId;
        public uint id;
        public uint modeInfoIdx;
        public uint outputTechnology;
        public uint rotation;
        public uint scaling;
        public uint refreshRateNum;
        public uint refreshRateDen;
        public uint scanLineOrdering;
        public int targetAvailable;
        public uint statusFlags;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct DISPLAYCONFIG_PATH_INFO {
        public DISPLAYCONFIG_PATH_SOURCE_INFO sourceInfo;
        public DISPLAYCONFIG_PATH_TARGET_INFO targetInfo;
        public uint flags;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DISPLAY_DEVICE {
        public uint cb;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string DeviceName;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceString;
        public uint StateFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceID;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string DeviceKey;
    }

    public static class QdcInfo {
        [DllImport("user32.dll")]
        static extern int GetDisplayConfigBufferSizes(uint flags, out uint pathCount, out uint modeCount);
        [DllImport("user32.dll")]
        static extern int QueryDisplayConfig(uint flags, ref uint pathCount, [Out] DISPLAYCONFIG_PATH_INFO[] paths,
            ref uint modeCount, IntPtr modes, IntPtr currentTopologyId);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        static extern int DisplayConfigGetDeviceInfo(ref DISPLAYCONFIG_SOURCE_DEVICE_NAME info);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        static extern int DisplayConfigGetDeviceInfo(ref DISPLAYCONFIG_TARGET_DEVICE_NAME info);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)]
        static extern bool EnumDisplayDevices(string lpDevice, uint iDevNum, ref DISPLAY_DEVICE lpDisplayDevice, uint dwFlags);

        static string Norm(string s) {
            if (s == null) return "";
            s = s.TrimStart('\\', '?', '/');
            s = s.Replace('#', '\\').Replace('/', '\\');
            return s.ToLowerInvariant();
        }
        static string Hwid(string path) {
            string s = Norm(path);
            if (s.StartsWith("monitor\\")) s = s.Substring(8);
            else if (s.StartsWith("display\\")) s = s.Substring(8);
            int e = s.IndexOf('\\');
            return e >= 0 ? s.Substring(0, e) : s;
        }
        static string Field(string src) {
            if (src == null) return "";
            return src.Replace('\\', '/').Replace('"', '/');
        }
        static bool FindAdapter(string viewName, out DISPLAY_DEVICE adapter) {
            adapter = new DISPLAY_DEVICE();
            for (uint k = 0; ; k++) {
                DISPLAY_DEVICE dd = new DISPLAY_DEVICE();
                dd.cb = (uint)Marshal.SizeOf(typeof(DISPLAY_DEVICE));
                if (!EnumDisplayDevices(null, k, ref dd, 0)) break;
                if ((dd.StateFlags & 0x8) != 0) continue; // DISPLAY_DEVICE_MIRRORING_DRIVER
                if (string.Equals(dd.DeviceName, viewName, StringComparison.OrdinalIgnoreCase)) {
                    adapter = dd;
                    return true;
                }
            }
            return false;
        }
        public static string ListOutputs() {
            const uint FLAGS = 0x2 | 0x10 | 0x20; // active paths + virtual mode aware + include HMD
            uint pathCount = 0, modeCount = 0;
            int qr = GetDisplayConfigBufferSizes(FLAGS, out pathCount, out modeCount);
            if (qr != 0) return "QDC GetDisplayConfigBufferSizes failed=" + qr;
            if (pathCount == 0) return "(无活动显示输出)";
            DISPLAYCONFIG_PATH_INFO[] paths = new DISPLAYCONFIG_PATH_INFO[pathCount];
            IntPtr modes = Marshal.AllocHGlobal((int)(modeCount * 128 + 128));
            try {
                qr = QueryDisplayConfig(FLAGS, ref pathCount, paths, ref modeCount, modes, IntPtr.Zero);
                if (qr != 0) return "QDC QueryDisplayConfig failed=" + qr;
            } catch (Exception ex) {
                return "QDC QueryDisplayConfig exception=" + ex.Message;
            } finally {
                Marshal.FreeHGlobal(modes);
            }
            StringBuilder outSb = new StringBuilder();
            for (int i = 0; i < pathCount; i++) {
                DISPLAYCONFIG_PATH_INFO p = paths[i];
                if (p.sourceInfo.id == 0xffffffffu || p.targetInfo.id == 0xffffffffu) continue;
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src = new DISPLAYCONFIG_SOURCE_DEVICE_NAME();
                src.header.type = 1; // DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME
                src.header.size = (uint)Marshal.SizeOf(typeof(DISPLAYCONFIG_SOURCE_DEVICE_NAME));
                src.header.adapterId = p.sourceInfo.adapterId;
                src.header.id = p.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(ref src) != 0) continue;
                if (string.IsNullOrEmpty(src.viewGdiDeviceName)) continue;
                DISPLAYCONFIG_TARGET_DEVICE_NAME tgt = new DISPLAYCONFIG_TARGET_DEVICE_NAME();
                tgt.header.type = 2; // DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME
                tgt.header.size = (uint)Marshal.SizeOf(typeof(DISPLAYCONFIG_TARGET_DEVICE_NAME));
                tgt.header.adapterId = p.targetInfo.adapterId;
                tgt.header.id = p.targetInfo.id;
                DisplayConfigGetDeviceInfo(ref tgt);
                DISPLAY_DEVICE adapter;
                if (!FindAdapter(src.viewGdiDeviceName, out adapter)) continue;
                string hwid = Hwid(tgt.monitorDevicePath);
                string monitorId = "";
                string monitorName = tgt.monitorFriendlyDeviceName ?? "";
                for (uint j = 0; ; j++) {
                    DISPLAY_DEVICE mon = new DISPLAY_DEVICE();
                    mon.cb = (uint)Marshal.SizeOf(typeof(DISPLAY_DEVICE));
                    if (!EnumDisplayDevices(adapter.DeviceName, j, ref mon, 0)) break;
                    if (string.Equals(Hwid(mon.DeviceID), hwid, StringComparison.OrdinalIgnoreCase)) {
                        monitorId = mon.DeviceID;
                        if (!string.IsNullOrEmpty(mon.DeviceString)) monitorName = mon.DeviceString;
                        break;
                    }
                }
                if (string.IsNullOrEmpty(monitorId)) monitorId = "MONITOR\\" + hwid + "\\QDC";
                string token = "HWRX_OUTPUT|1|" + Field(adapter.DeviceID) + "|" + Field(monitorId) + "|" + Field(src.viewGdiDeviceName);
                outSb.AppendLine("TOKEN=" + token);
                outSb.AppendLine(string.Format("  LUID={0:X8}:{1:X8} ADAPTER=\"{2}\" MONITOR=\"{3}\" VIEW={4} ACTIVE={5} HMD={6}",
                    (uint)p.sourceInfo.adapterId.HighPart, p.sourceInfo.adapterId.LowPart,
                    adapter.DeviceString ?? "", monitorName, src.viewGdiDeviceName,
                    ((p.flags & 1) != 0) ? 1 : 0, ((p.targetInfo.statusFlags & 0x20) != 0) ? 1 : 0));
            }
            return outSb.ToString().TrimEnd();
        }
    }
}
'@
Add-Line "--- 当前活动显示输出（QueryDisplayConfig / HWRX_OUTPUT token） ---"
try {
    Add-Type -TypeDefinition $qdcSource -Language CSharp -ErrorAction Stop
    $qdcLines = [HwrxFeedback.QdcInfo]::ListOutputs()
    if ($qdcLines) { Add-Line $qdcLines } else { Add-Line "(无输出)" }
} catch {
    Add-Line ("QDC 枚举失败: " + $_.Exception.Message)
}

# ---------------------------------------------------------------- env + config
Add-Section "四、Vulkan 环境变量与运行时配置"
Add-Line "--- 全局/用户环境变量（VK_* / HWRX*） ---"
$anyEnv = $false
foreach ($scope in @("User", "Machine")) {
    $vars = [Environment]::GetEnvironmentVariables($scope)
    foreach ($key in ($vars.Keys | Sort-Object)) {
        if ($key -match "^(VK_|HWRX)") {
            Add-Line ($scope + " " + $key + "=" + $vars[$key])
            $anyEnv = $true
        }
    }
}
if (-not $anyEnv) { Add-Line "(未设置任何全局/用户 VK_* 或 HWRX* 环境变量)" }
Add-Line "--- 本采集进程环境 ---"
foreach ($key in @("VK_DRIVER_FILES", "VK_ICD_FILENAMES", "VK_LOADER_DRIVERS_SELECT", "VK_ADD_DRIVER_FILES", "XR_RUNTIME_JSON")) {
    $val = [Environment]::GetEnvironmentVariable($key)
    Add-Line ($key + "=" + $(if ($val) { $val } else { "(空)" }))
}

Add-Line "--- hwrx.config.json ---"
$cfgPath = Join-Path $root "hwrx.config.json"
if (Test-Path -LiteralPath $cfgPath) {
    $cfgRaw = Get-Content -LiteralPath $cfgPath -Raw -Encoding UTF8
    try {
        $cfg = $cfgRaw | ConvertFrom-Json
        Add-Line ("display_output=" + [string]$cfg.compositor.display_output)
        Add-Line ("allow_non_huawei_output=" + [string]$cfg.compositor.allow_non_huawei_output)
        Add-Line ("compat_mode=" + [string]$cfg.compositor.compat_mode)
        Add-Line ("developer.enabled=" + [string]$cfg.developer.enabled)
    } catch { Add-Line ("解析失败: " + $_.Exception.Message) }
    Add-Line "--- hwrx.config.json 原文 ---"
    Add-Line $cfgRaw.TrimEnd()
} else {
    Add-Line "(hwrx.config.json 不存在)"
}
Add-Line "--- 生效显卡状态文件 ---"
foreach ($af in @("hwrx.active_gpu.txt", "runtime\hwrx.active_gpu.txt")) {
    Add-Line ("[" + $af + "]")
    $ap = Join-Path $root $af
    if (Test-Path -LiteralPath $ap) {
        Get-Content -LiteralPath $ap -Encoding UTF8 | ForEach-Object { Add-Line ([string]$_) }
    } else {
        Add-Line "(不存在)"
    }
}
Add-Line "--- 启动器列表 hwrx.desktop.state.launcher ---"
$lsPath = Join-Path $root "hwrx.desktop.state.launcher"
if (Test-Path -LiteralPath $lsPath) {
    $ls = @(Get-Content -LiteralPath $lsPath -Encoding UTF8 | Where-Object { $_.Trim() -ne "" })
    Add-Line ("条目数=" + $ls.Count)
    foreach ($e in $ls) { Add-Line $e }
} else {
    Add-Line "(文件不存在)"
}

# ---------------------------------------------------------------- running processes
Add-Section "五、运行时相关进程"
$procNames = @("monado-service", "posehost", "hwrx-3dof", "hwrx-fusion", "hwrx-overlay", "hwrx-panel", "hwrx-guard", "hwrx-watch", "hwrx-desktop", "HwPCVRAssistant")
$foundProc = $false
foreach ($pn in $procNames) {
    $ps = @(Get-Process -Name $pn -ErrorAction SilentlyContinue)
    foreach ($p in $ps) {
        $foundProc = $true
        $msg = "PID=" + $p.Id + " | " + $p.ProcessName + " | CPU(秒)=" + [math]::Round($p.CPU, 1) + " | WS(MB)=" + [math]::Round($p.WorkingSet64 / 1MB, 1)
        try { $msg += " | 启动=" + $p.StartTime.ToString("yyyy-MM-dd HH:mm:ss") } catch { }
        try { $msg += " | 路径=" + $p.Path } catch { }
        Add-Line $msg
    }
}
if (-not $foundProc) { Add-Line "(运行时未运行)" }

# ---------------------------------------------------------------- logs
Add-Section "六、最近日志摘要"
Add-LogTail "panel_guard.log" 120
Add-LogTail "panel_runtime.log" 180
Add-LogTail "display_output_check.log" 40
Add-LogTail "openxr_target.log" 60
Add-LogTail "watch.log" 40
Add-LogTail "hwrx-guard.log" 40
Add-LogTail "hwrx_space.log" 40
Add-LogTail "hwrx-panel-boot.log" 40
Add-LogTail "panel_supervisor.log" 40
Add-LogTail "panel_supervisor.err.log" 40
Add-LogTail "panel_cf20.log" 30
Add-LogTail "tools\hwrx-overlay-menu.log" 40
Add-LogTail "tools\hwrx-overlay-desktop.log" 40
Add-LogTail "tools\3dof\hwrx-3dof.log" 40
Add-LogTail "runtime\fakehost.log" 80 "noclock"

# ---------------------------------------------------------------- summary
Add-Section "七、自检摘要"
$vcs2 = @(Get-CimInstance Win32_VideoController)
Add-Line ("显卡数量(Win32_VideoController): " + $vcs2.Count)
foreach ($vc in $vcs2) { Add-Line ("  - " + $vc.Name + " | " + $vc.PNPDeviceID) }
Add-Line ("当前运行时是否在运行: " + $(if ($foundProc) { "是" } else { "否" }))
$acPath = Join-Path $root "hwrx.active_gpu.txt"
if (Test-Path -LiteralPath $acPath) {
    $ac = Get-Content -LiteralPath $acPath -Encoding UTF8
    foreach ($ln in $ac) {
        if ($ln -match "^icd=(.+)$" -or $ln -match "^icd32=(.+)$") {
            $icdPath = $Matches[1]
            Add-Line ("生效 ICD: " + $ln + " | exists=" + (Test-Path -LiteralPath $icdPath))
        }
    }
} else {
    Add-Line "生效 ICD: 文件不存在"
}
Add-Line "提示：把本文件（反馈信息详情.txt）发给开发者即可；文件不包含密码或设备序列号。"

Add-Line ""
Add-Line ("报告生成完毕: " + (Get-Date -Format "yyyy-MM-dd HH:mm:ss"))

try {
    $enc = New-Object System.Text.UTF8Encoding($true)
    [System.IO.File]::WriteAllText($OutPath, $sb.ToString(), $enc)
    Write-Host "反馈信息已生成: $OutPath"
    exit 0
} catch {
    Write-Host ("写入反馈文件失败: " + $_.Exception.Message)
    exit 1
}
