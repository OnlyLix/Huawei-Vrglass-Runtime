# Huawei-Vrglass-Runtime

> A native Windows OpenXR runtime for HUAWEI VR Glass (CV10) — unofficial community project, based on Monado 25.1.0, supporting 3DoF with the headset alone and 6DoF with the official 6DoF kit.

![Version](https://img.shields.io/badge/version-V1.1.5-blue) ![License](https://img.shields.io/badge/license-BSL--1.0-green) ![Platform](https://img.shields.io/badge/platform-Windows%2010%2F11%20x64-lightgrey) ![Language](https://img.shields.io/badge/language-C%2FC%2B%2B%20%7C%20PowerShell%20%7C%20C%23-blue)

**V1.1.5** · [Releases](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases/tag/V1.1.5) · [中文说明](README.md) · [CHANGELOG](CHANGELOG.txt)

- Project name: `Huawei-Vrglass-Runtime` (in use since V1.1.0; V1.0 release artifacts and the V1.1.x installer executable keep the old name `HWvrglass-Runtime`)
- Current release: `V1.1.5` (stable release; V1.1.4 remains a long-running continuous optimization project without a standalone final release, and its completed beta / RC / RC1 changes are all merged into this release; previous stable release: `V1.1.3`)
- Repository: `https://github.com/OnlyLix/Huawei-Vrglass-Runtime`

> The V1.1.5 package contains the single-file installer and quick installation notes `README.txt`; see this README and `CHANGELOG.txt` for the full configuration reference, developer notes and troubleshooting.

### V1.1.5 highlights

**Release goal and why V1.1.4 was skipped**

- **Long-term optimization and compatibility adaptation**: V1.1.5 is not a one-off feature finish line. It continues long-term work on OpenXR specification consistency, frame pacing stability, input reliability, and compatibility with emulators, third-party OpenXR layers and accessory ecosystems.
- **Why there is no standalone V1.1.4 final release**: V1.1.4 was designated as a long-running resident optimization project covering compatibility, performance and stability work that cannot be closed out as a "fully complete" release in a short period. Its verified beta / RC / RC1 changes are therefore merged into V1.1.5 so the ongoing project is not mislabeled as a finished release.

**Main changes in this release**

- **OpenXR frame pacing and OFXR-BRIDGE compatibility**: `predictedDisplayPeriod` now defaults to the physical display refresh period, `predictedDisplayTime` is aligned to the compositor's fixed display grid, and wake-up time is derived from the display period. Async submit layers such as OFXR-BRIDGE no longer have their worker timings mistaken for the application frame period, fixing headset flicker / pacing gaps when using OFXR-BRIDGE. The slow-motion fix for low game frame rates is retained.
- **Developer "Compatibility mode (emulator)"**: visible only in developer mode and off by default; preserves out-of-bounds projection-layer rect clipping (including negative offset / oversized rects) and the Quest / Venture emulator semantics of reporting the actual frame interval in `predictedDisplayPeriod`. Keep it off for normal PC VR and OFXR-BRIDGE; turning developer mode off hides and resets it.
- **Controller input and in-VR menu reliability**: Huawei 6DoF controller parsing is gated on per-hand presence bits, so a sleeping / disconnected controller's residual HID data is no longer misinterpreted as menu / trigger / stick input; the menu key adds 45ms debounce. This fixes phantom menu open/close flicker, false 1.5s long-press recenter and menus stuck open when a controller sleeps.
- **Inherits all verified V1.1.4-series work**: in-process GPU selection for standard OpenXR apps, Control Center / VR main-menu launcher, Feedback details diagnostic tool, HDMI / AMD connection startup compatibility and official-assistant launch circuit breaker, manual display-output selection, desktop-safe window, hot-plug keep-running, `Ctrl+Alt+Shift+Q` emergency exit, administrator guard, 3DoF HMD HID fix, five-step installer wizard, plus V1.1.4-RC1's 6DoF `posehost` mutex wait, removal of periodic UAC elevation fallback, failure-reason display, retry circuit breaker and watchdog protections.

**Hardware and performance boundary**: the current test machine only has an **NVIDIA GeForce GTX 1650 discrete-GPU test environment**; no AMD dGPU, Intel dGPU or other discrete-GPU hardware is available, so other discrete-GPU types remain unverified and no universal dGPU compatibility is claimed. On a 4GB GTX 1650, OFXR-BRIDGE FidelityFX / Hybrid 2X frame generation can saturate GPU and VRAM and slow compositing (a hardware performance limit, not a pacing defect); if it stutters, disable frame generation, lower game resolution, or close background VRAM consumers.

**The details below were inherited from the V1.1.4 series (display-output and desktop-safety features introduced in V1.1.4-beta):**

**Release goal: remove the runtime's dependence on the official Huawei assistant's GPU check by letting the user explicitly choose the GPU + display output connected to the headset in the control center, and bind the single-GPU Vulkan ICD for that selected output — so non-officially-supported and hybrid-GPU setups can reach a working display path through an explicit choice. A wrong selection or an unplugged headset must not cover the desktop or restart the game. V1.1.4-beta was a test release and did not claim compatibility with every discrete GPU: the test machine only provides an NVIDIA GeForce GTX 1650 dGPU test environment, with no hardware available for AMD dGPU, Intel dGPU, or other discrete-GPU types, so other discrete-GPU types have not been verified.**

**1. Manual display-output selection and multi-GPU support**

- **Explicit manual selection**: new `compositor.display_output` (default empty). The runtime no longer auto-detects a GPU/headset or silently falls back to another monitor. Control Center → Display lists every detected adapter + monitor pair, marks only the most likely candidates (【Most likely / Possible】), selects nothing by default, and saves the user's choice to `hwrx.config.json` and the per-headset profile. If nothing is selected, or the saved item is missing/unavailable, the runtime refuses to start with a clear message (`exit 6`) and the control center guides the user back to the Display page.
- **Single-GPU Vulkan ICD binding**: `run_runtime.ps1` parses the selected output token's adapter VEN/DEV, resolves that adapter's Vulkan ICD JSON, and sets `VK_DRIVER_FILES` / `VK_ICD_FILENAMES` inside the runtime process only (never overriding explicit user env vars or touching the registry). This fixes the restart loop on a hybrid-graphics machine where selecting a non-NVIDIA output made `vkEnumeratePhysicalDevices` return `VK_INCOMPLETE count=0`.
- **Display-adapter binding and preflight validation (P0/P1/P2)**: Control Center enumerates outputs through QueryDisplayConfig and stores the adapter LUID; `run_runtime.ps1 --check-output` validates the selection before stopping any process (failure `exit 7`); the compositor validates the selected display adapter LUID before Vulkan init, and `comp_vulkan.c` matches the Vulkan physical device strictly by LUID with no fallback. For the case where a driver reports the physical GPU under a no-output adapter instance, a unique PCI VEN/DEV match with exactly one candidate is accepted with a WARNING; multiple candidates still fail closed. D3D11/D3D12 clients also validate and log their LUIDs; `HWRX_OXR_DIAG_FILE` selects the OpenXR diagnostic log path.
- **Stable display-output token**: Control Center matches by adapter PCI + monitor PnP and ignores the volatile `//./DISPLAYn` suffix; on startup it refreshes a stale token to the current canonical device name and writes it back to config and the headset profile (no guessing when multiple same-model monitors exist). This fixes saved selections going missing after a reboot changes DISPLAY42 to DISPLAY4.
- **Administrator privilege guard**: launching Control Center as administrator shows a “请用普通权限启动控制中心” warning and blocks runtime start/restart; `run_runtime.ps1` checks elevation before stopping any process and exits with `exit 8`, avoiding restart loops caused by the Vulkan loader ignoring ICD environment variables in elevated processes.
- **VR Glass output detection**: a Huawei VR Glass output matches `HWV0003` / `HUAWEIAV03` / `VR Glass` / `VRGlass` **or** a current resolution of `3200x1600`; the same rule is used for candidate ordering, the “most likely” mark, and normal-VR-output vs desktop-safe-window selection.

**2. Desktop safety, hot-plug and emergency exit**

- **Desktop-safe window for non-Huawei outputs**: when the selected output is not a Huawei VR Glass and the developer switch is off, the compositor forces a normal desktop window (`WS_OVERLAPPEDWINDOW`: taskbar / Alt+Tab available, not topmost, no foreground grab, no exclusive display-mode change).
- **Unplug / disappear keeps running**: if the selected monitor or glasses disappear, the output window is hidden and un-topped instead of exiting, restarting, or switching to another monitor; the runtime, compositor, and game session keep waiting, and the same output window is restored when the same saved identity reappears (even if the device name changes).
- **Emergency exit**: global hotkey `Ctrl+Alt+Shift+Q` force-stops the runtime and closes the control center.
- **Developer switch**: developer-mode-only `compositor.allow_non_huawei_output` (default off) is labeled with the emergency hotkey; when on, non-Huawei outputs use the normal VR output path. Turning developer mode off hides and resets it to `false`.

**3. 3DoF HID and runtime fixes**

- **3DoF HMD HID fix**: on the `VID_12D1&PID_107E` composite device, a consumer HID collection (`FeatureReportByteLength=0`) appears before the vendor collection, and the official `Hmd.dll` opens the first VID/PID match, so IMU and pcmode reports failed. `hwrx_hmd_hid_fix.h` filters `Hmd.dll`'s `CreateFileA` import slot only inside the `hwrx-3dof` / `hwrx-pcmode` process, skipping non-vendor collections; 3DoF end-to-end and 6DoF automatic takeover are verified.

**4. Installer GPU-support choice**

- The wizard is now five steps and adds a “GPU support & shortcut target” page between component paths and install location (nothing preselected; required to continue):
  - Supported → the desktop / Start menu “VRGlass 助手” shortcut opens the official assistant first, with the sidebar OpenXR button;
  - Unsupported → the shortcut directly opens `OpenXR.exe` (runtime control center).
- Shortcut names and descriptions stay consistent, and `OpenXR.exe`, the control center's OpenVR button, and other logic are unchanged. Silent options gain `--gpu-official | --gpu-unsupported`.

**5. Verification and known boundaries**

- **Automated and on-device checks**: 10/10 runtime start/stop stress rounds passed (272.4 s, FIFO, 3 swapchain images, no leftover processes); main-menu settings 56/56 passed, in-VR menu 16/16 passed, zero invalid JSON; D3D11/D3D12 with `hello_xr` / Beat Saber / Fractal Fly ran at 90 fps; manual display selection and saving in Control Center worked (NVIDIA 1650 → HWV0003 90 fps FSE); the non-Huawei display-output ordinary-window safety branch was also verified; physical hot-plug (output window hidden while runtime stays alive with unchanged PIDs, same window restored on reconnect), real `Ctrl+Alt+Shift+Q` keypress, developer non-Huawei output switch on the internal display (actual picture normal and exit works), 3DoF end-to-end with 6DoF automatic takeover, administrator guard, and the five-step installer GUI / overwrite upgrade (stale files removed, personal settings preserved) all passed.
- **Hardware conditions and unverified scope**: the current test machine only provides an **NVIDIA GeForce GTX 1650 dGPU test environment**. It has **no hardware conditions for AMD dGPUs, Intel dGPUs, or other discrete-GPU types**, so other discrete-GPU types (including an AMD dGPU driving the glasses panel end-to-end) are **unverified**. This release does not claim “compatible with every discrete GPU”, and support for Vulkan / D3D11 / D3D12 is not a compatibility conclusion; a compatibility matrix on the corresponding hardware is still required.
- **Official 6DoF driver isolation**: spoofing AMD and blocking nvapi64 only inside a test `posehost` process still gave `Init -> 0`, camera frames, and valid headset poses. However an AMD dGPU and a pure-AMD display path to the glasses panel still require real-machine validation on AMD discrete-GPU hardware. The hardware-to-driver data chain is independent of GPU vendor; this does not mean the runtime-to-display API path is compatible with every Vulkan / D3D11 / D3D12 discrete GPU.

> **Unofficial notice**
> This is an open-source project developed by individuals / the community. It is not affiliated with, sponsored by, authorized by, or endorsed by Huawei or its affiliates.
> “HUAWEI”, “HUAWEI VR Glass” and other names and trademarks belong to their respective owners; they are used here only to identify compatible devices.
> This project does not contain or distribute Huawei official drivers, the official assistant, `Hmd.dll`, `driver_huaweiVR.dll`, or any vendor proprietary binary files.

## Table of Contents

- [Introduction](#introduction)
- [Core Features](#core-features)
- [Compatibility and Verification](#compatibility-and-verification)
- [Architecture and How It Works](#architecture-and-how-it-works)
- [Repository Layout](#repository-layout)
- [Quick Start](#quick-start)
- [Usage Examples](#usage-examples)
- [Configuration](#configuration)
- [Command and Interface Reference](#command-and-interface-reference)
- [Development Guide](#development-guide)
- [Deployment and Release Notes](#deployment-and-release-notes)
- [FAQ and Troubleshooting](#faq-and-troubleshooting)
- [Contributing](#contributing)
- [License](#license)
- [Acknowledgements and Disclaimer](#acknowledgements-and-disclaimer)

---

## Introduction

This project makes HUAWEI VR Glass (CV10) a native OpenXR device on Windows: applications only need to call standard OpenXR APIs to use the headset directly, without SteamVR / OpenVR translation layers and without per-game adaptation.

Core capabilities:

- Provides a native Windows OpenXR runtime based on Monado 25.1.0, OpenXR API 1.1.65 (also compatible with OpenXR 1.0 applications), with D3D11 / D3D12 / Vulkan support.
- Supports 3DoF with the headset alone and 6DoF with the official 6DoF kit (headset + left/right controllers), including kit hot-plugging.
- Uses the official Khronos OpenXR Conformance Test Suite (CTS) as the acceptance criterion: zero failures in automated test groups, and the extension whitelist declares only extensions that are actually supported and verified.
- Keeps a lightweight passthrough path: default 90 Hz (selectable Auto / 90 / 70 Hz), full resolution, minimum latency and overhead; no non-essential experience features are stacked on top.
- Includes a control center, an all-in-one overlay (main menu / desktop / calibration space), a runtime switcher, an OpenXR API Layer manager, and a single-file installer wizard.

### Applicable Scenarios

- Individual users who want to use HUAWEI VR Glass directly through OpenXR on Windows.
- Running OpenXR applications or games without starting SteamVR.
- Developers who want to modify, debug, or contribute compatibility fixes to the runtime.

### Not Applicable / Not Supported

- Applications requiring extensions this project does not declare, such as hand tracking, eye tracking, plane detection, spatial anchors, or foveated rendering (FFR).
- Applications relying on SteamVR-proprietary (OpenVR-only) interfaces without an external translation layer.
- Machines without the official driver / official assistant environment (this project does not provide these vendor components).

---

## Core Features

### Runtime Core

- Native Windows OpenXR runtime based on Monado 25.1.0, OpenXR OpenXR API 1.1.65 (also compatible with OpenXR 1.0 applications).
- Graphics backends: D3D11 / D3D12 / Vulkan (both Vulkan 1.0 and 1.1 work).
- Stereo projection views: 1600×1600 per eye, 3200×1600 @ 90 Hz whole panel.
- Display output is manually chosen by the user as a GPU + monitor pair in Control Center → Display; the runtime binds the single-GPU Vulkan ICD for that choice instead of guessing GPU or monitor.
- Graphics thread uses a direct passthrough path without unnecessary intermediate layers.

### Display and Optics Alignment

- True exclusive fullscreen (`VK_EXT_full_screen_exclusive`; log shows present ≈ 90 fps, composition time mean ≈ 0.09 ms).
- Projection matrices / FOV are taken directly from the official driver's `GetProjectionRaw` (±45° per eye).
- Eye-to-head offset uses the official value (y = 0.0111 m); head and left/right eye view poses are aligned to the eye-position centroid so that VIEW-space poses match the view centroid (verified by CTS).
- Default IPD 65 mm; multiple IPD settings (55 / 64 / 71 measured) and an off-axis view model are supported, with live changes from the control center.
- Default 90 Hz, selectable Auto (follow display) / 90 Hz / 70 Hz; switching is implemented through the Windows display mode and restored on runtime exit; `XR_EXT_display_refresh_rate` is not advertised.
- First-time setup requires selecting the display output actually connected to the glasses in Control Center → Display and saving it; if unselected or unavailable, the runtime refuses to start and asks for a new selection. Non-Huawei outputs use a desktop-safe window by default, with `Ctrl+Alt+Shift+Q` as an emergency runtime stop; if the selected output disappears, the window hides while the runtime keeps waiting for reconnection.

### 6DoF / 3DoF Tracking

- 6DoF: `posehost.exe` loads the official `Hmd.dll` installed on the user's machine, reads headset pose, velocity, and optical parameters, and passes them to the runtime driver through shared memory.
- 3DoF: when the 6DoF kit is not connected, the headset can run in standalone 3DoF mode (custom AHRS pose publisher `hwrx-3dof`), and the runtime advertises `positionTracking` as unsupported accordingly.
- Pose freshness: vendor velocity is used to extrapolate up to 1 frame along `XrTime`; measured age ≈ 7–12 ms.
- When a controller is lost or occluded, that hand's pose becomes invalid and automatically relocates after recovery without interrupting rendering.
- The 6DoF kit supports hot-plugging: unplugging switches to 3DoF automatically, and plugging back in restores 6DoF and relocalizes.
- CF20 Bluetooth controller (optional, off by default): direct BLE connection; in pure 3DoF it serves as a fixed-position right-hand fallback (orientation only, position = headset + fixed offset; it does not claim 6DoF). The 6DoF kit always takes precedence. The control center's “Input” page can enable it, switch device profiles, adjust right/up/forward offsets and touchpad deadzone, and recenter.
- Three-layer external controller architecture:
  1. Shared-memory v3 multi-device slots (source / role / caps / logical buttons, profile list, hot-switching).
  2. `hwrx-fusion` dispatcher with pluggable backends (currently CF20 BLE and XInput; future BLE HID / Raw HID / trackers).
  3. `tools/fusion/profiles/*.json` device profiles (auto-matched by source; CF20 profiles can be switched with “Next Profile” in the control center; includes button mapping, axis / deadzone, IMU axes, left/right role, and default fixed offsets). CF20 BLE addresses are cached for direct reconnection.

> **Limitation**
> Panel wake-up re-initializes the panel via display mode `90→70→90` plus vendor HID control reports; if the panel is locked deeper or VBUS was physically cut, unplug the headset USB-C for about 10 seconds and reconnect (or reconnect the official assistant).

### Reference Spaces, Floor, and Calibration

- Reference spaces: VIEW / LOCAL / STAGE, plus LOCAL_FLOOR (`XR_EXT_local_floor`).
- Floor height: standing mode defaults to 175 cm, seated mode defaults to 130 cm; adjustable in the control center.
- Manual recenter: long-press the menu button to reset the current facing direction as forward (including spatial position / floor).
- Seated applications (such as ETS2): recentering refreshes per-app LOCAL / LOCAL_FLOOR snapshots and pushes a reference space change, so the view returns to center without position drift.
- Play area: STAGE boundary query plus a compositor-drawn visible fence; moving too far triggers a windowed containment mode.

### Controllers and Input

- Interaction profiles: Generic (`khr/generic_controller` rebinding) and Touch (`oculus/touch_controller`), switchable in the main menu.
- Trigger has 5 levels; the main menu lets users choose which level counts as pressed for different games.
- Complete mapping for grip, thumbstick, and buttons (A/B/X/Y, etc.); adjustable thumbstick deadzone.
- Haptic feedback.
- Controller wake-up HID report layout and driver bit definitions were verified (button frame / sleep fallback).

### Runtime UI and Desktop

- Control center / settings panel (`hwrx-panel`): IPD, height, input, desktop, preview window, and other settings.
- The compositor output window does not appear on the taskbar by default (tool window, not in Alt+Tab); only the control center remains on the taskbar. If needed, enable “Show output window in taskbar” under Developer Options on the Desktop page; restart the runtime after saving. The compositor follows `compositor.display_output` (adapter + monitor PnP ID) strictly and no longer auto-selects or falls back; when the selected output disappears it hides the window and keeps running, restoring the same window on reconnect. Non-Huawei monitors are forced into a normal desktop window (taskbar / Alt+Tab, not topmost, not exclusive) unless the developer “non-Huawei output” switch is enabled.
- Desktop mirror window (`hwrx-desktop` / overlay): two modes — in front of you (2D viewing screen with distance, height, size, and curvature) / fixed in space (distance and size; curvature is disabled and forced flat; “Follow center” is available only in 6DoF and is automatically disabled and greyed out in 3DoF, keeping the screen position fixed in space while facing the headset gaze direction). Changing curvature keeps the screen center anchored. The texture uses the selected monitor's native resolution and aspect ratio, composites the Windows system cursor in VR, supports cycle-switching non-headset monitors in the VR menu and persists a stable PnP monitor ID, and retries DXGI every 3 seconds after a GDI fallback.
- Built-in compositor desktop preview window (`preview.*`): shows a cropped view of the application's right-eye projection texture inside VR; only available while a VR session is running, with runtime toggle and reset; the game desktop window can shrink to the top-right corner (`window.shrink_game`).
- OpenXR API Layer manager: the control center's “Layers” page lists explicit / implicit layers with pre-checks, global enable/disable, and per-application add / switch / delete rules; per-app disabling of implicit layers writes the layer manifest's `disable_environment` variable; duplicate-name x64 / x86 layers toggle together and 32-bit x86 layers are marked incompatible and refused (verified with VectorXR 0.21.0 and OFXR Bridge 0.5.0); HKLM implicit-layer operations request administrator privileges automatically; `hwrx-layer.exe` supports `--rules` and `--run` injection, all off by default. Changes take effect on the next application session.
- All-in-one overlay (`hwrx-overlay`): main menu / desktop / calibration space.
  - The main menu is grouped by function: reset view, IPD, distance, size, input, camera passthrough, calibration space, gunshot sound / vibration, etc.; in menu mode, hand and gun models are scaled to 0.5.
  - Calibration space: sharpness test chart, IPD, distance, size, curvature, height, muzzle yaw / pitch, plus **6DoF controller calibration** with independent left/right sampling, persistent storage, and restore-default.
  - Camera passthrough toggle (posehost frame capture + compositor background layer).
- Root-level `OpenXR.exe` direct launcher: opens the control center showing “正在启动” (starting) → closes the official assistant / SteamVR → shows “启动成功” (started) → starts the runtime and detects the glasses; if the official assistant is already open it shows “官方助手已打开，请关闭” and waits for it to close. The top-right X cleans up the runtime and closes the window only; the OpenVR button opens the official assistant after cleanup.
- Control center save button is mutually exclusive by setting type: “保存” for immediate settings only, “保存并重启运行时” when any restart-required setting changed; “撤销” is preserved.
- Automatic GPU selection for standard OpenXR applications: `run_runtime.ps1` writes `hwrx.active_gpu.txt` (the 64-bit / 32-bit Vulkan ICD of the selected output); at the earliest `xrCreateInstance` entry, `openxr_monado.dll` binds the matching ICD for the current process only and clears conflicting variables, covering both 64-bit and 32-bit applications without touching global environment variables or the registry.
- One-click switcher `hwrx-switch`: switches back and forth between the official assistant and the OpenXR runtime.
- **Launcher (Control Center / VR main menu)**: drag-and-drop, add, double-click launch and remove programs; state lives in `hwrx.desktop.state.launcher` at the install root; the matching Vulkan ICD is chosen from the target 32 / 64-bit PE and applied to the child process only; targets that need administrator privileges are rejected with a clear message.
- **Feedback collection**: `反馈信息详情.cmd` at the install root generates `反馈信息详情.txt` covering system, GPU driver, Vulkan ICD, OpenXR runtime registration, active display output, environment variables, config, launcher list, related processes and log summaries for users with different discrete GPUs.
- Utility tools: `hwrx-light` (wake panel: vendor HID PC-mode report + display mode 90→70→90 re-initialization), `hwrx-pcmode` (invokes `Hmd.dll` `setPCMode`), `hwrx-display-reset.ps1` (recover display output after panel issues).

### Advertised OpenXR Extensions (23, all can be enabled)

| Extension | Extension |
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

> Note: `XR_EXT_debug_utils` seen in CTS logs is injected by the conformance layer, not advertised by the runtime itself. D3D12 / Vulkan are advertised and verified by targeted CTS in this release; OpenGL (`XR_KHR_opengl_enable`) is intentionally not advertised.

---

## Compatibility and Verification

Compatibility is the primary goal of this project. Acceptance uses the official Khronos OpenXR Conformance Test Suite (OpenXR-CTS, `conformance_cli` v1.1.65) rather than only home-grown tests.

### V1.1.4-RC Verification Addendum (2026-12-31)

| Item | Result / Notes |
| --- | --- |
| In-process GPU selection probes and launcher logic | x64 / x86 probes bind their 64 / 32-bit Vulkan ICD even with conflicting parent environment; GPU probe returns NVIDIA GTX 1650; D3D11 / D3D12 LUID probes pass; launcher logic tests 26/26 PASS |
| Real D3D11 / D3D12 OpenXR applications | Khronos official `hello_xr.exe -g D3D11` / `-g D3D12` initialize and keep presenting (about 90 fps on NVIDIA); composition after display-output switching passes with no error logs |
| Real 32-bit application | 32-bit `xr32_mini.exe` launched through the real launcher state file via `hwrx-overlay.exe add/launch` binds the 32-bit ICD, `negotiate / createInstance / getSystem` succeed, parent environment unchanged |
| Display-output switch regression | After switching the display output, `hwrx.active_gpu.txt`, compositor output selection, GPU / D3D probes and 64 / 32-bit launcher injection all pass; after restoring the original config, NVIDIA HWV0003 output, ICD and config hash are restored (internal validation only, not a support claim for other GPU types) |
| User on-device confirmation | Quest assistant simulator starts normally after removing global Vulkan environment variables; VR Launcher page add, double-click launch, remove and back all pass; launching a real program / game through the launcher succeeds |
| Feedback tool | `反馈信息详情.cmd --no-pause` runs with exit code 0 and generates an 89,139-byte report with correct Chinese display; QueryDisplayConfig output matches the probe; no personal sensitive data collected |
| HDMI / AMD connection startup compatibility and ordering | User logs show `HWV0003` as HDMI `VideoOutputTechnology=5`, or on AMD dGPU PnP `CM_PROB_PHANTOM` with WMI `Active=True`; the old script misjudged due to hard-coded `tech=10` or checking only `Present`. It now prefers the Status=OK PnP instance and accepts WMI `Active=True`, without a `VideoOutputTechnology` whitelist; `Test-PanelReady` unit tests 12/12 PASS; sandbox confirms empty display output exits 6 before any official-assistant recovery (final HDMI / AMD confirmation remains with users) |
| **Hardware boundary** | **The test machine only provides an NVIDIA GTX 1650 dGPU test environment; no hardware is available for AMD dGPUs, Intel dGPUs or other discrete-GPU types; other discrete-GPU types are unverified and this release does not claim compatibility with every discrete GPU.** |

### V1.1.4-beta Verification Addendum (2026-12-30)

| Area | Result / Notes |
| --- | --- |
| Manual display selection and save | Real Control Center Display-page GUI clicks/save: NVIDIA GTX 1650 → HWV0003 runs stably at 90 fps FSE; the non-Huawei display-output ordinary-window safety branch was verified |
| Display adapter ↔ Vulkan device binding (P0/P1/P2) | QDC enumeration, `--check-output`, strict LUID validation fail-closed; driver LUID mismatch accepted with WARNING only when PCI VEN/DEV matches uniquely; `hello_xr` D3D11/D3D12, Beat Saber D3D11, Fractal Fly D3D12/Unity passed |
| Physical hot-plug / emergency hotkey | Unplugging glasses hides the output window while runtime stays alive (PIDs unchanged); reconnecting the same output restores the same window at 90 fps; real `Ctrl+Alt+Shift+Q` stops runtime |
| Administrator privilege guard | Admin-launched Control Center shows warning and blocks runtime start/restart; `run_runtime.ps1` exits with `exit 8` before stopping any process |
| Stable display-output token | Ignores `//./DISPLAYn`, refreshes a stale token on startup; no more “saved output unavailable” after reboot |
| 3DoF / HID fix | 3DoF `Hmd.dll` IMU/pcmode HID interface fixed; 3DoF end-to-end and 6DoF automatic takeover passed |
| Installer real GUI and overwrite upgrade | Full 5-step clicks, GPU choice disabled/switch/back-persistence, overwrite confirm Yes/No, stale-file cleanup, personal settings and custom controller profile preservation all passed |
| **Hardware boundary** | **The test machine only provides an NVIDIA GTX 1650 dGPU test environment; no hardware conditions for AMD dGPU, Intel dGPU or other discrete-GPU types. Other discrete-GPU types are unverified; this release does not claim compatibility with every discrete GPU.** |

### Khronos OpenXR CTS Results (Measured During Development)

| Date | Graphics API / Scope | Result |
| --- | --- | --- |
| 2026-12-29 (V1.1.3) | D3D11, `exclude:[interactive]` automated suite (V1.1.3 release build; V1.1.4-RC does not change the OpenXR API core path, full CTS not re-run) | 107 cases: 74 passed / 33 skipped; 49,440 assertions all passed, 0 failed; 146.8 s; skips are unsupported optional extensions or extensions not enabled by the selected graphics plugin |
| 2026-12-29 (V1.1.3) | D3D12 / Vulkan / Vulkan2 targeted CTS | `XR_KHR_D3D12_enable`, `XR_KHR_vulkan_enable`, `XR_KHR_vulkan_enable2`, `graphicsBindings` and `FrameSubmission` all passed (1 passed / 0 failed each) |
| 2026-12-29 (V1.1.3) | Runtime extension audit | 23 / 23 enabled; D3D11 / D3D12 / Vulkan advertised, OpenGL not advertised |
| 2026-12-23 (historical V1.0) | D3D11, `exclude:[interactive]` automated suite | 107 cases: 74 passed / 33 skipped; 49,440 assertions all passed, 0 failed; 143.5 s |
| 2026-12-22 | D3D11, `[composition]` `[interactive]` | 2,465 assertions: 0 failed, 8 skipped (all unadvertised extensions); 406.2 s |
| 2026-12-22 | D3D12, `xrSyncActions*` + virtual hand input | 815 assertions: 0 failed, 0 skipped |

- All figures above are measured from raw CTS output during development (case counts / assertion counts / runtime).
- Interactive cases requiring real user input / head movement were only partially tried as optional runs; no “full interactive suite passed in one run” CTS report exists, so this project **does not claim Khronos OpenXR conformance certification**. The automated suite (all cases not requiring human operation) currently has 0 failures.

### V1.1.3 Automated Regression (2026-12-29)

| Area | Scope and Result |
| --- | --- |
| Control Center settings save | 57/57 passed; `present_mode` saves valid JSON, zero invalid-JSON events |
| CTS `XR_EXT_local_floor` | 81 assertions passed; full automated suite 107 cases, 0 failed |
| D3D12 / Vulkan graphics binding | Extension enable, `graphicsBindings` and `FrameSubmission` targeted CTS all passed |
| Refresh-rate switching | 70 Hz switching on direct and extended paths, Auto follow and restore to 90 Hz on exit passed |
| Runtime switch stress | 10 consecutive start / stop / switch rounds passed with no leftover processes |
| Menus and HUD | Main / in-VR menus 16/16 passed; performance HUD toggle, Chinese labels and 【Developer】 markers verified |
| Buffer and present matrix | Swapchain image count 3 / 4 combined with Direct / Extended / Experimental Exclusive and present modes tested; recommended default is Direct (borderless fullscreen) + VSync (FIFO) + 3 images |

### Runtime and Tool Regression Tests (2026-12-26)

| Area | Scope and Result |
| --- | --- |
| Control center settings | Simulated standard-user environment (dev environment masked); all editable settings modified and saved across 10 rounds before cleanup (70 settings / 700 persistence checks passed; after removing 12 no-consumer settings, the remaining 58 settings match the 47 environment-variable mappings); undo (immediate / restart), developer toggle, and relaunch passed; 0 errors / 0 warnings |
| Runtime switch flow | 10 consecutive rounds on the real install directory: desktop shortcut starts official assistant + sidebar → sidebar switches to OpenXR → X close and cleanup → open official assistant again → switch to OpenXR again → OpenVR button returns to official assistant → close official assistant; 10/10 passed with no leftover processes |
| `OpenXR.exe` direct launch | With the official assistant open, stays at “官方助手已打开，请关闭”; after closing it, continues to start the runtime and detect glasses; passed |
| 6DoF controller calibration | On-device left / right sampling, save, reload after restart, and restore default; passed |
| OpenXR API Layer manager | Real VectorXR 0.21.0 / OFXR Bridge 0.5.0 layers: per-app implicit-layer disable, duplicate x64/x86 group toggle, x86 incompatibility rejection; passed |

### Real Application Tests

| Application | Result |
| --- | --- |
| SUPERHOT VR | present ≈ 90–91.7 fps |
| Beat Saber | launches and plays normally |
| Euro Truck Simulator 2 (ETS2) | ≈ 90.3 fps; seated application, recentering works normally |
| hello_xr (official Khronos sample) | runs on DX11 |
| `pace/d3d11_pace_test` | runs |

### Deliberate Compatibility Trade-offs (Things Intentionally Not Done)

- Do not advertise unimplemented extensions: hand tracking, eye tracking, plane detection, spatial anchors, FFR, space warp, advanced capabilities beyond D3D12 imported swapchains, etc. CTS skips these automatically and applications correctly know they are unsupported.
- Refresh-rate switching is implemented by setting the Windows display mode (Auto / 90 / 70 Hz) and restoring it on runtime exit; `XR_EXT_display_refresh_rate` is not advertised, avoiding applications changing display modes behind the runtime's back.
- No FFR, multi-display, or screen capture/recording: keeps the passthrough path simple and low-overhead.
- Application render resolution follows the official recommended value (1600×1600 per eye) with no extra supersampling for applications; the desktop mirror texture captures at the selected monitor's native resolution.
- GPU compatibility is based only on the hardware available here (NVIDIA GTX 1650 dGPU test environment); other discrete-GPU types lack the hardware conditions and are unverified, so API support must not be treated as compatibility.

### Key Compatibility Fixes (Examples)

- Official eye-to-head offset folded into the head / view pose centroid; fixes the CTS `xrLocateSpace_xrLocateViews` consistency check (VIEW space vs. view centroid differed by about 11 mm).
- Seated applications (ETS2) refresh per-app LOCAL snapshots and push a reference space change on recenter; fixes wrong recenter positions after turning the head.
- Adjustable controller interaction profiles (Generic / Touch) and trigger effective level; fixes wrong button mappings in some games.

---

## Architecture and How It Works

```mermaid
flowchart LR
    App["OpenXR App / Game"] --> Loader["openxr_loader.dll"]
    Loader --> Runtime["monado-service.exe<br/>openxr_monado.dll (Monado 25.1.0 + huawei driver)"]
    Runtime --> Panel["Headset panel<br/>3200×1600 @ 90 Hz passthrough"]
    Pose["posehost.exe<br/>loads official Hmd.dll"] -- "shared memory (pose / velocity / optics)" --> Runtime
    DOF3["hwrx-3dof.exe<br/>standalone 3DoF"] -- "shared memory" --> Runtime
    Fusion["hwrx-fusion.exe<br/>CF20 BLE / XInput backends"] -- "shared memory v3" --> Runtime
    PanelUI["hwrx-panel.exe<br/>control center"] -- "hwrx.config.json / shared memory" --> Runtime
    Overlay["hwrx-overlay.exe<br/>menu / desktop / calibration"] -- "OpenXR session" --> Runtime
    Desktop["hwrx-desktop.exe<br/>desktop mirror window"] --> Runtime
    Switch["hwrx-switch.exe"] -- "start / stop / switch" --> Runtime
```

- **Device side**: `posehost.exe` gets headset pose, velocity, and optical parameters through the official `Hmd.dll` installed on the user's machine and writes them to shared memory; when the 6DoF kit is absent, `hwrx-3dof.exe` publishes 3DoF poses; external CF20 / XInput controllers are unified into shared memory v3 by `hwrx-fusion.exe`.
- **Runtime side**: `monado-service.exe` (Monado 25.1.0 + `huawei` driver + compositor changes) reads shared memory, provides sessions, swapchains, and input to OpenXR applications, and outputs directly to the headset panel in exclusive fullscreen.
- **UI and tools side**: `hwrx-panel` is the settings entry point; `hwrx-overlay` provides the in-VR menu / desktop / calibration; `hwrx-desktop`, `hwrx-switch`, `hwrx-light`, and `hwrx-pcmode` are standalone helper tools; configuration is mapped uniformly from `hwrx.config.json` to environment variables by `run_runtime.ps1` + `envmap.txt` (pure PowerShell; `tools/hwrx_config.py` is a developer helper).

---

## Repository Layout

```text
Huawei-Vrglass-Runtime/
├─ monado/                       Monado 25.1.0 source, huawei driver and compositor changes
│  └─ src/xrt/drivers/huawei/    driver modules (headset / controller / shm / floor / distortion / 3DoF / probes)
├─ fakehost/                     posehost source (loads official Hmd.dll, publishes pose / velocity / properties)
├─ tools/
│  ├─ panel/                     control center / settings panel (hwrx-panel.exe)
│  ├─ overlay/                   main menu / desktop / calibration overlay, hand and gun models
│  ├─ desktop/                   desktop mirror window (hwrx-desktop.exe)
│  ├─ switch/                    official assistant / OpenXR runtime switcher (hwrx-switch.exe)
│  ├─ 3dof/                      standalone 3DoF pose publisher (hwrx-3dof.exe)
│  ├─ fusion/                    external 3DoF controller input helper (hwrx-fusion.exe) and device profiles
│  ├─ layer/                     OpenXR API Layer manager (hwrx-layer.exe)
│  ├─ light/                     panel wake / PC mode tools (hwrx-light.exe, hwrx-pcmode.exe)
│  ├─ selfcheck/                 runtime environment self-check (hwrx-selfcheck.exe, exports hwrx_selfcheck.txt)
│  ├─ watch/                     session watchdog (hwrx-watch.exe, standalone process monitoring hangs)
│  ├─ common/                    shared launcher module (hwrx_launcher.h)
│  ├─ hwrx-feedback.ps1          feedback collection script (generates 反馈信息详情.txt)
│  └─ hwrx_config.py             config JSON → environment variable mapper
├─ packaging/                    Release start / stop / OpenXR registration scripts and default config
├─ installer/                    single-file installer wizard source (Installer.cs, Uninstaller.cs, build_installer.cmd)
├─ third_party/                  OpenXR Loader export definition and third-party license texts
├─ build_env.cmd                 locates Visual Studio Build Tools and initializes MSVC x64 environment
├─ build_tools.cmd               one-step build of posehost and all standalone tools
├─ CHANGELOG.txt                 changelog
├─ LICENSE                       Boost Software License 1.0
├─ THIRD_PARTY_NOTICES.txt       third-party component notices
└─ README.md                     this file (Chinese original: README.md; English: README_EN.md)
```

> The repository contains only source code, scripts, and documentation — no build outputs and no vendor proprietary files.
> Not included: `HwPCVRAssistant` official assistant; Huawei official components such as `Hmd.dll`, `driver_huaweiVR.dll`, and `VR6DOF.dll`; SteamVR / OpenComposite files such as `vrclient_x64.dll`; disassembly text, reverse-engineering scripts, captures, logs, serialized device configs, screenshots, or build artifacts.
---

## Quick Start

### Prerequisites

- Windows 10 / 11 x64.
- Installed Huawei official assistant (HwPCVR Assistant), Steam, SteamVR, and HUAWEI VR Glass 6DoF Driver (the installer wizard auto-detects them and asks you to confirm all four paths).
- HUAWEI VR Glass (CV10) and its cable / 6DoF kit (optional).
- Required only for building from source: Visual Studio Build Tools 2022 (with “Desktop development with C++” / MSVC x64 tools) and Windows 10/11 SDK; building Monado itself also requires CMake and vcpkg.

### Option A: Installer (Recommended)

1. Download the latest V1.1.5 package `HWvrglass-Runtime-V1.1.5-Setup.zip` from [GitHub Releases](https://github.com/OnlyLix/Huawei-Vrglass-Runtime/releases/tag/V1.1.5) and extract it; the archive contains the installer, the quick installation notes `README.txt`, and `SHA256SUMS.txt`.
2. Run `HWvrglass-Runtime-Setup-V1.1.5.exe` inside; Windows will prompt for UAC elevation.
3. Complete the five-step Chinese wizard:
   - Welcome page: notice (non-profit open source, unrelated to Huawei, author and GitHub address);
   - Component paths page: auto-detect and confirm the four paths for official assistant / Steam / SteamVR / 6DoF driver (missing items can be browsed and selected manually);
   - GPU support page: choose whether the GPU is supported by the official assistant (nothing preselected). Supported → the shortcut opens the official assistant with the sidebar OpenXR button; unsupported → the shortcut opens `OpenXR.exe` directly;
   - Install location page: defaults to `%LOCALAPPDATA%\Programs\HWvrglass-Runtime`, changeable;
   - Click “Install” to extract files and finish configuration.
   - Upgrade: if an existing installation is detected, the wizard asks for confirmation, backs up personal settings (`hwrx.config.json`, `hwrx.desktop.state*`, per-headset snapshots under `profiles\`, and custom controller profiles under `tools\fusion\profiles\`), fully uninstalls the previous copy, then performs a clean install and restores those settings.
4. After installation, a “VRGlass 助手” shortcut appears on the desktop and Start menu, with consistent name and description. Its target follows step 3: if official assistant is supported it starts the official assistant first (with an OpenXR switch button in the sidebar); if unsupported it directly starts `OpenXR.exe`, the runtime control center. `OpenXR.exe` is always available in the install root.

The installer writes `assistant_dir.txt` and `env_paths.txt`, registers the scheduled tasks `HwrxSetOpenXR` (UAC-free OpenXR runtime switching) and `HwrxStopConflicts` (elevated close of official assistant / SteamVR), sets this runtime as the system OpenXR runtime (the previous setting is backed up automatically), and adds `<install dir>\tools` to the user PATH.

> For checksums of the installer and quick notes, refer to `SHA256SUMS.txt` inside the zip (the V1.1.5 Release has a single zip attachment only).

### Option B: Portable Directory (From the Release Payload Directory)

Run directly from the release directory:

```powershell
.\start.ps1                # start runtime (guard checks → posehost → monado-service → overlay / control center)
.\start.ps1 -Game 620980   # start runtime and launch the specified Steam AppID
.\stop.ps1                 # switch back to official assistant (same path as the control center button), stop runtime
```

To register this runtime as the system default OpenXR runtime (elevated PowerShell):

```powershell
.\install-openxr.ps1           # writes runtime\openxr_hwrx.json and sets HKLM ActiveRuntime
.\install-openxr.ps1 -Uninstall  # restores the previous ActiveRuntime
```

### Configuration

- Runtime configuration lives in `hwrx.config.json` at the release root and is mapped to environment variables by `run_runtime.ps1` + `envmap.txt` (pure PowerShell; `tools/hwrx_config.py` is a developer helper); changes take effect after restarting the runtime (some `desktop.*` keys are flattened to `hwrx.desktop.state` on save and hot-reloaded by the desktop window within 0.5 s).
- See [Configuration](#configuration) for details.

### Running

- Before the first start, open Control Center → Display, select the GPU + monitor pair actually connected to the glasses under “Display output (manual selection)”, then click “Save and restart runtime”. If nothing is selected or the saved item is unavailable, the runtime shows a prompt and stays stopped instead of silently switching monitors.
- After starting the runtime, click the switch button in the control center (or the OpenXR button in the official assistant sidebar) to switch between “official assistant / this runtime”; you can also run `OpenXR.exe` in the install root directly. If the official assistant is already open, `OpenXR.exe` shows “官方助手已打开，请关闭” and waits until it is closed before starting.
- Then launch OpenXR applications directly from Steam or the command line; they will use this runtime (after `install-openxr.ps1`, the system `ActiveRuntime` points to this runtime).

---

## Usage Examples

### Minimal Example: Run the Official Khronos Sample `hello_xr`

```powershell
# 1. Start the runtime
.\start.ps1

# 2. In another terminal, run hello_xr (D3D11)
.\hello_xr.exe -g D3D11

# 3. Switch back to the official assistant when done
.\stop.ps1
```

### Common Scenarios

- **Launch a game from Steam**: the installer has set this runtime as the system OpenXR runtime; start the runtime and then launch the game directly (SteamVR-only games need an external translation layer).
- **Switch runtimes**: use the “OpenXR / OpenVR” switch button in the control center, the root `OpenXR.exe`, or run `tools\hwrx-switch.exe --to-runtime` / `--to-official`. The top-right X only cleans up the runtime and closes the window; the OpenVR button opens the official assistant after cleanup.
- **In-VR controls**: long-press the menu button to open the main menu for reset view, IPD, distance, size, input, camera passthrough, calibration space, gunshot sound / vibration, etc.; in menu mode, hand and gun models are scaled to 0.5. Use Calibration Space → 6DoF Controller Calibration to sample left / right hands separately by pointing at the center crosshair and pressing the trigger.
- **Use OpenXR API Layers (such as OpenXR Toolkit)**: enable the layer on the control center's “Layers” page, or inject it into a single application with `hwrx-layer.exe --run <exe>`; per-app disabling of implicit layers writes the manifest's `disable_environment`; all off by default, effective on the next application session.
- **3DoF without the kit**: connect only the headset; `hwrx-3dof` publishes poses automatically. Seated games can be played without any controller: press `Ctrl+Alt+R` to recenter the view, and the in-VR menu does not pop up when no controller is present. For an external controller, enable CF20 Bluetooth controller on the control center's “Input” page and complete the Bluetooth connection.

---

## Configuration

Config file: `hwrx.config.json` at the release root (`version: 2`). At runtime start, `run_runtime.ps1` maps it to environment variables via `envmap.txt` in pure PowerShell; **environment variables already set in the shell take precedence**, and `tools/hwrx_config.py --force` makes the config file take precedence (developer helper). A value of `null` means the variable is not set and Monado or the driver uses its internal default.

### `compositor` (Compositor / Runtime)

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `display_output` | string | `""` | Manually selected stable display-output identity (`HWRX_OUTPUT|1|<adapter PnP>|<monitor PnP>|<device name>`, mapped to `XRT_COMPOSITOR_MONITOR`); empty by default, no auto-detection or fallback; the runtime refuses to start when unselected / unavailable |
| `allow_non_huawei_output` | boolean | `false` | Developer-only “non-Huawei output also works normally” (`HWRX_ALLOW_NON_HUAWEI_OUTPUT`); off forces a normal desktop window for non-Huawei outputs, on uses the normal VR output path; automatically reset to `false` outside developer mode |
| `gpu_index` | integer \| null | `null` | Force the GPU index used by the compositor (`XRT_COMPOSITOR_FORCE_GPU_INDEX`); when a display output is selected, `run_runtime.ps1` binds the single-GPU Vulkan ICD for that adapter |
| `client_gpu_index` | integer \| null | `null` | Force the GPU index used by the client (application) |
| `desired_mode` | integer \| null | `null` | Desired display mode index |
| `present_mode` | string | `"fifo"` | Present mode; the UI shows Chinese labels for `fifo` (VSync / tear-free), `mailbox` (low latency / tear-free) and `immediate` (lowest latency / tearing allowed) |
| `refresh_hz` | string | `"auto"` | Headset display refresh rate: `auto` (follow display) / `90` / `70`; restart the runtime to apply; the previous display mode is restored on exit |
| `exclusive` | boolean | `false` | Request exclusive fullscreen (derived from `output_mode=exclusive`; developer mode only, suppresses the preview window and forces the runtime foreground) |
| `preferred_image_count` | integer \| null | `3` | Preferred swapchain image count (1–4, default 3 = triple buffering; developer option) |
| `use_display_timing` | boolean | `true` | Use display timing |
| `scale_percent` | integer | `100` | Composition scale percentage (developer option); keep 100%; values above 100% grow pixel count quadratically and may cause dropped frames and motion ghosting/smearing when the GPU has insufficient headroom |
| `mesh_size` | integer \| null | `null` | Distortion mesh size |
| `compute` | boolean | `false` | Use compute shader path |
| `null_compositor` | boolean | `false` | Null compositor (debug) |
| `log` | string | `"info"` | Compositor log level |
| `window_taskbar` | boolean | `false` | Whether the compositor output window appears on the taskbar / in Alt+Tab (control center: “Show output window in taskbar”; restart required) |
| `window_peek` | string \| null | `null` | Monado's own desktop peek window (`both` / `left` / `right`); see `preview.*` for this project's preview window |
| `output_mode` | string | `"direct"` | Output mode: `direct` (borderless fullscreen passthrough, default) / `extended` (windowed composition) / `exclusive` (experimental exclusive fullscreen, developer mode only, suppresses the preview window and forces the runtime foreground) |

### `render` (Render Policy and Image Correction)

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `viewport_scale_percent` | integer | `100` | Viewport scale percentage reported to applications |
| `ipd_mm` | number | `65` | IPD (mm) |
| `origin_offset_x` / `origin_offset_y` / `origin_offset_z` | number \| null | `null` | Tracking origin offset |
| `distortion_off` | boolean | `false` | Disable distortion correction |
| `dist_gain` | number | `1.0` | Distortion gain |
| `dist_edge` | number \| null | `null` | Edge distortion parameter |
| `ca_left` / `ca_right` | boolean | `false` | Left / right eye chromatic aberration correction |
| `ca_sign` | number \| null | `null` | Chromatic aberration sign |
| `fov_left` / `fov_right` | string \| null | `null` | Left / right eye FOV overrides |
| `pose_honest_ts` | boolean | `false` | Developer option only (Debug page): `posehost` advances the sample timestamp only when vendor pose values change, using the polling-window midpoint; repeated identical samples keep the old timestamp. Restart required |
| `pose_lead_relax` | boolean | `false` | Developer option only (Debug page): raises the per-frame pose extrapolation limit from 1 refresh period (~11.1 ms at 90 Hz) to 1.5 (~16.7 ms). Restart required |

### `driver` (Huawei Driver Side)

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `disable` | boolean | `false` | Disable the huawei driver |
| `log` | string | `"info"` | Driver log level |
| `vendor_frame` | boolean | `true` | Use vendor frame data |
| `origin_from_vendor` | boolean | `true` | Take origin from vendor data |
| `seated_app_mode` | string | `"auto"` | Seated application compatibility mode (`auto`, etc.) |
| `pose_axis` | string \| null | `null` | Pose axis override |
| `pose_offset` | string \| null | `null` | Pose offset override |

### `input` (Controllers, Ray, and Cursor)

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `stick_deadzone_center` | number \| null | `null` | Thumbstick center deadzone |
| `stick_deadzone_outer` | number \| null | `null` | Thumbstick outer deadzone |
| `trigger_threshold` | integer | `2` | Effective trigger level (which of the 5 levels counts as pressed) |
| `aim_q` | string \| null | `null` | Aim orientation override |

### `play_area` (Play Area / STAGE Boundary)

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `width` | number | `2.0` | Boundary width X (m) |
| `depth` | number | `2.0` | Boundary depth Z (m) |
| `radius` | number | `1.0` | Cylindrical boundary radius (takes precedence over width/depth when > 0) |
| `warn` | number | `0.3` | Warning band width inside the boundary |
| `center_x` / `center_z` | number | `0.0` | Boundary center (tracking space, m) |
| `floor` | number \| null | `null` | Floor height override |
| `eye` | number | `1.2` | Eye height parameter |

### `desktop` (Desktop Mirror Window)

On save, these keys are flattened to `hwrx.desktop.state`; the desktop window hot-reloads within 0.5 s without restarting the runtime.

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `enabled` | boolean | `true` | Enable the desktop mirror window |
| `auto` | boolean | `true` | Show only when no VR application is running: `true` shows the desktop only without an application and hides it when an app starts; `false` always overlays |
| `monitor_id` | string | auto | Stable PnP device ID of the selected monitor (preferred); written atomically together with `monitor` by the VR “Switch screen” menu |
| `monitor` | string | auto | Legacy display number (e.g. `\\.\DISPLAY2`); fallback only when `monitor_id` cannot be matched |
| `mode` | string | `"放在眼前"` | Mode: in front of you / fixed in space (developer options additionally expose the “move to front” debug option) |
| `distance_pct` | number | `50` | In front of you: distance level (0–100, step 5) |
| `height_pct` | number | `50` | In front of you: height level (0–100, step 5) |
| `distance_m` | number | `1.3` | Fixed in space: screen distance (0.4–6.0 m) |
| `follow_center` | boolean | `false` | Fixed in space: follow center (available only with 6DoF; auto-cleared and disabled in 3DoF); screen center stays fixed in space while the screen faces the headset |
| `width_m` | number | `1.8` | Screen size (width, m, 0.3–8.0); shared by both modes |
| `curvature_deg` | number | `0` | Screen curvature (0–160°, step 5); only available in front mode, disabled and forced flat when fixed in space; curvature changes keep the screen center anchored |
| `opacity` | number | `1.0` | Opacity (0.10–1.00, step 0.05) |

### `runtime` / `menu` / `preview` / `window` / `developer`

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `runtime.idle_session` | boolean | `true` | Keep an idle session when no application is running |
| `menu.require_input_device` | boolean | `true` | Ignore the menu button and auto-close the menu when no valid controller input exists (prevents accidental menu in controller-less 3DoF); `false` for debugging only |
| `preview.enabled` | boolean | `true` | Built-in compositor desktop preview window (VR session only; on by default; can be toggled / reset at runtime) |
| `preview.aspect` | string | `"16:9"` | Preview window aspect preset |
| `preview.width` / `preview.height` | integer | `960` / `540` | Preview resolution (right-eye texture crop, max 1600×1600) |
| `preview.fps` | integer | `30` | Preview refresh rate |
| `window.shrink_game` | boolean | `true` | During a session, shrink the game desktop window to the top-right corner; restore position and style on exit, and recover residual state on next start after a crash |
| `developer.enabled` | boolean | `false` | Developer mode (unlocks hidden developer options; all developer-only rows are prefixed with a 【Developer】 marker in the UI) |

### `cf20` / `passthrough`

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `cf20.enabled` | boolean | `false` | Enable CF20 BLE fixed-position 3DoF controller (active only when the 6DoF kit is absent; kit wins; read at runtime start) |
| `cf20.profile` | integer | `0` | Device profile index (switched by “Next Profile” in the control center) |
| `cf20.offset_right_m` | number | `0.16` | Right-hand fixed offset: right (m) |
| `cf20.offset_up_m` | number | `-0.15` | Right-hand fixed offset: up (m) |
| `cf20.offset_forward_m` | number | `0.35` | Right-hand fixed offset: forward (m) |
| `cf20.deadzone` | number | `0.15` | Touchpad / thumbstick deadzone |
| `passthrough.camera` | integer | `0` | Camera index used for camera passthrough |

### `debug` (Debug)

| Key | Type | Default | Description |
| --- | --- | --- | --- |
| `debug_gui` | boolean | `false` | Debug GUI |
| `print_options` | boolean | `false` | Print options |
| `debug_entrypoints` | boolean | `false` | Print OpenXR entry points |
| `csv` | string \| null | `null` | CSV output path |

---

## Command and Interface Reference

### `tools\hwrx-switch.exe`

Switcher between the official assistant and this runtime (the GUI is the button in the official assistant sidebar).

| Argument | Description |
| --- | --- |
| `--to-runtime` | Opens the control center boot window (starting → closes conflicts → starts runtime and detects glasses) |
| `--to-official` | Windowless switch: stop this runtime and restore the official assistant |
| `--cleanup-runtime` | Stop this runtime and clean up processes only, without opening the official assistant (paired with `--keep-panel` for the control center X) |
| `--overlay-only` | Draw the sidebar OpenXR switch button on the official assistant only |
| `--sync-openxr` | Point the system OpenXR `ActiveRuntime` back to this runtime only |
| `--launch` | Start the official assistant and draw the OpenXR switch button in its sidebar (`--target`, `--assistant`, `--anchor`, `--btn-x/y/w/h`, `--bg/--fg/--hot` customizable) |
| `--official` | Ensure only one official assistant instance is running |
| `--paths` | Print resolved tool / runtime / official assistant paths on this machine |
| `--no-handover` / `--debug` | Show the button without switching / debug logging |

### `tools\hwrx-layer.exe`

OpenXR API Layer manager CLI (the same features are available on the control center's “Layers” page).

| Command | Description |
| --- | --- |
| `--list` | List explicit / implicit layers with pre-checks (including x86 incompatibility flags) |
| `--enable <layer-name-or-manifest>` | Globally enable the specified layer (writes HKLM implicit layer, auto-elevates); duplicate-name layers toggle together, or pass a manifest path to target a single one |
| `--disable <layer-name-or-manifest>` | Globally disable the specified layer; duplicate-name layers toggle together |
| `--disable-all` | Disable all layers managed by this tool one by one |
| `--app <exe> --layer <name> --enable\|--disable\|--delete` | Add / switch / delete a per-application layer rule; disabling an implicit layer writes the manifest's `disable_environment` variable |
| `--rules` | List per-application rules |
| `--show-env <exe>` | Show layer environment variables effective for the given exe |
| `--run <exe> [args...]` | Launch the specified exe with layers injected (all off by default) |

### `tools\hwrx_config.py`

```powershell
python tools\hwrx_config.py            # print PowerShell-style $env:NAME='value'
python tools\hwrx_config.py --format cmd  # print cmd-style set NAME=value
python tools\hwrx_config.py --dump     # list key / value / source
python tools\hwrx_config.py --force    # config file takes precedence over existing shell variables
```

### Scripts

| Script | Arguments | Description |
| --- | --- | --- |
| `start.ps1` | `-Game <AppID>`; `-NoDesktop` | Calls `run_runtime.ps1` to start the runtime; optionally launches a Steam game |
| `OpenXR.exe` | — | Root-level direct launcher: opens the control center in `--boot-direct` mode; waits for an already-open official assistant to close |
| `run_runtime.ps1` | `-SkipGuard`; `-Force`; `-BootPanelPid <pid>` | Guard checks (panel is a DisplayPort monitor, official assistant not occupying it) → stop old instances → start posehost / monado-service / 3dof / fusion / desktop / overlay / control center; `-BootPanelPid` keeps the boot control center alive |
| `stop.ps1` | — | Calls `hwrx-switch.exe --to-official` to switch back to the official assistant and stop the runtime |
| `install-openxr.ps1` | `-Uninstall` | Write / restore system OpenXR `ActiveRuntime` as administrator |
| `apply-openxr.ps1` | — | Called by scheduled task `HwrxSetOpenXR`; switches `ActiveRuntime` according to `openxr.target` |
| `register-openxr-task.ps1` | — | Registers the `HwrxSetOpenXR` and `HwrxStopConflicts` scheduled tasks |
| `stop-conflicts.ps1` | — | Runs elevated via `HwrxStopConflicts`; closes official assistant / SteamVR and logs to `tools\stop-conflicts.log` |
| `tools\guard\hwrx-guard.exe` | `--root <dir>`; `--dry-run`; `--no-sync` | Runtime guard: terminates other OpenXR runtime processes per `blocked-runtimes.txt` and restores a hijacked `ActiveRuntime`; started by the `HwrxGuard` scheduled task |
| `blocked-runtimes.txt` / `blocked-removals.txt` | — | Blocklist (6 TAB columns; `exe_name=*` matches a directory tree) and removal tombstones written by the control center, effective on the next runtime start |
| `tools\hwrx-display-reset.ps1` | `-Quiet`; `-ProbeOnly` | Recovers display output after panel issues; `-ProbeOnly` performs a read-only panel readiness probe |

### Installer

```text
HWvrglass-Runtime-Setup-V1.1.5.exe                # GUI wizard (default)
  --check <output-file>                                      # detect local components and write results
  --install <dir> [--no-shortcuts] [--no-system] [--gpu-official | --gpu-unsupported]
                                                              # silent install; --gpu-unsupported points the shortcut directly at OpenXR.exe
```

The `uninstall.exe` in the install directory handles uninstall: stops runtime processes, restores the original OpenXR setting, removes the `HwrxSetOpenXR` / `HwrxStopConflicts` scheduled tasks and PATH entry, deletes desktop / Start menu shortcuts, and deletes the entire install directory (personal settings are not kept on explicit uninstall). When installing over an existing copy, the setup wizard first uninstalls the previous version and restores personal settings (config, desktop/calibration state, per-headset snapshots, and custom controller profiles).
---

## Development Guide

### Environment

- Visual Studio Build Tools 2022 (MSVC x64) and Windows 10/11 SDK; `build_env.cmd` locates them automatically via `vswhere.exe` and calls `vcvars64.bat`.
- CMake and vcpkg (only needed to build Monado).

### Build Standalone Tools and posehost

```cmd
build_tools.cmd
```

Builds, in order: `tools\panel\hwrx-panel.exe`, `tools\overlay\hwrx-overlay.exe`, `tools\3dof\hwrx-3dof.exe`, `tools\fusion\hwrx-fusion.exe`, `tools\desktop\hwrx-desktop.exe`, `tools\switch\hwrx-switch.exe`, `tools\light\hwrx-light.exe`, `tools\light\hwrx-pcmode.exe`, `tools\selfcheck\hwrx-selfcheck.exe`, `tools\watch\hwrx-watch.exe`, `fakehost\posehost.exe`.

`tools\layer\hwrx-layer.exe` is built separately with `tools\layer\build.cmd`. The overlay's OpenXR import library is generated on the fly at `tools\overlay\obj\openxr_loader.lib` (using `third_party\openxr_loader\openxr_loader.def`); no `.lib` / `.dll` needs to be committed.

To run the overlay / OpenXR clients, place the OpenXR Loader's `openxr_loader.dll` in the `tools\` directory (already included in Release packages). It can be built from the official OpenXR-SDK-Source project or obtained as a Windows x64 build from official Releases.

### Build the Monado Runtime

`monado/` is the Monado 25.1.0 source tree. Configure and build it for Windows x64 following Monado's CMake workflow with the `huawei` driver and this project's compositor changes enabled; place the outputs `monado-service.exe`, `openxr_monado.dll`, and their dependent DLLs in the release `runtime\` directory. Upstream documentation: `monado/README.txt`, `monado/CMakePresets.json`, and `monado/vcpkg.json`. `build_tools.cmd` does not build Monado itself.

### Testing

```cmd
tools\fusion\build_test.cmd   :: offline unit tests for protocol, profiles, and cache
tools\layer\build_test.cmd    :: offline unit tests with isolated HKCU registry root and temp directory
```

Conformance testing uses Khronos OpenXR-CTS (`conformance_cli` v1.1.65); see [Compatibility and Verification](#compatibility-and-verification).

### Logs and Disk Usage

The runtime writes several diagnostic logs in the install directory, all append-only: `panel_guard.log` (startup and self-heal / watchdog events), `watch.log`, `hwrx-switch.log` (switching and self-heal), `openxr_target.log`, `display_reset.log`, plus one file per tool under `tools\`. Event-level logging uses under ~1 KB per startup.

At startup, the above logs are trimmed: files over 1 MB keep only the last 256 KB, and a “log trimmed ...” line is written as the first line of trimmed files. Only log file names produced by this runtime are trimmed; other user logs are left untouched. To clear them completely, exit the runtime and delete these `.log` files; no functionality is affected.

Per-second debug probes in the driver (raw shared-memory values, controller poses, slot scans, `HUAWEI_DIAG`, `HWAPP`, etc.) are off by default. Enable them with environment variables during troubleshooting; do not add them to the default startup scripts:

```cmd
set HWRX_DIAG_RAW=1
```

In addition, with `HWRX_OXR_DIAG=1`, OpenXR validation output is appended to `oxr_err.log`, and `HWRX_SPACE_LOG` can specify the space-calibration log location.

### Timer Precision on the Pose Path

`posehost.exe` polls vendor driver poses every 5 ms, `hwrx-3dof.exe` polls headset IMU every 1 ms, and `hwrx-fusion.exe` polls external controllers every 8 ms. Windows quantizes `Sleep` to 15.6 ms by default (per-process since Windows 10 2004; calls in other processes do not apply), so these processes each call `timeBeginPeriod(1)` once at startup: measured `Sleep(5)` drops from 15.79 ms (~63 Hz) to 5.98 ms (~167 Hz), and `Sleep(1)` drops from 15.77 ms to 2.04 ms (~489 Hz). Without this call, the publish cadence is only 63 Hz and pose lag can reach ~15.6 ms, which extrapolation cannot compensate for.

Verification: check the last line of `fakehost.log`, `done, polls=N elapsed=…ms avg=… Hz` — normally ≥ 150 Hz; `hwrx-3dof.exe simulate` measured ~450–480 Hz publish cadence. 3DoF poses, like 6DoF, are extrapolated from sample time to display time (at most one frame; angular velocity from headset IMU, position not extrapolated).

`hwrx-fusion.exe` handles this the same way as the two processes above; its `Sleep(8)` polling cadence can be observed in logs (confirmed during V1.1.3 on-device acceptance; unchanged in V1.1.4-RC). The desktop-mode window `hwrx-desktop.exe` also calls `timeBeginPeriod(1)`, restoring its 90 Hz `Sleep(11)` schedule from ~64 Hz to ~11.5 ms cadence.

### Optional Pose Measurement and Tuning Environment Variables

The following environment variables are unset by default; behavior matches defaults:

| Environment Variable | Purpose |
| --- | --- |
| `HWRX_PROFILE_OUT=<csv>` | Enables per-stage timing (`RunFrame` / `GetPose` / `shm_publish`) and polling cadence for `posehost`, written to CSV (off by default; no timing calls in the loop when disabled) |
| `HWRX_POSEHOST_PRIO=0` | Disables the default `ABOVE_NORMAL` priority boost for the `posehost` polling thread |
| `HWRX_POSEHOST_CORE=<n>` | Binds the `posehost` polling thread to the specified CPU core (unbound by default) |
| `HWRX_HONEST_TS=1` | Corresponds to config `render.pose_honest_ts` |
| `HWRX_RELAX_MAX_LEAD=1` | Corresponds to config `render.pose_lead_relax` |

---

## Deployment and Release Notes

The repository contains no compiled binaries. For release, combine self-built exe / dll files with `packaging/` into the following directory (**do not** include any Huawei official files, SteamVR files, logs, or personal configuration):

```text
HWvrglass-Runtime-V1.1.5/
├─ start.ps1 / stop.ps1 / run_runtime.ps1 / supervise_runtime.ps1
├─ install-openxr.ps1
├─ uninstall.exe                    # compiled by build_installer.cmd and added here
├─ hwrx.config.json / hwrx.desktop.state / LICENSE
├─ THIRD_PARTY_NOTICES.txt
├─ third_party_licenses/
├─ runtime/
│  ├─ monado-service.exe / openxr_monado.dll / posehost.exe
│  ├─ openxr_hwrx.json (created on first start or by install-openxr)
│  ├─ envmap.txt
│  └─ cjson.dll / hidapi.dll / libusb-1.0.dll / pthreadVCE3.dll / SDL2.dll / vulkan-1.dll
└─ tools/
   ├─ hwrx-switch.exe / hwrx-panel.exe / hwrx-overlay.exe
   ├─ hwrx-desktop.exe / hwrx-light.exe / hwrx-pcmode.exe / hwrx-layer.exe
   ├─ hwrx-display-reset.ps1 / hwrx_config.py / openxr_loader.dll
   ├─ apply-openxr.ps1 / register-openxr-task.ps1
   ├─ hwrx.desktop.state
   ├─ 3dof/hwrx-3dof.exe
   └─ fusion/hwrx-fusion.exe、fusion/profiles/*.json
```

The startup scripts in `packaging/` assume the release root layout. `run_runtime.ps1` first reads `assistant_dir.txt` (official assistant directory) and `env_paths.txt` (four component paths, including `6dof=` / `assistant=`) written by the installer, then falls back to the standard Huawei official install paths on the local machine; if not found, it asks the user to install the official driver.

### Building the Single-File Installer

Generate the installer wizard with the built-in .NET Framework 4.x compiler (no extra dependencies):

```cmd
installer\build_installer.cmd <release-dir> <output-exe>
```

The script zips the release directory (temporarily compiling `Uninstaller.cs` into `uninstall.exe` at the root), embeds the zip as a resource in the exe, and ships `installer\README.txt` alongside the installer.

### Release Artifacts

- Current public version: `V1.1.5` (stable release; long-term optimization and compatibility adaptation)
  - `HWvrglass-Runtime-V1.1.5-Setup.zip` (the only Release asset): contains `HWvrglass-Runtime-Setup-V1.1.5.exe`, quick installation notes `README.txt`, and `SHA256SUMS.txt`.
  - V1.1.4 remains a long-running resident optimization project without a standalone final release; its verified beta / RC / RC1 changes are merged into V1.1.5.
  - After installation or upgrade, open Control Center → Display and select the GPU + monitor actually connected to the glasses; if unselected or unavailable, the runtime does not start.
  - SHA256 checksums are in `SHA256SUMS.txt` inside the zip (also listed in the Release notes).
- Historical version: V1.0 (release artifacts keep the old project name `HWvrglass-Runtime-V1.0-Setup.zip` / `HWvrglass-Runtime-Setup-V1.0.exe`; not renamed)

---

## FAQ and Troubleshooting

**Q: The headset is black after starting the runtime, or `run_runtime.ps1` reports that the panel is not mounted as a monitor?**
A: First click “Wake glasses” on the control center home page (stop runtime → set PC mode → vendor HID PC-mode report → display mode 90→70→90 re-initialization, up to 20 seconds). If still black, run `tools\hwrx-display-reset.ps1` or unplug the headset USB-C for about 10 seconds and reconnect. While the runtime is active the overlay requests display-awake so the glasses do not blank from display idle timeout.

**Q: `run_runtime.ps1` says the official assistant is running and refuses to start?**
A: This runtime will not start while the official assistant occupies the panel. Switch via the desktop shortcut / control center (which closes the official assistant with the elevated `HwrxStopConflicts` task), or run `OpenXR.exe`: if the official assistant is already open, the control center shows “官方助手已打开，请关闭” and continues once you close it manually.

**Q: What is the difference between the top-right X and the OpenVR button?**
A: X shows “正在关闭”, cleans up this runtime, and closes the window only without opening the official assistant. The OpenVR button performs the same cleanup and then opens the official assistant with its sidebar OpenXR button.

**Q: 6DoF controllers point in a wrong direction, or the controller model is rotated in games?**
A: Open the in-VR main menu → Calibration Space → “6DoF 手柄校准”, click Left Calibration / Right Calibration, point the controller with the ring facing up at the center crosshair and press the trigger once to sample. Left / right corrections are saved independently in `hwrx.desktop.state.ctrl6dof`, loaded after restart, and cleared together by Restore Default.

**Q: OpenXR applications cannot find this runtime?**
A: Confirm that `install-openxr.ps1` (administrator) has been run, or that the installer has pointed `ActiveRuntime` to `runtime\openxr_hwrx.json`; you can also run `tools\hwrx-switch.exe --to-runtime` to switch.

**Q: SteamVR-only games cannot run directly?**
A: This runtime only supports OpenXR applications that declare the required extensions; SteamVR-only games need an external translation layer.

**Q: Controller buttons are scrambled or the trigger does not fire?**
A: Switch interaction profiles (Generic / Touch) in the control center / main menu, and adjust the effective trigger level and thumbstick deadzone.

**Q: An OpenXR API Layer added in the layer manager does not take effect?**
A: Layer settings take effect on the next application session; verify that the layer's extension is declared by this runtime and that `hwrx-layer.exe --show-env <exe>` outputs correctly (implicit layers emit their `disable_environment` variable). Duplicate-name x64 / x86 layers toggle together, and 32-bit x86 layers are marked incompatible and refused.

**Q: The external CF20 controller cannot connect?**
A: Enable CF20 on the control center's “Input” page and connect Bluetooth (previously connected addresses are cached for direct connection); the 6DoF kit always takes precedence when present.

---

## Contributing

Forking, opening Issues, and submitting Pull Requests are welcome — bug fixes, features, documentation, and compatibility reports are all useful.

Areas to contribute to:

- New game / application compatibility: open an Issue with logs (remove device serial numbers and personal paths first).
- Controllers and input: new interaction profiles / mapping schemes.
- 3DoF / 6DoF tracking and pose: more stable orientation, latency optimization, tracking-loss recovery strategies.
- Display and optics: distortion, projection, IPD models, wider FOV experiments.
- Runtime UI and tools: main menu, desktop modes, calibration flow, control center experience.
- Extension support: PRs that advertise new extensions must include CTS verification results.
- Documentation and translation: README, troubleshooting guide, English documentation.

Before submitting a PR:

1. Open an Issue describing what you want to change first (especially for larger changes) to avoid duplication or misalignment.
2. Self-test your changes and keep reproducible evidence (logs, CTS results, etc.).
3. Do not commit any vendor proprietary files, official DLLs, disassembly / reverse-engineering artifacts, or personal logs.
4. Follow the repository's existing code style and file layout.

---

## License

- Project-owned code is licensed under the **Boost Software License 1.0**; see [`LICENSE`](LICENSE) at the repository root.
- Upstream components and Release runtime DLL license notices are in [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt); full texts are under `monado/LICENSES/` and `third_party/licenses/`.
- Use of the official driver and its interfaces is governed by Huawei's license agreement; this project does not provide or host official drivers.

---

## Acknowledgements and Disclaimer

- Thanks to the contributors of Monado, OpenXR-SDK-Source, OpenComposite, and other open-source projects (see `THIRD_PARTY_NOTICES.txt`).
- This project is provided “as is”, without any warranty of compatibility, stability, or fitness for a particular purpose.
- Before use, confirm compliance with local laws, device license agreements, and third-party software licenses.
- “HUAWEI”, “HUAWEI VR Glass” and other names and trademarks belong to their respective owners; this project is unrelated to Huawei and its affiliates.
