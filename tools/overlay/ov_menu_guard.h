// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Pure guard helpers for the overlay menu: when no real input device
 *         is reporting fresh state (glasses-only 3DoF without a usable
 *         controller/remote), the menu must neither open nor stay open.
 */
#pragma once

#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "ov_common.h"

/*! menu.require_input_device (default true). Read live from the environment so
 *  hwrx_config.py / hwrx.config.json can turn it off without a rebuild. */
static inline bool
ov_menu_require_input_device(void)
{
	const char *s = getenv("HWRX_MENU_REQUIRE_INPUT");
	if (s == NULL || s[0] == '\0') {
		return true;
	}
	return !(s[0] == '0' || s[0] == 'f' || s[0] == 'F' || s[0] == 'n' || s[0] == 'N');
}

/*! True when the snapshot carries fresh, real input (a tracked hand, a valid
 *  controller/remote report flagged by the driver, or a non-zero button/stick
 *  value). Used only for the open/stay-open guard, never for game input. */
static inline bool
ov_menu_input_present(const struct hwrx_shm_input *in)
{
	if (in == NULL) {
		return false;
	}
	if (in->input_valid) {
		return true;
	}
	if (in->hand_valid[0] || in->hand_valid[1]) {
		return true;
	}
	if (in->trigger[0] || in->trigger[1] || in->grip[0] || in->grip[1]) {
		return true;
	}
	for (int h = 0; h < 2; h++) {
		if (fabsf(in->stick[h][0]) > 0.2f || fabsf(in->stick[h][1]) > 0.2f) {
			return true;
		}
	}
	return false;
}