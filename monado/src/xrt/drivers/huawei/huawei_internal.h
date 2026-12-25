// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Internal declarations shared by the Huawei driver modules.
 * @ingroup drv_huawei
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "xrt/xrt_device.h"
#include "xrt/xrt_defines.h"
#include "util/u_logging.h"

#include "hwrx_shm.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

//! Pose shared memory written by posehost.exe.
#define HW_SHM6_NAME HWRX_SHM_NAME
#define HW_SHM6_SIZE HWRX_SHM_SIZE
#define HW_SHM6_MAGIC HWRX_SHM_MAGIC

//! Legacy 3DoF pose shared memory written by imu_pub.py, layout described below.
#define HW_SHM_NAME "Local\\MiniXR_Pose"
#define HW_SHM_SIZE 16
#define HW_SHM_READ 0x0004 //!< FILE_MAP_READ

/*
 *
 * Panel parameters, taken from the mini_xr bring-up calibration.
 *
 * In the eyes of Windows the Huawei panel is one 3200x1600 landscape
 * display, but physically each half is mounted rotated: the left half is
 * rotated 90 degrees counter-clockwise and the right half 90 degrees
 * clockwise. Each eye sees a 1600x1600 area; xrt_view.rot lets the
 * compositor apply the rotation in the distortion pass. Shared by the HMD
 * core (huawei_hmd.c) and the view module (huawei_hmd_view.c).
 *
 */

#define HW_PANEL_W 3200
#define HW_PANEL_H 1600
#define HW_EYE_W 1600
#define HW_EYE_H 1600

//! Interpupillary distance, 63 mm.
#define HW_IPD_M 0.063f

//! Half angle per eye, 45 degrees (90 degree horizontal and vertical FOV).
#define HW_FOV_HALF 0.78539816339f

//! Panel refresh rate, 90 Hz.
#define HW_REFRESH_HZ 90


//! Degrees to radians.
#define HW_DEG2RAD 0.01745329252f

/*
 *
 * Structs.
 *
 */

/*!
 * A Huawei VR Glass HMD device.
 *
 * @implements xrt_device
 */
struct huawei_hmd
{
	struct xrt_device base;

	struct xrt_pose pose;

#ifdef _WIN32
	//! Read only mapping of the 6DoF pose shared memory.
	HANDLE shm6_map;
	volatile char *shm6_view;
	uint64_t shm6_last_try_ms;
	//! Read only mapping of the legacy 3DoF pose shared memory.
	HANDLE shm_map;
	volatile char *shm_view;
	bool shm_tried;
	//! Tick of the last attach attempt, retried once per second while missing.
	uint64_t shm_last_try_ms;
	//! Last orientation handed out, used to keep the quaternion sign continuous.
	struct xrt_quat last_q;
	bool last_q_valid;
	//! Reference pose captured by the last recenter, poses are reported relative.
	struct xrt_quat base_q;
	struct xrt_vec3 base_p;
	//! Keep the vendor world origin (floor) instead of re-basing to the first
	//! sample. Yaw still comes from base_q, only the translation reference is
	//! dropped, so y stays the eye height above the vendor floor.
	bool origin_from_vendor;
	//! Eye height of the wearer, from hwrx.floor.txt (height_cm). Zero disables
	//! the automatic floor estimate and y is then reported relative to 0.
	float eye_height_m;
	//! Vendor-frame y of the floor, measured once per session: median vendor eye
	//! height minus the known eye height. The vendor re-anchors its world on
	//! every power-up, so this cannot be a stored constant.
	float floor_y;
	bool floor_ready;
	//! Manual correction on top of the computed floor, from hwrx.floor.txt.
	float floor_offset_m;
	bool base_valid;
	//! True during the startup pose warm-up: do not pin the first reference yet.
	bool warmup;
	//! Set from the recenter hotkey thread, consumed by the pose getter.
	volatile LONG recenter_req;
	//! Axis signs applied to the vendor position, from HUAWEI_POSE_AXIS.
	float axis[3];
	//! Offset subtracted from the vendor position, from HUAWEI_POSE_OFFSET.
	float pos_offset[3];
	//! Optics taken from the vendor when the host forwards them, otherwise the
	//! built in constants: IPD in metres, half angle per eye, panel refresh.
	float ipd_m;
	float fov_half[2];
	//! Official display component raw projection tangents, per eye.
	float proj_l[4];
	float proj_r[4];
	bool proj_valid;
	//! Official eye placement (3x4 row-major, head space); X still follows the
	//! runtime IPD selection, Y/Z come from the vendor values.
	float eye_to_head_l[12];
	float eye_to_head_r[12];
	bool eye_to_head_valid;
	float refresh_hz;
	//! Environment overrides (HUAWEI_FOV_L/R) win over the vendor values.
	bool fov_from_env[2];
	//! Convert the vendor X=forward/Y=up/Z=right frame into OpenXR's -Z forward.
	bool vendor_frame;
	//! Last raw vendor sample position, so controllers can reject far-away samples.
	bool raw_valid;
	struct xrt_vec3 raw_p;
	//! True when the last sample carried vendor linear/angular velocity.
	bool vendor_vel_valid;
	//! Vendor velocities, already in our local frame.
	struct xrt_vec3 vendor_vel;
	struct xrt_vec3 vendor_angvel;
	//! Fixed rotation applied in world space, from HUAWEI_POSE_QFIX.
	struct xrt_quat qfix;
	//! P5-3: vendor device properties already applied to base.str/base.serial.
	bool vendor_props_applied;
	//! P0-1: glasses-only 3DoF pose reader (orientation only), NULL when not created.
	struct huawei_dof3 *dof3;
#endif

