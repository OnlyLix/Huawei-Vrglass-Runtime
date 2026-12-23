// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Quaternion helpers for the Huawei VR Glass driver.
 * @ingroup drv_huawei
 */

#include "huawei_math.h"

#include "math/m_api.h"

#include <math.h>

/*!
 * Euler angles in radians to a quaternion, Y*X*Z order.
 *
 * Kept identical to the mini_xr implementation so both runtimes agree on
 * the axis conventions.
 */
void
huawei_euler_to_quat(float yaw, float pitch, float roll, struct xrt_quat *out_q)
{
	const float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
	const float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
	const float cr = cosf(roll * 0.5f), sr = sinf(roll * 0.5f);

	out_q->w = cy * cp * cr + sy * sp * sr;
	out_q->x = cy * sp * cr + sy * cp * sr;
	out_q->y = sy * cp * cr - cy * sp * sr;
	out_q->z = cy * cp * sr - sy * sp * cr;

	math_quat_normalize(out_q);
}

void
hw_quat_mul(const struct xrt_quat *a, const struct xrt_quat *b, struct xrt_quat *o)
{
	o->w = a->w * b->w - a->x * b->x - a->y * b->y - a->z * b->z;
	o->x = a->w * b->x + a->x * b->w + a->y * b->z - a->z * b->y;
	o->y = a->w * b->y - a->x * b->z + a->y * b->w + a->z * b->x;
	o->z = a->w * b->z + a->x * b->y - a->y * b->x + a->z * b->w;
}

void
hw_quat_conj(const struct xrt_quat *a, struct xrt_quat *o)
{
	o->w = a->w;
	o->x = -a->x;
	o->y = -a->y;
	o->z = -a->z;
}

//! Rotate a vector by a unit quaternion.
void
hw_quat_rotate(const struct xrt_quat *q, const struct xrt_vec3 *v, struct xrt_vec3 *o)
{
	// t = 2 * (q.xyz x v); o = v + q.w * t + q.xyz x t
	float tx = 2.0f * (q->y * v->z - q->z * v->y);
	float ty = 2.0f * (q->z * v->x - q->x * v->z);
	float tz = 2.0f * (q->x * v->y - q->y * v->x);
	o->x = v->x + q->w * tx + (q->y * tz - q->z * ty);
	o->y = v->y + q->w * ty + (q->z * tx - q->x * tz);
	o->z = v->z + q->w * tz + (q->x * ty - q->y * tx);
}

/*!
 * Keep only the heading of a pose. The reference is taken while the wearer may
 * be looking anywhere, and OpenXR's floor is level by definition, so pitch and
 * roll must not become part of the world.
 */
void
hw_yaw_only(const struct xrt_quat *q, struct xrt_quat *out)
{
	float siny = 2.0f * (q->w * q->y + q->x * q->z);
	float cosy = 1.0f - 2.0f * (q->y * q->y + q->x * q->x);
	float yaw = atan2f(siny, cosy);
	out->x = 0.0f;
	out->y = sinf(yaw * 0.5f);
	out->z = 0.0f;
	out->w = cosf(yaw * 0.5f);
}
