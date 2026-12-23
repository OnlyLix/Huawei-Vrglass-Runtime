# HUAWEI VR Glass OpenXR Runtime（社区非官方项目）

非官方社区项目：在 Windows 上通过 OpenXR 运行时使用华为 VR Glass（CV10）及 6DoF 套件，支持眼镜单体 3DoF。

> **非官方声明**
> 本项目为个人/社区开发的开源项目，与华为及其关联公司没有隶属、赞助、授权或官方认可关系。
> “HUAWEI”“HUAWEI VR Glass”等名称和商标归其权利人所有，本仓库仅用于说明兼容设备。
> 本项目不包含、不再分发华为官方驱动、官方助手、`Hmd.dll`、`driver_huaweiVR.dll` 或任何厂商专有二进制文件。

普通用户请直接阅读 **[使用说明.txt](使用说明.txt)**。本文件面向想了解源码结构、自行构建和发布的人。

开发过程中实际执行过的 Khronos OpenXR CTS 阶段性摘要与真机验证记录见 **[验证记录.txt](验证记录.txt)**，代表性 CTS 原始结果见 `验证证据/`。这些是开发阶段的子集测试结果，不等同于 Khronos OpenXR 合规认证。

## 仓库内容

本仓库只包含源代码和构建脚本，不包含编译产物和厂商专有文件：

- `monado/`：Monado 25.1.0 源码、`huawei` 驱动改动及上游设计与构建文档（`monado/doc/`，Markdown 文档统一为 `.txt`）
- `fakehost/`：用于加载用户本机官方驱动的 `posehost` 源码
- `tools/panel/`：运行时控制中心/菜单源码
- `tools/overlay/`：菜单/桌面/校准 overlay 与手模、沙漠之鹰模型源码
- `tools/3dof/`：眼镜单体 3DoF 姿态发布器源码
- `tools/desktop/`：桌面模式窗口源码
- `tools/switch/`：运行时/官方助手切换器源码
- `tools/light/`：点亮面板、切回 PC 模式辅助工具源码
- `tools/hwrx_config.py`：配置 JSON 到环境变量的映射工具
- `packaging/`：Release 包使用的启动、停止、OpenXR 注册脚本、默认配置和中文使用说明
- `third_party/openxr_loader/`：OpenXR Loader 导出定义（用于生成导入库，不含二进制）
- `third_party/licenses/`：Release 运行时依赖的第三方许可文本
- `monado/LICENSES/`：Monado 上游第三方许可文本

仓库中**不包含**：

- `HwPCVRAssistant` 官方助手
- `Hmd.dll`、`driver_huaweiVR.dll`、`VR6DOF.dll` 等华为官方组件
- `vrclient_x64.dll` 等 SteamVR / OpenComposite 文件
- 反汇编文本、逆向脚本、抓包、日志、设备序列化配置、截图和编译产物

## 从源码构建

环境要求：

1. Windows 10/11 x64
2. Visual Studio Build Tools 2022（含“使用 C++ 的桌面开发”/MSVC x64 工具）和 Windows 10/11 SDK
3. CMake 与 vcpkg（仅在构建 Monado 时需要）

### 1. 一键构建 posehost 和全部工具

在仓库根目录运行：

```bat
build_tools.cmd
```

脚本会自动通过 `vswhere.exe` 查找最新的 Visual Studio 安装并调用 `vcvars64.bat`，不需要手改本机路径。它会构建：

- `tools\panel\hwrx-panel.exe`
- `tools\overlay\hwrx-overlay.exe`
- `tools\3dof\hwrx-3dof.exe`
- `tools\desktop\hwrx-desktop.exe`
- `tools\switch\hwrx-switch.exe`
- `tools\light\hwrx-light.exe`
- `tools\light\hwrx-pcmode.exe`
- `fakehost\posehost.exe`

overlay 的 OpenXR 导入库会在 `tools\overlay\obj\openxr_loader.lib` 现场生成（使用 `third_party\openxr_loader\openxr_loader.def`），不需要把 `.lib` 或 `.dll` 提交到仓库。

运行 overlay / OpenXR 客户端时，需要把 OpenXR Loader 的 `openxr_loader.dll` 放到 `tools\` 目录（Release 包已经自带）。源码仓库不提交这个二进制；可从 OpenXR-SDK-Source 官方项目构建，或从官方 Release 获取对应的 Windows x64 版本。

### 2. 构建 Monado 运行时

`monado/` 是 Monado 25.1.0 源码树，按 Monado 的 CMake 流程配置并构建 Windows x64 目标，例如生成 `monado-service.exe` 和 `openxr_monado.dll`。

常用上游文档见 `monado/README.txt`、`monado/CMakePresets.json` 和 `monado/vcpkg.json`。构建时需要：

- 以 Windows x64 配置；
- 启用 `huawei` 驱动和本项目的合成器改动；
- 将构建产物 `monado-service.exe`、`openxr_monado.dll` 及其依赖 DLL 放入 Release 的 `runtime\`。

> 说明：本项目没有把完整 Monado 的依赖打包进仓库，因此 Monado 本体仍需 CMake + vcpkg 环境；`build_tools.cmd` 只负责仓库内自研的 posehost 和全部独立工具。

## 组装 Release

仓库不包含编译好的二进制。发布时把自行编译的 exe/dll 和 `packaging/` 组合成如下目录，且**不得放入任何华为官方文件、SteamVR 文件、日志或个人配置**：

```text
HuaweiXR-Runtime-25.1.0/
  start.ps1
  stop.ps1
  run_runtime.ps1
  supervise_runtime.ps1
  install-openxr.ps1
  hwrx.config.json
  README.txt
  LICENSE
  THIRD_PARTY_NOTICES.txt
  third_party_licenses/
  runtime/
    monado-service.exe
    openxr_monado.dll
    posehost.exe
    openxr_hwrx.json           （首次启动或 install-openxr 时生成）
    envmap.txt
    cjson.dll
    hidapi.dll
    libusb-1.0.dll
    pthreadVCE3.dll
    SDL2.dll
    vulkan-1.dll
  tools/
    hwrx-switch.exe
    hwrx-panel.exe
    hwrx-overlay.exe
    hwrx-desktop.exe
    hwrx-light.exe
    hwrx-pcmode.exe
    hwrx-display-reset.ps1
    hwrx_config.py
    openxr_loader.dll
    hwrx.desktop.state
    3dof/
      hwrx-3dof.exe
```

`packaging/` 里的启动脚本假设 Release 根目录布局；`run_runtime.ps1` 会优先从用户本机的标准华为官方安装路径查找 `Hmd.dll`，找不到时提示用户自行安装官方驱动。

## 许可

- 本仓库自有代码采用 Boost Software License 1.0，见根目录 `LICENSE`。
- 上游组件及 Release 运行时 DLL 的许可说明见 `THIRD_PARTY_NOTICES.txt`；完整文本见 `monado/LICENSES/` 和 `third_party/licenses/`。
- 官方驱动及其接口的使用受华为许可协议约束；本项目不提供、不托管官方驱动。

## 免责声明

本项目按“现状”提供，不对兼容性、稳定性或特定用途适用性作任何保证。
使用前请自行确认符合当地法律、设备许可协议和第三方软件许可。