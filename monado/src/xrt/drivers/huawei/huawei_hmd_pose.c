// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Head pose pipeline: 6DoF/3DoF sample selection, floor clamp, prediction.
 * @ingroup drv_huawei
 */

#include "xrt/xrt_device.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_device.h"
#include "util/u_logging.h"
#include "util/u_misc.h"

#include "huawei_interface.h"
#include "huawei_math.h"
#include "huawei_internal.h"
#include "huawei_floor.h"
#include "huawei_shm.h"
#include "huawei_dof3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

/* 1225-opt3 r3 (D2): optional max_lead relaxation. Default 1.0 frame, which
 * caps the extrapolation at one refresh interval. With the developer-only
 * switch HWRX_RELAX_MAX_LEAD=1 the cap becomes 1.5 frames (16.7 ms at 90 Hz),
 * so a sample whose honest timestamp is older than one frame can still be
 * compensated. Read once per process; logs the chosen cap once. */
static float
hwrx_max_lead_frames(struct huawei_hmd *hx)
{
	static int cached = -1;
	if (cached < 0) {
		const char *v = getenv("HWRX_RELAX_MAX_LEAD");
		cached = (v != NULL && v[0] != '\0' && atoi(v) != 0) ? 1 : 0;
		HMD_INFO(hx, "pose max_lead cap: %.1f frame (HWRX_RELAX_MAX_LEAD=%d)",
		         cached ? 1.5 : 1.0, cached);
	}
	return cached ? 1.5f : 1.0f;
}

xrt_result_t
huawei_hmd_get_tracked_pose(struct xrt_device *xdev,
                            enum xrt_input_name name,
                            int64_t at_timestamp_ns,
                            struct xrt_space_relation *out_relation)
{
	struct huawei_hmd *hx = huawei_hmd(xdev);
	(void)at_timestamp_ns;

	if (name != XRT_INPUT_GENERIC_HEAD_POSE) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&hx->base, hx->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	struct xrt_pose pose = hx->pose;
	bool tracked = false;
	bool got = false;
	int64_t sample_ns = 0;

#ifdef _WIN32
	// Vendor properties and status arrive even while the pose is invalid (the
	// headset is off / on the desk), so apply them before the sample check.
	huawei_apply_vendor_props(hx);
	{
		static uint32_t last_sflags;
		static uint32_t last_events;
		static bool have_status;
		struct hwrx_vendor_status st;
		if (huawei_read_shm_vendor(hx, &st, NULL) &&
		    (!have_status || st.flags != last_sflags || st.event_count != last_events)) {
			have_status = true;
			last_sflags = st.flags;
			last_events = st.event_count;
			fprintf(stderr,
			        "HWVENDOR status flags=0x%04x present=%u battery=%.3f charging=%u "
			        "events=%u last=%u\n",
			        (unsigned)st.flags, (unsigned)st.present, (double)st.battery,
			        (unsigned)st.charging, (unsigned)st.event_count, (unsigned)st.last_event);
			fflush(stderr);
		}
	}
	uint32_t slam_result = 0;
	bool valid = false;
	struct xrt_vec3 vvel = {0.0f, 0.0f, 0.0f};
	struct xrt_vec3 vangvel = {0.0f, 0.0f, 0.0f};
	uint32_t vflags = 0;
	if (huawei_read_shm6(hx, &pose, &slam_result, &valid, &sample_ns, NULL, &vvel,
	                     &vangvel, &vflags)) {
		got = true;
		tracked = valid;

		hx->vendor_vel_valid = (vflags & (HWRX_F_HAS_VELOCITY | HWRX_F_HAS_ANGVEL)) != 0;
		hx->vendor_vel = vvel;
		hx->vendor_angvel = vangvel;
		{
			// Log the presence edge here: this getter runs every frame even
			// with no application attached, update_inputs does not.
			huawei_apply_vendor_props(hx);
			static bool last_present;
			static bool have_last;
			bool present = (vflags & (HWRX_F_CONNECTED | HWRX_F_POSE_VALID)) != 0;
			const char *src = "flags";
			bool vp = false;
			if (huawei_vendor_presence(hx, &vp)) {
				present = vp;
				src = "vendor";
			}
			if (!have_last || present != last_present) {
				have_last = true;
				last_present = present;
				fprintf(stderr, "HWPRESENCE -> %d (flags 0x%04x, src %s)\n", (int)present,
				        (unsigned)vflags, src);
				fflush(stderr);
			}
		}

		static uint64_t last_log_ms;
		static uint32_t last_result;
		uint64_t now = GetTickCount64();
		if (slam_result != last_result || now - last_log_ms > 5000) {
			last_result = slam_result;
			last_log_ms = now;
			HMD_DEBUG(hx,
			          "6DoF pose pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f) valid=%d result=%u "
			          "v=(%.2f %.2f %.2f) w=(%.1f %.1f %.1f)",
			          pose.position.x, pose.position.y, pose.position.z, pose.orientation.x,
			          pose.orientation.y, pose.orientation.z, pose.orientation.w, (int)valid,
			          slam_result, vvel.x, vvel.y, vvel.z, vangvel.x * 57.2958f,
			          vangvel.y * 57.2958f, vangvel.z * 57.2958f);
		}
	}
#endif

