// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Compact 9-axis AHRS: gyro integration + gravity (accel) + heading (mag)
 *         complementary correction, plus still-window gyro bias calibration.
 */

#include "hwrx_ahrs.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define DEG2RAD (M_PI / 180.0)
#define RAD2DEG (180.0 / M_PI)

#define CAL_STILL_SAMPLES 200
#define GRAVITY 9.80665

static void
q_mul(const float a[4], const float b[4], float out[4])
{
	float w = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
	float x = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
	float y = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
	float z = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
	out[0] = w;
	out[1] = x;
	out[2] = y;
	out[3] = z;
}

static void
q_norm(float q[4])
{
	float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
	if (n > 1e-9f) {
		float inv = 1.0f / n;
		q[0] *= inv;
		q[1] *= inv;
		q[2] *= inv;
		q[3] *= inv;
	} else {
		q[0] = 1.0f;
		q[1] = q[2] = q[3] = 0.0f;
	}
}

static void
q_rot(const float q[4], const float v[3], float out[3])
{
	float ux = q[1], uy = q[2], uz = q[3], s = q[0];
	/* v' = v + 2*qw*(q x v) + 2*q x (q x v).  (An earlier version summed
	 * q . (q x v) - identically zero - so the second term vanished and the
	 * "rotation" was v + 2*qw*(q x v), not a unit rotation.  Every vector
	 * rotated by the AHRS (up_s, mag estimate) was then wrong, so the
	 * correction terms never converged and a resting sensor slowly tumbled.) */
	float uvx = uy * v[2] - uz * v[1];
	float uvy = uz * v[0] - ux * v[2];
	float uvz = ux * v[1] - uy * v[0];
	float uuvx = uy * uvz - uz * uvy;
	float uuvy = uz * uvx - ux * uvz;
	float uuvz = ux * uvy - uy * uvx;
	out[0] = v[0] + 2.0f * (s * uvx + uuvx);
	out[1] = v[1] + 2.0f * (s * uvy + uuvy);
	out[2] = v[2] + 2.0f * (s * uvz + uuvz);
}

static void
q_conj_rot(const float q[4], const float v[3], float out[3])
{
	float c[4] = {q[0], -q[1], -q[2], -q[3]};
	q_rot(c, v, out);
}

static void
q_rotmat(const float q[4], float r[3][3])
{
	float w = q[0], x = q[1], y = q[2], z = q[3];
	r[0][0] = 1.0f - 2.0f * (y * y + z * z);
	r[0][1] = 2.0f * (x * y - w * z);
	r[0][2] = 2.0f * (x * z + w * y);
	r[1][0] = 2.0f * (x * y + w * z);
	r[1][1] = 1.0f - 2.0f * (x * x + z * z);
	r[1][2] = 2.0f * (y * z - w * x);
	r[2][0] = 2.0f * (x * z - w * y);
	r[2][1] = 2.0f * (y * z + w * x);
	r[2][2] = 1.0f - 2.0f * (x * x + y * y);
}

