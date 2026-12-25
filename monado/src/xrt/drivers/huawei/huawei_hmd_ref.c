// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Reference frame helpers: head-as-origin reference and vendor-to-local conversion.
 * @ingroup drv_huawei
 */

#include "xrt/xrt_device.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_misc.h"

#include "util/hwrx_tune.h"

#include "huawei_interface.h"
#include "huawei_math.h"
#include "huawei_internal.h"
#include "huawei_shm.h"

#include <string.h>

/*!
 * Translation reference for both the head and the hands: the first valid
 * sample in the default mode, or the vendor world origin when
 * HUAWEI_ORIGIN_FROM_VENDOR is on. One helper so the two never disagree.
 */
void
hw_ref_p(struct huawei_hmd *hx, struct xrt_vec3 *out)
{

	if (hx->origin_from_vendor) {
		// Floor stays at y=0 (vendor origin), but X/Z are moved under the wearer
		// so the session starts at (0, 0) instead of wherever the vendor put him.
		out->x = hx->base_p.x;
		out->y = hwrx_tune_seated_app() ? hx->base_p.y : (hx->floor_ready ? hx->floor_y : 0.0f);
		out->z = hx->base_p.z;
	} else {
		// Delta mode: no floor reference at all, so the vendor's raw y is what
		// the application would see. That is a SLAM height that drifts by
		// metres, never a standing height, so the floor reference is used here
		// too whenever it is known.
		out->x = hx->base_p.x;
		out->y = hx->base_p.y;
		if (!hwrx_tune_seated_app() && hx->floor_ready) {
			out->y = hx->floor_y;
		}
		out->z = hx->base_p.z;
	}
}

bool
huawei_hmd_vendor_to_local(const float vendor_pos[3], const float vendor_quat[4],
                           struct xrt_pose *out_pose)
{
	struct huawei_hmd *hx = g_huawei_hmd;
	if (hx == NULL || !hx->base_valid) {
		return false;
	}

	struct xrt_quat qv = {vendor_quat[0], vendor_quat[1], vendor_quat[2], vendor_quat[3]};
	math_quat_normalize(&qv);
	struct xrt_vec3 pv = {vendor_pos[0] - hx->pos_offset[0],
	                      vendor_pos[1] - hx->pos_offset[1],
	                      vendor_pos[2] - hx->pos_offset[2]};
	if (hx->vendor_frame) {
		struct xrt_vec3 p_openxr = {pv.z, pv.y, -pv.x};
		pv = p_openxr;
		struct xrt_quat q_rot = {0.0f, 0.70710678f, 0.0f, 0.70710678f};
		struct xrt_quat qv_rot;
		hw_quat_mul(&q_rot, &qv, &qv_rot);
		qv = qv_rot;
	}

	struct xrt_quat bq, rel;
	hw_quat_conj(&hx->base_q, &bq);
	hw_quat_mul(&bq, &qv, &rel);
	struct xrt_quat q;
	hw_quat_mul(&hx->qfix, &rel, &q);
	math_quat_normalize(&q);

	struct xrt_vec3 ref_p;
	hw_ref_p(hx, &ref_p);
	struct xrt_vec3 d = {pv.x - ref_p.x, pv.y - ref_p.y, pv.z - ref_p.z};
	struct xrt_vec3 local_p;
	hw_quat_rotate(&bq, &d, &local_p);

	/* Same heading calibration as the head, so the hand never drifts away from
	 * the body the user is standing in. */
	struct xrt_vec3 rp;
	struct xrt_quat rq;
	hw_quat_rotate(&g_yaw_fix, &local_p, &rp);
	hw_quat_mul(&g_yaw_fix, &q, &rq);
	math_quat_normalize(&rq);

	out_pose->position = rp;
	out_pose->orientation = rq;
	return true;
}

/*!
 * Direction only version of huawei_hmd_vendor_to_local, used for the vendor
 * velocities: same frame change and the same recenter rotation, no translation.
 */
bool
huawei_hmd_vendor_vec_to_local(const float vendor_vec[3], struct xrt_vec3 *out_vec)
{
	struct huawei_hmd *hx = g_huawei_hmd;
	if (hx == NULL) {
		return false;
	}

	struct xrt_vec3 vv = {vendor_vec[0], vendor_vec[1], vendor_vec[2]};
	if (hx->vendor_frame) {
		struct xrt_vec3 v_openxr = {vv.z, vv.y, -vv.x};
		vv = v_openxr;
	}
	vv.x *= hx->axis[0];
	vv.y *= hx->axis[1];
	vv.z *= hx->axis[2];

	if (hx->base_valid) {
		struct xrt_quat bq;
		struct xrt_vec3 rel;
		hw_quat_conj(&hx->base_q, &bq);
		hw_quat_rotate(&bq, &vv, &rel);
		vv = rel;
	}

	struct xrt_vec3 rp;
	hw_quat_rotate(&g_yaw_fix, &vv, &rp);
	*out_vec = rp;
	return true;
}

/*!
 * Keep the head pose channel alive on behalf of other consumers.
 *
 * The controllers share the head's reference frame, but nothing else may query
 * the head outside of an application. Without a poll the first reference pose
 * never gets latched and controller poses are all rejected.
 */
void
huawei_hmd_poll_head(void)
{
#ifdef _WIN32
	struct huawei_hmd *hx = g_huawei_hmd;
	if (hx == NULL) {
		return;
	}
	struct xrt_pose pose;
	uint32_t slam_result = 0;
	bool valid = false;
	huawei_read_shm6(hx, &pose, &slam_result, &valid, NULL, NULL, NULL, NULL, NULL);
#endif
}

/*!
 * Return the raw vendor position of the head, so the controllers can reject
 * samples that are nowhere near the user (SLAM garbage frames).
 */
bool
huawei_hmd_raw_head(float out_pos[3])
{
	struct huawei_hmd *hx = g_huawei_hmd;
	if (hx == NULL || !hx->raw_valid) {
		return false;
	}
	out_pos[0] = hx->raw_p.x;
	out_pos[1] = hx->raw_p.y;
	out_pos[2] = hx->raw_p.z;
	return true;
}

/*!
 * Same raw head sample in the vendor frame the controller slots are published
 * in: undo axis scale, the vendor_frame rotation and the position offset.
 */
bool
huawei_hmd_raw_head_vendor(float out_pos[3])
{
	struct huawei_hmd *hx = g_huawei_hmd;
	if (hx == NULL || !hx->raw_valid) {
		return false;
	}
	struct xrt_vec3 p = hx->raw_p;
	if (hx->axis[0] != 0.0f) {
		p.x /= hx->axis[0];
	}
	if (hx->axis[1] != 0.0f) {
		p.y /= hx->axis[1];
	}
	if (hx->axis[2] != 0.0f) {
		p.z /= hx->axis[2];
	}
	if (hx->vendor_frame) {
		struct xrt_vec3 v = {-p.z, p.y, p.x};
		p = v;
	}
	p.x += hx->pos_offset[0];
	p.y += hx->pos_offset[1];
	p.z += hx->pos_offset[2];
	out_pos[0] = p.x;
	out_pos[1] = p.y;
	out_pos[2] = p.z;
	return true;
}