	bool from3d = false;
	struct xrt_vec3 ang3 = {0.0f, 0.0f, 0.0f};
	bool ang3_valid = false;

	// Mode selection is by kit presence only: kit plugged in -> 6DoF (an
	// invalid/occluded 6DoF sample is held, never replaced by 3DoF); kit absent
	// -> glasses-only 3DoF orientation. Re-checked every second for hot plug.
	// Require the new presence to stay stable for 1.5 s before switching so a
	// loose connector / flaky HID enumeration cannot bounce 3DoF <-> 6DoF and
	// restart posehost on every edge.
#ifdef _WIN32
	bool kit_raw = huawei_kit_connected();
	uint64_t kit_now = GetTickCount64();
	bool kit_connected = kit_raw;
	{
		static bool kit_confirmed;
		static bool kit_have;
		static bool kit_pending;
		static uint64_t kit_pending_since;
		if (!kit_have) {
			kit_have = true;
			kit_confirmed = kit_raw;
			kit_pending = kit_raw;
			kit_pending_since = kit_now;
		} else if (kit_raw == kit_confirmed) {
			kit_pending = kit_confirmed;
			kit_pending_since = kit_now;
		} else if (kit_raw != kit_pending) {
			kit_pending = kit_raw;
			kit_pending_since = kit_now;
		} else if (kit_now - kit_pending_since >= 1500) {
			kit_confirmed = kit_pending;
		}
		kit_connected = kit_confirmed;
	}
#else
	bool kit_connected = true;
#endif
	{
		static bool last_kit;
		static bool have_kit;
		if (!have_kit || kit_connected != last_kit) {
			bool switched = have_kit && kit_connected != last_kit;
			have_kit = true;
			last_kit = kit_connected;
			HMD_INFO(hx, "tracking mode -> %s (6DoF kit %s)",
			         kit_connected ? "6DoF" : "3DoF (glasses only)",
			         kit_connected ? "connected" : "absent");
			/* A different pose source means a different reference frame:
			 * the next pose can jump. Announce it as a reference space
			 * change instead of letting the app see a silent jump. */
			if (switched) {
				InterlockedIncrement(&g_recenter_gen);
				if (kit_connected) {
					/* 3DoF -> 6DoF: the vendor SLAM driver in the running
					 * posehost stays frozen after the kit was replugged (it
					 * needs a fresh Init), so restart posehost once. This
					 * runs in the background and never touches monado-service
					 * or the app. Also re-pin the reference to the first
					 * sample of the new 6DoF session (recenter_req), the
					 * recenter event above already tells the app. */
					HMD_INFO(hx, "6DoF kit back after 3DoF: restarting posehost once, "
					             "reference will be re-pinned");
					InterlockedExchange((volatile LONG *)&g_recenter_req, 1);
					huawei_posehost_restart_async();
				}
			}
		}
		/* OpenXR advertisement follows the live mode (see create): glasses-only
		 * 3DoF must not claim position tracking. Read by the IPC layer through
		 * xrt_device::supported when a client creates its system. */
		if (hx->base.supported.position_tracking != kit_connected) {
			hx->base.supported.position_tracking = kit_connected;
			HMD_INFO(hx, "advertise: positionTracking=%d (%s)", (int)kit_connected,
			         kit_connected ? "6DoF kit connected" : "glasses-only 3DoF");
		}
	}
	if (!kit_connected) {
		// A leftover 6DoF sample from posehost (kit just unplugged) must not be
		// used: the kit is gone, so drop it and read the glasses IMU instead.
		tracked = false;
		got = false;
	}

