// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Interface to the Huawei VR Glass driver.
 * @ingroup drv_huawei
 */

#pragma once

#include <stdbool.h>

#include "xrt/xrt_compiler.h"
#include "xrt/xrt_defines.h"

#include "util/u_logging.h"


#ifdef __cplusplus
extern "C" {
#endif


/*!
 * @defgroup drv_huawei Huawei VR Glass driver
 * @ingroup drv
 *
 * @brief Driver for the Huawei VR Glass with the 6DoF tracking kit.
 *
 * The panel is a single 3200x1600 display driven as two 1600x1600 views,
 * with the left panel rotated 90 degrees counter-clockwise and the right
 * panel 90 degrees clockwise. Head orientation comes from the shared memory
 * pose bridge (see imu_pub.py), which owns Hmd.dll in a separate process.
 */

/*!
 * Return the logging level that we want for the huawei related code.
 *
 * @ingroup drv_huawei
 */
enum u_logging_level
huawei_log_level(void);

/*!
 * Create a auto prober for Huawei devices.
 *
 * @ingroup drv_huawei
 */
struct xrt_auto_prober *
huawei_create_auto_prober(void);

/*!
 * Create the Huawei VR Glass HMD device.
 *
 * @ingroup drv_huawei
 */
struct xrt_device *
huawei_hmd_create(void);

/*!
 * Create one of the two Huawei VR Glass 6DoF kit controllers.
 *
 * @param left  true for the left controller, false for the right one.
 *
 * @ingroup drv_huawei
 * @todo This should be a real prober on the HID interface, but for now the
 * prober creates these two devices only when the kit HID device is present.
 */
struct xrt_device *
huawei_ctrl_create(bool left);

/*!
 * Return true when the 6DoF kit HID interface is plugged in.
 *
 * @ingroup drv_huawei
 */
bool
huawei_ctrl_kit_present(void);

/*!
 * Return true when the optional external handheld helper is enabled for this
 * session (CF20 BLE, 3DoF fixed position). Enables creating the controller
 * devices even while the 6DoF kit is absent; the kit still wins when present.
 *
 * @ingroup drv_huawei
 */
bool
huawei_cf20_enabled(void);

/*!
 * Live check whether the 6DoF kit HID interface (VID 12D1 / PID 3A09) is
 * currently plugged in. Compared to huawei_ctrl_kit_present() this notices a
 * hot unplug / replug (cached for 1 s). The driver uses it as the mode switch:
 * kit connected -> 6DoF, kit absent -> glasses-only 3DoF.
 *
 * @ingroup drv_huawei
 */
bool
huawei_kit_connected(void);

/*!
 * Master switch for the temporary driver probes (implemented in huawei_shm.c).
 * Returns 1 only when HWRX_DIAG_RAW=1. Declared here as well because
 * huawei_ctrl.c calls it without pulling in huawei_internal.h.
 *
 * @ingroup drv_huawei
 */
int
hwrx_diag_raw(void);

/*!
 * True when the 6DoF kit is connected AND its controllers are awake (fresh
 * valid pose within the last few seconds). Used instead of
 * huawei_kit_connected() wherever the CF20 3DoF fallback is decided, so a
 * plugged kit with sleeping controllers does not block the CF20 handheld.
 *
 * @ingroup drv_huawei
 */
bool
huawei_kit_controllers_active(void);

/*!
 * Convert a raw vendor pose (the same coordinates the pose bridge publishes for
 * the head) into the local space the HMD driver reports, so a controller pose
 * and the head pose share one origin and one orientation. Returns false while
 * the HMD has no reference pose yet.
 *
 * @param vendor_pos   x, y, z in vendor world coordinates
 * @param vendor_quat  x, y, z, w in vendor world coordinates
 * @param out_pose     pose in the runtime's local space
 *
 * @ingroup drv_huawei
 */
bool
huawei_hmd_vendor_to_local(const float vendor_pos[3], const float vendor_quat[4],
                           struct xrt_pose *out_pose);

/*!
 * Rotate a raw vendor direction (velocity, angular velocity) into the local
 * space the HMD driver reports. Same frame change and recenter rotation as
 * huawei_hmd_vendor_to_local, without the translation.
 *
 * @param vendor_vec  x, y, z in vendor world coordinates
 * @param out_vec     the same direction in the runtime's local space
 *
 * @ingroup drv_huawei
 */
bool
huawei_hmd_vendor_vec_to_local(const float vendor_vec[3], struct xrt_vec3 *out_vec);

/*!
 * Poll the head pose channel once.
 *
 * Consumers that need the shared reference frame (the controllers) call this so
 * the frame gets latched even when no application is querying the head.
 *
 * @ingroup drv_huawei
 */
void
huawei_hmd_poll_head(void);

/*!
 * Raw vendor-space head position, used to sanity check controller samples.
 *
 * @ingroup drv_huawei
 */
bool
huawei_hmd_raw_head(float out_pos[3]);

/*!
 * Same raw head sample expressed in the vendor frame the controller slots are
 * published in (undoes the internal frame rotation / axis scale), so the
 * head-to-controller distance check compares like with like.
 *
 * @ingroup drv_huawei
 */
bool
huawei_hmd_raw_head_vendor(float out_pos[3]);


#ifdef __cplusplus
}
#endif
