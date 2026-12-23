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
 * Ask the elevated hwrx-agent to come up when the pose shared memory is missing.
 */
void
huawei_ensure_agent(struct huawei_hmd *hx);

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