	if (!kit_connected) {
		// P0-1: glasses-only 3DoF (orientation only). The reader also
		// falls back to the legacy MiniXR_Pose block when the new publisher
		// (tools/3dof/hwrx-3dof.exe) is not running.
		struct xrt_pose p3;
		int64_t ts3 = 0;
		uint32_t seq3 = 0;
		bool have3 = false;
#ifdef _WIN32
		have3 = huawei_dof3_read(hx, hx->dof3, &p3, &ts3, &seq3, &ang3, &ang3_valid);
#endif
		if (have3) {
			pose = p3;
			tracked = true;
			from3d = true;
			got = true;
			sample_ns = ts3;
		} else if (!got) {
			// No pose source at all: keep the last orientation (already in the
			// calibrated heading, see the update in get_tracked_pose below) or
			// stay still and look forward.
			if (hx->last_q_valid) {
				pose.orientation = hx->last_q;
			} else {
				pose.orientation.x = 0.0f;
				pose.orientation.y = 0.0f;
				pose.orientation.z = 0.0f;
				pose.orientation.w = 1.0f;
			}
			pose.position.x = 0.0f;
			pose.position.y = 0.0f;
			pose.position.z = 0.0f;
		}
	}

	// The old "second layer HWJUMP" (comparing pose.position.y with the previous
	// poll and feeding a 1-3 m delta into floor_y) was removed. pose here is
	// already the application-frame pose returned by huawei_read_shm6 (vendor y
	// minus the base/floor reference), so right after a recenter the local y
	// changes by exactly the reference delta: the old code took that as a vendor
	// re-anchor, pushed floor_y back, the next poll pushed it again -> a
	// self-sustaining +-1.07 m oscillation every frame (3900 log lines in 42 s,
	// app head y toggling 1.18 <-> 2.26 m). Real vendor re-anchors are absorbed
	// inside huawei_read_shm6 (500 ms trust window + reference carry).
	{
		// Belt and braces: the reference is an offset of a couple of metres at
		// most, so anything beyond a sane band is a runaway and gets dropped
		// instead of dragging the scene with it.
		if (hx->floor_y > 5.0f || hx->floor_y < -5.0f) {
			fprintf(stderr, "HWFLOOR floor ref %.3f out of band, reset to 0\n", (double)hx->floor_y);
			fflush(stderr);
			hx->floor_y = 0.0f;
		}

		// Hard limit on what the application can be told. The vendor's y is a
		// map coordinate: measured 1.6, 2.3 and 0.54 m for the same standing
		// person in three sessions, and it can slide by more than a metre
		// without any real movement. Whatever the cause, an eye height outside
		// a plausible band means the floor reference is wrong, so pull it back
		// instead of handing the game a body the wrong size.
		// Only a real sample may move the floor reference. When !got the pose
		// above is a placeholder at y=0; letting the clamp see it pushed floor_y
		// down by 0.42 m on every poll until the 5 m band reset it (measured
		// floor ref -5.04 -> 0 -> -0.42 loop while no samples arrived).
		if (!from3d && got && hx->floor_ready && hx->eye_height_m > 0.0f) {
			float eye = hx->eye_height_m;
			float y = pose.position.y;
			// Log at most once a second: a pose parked exactly on the band edge
			// would otherwise print on every single poll and bury the log.
			static int64_t clamp_log_ns;
			bool logit = (os_monotonic_get_ns() - clamp_log_ns) > 1000000000ll;
			if (y < eye - 1.2f) {
				float dy = y - (eye - 1.2f);
				hx->floor_y += dy;
				pose.position.y -= dy;
				if (logit) {
					clamp_log_ns = os_monotonic_get_ns();
					fprintf(stderr, "HWCLAMP low %.3f m -> eye %.3f (ref %.3f)\n", (double)dy,
					        (double)pose.position.y, (double)hx->floor_y);
					fflush(stderr);
				}
			} else if (y > eye + 1.2f) {
				float dy = y - (eye + 1.2f);
				hx->floor_y += dy;
				pose.position.y -= dy;
				if (logit) {
					clamp_log_ns = os_monotonic_get_ns();
					fprintf(stderr, "HWCLAMP high %.3f m -> eye %.3f (ref %.3f)\n", (double)dy,
					        (double)pose.position.y, (double)hx->floor_y);
					fflush(stderr);
				}
			}
		}
	}

