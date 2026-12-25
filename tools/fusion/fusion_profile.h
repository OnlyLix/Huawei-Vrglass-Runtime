// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Device profile: the data layer that sits between a backend and the
 *        shared-memory contract.
 *
 * A profile maps physical button bits / axes / IMU axes of one device model
 * onto logical OpenXR-style actions, assigns the device role (left/right/...),
 * and carries default fixed position offset + deadzone.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../../monado/src/xrt/auxiliary/util/hwrx_ext_shm.h"

struct device_profile
{
	std::string name = "cf20-default";
	std::string source_name = "cf20_ble";
	uint32_t source = HWREXT_SOURCE_CF20_BLE;
	uint32_t role = HWREXT_ROLE_RIGHT;
	uint32_t caps = HWREXT_CAP_BUTTONS | HWREXT_CAP_ORIENTATION;

	//! Advertised BLE names the CF20 backend matches (case-insensitive prefix).
	std::vector<std::string> match_names;

	//! Default fixed offset relative to head: right, up, forward (metres).
	float offset[3] = {HWREXT_DEFAULT_OFF_RIGHT, HWREXT_DEFAULT_OFF_UP,
	                   HWREXT_DEFAULT_OFF_FORWARD};
	float deadzone = HWREXT_DEFAULT_DEADZONE;

	//! Physical bit index 0..31 -> logical action name
	//! ("trigger", "grip", "primary", "secondary", "stick_click", "menu",
	//!  "system", "recenter", "none").
	std::string button_action[32];

	//! Touchpad/stick axes shaping.
	bool invert_x = false;
	bool invert_y = false;
	bool swap_xy = false;

	//! IMU axis remap: output[i] = imu_sign[i] * input[imu_order[i]].
	int imu_order[4] = {0, 1, 2, 3};
	float imu_sign[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

//! Built-in CF20 defaults, used when no profile file is found or parsing fails.
device_profile
profile_default_cf20(void);

//! Load one JSON profile. Returns false and fills err on failure.
bool
profile_load_file(const std::string &path, device_profile *out, std::string *err);

//! List *.json profile files in dir, sorted by filename (full paths).
std::vector<std::string>
profile_list(const std::string &dir);

//! Map a physical button bitmask through the profile into logical input bits.
//! Sets *want_recenter on a rising edge of a bit mapped to "recenter".
uint32_t
profile_map_buttons(const device_profile &pf,
                    uint32_t phys_buttons,
                    uint32_t *prev_phys,
                    bool *want_recenter);

//! Apply axes profile (swap / invert) + radial deadzone to normalized pad.
void
profile_map_axes(const device_profile &pf, float dz, bool touching, const float in[2], float out[2]);

//! Apply IMU axis remap to an xyzw quaternion and normalize.
void
profile_map_quat(const device_profile &pf, const float in[4], float out[4]);