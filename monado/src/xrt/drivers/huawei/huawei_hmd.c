// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Huawei VR Glass HMD device.
 * @ingroup drv_huawei
 */

#include "xrt/xrt_device.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_distortion_mesh.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_var.h"

#include "huawei_interface.h"
#include "huawei_distortion.h"
#include "huawei_math.h"
#include "huawei_internal.h"
#include "huawei_floor.h"
#include "huawei_shm.h"
#include "huawei_usbinfo.h"
#include "huawei_dof3.h"
#include "util/hwrx_sysui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif


DEBUG_GET_ONCE_LOG_OPTION(huawei_log, "HUAWEI_LOG", U_LOGGING_INFO)

/*
 *
 * Functions.
 *
 */



static void
huawei_hmd_destroy(struct xrt_device *xdev)
{
	struct huawei_hmd *hx = huawei_hmd(xdev);

#ifdef _WIN32
	if (hx->dof3 != NULL) {
		huawei_dof3_destroy(hx->dof3);
		hx->dof3 = NULL;
	}
	if (hx->shm6_view != NULL) {
		UnmapViewOfFile((LPCVOID)hx->shm6_view);
		hx->shm6_view = NULL;
	}
	if (hx->shm6_map != NULL) {
		CloseHandle(hx->shm6_map);
		hx->shm6_map = NULL;
	}
	if (hx->shm_view != NULL) {
		UnmapViewOfFile((LPCVOID)hx->shm_view);
		hx->shm_view = NULL;
	}
	if (hx->shm_map != NULL) {
		CloseHandle(hx->shm_map);
		hx->shm_map = NULL;
	}
#endif

	// Remove the variable tracking.
	u_var_remove_root(hx);

	u_device_free(&hx->base);
}

/*! Bumped on every re-anchor; the OpenXR session turns each bump into a
 * reference space change pending event. Outside the _WIN32 block because the
 * heading calibration below and the session side both use it. */
volatile LONG g_recenter_gen;

#ifdef _WIN32
volatile LONG g_recenter_req;

/* Heading correction written by the calibration menu. It is applied at the very
 * end of the chain, to the head and to both hands, so a calibration can never
 * make the two disagree. */
struct xrt_quat g_yaw_fix = {0.0f, 0.0f, 0.0f, 1.0f};
struct xrt_pose g_last_head;
bool g_last_head_valid;

#endif

#ifdef _WIN32
static xrt_result_t
huawei_hmd_get_battery_status(struct xrt_device *xdev,
                              bool *out_present,
                              bool *out_charging,
                              float *out_charge)
{
	struct huawei_hmd *hx = huawei_hmd(xdev);
	if (out_present != NULL) {
		*out_present = false;
	}
	if (out_charging != NULL) {
		*out_charging = false;
	}
	if (out_charge != NULL) {
		*out_charge = 0.0f;
	}
	struct hwrx_vendor_status st;
	if (!huawei_read_shm_vendor(hx, &st, NULL)) {
		return XRT_SUCCESS;
	}
	if ((st.flags & HWRX_VS_BATTERY) != 0) {
		if (out_present != NULL) {
			*out_present = true;
		}
		if (out_charge != NULL) {
			*out_charge = st.battery;
		}
		if (out_charging != NULL) {
			*out_charging = ((st.flags & HWRX_VS_CHARGING) != 0) && st.charging != 0;
		}
	}
	return XRT_SUCCESS;
}
#endif


/*
 *
 * 'Exported' functions.
 *
 */

enum u_logging_level
huawei_log_level(void)
{
	return debug_get_log_option_huawei_log();
}

//! The active HMD, used by the controllers to share its reference pose.
struct huawei_hmd *g_huawei_hmd = NULL;