	enum u_logging_level log_level;
};

//! Downcast helper shared by the HMD modules (core/pose/ref/view).
static inline struct huawei_hmd *
huawei_hmd(struct xrt_device *xdev)
{
	return (struct huawei_hmd *)xdev;
}

//! The active HMD, used by the controllers and the HMD modules to share its reference pose.
extern struct huawei_hmd *g_huawei_hmd;

/*
 *
 * Logging.
 *
 */

#define HMD_TRACE(hmd, ...) U_LOG_XDEV_IFL_T(&hmd->base, hmd->log_level, __VA_ARGS__)
#define HMD_DEBUG(hmd, ...) U_LOG_XDEV_IFL_D(&hmd->base, hmd->log_level, __VA_ARGS__)
#define HMD_INFO(hmd, ...) U_LOG_XDEV_IFL_I(&hmd->base, hmd->log_level, __VA_ARGS__)
#define HMD_ERROR(hmd, ...) U_LOG_XDEV_IFL_E(&hmd->base, hmd->log_level, __VA_ARGS__)

enum u_logging_level huawei_log_level(void);

struct huawei_dof3;

/*!
 * Heading calibration quaternion, applied last to head and hands.
 */
extern struct xrt_quat g_yaw_fix;
extern struct xrt_pose g_last_head;
extern bool g_last_head_valid;

/*!
 * Reference position helper, implemented in huawei_hmd_ref.c and used by the
 * pose reader in huawei_shm.c.
 */
void
hw_ref_p(struct huawei_hmd *hx, struct xrt_vec3 *out);

/*!
 * "Temporary probe" master switch, implemented in huawei_shm.c.
 *
 * Returns 1 only when HWRX_DIAG_RAW=1. Every always-on debug probe in the
 * driver should be guarded by this, so a normal run produces no per-second
 * stderr traffic and no growing log (see OPT-006 in the project doc).
 */
int
hwrx_diag_raw(void);

/*
 *
 * Internal module entry points.
 *
 */

/*! Pose pipeline, implemented in huawei_hmd_pose.c. */
xrt_result_t
huawei_hmd_get_tracked_pose(struct xrt_device *xdev,
                            enum xrt_input_name name,
                            int64_t at_timestamp_ns,
                            struct xrt_space_relation *out_relation);
xrt_result_t
huawei_hmd_update_inputs(struct xrt_device *xdev);

/*! Display optics and view poses, implemented in huawei_hmd_view.c. */
int
huawei_read_display(struct huawei_hmd *hx);
xrt_result_t
huawei_hmd_get_view_poses(struct xrt_device *xdev,
                          const struct xrt_vec3 *default_eye_relation,
                          int64_t at_timestamp_ns,
                          enum xrt_view_type view_type,
                          uint32_t view_count,
                          struct xrt_space_relation *out_head_relation,
                          struct xrt_fov *out_fovs,
                          struct xrt_pose *out_poses);
/*! Centroid of the two vendor eye origins in head space. The OpenXR VIEW space
 * (and the head pose) is this point, so the eye poses are expressed relative to it.
 * Returns false when no vendor eye-to-head data has been read yet. */
bool
huawei_eye_centroid(const struct huawei_hmd *hx, struct xrt_vec3 *out);
