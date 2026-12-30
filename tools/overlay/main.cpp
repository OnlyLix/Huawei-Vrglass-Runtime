// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  hwrx-overlay.exe entry point.
 *
 * Usage: hwrx-overlay.exe <desktop|menu|calib>
 *   desktop  long-running: mirrors the primary desktop, owns the space-fixed
 *            anchor (recenters glide and freeze, like SteamVR's fixed desktop)
 *   menu     long-running: runtime settings panel (menu key / ray / trigger)
 *   calib    on demand: sharpness calibration chart at the desktop's place,
 *            exits by itself once the calibration space is closed
 *
 * All three are overlay OpenXR sessions of our own runtime (XR_EXTX_overlay,
 * D3D11 + Direct2D/DirectWrite for Chinese text) sharing one exe, talking to
 * the runtime through Local\HuaweiXR_Ctrl and reading head/controller state
 * from Local\HuaweiXR_Input.
 */
#include "ov_roles.h"
#include "../common/hwrx_launcher.h"

#include <string.h>
#include <stdio.h>

int
wmain(int argc, wchar_t **argv)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	/* Launcher helpers: separate short-lived processes so the file picker does
	 * not block the VR menu frame loop, and so tests can exercise the same
	 * production add/launch paths without clicking the UI. */
	if (argc >= 3 && wcscmp(argv[1], L"pick") == 0) {
		wchar_t err[256];
		bool ok = hwrx_launcher_pick_and_add_w(argv[2], err, _countof(err));
		if (!ok && err[0]) {
			fwprintf(stderr, L"pick: %ls\n", err);
		}
		return ok ? 0 : 1;
	}
	if (argc >= 4 && wcscmp(argv[1], L"add") == 0) {
		wchar_t err[256];
		bool ok = hwrx_launcher_add_path_w(argv[2], argv[3], err, _countof(err));
		if (!ok && err[0]) {
			fwprintf(stderr, L"add: %ls\n", err);
		}
		return ok ? 0 : 1;
	}
	if (argc >= 4 && wcscmp(argv[1], L"launch") == 0) {
		wchar_t err[256];
		int idx = _wtoi(argv[3]);
		bool ok = hwrx_launcher_launch_index_w(argv[2], idx, err, _countof(err));
		if (!ok && err[0]) {
			fwprintf(stderr, L"launch: %ls\n", err);
		}
		return ok ? 0 : 1;
	}

	const char *role = NULL;
	uint32_t z_order = 0;
	if (argc >= 2) {
		if (wcscmp(argv[1], L"desktop") == 0) {
			role = "desktop";
			z_order = 10;
		} else if (wcscmp(argv[1], L"menu") == 0) {
			role = "menu";
			z_order = 30;
		} else if (wcscmp(argv[1], L"calib") == 0) {
			role = "calib";
			z_order = 20;
		} else if (wcscmp(argv[1], L"hud") == 0) {
			role = "hud";
			z_order = 40;
		}
	}
	if (role == NULL) {
		fwprintf(stderr, L"usage: hwrx-overlay.exe <desktop|menu|calib|hud>\n");
		return 2;
	}

	/* Single instance per role. */
	char mutex_name[96];
	snprintf(mutex_name, sizeof(mutex_name), "Local\\HuaweiXR_Overlay_%s", role);
	HANDLE mx = CreateMutexA(NULL, TRUE, mutex_name);
	if (mx != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(mx);
		return 0;
	}

	ov_log_open(role);
	ov_log("start role=%s pid=%lu", role, (unsigned long)GetCurrentProcessId());

	/* Keep the desktop display (and the glasses panel) awake while the runtime
	 * is active. Otherwise Windows' display idle timeout (10 min by default)
	 * can blank the USB panel and leave it dark until its mode is re-applied. */
	SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);

	OvXr *x = new OvXr();
	bool run_ok = false;
	bool inited = false;
	/* The runtime service may still be starting when the launcher fires us off:
	 * retry for a while instead of giving up on the first refused connection. */
	for (int attempt = 0; attempt < 60 && !inited; attempt++) {
		if (ov_xr_init(x, role, z_order)) {
			inited = true;
			break;
		}
		ov_xr_fini(x);
		if (attempt == 0) {
			ov_log("OpenXR overlay init failed, retrying until the runtime is up...");
		}
		Sleep(500);
	}
	if (!inited) {
		ov_log("OpenXR overlay init failed permanently");
		delete x;
		if (mx) {
			ReleaseMutex(mx);
			CloseHandle(mx);
		}
		return 1;
	}

	if (strcmp(role, "desktop") == 0) {
		run_ok = ov_run_desktop(x);
	} else if (strcmp(role, "menu") == 0) {
		run_ok = ov_run_menu(x);
	} else if (strcmp(role, "hud") == 0) {
		run_ok = ov_run_hud(x);
	} else {
		run_ok = ov_run_calib(x);
	}

	if (strcmp(role, "calib") == 0) {
		/* Safety net: make sure the runtime never stays in calibration mode
		 * after we are gone, even if the frame loop ended unexpectedly. */
		struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
		if (ctrl != NULL) {
			hwrx_shm_state st;
			memset(&st, 0, sizeof(st));
			if (hwrx_shm_state_read(ctrl, &st) && st.calib_active != 0) {
				hwrx_shm_send_cmd(ctrl, HWRX_ROLE_CALIB, HWRX_CMD_CALIB_DONE, 0, 0, 0, 0);
				ov_log("calib: sent CALIB_DONE on exit");
			}
		}
	}

	ov_xr_fini(x);
	delete x;
	SetThreadExecutionState(ES_CONTINUOUS);
	ov_log("exit role=%s ok=%d", role, (int)run_ok);
	if (mx != NULL) {
		ReleaseMutex(mx);
		CloseHandle(mx);
	}
	return run_ok ? 0 : 1;
}