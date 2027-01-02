// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Floor profile polling, recenter hotkey and agent auto-start.
 * @ingroup drv_huawei
 */
#pragma once

#include <stdbool.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

struct huawei_hmd;

/*! Bumped on every re-anchor; the OpenXR session turns each bump into a
 * reference space change pending event. */
extern volatile LONG g_recenter_gen;
#ifdef _WIN32
extern volatile LONG g_recenter_req;
#endif

/*!
 * Hand the floor over to the compositor. The safety ring is drawn by the
 * compositor process, which has no idea where the reference pose was taken, so
 * the driver publishes the number it just computed.
 */
void
hw_write_floor_state(float floor_y, float eye_m);

/*!
 * Re-read the wearer profile (height / eye height / floor offset).
 */
void
hw_floor_reload(struct huawei_hmd *hx);

/*!
 * Watch for a missing 6DoF pose shared block and restart posehost.exe after a
 * grace period. Never raises a UAC prompt and never uses the legacy dev agent.
 */
void
huawei_ensure_agent(struct huawei_hmd *hx);

/*!
 * Called when the 6DoF shared block attaches successfully: forget the current
 * missing-pose episode and allow future recovery attempts.
 */
void
huawei_posehost_watchdog_reset(void);

/*!
 * Record a live 6DoF sample. Clears the missing-pose timer immediately and
 * only resets the restart budget after 10 s of unbroken live samples.
 */
void
huawei_posehost_watchdog_note_live(void);

#ifdef _WIN32
DWORD WINAPI
huawei_recenter_thread(LPVOID param);

DWORD WINAPI
huawei_floor_thread(LPVOID param);

/*!
 * Publish the device, snapshot the profile stamp and start the floor poll thread.
 */
void
huawei_floor_start(struct huawei_hmd *hx);
#endif
