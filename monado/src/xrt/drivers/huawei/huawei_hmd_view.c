// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Display optics readout (vendor IPD/projection/timing) and software IPD view poses.
 * @ingroup drv_huawei
 */

#include "xrt/xrt_device.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_device.h"
#include "util/u_logging.h"

#include "huawei_internal.h"
#include "huawei_shm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
/*!
 * Pull the optics the vendor driver pushed to the host (IPD, per eye raw
 * projection, panel refresh) out of the shared block, when it is already
 * mapped. Returns how many of the three were available.
 */
int
huawei_read_display(struct huawei_hmd *hx)
{
	if (hx->shm6_view == NULL) {
		return 0;
	}
	const struct hwrx_shm_block *b = (const struct hwrx_shm_block *)hx->shm6_view;
	if (b->magic != HW_SHM6_MAGIC) {
		return 0;
	}
	uint32_t f = b->disp_flags;
	int n = 0;
	if (f & HWRX_D_IPD) {
		if (b->ipd_m > 0.03f && b->ipd_m < 0.12f) {
			hx->ipd_m = b->ipd_m;
			n++;
		}
	}
	if (f & HWRX_D_PROJECTION) {
		bool ok = true;
		for (int e = 0; e < 2; e++) {
			const float *r = (e == 0) ? b->proj_raw_l : b->proj_raw_r;
			float *dst = (e == 0) ? hx->proj_l : hx->proj_r;
			for (int k = 0; k < 4; k++) {
				dst[k] = r[k];
				if (!(r[k] > -4.0f && r[k] < 4.0f)) {
					ok = false;
				}
			}
			float h = 0.5f * (atanf(fabsf(r[0])) + atanf(fabsf(r[1])));
			float v = 0.5f * (atanf(fabsf(r[2])) + atanf(fabsf(r[3])));
			float half = 0.5f * (h + v);
			if (half > 0.2f && half < 1.2f) {
				if (!hx->fov_from_env[e]) {
					hx->fov_half[e] = half;
				}
				n++;
			} else {
				ok = false;
			}
		}
		hx->proj_valid = ok;
	}
	if (f & HWRX_D_EYE_TO_HEAD) {
		const float *sl = b->eye_to_head_l;
		const float *sr = b->eye_to_head_r;
		bool ok = true;
		for (int k = 0; k < 12; k++) {
			if (!(fabsf(sl[k]) < 1.5f && fabsf(sr[k]) < 1.5f)) {
				ok = false;
			}
		}
		if (ok) {
			memcpy(hx->eye_to_head_l, sl, sizeof(hx->eye_to_head_l));
			memcpy(hx->eye_to_head_r, sr, sizeof(hx->eye_to_head_r));
			hx->eye_to_head_valid = true;
			HMD_INFO(hx, "vendor eye-to-head: L=(%.4f %.4f %.4f) R=(%.4f %.4f %.4f)",
			         (double)sl[3], (double)sl[7], (double)sl[11], (double)sr[3], (double)sr[7],
			         (double)sr[11]);
			n++;
		}
	}
	if (f & HWRX_D_TIMING) {
		if (b->refresh_hz > 60.0f && b->refresh_hz < 144.0f) {
			hx->refresh_hz = b->refresh_hz;
			n++;
		}
	}
	return n;
}

/*!
 * Official-aligned view poses and projection. The vendor display component
 * reports symmetric projection raw (tan half-FOV = 1.0 -> 90 deg) and the
 * harness applies the requested IPD as the eye separation; there is no extra
 * software yaw/relief model layered on top.
 */

bool
huawei_eye_centroid(const struct huawei_hmd *hx, struct xrt_vec3 *out)
{
	if (!hx->eye_to_head_valid) {
		return false;
	}
	out->x = 0.5f * (hx->eye_to_head_l[3] + hx->eye_to_head_r[3]);
	out->y = 0.5f * (hx->eye_to_head_l[7] + hx->eye_to_head_r[7]);
	out->z = 0.5f * (hx->eye_to_head_l[11] + hx->eye_to_head_r[11]);
	return true;
}

xrt_result_t
huawei_hmd_get_view_poses(struct xrt_device *xdev,
                          const struct xrt_vec3 *default_eye_relation,
                          int64_t at_timestamp_ns,
                          enum xrt_view_type view_type,
                          uint32_t view_count,
                          struct xrt_space_relation *out_head_relation,
                          struct xrt_fov *out_fovs,
                          struct xrt_pose *out_poses)
{
	xrt_result_t xret = u_device_get_view_poses(xdev, default_eye_relation, at_timestamp_ns, view_type,
	                                            view_count, out_head_relation, out_fovs, out_poses);
	if (xret != XRT_SUCCESS) {
		return xret;
	}
	struct huawei_hmd *hx = huawei_hmd(xdev);
	if (!hx->proj_valid || view_count < 2) {
		return xret;
	}
	const float *p[2] = {hx->proj_l, hx->proj_r};
	struct xrt_vec3 c;
	bool have_c = huawei_eye_centroid(hx, &c);
	for (uint32_t i = 0; i < 2 && i < view_count; i++) {
		out_fovs[i].angle_left = atanf(p[i][0]);
		out_fovs[i].angle_right = atanf(p[i][1]);
		out_fovs[i].angle_up = atanf(fabsf(p[i][2]));
		out_fovs[i].angle_down = -atanf(fabsf(p[i][3]));
		if (have_c) {
			// Row-major 3x4: [1][3] is eye height, [2][3] forward/back.
			// Keep out_poses[i].position.x as set by the runtime eye relation
			// so the IPD setting (65 mm default, multi-value) still applies.
			// Y/Z are relative to the view origin (centroid of the eyes): the
			// head pose handed out by huawei_hmd_get_tracked_pose is shifted by
			// the same centroid, so the world eye position keeps the official
			// eye placement while VIEW space stays at the centroid (OpenXR spec).
			const float *m = (i == 0) ? hx->eye_to_head_l : hx->eye_to_head_r;
			out_poses[i].position.y = m[7] - c.y;
			out_poses[i].position.z = m[11] - c.z;
		}
	}
	return xret;
}