	hx->pose = pose;

	// OpenXR-style extrapolation from the sample timestamp to the requested
	// display time, using only the vendor's own IMU velocity. Normally at most
	// one frame; HWRX_RELAX_MAX_LEAD=1 (developer only) raises the cap to 1.5.
	struct xrt_pose out_pose_local = pose;
	float lead_s = 0.0f;
	if (tracked && !from3d && sample_ns > 0 && hx->vendor_vel_valid) {
		lead_s = (float)(at_timestamp_ns - sample_ns) / 1e9f;
		float max_lead = hwrx_max_lead_frames(hx) /
		                 (hx->refresh_hz > 1.0f ? hx->refresh_hz : HW_REFRESH_HZ);
		if (lead_s < 0.0f) {
			lead_s = 0.0f;
		}
		if (lead_s > max_lead) {
			lead_s = max_lead;
		}
		if (lead_s > 1e-5f) {
			out_pose_local.position.x = pose.position.x + hx->vendor_vel.x * lead_s;
			out_pose_local.position.y = pose.position.y + hx->vendor_vel.y * lead_s;
			out_pose_local.position.z = pose.position.z + hx->vendor_vel.z * lead_s;

			float wm = sqrtf(hx->vendor_angvel.x * hx->vendor_angvel.x +
			                 hx->vendor_angvel.y * hx->vendor_angvel.y +
			                 hx->vendor_angvel.z * hx->vendor_angvel.z);
			if (wm > 1e-4f) {
				float ap = wm * lead_s * 0.5f;
				float s = sinf(ap);
				struct xrt_quat qstep = {hx->vendor_angvel.x / wm * s, hx->vendor_angvel.y / wm * s,
				                         hx->vendor_angvel.z / wm * s, cosf(ap)};
				struct xrt_quat qnew;
				hw_quat_mul(&qstep, &pose.orientation, &qnew);
				math_quat_normalize(&qnew);
				out_pose_local.orientation = qnew;
			}
		}
	}