struct xrt_device *
huawei_hmd_create(void)
{
	enum u_device_alloc_flags flags =
	    (enum u_device_alloc_flags)(U_DEVICE_ALLOC_HMD | U_DEVICE_ALLOC_TRACKING_NONE);
	struct huawei_hmd *hx = U_DEVICE_ALLOCATE(struct huawei_hmd, flags, 2, 0);

	/* Poses from this driver are already metric coordinates in the runtime's
	 * calibrated floor frame (floor at y=0, eyes near +1.6 m). The tracking
	 * origin therefore must not be XRT_TRACKING_TYPE_NONE: the system builder
	 * (u_builder_setup_tracking_origins) would then add a nominal +1.6 m head
	 * offset on top, so apps asking STAGE/LOCAL would see the head at ~3.2 m
	 * (SUPERHOT spawned the player at the ceiling) and controllers would be
	 * shifted by (-0.2, 1.3, -0.5). Mark it as OTHER so no nominal offset is
	 * injected; same pattern as target_builder_simulated.c / twrap_slam.c. */
	hx->base.tracking_origin->type = XRT_TRACKING_TYPE_OTHER;

	hx->base.update_inputs = huawei_hmd_update_inputs;
	hx->base.get_tracked_pose = huawei_hmd_get_tracked_pose;
	hx->base.get_view_poses = huawei_hmd_get_view_poses;
	hx->base.get_visibility_mask = u_device_get_visibility_mask;
	hx->base.destroy = huawei_hmd_destroy;
	hx->base.name = XRT_DEVICE_GENERIC_HMD;
	hx->base.device_type = XRT_DEVICE_TYPE_HMD;
	// Advertise what the glasses can do right now, as OpenXR sees it
	// (xrGetSystemProperties.trackingProperties): with the 6DoF kit plugged in
	// the SLAM stack gives orientation and metric position; glasses-only is a
	// 3DoF device (orientationTracking=true, positionTracking=false) and apps
	// must be told that instead of being promised 6DoF. The flag is kept live
	// in huawei_hmd_get_tracked_pose when the kit is (un)plugged.
	hx->base.supported.orientation_tracking = true;
	hx->base.supported.position_tracking = true;
	hx->base.supported.presence = true;
#ifdef _WIN32
	hx->base.supported.battery_status = true;
	hx->base.get_battery_status = huawei_hmd_get_battery_status;
#endif

	hx->pose.orientation.w = 1.0f;
	hx->log_level = huawei_log_level();
#ifdef _WIN32
	{
		bool kit = huawei_kit_connected();
		hx->base.supported.position_tracking = kit;
		HMD_INFO(hx, "advertise: orientationTracking=1 positionTracking=%d (6DoF kit %s)", (int)kit,
		         kit ? "connected" : "absent -> glasses-only 3DoF");
	}
#endif

#ifdef _WIN32
	hx->shm_map = NULL;
	hx->shm_view = NULL;
	hx->shm_tried = false;
	hx->shm6_map = NULL;
	hx->shm6_view = NULL;
	hx->shm6_last_try_ms = 0;
	hx->base_valid = false;
	hx->warmup = false;
	hx->raw_valid = false;
	hx->vendor_props_applied = false;
	hx->vendor_vel_valid = false;
	hx->ipd_m = HW_IPD_M;
	hx->refresh_hz = HW_REFRESH_HZ;
	hx->fov_half[0] = HW_FOV_HALF;
	hx->fov_half[1] = HW_FOV_HALF;
	hx->proj_valid = false;
	hx->eye_to_head_valid = false;
	hx->fov_from_env[0] = false;
	hx->fov_from_env[1] = false;
	hx->raw_p.x = 0.0f;
	hx->raw_p.y = 0.0f;
	hx->raw_p.z = 0.0f;
	hx->recenter_req = 0;
	hx->base_q.w = 1.0f;
	hx->base_p.x = 0.0f;
	hx->base_p.y = 0.0f;
	hx->base_p.z = 0.0f;
	hx->last_q_valid = false;
	hx->last_q.w = 1.0f;
	hx->last_q.x = 0.0f;
	hx->last_q.y = 0.0f;
	hx->last_q.z = 0.0f;

	// Defaults: vendor world is already metric, its origin sits at floor level
	// under the initial head position, so subtract the same offset the vendor
	// adds (0, 1.7, 1.6) to get displacement from the start.
	hx->axis[0] = 1.0f;
	hx->axis[1] = 1.0f;
	hx->axis[2] = 1.0f;
	hx->vendor_frame = true;
	// The vendor world origin already sits on the floor with the wearer near
	// (0, 0), so a constant nominal pose must not be subtracted here: in the
	// legacy delta path it cancels out anyway, and in vendor-origin mode it would
	// pull the eye height down by 1.7 m. HUAWEI_POS_OFFSET still overrides.
	hx->pos_offset[0] = 0.0f;
	hx->pos_offset[1] = 0.0f;
	hx->pos_offset[2] = 0.0f;
	hx->qfix.w = 1.0f;
	hx->qfix.x = 0.0f;
	hx->qfix.y = 0.0f;
	hx->qfix.z = 0.0f;

	// HUAWEI_POSE_AXIS="sx,sy,sz" flips position axes, HUAWEI_POSE_OFFSET="x,y,z"
	// overrides the origin correction, HUAWEI_POSE_QFIX="x,y,z,w" adds a fixed
	// world space rotation in front of the vendor orientation.
	char envbuf[256];
	size_t envlen = 0;
	if (getenv_s(&envlen, envbuf, sizeof(envbuf), "HUAWEI_VENDOR_FRAME") == 0 && envlen > 0) {
		hx->vendor_frame = atoi(envbuf) != 0;
		HMD_INFO(hx, "vendor frame conversion %s", hx->vendor_frame ? "on" : "off");
	}
	if (getenv_s(&envlen, envbuf, sizeof(envbuf), "HUAWEI_POSE_AXIS") == 0 && envlen > 0) {
		sscanf_s(envbuf, "%f,%f,%f", &hx->axis[0], &hx->axis[1], &hx->axis[2]);
		HMD_INFO(hx, "axis override %f %f %f", hx->axis[0], hx->axis[1], hx->axis[2]);
	}
	if (getenv_s(&envlen, envbuf, sizeof(envbuf), "HUAWEI_POSE_OFFSET") == 0 && envlen > 0) {
		sscanf_s(envbuf, "%f,%f,%f", &hx->pos_offset[0], &hx->pos_offset[1],
		         &hx->pos_offset[2]);
		HMD_INFO(hx, "offset override %f %f %f", hx->pos_offset[0], hx->pos_offset[1],
		         hx->pos_offset[2]);
	}
	if (getenv_s(&envlen, envbuf, sizeof(envbuf), "HUAWEI_POSE_QFIX") == 0 && envlen > 0) {
		sscanf_s(envbuf, "%f,%f,%f,%f", &hx->qfix.x, &hx->qfix.y, &hx->qfix.z, &hx->qfix.w);
		math_quat_normalize(&hx->qfix);
		HMD_INFO(hx, "qfix %f %f %f %f", hx->qfix.x, hx->qfix.y, hx->qfix.z, hx->qfix.w);
	}
#endif

	// Name and serial.
	snprintf(hx->base.str, XRT_DEVICE_NAME_LEN, "Huawei VR Glass");
	snprintf(hx->base.serial, XRT_DEVICE_NAME_LEN, "Huawei VR Glass 6DoF");

	// P1-2: the vendor property stream carries model/manufacturer but never
	// serial or firmware. Fall back to the OS USB identity (HID serial string of
	// the CV10 interface plus the USB bcdDevice release); a vendor-written
	// serial still wins later because huawei_apply_vendor_props overwrites it.
	{
		struct hw_usb_ids ids;
		if (hw_usb_query_ids(&ids)) {
			if (ids.has_serial) {
				snprintf(hx->base.serial, XRT_DEVICE_NAME_LEN, "%s", ids.serial);
			}
			HMD_INFO(hx, "usb ids: serial='%s' fw_rev='%s' kit='%s'",
			         ids.has_serial ? ids.serial : "-", ids.has_fw ? ids.fw_rev : "-",
			         ids.has_kit ? ids.kit_serial : "-");
		}
	}

	// Inputs: head pose, plus the presence flag the vendor reports through the
	// shared memory block (CONNECTED while worn).
	hx->base.inputs[0].name = XRT_INPUT_GENERIC_HEAD_POSE;
	hx->base.inputs[1].name = XRT_INPUT_GENERIC_HEAD_DETECT;

	// Panel: one 3200x1600 surface. The refresh rate comes from the vendor's
	// vsync ticks when the host has measured them, 90 Hz otherwise.
	hx->base.hmd->screens[0].w_pixels = HW_PANEL_W;
	hx->base.hmd->screens[0].h_pixels = HW_PANEL_H;
	hx->base.hmd->screens[0].nominal_frame_interval_ns =
	    (uint64_t)(1000000000ull / (hx->refresh_hz > 1.0f ? hx->refresh_hz : HW_REFRESH_HZ));

	// Two views.
	hx->base.hmd->view_count = 2;

	// Left eye: left half of the panel. The panel is physically mounted rotated
	// so each eye image needs the 90 degree correction applied by the compositor.
	hx->base.hmd->views[0].viewport.x_pixels = 0;
	hx->base.hmd->views[0].viewport.y_pixels = 0;
	hx->base.hmd->views[0].viewport.w_pixels = HW_EYE_W;
	hx->base.hmd->views[0].viewport.h_pixels = HW_EYE_H;
	hx->base.hmd->views[0].display.w_pixels = HW_EYE_W;
	hx->base.hmd->views[0].display.h_pixels = HW_EYE_H;
	hx->base.hmd->views[0].rot = u_device_rotation_left;

	// Right eye: right half of the panel, mirrored rotation. Confirmed correct on
	// the real panel; the compositor window is rotated relative to the panel, so
	// screenshots of it must not be used to judge this.
	hx->base.hmd->views[1].viewport.x_pixels = HW_EYE_W;
	hx->base.hmd->views[1].viewport.y_pixels = 0;
	hx->base.hmd->views[1].viewport.w_pixels = HW_EYE_W;
	hx->base.hmd->views[1].viewport.h_pixels = HW_EYE_H;
	hx->base.hmd->views[1].display.w_pixels = HW_EYE_W;
	hx->base.hmd->views[1].display.h_pixels = HW_EYE_H;
	hx->base.hmd->views[1].rot = u_device_rotation_right;

	// Distortion: vendor coefficients, applied through a computed mesh.
	// HUAWEI_DIST_OFF=1 or HUAWEI_DIST_K=... can override at runtime.
	hw_dist_read_env();
	hx->base.compute_distortion = hw_compute_distortion;
	hx->base.hmd->distortion.models = XRT_DISTORTION_MODEL_COMPUTE;
	hx->base.hmd->distortion.preferred = XRT_DISTORTION_MODEL_COMPUTE;

	// Field of view: the vendor's own raw projection when the host has forwarded
	// it, 45 degrees half angle per eye otherwise. HUAWEI_FOV_L / HUAWEI_FOV_R
	// (full angle in degrees) still override for A/B tests.
	{
		char fbuf[32];
		size_t flen = 0;
		if (getenv_s(&flen, fbuf, sizeof(fbuf), "HUAWEI_FOV_L") == 0 && flen > 0) {
			hx->fov_half[0] = (float)atof(fbuf) * 0.5f * 0.017453292519943295f;
			hx->fov_from_env[0] = true;
		}
		if (getenv_s(&flen, fbuf, sizeof(fbuf), "HUAWEI_FOV_R") == 0 && flen > 0) {
			hx->fov_half[1] = (float)atof(fbuf) * 0.5f * 0.017453292519943295f;
			hx->fov_from_env[1] = true;
		}

		/*
		 * Keep a hand typed FOV inside what the panel can physically show.
		 * 40..46 degrees half angle per side = 80..92 degrees total. Wider
		 * than 46 half starts sampling outside the panel (black border),
		 * narrower than 40 throws away usable field of view, so both ends are
		 * clamped.
		 */
		for (int i = 0; i < 2; i++) {
			if (!hx->fov_from_env[i]) {
				continue;
			}
			if (hx->fov_half[i] < 0.6981317f || hx->fov_half[i] > 0.80285146f) {
				float clamped = hx->fov_half[i] < 0.6981317f ? 0.6981317f : 0.80285146f;
				HMD_ERROR(hx, "HUAWEI_FOV_%c %.1f deg total out of range, clamped to %.1f deg",
				         i == 0 ? 'L' : 'R', (double)(hx->fov_half[i] * 114.5915590f),
				         (double)(clamped * 114.5915590f));
				hx->fov_half[i] = clamped;
			}
		}
	}

	// The pose service is usually already up (the agent starts it first), so the
	// vendor optics are usually there before the first client asks for views.
	int disp = 0;
#ifdef _WIN32
	// Look only: never spawn the agent from here, the warm up below does that.
	if (hx->shm6_view == NULL) {
		HANDLE m = OpenFileMappingA(HW_SHM_READ, FALSE, HW_SHM6_NAME);
		if (m != NULL) {
			hx->shm6_map = m;
			hx->shm6_view = (volatile char *)MapViewOfFile(m, HW_SHM_READ, 0, 0, HW_SHM6_SIZE);
		}
	}
	disp = huawei_read_display(hx);
#endif
	if (disp > 0) {
		HMD_INFO(hx, "vendor optics: ipd %.1f mm, fov %.1f/%.1f deg, %.1f Hz (%d fields)",
		         hx->ipd_m * 1000.0f, hx->fov_half[0] * 57.2957795f, hx->fov_half[1] * 57.2957795f,
		         hx->refresh_hz, disp);
	}

	float fov_half[2] = {hx->fov_half[0], hx->fov_half[1]};

	for (uint32_t i = 0; i < 2; i++) {
		hx->base.hmd->distortion.fov[i].angle_left = -fov_half[i];
		hx->base.hmd->distortion.fov[i].angle_right = fov_half[i];
		hx->base.hmd->distortion.fov[i].angle_up = fov_half[i];
		hx->base.hmd->distortion.fov[i].angle_down = -fov_half[i];
	}

	// Blend mode: opaque.
	hx->base.hmd->blend_modes[0] = XRT_BLEND_MODE_OPAQUE;
	hx->base.hmd->blend_mode_count = 1;

	// Distortion mesh, computed from the vendor polynomial.
	u_distortion_mesh_fill_in_compute(&hx->base);

	// Variable tracking, visible in the monado-gui debug UI.
	u_var_add_root(hx, "Huawei VR Glass", true);
	u_var_add_pose(hx, &hx->pose, "pose");
	u_var_add_log_level(hx, &hx->log_level, "log_level");

#ifdef _WIN32
	HMD_INFO(hx, "recenter: manual only (menu long-press / Ctrl+Alt+R)");

	// HUAWEI_ORIGIN_FROM_VENDOR=1 keeps the vendor world origin (floor under the
	// tracked area) instead of re-basing to the first sample, so y is the eye
	// height above the floor and a headset that was resting on a desk cannot
	// become the origin. Off by default to keep existing calibration valid.
	char envbuf3[64];
	size_t envlen3 = 0;
	hx->origin_from_vendor = false;
	if (getenv_s(&envlen3, envbuf3, sizeof(envbuf3), "HUAWEI_ORIGIN_FROM_VENDOR") == 0 && envlen3 > 0) {
		hx->origin_from_vendor = atoi(envbuf3) != 0;
	}
	HMD_INFO(hx, "origin: %s", hx->origin_from_vendor ? "vendor world (floor at y=0)"
	                                                  : "first sample becomes the reference");

	// hwrx.floor.txt holds the wearer's height. From it and the vendor eye
	// height seen at the start of a session the driver places the floor itself.
	hx->eye_height_m = 0.0f;
	hx->floor_y = 0.0f;
	hx->floor_ready = false;
	hx->floor_offset_m = 0.0f;
	hw_floor_reload(hx);
	huawei_floor_start(hx);
	HMD_INFO(hx, "floor: eye height %.3f m (%s)", hx->eye_height_m,
	         hx->eye_height_m > 0.0f ? "auto floor from hwrx.floor.txt"
	                                 : "no hwrx.floor.txt, vendor y kept");
	CreateThread(NULL, 0, huawei_recenter_thread, NULL, 0, NULL);

	// P0-1: glasses-only 3DoF pose reader, used when the 6DoF kit is absent or
	// the vendor SLAM sample is not valid. Attaches to its shared memory lazily.
	hx->dof3 = huawei_dof3_create(hx);
	if (hx->dof3 == NULL) {
		HMD_INFO(hx, "3DoF: reader allocation failed, only 6DoF poses available");
	}

	// Warm up the pose pipeline before the compositor and any client show up.
	// Clients call xrLocateViews right after session creation and Monado cannot
	// answer that without a few real samples, so wait here (bounded) instead of
	// letting the first client fail with XR_ERROR_RUNTIME_FAILURE.
	if (hx->shm6_view == NULL) {
		// With the kit absent the runtime runs glasses-only 3DoF and
		// huawei_read_shm6() refuses to read the stale 6DoF block, so there is
		// nothing to warm up (and no posehost to ask for). Skip instead of
		// spinning for the full 10 s deadline.
		const bool kit_at_create = huawei_kit_connected();
		if (kit_at_create) {
			huawei_ensure_agent(hx);
		} else {
			HMD_INFO(hx, "pose warm up: skipped (3DoF glasses-only, 6DoF kit absent)");
		}
		// The headset is usually still lying on the desk while the service
		// starts, so the warm up samples must not become the reference.
		hx->warmup = true;
		const uint64_t warm_deadline = GetTickCount64() + 10000;
		int got_samples = 0;
		while (kit_at_create && GetTickCount64() < warm_deadline) {
			struct xrt_pose p = hx->pose;
			uint32_t res = 0;
			bool valid = false;
			if (huawei_read_shm6(hx, &p, &res, &valid, NULL, NULL, NULL, NULL, NULL)) {
				got_samples++;
				if (got_samples >= 5) {
					break;
				}
			}
			Sleep(100);
		}
		if (kit_at_create) {
			HMD_INFO(hx, "pose warm up: samples=%d attached=%d", got_samples, hx->shm6_view != NULL);
		}
		hx->warmup = false;
	}
#endif

	HMD_INFO(hx, "created: panel %dx%d, eye %dx%d, ipd %.1fmm, fov %.0f deg", HW_PANEL_W, HW_PANEL_H, HW_EYE_W,
	         HW_EYE_H, hx->ipd_m * 1000.0f, fov_half[0] * 57.2957795f);

	struct hw_dist_info dist_info;
	hw_dist_get_info(&dist_info);
	if (dist_info.enabled) {
		HMD_INFO(hx, "distortion: factory c0..c5 = %.5f %.5f %.5f %.5f %.5f %.5f, gain L %.3f R %.3f",
		         dist_info.c[0], dist_info.c[1], dist_info.c[2], dist_info.c[3], dist_info.c[4],
		         dist_info.c[5], dist_info.gain_l, dist_info.gain_r);
	} else {
		HMD_INFO(hx, "distortion: disabled (straight passthrough)");
	}

	g_huawei_hmd = hx;

	return &hx->base;
}

