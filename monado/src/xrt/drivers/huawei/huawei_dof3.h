// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Glasses-only 3DoF pose source (orientation only, P0-1).
 *
 * Reads the block published by tools/3dof/hwrx-3dof.exe
 * (Local\HuaweiXR_Pose3D) and falls back to the legacy MiniXR_Pose block when
 * the new publisher is not running. Used by the HMD pose getter whenever the
 * 6DoF kit is absent or the vendor SLAM sample is not valid.
 * @ingroup drv_huawei
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xrt/xrt_defines.h"

struct huawei_hmd;
struct huawei_dof3;

/*!
 * Create the 3DoF reader state; the shared memory itself is attached lazily.
 */
struct huawei_dof3 *
huawei_dof3_create(struct huawei_hmd *hx);

void
huawei_dof3_destroy(struct huawei_dof3 *d3);

/*!
 * Try to read one fresh orientation sample.
 *
 * Returns true when the sample is fresh. out_pose carries the orientation in
 * the runtime's local frame (base yaw removed, qfix and heading calibration
 * applied) and a fixed position at the configured eye height. out_angvel is
 * only meaningful when *out_angvel_valid is true (world frame, rad/s).
 */
bool
huawei_dof3_read(struct huawei_hmd *hx,
                 struct huawei_dof3 *d3,
                 struct xrt_pose *out_pose,
                 int64_t *out_ts_ns,
                 uint32_t *out_seq,
                 struct xrt_vec3 *out_angvel,
                 bool *out_angvel_valid);