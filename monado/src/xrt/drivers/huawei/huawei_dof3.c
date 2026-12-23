// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Glasses-only 3DoF pose reader (orientation only, P0-1).
 * @ingroup drv_huawei
 */

#include "huawei_dof3.h"

#include "huawei_internal.h"
#include "huawei_floor.h"
#include "huawei_math.h"
#include "huawei_shm.h"

#include "util/hwrx_pose3d.h"
#include "math/m_api.h"
#include "os/os_time.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DOF3_FRESH_NS (250 * 1000 * 1000ll)
#define DOF3_LEGACY_FRESH_NS (300 * 1000 * 1000ll)
#define DOF3_ATTACH_INTERVAL_MS 1000

struct huawei_dof3
{
	struct huawei_hmd *hx;

#ifdef _WIN32
	HANDLE map;
	volatile struct hwrx_pose3d_shm *view;
	uint64_t last_try_ms;
	uint32_t last_seq;
	uint32_t last_legacy_seq;
	int64_t last_legacy_ns;

	//! Heading reference captured from the first 3DoF sample (yaw only).
	bool base_valid;
	struct xrt_quat base_q;
#endif

	//! 0 = none, 1 = new block, 2 = legacy block (only used to debounce logs).
	int mode;

	//! Eye height last reported to the app; a wearer profile change
	//! (stand <-> seated) moves it and must be announced as a reference
	//! space change.
	float last_eye;
	bool have_eye;
};

struct huawei_dof3 *
huawei_dof3_create(struct huawei_hmd *hx)
{
	struct huawei_dof3 *d3 = (struct huawei_dof3 *)calloc(1, sizeof(*d3));
	if (d3 == NULL) {
		return NULL;
	}
	d3->hx = hx;
	d3->mode = 0;
	return d3;
}

void
huawei_dof3_destroy(struct huawei_dof3 *d3)
{
	if (d3 == NULL) {
		return;
	}
#ifdef _WIN32
	if (d3->view != NULL) {
		UnmapViewOfFile((LPCVOID)d3->view);
		d3->view = NULL;
	}
	if (d3->map != NULL) {
		CloseHandle(d3->map);
		d3->map = NULL;
	}
#endif
	free(d3);
}

#ifdef _WIN32

static bool
dof3_attach(struct huawei_dof3 *d3)
{
	if (d3->view != NULL) {
		return true;
	}
	uint64_t now = GetTickCount64();
	if (d3->last_try_ms != 0 && now - d3->last_try_ms < DOF3_ATTACH_INTERVAL_MS) {
		return false;
	}
	d3->last_try_ms = now;
	if (d3->map == NULL) {
		d3->map = OpenFileMappingA(HW_SHM_READ, FALSE, HWRX_POSE3D_SHM_NAME);
	}
	if (d3->map == NULL) {
		return false;
	}
	void *v = MapViewOfFile(d3->map, HW_SHM_READ, 0, 0, HWRX_POSE3D_SHM_SIZE);
	if (v == NULL) {
		return false;
	}
	d3->view = (volatile struct hwrx_pose3d_shm *)v;
	HMD_INFO(d3->hx, "3DoF: attached to pose shared memory (%s)", HWRX_POSE3D_SHM_NAME);
	return true;
}

static void
dof3_set_mode(struct huawei_dof3 *d3, int mode, const char *why)
{
	if (d3->mode == mode && mode != 0) {
		return;
	}
	if (mode == 0 && d3->mode == 0) {
		return;
	}
	HMD_INFO(d3->hx, "3DoF: source -> %s (%s)", mode == 1 ? "glasses IMU (Pose3D)" :
	                                          (mode == 2 ? "legacy MiniXR_Pose" : "off"), why);
	d3->mode = mode;
}