/* ------------------------------------------------------------------------
 * Calibration bridge used by the compositor menu.
 * ------------------------------------------------------------------------ */

bool
hwrx_sysui_head(struct xrt_pose *out)
{
	if (!g_last_head_valid) {
		return false;
	}
	*out = g_last_head;
	return true;
}

void
hwrx_sysui_recenter_heading(void)
{
	struct huawei_hmd *hx = g_huawei_hmd;
	/* Full recentre: heading + position + floor height.
	 *
	 * Previously this only rotated g_yaw_fix (heading), leaving the app-space
	 * origin where the first sample of the session pinned it. After the vendor
	 * SLAM had drifted / re-anchored a few times the wearer was standing at the
	 * edge of the play area and a "recentre" did not bring the safety ring back
	 * under the feet. Now we clear the heading correction and let the pose
	 * reader re-pin the whole reference to the current head sample:
	 *   base_q = yaw of the current sample  -> current gaze becomes -Z
	 *   base_p = current sample position    -> wearer goes back to (0, 0)
	 *   floor_y = y - eye height            -> floor follows, ground stays y=0
	 * and the reader bumps g_recenter_gen, so the session pushes
	 * XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING (spec requirement,
	 * no silent jump for the app). Same body as the Ctrl+Alt+R hotkey. */
	if (hx != NULL) {
		g_yaw_fix.x = 0.0f;
		g_yaw_fix.y = 0.0f;
		g_yaw_fix.z = 0.0f;
		g_yaw_fix.w = 1.0f;
		InterlockedExchange((volatile LONG *)&g_recenter_req, 1);
		HMD_INFO(hx, "recenter requested by menu: heading + position + floor will be re-pinned "
		             "to the current sample");
	} else {
		/* No driver instance (should not happen in-process): fall back to the
		 * old heading-only rotation so the menu button still does something. */
		if (!g_last_head_valid) {
			return;
		}
		struct xrt_quat q = g_last_head.orientation;
		float siny = 2.0f * (q.w * q.y + q.x * q.z);
		float cosy = 1.0f - 2.0f * (q.y * q.y + q.x * q.x);
		float yaw = atan2f(siny, cosy);
		struct xrt_quat qy = {0.0f, sinf(-yaw * 0.5f), 0.0f, cosf(-yaw * 0.5f)};
		struct xrt_quat nf;
		hw_quat_mul(&qy, &g_yaw_fix, &nf);
		math_quat_normalize(&nf);
		g_yaw_fix = nf;
		InterlockedIncrement(&g_recenter_gen);
	}
}

uint32_t
hwrx_sysui_recenter_generation(void)
{
	return (uint32_t)InterlockedCompareExchange((volatile LONG *)&g_recenter_gen, 0, 0);
}
