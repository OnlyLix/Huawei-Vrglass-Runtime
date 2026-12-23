// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared-memory block for the glasses-only 3DoF pose (P0-1).
 *
 * Written by tools/3dof/hwrx-3dof.exe, which drives the glasses' own IMU
 * through Hmd.dll (getRawPose -> 9 floats) and fuses them into an attitude.
 * Read by the monado Huawei driver (huawei_dof3.c) as the fallback pose source
 * whenever the 6DoF kit is absent or the vendor SLAM is not tracking.
 *
 * The orientation is already in the OpenXR head frame (+Y up, -Z forward,
 * +X right) relative to a world whose Y axis is gravity-up and whose yaw is
 * zeroed once at start-up. Heading recalibration is applied by the driver
 * (g_yaw_fix), not here.
 */
#pragma once

#include <stdint.h>

#define HWRX_POSE3D_MAGIC 0x48443344u /* 'HD3D' */
#define HWRX_POSE3D_VERSION 1u
/*! FILE_MAP_READ == 0x0004 */
#define HWRX_POSE3D_SHM_NAME "Local\\HuaweiXR_Pose3D"
#define HWRX_POSE3D_SHM_SIZE 128

/* flags */
#define HWRX_D3_TRACKING (1u << 0)   /*!< q is valid and fresh */
#define HWRX_D3_CALIBRATED (1u << 1) /*!< gyro bias learned */
#define HWRX_D3_MAG_VALID (1u << 2)  /*!< magnetometer reference in use */
#define HWRX_D3_ANGVEL (1u << 3)     /*!< ang_vel[] carries the corrected gyro, world frame, rad/s */
#define HWRX_D3_RECENTERED (1u << 4) /*!< yaw was zeroed at least once */

struct hwrx_pose3d_shm
{
	uint32_t magic;
	uint32_t version;
	uint32_t seq;   /*!< bumped on every new sample */
	uint32_t flags; /*!< HWRX_D3_* */

	int64_t sample_ns; /*!< QueryPerformanceCounter clock in nanoseconds */

	float qx, qy, qz, qw;     /*!< orientation, OpenXR head frame */
	float ang_vel[3];         /*!< world frame rad/s (gravity corrected gyro) */
	float yaw_deg;            /*!< diagnostics only */
	float pitch_deg;          /*!< diagnostics only */
	float roll_deg;           /*!< diagnostics only */
	float temp_c;             /*!< diagnostics, 0 when unknown */

	uint32_t rate_hz;     /*!< measured IMU sample rate, health */
	uint32_t still_count; /*!< calibration samples gathered */
	uint32_t reserved0[2];

	float reserved[11];
};

typedef char hwrx_pose3d_shm_size_check[(sizeof(struct hwrx_pose3d_shm) == HWRX_POSE3D_SHM_SIZE) ? 1 : -1];