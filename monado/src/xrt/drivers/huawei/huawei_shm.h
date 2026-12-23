// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared memory readers: legacy 3DoF pose, 6DoF pose and vendor tail.
 * @ingroup drv_huawei
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xrt/xrt_defines.h"

struct huawei_hmd;
struct hwrx_vendor_status;
struct hwrx_vendor_props;

/*!
 * Read the head orientation from the legacy 3DoF pose shared memory.
 */
bool
huawei_read_shm(struct huawei_hmd *hx, float *yaw, float *pitch, float *roll);

/*!
 * Attach to the 6DoF pose shared memory, retried once per second while absent.
 */
bool
huawei_attach_shm6(struct huawei_hmd *hx);

/*!
 * Read one 6DoF sample. Returns false when the service is not up yet or the
 * sample was being rewritten while we copied it.
 */
bool
huawei_read_shm6(struct huawei_hmd *hx,
                 struct xrt_pose *out_pose,
                 uint32_t *out_result,
                 bool *out_valid,
                 int64_t *out_ts_ns,
                 uint32_t *out_seq,
                 struct xrt_vec3 *out_vel,
                 struct xrt_vec3 *out_angvel,
                 uint32_t *out_flags);

/*!
 * Read the vendor status/properties tail of the shared block (P5-2/P5-3).
 */
bool
huawei_read_shm_vendor(struct huawei_hmd *hx,
                       struct hwrx_vendor_status *out_status,
                       struct hwrx_vendor_props *out_props);

/*!
 * Restart posehost.exe once, in the background: stop the old host and start a
 * fresh one from the same directory. Used when the 6DoF kit comes back after a
 * glasses-only 3DoF stint, because the vendor SLAM driver inside the old host
 * stays frozen after the replug. Never blocks the caller; a second call while
 * a restart is in flight is ignored. No-op when nothing is running / Windows
 * only (the function exists on all platforms, does nothing off Windows).
 */
void
huawei_posehost_restart_async(void);

/*!
 * Vendor-reported wearer presence, false when the vendor has not reported any.
 */
bool
huawei_vendor_presence(struct huawei_hmd *hx, bool *out_present);

/*!
 * Publish the vendor's own device properties on the xrt_device once they arrive.
 */
void
huawei_apply_vendor_props(struct huawei_hmd *hx);