	// 1225-opt3 C5: 3DoF has no linear velocity, but the glasses IMU already
	// reports an angular velocity (ang3, rotated into the calibrated frame by
	// huawei_dof3_read), so give it the same one-frame rotation lead as 6DoF.
	// Without this the whole sample age stayed uncompensated in 3DoF (up to
	// ~15.6 ms before the 1 ms timer fix, a few ms after it). Position stays as
	// is: 3DoF has nothing to extrapolate it with.
	if (from3d && tracked && ang3_valid && sample_ns > 0) {
		lead_s = (float)(at_timestamp_ns - sample_ns) / 1e9f;
		float max_lead = hwrx_max_lead_frames(hx) /
		                 (hx->refresh_hz > 1.0f ? hx->refresh_hz : HW_REFRESH_HZ);
		if (lead_s < 0.0f) {
			lead_s = 0.0f;
		}
		if (lead_s > max_lead) {
			lead_s = max_lead;
		}
		float wm = sqrtf(ang3.x * ang3.x + ang3.y * ang3.y + ang3.z * ang3.z);
		if (lead_s > 1e-5f && wm > 1e-4f) {
			float ap = wm * lead_s * 0.5f;
			float s = sinf(ap);
			struct xrt_quat qstep = {ang3.x / wm * s, ang3.y / wm * s, ang3.z / wm * s, cosf(ap)};
			struct xrt_quat qnew;
			hw_quat_mul(&qstep, &pose.orientation, &qnew);
			math_quat_normalize(&qnew);
			out_pose_local.orientation = qnew;
		}
	}

	// OpenXR VIEW space (and the head pose) is the centroid of the two eye
	// origins. The vendor eye-to-head puts the eyes 11.1 mm above the vendor
	// head origin, so the head pose is shifted by the same centroid;
	// huawei_hmd_get_view_poses subtracts it again from the eye offsets, which
	// keeps the world eye position and makes CENTROID(views) == VIEW space.
	{
		struct xrt_vec3 c;
		if (huawei_eye_centroid(hx, &c)) {
			struct xrt_vec3 w;
			math_quat_rotate_vec3(&out_pose_local.orientation, &c, &w);
			out_pose_local.position.x += w.x;
			out_pose_local.position.y += w.y;
			out_pose_local.position.z += w.z;
		}
	}

	{
		// Diagnostic: what we hand to the runtime, plus how much lead was applied.
		// HWRX_DIAG_RAW=1 only (OPT-006/OPT-007, 1225-opt3 C3): this used to
		// print to stderr with fflush every 500 ms during a shipped session.
		static uint64_t diag_ms;
		uint64_t now_ms = GetTickCount64();
		if (hwrx_diag_raw() && now_ms - diag_ms > 500) {
			diag_ms = now_ms;
			float vm = sqrtf(hx->vendor_vel.x * hx->vendor_vel.x + hx->vendor_vel.y * hx->vendor_vel.y +
			                 hx->vendor_vel.z * hx->vendor_vel.z);
			float wm = sqrtf(hx->vendor_angvel.x * hx->vendor_angvel.x +
			                 hx->vendor_angvel.y * hx->vendor_angvel.y +
			                 hx->vendor_angvel.z * hx->vendor_angvel.z);
			float age_ms = (sample_ns > 0 && at_timestamp_ns > 0)
			                   ? (float)(at_timestamp_ns - sample_ns) / 1e6f
			                   : 0.0f;
			fprintf(stderr,
			        "HUAWEI_DIAG out pos=(%.3f %.3f %.3f) lead=%.1fms age=%.1fms v=%.2fm/s w=%.1fdeg/s tracked=%d\n",
			        out_pose_local.position.x, out_pose_local.position.y,
			        out_pose_local.position.z, lead_s * 1000.0f, age_ms, vm, wm * 57.2958f,
			        (int)tracked);
			fflush(stderr);
		}
	}

