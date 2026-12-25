// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
#include "cf20_proto.h"

#include <math.h>
#include <string.h>

static float
clampf(float v, float lo, float hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

static int16_t
be16(const uint8_t *p)
{
	return (int16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

int
cf20_decode(const uint8_t *packet, int len, cf20_report *out)
{
	if (packet == NULL || out == NULL || len != CF20_PKT_LEN) {
		return 0;
	}
	if ((packet[0] & 0xC0u) != 0xC0u) {
		return 0;
	}
	memset(out, 0, sizeof(*out));
	out->buttons = (uint8_t)(packet[0] & 63u);

	float w = (float)be16(packet + 1);
	float x = (float)be16(packet + 3);
	float y = (float)be16(packet + 5);
	float z = (float)be16(packet + 7);
	float l = sqrtf(w * w + x * x + y * y + z * z);
	if (l >= 16384.0f) {
		out->quat_valid = 1;
		out->q_wxyz[0] = w / l;
		out->q_wxyz[1] = x / l;
		out->q_wxyz[2] = y / l;
		out->q_wxyz[3] = z / l;
	} else {
		out->q_wxyz[0] = 1.0f;
		out->q_wxyz[1] = 0.0f;
		out->q_wxyz[2] = 0.0f;
		out->q_wxyz[3] = 0.0f;
	}

	out->touch_raw[0] = packet[15];
	out->touch_raw[1] = packet[16];
	out->touching = (packet[15] != 0 || packet[16] != 0);
	if (out->touching) {
		out->pad[0] = clampf(((float)packet[15] - 132.0f) / 122.0f, -1.0f, 1.0f);
		out->pad[1] = clampf((138.5f - (float)packet[16]) / 106.5f, -1.0f, 1.0f);
	}
	return 1;
}

void
cf20_relative_wxyz(const float attitude[4], const float origin[4], float out[4])
{
	// conj(origin) * attitude.
	float w = origin[0], x = -origin[1], y = -origin[2], z = -origin[3];
	float a = attitude[0], b = attitude[1], c = attitude[2], d = attitude[3];
	out[0] = w * a - x * b - y * c - z * d;
	out[1] = w * b + x * a + y * d - z * c;
	out[2] = w * c - x * d + y * a + z * b;
	out[3] = w * d + x * c - y * b + z * a;
	float l = sqrtf(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
	if (l > 1e-6f) {
		out[0] /= l;
		out[1] /= l;
		out[2] /= l;
		out[3] /= l;
	} else {
		out[0] = 1.0f;
		out[1] = out[2] = out[3] = 0.0f;
	}
}

void
cf20_steam_axes_xyzw(const float q_wxyz[4], float out_xyzw[4])
{
	// (w, x, y, z) -> (w, y, -z, -x), stored as x, y, z, w.
	out_xyzw[0] = q_wxyz[2];
	out_xyzw[1] = -q_wxyz[3];
	out_xyzw[2] = -q_wxyz[1];
	out_xyzw[3] = q_wxyz[0];
}

int
cf20_touch_axes(uint8_t raw_x, uint8_t raw_y, float deadzone, float out_xy[2])
{
	out_xy[0] = 0.0f;
	out_xy[1] = 0.0f;
	if (raw_x == 0 && raw_y == 0) {
		return 0;
	}
	float x = clampf(((float)raw_x - 132.0f) / 122.0f, -1.0f, 1.0f);
	float y = clampf((138.5f - (float)raw_y) / 106.5f, -1.0f, 1.0f);
	float r = sqrtf(x * x + y * y);
	if (deadzone < 0.0f) {
		deadzone = 0.0f;
	}
	if (deadzone > 0.9f) {
		deadzone = 0.9f;
	}
	if (r <= deadzone) {
		return 0;
	}
	// Radial rescale so full deflection still reaches 1.0.
	float k = (r - deadzone) / (r * (1.0f - deadzone));
	out_xy[0] = clampf(x * k, -1.0f, 1.0f);
	out_xy[1] = clampf(y * k, -1.0f, 1.0f);
	return 1;
}