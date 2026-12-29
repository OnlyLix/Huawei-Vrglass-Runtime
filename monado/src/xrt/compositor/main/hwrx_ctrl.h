// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Runtime side of the overlay control channel (see
 *         util/hwrx_ctrl_shm.h).
 *
 * The compositor no longer draws the desktop, the runtime menu or the
 * calibration chart itself: those moved to hwrx-overlay.exe. The runtime only
 * keeps the pieces that must live in monado-service:
 *
 *  - publishing the head / controller snapshot to Local\HuaweiXR_Input
 *  - consuming overlay commands: recenter, live IPD (+ persistence), the
 *    calibration-space open/close state
 *  - publishing state back (live IPD, recenter generation, calibration
 *    active, main application visible)
 *  - tracking whether a primary OpenXR application is visible (used by the
 *    desktop overlay and the foreground guard)
 *
 * Pure ASCII on purpose (MSVC C4819).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*! Create / reset the shared blocks and seed the live IPD. Idempotent. */
void
hwrx_ctrl_runtime_init(void);

/*! Publish the input snapshot, consume overlay commands, publish state.
 *  Called once per native compositor frame commit. */
void
hwrx_ctrl_runtime_poll(void);

/*! Called by the multi compositor when the main application visibility
 *  changes. Published to the overlay state block immediately. */
void
hwrx_ctrl_set_main_app_visible(bool visible);

/*! Last known main application visibility (in-process readers). */
bool
hwrx_ctrl_main_app_visible(void);

/*! Live software IPD in millimetres as currently published. */
float
hwrx_ctrl_ipd_mm(void);

/*! Current calibration space open state as tracked by the runtime. */
bool
hwrx_ctrl_calib_active(void);

/*! Publish one 1-second present window (fps and call cost percentiles). */
void
hwrx_ctrl_publish_perf_present(double rate, double mean_ms, double p95_ms, double p99_ms, bool fse);

/*! Publish one 1-second compose window (rate and draw cost percentiles). */
void
hwrx_ctrl_publish_perf_compose(double rate, double mean_ms, double p95_ms, double p99_ms);

/*! Publish one 1-second application frame submission window (game render fps). */
void
hwrx_ctrl_publish_perf_app(double rate);

/*! Read the HUD text published by the menu overlay. Returns false when the HUD
 *  is off, the shared block is missing, or the menu heartbeat is stale (>3 s). */
bool
hwrx_ctrl_hud_read(char *out, size_t cap);

/*! 主菜单「垂直同步」全局开关：true=开（FIFO），false=关（IMMEDIATE）。 */
bool
hwrx_ctrl_vsync_on(void);

/*! 每次菜单切换递增；渲染器据此在帧开始前重建交换链，使设置全局即时生效。 */
uint32_t
hwrx_ctrl_vsync_generation(void);

#ifdef __cplusplus
}
#endif