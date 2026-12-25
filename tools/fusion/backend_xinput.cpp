// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief XInput gamepad backend (standard Xbox-compatible controllers).
 *
 * Fixed-position 3DoF handheld: buttons/triggers/stick only, no orientation
 * (caps = buttons). Button bits are physical indices mapped by
 * profiles/xinput-default.json:
 *   0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 Back, 7 Start, 8 LStick, 9 RStick,
 *   10 DPadUp, 11 DPadDown, 12 DPadLeft, 13 DPadRight, 14 LT, 15 RT.
 * The right thumb stick is published as the 2-axis pad; triggers as raw trigger.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "fusion_backend.h"

namespace {

typedef DWORD(WINAPI *PFN_XInputGetState)(DWORD, XINPUT_STATE *);

bool
bit_set(WORD w, WORD mask)
{
	return (w & mask) != 0;
}

class xinput_backend : public fusion_backend
{
public:
	const char *
	name() const override
	{
		return "xinput";
	}

	uint32_t
	source() const override
	{
		return HWREXT_SOURCE_XINPUT;
	}

	void
	run(const std::atomic<bool> &stop,
	    const std::function<void(const ext_raw_report &)> &publish) override
	{
		PFN_XInputGetState get_state = nullptr;
		const char *dlls[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
		for (const char *dll : dlls) {
			HMODULE mod = LoadLibraryA(dll);
			if (mod != nullptr) {
				get_state = (PFN_XInputGetState)(void *)GetProcAddress(mod, "XInputGetState");
				if (get_state != nullptr) {
					fprintf(stderr, "fusion: xinput backend using %s\n", dll);
					fflush(stderr);
					break;
				}
				FreeLibrary(mod);
			}
		}
		if (get_state == nullptr) {
			fprintf(stderr, "fusion: xinput backend unavailable (no XInput DLL)\n");
			fflush(stderr);
			return;
		}

		int last_idx = -1;
		bool logged_wait = false;
		while (!stop.load()) {
			int found = -1;
			XINPUT_STATE st{};
			for (DWORD i = 0; i < XUSER_MAX_COUNT; i++) {
				XINPUT_STATE cur{};
				if (get_state(i, &cur) == ERROR_SUCCESS) {
					found = (int)i;
					st = cur;
					break;
				}
			}
			if (found < 0) {
				if (last_idx >= 0) {
					ext_raw_report raw;
					raw.connected = false;
					raw.source = HWREXT_SOURCE_XINPUT;
					raw.id = "xinput" + std::to_string(last_idx);
					raw.name = "XInput Controller #" + std::to_string(last_idx);
					publish(raw);
					last_idx = -1;
					logged_wait = false;
				} else if (!logged_wait) {
					logged_wait = true;
					fprintf(stderr, "fusion: xinput no controller connected, waiting\n");
					fflush(stderr);
				}
				Sleep(150);
				continue;
			}
			logged_wait = false;
			if (last_idx >= 0 && last_idx != found) {
				ext_raw_report off;
				off.connected = false;
				off.source = HWREXT_SOURCE_XINPUT;
				off.id = "xinput" + std::to_string(last_idx);
				off.name = "XInput Controller #" + std::to_string(last_idx);
				publish(off);
			}
			if (last_idx != found) {
				fprintf(stderr, "fusion: xinput controller #%d connected\n", found);
				fflush(stderr);
			}
			last_idx = found;

			const XINPUT_GAMEPAD &g = st.Gamepad;
			uint32_t b = 0;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_A)) b |= 1u << 0;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_B)) b |= 1u << 1;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_X)) b |= 1u << 2;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_Y)) b |= 1u << 3;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_LEFT_SHOULDER)) b |= 1u << 4;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_RIGHT_SHOULDER)) b |= 1u << 5;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_BACK)) b |= 1u << 6;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_START)) b |= 1u << 7;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_LEFT_THUMB)) b |= 1u << 8;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_RIGHT_THUMB)) b |= 1u << 9;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_DPAD_UP)) b |= 1u << 10;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_DPAD_DOWN)) b |= 1u << 11;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_DPAD_LEFT)) b |= 1u << 12;
			if (bit_set(g.wButtons, XINPUT_GAMEPAD_DPAD_RIGHT)) b |= 1u << 13;
			if (g.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) b |= 1u << 14;
			if (g.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) b |= 1u << 15;

			ext_raw_report raw;
			raw.connected = true;
			raw.source = HWREXT_SOURCE_XINPUT;
			raw.id = "xinput" + std::to_string(found);
			raw.name = "XInput Controller #" + std::to_string(found);
			raw.buttons = b;
			float lt = (float)g.bLeftTrigger / 255.0f;
			float rt = (float)g.bRightTrigger / 255.0f;
			raw.trigger = lt > rt ? lt : rt;
			// Right thumb stick; normalize to -1..1 (up positive).
			raw.pad[0] = (float)g.sThumbRX / 32767.0f;
			raw.pad[1] = (float)g.sThumbRY / 32767.0f;
			if (raw.pad[0] > 1.0f) raw.pad[0] = 1.0f;
			if (raw.pad[0] < -1.0f) raw.pad[0] = -1.0f;
			if (raw.pad[1] > 1.0f) raw.pad[1] = 1.0f;
			if (raw.pad[1] < -1.0f) raw.pad[1] = -1.0f;
			raw.touching = fabsf(raw.pad[0]) > 0.01f || fabsf(raw.pad[1]) > 0.01f;
			raw.packet_count = st.dwPacketNumber;
			raw.quat_valid = false;
			publish(raw);
			Sleep(8);
		}
	}
};

} // namespace

std::unique_ptr<fusion_backend>
make_xinput_backend(void)
{
	return std::make_unique<xinput_backend>();
}