	// Report exactly what the vendor sample says: valid -> tracked, invalid ->
	// not tracked. No extra hold or quality window is layered on top.
	out_relation->pose = out_pose_local;
	out_relation->linear_velocity.x = 0.0f;
	out_relation->linear_velocity.y = 0.0f;
	out_relation->linear_velocity.z = 0.0f;
	out_relation->angular_velocity.x = 0.0f;
	out_relation->angular_velocity.y = 0.0f;
	out_relation->angular_velocity.z = 0.0f;
	enum xrt_space_relation_flags flags = XRT_SPACE_RELATION_ORIENTATION_VALID_BIT;
	if (from3d) {
		/* 3DoF has no positional tracking, but the head position is still a
		 * valid constant (seated eye height from the floor/eye calibration).
		 * Without POSITION_VALID the compositor and xrLocateViews drop it and
		 * render views at y=0 while layers stay at y≈1.62, i.e. every overlay
		 * ends up ~1.6 m above the eyes. */
		flags = (enum xrt_space_relation_flags)(flags | XRT_SPACE_RELATION_POSITION_VALID_BIT);
		if (tracked) {
			flags = (enum xrt_space_relation_flags)(
			    flags | XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
		}
		if (ang3_valid) {
			flags = (enum xrt_space_relation_flags)(flags | XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT);
			out_relation->angular_velocity = ang3;
		}
	} else if (tracked) {
		flags = (enum xrt_space_relation_flags)(
		    flags | XRT_SPACE_RELATION_POSITION_VALID_BIT |
		    XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
		if (hx->vendor_vel_valid) {
			flags = (enum xrt_space_relation_flags)(
			    flags | XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT |
			    XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT);
			out_relation->linear_velocity = hx->vendor_vel;
			out_relation->angular_velocity = hx->vendor_angvel;
		}
	}
	out_relation->relation_flags = flags;

	{
		// What the application actually receives, next to the floor the
		// compositor is told about. Rate limited to one line per second, and
		// HWRX_DIAG_RAW=1 only (OPT-006/OPT-007, 1225-opt3 C3): the fflush
		// alone was a synchronous write from the frame thread every second.
		static uint64_t last_ms;
		uint64_t now_ms = GetTickCount64();
		if (hwrx_diag_raw() && now_ms - last_ms > 1000) {
			last_ms = now_ms;
			fprintf(stderr,
			        "HWAPP head local=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f) floor_y=%.3f ready=%d offset=%.3f ref_y=%.3f vel=(%.2f %.2f %.2f)/(%.1f %.1f %.1f) velbits=%d\n",
			        (double)out_pose_local.position.x, (double)out_pose_local.position.y,
			        (double)out_pose_local.position.z, (double)out_pose_local.orientation.x,
			        (double)out_pose_local.orientation.y, (double)out_pose_local.orientation.z,
			        (double)out_pose_local.orientation.w, (double)hx->floor_y,
			        (int)hx->floor_ready, (double)hx->floor_offset_m, (double)pose.position.y,
			        (double)out_relation->linear_velocity.x, (double)out_relation->linear_velocity.y,
			        (double)out_relation->linear_velocity.z,
			        (double)out_relation->angular_velocity.x * 57.2958,
			        (double)out_relation->angular_velocity.y * 57.2958,
			        (double)out_relation->angular_velocity.z * 57.2958,
			        (int)((out_relation->relation_flags & XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT) != 0));
			fflush(stderr);
		}
	}

	return XRT_SUCCESS;
}

xrt_result_t
huawei_hmd_update_inputs(struct xrt_device *xdev)
{
	struct huawei_hmd *hx = huawei_hmd(xdev);
	bool present = false;
#ifdef _WIN32
	bool vp = false;
	if (huawei_vendor_presence(hx, &vp)) {
		present = vp;
	} else {
		struct xrt_pose p;
		uint32_t res = 0;
		bool valid = false;
		uint32_t flags = 0;
		if (huawei_read_shm6(hx, &p, &res, &valid, NULL, NULL, NULL, NULL, &flags)) {
			// Fallback while the vendor has not reported user-interaction events:
			// the vendor drops CONNECTED while the headset sits on the desk and
			// raises it once it is on a head.
			present = (flags & (HWRX_F_CONNECTED | HWRX_F_POSE_VALID)) != 0;
		}
	}
#endif
	for (uint32_t i = 0; i < xdev->input_count; i++) {
		if (xdev->inputs[i].name == XRT_INPUT_GENERIC_HEAD_DETECT) {
			xdev->inputs[i].value.boolean = present;
		}
	}
	return XRT_SUCCESS;
}
