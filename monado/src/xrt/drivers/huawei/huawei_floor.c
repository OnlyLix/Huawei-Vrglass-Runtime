// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Floor profile polling, recenter hotkey and agent auto-start.
 * @ingroup drv_huawei
 */

#include "huawei_floor.h"
#include "huawei_internal.h"
#include "huawei_interface.h"
#include "huawei_shm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*! Bumped on every re-anchor; the OpenXR session turns each bump into a
 * reference space change pending event. */
volatile LONG g_recenter_gen;

#ifdef _WIN32
volatile LONG g_recenter_req;

/*!
 * Ctrl+Alt+R asks for a recenter. The pose getter captures the vendor attitude
 * at that moment as the new forward reference, which is what makes a vendor
 * frame that starts out tilted usable.
 */
DWORD WINAPI
huawei_recenter_thread(LPVOID param)
{
	(void)param;
	if (!RegisterHotKey(NULL, 1, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'R')) {
		return 0;
	}
	MSG msg;
	while (GetMessage(&msg, NULL, 0, 0) > 0) {
		if (msg.message == WM_HOTKEY) {
			InterlockedExchange(&g_recenter_req, 1);
		}
	}
	UnregisterHotKey(NULL, 1);
	return 0;
}

static struct huawei_hmd *g_floor_hmd;
static FILETIME g_floor_stamp;

/*! Files next to HWRX_STATE_FILE (set by run_runtime.ps1 to the package root,
 *  runtime root in the dev tree); fall back to the dev path. */
static void
hw_floor_path(char *out, size_t cap, const char *name)
{
	const char *st = getenv("HWRX_STATE_FILE");
	const char *slash = NULL;
	if (st != NULL && st[0] != '\0') {
		const char *a = strrchr(st, '\\');
		const char *b = strrchr(st, '/');
		slash = (b != NULL && (a == NULL || b > a)) ? b : a;
	}
	if (slash != NULL) {
		snprintf(out, cap, "%.*s/%s", (int)(slash - st), st, name);
	} else {
		snprintf(out, cap, "D:/huawei/monado/%s", name);
	}
}

/*!
 * Re-read the wearer profile. Called at start-up and again whenever the menu
 * rewrites the file, so changing height does not need a restart.
 */
/*!
 * Hand the floor over to the compositor. The safety ring is drawn by the
 * compositor process, which has no idea where the reference pose was taken, so
 * the driver publishes the number it just computed.
 */
void
hw_write_floor_state(float floor_y, float eye_m)
{
	char path[512];
	hw_floor_path(path, sizeof(path), "hwrx.floor.state");
	FILE *f = fopen(path, "w");
	if (f == NULL) {
		return;
	}
	fprintf(f, "floor=%.4f eye=%.4f\n", (double)floor_y, (double)eye_m);
	fclose(f);
}

/*!
 * hwrx.floor.txt fields:
 *   height_cm=<standing body height>
 *   seated_height_cm=<body height used while in seated mode>
 *   mode=standing|seated
 *   floor_offset_m=<correction, never changed by the mode switch>
 * Eye height is always (effective height - 12 cm), unless eye_m= overrides it.
 * Switching mode only changes the effective height; the floor is not touched
 * here (the caller shifts the reference vertically so y=0 stays the ground).
 */
void
hw_floor_reload(struct huawei_hmd *hx)
{
	float height_cm = 0.0f;
	float seated_cm = 0.0f;
	float eye_override = 0.0f;
	float off = 0.0f;
	int seated = 0;
	char line[256];
	char path[512];
	hw_floor_path(path, sizeof(path), "hwrx.floor.txt");
	FILE *ff = fopen(path, "r");
	if (ff != NULL) {
		bool first_line = true;
		while (fgets(line, sizeof(line), ff) != NULL) {
			float v = 0.0f;
			char mode[32] = {0};
			const char *cur = line;
			if (first_line) {
				const unsigned char *ub = (const unsigned char *)line;
				first_line = false;
				/* Tolerate a UTF-8 BOM (editors/scripts add one): otherwise the
				   first key never matches and the eye height silently stays 0. */
				if (ub[0] == 0xEF && ub[1] == 0xBB && ub[2] == 0xBF) {
					cur = line + 3;
				}
			}
			if (sscanf_s(cur, "height_cm=%f", &v) == 1 && v > 100.0f && v < 230.0f) {
				height_cm = v;
			} else if (sscanf_s(cur, "seated_height_cm=%f", &v) == 1 && v > 80.0f && v < 230.0f) {
				seated_cm = v;
			} else if (sscanf_s(cur, "mode=%31s", mode, (unsigned)_countof(mode)) == 1) {
				if (_stricmp(mode, "seated") == 0) {
					seated = 1;
				} else if (_stricmp(mode, "standing") == 0) {
					seated = 0;
				}
			} else if (sscanf_s(cur, "eye_m=%f", &v) == 1 && v > 1.0f && v < 2.1f) {
				eye_override = v;
			} else if (sscanf_s(cur, "floor_offset_m=%f", &v) == 1 && fabsf(v) < 1.0f) {
				off = v;
			}
		}
		fclose(ff);
	}
	float eff_cm = height_cm;
	if (seated && seated_cm > 0.0f) {
		eff_cm = seated_cm;
	}
	float eye = 0.0f;
	if (eff_cm > 0.0f) {
		eye = eff_cm / 100.0f - 0.12f;
	}
	if (eye_override > 0.0f) {
		eye = eye_override;
	}
	hx->eye_height_m = eye;
	hx->floor_offset_m = off;
	HMD_INFO(hx, "floor profile: %s, height %.0f cm, eye height %.3f m, offset %.3f m",
	         seated ? "seated" : "standing", (double)eff_cm, (double)hx->eye_height_m,
	         (double)hx->floor_offset_m);
}

