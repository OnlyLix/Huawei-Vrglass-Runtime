// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
// Offline tests for profile loading / mapping (no BLE, no runtime needed).
#include <winrt/base.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "fusion_profile.h"

static int g_fail = 0;

static void
check(bool ok, const char *what)
{
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", what);
		g_fail++;
	} else {
		printf("ok: %s\n", what);
	}
}

int
main(void)
{
	try {
		winrt::init_apartment(winrt::apartment_type::multi_threaded);
	} catch (...) {
	}

	device_profile pf = profile_default_cf20();
	check(pf.source == HWREXT_SOURCE_CF20_BLE, "default source cf20_ble");
	check(pf.role == HWREXT_ROLE_RIGHT, "default role right");
	check(fabsf(pf.offset[0] - 0.16f) < 1e-4f && fabsf(pf.offset[1] + 0.15f) < 1e-4f &&
	          fabsf(pf.offset[2] - 0.35f) < 1e-4f,
	      "default offset 0.16/-0.15/0.35");
	check(fabsf(pf.deadzone - 0.15f) < 1e-4f, "default deadzone 0.15");

	device_profile loaded;
	std::string err;
	bool ok = profile_load_file("profiles\\cf20-default.json", &loaded, &err);
	check(ok, "load profiles\\cf20-default.json");
	if (!ok) {
		fprintf(stderr, "  err=%s\n", err.c_str());
		pf = profile_default_cf20();
	} else {
		pf = loaded;
	}
	check(pf.name == "cf20-default", "profile name");
	check(pf.source == HWREXT_SOURCE_CF20_BLE, "profile source parsed");
	check(pf.role == HWREXT_ROLE_RIGHT, "profile role parsed");
	check(pf.match_names.size() == 4, "profile match names count");
	check((pf.caps & HWREXT_CAP_BUTTONS) && (pf.caps & HWREXT_CAP_ORIENTATION) &&
	          !(pf.caps & HWREXT_CAP_POSITION),
	      "profile capabilities buttons+orientation only");

	uint32_t prev = 0;
	bool rec = false;
	uint32_t logical = profile_map_buttons(pf, 0x01u, &prev, &rec);
	check(logical == HWREXT_LBTN_TRIGGER, "bit0 -> trigger");
	logical = profile_map_buttons(pf, 0x20u, &prev, &rec);
	check(logical == HWREXT_LBTN_MENU, "bit5 -> menu");
	logical = profile_map_buttons(pf, 0x10u, &prev, &rec);
	check(logical == HWREXT_LBTN_SYSTEM, "bit4 -> system");
	logical = profile_map_buttons(pf, 0x04u, &prev, &rec);
	check(logical == HWREXT_LBTN_GRIP, "bit2 -> grip");
	logical = profile_map_buttons(pf, 0x02u, &prev, &rec);
	check(logical == HWREXT_LBTN_STICK_CLICK, "bit1 -> stick_click");

	prev = 0;
	rec = false;
	logical = profile_map_buttons(pf, 0x08u, &prev, &rec);
	check(logical == 0 && rec, "bit3 recenter rising edge consumed, no logical bit");
	rec = false;
	logical = profile_map_buttons(pf, 0x08u, &prev, &rec);
	check(logical == 0 && !rec, "bit3 recenter held is not a new edge");
	profile_map_buttons(pf, 0x00u, &prev, &rec);
	rec = false;
	profile_map_buttons(pf, 0x08u, &prev, &rec);
	check(rec, "bit3 recenter second press is a new edge");

	float pad[2] = {0.5f, 0.0f};
	float out[2] = {9, 9};
	device_profile shaped = pf;
	shaped.invert_x = true;
	profile_map_axes(shaped, 0.0f, true, pad, out);
	check(fabsf(out[0] + 0.5f) < 1e-5f && fabsf(out[1]) < 1e-5f, "axis invert_x");
	profile_map_axes(pf, 0.15f, true, pad, out);
	check(out[0] > 0.0f && out[0] < 0.5f, "radial deadzone rescales");
	profile_map_axes(pf, 0.15f, false, pad, out);
	check(out[0] == 0.0f && out[1] == 0.0f, "not touching -> zero axes");

	float qin[4] = {0.1f, 0.2f, 0.3f, 0.9f};
	float qout[4] = {0, 0, 0, 0};
	profile_map_quat(pf, qin, qout);
	float n = sqrtf(qin[0] * qin[0] + qin[1] * qin[1] + qin[2] * qin[2] + qin[3] * qin[3]);
	check(fabsf(qout[1] - qin[1] / n) < 1e-5f && fabsf(qout[3] - qin[3] / n) < 1e-5f,
	      "identity imu map + normalize");
	device_profile swapped = pf;
	swapped.imu_order[0] = 1;
	swapped.imu_order[1] = 0;
	swapped.imu_sign[0] = -1.0f;
	profile_map_quat(swapped, qin, qout);
	check(fabsf(qout[0] + qin[1] / n) < 1e-5f && fabsf(qout[1] - qin[0] / n) < 1e-5f,
	      "imu order/sign remap");

	device_profile xp;
	err.clear();
	ok = profile_load_file("profiles\\xinput-default.json", &xp, &err);
	check(ok, "load profiles\\xinput-default.json");
	if (ok) {
		check(xp.name == "xinput-default", "xinput profile name");
		check(xp.source == HWREXT_SOURCE_XINPUT, "xinput profile source parsed");
		check(xp.role == HWREXT_ROLE_RIGHT, "xinput profile role right");
		check((xp.caps & HWREXT_CAP_BUTTONS) && !(xp.caps & HWREXT_CAP_ORIENTATION) &&
		          !(xp.caps & HWREXT_CAP_POSITION),
		      "xinput profile buttons-only capabilities");
		uint32_t xp_prev = 0;
		bool xp_rec = false;
		check(profile_map_buttons(xp, 1u << 0, &xp_prev, &xp_rec) == HWREXT_LBTN_TRIGGER, "xinput A -> trigger");
		check(profile_map_buttons(xp, 1u << 2, &xp_prev, &xp_rec) == HWREXT_LBTN_PRIMARY, "xinput X -> primary");
		check(profile_map_buttons(xp, 1u << 6, &xp_prev, &xp_rec) == HWREXT_LBTN_MENU, "xinput Back -> menu");
		check(profile_map_buttons(xp, 1u << 7, &xp_prev, &xp_rec) == HWREXT_LBTN_SYSTEM, "xinput Start -> system");
		check(profile_map_buttons(xp, 1u << 14, &xp_prev, &xp_rec) == HWREXT_LBTN_TRIGGER, "xinput LT -> trigger");
	}

	try {
		winrt::uninit_apartment();
	} catch (...) {
	}
	printf(g_fail == 0 ? "fusion profile tests: ALL PASS\n" : "fusion profile tests: %d FAIL\n", g_fail);
	return g_fail == 0 ? 0 : 1;
}