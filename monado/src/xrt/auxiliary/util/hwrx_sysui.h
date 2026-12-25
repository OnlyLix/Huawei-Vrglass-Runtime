/*
 * hwrx_sysui - the smallest bridge that lets the compositor draw and click a
 * system menu with our own controllers.
 *
 * Why: the calibration menu is drawn by the compositor (it is the only layer
 * that can appear on top of a game), but the compositor only knows the HMD
 * device. The driver does know both controllers, their poses in the same local
 * frame the app sees, and the raw button state, so it publishes them here.
 *
 * Both sides live in monado-service, so this is a plain function call and not
 * a shared memory block: no tearing, no extra copy, no extra process.
 *
 * Pure ASCII on purpose (MSVC C4819).
 */
#pragma once

#include "xrt/xrt_defines.h"

#ifdef __cplusplus
extern "C" {
#endif

/*! Snapshot of everything the menu needs, in the local space of the session. */
struct hwrx_sysui_input
{
	bool head_valid;
	struct xrt_pose head;

	bool hand_valid[2]; //!< 0 = left, 1 = right
	struct xrt_pose hand[2];
	//! True when the hand comes from a fixed-position 3DoF source (CF20) whose
	//! pose orientation is already the aiming direction, not a 6DoF grip frame.
	bool hand_fixed[2];

	bool menu;       //!< menu button, either hand
	bool trigger[2]; //!< trigger, per hand
	bool grip[2];    //!< squeeze, per hand
	//! 6DoF battery percentage; valid is false until the HID field is proven.
	bool battery_valid[2];
	uint8_t battery_level[2];

	//! True when a real controller/remote or test injection is actively
	//! reporting fresh state. Used by the overlay menu guard to ignore stale
	//! or phantom menu bits in glasses-only 3DoF sessions.
	bool input_valid;

	struct xrt_vec2 stick[2]; //!< thumbstick, already deadzoned and scaled

	//! Monotonic frame counter, so the menu can detect a fresh snapshot.
	uint64_t sequence;
};

/*!
 * Fill @p out with the current snapshot. Returns false when no device has ever
 * produced a pose, which is the normal state for the first frames.
 */
bool
hwrx_sysui_input_get(struct hwrx_sysui_input *out);

/*!
 * Last head pose in the session's local space, exactly what the app sees.
 */
bool
hwrx_sysui_head(struct xrt_pose *out);

/*!
 * Re-anchor the session so that the head's current heading becomes forward.
 * Pitch and roll of the new reference come from the IMU, never from where the
 * user happened to look: a calibration must not tilt the horizon.
 */
void
hwrx_sysui_recenter_heading(void);

/*!
 * Monotonic counter, bumped on EVERY re-anchor of the session (menu heading
 * calibration, Ctrl+Alt+R, the automatic startup recenter). The OpenXR session
 * polls it and pushes XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING each
 * time it changes, which the spec requires for every recenter, not just the
 * first one.
 */
uint32_t
hwrx_sysui_recenter_generation(void);

/*!
 * Per-hand grip correction, applied on top of the vendor pose. The menu writes
 * it, the driver adds it, so the change is visible immediately.
 */
void
hwrx_sysui_set_hand_offset(int hand, struct xrt_vec3 offset);

/*! Current grip correction for one hand. */
struct xrt_vec3
hwrx_sysui_get_hand_offset(int hand);

#ifdef __cplusplus
}
#endif

