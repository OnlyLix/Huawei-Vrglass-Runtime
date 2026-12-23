# 华为 VR Glass OpenXR 运行时 · 使用说明

本软件是一个非官方社区项目：在 Windows 上通过 OpenXR 运行时使用 **HUAWEI VR Glass CV10**（支持眼镜单体 3DoF，以及带 6DoF 套件时的 6DoF）。

> **非官方声明**
> 本项目与华为及其关联公司没有隶属、赞助、授权或官方认可关系。
> “HUAWEI”“HUAWEI VR Glass”等名称和商标归其权利人所有，本仓库仅用于说明兼容设备。
> 本项目不包含、不分发华为官方驱动、官方助手、`Hmd.dll`、`driver_huaweiVR.dll` 或任何厂商专有二进制文件。

---

## 一、使用前准备

目标电脑需要满足：

1. **Windows 10/11 x64**。
2. 已从华为官方渠道安装 **HwPCVR Assistant（华为官方助手）和 6DoF 驱动**。
   本运行时通过 `posehost.exe` 加载用户本机已安装的官方 `Hmd.dll` 获取头显位姿；**不安装官方助手就无法使用 6DoF**。官方助手本身不需要保持打开。
3. 眼镜使用支持数据的 USB-C 连接电脑；显示链路连接到独立显卡输出（或符合官方要求的 DP/Type-C DP Alt 链路）。
4. 6DoF 套件（两个定位相机 + 手柄）已正确连接。
5. 建议安装 Microsoft Visual C++ 运行库；便携包已自带大部分运行时 DLL。

---

## 二、解压与目录

把发布压缩包解压到任意目录（路径尽量不要包含中文或特殊符号），不要解压进官方助手目录。目录结构如下：

```text
HuaweiXR-Runtime-V1.0/
  start.ps1                    启动运行时（推荐入口）
  stop.ps1                     停止运行时并切回官方助手
  run_runtime.ps1              实际启动脚本（由 start.ps1 / hwrx-switch.exe 调用）
  supervise_runtime.ps1        运行守护脚本
  install-openxr.ps1           注册/注销系统默认 OpenXR 运行时（需要管理员权限）
  hwrx.config.json             运行时配置（IPD、地面、输入、桌面模式等）
  README.txt                    本使用说明
  LICENSE / THIRD_PARTY_NOTICES.txt / third_party_licenses/
  runtime/
    monado-service.exe         Monado 图形服务
    openxr_monado.dll          OpenXR 运行时实现
    posehost.exe               位姿服务（加载本机官方 Hmd.dll）
    openxr_hwrx.json           运行时清单（首次启动或 install-openxr 时自动生成）
    envmap.txt                 无 Python 时的配置映射表
    cjson.dll / hidapi.dll / libusb-1.0.dll / pthreadVCE3.dll / SDL2.dll / vulkan-1.dll
  tools/
    hwrx-switch.exe            一键切换器（官方助手 / OpenXR 运行时）
    hwrx-panel.exe             控制中心 / 参数面板
    hwrx-overlay.exe           菜单、桌面、校准 overlay
    hwrx-desktop.exe           桌面模式窗口
    hwrx-light.exe             点亮眼镜
    hwrx-pcmode.exe            切回 PC 模式
    hwrx-display-reset.ps1     显示面板异常时的恢复脚本
    hwrx_config.py             配置 JSON → 环境变量映射工具（可选，需要 Python 3）
    openxr_loader.dll          OpenXR Loader（overlay 和 OpenXR 客户端使用）
    hwrx.desktop.state         桌面模式默认参数
    3dof/
      hwrx-3dof.exe            眼镜单体 3DoF 位姿发布器
```

> 发布包**不包含** `official/`、华为官方助手、华为官方 DLL、SteamVR 文件或 `vrclient_x64.dll`。

---

## 三、第一次启动

### 方式 A：通过一键切换器启动（推荐）

1. 先确认华为官方助手和 6DoF 驱动已经安装好，眼镜和套件已连接。
2. 双击 `tools\hwrx-switch.exe`，会在官方助手窗口上附加一个 “OpenXR” 入口。
3. 在切换器里选择 **OpenXR**，它会调用 `run_runtime.ps1` 启动：
   - 点亮眼镜并设置显示模式；
   - 启动 `posehost.exe`（位姿服务）；
   - 启动 `monado-service.exe`（OpenXR 运行时）；
   - 启动控制中心、桌面 overlay、菜单 overlay；
   - 如果启动时检测到 6DoF 套件不可用，会回退到 3DoF 模式。
4. 等待几秒，戴上眼镜应能看到运行时画面或控制中心。

### 方式 B：直接运行 PowerShell 脚本

在解压目录打开 PowerShell：

```powershell
.\start.ps1
```

需要先切回官方助手时：

```powershell
.\stop.ps1
```