/*!
 * Watches the two files the calibration menu writes. A rewritten profile is
 * picked up on its own; hwrx.recal asks for a fresh reference and floor, which
 * is what the menu's confirm button drops.
 */
DWORD WINAPI
huawei_floor_thread(LPVOID param)
{
	(void)param;
	for (;;) {
		Sleep(500);
		struct huawei_hmd *hx = g_floor_hmd;
		if (hx == NULL) {
			continue;
		}
		WIN32_FILE_ATTRIBUTE_DATA fa;
		char fpath[512];
		hw_floor_path(fpath, sizeof(fpath), "hwrx.floor.txt");
		if (GetFileAttributesExA(fpath, GetFileExInfoStandard, &fa) &&
		    CompareFileTime(&fa.ftLastWriteTime, &g_floor_stamp) != 0) {
			g_floor_stamp = fa.ftLastWriteTime;
			float old_eye = hx->eye_height_m;
			hw_floor_reload(hx);
			float new_eye = hx->eye_height_m;
			/* Height change only (stand <-> seated): move the vertical reference
			 * by the delta so the head sits at the new height above the same
			 * y=0 ground. Yaw, horizontal reference and floor offset are left
			 * untouched. The pose the application sees jumps by the height
			 * delta, which is a reference-space (y origin) change, so it must
			 * be announced through the same channel as a recenter:
			 * hwrx_sysui_recenter_generation() -> ipc main loop pushes
			 * XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING. */
			if (hx->base_valid && fabsf(new_eye - old_eye) > 0.0005f) {
				hx->floor_y -= (new_eye - old_eye);
				if (huawei_kit_connected()) {
					InterlockedIncrement(&g_recenter_gen);
				}
				if (hx->floor_ready) {
					hw_write_floor_state(0.0f, new_eye);
				}
				HMD_INFO(hx, "height changed: eye %.3f -> %.3f m (ground stays at y=0), "
				             "reference space change queued", old_eye, new_eye);
			}
		}
		char rpath[512];
		hw_floor_path(rpath, sizeof(rpath), "hwrx.recal");
		if (GetFileAttributesA(rpath) != INVALID_FILE_ATTRIBUTES) {
			DeleteFileA(rpath);
			hw_floor_reload(hx);
			InterlockedExchange((volatile LONG *)&g_recenter_req, 1);
			HMD_INFO(hx, "menu asked for a fresh floor, re-referencing");
		}
	}
	return 0;
}

void
huawei_floor_start(struct huawei_hmd *hx)
{
	WIN32_FILE_ATTRIBUTE_DATA fa;
	char fpath[512];
	hw_floor_path(fpath, sizeof(fpath), "hwrx.floor.txt");
	if (GetFileAttributesExA(fpath, GetFileExInfoStandard, &fa)) {
		g_floor_stamp = fa.ftLastWriteTime;
	}
	g_floor_hmd = hx;
	CreateThread(NULL, 0, huawei_floor_thread, NULL, 0, NULL);
}
/*!
 * 6DoF pose missing watchdog.
 *
 * On the release layout posehost.exe is started by run_runtime.ps1 and hosts
 * the vendor driver directly, so the old "start the elevated dev agent and
 * let it launch its own D:\...\posehost.exe" fallback cannot work on a user
 * install: hwrx-agent.exe is not packaged, the scheduled task is not
 * registered, and the hard-coded path does not exist. Worse, retrying the UAC
 * fallback every 15 s popped the secure desktop / stalled composition and made
 * the headset screen flash periodically while the 6DoF pose was dead.
 *
 * When the shared block stays missing (posehost crashed, exited on an assistant
 * mutex conflict, ...), ask the service's own hot-plug restart path to stop any
 * stale posehost and start a fresh one from HWRX_POSEHOST_EXE. The restart
 * helper waits for the mutex in posehost itself, so a launch race with the
 * official assistant no longer kills 6DoF for the whole session. No elevation
 * prompt is ever raised from here.
 *
 * Gated by the existing option so a developer can disable automatic recovery:
 *   %LOCALAPPDATA%\HuaweiXR\runtime.ini  ->  auto_agent=0
 *   or environment variable HUAWEI_AUTO_AGENT=0
 */
