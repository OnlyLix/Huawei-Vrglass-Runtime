# Huawei-Vrglass-Runtime

> 面向 HUAWEI VR Glass（CV10）的 Windows 原生 OpenXR 运行时（非官方社区项目），基于 Monado 25.1.0，支持眼镜单体 3DoF 与官方 6DoF 套件。

![Version](https://img.shields.io/badge/version-V1.1.5-blue) ![License](https://img.shields.io/badge/license-BSL--1.0-green) ![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-lightgrey) ![Language](https://img.shields.io/badge/language-C%2FC%2B%2B%20%7C%20PowerShell%20%7C%20C%23-blue)

**V1.1.5** · [Releases](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases/tag/V1.1.5) · [English](README_EN.md) · [CHANGELOG](CHANGELOG.txt)

- 项目名称：`Huawei-Vrglass-Runtime`（V1.1.0 起启用；V1.0 发布包与 V1.1.x 安装器文件名沿用旧名 `HWvrglass-Runtime`）
- 当前发布版本：`V1.1.5`（正式版；V1.1.4 为长期常驻优化项目，不单独发布正式版，其已完成的 beta / RC / RC1 改动全部并入本版；上一正式版为 `V1.1.3`，更早版本见 CHANGELOG）
- 仓库地址：`https://github.com/OnlyLix/Huawei-Vrglass-Runtime`

> V1.1.5 下载包包含单文件安装向导与安装速查 `README.txt`；完整配置表、开发参考与故障排查见本 README 与 `CHANGELOG.txt`。

### V1.1.5 更新摘要

**版本目标与 V1.1.4 跳过说明**

- **长期优化与兼容适配**：V1.1.5 正式版的目标不是一次性的功能收官，而是长期持续优化运行时的 OpenXR 规范一致性、帧调度稳定性、输入可靠性与模拟器 / 第三方 OpenXR 层 / 配件生态兼容性；后续版本会继续沿这条路线迭代适配。
- **为什么跳过 V1.1.4 正式版**：V1.1.4 已被确定为长期常驻优化项目，涉及兼容适配、性能与稳定性等长期工作，短时间内无法收敛为“全部完成”的正式版，因此不单独发布 V1.1.4 最终正式版；其 beta / RC / RC1 中已验证可用的改动全部并入 V1.1.5 正式版，避免把仍在持续演进的长期项目误标为正式版。

**本版主要更新**

- **OpenXR 帧节拍规范化与 OFXR-BRIDGE 兼容**：默认将 `predictedDisplayPeriod` 固定为物理显示刷新周期，`predictedDisplayTime` 对齐到合成器广播的固定显示网格，并按显示周期设置唤醒时间；不再把异步提交层（如 OFXR-BRIDGE）的工作线程耗时误算为应用帧周期，修复配合 OFXR-BRIDGE 时头显画面闪烁 / 节奏空洞的问题。游戏帧率不足时保留慢帧修复，不再出现“看着不卡但慢动作”。
- **开发者「兼容模式（模拟器）」**：仅开发者模式可见、默认关闭；开启后保留投影层越界矩形裁剪（支持负 offset / 超宽裁剪）与按实际帧间隔回报 `predictedDisplayPeriod` 的 Quest / Venture 模拟器语义。普通 PC VR 与配合 OFXR-BRIDGE 使用时保持关闭；关闭开发者模式时自动隐藏并复位。
- **手柄输入与呼出菜单可靠性**：华为 6DoF 手柄解析按左右手在位位门控，手柄休眠 / 掉线时不再把 HID 帧中的残余数据区误读为菜单键、扳机或摇杆；菜单键增加 45ms 去抖。修复呼出菜单无操作时自己反复开关闪烁、误触发长按重定位，以及手柄休眠时菜单卡在打开状态关不掉的问题。
- **继承 V1.1.4 系列全部已验证成果**：标准 OpenXR 应用进程内自动选卡、控制中心与 VR 主菜单启动器、安装目录「反馈信息详情」诊断工具、HDMI / AMD 转接启动兼容与官方助手拉起熔断、显示输出手动选择、桌面安全窗口、热插拔保持运行、应急热键 `Ctrl+Alt+Shift+Q`、管理员权限保护、3DoF HMD HID 修复、五步安装向导；以及 V1.1.4-RC1 的 6DoF `posehost` 互斥量等待、移除周期性 UAC 提权回退、失败原因显示与重试熔断 / 看门狗保护。

**硬件与性能边界**：当前测试机仅具备 **NVIDIA GeForce GTX 1650 独显测试环境**，没有 AMD 独显、Intel 独显等其它类型独显的硬件条件，其它类型独显未验证，不宣称适配所有独立显卡。在 4GB 显存的 GTX 1650 上开启 OFXR-BRIDGE FidelityFX / Hybrid 2X 帧生成可能占满 GPU 与显存并拖慢合成（属于硬件性能边界，不是帧节拍缺陷）；出现卡顿时建议关闭帧生成、降低游戏分辨率或关闭占用显存的后台程序。

**以下为 V1.1.4 系列已并入本版的详细改动（V1.1.4-beta 起已有的显示输出与桌面安全能力）：**


**本版目标：解除运行时对华为官方助手显卡检测的依赖，改由用户在控制中心手动选择实际连接眼镜的“显卡 + 显示器输出”，运行时按所选输出绑定单显卡 Vulkan ICD，使非官方支持显卡 / 混合显卡环境也能通过明确选择走通显示输出；选错输出或眼镜拔出时不覆盖桌面、不中断游戏。V1.1.4-beta 为测试版，不承诺适配所有独立显卡：当前测试机仅具备 NVIDIA GeForce GTX 1650 独显测试环境，没有 AMD 独显、Intel 独显等其它类型独显的硬件条件，因此其它类型独显未验证。**

**一、显示输出手动选择与多显卡适配**

- **强制手动选择显示输出**：新增 `compositor.display_output`，默认空，不再自动识别显卡/眼镜，也不自动回退到其他显示器。控制中心「显示」页列出当前检测到的全部“显卡 + 显示器”组合，只对最可能的候选标注「最可能 / 可能」，默认不选中，由用户点选并保存到 `hwrx.config.json` 与头显 profile；未选择、保存项失效或当前不可用时，运行时会中文提示并拒绝启动（`exit 6`），控制中心保持停止并引导到「显示」页重选。
- **单显卡 Vulkan ICD 绑定**：`run_runtime.ps1` 根据所选显示输出 token 解析适配器 VEN/DEV，只在运行时进程内设置 `VK_DRIVER_FILES` / `VK_ICD_FILENAMES`，绑定该显卡对应的 Vulkan ICD，不覆盖用户显式设置、不改系统注册表；修复在混合显卡环境选择非 NVIDIA 输出后 `vkEnumeratePhysicalDevices` 返回 `VK_INCOMPLETE count=0` 导致运行时反复重启的问题。
- **显示适配器绑定与提交前校验（P0/P1/P2）**：控制中心用 QueryDisplayConfig 枚举显示输出并保存适配器 LUID；`run_runtime.ps1 --check-output` 在停止任何进程前校验输出（失败 `exit 7`）；合成器在 Vulkan 初始化前校验所选显示适配器 LUID，`comp_vulkan.c` 按 LUID 精确匹配 Vulkan 物理设备，匹配失败不回退。部分驱动把同一物理 GPU 报告为无输出适配器实例时，仅在 PCI VEN/DEV 唯一匹配且只有 1 个候选时接受并打印 WARNING，多候选仍拒绝启动。D3D11/D3D12 客户端同样校验并记录 LUID，新增 `HWRX_OXR_DIAG_FILE` 指定 OpenXR 诊断日志路径。
- **显示输出稳定 token**：控制中心按适配器 PCI + 显示器 PnP 匹配并忽略易变的 `//./DISPLAYn`；启动时自动把旧 token 刷新为当前规范设备名并写回主配置与眼镜 profile（同型号多候选不猜测），修复系统重启后 DISPLAY42→DISPLAY4 导致保存项失效。
- **管理员权限保护**：控制中心以管理员权限启动时弹窗提醒「请用普通权限启动控制中心」并禁止启动/重启运行时；`run_runtime.ps1` 在停止任何进程前检测到管理员权限直接 `exit 8`，避免管理员进程下 Vulkan loader 忽略显卡 ICD 环境变量导致反复重启。
- **眼镜输出判定**：华为 VR Glass 输出按 `HWV0003` / `HUAWEIAV03` / `VR Glass` / `VRGlass` 标识，**或**当前分辨率 `3200x1600` 判定；用于候选排序、「最可能」标记以及正常 VR 输出 / 桌面安全窗口分支。

**二、桌面安全、热插拔与应急退出**

- **非华为输出桌面安全窗口**：所选输出不是华为 VR Glass 且开发者开关关闭时，强制使用普通桌面窗口（带任务栏 / 可 Alt+Tab，不置顶、不抢前台、不切独占显示模式），避免选错输出覆盖桌面。
- **拔出 / 消失保持运行**：所选显示器或眼镜拔出时仅隐藏输出窗口并取消置顶，不退出、不重启、不自动改选其他屏；运行时、合成器与游戏会话继续等待，同一保存标识重新出现后恢复同一个输出窗口，不重启游戏。
- **应急退出**：新增全局热键 `Ctrl+Alt+Shift+Q`，强制停止运行时并关闭控制中心。
- **开发者开关**：仅开发者模式显示 `compositor.allow_non_huawei_output`（默认关），标签直接提示应急退出热键；打开后非华为显示器也按正常 VR 输出方式输出；关闭开发者模式时自动隐藏并复位为 `false`。

**三、3DoF HID 与运行时修复**

- **3DoF HMD HID 修复**：`VID_12D1&PID_107E` 复合设备先出现消费类 HID collection（FeatureReportByteLength=0），官方 `Hmd.dll` 只按 VID/PID 取第一个接口导致 IMU 与 pcmode 读写失败。新增 `hwrx_hmd_hid_fix.h`，仅在 `hwrx-3dof` / `hwrx-pcmode` 自身进程内过滤 `Hmd.dll` 的 `CreateFileA` 导入槽，跳过非厂商 collection；3DoF 端到端与 6DoF 自动接管已验证。

**四、安装向导显卡支持选择**

- 向导改为五步：在组件路径与安装位置之间新增「选择显卡与快捷方式打开方式」页（默认不预选、必须选择）：
  - 「支持」：桌面 / 开始菜单「VRGlass 助手」先打开官方助手并在侧栏附带 OpenXR 切换按钮；
  - 「不支持」：快捷方式直接打开安装目录 `OpenXR.exe`（运行时控制中心）。
- 两种方式快捷方式名称与说明一致，`OpenXR.exe`、控制中心 OpenVR 按钮与其他逻辑不变；静默参数新增 `--gpu-official | --gpu-unsupported`。

**五、验证与已知边界**

- **自动与真机验证**：连续 10 轮运行时开关压力测试 10/10 PASS（272.4 s，FIFO、交换链 3 张、无残留）；主菜单设置 56/56 PASS、呼出菜单 16/16 PASS、非法 JSON 0 次；D3D11/D3D12 与 `hello_xr` / Beat Saber / Fractal Fly 实测 90fps；控制中心「显示」页手动选择并保存（NVIDIA 1650 → HWV0003 90fps FSE）；非华为显示输出普通窗口安全分支已实测；真实物理拔插眼镜（隐藏输出窗口继续运行、进程 PID 不变，重插恢复同一窗口）、真实按键 `Ctrl+Alt+Shift+Q`、非华为内屏开发者开关实际画面正常且可退出、3DoF 端到端与 6DoF 自动接管、管理员权限启动保护、安装向导五步真实 GUI 点击与覆盖安装（旧文件清理、个人设置保留）均通过。
- **硬件条件与未验证范围**：当前测试机仅具备 **NVIDIA GeForce GTX 1650 独立显卡测试环境**，**没有 AMD 独显、Intel 独显等其它类型独显的硬件条件**，所以其它类型独显（含 AMD 独显直连眼镜面板）均**未验证**；本版不宣称“适配所有独显”，也不把支持 Vulkan / D3D11 / D3D12 当作兼容性结论。后续需在相应硬件上做兼容性矩阵验证。
- **官方 6DoF 驱动隔离验证**：仅在 `posehost` 测试进程内伪装 AMD / 屏蔽 nvapi64 时仍 `Init -> 0`、收到相机帧与有效头显位姿；但 AMD 独显、纯 AMD 显示输出到眼镜面板仍需 AMD 独显机器验证。硬件到驱动数据链已验证与显卡厂商无关，不代表运行时到显示 API 链路已适配所有支持 Vulkan / D3D11 / D3D12 的独立显卡。

> **非官方声明**
> 本项目为个人 / 社区开发的开源项目，与华为及其关联公司没有隶属、赞助、授权或官方认可关系。
> “HUAWEI”“HUAWEI VR Glass”等名称与商标归其权利人所有，本仓库仅用于说明兼容设备。
> 本项目不包含、不分发华为官方驱动、官方助手、`Hmd.dll`、`driver_huaweiVR.dll` 或任何厂商专有二进制文件。

## 目录

- [项目简介](#项目简介)
- [核心功能特性](#核心功能特性)
- [兼容性与验证](#兼容性与验证)
- [架构与工作原理](#架构与工作原理)
- [目录结构](#目录结构)
- [快速开始](#快速开始)
- [使用示例](#使用示例)
- [配置说明](#配置说明)
- [命令与接口参考](#命令与接口参考)
- [开发指南](#开发指南)
- [部署与发布说明](#部署与发布说明)
- [FAQ 与故障排查](#faq-与故障排查)
- [贡献指南](#贡献指南)
- [License](#license)
- [致谢与免责声明](#致谢与免责声明)

---

## 项目简介

本项目让 HUAWEI VR Glass（CV10）在 Windows 上成为一名“原生 OpenXR 设备”：应用只调用标准 OpenXR API 即可直接使用眼镜，不依赖 SteamVR / OpenVR 翻译层，也不需要为单个游戏做适配。

核心能力：

- 提供基于 Monado 25.1.0 的 Windows 原生 OpenXR 运行时，OpenXR API 1.1.65（同时兼容 OpenXR 1.0 应用），支持 D3D11 / D3D12 / Vulkan。
- 支持眼镜单体 3DoF 与官方 6DoF 套件（头显 + 左右手柄），支持套件热插拔。
- 以 Khronos 官方 OpenXR 一致性测试（CTS）为验收准绳：自动组 0 失败，扩展白名单只声明真正支持并验证过的扩展。
- 保持轻量直通路径：默认 90 Hz（可选自动 / 90 / 70 Hz）、全分辨率、尽量低的延迟与开销，不叠加非必需的体验功能。
- 附带控制中心、三合一 overlay（主菜单 / 桌面 / 校准空间）、切换器、OpenXR API Layer 管理器与单文件安装向导。

### 适用场景

- 希望在 Windows 上直接以 OpenXR 方式使用 HUAWEI VR Glass 的个人用户。
- 需要在不启动 SteamVR 的前提下运行 OpenXR 应用或游戏的场景。
- 希望对运行时进行二次开发、调试或贡献兼容性修复的开发者。

### 不适用场景

- 需要手部追踪、眼动追踪、平面检测、空间锚点、注视点渲染（FFR）等本项目未声明扩展的应用。
- 依赖 SteamVR 专有接口（OpenVR 独占）且未经过外部转换层的应用。
- 不具备官方驱动 / 官方助手环境的机器（本项目不提供这些厂商组件）。

---

## 核心功能特性

### 运行时核心

- 基于 Monado 25.1.0 的 Windows 原生 OpenXR 运行时，OpenXR API 1.1.65（同时兼容 OpenXR 1.0 应用）。
- 图形后端：D3D11 / D3D12 / Vulkan（Vulkan 1.0 与 1.1 均可）。
- 立体投影视图（Stereo），单眼 1600×1600，整屏 3200×1600 @ 90 Hz。
- 显示输出由用户在控制中心「显示」页手动选择“显卡 + 显示器”组合；运行时按所选输出绑定单显卡 Vulkan ICD，不再自动猜测显卡或显示器。
- 图形线程走高速直通路径，不引入多余的中间层。

### 显示与光学对齐

- 真独占全屏（`VK_EXT_full_screen_exclusive`，日志 present ≈ 90 fps，合成耗时 mean ≈ 0.09 ms）。
- 投影矩阵 / FOV 直接取官方驱动 `GetProjectionRaw`（±45° / 眼）。
- eye-to-head 眼位偏置取官方值（y = 0.0111 m）；头部与左右眼视图位姿按“眼位质心”对齐，保证 VIEW 空间位姿与视图质心一致（CTS 检查通过）。
- 默认 IPD 65 mm，支持多档 IPD（55 / 64 / 71 等实测）与离轴视角模型，面板调节实时生效。
- 默认 90 Hz，可选自动（跟随屏幕）/ 90 赫兹 / 70 赫兹；切换通过 Windows 显示模式实现并在退出运行时恢复，不广告 `XR_EXT_display_refresh_rate` 扩展。
- 首次使用须在控制中心「显示」页选择实际连接眼镜的显示输出并保存；未选择或选择失效时拒绝启动并提示重选。非华为输出默认强制桌面安全窗口，可用 `Ctrl+Alt+Shift+Q` 强制退出运行时；所选输出拔出时隐藏窗口并继续运行等待重连。

### 6DoF / 3DoF 追踪

- 6DoF：`posehost.exe` 加载用户本机已安装的官方 `Hmd.dll`，读取头显位姿、速度与光学参数，经共享内存交给运行时驱动。
- 3DoF：不接 6DoF 套件时可使用眼镜单体 3DoF 模式（自研 AHRS 姿态发布器 `hwrx-3dof`），运行时同步把 `positionTracking` 广告为不支持。
- 位姿时效：用厂商速度按 `XrTime` 外推最多 1 帧，实测 age ≈ 7–12 ms。
- 手柄丢失 / 遮挡时该手位姿变 invalid，恢复后自动重定位，不打断渲染。
- 6DoF 套件支持热插拔：拔掉自动切回 3DoF，插回自动恢复 6DoF 并重新定位。
- CF20 蓝牙手柄（可选，默认关）：BLE 直连，纯 3DoF 时作为右手固定位置兜底（只用朝向、位置 = 头显 + 固定偏移，不宣称 6DoF），6DoF 套件始终优先；控制中心「输入」页可启用、切换设备档案、调右 / 上 / 前偏移和触摸板死区、回正。
- 外接手柄三层架构：
  1. 共享内存 v3 多设备槽（source / role / caps / 逻辑按键、档案列表与热切换）；
  2. `hwrx-fusion` 调度器 + 可插拔后端（当前 CF20 BLE 与 XInput，后续 BLE HID / Raw HID / 追踪器）；
  3. `tools/fusion/profiles/*.json` 设备档案（按来源自动匹配，CF20 来源档案可在控制中心用“下一档案”切换；含按键映射、轴向 / 死区、IMU 轴向、左右手角色、默认固定偏移）。CF20 BLE 地址会缓存以便下次直连。

> **限制**
> 面板点亮：运行时通过显示模式 `90→70→90` 重新初始化配合厂商 HID 控制指令唤醒面板；若面板进入更深锁存或 VBUS 已被物理切断，仍需拔掉眼镜 USB-C 约 10 秒再插回（或重新连接官方助手）。

### 空间参考、地面与校准

- 参考空间：VIEW / LOCAL / STAGE，支持 LOCAL_FLOOR（`XR_EXT_local_floor`）。
- 地面高度：站立模式默认 175 cm、坐姿模式默认 130 cm，可在控制中心调整。
- 手动重钉：长按菜单键可把当前朝向重新定为正前方（含空间位置 / 地面）。
- 座位型应用（如 ETS2）：重钉时刷新 per-app LOCAL / LOCAL_FLOOR 快照并推送 reference space change，画面回正、位置不偏移。
- 安全区：STAGE 边界查询 + 合成器自绘可见围栏；跑远时窗口化防失控。

### 手柄与输入

- 交互档位：Generic（`khr/generic_controller` 重绑定）与 Touch（`oculus/touch_controller`）两种，主菜单可切换。
- 扳机 5 档；主菜单可选“第几档起算按下”，适配不同游戏。
- 握把、摇杆、按键（A/B/X/Y 等）完整映射；摇杆死区可调。
- 触觉反馈（haptic）。
- 手柄唤醒后的 HID 报告布局与驱动位定义核对过（键位帧 / 休眠兜底）。

### 运行时界面与桌面

- 控制中心 / 参数面板（`hwrx-panel`）：IPD、身高、输入、桌面、预览窗等设置；窗口拖拽时全部内容随窗口宽度等比缩放（DPI 与窗口缩放统一为同一比例，文字矢量重栅格化保持清晰，鼠标命中与绘制严格对位）；可调项使用圆角蓝底 `−` / `+` 按钮。
- 合成器输出窗口默认不占任务栏（工具窗口，不进 Alt+Tab），任务栏只留控制中心；需要时在控制中心「桌面」页的开发者选项里打开「输出窗口显示在任务栏」，保存后重启运行时生效。合成器严格按 `compositor.display_output` 的保存标识（适配器 + 显示器 PnP ID）选择输出，不再自动选屏或回退；所选输出消失时隐藏窗口继续运行，重连后恢复同一窗口；非华为显示器默认强制普通窗口（带任务栏 / Alt+Tab、不置顶、不独占），仅开发者模式可打开「非华为设备也正常输出」。
- 桌面镜像窗（`hwrx-desktop` / overlay）：两种模式——放在眼前（观影，纯 2D 屏幕，可调远近、高度、大小、曲率）/ 固定在空间（可调距离、大小；曲率自动禁用并保持平面；「跟随中心」仅 6DoF 可开启，3DoF 自动关闭并不可选，开启后屏幕位置固定在空间但始终正对头部注视方向）。曲率变化时以屏幕中心为锚点保持位置不变。纹理使用所选显示器原生分辨率与宽高比（不裁切），在 VR 中合成 Windows 系统光标；多显示器时在 VR 呼出菜单「切换屏幕」选择镜像的显示器，保存稳定 PnP 显示器 ID（重启 / 插拔 / 编号漂移后仍优先找回原屏）；捕获失败或黑帧回退 GDI 后每 3 秒自动重试 DXGI。
- 合成器内置桌面预览窗口（`preview.*`）：在 VR 画面中显示应用右眼投影纹理的裁剪画面，仅 VR 运行时可用，支持运行中开关与重置；游戏桌面窗口可缩小到右上角（`window.shrink_game`）。
- OpenXR API Layer 管理器：控制中心「层管理」页列出显式 / 隐式层并预检，全局启停、按应用规则添加 / 切换 / 删除；隐式层按应用禁用通过各层 manifest 的 `disable_environment` 变量生效；同名 x64 / x86 层统一开关，32 位 x86 层标为不兼容并拒绝启用（已用 VectorXR 0.21.0 与 OFXR Bridge 0.5.0 实测）；HKLM 隐式层操作自动申请管理员；`hwrx-layer.exe` 支持 `--rules` / `--run` 启动注入，默认全关，下一个应用会话生效。
- 三合一 overlay（`hwrx-overlay`）：主菜单 / 桌面 / 校准空间。
  - 主菜单按功能分组：重置视角、瞳距、距离、大小、切换屏幕、输入、相机透视、校准空间、枪声 / 震感等；带步进的设置行使用醒目的圆角蓝底 `−` / `+` 按钮；菜单模式手模与枪模缩放为 0.5。
  - 校准空间：清晰度测试图、瞳距、距离、大小、曲率、高度、枪口偏航 / 俯仰；新增「6DoF 手柄校准」左右手独立采样、持久化加载与恢复默认。
  - 相机透视开关（posehost 抓帧 + 合成器背景层）。
- 运行时接管：启动时保存原 64/32 位 OpenXR `ActiveRuntime` 快照并覆盖为本运行时，正常关闭、强杀或崩溃退出后由 `supervise_runtime.ps1` / `hwrx-switch --restore-runtime` 自动还原；同时提供 32 位 x86 运行时 DLL 与 manifest。
- 标准 OpenXR 应用自动选卡：`run_runtime.ps1` 写入 `hwrx.active_gpu.txt`（所选输出对应的 64 位 / 32 位 Vulkan ICD）；`openxr_monado.dll` 在 `xrCreateInstance` 最早入口仅对当前进程绑定对应 ICD 并清除冲突环境变量，64 / 32 位应用各自匹配；不写全局环境变量与注册表。
- 安装根目录 `OpenXR.exe` 直接启动控制中心：显示「正在启动」→ 关闭官方助手 / SteamVR →「启动成功」→ 启动运行时并检测眼镜；官方助手已打开时保持「官方助手已打开，请关闭」等待其关闭。右上角 X 清理运行时后只关闭窗口；首页「OpenVR」按钮清理完成后再打开官方助手。
- 控制中心设置页保存按钮按修改类型互斥显示（仅即时项显示「保存」，含重启项显示「保存并重启运行时」），保留「撤销」。
- 一键切换器 `hwrx-switch`：官方助手 / OpenXR 运行时往返切换。
- 启动器（控制中心「启动器」页 / VR 主菜单「启动器」）：支持拖入、添加、双击启动、移除程序；状态保存在安装根 `hwrx.desktop.state.launcher`；按目标 32 / 64 位自动绑定对应 Vulkan ICD，仅对子进程生效；需要管理员权限的目标程序会明确拒绝并提示。
- 反馈信息采集：安装根 `反馈信息详情.cmd` 双击生成 `反馈信息详情.txt`，汇总系统、显卡驱动、Vulkan ICD、OpenXR 运行时注册、活动显示输出、环境变量、配置、启动器列表、相关进程与日志摘要，便于不同独显用户反馈环境信息。
- 辅助工具：`hwrx-light`（唤醒面板：厂商 HID PC-mode 指令 + 显示模式 90→70→90 重新初始化）、`hwrx-pcmode`（调用 `Hmd.dll` `setPCMode` 切回 PC 模式）、`hwrx-display-reset.ps1`（面板异常恢复）。

### 已声明的 OpenXR 扩展（23 项，全部可启用）

| 扩展 | 扩展 |
| --- | --- |
| `XR_KHR_binding_modification` | `XR_KHR_locate_spaces` |
| `XR_KHR_composition_layer_color_scale_bias` | `XR_KHR_maintenance1` |
| `XR_KHR_composition_layer_cylinder` | `XR_KHR_visibility_mask` |
| `XR_KHR_composition_layer_depth` | `XR_KHR_vulkan_enable` |
| `XR_KHR_composition_layer_equirect2` | `XR_KHR_vulkan_enable2` |
| `XR_KHR_D3D11_enable` | `XR_KHR_vulkan_swapchain_format_list` |
| `XR_KHR_D3D12_enable` | `XR_KHR_win32_convert_performance_counter_time` |
| `XR_KHR_extended_struct_name_lengths` | `XR_EXT_user_presence` |
| `XR_KHR_generic_controller` | `XR_EXT_view_configuration_views_change` |
| `XR_EXT_active_action_set_priority` | `XR_MNDX_system_buttons` |
| `XR_EXT_enumerate_swapchain_formats2` | `XR_EXTX_overlay` |
| `XR_EXT_local_floor` | |

> 说明：CTS 日志中出现的 `XR_EXT_debug_utils` 由 conformance 层临时提供，不属于运行时自身声明的扩展。D3D12 / Vulkan 已在本版本声明并通过定向 CTS 验证；OpenGL（`XR_KHR_opengl_enable`）主动未声明。

---

## 兼容性与验证

兼容性是本项目的首要目标。验收直接使用 Khronos 官方 OpenXR 一致性测试（OpenXR-CTS，`conformance_cli` v1.1.65），而非仅依赖自研测试。

### V1.1.4-RC 验证补充（2026-12-31）

| 项目 | 结果 / 说明 |
| --- | --- |
| 进程内选卡探针与启动器逻辑 | x64 / x86 探针在父进程注入冲突环境后仍绑定各自 64 / 32 位 Vulkan ICD；GPU 探针返回 NVIDIA GTX 1650；D3D11 / D3D12 LUID 探针通过；启动器逻辑测试 26 项全部 PASS |
| 真实 D3D11 / D3D12 OpenXR 应用 | Khronos 官方 `hello_xr.exe -g D3D11` / `-g D3D12` 正常初始化并持续输出（NVIDIA 环境约 90 fps）；显示输出切换后的合成验证通过，无错误日志 |
| 真实 32 位应用 | 32 位小客户端 `xr32_mini.exe` 通过真实启动器状态文件由 `hwrx-overlay.exe add/launch` 启动，正确绑定 32 位 ICD，`negotiate / createInstance / getSystem` 全部成功，父进程环境不变 |
| 显示输出切换回归 | 切换显示输出后 `hwrx.active_gpu.txt`、合成器所选输出、GPU / D3D 探针与启动器 64 / 32 位注入均通过；恢复原配置后 NVIDIA HWV0003 输出、ICD 与配置哈希均恢复一致（该切换仅用于验证安全分支，不作为其它类型独显支持结论） |
| 用户真机确认 | 取消全局 Vulkan 环境变量后 Quest 助手模拟器可正常启动；VR 主菜单启动器页添加、双击启动、移除、返回全部成功；通过启动器启动真实程序 / 游戏成功 |
| 反馈信息采集工具 | 安装目录实际执行 `反馈信息详情.cmd --no-pause` 退出码 0，生成报告 89,139 字节，中文显示正常；QueryDisplayConfig 输出与探针对照一致；不采集个人敏感信息 |
| HDMI / AMD 连接启动兼容与顺序修复 | 用户反馈日志中 `HWV0003` 报告 `VideoOutputTechnology=5`（HDMI）或 AMD 独显下 PnP `CM_PROB_PHANTOM` 但 WMI `Active=True`；旧脚本因硬编码 `tech=10` 或仅看 `Present` 误判。现优先选择 Status=OK 的 PnP 实例，并接受 WMI `Active=True`，不再依赖 `VideoOutputTechnology` 白名单；`Test-PanelReady` 单元测试 12 项全 PASS；未选择显示输出时在拉起官方助手前直接 `exit 6` 的沙盒验证通过（真实 HDMI / AMD 复测由用户确认） |
| **硬件条件边界** | **测试机仅具备 NVIDIA GTX 1650 独显测试环境，没有 AMD 独显、Intel 独显等其它类型独显硬件条件；其它类型独显未验证，不宣称适配所有独显。** |

### V1.1.4-beta 验证补充（2026-12-30）

| 项目 | 结果 / 说明 |
| --- | --- |
| 显示输出手动选择与保存 | 控制中心「显示」页真实 GUI 点击/保存：NVIDIA GTX 1650 → HWV0003 90fps FSE 稳定；非华为显示输出普通窗口安全分支验证通过 |
| 显示适配器与 Vulkan 设备绑定（P0/P1/P2） | QDC 枚举、`--check-output`、LUID 严格校验失败拒绝；部分驱动 LUID 不一致且 PCI VEN/DEV 唯一匹配时接受并打印 WARNING；`hello_xr` D3D11/D3D12、Beat Saber D3D11、Fractal Fly D3D12/Unity 通过 |
| 物理热插拔 / 应急热键 | 拔出眼镜隐藏输出窗口继续运行（进程 PID 不变），重插同一输出恢复同一窗口与 90fps；真实 `Ctrl+Alt+Shift+Q` 可停止运行时 |
| 管理员权限保护 | 管理员启动控制中心弹出提醒并禁止拉起运行时；`run_runtime.ps1` 在停止任何进程前 `exit 8` |
| 显示输出 token 重启恢复 | 忽略 `//./DISPLAYn`，启动自动刷新旧 token，重启后不再提示保存项不可用 |
| 3DoF / HID 修复 | 3DoF `Hmd.dll` IMU/pcmode HID 接口修复；3DoF 端到端与 6DoF 自动接管通过 |
| 安装向导真实 GUI 与覆盖安装 | 完整 5 步点击、显卡选择禁用/切换/返回保持、覆盖确认否/是、旧文件清理与个人设置/自定义手柄档案保留均通过 |
| **硬件条件边界** | **测试机仅具备 NVIDIA GTX 1650 独显测试环境，没有 AMD 独显、Intel 独显等其它类型独显硬件条件；其它类型独显未验证，不宣称适配所有独显。** |

### Khronos OpenXR CTS 结果（开发阶段实测）

| 日期 | 图形 API / 范围 | 结果 |
| --- | --- | --- |
| 2026-12-29（V1.1.3） | D3D11，`exclude:[interactive]` 自动组（V1.1.3 发布构建；V1.1.4-RC 未改 OpenXR API 核心路径，未重跑全量 CTS） | 107 用例：74 通过 / 33 跳过；49440 条断言全部通过、0 失败；耗时 146.8 s；跳过项为未支持的可选扩展或当前图形插件未启用的扩展 |
| 2026-12-29（V1.1.3） | D3D12 / Vulkan / Vulkan2 定向 CTS | `XR_KHR_D3D12_enable`、`XR_KHR_vulkan_enable`、`XR_KHR_vulkan_enable2` 与 `graphicsBindings`、`FrameSubmission` 全部通过（每个用例 1 通过 / 0 失败） |
| 2026-12-29（V1.1.3） | 运行时扩展审计 | 23 / 23 项可启用；D3D11 / D3D12 / Vulkan 已声明，未声明 OpenGL |
| 2026-12-23（V1.0 历史） | D3D11，`exclude:[interactive]` 自动组 | 107 用例：74 通过 / 33 跳过；49440 条断言全部通过、0 失败；耗时 143.5 s |
| 2026-12-22 | D3D11，`[composition]` `[interactive]` | 2465 条断言：0 失败，8 跳过（均为未广告扩展）；耗时 406.2 s |
| 2026-12-22 | D3D12，`xrSyncActions*` + 虚拟手输入 | 815 条断言：0 失败，0 跳过 |

- 以上均为开发阶段 CTS 原始输出的实测数据（用例数 / 断言数 / 耗时）。
- 交互类（需要真人按键 / 转头）用例只做过可选的部分试跑，**没有**取得“全量含交互一次通过”的 CTS 报告，因此**不能宣称已通过 Khronos OpenXR 合规认证**。自动组（无需人操作的全部用例）当前 0 失败。

### V1.1.3 自动回归验证（2026-12-29）

| 项目 | 范围与结果 |
| --- | --- |
| 控制中心设置保存 | 57/57 项通过；`present_mode` 保存后配置 JSON 合法，非法 JSON 事件为 0 |
| CTS `XR_EXT_local_floor` | 单项 81 条断言全部通过；全自动组 107 用例 0 失败 |
| D3D12 / Vulkan 图形绑定 | 扩展启用、`graphicsBindings`、`FrameSubmission` 定向 CTS 全部通过 |
| 刷新率切换 | 直连与扩展路径 70 Hz 切换、自动模式跟随与退出恢复 90 Hz 通过 |
| 运行时开关压力测试 | 连续 10 轮启动 / 停止 / 切换流程通过，无残留进程 |
| 菜单与 HUD | 主菜单 / 呼出菜单 16/16 通过；性能监控 HUD 开关、中文标签与【开发者】标记验证通过 |
| 缓冲数与呈现组合 | 图像缓冲数 3 / 4 与直连 / 扩展 / 独占实验、呈现模式组合测试完成，默认推荐直连（无边框全屏）+ 垂直同步（FIFO）+ 3 张缓冲 |

### 运行时与工具回归验证（2026-12-26）

| 项目 | 范围与结果 |
| --- | --- |
| 控制中心设置页 | 模拟普通用户环境（屏蔽开发环境），开启开发者选项后全部可编辑设置连续 10 轮逐项修改并保存校验（清理前 70 项 / 700 次持久化校验全部通过；清理 12 项无效设置后保留 58 项，设置与 47 条环境变量映射逐项核对一致）；撤销（即时类 / 重启类）、开发者开关、关闭重开均通过；0 error / 0 warning |
| 运行时开关流程 | 真实安装目录连续 10 轮：桌面快捷方式启动官方助手与侧栏 → 侧栏切 OpenXR → X 关闭并清理 → 再启官方助手 → 再切 OpenXR → 点 OpenVR 切回官方助手 → 关闭官方助手；10/10 通过，无残留进程 |
| OpenXR.exe 直接启动 | 官方助手打开时保持“官方助手已打开，请关闭”，关闭后继续启动运行时并检测眼镜；通过 |
| 6DoF 手柄校准 | 真机完成左右手采样保存、重启加载与恢复默认；通过 |
| OpenXR API Layer 管理 | VectorXR 0.21.0 / OFXR Bridge 0.5.0 真实层：隐式层按应用禁用、同名 x64/x86 统一开关、x86 层不兼容拦截；通过 |

### 真实应用实测

| 应用 | 结果 |
| --- | --- |
| SUPERHOT VR | present ≈ 90–91.7 fps |
| Beat Saber | 可正常进入并游玩 |
| Euro Truck Simulator 2（ETS2） | ≈ 90.3 fps；座位型应用，重钉回正正常 |
| hello_xr（Khronos 官方示例） | DX11 可跑 |
| `pace/d3d11_pace_test` | 可跑 |

### 兼容性设计上的取舍（刻意不做的事）

- 不广告未实现的扩展：手部追踪、眼动、平面检测、空间锚点、FFR、空间扭曲、D3D12 导入型交换链以外的高级能力等——CTS 对这些自动跳过，应用也能正确地知道不支持。
- 刷新率切换通过控制中心 / 配置文件设置 Windows 显示模式（自动 / 90 / 70 Hz）实现，退出运行时恢复原模式；不广告 `XR_EXT_display_refresh_rate` 扩展，避免应用在运行时不知情时改显示模式。
- 不做 FFR、多屏、截图录屏：保持直通路径简单、开销低。
- 应用渲染分辨率按官方推荐值（单眼 1600×1600），不对应用做额外超采样；桌面镜像纹理按所选显示器原生分辨率捕获并显示。
- 显卡兼容性仅基于当前可用硬件（NVIDIA GTX 1650 独显测试环境）；其它类型独显缺少硬件条件未验证，不能由 API 支持推断为适配。

### 兼容性相关的关键修复（示例）

- eye-to-head 官方眼位偏置并入 head / view 位姿质心，修复 CTS `xrLocateSpace_xrLocateViews` 一致性检查（VIEW 空间与视图质心差约 11 mm）。
- 座位型应用（ETS2）重钉时刷新 per-app LOCAL 快照并推送 reference space change，修复转头后重钉位置错误。
- 手柄交互档（Generic / Touch）与扳机有效档位可调，修复部分游戏键位错乱。

---

## 架构与工作原理

```mermaid
flowchart LR
    App["OpenXR 应用 / 游戏"] --> Loader["openxr_loader.dll"]
    Loader --> Runtime["monado-service.exe<br/>openxr_monado.dll（Monado 25.1.0 + huawei 驱动）"]
    Runtime --> Panel["眼镜面板<br/>3200×1600 @ 90 Hz 直通输出"]
    Pose["posehost.exe<br/>加载官方 Hmd.dll"] -- "共享内存（位姿 / 速度 / 光学参数）" --> Runtime
    DOF3["hwrx-3dof.exe<br/>眼镜单体 3DoF"] -- "共享内存" --> Runtime
    Fusion["hwrx-fusion.exe<br/>CF20 BLE / XInput 后端"] -- "共享内存 v3" --> Runtime
    PanelUI["hwrx-panel.exe<br/>控制中心"] -- "hwrx.config.json / 共享内存" --> Runtime
    Overlay["hwrx-overlay.exe<br/>主菜单 / 桌面 / 校准"] -- "OpenXR 会话" --> Runtime
    Desktop["hwrx-desktop.exe<br/>桌面镜像窗"] --> Runtime
    Switch["hwrx-switch.exe"] -- "启停 / 切换" --> Runtime
```

- **设备侧**：`posehost.exe` 通过用户本机安装的官方 `Hmd.dll` 获取头显位姿、速度与光学参数，写入共享内存；未接 6DoF 套件时由 `hwrx-3dof.exe` 发布纯 3DoF 姿态；外接 CF20 / XInput 手柄由 `hwrx-fusion.exe` 统一到共享内存 v3。
- **运行时侧**：`monado-service.exe`（Monado 25.1.0 + `huawei` 驱动 + 合成器改动）读取共享内存，向 OpenXR 应用提供会话、交换链与输入，并以独占全屏直通输出到眼镜面板。
- **界面与工具侧**：`hwrx-panel` 为设置入口，`hwrx-overlay` 提供 VR 内菜单 / 桌面 / 校准，`hwrx-desktop`、`hwrx-switch`、`hwrx-light`、`hwrx-pcmode` 为独立辅助工具；配置统一由 `run_runtime.ps1` 按 `envmap.txt` 用纯 PowerShell 从 `hwrx.config.json` 映射为环境变量（`tools/hwrx_config.py` 为开发辅助工具）。

---

## 目录结构

```text
Huawei-Vrglass-Runtime/
├─ monado/                       Monado 25.1.0 源码、huawei 驱动与合成器改动
│  └─ src/xrt/drivers/huawei/    驱动模块（头显 / 手柄 / 共享内存 / 地面 / 畸变 / 3DoF / 探测）
├─ fakehost/                     posehost 源码（加载官方 Hmd.dll，发布位姿 / 速度 / 属性）
├─ tools/
│  ├─ panel/                     控制中心 / 参数面板（hwrx-panel.exe）
│  ├─ overlay/                   主菜单 / 桌面 / 校准 overlay、手模与枪模
│  ├─ desktop/                   桌面镜像窗（hwrx-desktop.exe）
│  ├─ switch/                    官方助手 / OpenXR 运行时切换器（hwrx-switch.exe）
│  ├─ 3dof/                      眼镜单体 3DoF 姿态发布器（hwrx-3dof.exe）
│  ├─ fusion/                    外接 3DoF 手柄输入助手（hwrx-fusion.exe）与设备档案
│  ├─ layer/                     OpenXR API Layer 管理器（hwrx-layer.exe）
│  ├─ light/                     点亮面板 / 切回 PC 模式工具（hwrx-light.exe、hwrx-pcmode.exe）
│  ├─ selfcheck/                 运行环境自检工具（hwrx-selfcheck.exe，导出 hwrx_selfcheck.txt）
│  ├─ watch/                     会话看门狗（hwrx-watch.exe，独立进程监测挂死）
│  ├─ common/                    启动器共享模块（hwrx_launcher.h）
│  ├─ hwrx-feedback.ps1          反馈信息采集脚本（生成「反馈信息详情.txt」）
│  └─ hwrx_config.py             配置 JSON → 环境变量映射工具
├─ packaging/                    Release 用的启动 / 停止 / OpenXR 注册脚本、反馈工具入口与默认配置
├─ installer/                    单文件安装向导源码（Installer.cs、Uninstaller.cs、build_installer.cmd）
├─ third_party/                  OpenXR Loader 导出定义与第三方许可文本
├─ build_env.cmd                 定位 Visual Studio Build Tools 并初始化 MSVC x64 环境
├─ build_tools.cmd               一键构建 posehost 与全部独立工具
├─ CHANGELOG.txt                 更新记录
├─ LICENSE                       Boost Software License 1.0
├─ THIRD_PARTY_NOTICES.txt       第三方组件许可说明
└─ README.md                     本文件
```

> 仓库只包含源代码、脚本与文档，不包含编译产物与厂商专有文件。
> 不包含：`HwPCVRAssistant` 官方助手；`Hmd.dll`、`driver_huaweiVR.dll`、`VR6DOF.dll` 等华为官方组件；`vrclient_x64.dll` 等 SteamVR / OpenComposite 文件；反汇编文本、逆向脚本、抓包、日志、设备序列化配置、截图和编译产物。

---

## 快速开始

### 前置要求

- Windows 10 / 11 x64。
- 已安装华为官方助手（HwPCVR Assistant）、Steam、SteamVR、HUAWEI VR Glass 6DoF Driver（安装向导会自动检测并要求确认四项路径）。
- HUAWEI VR Glass（CV10）及对应连接线 / 6DoF 套件（可选）。
- 仅从源码构建时需要：Visual Studio Build Tools 2022（含“使用 C++ 的桌面开发” / MSVC x64 工具）与 Windows 10/11 SDK；构建 Monado 本体还需 CMake 与 vcpkg。

### 方式 A：安装包安装（推荐）

1. 从 [GitHub Releases](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases/tag/V1.1.5) 下载最新的 V1.1.5 安装包 `HWvrglass-Runtime-V1.1.5-Setup.zip` 并解压；压缩包内包含安装程序、安装速查 `README.txt` 与 `SHA256SUMS.txt`。
2. 运行其中的 `HWvrglass-Runtime-Setup-V1.1.5.exe`，启动时会弹出 UAC 提权。
3. 按中文五步向导完成：
   - 首屏：声明（非盈利开源、与华为无关、作者与 GitHub 地址）；
   - 组件路径页：自动检测并确认官方助手 / Steam / SteamVR / 6DoF 驱动四项路径（未检测到的项可手动浏览选择）；
   - 显卡支持页：选择显卡是否受官方助手支持（默认不预选）；支持时快捷方式打开官方助手及侧栏 OpenXR 按钮，不支持时快捷方式直接打开 `OpenXR.exe`；
   - 安装位置页：默认安装到 `%LOCALAPPDATA%\Programs\HWvrglass-Runtime`，可更改；
   - 点击「安装」释放文件并完成配置。
   - 升级：检测到旧版本时会先确认，备份个人设置（`hwrx.config.json`、`hwrx.desktop.state*`、`profiles\` 头显配置快照、`tools\fusion\profiles\` 自定义手柄档案），完整卸载旧版本后再全新安装并恢复个人设置。
4. 安装完成后，桌面与开始菜单会出现「VRGlass 助手」快捷方式，名称和说明保持一致；打开目标按第 3 步选择：支持官方助手时先启动官方助手（侧栏附带 OpenXR 切换按钮），不支持时直接启动安装根目录的 `OpenXR.exe` 运行时控制中心。安装根目录始终提供 `OpenXR.exe` 供直接启动。

安装向导会写入 `assistant_dir.txt` 与 `env_paths.txt`，注册计划任务 `HwrxSetOpenXR`（免 UAC 切换 OpenXR 运行时）与 `HwrxStopConflicts`（高权限关闭官方助手 / SteamVR），将本运行时设为系统 OpenXR 运行时（原设置自动备份），并把 `<安装目录>\tools` 加入用户 PATH。

> 安装包与安装速查的校验和以压缩包内 `SHA256SUMS.txt` 为准（V1.1.5 的 Release 仅提供一个压缩包附件）。

### 方式 B：便携目录运行（从 Release 载荷目录）

在发布目录中直接运行：

```powershell
.\start.ps1                # 启动运行时（守卫检查 → posehost → monado-service → overlay / 控制中心）
.\start.ps1 -Game 620980   # 启动运行时并拉起指定 Steam AppID
.\stop.ps1                 # 切回官方助手（与控制中心按钮同一条路径），停止运行时
```

如需把本运行时注册为系统默认 OpenXR 运行时（管理员 PowerShell）：

```powershell
.\install-openxr.ps1           # 写入 runtime\openxr_hwrx.json 并设置 HKLM ActiveRuntime
.\install-openxr.ps1 -Uninstall  # 恢复之前的 ActiveRuntime
```

### 配置

- 运行时配置位于发布目录根部的 `hwrx.config.json`，由 `run_runtime.ps1` 按 `envmap.txt` 用纯 PowerShell 映射为环境变量（`tools/hwrx_config.py` 为开发辅助）；修改后重启运行时生效（`desktop.*` 中部分键保存时扁平化到 `hwrx.desktop.state`，桌面窗 0.5 s 内热加载）。
- 详细配置项见[配置说明](#配置说明)。

### 运行

- 首次启动前先打开控制中心「显示」页，在“显示输出（手动选择）”列表中选择实际连接眼镜的“显卡 + 显示器”组合并点击「保存并重启运行时」；未选择或保存项当前不可用时会提示并保持运行时停止，不会自动改用其他显示器。
- 启动运行时后，在控制中心点击切换按钮（或在官方助手侧栏点击 OpenXR 按钮）即可在“官方助手 / 本运行时”之间切换；也可直接运行安装目录根部的 `OpenXR.exe`。官方助手已打开时，`OpenXR.exe` 会显示「官方助手已打开，请关闭」并等待其关闭后继续启动。
- 随后直接从 Steam 或命令行启动 OpenXR 应用，应用会使用本运行时（`install-openxr.ps1` 安装后由系统 `ActiveRuntime` 指向本运行时）。

---

## 使用示例

### 最小可用示例：运行 Khronos 官方示例 `hello_xr`

```powershell
# 1. 启动运行时
.\start.ps1

# 2. 另一个终端运行 hello_xr（D3D11）
.\hello_xr.exe -g D3D11

# 3. 结束后切回官方助手
.\stop.ps1
```

### 常见场景

- **从 Steam 启动游戏**：安装向导已将本运行时设为系统 OpenXR 运行时；启动运行时后直接启动游戏即可（SteamVR 独占游戏需要外部转换层）。
- **切换运行时**：使用控制中心的“OpenXR / OpenVR”切换按钮、安装根目录 `OpenXR.exe`，或运行 `tools\hwrx-switch.exe --to-runtime` / `--to-official`。控制中心右上角 X 只清理运行时并关闭窗口；OpenVR 按钮清理完成后再打开官方助手。
- **VR 内操作**：长按菜单键呼出主菜单，可调重置视角、瞳距、距离、大小、输入、相机透视、校准空间、枪声 / 震感等；菜单模式下手模与枪模缩放为 0.5。手柄指向偏差可在校准空间「6DoF 手柄校准」中左右手分别指向中心准星按扳机采样。
- **使用 OpenXR API Layer（如 OpenXR Toolkit）**：在控制中心「层管理」页启用对应层，或使用 `hwrx-layer.exe --run <exe>` 为单个应用注入；隐式层按应用禁用会写入 manifest 的 `disable_environment`；默认全关，下一个应用会话生效。
- **3DoF 无套件使用**：仅连接眼镜即可，`hwrx-3dof` 自动发布姿态；无手柄也可以玩座位型游戏，按 `Ctrl+Alt+R` 即可重置注视点，无手柄时不会弹出呼出菜单；如需外接手柄，在控制中心「输入」页启用 CF20 蓝牙手柄并完成蓝牙连接。

---

## 配置说明

配置文件：发布目录根部的 `hwrx.config.json`（`version: 2`）。运行时启动时由 `run_runtime.ps1` 按 `envmap.txt` 用纯 PowerShell 映射为环境变量；**shell 中已设置的同名环境变量优先**，需要配置文件优先时可在启动前执行 `python tools\hwrx_config.py --force`（开发辅助）。值为 `null` 表示不设置该环境变量，交由 Monado 或驱动使用内部默认。

### `compositor`（合成器 / 运行时）

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `display_output` | 字符串 | `""` | 手动选择的显示输出稳定标识（`HWRX_OUTPUT|1|<适配器PnP>|<显示器PnP>|<设备名>`，映射 `XRT_COMPOSITOR_MONITOR`）；默认空，不自动识别或回退；未选择 / 不可用时运行时不启动 |
| `allow_non_huawei_output` | 布尔 | `false` | 仅开发者模式可见的「非华为设备也正常输出」（`HWRX_ALLOW_NON_HUAWEI_OUTPUT`）；关闭时非华为输出强制普通窗口，打开后按正常 VR 输出，非开发者模式下自动复位 `false` |
| `gpu_index` | 整数 \| null | `null` | 强制合成器使用的 GPU 索引（`XRT_COMPOSITOR_FORCE_GPU_INDEX`）；手动选择显示输出时 `run_runtime.ps1` 会按所选适配器绑定单显卡 Vulkan ICD |
| `client_gpu_index` | 整数 \| null | `null` | 强制客户端（应用）使用的 GPU 索引 |
| `desired_mode` | 整数 \| null | `null` | 期望的显示模式索引 |
| `present_mode` | 字符串 | `"fifo"` | 呈现模式；界面显示为「垂直同步（防撕裂）」（fifo）/「低延迟（不撕裂）」（mailbox）/「最低延迟（允许撕裂）」（immediate） |
| `refresh_hz` | 字符串 | `"auto"` | 眼镜画面刷新率：`auto`（跟随屏幕）/ `90` / `70`；保存并重启运行时生效，退出运行时恢复原显示模式 |
| `exclusive` | 布尔 | `false` | 是否请求独占全屏（由 `output_mode=exclusive` 派生；仅开发者模式可选，自动抑制预览窗并强制保持前台） |
| `preferred_image_count` | 整数 \| null | `3` | 首选交换链图像数（1–4，默认 3 张即三重缓冲；开发者项） |
| `use_display_timing` | 布尔 | `true` | 是否使用显示时序 |
| `scale_percent` | 整数 | `100` | 合成缩放百分比（开发者项）；默认 100%，超过 100% 时像素量按平方增加，显卡性能不足会掉帧并出现运动拖影/重影，建议保持 100% |
| `mesh_size` | 整数 \| null | `null` | 畸变网格尺寸 |
| `compute` | 布尔 | `false` | 是否使用计算着色器路径 |
| `null_compositor` | 布尔 | `false` | 空合成器（调试用） |
| `log` | 字符串 | `"info"` | 合成器日志级别 |
| `window_taskbar` | 布尔 | `false` | 合成器输出窗口是否占任务栏 / 进入 Alt+Tab（对应控制中心「输出窗口显示在任务栏」，保存后重启生效） |
| `window_peek` | 字符串 \| null | `null` | Monado 自带桌面窥视窗口（`both` / `left` / `right`）；本项目预览窗见 `preview.*` |
| `output_mode` | 字符串 | `"direct"` | 输出方式：`direct`（直连，无边框全屏，默认）/ `extended`（扩展，窗口合成）/ `exclusive`（独占全屏（实验），仅开发者模式可选，自动抑制预览窗并强制保持前台） |

### `render`（渲染策略与画面校正）

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `viewport_scale_percent` | 整数 | `100` | 告知应用的视口缩放百分比 |
| `ipd_mm` | 数值 | `65` | IPD（毫米） |
| `origin_offset_x` / `origin_offset_y` / `origin_offset_z` | 数值 \| null | `null` | 追踪原点偏移 |
| `distortion_off` | 布尔 | `false` | 关闭畸变校正 |
| `dist_gain` | 数值 | `1.0` | 畸变增益 |
| `dist_edge` | 数值 \| null | `null` | 边缘畸变参数 |
| `ca_left` / `ca_right` | 布尔 | `false` | 左 / 右眼色差校正 |
| `ca_sign` | 数值 \| null | `null` | 色差符号 |
| `fov_left` / `fov_right` | 字符串 \| null | `null` | 左 / 右眼 FOV 覆盖值 |
| `pose_honest_ts` | 布尔 | `false` | 开发者选项专用（调试页）：`posehost` 仅在厂商位姿数值变化时推进采样时间戳，取轮询窗中点；重复的同值样本沿用旧时间戳。保存后重启运行时生效 |
| `pose_lead_relax` | 布尔 | `false` | 开发者选项专用（调试页）：每帧位姿外推的时长上限由 1 个刷新周期（90 Hz 约 11.1 ms）放宽到 1.5 个（约 16.7 ms）。保存后重启运行时生效 |

### `driver`（huawei 驱动侧）

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `disable` | 布尔 | `false` | 禁用 huawei 驱动 |
| `log` | 字符串 | `"info"` | 驱动日志级别 |
| `vendor_frame` | 布尔 | `true` | 使用厂商帧数据 |
| `origin_from_vendor` | 布尔 | `true` | 原点取自厂商数据 |
| `seated_app_mode` | 字符串 | `"auto"` | 座位型应用兼容模式（`auto` 等） |
| `pose_axis` | 字符串 \| null | `null` | 位姿轴向覆盖 |
| `pose_offset` | 字符串 \| null | `null` | 位姿偏移覆盖 |

### `input`（手柄、射线与光标）

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `stick_deadzone_center` | 数值 \| null | `null` | 摇杆中心死区 |
| `stick_deadzone_outer` | 数值 \| null | `null` | 摇杆外圈死区 |
| `trigger_threshold` | 整数 | `2` | 扳机有效档位（5 档中的第几档起算按下） |
| `aim_q` | 字符串 \| null | `null` | 瞄准姿态覆盖 |

### `play_area`（安全区 / STAGE 边界）

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `width` | 数值 | `2.0` | 边界宽度 X（米） |
| `depth` | 数值 | `2.0` | 边界深度 Z（米） |
| `radius` | 数值 | `1.0` | 圆柱边界半径（> 0 时优先于宽 / 深） |
| `warn` | 数值 | `0.3` | 边界内警示带宽度 |
| `center_x` / `center_z` | 数值 | `0.0` | 边界中心（追踪空间，米） |
| `floor` | 数值 \| null | `null` | 地面高度覆盖 |
| `eye` | 数值 | `1.2` | 视线高度参数 |

### `desktop`（桌面镜像窗）

保存时这些键扁平化为 `hwrx.desktop.state`，桌面窗 0.5 s 内热加载，无需重启运行时。

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | 布尔 | `true` | 是否启用桌面镜像窗 |
| `auto` | 布尔 | `true` | 仅无应用时显示：`true` 仅在无 VR 应用运行时显示桌面，应用启动后隐藏；`false` 始终覆盖显示 |
| `monitor_id` | 字符串 | 自动 | 所选显示器的稳定 PnP 设备 ID（优先使用）；VR 呼出菜单「切换屏幕」时与 `monitor` 一次原子写入 |
| `monitor` | 字符串 | 自动 | 兼容旧版的显示编号（如 `\\.\DISPLAY2`）；仅当 `monitor_id` 无法匹配时作为回退 |
| `mode` | 字符串 | `"放在眼前"` | 运行方式：放在眼前 / 固定在空间（开启开发者选项后额外提供“平移到眼前”调试项） |
| `distance_pct` | 数值 | `50` | 放在眼前：屏幕远近档位（0–100，步进 5） |
| `height_pct` | 数值 | `50` | 放在眼前：屏幕高度档位（0–100，步进 5） |
| `distance_m` | 数值 | `1.3` | 固定在空间：屏幕距离（0.4–6.0 m） |
| `follow_center` | 布尔 | `false` | 固定在空间：跟随中心（仅 6DoF 可开启，3DoF 自动清除且不可选）；屏幕中心位置固定，屏面始终正对头显 |
| `width_m` | 数值 | `1.8` | 屏幕大小（宽度，米，0.3–8.0）；两种模式通用 |
| `curvature_deg` | 数值 | `0` | 屏幕弯曲角度（0–160°，步进 5）；仅“放在眼前”模式可用，固定在空间模式禁用并强制为平面；曲率变化以屏幕中心为锚点保持位置不变 |
| `opacity` | 数值 | `1.0` | 不透明度（0.10–1.00，步进 0.05） |

### `runtime` / `menu` / `preview` / `window` / `developer`

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `runtime.idle_session` | 布尔 | `true` | 无应用时保持空闲会话 |
| `menu.require_input_device` | 布尔 | `true` | 无有效手柄输入时忽略菜单键并自动关闭菜单（纯 3DoF 无手柄防误弹）；`false` 仅用于调试 |
| `preview.enabled` | 布尔 | `true` | 合成器内置桌面预览窗口开关（仅 VR 运行时可用，默认打开，可在运行中开关 / 重置） |
| `preview.aspect` | 字符串 | `"16:9"` | 预览窗宽高比预设 |
| `preview.width` / `preview.height` | 整数 | `960` / `540` | 预览窗分辨率（右眼纹理裁剪，最大 1600×1600） |
| `preview.fps` | 整数 | `30` | 预览窗刷新率 |
| `window.shrink_game` | 布尔 | `true` | 会话期间把游戏桌面窗口缩小到右上角，退出时恢复原窗口位置与样式，异常退出后下次启动恢复 |
| `developer.enabled` | 布尔 | `false` | 开发者模式（开放隐藏的开发者项；所有仅开发者可见的设置名称前统一加【开发者】标记） |

### `cf20` / `passthrough`

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `cf20.enabled` | 布尔 | `false` | 启用 CF20 BLE 固定位置 3DoF 手柄（仅 6DoF 套件缺席时生效，套件优先；运行时启动时读取） |
| `cf20.profile` | 整数 | `0` | 设备档案索引（控制中心“下一档案”切换） |
| `cf20.offset_right_m` | 数值 | `0.16` | 右手固定偏移：右（米） |
| `cf20.offset_up_m` | 数值 | `-0.15` | 右手固定偏移：上（米） |
| `cf20.offset_forward_m` | 数值 | `0.35` | 右手固定偏移：前（米） |
| `cf20.deadzone` | 数值 | `0.15` | 触摸板 / 摇杆死区 |
| `passthrough.camera` | 整数 | `0` | 相机透视使用的摄像头索引 |

### `debug`（调试）

| 配置项 | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `debug_gui` | 布尔 | `false` | 调试 GUI |
| `print_options` | 布尔 | `false` | 打印选项 |
| `debug_entrypoints` | 布尔 | `false` | 打印 OpenXR 入口 |
| `csv` | 字符串 \| null | `null` | CSV 输出路径 |

---

## 命令与接口参考

### `tools\hwrx-switch.exe`

官方助手与本运行时之间的切换器（图形界面为官方助手侧栏按钮）。

| 参数 | 说明 |
| --- | --- |
| `--to-runtime` | 打开控制中心启动窗口（显示正在启动、关闭冲突项、启动运行时并检测眼镜） |
| `--to-official` | 无窗口切换：停止本运行时并恢复官方助手 |
| `--cleanup-runtime` | 仅停止本运行时并清理进程，不启动官方助手（配合 `--keep-panel` 供控制中心 X 使用） |
| `--overlay-only` | 只在官方助手上绘制侧栏 OpenXR 切换按钮 |
| `--sync-openxr` | 仅把系统 OpenXR `ActiveRuntime` 修正为本运行时 |
| `--launch` | 启动官方助手并在其侧栏绘制 OpenXR 切换按钮（`--target`、`--assistant`、`--anchor`、`--btn-x/y/w/h`、`--bg/--fg/--hot` 可定制） |
| `--official` | 确保只有一个官方助手实例在运行 |
| `--paths` | 打印本机解析到的工具 / 运行时 / 官方助手路径 |
| `--no-handover` / `--debug` | 仅显示按钮不做切换 / 调试日志 |

### `tools\hwrx-layer.exe`

OpenXR API Layer 管理器命令行（同一功能可在控制中心「层管理」页使用）。

| 命令 | 说明 |
| --- | --- |
| `--list` | 列出显式 / 隐式层并预检（含 x86 不兼容标记） |
| `--enable <layer-name-or-manifest>` | 全局启用指定层（写入 HKLM 隐式层时自动申请管理员）；同名多层按名称一起切换，传 manifest 路径可精确指向单条 |
| `--disable <layer-name-or-manifest>` | 全局禁用指定层；同名多层一起切换 |
| `--disable-all` | 逐条禁用所有由本工具管理的层 |
| `--app <exe> --layer <name> --enable\|--disable\|--delete` | 按应用规则添加 / 切换 / 删除层；对隐式层禁用会写入 manifest 的 `disable_environment` 变量 |
| `--rules` | 列出按应用规则 |
| `--show-env <exe>` | 显示对指定 exe 生效的层环境变量 |
| `--run <exe> [args...]` | 以注入层的方式启动指定 exe（默认全关） |

### `tools\hwrx_config.py`

```powershell
python tools\hwrx_config.py            # 输出 PowerShell 形式的 $env:NAME='value'
python tools\hwrx_config.py --format cmd  # 输出 cmd 形式 set NAME=value
python tools\hwrx_config.py --dump     # 列出 key / value / 来源
python tools\hwrx_config.py --force    # 配置文件的优先级高于 shell 已有变量
```

### 脚本

| 脚本 | 参数 | 说明 |
| --- | --- | --- |
| `start.ps1` | `-Game <AppID>`；`-NoDesktop` | 调用 `run_runtime.ps1` 启动运行时；可附带启动 Steam 游戏 |
| `OpenXR.exe` | — | 安装根目录的直接启动器，启动控制中心 `--boot-direct`；官方助手已打开时等待其关闭 |
| `run_runtime.ps1` | `-SkipGuard`；`-Force`；`-BootPanelPid <pid>` | 守卫检查（面板是否为 DisplayPort 显示器、官方助手是否占用）→ 停旧实例 → 启动 posehost / monado-service / 3dof / fusion / 桌面 / overlay / 控制中心；`-BootPanelPid` 保留启动流程中的控制中心 |
| `stop.ps1` | — | 调用 `hwrx-switch.exe --to-official` 切回官方助手并停止运行时 |
| `install-openxr.ps1` | `-Uninstall` | 以管理员身份写入 / 恢复系统 OpenXR `ActiveRuntime` |
| `apply-openxr.ps1` | — | 由计划任务 `HwrxSetOpenXR` 调用，按 `openxr.target` 切换 `ActiveRuntime` |
| `register-openxr-task.ps1` | — | 注册计划任务 `HwrxSetOpenXR` 与 `HwrxStopConflicts` |
| `stop-conflicts.ps1` | — | 由计划任务 `HwrxStopConflicts` 高权限调用，关闭官方助手 / SteamVR 并写 `tools\stop-conflicts.log` |
| `tools\guard\hwrx-guard.exe` | `--root <目录>`；`--dry-run`；`--no-sync` | 运行期守卫：按 `blocked-runtimes.txt` 结束其他 OpenXR 运行时进程，持续校验 `ActiveRuntime` 并写回；由 `HwrxGuard` 计划任务启动 |
| `blocked-runtimes.txt` / `blocked-removals.txt` | — | 拦截名单（6 列 TAB，`exe_name=*` 表示目录通配）与移出记录（tombstone；控制中心移出时写入，下次启动运行时生效） |
| `反馈信息详情.cmd` / `tools\hwrx-feedback.ps1` | `--no-pause`（供脚本调用） | 生成 / 覆盖安装根 `反馈信息详情.txt` 诊断报告；同时采集 Vulkan ICD 注册表、活动显示输出、环境变量、配置、启动器列表与日志摘要 |
| `tools\hwrx-display-reset.ps1` | `-Quiet`；`-ProbeOnly` | 面板异常（黑屏 / 未作为显示器挂载）时恢复显示输出；`-ProbeOnly` 只读检测面板是否可用 |

### 安装程序

```text
HWvrglass-Runtime-Setup-V1.1.5.exe                # 图形向导（默认）
  --check <输出文件>                                          # 检测本机组件并输出结果
  --install <目录> [--no-shortcuts] [--no-system] [--gpu-official | --gpu-unsupported]
                                                              # 静默安装；--gpu-unsupported 快捷方式直接打开 OpenXR.exe
```

安装目录内的 `uninstall.exe` 负责卸载：停止运行时进程、恢复原 OpenXR 设置、删除计划任务 `HwrxSetOpenXR` / `HwrxStopConflicts` 与 PATH 项、删除桌面 / 开始菜单快捷方式并删除整个安装目录（不会保留个人设置）。覆盖安装新版本时，安装向导会先完整卸载旧版本，再安装新版本并恢复个人设置（配置、桌面/校准状态、头显配置快照与自定义手柄档案）。

---

## 开发指南

### 环境

- Visual Studio Build Tools 2022（MSVC x64）与 Windows 10/11 SDK；`build_env.cmd` 通过 `vswhere.exe` 自动定位并调用 `vcvars64.bat`。
- CMake 与 vcpkg（仅构建 Monado 时需要）。

### 构建独立工具与 posehost

```cmd
build_tools.cmd
```

将依次构建：`tools\panel\hwrx-panel.exe`、`tools\overlay\hwrx-overlay.exe`、`tools\3dof\hwrx-3dof.exe`、`tools\fusion\hwrx-fusion.exe`、`tools\desktop\hwrx-desktop.exe`、`tools\switch\hwrx-switch.exe`、`tools\light\hwrx-light.exe`、`tools\light\hwrx-pcmode.exe`、`tools\selfcheck\hwrx-selfcheck.exe`、`tools\watch\hwrx-watch.exe`、`fakehost\posehost.exe`。

`tools\layer\hwrx-layer.exe` 单独使用 `tools\layer\build.cmd` 构建。overlay 的 OpenXR 导入库在 `tools\overlay\obj\openxr_loader.lib` 现场生成（使用 `third_party\openxr_loader\openxr_loader.def`），无需提交 `.lib` / `.dll`。

运行 overlay / OpenXR 客户端时，需要把 OpenXR Loader 的 `openxr_loader.dll` 放到 `tools\` 目录（Release 包已自带）。可从 OpenXR-SDK-Source 官方项目构建，或从官方 Release 获取对应的 Windows x64 版本。

### 构建 Monado 运行时

`monado/` 为 Monado 25.1.0 源码树，按 Monado 的 CMake 流程以 Windows x64 配置构建，启用 `huawei` 驱动与本项目的合成器改动，产物 `monado-service.exe`、`openxr_monado.dll` 及其依赖 DLL 放入发布目录的 `runtime\`。上游文档见 `monado/README.txt`、`monado/CMakePresets.json` 与 `monado/vcpkg.json`。`build_tools.cmd` 不构建 Monado 本体。

### 测试

```cmd
tools\fusion\build_test.cmd   :: 协议、档案与缓存离线单测
tools\layer\build_test.cmd    :: 隔离 HKCU 注册表根与临时目录的离线单测
```

一致性测试使用 Khronos OpenXR-CTS（`conformance_cli` v1.1.65），结果见[兼容性与验证](#兼容性与验证)。

### 日志与磁盘占用

运行时会在安装目录写几份诊断日志，均为追加写：`panel_guard.log`（启动与自愈 / 看门狗事件）、`watch.log`、`hwrx-switch.log`（切换与自愈）、`openxr_target.log`、`display_reset.log`，以及 `tools\` 下各工具自己的一份。事件级日志一次启动量级在 1 KB 以内。

启动时会把上述日志裁到上限：超过 1 MB 只保留尾部 256 KB，被裁过的文件首行会写一条「日志已裁剪 …」说明。只裁本运行时自己产生的文件名，用户放置的其他日志不动。需要全清时，退出运行时后直接删除这些 `.log` 文件即可，不影响任何功能。

驱动中的逐秒调试探针（共享内存原始值、手柄位姿、槽位扫描、`HUAWEI_DIAG`、`HWAPP` 等）默认关闭，排障时用环境变量打开，不要写进默认启动脚本：

```cmd
set HWRX_DIAG_RAW=1
```

另外 `HWRX_OXR_DIAG=1` 时 OpenXR 校验输出追加到 `oxr_err.log`，`HWRX_SPACE_LOG` 可指定空间校准日志位置。

### 姿态链路上的定时器精度

`posehost.exe` 每 5 ms 轮询一次厂商驱动位姿，`hwrx-3dof.exe` 每 1 ms 轮询一次眼镜 IMU，`hwrx-fusion.exe` 每 8 ms 轮询一次外接手柄。Windows 默认把 `Sleep` 量化到 15.6 ms（Win10 2004 之后按进程生效，别的进程调过不会生效），因此这几个进程都在启动时调用一次 `timeBeginPeriod(1)`：实测 `Sleep(5)` 从 15.79 ms（约 63 Hz）降到 5.98 ms（约 167 Hz），`Sleep(1)` 从 15.77 ms 降到 2.04 ms（约 489 Hz）。不调用时发布节拍只有 63 Hz、位姿最高滞后约 15.6 ms，外推补不回来。

核实方式：看 `fakehost.log` 最后一行 `done, polls=N elapsed=…ms avg=… Hz`，正常应 ≥ 150 Hz；`hwrx-3dof.exe simulate` 的发布节拍实测约 450~480 Hz。3DoF 姿态与 6DoF 一样从采样时间外推到显示时刻（上限一帧，角速度取眼镜 IMU，位置不外推）。

`hwrx-fusion.exe` 与上述两个进程同法处理：可在日志中观察其 `Sleep(8)` 轮询节拍（此项已在 V1.1.3 真机验收中确认，V1.1.4-RC 未改动）。桌面模式窗口 `hwrx-desktop.exe` 同样调用 `timeBeginPeriod(1)`，使其按 90 Hz 排程的 `Sleep(11)` 从约 64 Hz 恢复到约 11.5 ms 节拍。

### 可选的位姿测量与调优环境变量

以下环境变量默认均不设置，行为与默认一致：

| 环境变量 | 作用 |
| --- | --- |
| `HWRX_PROFILE_OUT=<csv>` | 为 `posehost` 开启分段计时（`RunFrame` / `GetPose` / `shm_publish`）与轮询节拍，写入 CSV（默认关闭，循环内不调用计时） |
| `HWRX_POSEHOST_PRIO=0` | 关闭 `posehost` 轮询线程默认的 `ABOVE_NORMAL` 优先级提权 |
| `HWRX_POSEHOST_CORE=<n>` | 将 `posehost` 轮询线程绑定到指定 CPU 核心（默认不绑） |
| `HWRX_HONEST_TS=1` | 对应配置 `render.pose_honest_ts` |
| `HWRX_RELAX_MAX_LEAD=1` | 对应配置 `render.pose_lead_relax` |

---

## 部署与发布说明

仓库不包含编译好的二进制。发布时将自行编译的 exe / dll 与 `packaging/` 组合为如下目录（**不得**放入任何华为官方文件、SteamVR 文件、日志或个人配置）：

```text
HWvrglass-Runtime-V1.1.5/
├─ start.ps1 / stop.ps1 / run_runtime.ps1 / supervise_runtime.ps1
├─ install-openxr.ps1
├─ 反馈信息详情.cmd / 反馈信息详情.txt（报告由用户双击生成，不随包分发）
├─ uninstall.exe                    # build_installer.cmd 编译后放入
├─ hwrx.config.json / hwrx.desktop.state / LICENSE
├─ THIRD_PARTY_NOTICES.txt
├─ third_party_licenses/
├─ runtime/
│  ├─ monado-service.exe / openxr_monado.dll / posehost.exe
│  ├─ openxr_hwrx.json（首次启动或 install-openxr 时生成）
│  ├─ envmap.txt
│  └─ cjson.dll / hidapi.dll / libusb-1.0.dll / pthreadVCE3.dll / SDL2.dll / vulkan-1.dll
└─ tools/
   ├─ hwrx-switch.exe / hwrx-panel.exe / hwrx-overlay.exe
   ├─ hwrx-desktop.exe / hwrx-light.exe / hwrx-pcmode.exe / hwrx-layer.exe
   ├─ hwrx-display-reset.ps1 / hwrx-feedback.ps1 / hwrx_config.py / openxr_loader.dll
   ├─ apply-openxr.ps1 / register-openxr-task.ps1
   ├─ hwrx.desktop.state
   ├─ 3dof/hwrx-3dof.exe
   └─ fusion/hwrx-fusion.exe、fusion/profiles/*.json
```

`packaging/` 中的启动脚本假设发布根目录布局；`run_runtime.ps1` 优先读取安装程序写入的 `assistant_dir.txt`（官方助手目录）与 `env_paths.txt`（四项组件路径，含 `6dof=` / `assistant=`），其次查找用户本机的标准华为官方安装路径，找不到时提示用户自行安装官方驱动。

### 打包单文件安装程序

用系统自带的 .NET Framework 4.x 编译器生成安装向导（无额外依赖）：

```cmd
installer\build_installer.cmd <发布目录> <输出exe>
```

脚本把发布目录打成 zip（并临时编译 `Uninstaller.cs` 为 `uninstall.exe` 放入根目录）嵌入 exe 作为资源；`installer\README.txt` 随安装包一起发布。

### 发布附件

- 当前对外版本：`V1.1.5`（正式版；长期优化与兼容适配版本）
  - 下载包 `HWvrglass-Runtime-V1.1.5-Setup.zip`（Release 唯一附件）：包含 `HWvrglass-Runtime-Setup-V1.1.5.exe`、安装速查 `README.txt` 与 `SHA256SUMS.txt`。
  - V1.1.4 为长期常驻优化项目，不单独发布正式版；其 beta / RC / RC1 中已验证可用改动全部并入 V1.1.5。
  - 首次安装或升级后必须先打开控制中心「显示」页选择实际连接眼镜的“显卡 + 显示器”输出并保存；未选择或保存项不可用时运行时不启动。
  - SHA256 见压缩包内 `SHA256SUMS.txt`（Release 说明同步列出）。
- 历史版本：V1.0（发布附件沿用旧项目名 `HWvrglass-Runtime-V1.0-Setup.zip` / `HWvrglass-Runtime-Setup-V1.0.exe`，不再更名）

---

## FAQ 与故障排查

**Q：启动运行时后眼镜黑屏，或 `run_runtime.ps1` 报“面板没有作为显示器挂在桌面上”？**
A：先在控制中心首页点击“点亮眼镜”（停运行时 → 切回 PC 模式 → 厂商 HID PC-mode 指令 → 显示模式 90→70→90 重新初始化面板，最多等待 20 秒）；若仍黑屏，再运行 `tools\hwrx-display-reset.ps1`，或断开眼镜 USB-C 约 10 秒再插回。运行时启动期间 overlay 会申请显示器保持唤醒，避免静置休眠黑屏。

**Q：`run_runtime.ps1` 提示官方助手正在运行并拒绝启动？**
A：官方助手占用面板时本运行时不启动。通过桌面快捷方式 / 控制中心切换到 OpenXR（用 `HwrxStopConflicts` 高权限关闭官方助手），或直接运行 `OpenXR.exe`：若官方助手已打开，控制中心会提示“官方助手已打开，请关闭”并等待，手动关闭后自动继续。

**Q：控制中心右上角 X 与首页 OpenVR 按钮有什么区别？**
A：X 显示“正在关闭”，清理本运行时后直接关闭窗口，不拉起官方助手；OpenVR 按钮走同一关闭流程，清理完成后再打开官方助手与侧栏 OpenXR 按钮。

**Q：6DoF 手柄指向偏了，或游戏中的手柄模型方向反了？**
A：进入 VR 主菜单 →「校准空间」→「6DoF 手柄校准」，分别点击左手校准 / 右手校准，将手柄圆环朝上指向中心准星并按一次扳机采样。左右手校准独立保存到 `hwrx.desktop.state.ctrl6dof` 并在重启后加载；点击「恢复默认」可同时清除。

**Q：OpenXR 应用找不到本运行时？**
A：确认已运行 `install-openxr.ps1`（管理员）或安装向导已将 `ActiveRuntime` 指向 `runtime\openxr_hwrx.json`；也可以直接运行 `tools\hwrx-switch.exe --to-runtime` 切换。

**Q：SteamVR 独占游戏无法直接运行？**
A：本运行时只支持声明了所需扩展的 OpenXR 应用；SteamVR 独占游戏需要外部转换层。

**Q：手柄按键错乱或扳机不触发？**
A：在控制中心 / 主菜单切换交互档（Generic / Touch），调整扳机有效档位与摇杆死区。

**Q：层管理器中添加的 OpenXR API Layer 不生效？**
A：层设置在下一个应用会话生效；确认层对应扩展已被本运行时声明，且 `hwrx-layer.exe --show-env <exe>` 输出正确（隐式层会输出对应 `disable_environment` 变量）。同名 x64 / x86 层按名称统一开关，32 位 x86 层会被标记为不兼容并禁止启用。

**Q：外接 CF20 手柄无法连接？**
A：在控制中心「输入」页启用 CF20 并连接蓝牙（已连接过的地址会缓存用于直连）；6DoF 套件在位时套件始终优先。

---

## 贡献指南

欢迎 fork、开 Issue、提 Pull Request：修 bug、加功能、补文档、反馈兼容问题均可。

可以从以下方向入手：

- 新游戏 / 新应用兼容：带日志开 Issue（请先移除设备序列号和个人路径）。
- 手柄与输入：新的交互档 / 映射方案。
- 3DoF / 6DoF 追踪与位姿：更稳的姿态、延迟优化、丢追踪恢复策略。
- 显示与光学：畸变、投影、IPD 模型、更广 FOV 尝试。
- 运行时界面与工具：主菜单、桌面模式、校准流程、控制中心体验。
- 扩展支持：新增扩展广告请在 PR 中附 CTS 验证结果。
- 文档与翻译：README、排障手册、英文版文档。

提 PR 前：

1. 先开 Issue 说明要改什么（尤其是较大改动），避免重复或方向不一致；
2. 改完自测并保留可复现的证据（日志、CTS 结果等）；
3. 不要提交任何厂商专有文件、官方 DLL、反汇编 / 逆向产物或个人日志；
4. 遵循仓库现有的代码风格与文件布局。

---

## License

- 本仓库自有代码采用 **Boost Software License 1.0**，见根目录 [`LICENSE`](LICENSE)。
- 上游组件及 Release 运行时 DLL 的许可说明见 [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt)；完整文本见 `monado/LICENSES/` 与 `third_party/licenses/`。
- 官方驱动及其接口的使用受华为许可协议约束；本项目不提供、不托管官方驱动。

---

## 致谢与免责声明

- 感谢 Monado、OpenXR-SDK-Source、OpenComposite 等开源项目的贡献者（详见 `THIRD_PARTY_NOTICES.txt`）。
- 本项目按“现状”提供，不对兼容性、稳定性或特定用途适用性作任何保证。
- 使用前请自行确认符合当地法律、设备许可协议和第三方软件许可。
- “HUAWEI”“HUAWEI VR Glass”等名称与商标归其权利人所有，本项目与华为及其关联公司无关。