static void
q_from_rotmat(const float r[3][3], float q[4])
{
	float tr = r[0][0] + r[1][1] + r[2][2];
	float w, x, y, z;
	if (tr > 0.0f) {
		float s = sqrtf(tr + 1.0f) * 2.0f;
		w = 0.25f * s;
		x = (r[2][1] - r[1][2]) / s;
		y = (r[0][2] - r[2][0]) / s;
		z = (r[1][0] - r[0][1]) / s;
	} else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
		float s = sqrtf(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2.0f;
		w = (r[2][1] - r[1][2]) / s;
		x = 0.25f * s;
		y = (r[0][1] + r[1][0]) / s;
		z = (r[0][2] + r[2][0]) / s;
	} else if (r[1][1] > r[2][2]) {
		float s = sqrtf(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2.0f;
		w = (r[0][2] - r[2][0]) / s;
		x = (r[0][1] + r[1][0]) / s;
		y = 0.25f * s;
		z = (r[1][2] + r[2][1]) / s;
	} else {
		float s = sqrtf(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2.0f;
		w = (r[1][0] - r[0][1]) / s;
		x = (r[0][2] + r[2][0]) / s;
		y = (r[1][2] + r[2][1]) / s;
		z = 0.25f * s;
	}
	q[0] = w;
	q[1] = x;
	q[2] = y;
	q[3] = z;
	q_norm(q);
}

static void
v_norm3(float v[3])
{
	float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (n > 1e-9f) {
		v[0] /= n;
		v[1] /= n;
		v[2] /= n;
	}
}

static void
v_cross(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float
v_dot(const float a[3], const float b[3])
{
	return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* Output orientation: Ry(-yaw_offset) * q. */
static void
q_output(const struct hwrx_ahrs *a, float out[4])
{
	float s = sinf(-0.5f * a->yaw_offset);
	float ry[4] = {cosf(-0.5f * a->yaw_offset), 0.0f, s, 0.0f};
	q_mul(ry, a->q, out);
	q_norm(out);
}

/* Heading in the OpenXR convention: 0 when facing -Z, positive when turning
 * left (towards -X). */
static float
q_yaw(const float q[4])
{
	float r[3][3];
	q_rotmat(q, r);
	return atan2f(r[0][2], r[2][2]);
}

/* TRIAD: build the attitude that maps sensor up -> world up (+Y) and the
 * horizontal projection of `heading_s` -> world -Z. */
static void
init_quat_from_vectors(const float accel[3], const float mag[3], bool mag_ok, float qout[4])
{
	float u[3] = {accel[0], accel[1], accel[2]};
	v_norm3(u);

	float h[3];
	bool have_h = false;
	if (mag_ok && (mag[0] * mag[0] + mag[1] * mag[1] + mag[2] * mag[2]) > 25.0f) {
		float m[3] = {mag[0], mag[1], mag[2]};
		v_norm3(m);
		float d = v_dot(m, u);
		h[0] = m[0] - d * u[0];
		h[1] = m[1] - d * u[1];
		h[2] = m[2] - d * u[2];
		float n = sqrtf(v_dot(h, h));
		if (n > 0.15f) {
			h[0] /= n;
			h[1] /= n;
			h[2] /= n;
			have_h = true;
		}
	}
	if (!have_h) {
		float f[3] = {0.0f, 0.0f, -1.0f};
		float d = v_dot(f, u);
		h[0] = f[0] - d * u[0];
		h[1] = f[1] - d * u[1];
		h[2] = f[2] - d * u[2];
		if (sqrtf(v_dot(h, h)) < 0.2f) {
			float x[3] = {1.0f, 0.0f, 0.0f};
			d = v_dot(x, u);
			h[0] = x[0] - d * u[0];
			h[1] = x[1] - d * u[1];
			h[2] = x[2] - d * u[2];
		}
		v_norm3(h);
	}

	/* e = u x h : completes the right-handed basis (u x h = e, e x u = h). */
	float e[3];
	v_cross(u, h, e);
	v_norm3(e);

	/* B_S columns = {e, u, h}; B_W columns = {eW, uW, hW}. */
	const float eW[3] = {-1.0f, 0.0f, 0.0f};
	const float uW[3] = {0.0f, 1.0f, 0.0f};
	const float hW[3] = {0.0f, 0.0f, -1.0f};
	float bs[3][3] = {
	    {e[0], u[0], h[0]},
	    {e[1], u[1], h[1]},
	    {e[2], u[2], h[2]},
	};
	float bw[3][3] = {
	    {eW[0], uW[0], hW[0]},
	    {eW[1], uW[1], hW[1]},
	    {eW[2], uW[2], hW[2]},
	};
	/* R = B_W * B_S^T */
	float r[3][3];
	for (int i = 0; i < 3; i++) {
		for (int j = 0; j < 3; j++) {
			float s = 0.0f;
			for (int k = 0; k < 3; k++) {
				s += bw[i][k] * bs[j][k];
			}
			r[i][j] = s;
		}
	}
	q_from_rotmat(r, qout);
}

void
hwrx_ahrs_init(struct hwrx_ahrs *a)
{
	memset(a, 0, sizeof(*a));
	a->q[0] = 1.0f;
	a->kp_acc = 0.6f;
	a->kp_mag = 0.06f;
	a->ki = 0.0f;
}

void
hwrx_ahrs_zero_yaw(struct hwrx_ahrs *a)
{
	a->yaw_offset = q_yaw(a->q);
}

bool
hwrx_ahrs_update(struct hwrx_ahrs *a, const float accel[3], const float gyro[3], const float mag[3], float dt_s)
{
	float an = sqrtf(accel[0] * accel[0] + accel[1] * accel[1] + accel[2] * accel[2]);
	float gn = sqrtf(gyro[0] * gyro[0] + gyro[1] * gyro[1] + gyro[2] * gyro[2]);
	float mn = sqrtf(mag[0] * mag[0] + mag[1] * mag[1] + mag[2] * mag[2]);

	/* Dead sample (Hmd.dll not producing yet). */
	if (an < 1e-3f && gn < 1e-6f) {
		return false;
	}

	if (!a->calibrated) {
		bool still = (gn < 0.15f) && (fabsf(an - GRAVITY) < 1.5f);
		if (still) {
			a->still_n++;
			a->still_sum[0] += gyro[0];
			a->still_sum[1] += gyro[1];
			a->still_sum[2] += gyro[2];
		} else {
			/* Motion during calibration restarts the quiet window. */
			a->still_n = 0;
			a->still_sum[0] = a->still_sum[1] = a->still_sum[2] = 0.0;
		}
		if (a->still_n >= CAL_STILL_SAMPLES) {
			a->gyro_bias[0] = (float)(a->still_sum[0] / a->still_n);
			a->gyro_bias[1] = (float)(a->still_sum[1] / a->still_n);
			a->gyro_bias[2] = (float)(a->still_sum[2] / a->still_n);
			a->mag_seen = (mn > 5.0f && mn < 200.0f);
			init_quat_from_vectors(accel, mag, a->mag_seen, a->q);
			if (a->mag_seen) {
				/* Reference magnetic field in W at calibration. */
				float m[3] = {mag[0], mag[1], mag[2]};
				v_norm3(m);
				q_rot(a->q, m, a->mag_world);
			}
			a->yaw_offset = 0.0f;
			a->calibrated = true;
			hwrx_ahrs_zero_yaw(a);
			return true;
		}
		return false;
	}

	float dt = dt_s;
	if (dt < 0.0003f) {
		dt = 0.0003f;
	}
	if (dt > 0.05f) {
		dt = 0.05f;
	}

	/* Gyro minus bias (sensor frame). */
	float w[3] = {gyro[0] - a->gyro_bias[0], gyro[1] - a->gyro_bias[1], gyro[2] - a->gyro_bias[2]};

	bool accel_ok = (an > 0.5f * GRAVITY && an < 2.0f * GRAVITY);
	bool mag_ok = a->mag_seen && (mn > 5.0f && mn < 200.0f);

	float corr[3] = {0.0f, 0.0f, 0.0f};

	if (accel_ok) {
		float a_meas[3] = {accel[0] / an, accel[1] / an, accel[2] / an};
		const float up_w[3] = {0.0f, 1.0f, 0.0f};
		float up_s[3];
		q_conj_rot(a->q, up_w, up_s);
		float e[3];
		/* Rotation error a_meas x up_s: rotating the measurement about e
		 * (positive angle) moves it onto the estimated up.  The body-frame
		 * update q <- q * exp(w dt) turns sensor-frame vectors by -w, so w
		 * = +e is the direction that closes the gap. */
		v_cross(a_meas, up_s, e);
		corr[0] += a->kp_acc * e[0];
		corr[1] += a->kp_acc * e[1];
		corr[2] += a->kp_acc * e[2];
		if (a->ki > 0.0f) {
			a->integral[0] += a->ki * e[0] * dt;
			a->integral[1] += a->ki * e[1] * dt;
			a->integral[2] += a->ki * e[2] * dt;
			if (a->integral[0] > 0.05f) a->integral[0] = 0.05f;
			if (a->integral[0] < -0.05f) a->integral[0] = -0.05f;
			if (a->integral[1] > 0.05f) a->integral[1] = 0.05f;
			if (a->integral[1] < -0.05f) a->integral[1] = -0.05f;
			if (a->integral[2] > 0.05f) a->integral[2] = 0.05f;
			if (a->integral[2] < -0.05f) a->integral[2] = -0.05f;
			corr[0] += a->integral[0];
			corr[1] += a->integral[1];
			corr[2] += a->integral[2];
		}
	}

	if (mag_ok) {
		float m_meas[3] = {mag[0] / mn, mag[1] / mn, mag[2] / mn};
		float m_est_s[3];
		q_conj_rot(a->q, a->mag_world, m_est_s);
		float e[3];
		/* Same sign convention as the accel term: m_meas x m_est_s closes
		 * the heading gap (the old m_est_s x m_meas opened it). */
		v_cross(m_meas, m_est_s, e);
		/* Only the component about the world vertical is a heading error; the
		 * rest is magnetometer tilt noise that the accelerometer already fixes.
		 * Rotate e into world, drop the horizontal components, rotate back. */
		float e_w[3];
		q_rot(a->q, e, e_w);
		float e_vert_w[3] = {0.0f, e_w[1], 0.0f};
		float e_yaw[3];
		q_conj_rot(a->q, e_vert_w, e_yaw);
		corr[0] += a->kp_mag * e_yaw[0];
		corr[1] += a->kp_mag * e_yaw[1];
		corr[2] += a->kp_mag * e_yaw[2];
	}

	w[0] += corr[0];
	w[1] += corr[1];
	w[2] += corr[2];

	/* First order integration: q_dot = 0.5 * q * (0, w). */
	float qd[4];
	q_mul(a->q, (float[4]){0.0f, w[0], w[1], w[2]}, qd);
	a->q[0] += 0.5f * qd[0] * dt;
	a->q[1] += 0.5f * qd[1] * dt;
	a->q[2] += 0.5f * qd[2] * dt;
	a->q[3] += 0.5f * qd[3] * dt;
	q_norm(a->q);

	return true;
}

void
hwrx_ahrs_angvel(const struct hwrx_ahrs *a, float gyro_meas[3], float out_w[3])
{
	float w[3] = {gyro_meas[0] - a->gyro_bias[0], gyro_meas[1] - a->gyro_bias[1], gyro_meas[2] - a->gyro_bias[2]};
	float qo[4];
	q_output(a, qo);
	q_rot(qo, w, out_w);
}

void
hwrx_ahrs_euler_deg(const struct hwrx_ahrs *a, float *yaw, float *pitch, float *roll)
{
	float qo[4];
	q_output(a, qo);
	float r[3][3];
	q_rotmat(qo, r);
	float sy = -r[1][2];
	if (sy > 1.0f) sy = 1.0f;
	if (sy < -1.0f) sy = -1.0f;
	if (yaw != NULL) {
		*yaw = atan2f(r[0][2], r[2][2]) * RAD2DEG;
	}
	if (pitch != NULL) {
		*pitch = asinf(sy) * RAD2DEG;
	}
	if (roll != NULL) {
		*roll = atan2f(r[0][1], r[1][1]) * RAD2DEG;
	}
}

/* Exposed for the publisher: full output quaternion (w, x, y, z). */
void
hwrx_ahrs_get_quat(const struct hwrx_ahrs *a, float out_wxyz[4])
{
	q_output(a, out_wxyz);
}