bool
huawei_dof3_read(struct huawei_hmd *hx,
                 struct huawei_dof3 *d3,
                 struct xrt_pose *out_pose,
                 int64_t *out_ts_ns,
                 uint32_t *out_seq,
                 struct xrt_vec3 *out_angvel,
                 bool *out_angvel_valid)
{
	if (d3 == NULL) {
		return false;
	}
	if (out_angvel_valid != NULL) {
		*out_angvel_valid = false;
	}
	if (out_angvel != NULL) {
		out_angvel->x = 0.0f;
		out_angvel->y = 0.0f;
		out_angvel->z = 0.0f;
	}

	int64_t now_ns = os_monotonic_get_ns();
	bool want = ((volatile LONG)g_recenter_req) != 0;

	float eye = hx->eye_height_m > 0.0f ? hx->eye_height_m - hx->floor_offset_m : 1.62f;
	if (eye < 0.8f) {
		eye = 0.8f;
	}
	if (eye > 2.2f) {
		eye = 2.2f;
	}
	/* A wearer profile change (stand <-> seated / eye_m edit) moves the eye
	 * height the 3DoF pose is placed at. Announce it the same way a recenter
	 * is announced so apps receive XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING. */
	if (d3->base_valid && d3->have_eye && fabsf(eye - d3->last_eye) > 0.0005f) {
		InterlockedIncrement(&g_recenter_gen);
	}
	d3->last_eye = eye;
	d3->have_eye = true;

	/* ---- primary: block written by tools/3dof/hwrx-3dof.exe ---- */
	if (dof3_attach(d3)) {
		const volatile struct hwrx_pose3d_shm *v = d3->view;
		struct hwrx_pose3d_shm snap;
		bool ok = false;
		for (int attempt = 0; attempt < 3; attempt++) {
			uint32_t s1 = v->seq;
			if (s1 == 0) {
				break;
			}
			memcpy(&snap, (const void *)v, sizeof(snap));
			uint32_t s2 = v->seq;
			if (s1 == s2) {
				ok = true;
				break;
			}
		}
		if (ok && snap.magic == HWRX_POSE3D_MAGIC && snap.version == HWRX_POSE3D_VERSION &&
		    (snap.flags & HWRX_D3_TRACKING) != 0) {
			int64_t age = now_ns - snap.sample_ns;
			if (age > -50 * 1000 * 1000ll && age <= DOF3_FRESH_NS) {
				struct xrt_quat q = {snap.qx, snap.qy, snap.qz, snap.qw};
				float qn = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
				if (qn > 0.25f) {
					math_quat_normalize(&q);
					if (want) {
						InterlockedExchange((volatile LONG *)&g_recenter_req, 0);
					}
					if (!d3->base_valid || want) {
						hw_yaw_only(&q, &d3->base_q);
						d3->base_valid = true;
						if (want) {
							InterlockedIncrement(&g_recenter_gen);
						}
					}
					struct xrt_quat bc, rel, qfix, qout;
					hw_quat_conj(&d3->base_q, &bc);
					hw_quat_mul(&bc, &q, &rel);
					hw_quat_mul(&hx->qfix, &rel, &qfix);
					hw_quat_mul(&g_yaw_fix, &qfix, &qout);
					math_quat_normalize(&qout);

					struct xrt_vec3 pos = {0.0f, eye, 0.0f};
					struct xrt_vec3 pos_out;
					hw_quat_rotate(&g_yaw_fix, &pos, &pos_out);

					out_pose->orientation = qout;
					out_pose->position = pos_out;
					if (out_ts_ns != NULL) {
						*out_ts_ns = snap.sample_ns;
					}
					if (out_seq != NULL) {
						*out_seq = snap.seq;
					}
					if ((snap.flags & HWRX_D3_ANGVEL) != 0 && out_angvel != NULL) {
						struct xrt_vec3 w = {snap.ang_vel[0], snap.ang_vel[1], snap.ang_vel[2]};
						struct xrt_vec3 a1, a2, a3;
						hw_quat_rotate(&bc, &w, &a1);
						hw_quat_rotate(&hx->qfix, &a1, &a2);
						hw_quat_rotate(&g_yaw_fix, &a2, &a3);
						*out_angvel = a3;
						if (out_angvel_valid != NULL) {
							*out_angvel_valid = true;
						}
					}
					if (d3->last_seq != snap.seq) {
						d3->last_seq = snap.seq;
					}
					dof3_set_mode(d3, 1, "fresh sample");
					g_last_head = *out_pose;
					g_last_head_valid = true;
					return true;
				}
			}
		}
	}

	/* ---- fallback: legacy MiniXR_Pose (yaw/pitch/roll degrees) ---- */
	{
		float yaw_deg = 0.0f, pitch_deg = 0.0f, roll_deg = 0.0f;
		if (huawei_read_shm(hx, &yaw_deg, &pitch_deg, &roll_deg) && hx->shm_view != NULL) {
			int32_t seq = *(volatile int32_t *)(hx->shm_view + 12);
			if (seq != (int32_t)d3->last_legacy_seq || now_ns - d3->last_legacy_ns <= DOF3_LEGACY_FRESH_NS) {
				if (seq != (int32_t)d3->last_legacy_seq) {
					d3->last_legacy_seq = (uint32_t)seq;
					d3->last_legacy_ns = now_ns;
				} else if (now_ns - d3->last_legacy_ns > DOF3_LEGACY_FRESH_NS) {
					dof3_set_mode(d3, 0, "legacy sample stale");
					return false;
				}
				if (want) {
					InterlockedExchange((volatile LONG *)&g_recenter_req, 0);
				}
				struct xrt_quat q, qout;
				huawei_euler_to_quat(yaw_deg * 0.01745329252f, pitch_deg * 0.01745329252f,
				                     roll_deg * 0.01745329252f, &q);
				hw_quat_mul(&hx->qfix, &q, &qout);
				hw_quat_mul(&g_yaw_fix, &qout, &q);
				math_quat_normalize(&q);
				struct xrt_vec3 pos = {0.0f, eye, 0.0f};
				struct xrt_vec3 pos_out;
				hw_quat_rotate(&g_yaw_fix, &pos, &pos_out);

				out_pose->orientation = q;
				out_pose->position = pos_out;
				if (out_ts_ns != NULL) {
					*out_ts_ns = now_ns;
				}
				if (out_seq != NULL) {
					*out_seq = (uint32_t)seq;
				}
				dof3_set_mode(d3, 2, "legacy sample");
				g_last_head = *out_pose;
				g_last_head_valid = true;
				return true;
			}
		}
	}

	dof3_set_mode(d3, 0, "no fresh 3DoF sample");
	return false;
}

#else

bool
huawei_dof3_read(struct huawei_hmd *hx,
                 struct huawei_dof3 *d3,
                 struct xrt_pose *out_pose,
                 int64_t *out_ts_ns,
                 uint32_t *out_seq,
                 struct xrt_vec3 *out_angvel,
                 bool *out_angvel_valid)
{
	(void)hx;
	(void)d3;
	(void)out_pose;
	(void)out_ts_ns;
	(void)out_seq;
	(void)out_angvel;
	(void)out_angvel_valid;
	return false;
}

#endif