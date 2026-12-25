// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief CF20 BLE notification decoder and orientation helpers (pure C).
 *
 * Protocol facts derived from AntennaBaobao/CF20-Controller (MIT):
 *   service 622f5b2a-60da-4484-929a-69e3a9140258
 *   notify  ffb4a651-c224-420b-a134-13d3aba313fb
 *   20-byte notification, packet[0] & 0xC0 == 0xC0, low 6 bits buttons,
 *   bytes 1..8 four big-endian int16 (w,x,y,z), |q| >= 16384 to be valid,
 *   bytes 15/16 touchpad x/y, bytes 17..19 unknown.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CF20_PKT_LEN 20
#define CF20_UUID_SERVICE "622f5b2a-60da-4484-929a-69e3a9140258"
#define CF20_UUID_NOTIFY "ffb4a651-c224-420b-a134-13d3aba313fb"

#define CF20_BTN_TRIGGER 0x01u
#define CF20_BTN_PAD 0x02u
#define CF20_BTN_VOL_DOWN 0x04u
#define CF20_BTN_VOL_UP 0x08u
#define CF20_BTN_HOME 0x10u
#define CF20_BTN_BACK 0x20u

typedef struct cf20_report
{
	uint8_t buttons;
	int quat_valid;
	//! Normalized attitude in CF20 axes (w, x, y, z).
	float q_wxyz[4];
	int touching;
	//! Raw touchpad bytes (0..255 each) for diagnostics.
	uint8_t touch_raw[2];
	//! Normalized touchpad axes (-1..1), before deadzone.
	float pad[2];
} cf20_report;

//! Decode one notification. Returns 1 on a valid packet, 0 when it must be ignored.
int
cf20_decode(const uint8_t *packet, int len, cf20_report *out);

//! origin^-1 * attitude, both in (w,x,y,z) order.
void
cf20_relative_wxyz(const float attitude[4], const float origin[4], float out[4]);

//! CF20 (forward,right,down) -> OpenXR (right,up,back): (w,x,y,z)->(w,y,-z,-x).
//! out is in OpenXR xyzw order (x, y, z, w).
void
cf20_steam_axes_xyzw(const float q_wxyz[4], float out_xyzw[4]);

//! Touchpad normalization + radial deadzone. raw_x/raw_y are the two raw bytes.
//! Returns 1 when touching and outside the deadzone.
int
cf20_touch_axes(uint8_t raw_x, uint8_t raw_y, float deadzone, float out_xy[2]);

#ifdef __cplusplus
}
#endif