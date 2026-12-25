// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
// Offline unit tests for the CF20 packet decoder. No BLE hardware required.
#include "cf20_proto.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(cond)                                                                                  \
	do {                                                                                         \
		if (!(cond)) {                                                                       \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);               \
			g_fail++;                                                                     \
		}                                                                                    \
	} while (0)
#define NEAR(a, b) (fabsf((a) - (b)) < 1e-3f)

static void
put_be16(uint8_t *p, int16_t v)
{
	uint16_t u = (uint16_t)v;
	p[0] = (uint8_t)(u >> 8);
	p[1] = (uint8_t)(u & 0xFF);
}

static void
make_pkt(uint8_t out[20], uint8_t b0, int16_t w, int16_t x, int16_t y, int16_t z, uint8_t tx, uint8_t ty)
{
	memset(out, 0, 20);
	out[0] = b0;
	put_be16(out + 1, w);
	put_be16(out + 3, x);
	put_be16(out + 5, y);
	put_be16(out + 7, z);
	out[15] = tx;
	out[16] = ty;
}

int
main(void)
{
	uint8_t pkt[20];
	cf20_report r;

	// Identity quaternion in Q14 scale, trigger + back buttons.
	make_pkt(pkt, 0xC0 | CF20_BTN_TRIGGER | CF20_BTN_BACK, 16384, 0, 0, 0, 0, 0);
	CHECK(cf20_decode(pkt, 20, &r) == 1);
	CHECK(r.buttons == (CF20_BTN_TRIGGER | CF20_BTN_BACK));
	CHECK(r.quat_valid == 1);
	CHECK(NEAR(r.q_wxyz[0], 1.0f) && NEAR(r.q_wxyz[1], 0.0f) && NEAR(r.q_wxyz[2], 0.0f) &&
	      NEAR(r.q_wxyz[3], 0.0f));
	CHECK(r.touching == 0);
	CHECK(r.pad[0] == 0.0f && r.pad[1] == 0.0f);

	// Wrong length / header are ignored.
	CHECK(cf20_decode(pkt, 19, &r) == 0);
	make_pkt(pkt, 0x01, 16384, 0, 0, 0, 0, 0);
	CHECK(cf20_decode(pkt, 20, &r) == 0);

	// Short vector -> quaternion invalid, other fields still parsed.
	make_pkt(pkt, 0xC0 | CF20_BTN_PAD, 100, 0, 0, 0, 132, 138);
	CHECK(cf20_decode(pkt, 20, &r) == 1);
	CHECK(r.quat_valid == 0);
	CHECK(r.buttons == CF20_BTN_PAD);
	CHECK(r.touching == 1);

	// Touch center -> axes near zero, inside deadzone.
	float xy[2];
	CHECK(cf20_touch_axes(132, 138, 0.15f, xy) == 0);
	CHECK(NEAR(xy[0], 0.0f) && NEAR(xy[1], 0.0f));
	// Full right / up -> 1 / 1.
	CHECK(cf20_touch_axes(254, 32, 0.15f, xy) == 1);
	CHECK(NEAR(xy[0], 1.0f) && NEAR(xy[1], 1.0f));
	// Raw zero means not touching.
	CHECK(cf20_touch_axes(0, 0, 0.15f, xy) == 0);

	// Relative rotation: origin rotated +90 deg about Z (raw axes), attitude
	// identity -> relative is -90 deg about Z.
	{
		float origin[4] = {0.70710678f, 0.0f, 0.0f, 0.70710678f};
		float att[4] = {1.0f, 0.0f, 0.0f, 0.0f};
		float rel[4];
		cf20_relative_wxyz(att, origin, rel);
		CHECK(NEAR(rel[0], 0.70710678f));
		CHECK(NEAR(rel[3], -0.70710678f));
		CHECK(NEAR(rel[1], 0.0f) && NEAR(rel[2], 0.0f));
	}
	// Same origin/attitude -> identity.
	{
		float q[4] = {0.5f, 0.5f, 0.5f, 0.5f};
		float rel[4];
		cf20_relative_wxyz(q, q, rel);
		CHECK(NEAR(fabsf(rel[0]), 1.0f) && NEAR(rel[1], 0.0f) && NEAR(rel[2], 0.0f) &&
		      NEAR(rel[3], 0.0f));
	}
	// Axis conversion: raw (w,x,y,z) -> xyzw = (y, -z, -x, w).
	{
		float raw[4] = {0.1f, 0.2f, 0.3f, 0.4f};
		float out[4];
		cf20_steam_axes_xyzw(raw, out);
		CHECK(NEAR(out[0], 0.3f) && NEAR(out[1], -0.4f) && NEAR(out[2], -0.2f) && NEAR(out[3], 0.1f));
	}

	if (g_fail == 0) {
		printf("cf20 proto tests: ALL PASS\n");
		return 0;
	}
	printf("cf20 proto tests: %d FAILED\n", g_fail);
	return 1;
}