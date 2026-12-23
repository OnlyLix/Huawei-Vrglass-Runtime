// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  9-axis AHRS (Mahony MARG complementary filter) used by hwrx-3dof.
 *
 * Conventions:
 *   sensor frame S and world frame W share axes: +X right, +Y up, -Z forward.
 *   q rotates a vector from S to W: v_W = q * v_S * q^-1.
 *   accel in m/s^2 (specific force: reads +9.81 on the axis pointing up at rest),
 *   gyro in rad/s, mag in uT.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

struct hwrx_ahrs
{
	bool calibrated;
	bool mag_seen; /*!< at least one plausible magnetometer sample at calibration */

	float gyro_bias[3];
	int still_n;
	double still_sum[3];

	float q[4]; /* w, x, y, z -- S -> W, yaw zeroed at calibration */
	float yaw_offset; /* radians, subtracted from output yaw */

	/* Mahony state */
	float integral[3];
	float mag_world[3]; /* reference magnetic field in W (rotated with heading) */

	float kp_acc;
	float kp_mag;
	float ki;
};

void
hwrx_ahrs_init(struct hwrx_ahrs *a);

/*!
 * Feed one raw sample. Returns true once the filter is calibrated and has
 * produced an update (q is valid). While calibrating, returns false.
 */
bool
hwrx_ahrs_update(struct hwrx_ahrs *a, const float accel[3], const float gyro[3], const float mag[3], float dt_s);

/*!
 * Zero the current heading: output yaw becomes 0 while pitch/roll stay as they
 * are. Keeps the S->W yaw convention, not a separate offset quaternion.
 */
void
hwrx_ahrs_zero_yaw(struct hwrx_ahrs *a);

/*!
 * Corrected angular velocity in world frame, rad/s.
 */
void
hwrx_ahrs_angvel(const struct hwrx_ahrs *a, float gyro_meas[3], float out_w[3]);

/*!
 * Diagnostics: yaw, pitch, roll in degrees from the output orientation.
 */
void
hwrx_ahrs_euler_deg(const struct hwrx_ahrs *a, float *yaw, float *pitch, float *roll);

/*! Output orientation quaternion (w, x, y, z), S -> W with yaw offset applied. */
void
hwrx_ahrs_get_quat(const struct hwrx_ahrs *a, float out_wxyz[4]);