如果面板状态异常（黑屏、设备管理器显示异常等），运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\hwrx-display-reset.ps1
```

> 首次运行 PowerShell 脚本如果被系统拦截，可以用：
> `powershell -ExecutionPolicy Bypass -File .\start.ps1`

---

## 四、让游戏使用本运行时

有两种方式：

1. **启动项方式**：让游戏通过 `-openxr` 启动项运行（例如 Steam 游戏属性中的启动选项）。这种方式不会改系统全局设置。
2. **注册为系统默认 OpenXR 运行时**：以管理员身份运行：

```powershell
powershell -ExecutionPolicy Bypass -File .\install-openxr.ps1
```

卸载注册并恢复原运行时：

```powershell
powershell -ExecutionPolicy Bypass -File .\install-openxr.ps1 -Uninstall
```

脚本会把原来的 `ActiveRuntime` 保存到 `active-runtime-backup.txt`，卸载时恢复。

---

## 五、基本操作

- **菜单键**：呼出/关闭运行时菜单；长按可用于校准/重钉视角。
- **扳机**：点击菜单；也可在菜单里配置扳机有效档位。
- **手柄模式**：在主菜单“输入”组里选择 `Generic` 或 `Touch`，然后按对应游戏的按键习惯使用。
- **IPD**：默认 65 mm；可在控制中心/菜单中调整多档 IPD。
- **站立/坐姿**：默认站立 175 cm、坐姿 130 cm；可在控制中心调整地面高度。
- **桌面模式**：主菜单“桌面”页提供三种模式：
  1. 放在眼前；
  2. 固定在空间某个位置；
  3. 平移到眼前（默认隐藏，需要开发者模式开启）。
  切换模式后，非当前模式的设置会变暗且不可调。
- **3DoF / 6DoF**：插着 6DoF 套件时为 6DoF，不接套件时为眼镜单体 3DoF。**不支持热插拔**：从 3DoF 换回 6DoF 需要重新连接官方助手才能恢复。

---

## 六、配置说明

`hwrx.config.json` 是主要配置文件，修改后重启运行时生效。常用项：

| 配置项 | 说明 | 默认值 |
|---|---|---|
| `display.ipd_mm` | IPD 间距（mm） | 65 |
| `floor.height_cm` | 站立身高/眼高参考（cm） | 175 |
| `floor.seated_height_cm` | 坐姿高度参考（cm） | 130 |
| `input.trigger_threshold` | 扳机有效档位（0~4） | 2 |
| `input.stick_deadzone_center` | 摇杆中心死区 | 配置默认值 |
| `desktop.mode` | 桌面模式 | 放在眼前 |

如果不确定，优先使用控制中心修改，不要直接手改 JSON。没有安装 Python 3 时，启动脚本会用 `runtime/envmap.txt` 读取配置，不影响基本使用。

日志位置：

- `panel_guard.log`：启动守护日志
- `service.out.log` / `service.err.log`：Monado 服务日志
- `panel_runtime.log`：控制中心日志
- `runtime\fakehost.log`：位姿服务日志

---

## 七、常见问题

**1. 启动后没有 6DoF 或提示找不到 `Hmd.dll`**

确认已安装华为官方 PCVR 助手。官方助手可能装在任意固定盘（本机常见默认位置是 `D:\Program Files (x86)`，其他机器也可能是 `C:\Program Files (x86)`），典型路径为：

```text
D:\Program Files (x86)\HwPCVR Assistant\pcCastScreen\Hmd.dll
D:\Program Files (x86)\HwPCVR Assistant\steamVRDriver\huaweiVR\bin\win64\Hmd.dll
C:\Program Files (x86)\HwPCVR Assistant\pcCastScreen\Hmd.dll
C:\Program Files (x86)\HwPCVR Assistant\steamVRDriver\huaweiVR\bin\win64\Hmd.dll
```

`run_runtime.ps1` 会自动扫描所有固定盘的 `Program Files` 和 `Program Files (x86)`，不要求助手一定装在 C 盘。如果官方助手装在自定义目录，可把 `Hmd.dll` 所在目录通过环境变量 `HWRX_HMD_DIR` 指定，或把官方助手安装到标准路径后重试。

**2. 眼镜黑屏 / 面板消失**

先运行 `tools\hwrx-display-reset.ps1`，必要时重新插拔眼镜 USB-C 和显示连接，然后重新启动。

**3. 游戏找不到 OpenXR 运行时**

- 确认游戏用 `-openxr` 启动；或运行过 `install-openxr.ps1`；
- 确认 `runtime\openxr_hwrx.json` 存在且指向当前解压目录；
- 确认官方助手没有占用眼镜。

**4. 想退回官方助手**

运行 `.\stop.ps1`，或在 `hwrx-switch.exe` 中切回官方助手。

**5. 手柄按键不符合游戏习惯**

在主菜单“输入”组切换 `Generic` / `Touch` 模式；不同游戏没有统一按键标准，必要时在游戏内自行改键。

---

## 八、已知限制

- 仅支持 HUAWEI VR Glass CV10 与官方 6DoF 套件；不保证其他型号可用。
- 当前运行时固定广告 90 Hz，不提供刷新率切换。
- 未启用 FFR、多屏、截图录屏等扩展功能。
- 不支持 6DoF 套件热插拔：从 3DoF 换回 6DoF 需要重新连接官方助手恢复。
- 面板点亮（`hwrx-light` / `hwrx-pcmode`）有一定概率失败，此时需要重新连接官方助手后重试。
- 座位型应用（如 ETS2）转向后长按菜单重钉已通过真机验证；其他座位型游戏若位置异常可用菜单重新校准。
- 本项目不包含官方驱动；官方驱动的安装、许可和使用限制由用户自行确认。
- 开发阶段已执行的 Khronos OpenXR CTS 结果、真机与游戏验证摘要见同目录 `验证记录.txt`（便携包中为 `VERIFICATION.txt`）：D3D11 自动组 0 失败，但未取得含人工交互的全量 CTS 通过，不等同于 Khronos OpenXR 合规认证。

## 九、免责声明

本项目按“现状”提供，不对兼容性、稳定性或特定用途适用性作任何保证。使用前请自行确认符合当地法律、设备许可协议和第三方软件许可；官方驱动及其接口的使用受华为许可协议约束。