#define HW_POSE_MISSING_GRACE_MS 20000
#define HW_POSE_RESTART_INTERVAL_MS 30000
#define HW_POSE_RESTART_MAX_ATTEMPTS 3

static uint64_t g_pose_missing_since_ms;
static uint64_t g_pose_last_restart_ms;
static uint64_t g_pose_live_since_ms;
static int g_pose_restart_attempts;
static bool g_pose_restart_gave_up;

void
huawei_posehost_watchdog_reset(void)
{
	g_pose_missing_since_ms = 0;
	g_pose_last_restart_ms = 0;
	g_pose_live_since_ms = 0;
	g_pose_restart_attempts = 0;
	g_pose_restart_gave_up = false;
}

/* A fresh shared-memory producer is not enough by itself: posehost that maps
 * the block and dies right away must not reset the retry budget every cycle.
 * Only 10 s of continuous live samples clears the attempt counter. */
void
huawei_posehost_watchdog_note_live(void)
{
	uint64_t now = GetTickCount64();
	if (g_pose_missing_since_ms != 0) {
		g_pose_missing_since_ms = 0;
		g_pose_live_since_ms = 0;
	}
	if (g_pose_live_since_ms == 0) {
		g_pose_live_since_ms = now;
		return;
	}
	if (now - g_pose_live_since_ms >= 10000 &&
	    (g_pose_restart_attempts > 0 || g_pose_restart_gave_up)) {
		g_pose_restart_attempts = 0;
		g_pose_restart_gave_up = false;
		g_pose_last_restart_ms = 0;
	}
}

static int
hw_cfg_auto_agent(void)
{
	const char *env = getenv("HUAWEI_AUTO_AGENT");
	if (env != NULL && env[0] == '0') {
		return 0;
	}
	const char *la = getenv("LOCALAPPDATA");
	if (la == NULL) {
		return 1;
	}
	char path[MAX_PATH];
	snprintf(path, sizeof(path), "%s\\HuaweiXR\\runtime.ini", la);
	FILE *f = fopen(path, "r");
	if (f == NULL) {
		return 1;
	}
	int val = 1;
	char line[256];
	while (fgets(line, sizeof(line), f) != NULL) {
		char *k = line;
		while (*k == ' ' || *k == '\t') {
			k++;
		}
		if (strncmp(k, "auto_agent", 10) == 0) {
			char *eq = strchr(k, '=');
			if (eq != NULL) {
				val = atoi(eq + 1) != 0;
			}
		}
	}
	fclose(f);
	return val;
}

void
huawei_ensure_agent(struct huawei_hmd *hx)
{
	uint64_t now = GetTickCount64();

	// Glasses-only 3DoF does not consume the 6DoF block; hwrx-3dof publishes the
	// pose on its own. The 3DoF->6DoF hot-plug edge already restarts posehost
	// when a kit appears, so never spend a recovery attempt on a 3DoF session.
	if (!huawei_kit_connected()) {
		huawei_posehost_watchdog_reset();
		return;
	}

	if (!hw_cfg_auto_agent()) {
		static bool told;
		if (!told) {
			HMD_INFO(hx, "automatic posehost recovery disabled by config, waiting for manual start");
			told = true;
		}
		return;
	}

	if (g_pose_missing_since_ms == 0) {
		g_pose_missing_since_ms = now;
		g_pose_live_since_ms = 0;
		HMD_INFO(hx, "6DoF pose shared memory missing; will restart posehost after %d s if still absent",
		         (int)(HW_POSE_MISSING_GRACE_MS / 1000));
		return;
	}

	if (g_pose_restart_gave_up) {
		return;
	}

	uint64_t missing_ms = now - g_pose_missing_since_ms;
	if (missing_ms < HW_POSE_MISSING_GRACE_MS) {
		return;
	}

	if (g_pose_last_restart_ms != 0 && now - g_pose_last_restart_ms < HW_POSE_RESTART_INTERVAL_MS) {
		return;
	}

	if (g_pose_restart_attempts >= HW_POSE_RESTART_MAX_ATTEMPTS) {
		g_pose_restart_gave_up = true;
		HMD_INFO(hx, "6DoF pose still missing after %d posehost restart attempts; giving up",
		         g_pose_restart_attempts);
		return;
	}

	g_pose_restart_attempts++;
	g_pose_last_restart_ms = now;
	HMD_INFO(hx, "6DoF pose shared memory missing for %.1f s; restarting posehost (attempt %d/%d)",
	         (double)missing_ms / 1000.0, g_pose_restart_attempts, HW_POSE_RESTART_MAX_ATTEMPTS);
	huawei_posehost_restart_async();
}
#endif // _WIN32
