// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  hwrx-3dof: glasses-only 3DoF pose publisher and probe (P0-1).
 *
 * The glasses alone talk to PC through Hmd.dll only:
 *   - getRawPose(buf): 9 floats = accel (m/s^2), gyro (rad/s), mag (uT) at
 *     ~650 Hz. This is the glasses' own IMU, independent of the 6DoF kit.
 *   - getHWVRPose(buf) / getHWVR6DofPose(buf): 280 / 312 byte structs whose
 *     layout was never decoded (probe mode dumps them for a later look).
 *   - enableHmdImu()/disableHmdImu(), resetPose(), ?setPCMode@@YAXXZ.
 *
 * Modes:
 *   hwrx-3dof.exe run       load Hmd.dll, fuse getRawPose with hwrx_ahrs and
 *                           publish Local\HuaweiXR_Pose3D until killed.
 *   hwrx-3dof.exe simulate  publish a synthetic rotating yaw (no hardware).
 *   hwrx-3dof.exe probe [s] load Hmd.dll, log raw getRawPose/getHWVRPose
 *                           values for s seconds (default 10), enumerate HID.
 *   hwrx-3dof.exe selftest  synthetic AHRS checks, no hardware.
 *
 * Log: runtime root\hwrx-3dof.log (overwritten on each start).
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>          /* 1225-opt3 C1-b: timeBeginPeriod (WIN32_LEAN_AND_MEAN hides it) */
#include <initguid.h>
#include <setupapi.h>
#include <hidsdi.h>

#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hwrx_ahrs.h"
#include "util/hwrx_pose3d.h"
#include "hwrx_hmd_hid_fix.h"

#define HMD_DIR_DEFAULT "D:\\steam\\steamapps\\common\\HUAWEI VR Glass 6DoF Driver\\bin\\win64"
#define LOG_PATH "D:\\huawei\\monado\\hwrx-3dof.log"
#define PROBE_CSV "D:\\huawei\\monado\\3dof_probe.csv"

static FILE *g_log;
static char g_log_path[MAX_PATH] = LOG_PATH;

static void
logf_(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (g_log != NULL) {
		SYSTEMTIME st;
		GetLocalTime(&st);
		fprintf(g_log, "%02d:%02d:%02d.%03d ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
		vfprintf(g_log, fmt, ap);
		fflush(g_log);
	}
	va_end(ap);
}

static uint64_t
qpc_ns(void)
{
	static uint64_t freq;
	if (freq == 0) {
		LARGE_INTEGER f;
		QueryPerformanceFrequency(&f);
		freq = (uint64_t)f.QuadPart;
	}
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	uint64_t t = (uint64_t)c.QuadPart;
	return (uint64_t)((double)t * 1e9 / (double)freq);
}

/* ------------------------------------------------------------- Hmd.dll glue */

struct hmd_api
{
	HMODULE dll;
	void *(*create)(void);
	void (*release)(void *);
	void (*set_pc_mode)(void);
	bool (*enable_imu)(void);
	bool (*disable_imu)(void);
	uint64_t (*get_raw_pose)(void *);
	bool (*get_hwvr_pose)(void *);
	bool (*get_hwvr_6dof_pose)(void *);
	void *obj;
};

/* Installed copy fallback: the installer writes env_paths.txt / assistant_dir.txt
 * next to the exe's parent folder. Resolve Hmd.dll's folder from them instead of
 * assuming the dev machine path. */
static bool
resolve_hmd_dir(char *out, size_t cap)
{
	char exe[MAX_PATH] = {0};
	char dir[MAX_PATH] = {0};
	if (GetModuleFileNameA(NULL, exe, sizeof(exe)) == 0) return false;
	snprintf(dir, sizeof(dir), "%s", exe);
	char *s = strrchr(dir, '\\');
	if (s != NULL && s > dir + 2) *s = 0; else return false;
	for (int up = 0; up < 4; up++) {
		char path[MAX_PATH + 64];
		FILE *f = NULL;
		snprintf(path, sizeof(path), "%s\\assistant_dir.txt", dir);
		if (fopen_s(&f, path, "rb") == 0 && f != NULL) {
			char line[1024] = {0};
			if (fgets(line, sizeof(line), f)) {
				size_t e = strlen(line);
				while (e > 0 && (line[e - 1] == '\r' || line[e - 1] == '\n')) line[--e] = 0;
				char c1[MAX_PATH * 2], c2[MAX_PATH * 2];
				snprintf(c1, sizeof(c1), "%s\\pcCastScreen", line);
				snprintf(c2, sizeof(c2), "%s\\steamVRDriver\\huaweiVR\\bin\\win64", line);
				char probe[MAX_PATH * 2 + 16];
				snprintf(probe, sizeof(probe), "%s\\Hmd.dll", c1);
				if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) { snprintf(out, cap, "%s", c1); fclose(f); return true; }
				snprintf(probe, sizeof(probe), "%s\\Hmd.dll", c2);
				if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) { snprintf(out, cap, "%s", c2); fclose(f); return true; }
			}
			fclose(f);
		}
		snprintf(path, sizeof(path), "%s\\env_paths.txt", dir);
		if (fopen_s(&f, path, "rb") == 0 && f != NULL) {
			char line[1024];
			while (fgets(line, sizeof(line), f)) {
				if (strncmp(line, "6dof=", 5) == 0) {
					char c1[MAX_PATH * 2], probe[MAX_PATH * 2 + 16];
					size_t e = strlen(line + 5);
					while (e > 0 && (line[5 + e - 1] == '\r' || line[5 + e - 1] == '\n')) line[5 + --e] = 0;
					snprintf(c1, sizeof(c1), "%s\\bin\\win64", line + 5);
					snprintf(probe, sizeof(probe), "%s\\Hmd.dll", c1);
					if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) { snprintf(out, cap, "%s", c1); fclose(f); return true; }
				}
			}
			fclose(f);
		}
		char parent[MAX_PATH];
		snprintf(parent, sizeof(parent), "%s", dir);
		char *t = strrchr(parent, '\\');
		if (t == NULL || t <= parent + 2) break;
		*t = 0;
		if (strcmp(parent, dir) == 0) break;
		snprintf(dir, sizeof(dir), "%s", parent);
	}
	if (GetFileAttributesA(HMD_DIR_DEFAULT "\\Hmd.dll") != INVALID_FILE_ATTRIBUTES) {
		snprintf(out, cap, "%s", HMD_DIR_DEFAULT);
		return true;
	}
	return false;
}

static bool
hmd_load(struct hmd_api *h, const char *dir_override)
{
	memset(h, 0, sizeof(*h));
	char dir[MAX_PATH];
	const char *dirp = dir_override;
	if (dirp == NULL || dirp[0] == '\0') {
		dirp = getenv("HWRX_HMD_DIR");
	}
	if (dirp == NULL || dirp[0] == '\0') {
		char resolved[MAX_PATH];
		if (resolve_hmd_dir(resolved, sizeof(resolved))) dirp = resolved;
	}
	if (dirp == NULL || dirp[0] == '\0') {
		dirp = HMD_DIR_DEFAULT;
	}
	snprintf(dir, sizeof(dir), "%s", dirp);

	char oldcwd[MAX_PATH];
	DWORD oldn = GetCurrentDirectoryA(sizeof(oldcwd), oldcwd);
	SetCurrentDirectoryA(dir);

	char path[MAX_PATH];
	snprintf(path, sizeof(path), "%s\\Hmd.dll", dir);
	h->dll = LoadLibraryA(path);
	if (h->dll == NULL) {
		logf_("LoadLibraryA(%s) failed err=%lu\n", path, (unsigned long)GetLastError());
		if (oldn > 0) {
			SetCurrentDirectoryA(oldcwd);
		}
		return false;
	}
	h->create = (void *(*)(void))GetProcAddress(h->dll, "createHmdDriver");
	h->release = (void (*)(void *))GetProcAddress(h->dll, "releaseHmdDriver");
	h->set_pc_mode = (void (*)(void))GetProcAddress(h->dll, "?setPCMode@@YAXXZ");
	h->enable_imu = (bool (*)(void))GetProcAddress(h->dll, "enableHmdImu");
	h->disable_imu = (bool (*)(void))GetProcAddress(h->dll, "disableHmdImu");
	h->get_raw_pose = (uint64_t (*)(void *))GetProcAddress(h->dll, "getRawPose");
	h->get_hwvr_pose = (bool (*)(void *))GetProcAddress(h->dll, "getHWVRPose");
	h->get_hwvr_6dof_pose = (bool (*)(void *))GetProcAddress(h->dll, "getHWVR6DofPose");
	int hidfix = hwrx_hmd_patch_createfilea(h->dll);
	if (oldn > 0) {
		SetCurrentDirectoryA(oldcwd);
	}
	logf_("Hmd.dll=%s create=%p release=%p setPCMode=%p enableImu=%p rawPose=%p hwvrPose=%p pose6dof=%p hidfix=%d\n",
	      path, (void *)h->create, (void *)h->release, (void *)h->set_pc_mode, (void *)h->enable_imu,
	      (void *)h->get_raw_pose, (void *)h->get_hwvr_pose, (void *)h->get_hwvr_6dof_pose, hidfix);
	return h->create != NULL && h->get_raw_pose != NULL;
}

static bool
hmd_start(struct hmd_api *h)
{
	if (!hmd_load(h, NULL)) {
		return false;
	}
	logf_("createHmdDriver ...\n");
	h->obj = h->create ? h->create() : NULL;
	logf_("createHmdDriver -> %p\n", h->obj);
	if (h->set_pc_mode != NULL) {
		h->set_pc_mode();
	}
	Sleep(3000);
	logf_("enableHmdImu ...\n");
	bool imu = (h->enable_imu != NULL) ? h->enable_imu() : false;
	logf_("enableHmdImu = %d (hid_skipped=%d)\n", (int)imu, g_hwrx_hmd_hid_skipped);
	return imu;
}

static void
hmd_stop(struct hmd_api *h)
{
	if (h->dll == NULL) {
		return;
	}
	logf_("hmd_stop: disable...\n");
	if (h->disable_imu != NULL) {
		h->disable_imu();
	}
	logf_("hmd_stop: release obj=%p...\n", h->obj);
	if (h->release != NULL && h->obj != NULL) {
		h->release(h->obj);
		h->obj = NULL;
	}
	logf_("hmd_stop: FreeLibrary...\n");
	FreeLibrary(h->dll);
	logf_("hmd_stop: done\n");
	h->dll = NULL;
}

/* --------------------------------------------------------------- shared mem */

static HANDLE
shm_create(struct hwrx_pose3d_shm **out_view)
{
	HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, HWRX_POSE3D_SHM_SIZE,
	                                HWRX_POSE3D_SHM_NAME);
	if (map == NULL) {
		logf_("CreateFileMappingA failed err=%lu\n", (unsigned long)GetLastError());
		return NULL;
	}
	void *v = MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, HWRX_POSE3D_SHM_SIZE);
	if (v == NULL) {
		logf_("MapViewOfFile failed err=%lu\n", (unsigned long)GetLastError());
		CloseHandle(map);
		return NULL;
	}
	memset(v, 0, HWRX_POSE3D_SHM_SIZE);
	struct hwrx_pose3d_shm *s = (struct hwrx_pose3d_shm *)v;
	s->magic = HWRX_POSE3D_MAGIC;
	s->version = HWRX_POSE3D_VERSION;
	*out_view = s;
	return map;
}

/* --------------------------------------------------------------- run mode */

static int
mode_run(void)
{
	struct hmd_api h;
	if (!hmd_start(&h)) {
		logf_("run: Hmd.dll IMU not available, exiting\n");
		return 2;
	}
	struct hwrx_pose3d_shm *shm = NULL;
	HANDLE map = shm_create(&shm);
	if (map == NULL) {
		return 3;
	}
	struct hwrx_ahrs a;
	hwrx_ahrs_init(&a);

	uint8_t buf[512];
	float prev_raw[9];
	bool have_prev = false;
	uint64_t prev_ns = 0;
	uint64_t t0 = qpc_ns();
	uint64_t last_log = 0;
	uint32_t seq = 0;
	uint64_t changed = 0, polls = 0, zero = 0;
	uint64_t rate_t0 = t0;
	uint64_t rate_polls = 0, rate_changed = 0;
	bool was_cal = false;
	uint32_t last_rate = 0;

	logf_("run: start\n");
	for (;;) {
		uint64_t now = qpc_ns();
		memset(buf, 0, sizeof(buf));
		uint64_t r = h.get_raw_pose(buf);
		float raw[9];
		memcpy(raw, buf, sizeof(raw));
		polls++;
		rate_polls++;

		bool dead = true;
		for (int i = 0; i < 9; i++) {
			if (fabsf(raw[i]) > 1e-6f) {
				dead = false;
				break;
			}
		}
		if (dead) {
			zero++;
		} else {
			bool ch = true;
			if (have_prev) {
				ch = false;
				for (int i = 0; i < 9; i++) {
					if (fabsf(raw[i] - prev_raw[i]) > 1e-6f) {
						ch = true;
						break;
					}
				}
			}
			if (ch) {
				changed++;
				rate_changed++;
			}
			memcpy(prev_raw, raw, sizeof(raw));
			have_prev = true;

			float dt = have_prev && prev_ns != 0 ? (float)((double)(now - prev_ns) / 1e9) : 0.0015f;
			prev_ns = now;
			float accel[3] = {raw[0], raw[1], raw[2]};
			float gyro[3] = {raw[3], raw[4], raw[5]};
			float mag[3] = {raw[6], raw[7], raw[8]};
			bool ok = hwrx_ahrs_update(&a, accel, gyro, mag, dt);
			if (ok && a.calibrated) {
				if (!was_cal) {
					was_cal = true;
					logf_("calibrated: gyro_bias=(%.4f %.4f %.4f) rad/s mag_seen=%d (after %.1fs, %llu polls, %llu zero)\n",
					      a.gyro_bias[0], a.gyro_bias[1], a.gyro_bias[2], (int)a.mag_seen,
					      (double)(now - t0) / 1e9, (unsigned long long)polls, (unsigned long long)zero);
				}
				float q[4];
				hwrx_ahrs_get_quat(&a, q);
				float wv[3];
				hwrx_ahrs_angvel(&a, gyro, wv);
				float yaw = 0, pitch = 0, roll = 0;
				hwrx_ahrs_euler_deg(&a, &yaw, &pitch, &roll);

				uint64_t rt = now - rate_t0;
				if (rt >= 1000000000ull) {
					last_rate = (uint32_t)((rate_changed * 1000000000ull) / rt);
					rate_t0 = now;
					rate_changed = 0;
				}

				seq++;
				shm->flags = HWRX_D3_TRACKING | HWRX_D3_CALIBRATED | HWRX_D3_ANGVEL | HWRX_D3_RECENTERED;
				if (a.mag_seen) {
					shm->flags |= HWRX_D3_MAG_VALID;
				}
				shm->sample_ns = (int64_t)now;
				shm->qx = q[1];
				shm->qy = q[2];
				shm->qz = q[3];
				shm->qw = q[0];
				shm->ang_vel[0] = wv[0];
				shm->ang_vel[1] = wv[1];
				shm->ang_vel[2] = wv[2];
				shm->yaw_deg = yaw;
				shm->pitch_deg = pitch;
				shm->roll_deg = roll;
				shm->rate_hz = last_rate;
				shm->still_count = (uint32_t)a.still_n;
				MemoryBarrier();
				shm->seq = seq;
			}
		}

		if (now - last_log > 1000000000ull) {
			last_log = now;
			logf_("status polls=%llu changed=%llu zero=%llu cal=%d rate=%uHz q=(%.3f %.3f %.3f %.3f) ypr=(%.1f %.1f %.1f) raw=%.2f %.2f %.2f | %.2f %.2f %.2f | %.1f %.1f %.1f r=%llu\n",
			      (unsigned long long)polls, (unsigned long long)changed, (unsigned long long)zero,
			      (int)a.calibrated, last_rate, shm->qx, shm->qy, shm->qz, shm->qw, shm->yaw_deg,
			      shm->pitch_deg, shm->roll_deg, raw[0], raw[1], raw[2], raw[3], raw[4], raw[5],
			      raw[6], raw[7], raw[8], (unsigned long long)r);
		}
		Sleep(1);
	}
	return 0;
}

/* ----------------------------------------------------------- simulate mode */

static int
mode_simulate(void)
{
	struct hwrx_pose3d_shm *shm = NULL;
	HANDLE map = shm_create(&shm);
	if (map == NULL) {
		return 3;
	}
	logf_("simulate: publishing synthetic yaw rotation at 45 deg/s\n");
	uint64_t t0 = qpc_ns();
	uint32_t seq = 0;
	uint64_t last_log = t0;
	for (;;) {
		uint64_t now = qpc_ns();
		double t = (double)(now - t0) / 1e9;
		float yaw = (float)(45.0 * t * 3.14159265358979 / 180.0);
		float pitch = (float)(10.0 * 3.14159265358979 / 180.0 * sin(2.0 * 3.14159265358979 * 0.2 * t));
		float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
		float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
		/* q = Ry(yaw) * Rx(pitch) */
		float qw = cy * cp;
		float qx = cy * sp;
		float qy = sy * cp;
		float qz = -sy * sp;
		seq++;
		shm->flags = HWRX_D3_TRACKING | HWRX_D3_CALIBRATED | HWRX_D3_ANGVEL | HWRX_D3_RECENTERED;
		shm->sample_ns = (int64_t)now;
		shm->qx = qx;
		shm->qy = qy;
		shm->qz = qz;
		shm->qw = qw;
		shm->ang_vel[0] = 0.0f;
		shm->ang_vel[1] = (float)(45.0 * 3.14159265358979 / 180.0);
		shm->ang_vel[2] = 0.0f;
		shm->yaw_deg = (float)(45.0 * t);
		shm->pitch_deg = (float)(10.0 * sin(2.0 * 3.14159265358979 * 0.2 * t));
		shm->roll_deg = 0.0f;
		shm->rate_hz = 1000;
		MemoryBarrier();
		shm->seq = seq;
		if (now - last_log > 2000000000ull) {
			last_log = now;
			logf_("simulate seq=%u yaw=%.1f\n", seq, shm->yaw_deg);
		}
		Sleep(1);
	}
	return 0;
}

/* -------------------------------------------------------------- probe mode */

static void
probe_hid_enum(void)
{
	GUID guid;
	HidD_GetHidGuid(&guid);
	HDEVINFO set = SetupDiGetClassDevsA(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (set == INVALID_HANDLE_VALUE) {
		logf_("HID enum: SetupDiGetClassDevs failed\n");
		return;
	}
	for (DWORD i = 0;; i++) {
		SP_DEVICE_INTERFACE_DATA did = {sizeof(did)};
		if (!SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &did)) {
			break;
		}
		DWORD need = 0;
		SetupDiGetDeviceInterfaceDetailA(set, &did, NULL, 0, &need, NULL);
		if (need == 0) {
			continue;
		}
		SP_DEVICE_INTERFACE_DETAIL_DATA_A *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_A *)malloc(need);
		if (det == NULL) {
			break;
		}
		det->cbSize = sizeof(*det);
		if (!SetupDiGetDeviceInterfaceDetailA(set, &did, det, need, NULL, NULL)) {
			free(det);
			continue;
		}
		const char *path = det->DevicePath;
		bool huawei = false;
		for (const char *p = path; *p; p++) {
			if ((p[0] == '1' || p[0] == 'V' || p[0] == 'v') && (p[1] == 'i' || p[1] == 'I') &&
			    (p[2] == 'd' || p[2] == 'D') && (p[3] == '_')) {
				if (strstr(p, "12d1") != NULL || strstr(p, "12D1") != NULL) {
					huawei = true;
					break;
				}
			}
		}
		if (!huawei && strstr(path, "12d1") == NULL && strstr(path, "12D1") == NULL) {
			free(det);
			continue;
		}
		HANDLE h = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		if (h == INVALID_HANDLE_VALUE) {
			logf_("HID %s open failed err=%lu\n", path, (unsigned long)GetLastError());
			free(det);
			continue;
		}
		HIDD_ATTRIBUTES attr = {sizeof(attr)};
		if (HidD_GetAttributes(h, &attr)) {
			PHIDP_PREPARSED_DATA pp = NULL;
			if (HidD_GetPreparsedData(h, &pp)) {
				HIDP_CAPS caps;
				if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
					logf_("HID vid=%04x pid=%04x up=%04x u=%04x in=%u out=%u feat=%u path=%s\n",
					      attr.VendorID, attr.ProductID, caps.UsagePage, caps.Usage,
					      caps.InputReportByteLength, caps.OutputReportByteLength,
					      caps.FeatureReportByteLength, path);
				}
				HidD_FreePreparsedData(pp);
			}
		}
		CloseHandle(h);
		free(det);
	}
	SetupDiDestroyDeviceInfoList(set);
}

static double
mean9(const double *sum, int n)
{
	return n > 0 ? *sum / n : 0.0;
}

static int
mode_probe(double secs)
{
	probe_hid_enum();
	struct hmd_api h;
	if (!hmd_start(&h)) {
		logf_("probe: Hmd.dll not available\n");
		return 2;
	}
	FILE *csv = fopen(PROBE_CSV, "w");
	if (csv != NULL) {
		fprintf(csv, "t_s,raw0,raw1,raw2,raw3,raw4,raw5,raw6,raw7,raw8,hwvr0,hwvr1,hwvr2,hwvr3,hwvr4,hwvr5,hwvr6,hwvr7\n");
	}
	uint8_t rawbuf[512], hwb3[512], hwb6[512];
	/* Running stats over the first 9 raw floats and first 8 hwvr floats. */
	double rmin[9], rmax[9], rsum[9];
	double hmin[8], hmax[8], hsum[8];
	for (int i = 0; i < 9; i++) {
		rmin[i] = 1e30;
		rmax[i] = -1e30;
		rsum[i] = 0;
	}
	for (int i = 0; i < 8; i++) {
		hmin[i] = 1e30;
		hmax[i] = -1e30;
		hsum[i] = 0;
	}
	uint64_t t0 = qpc_ns();
	uint64_t polls = 0, changed_raw = 0, nz_raw = 0, ok6 = 0, okt3 = 0;
	float prev[9];
	bool have_prev = false;
	uint64_t last_log = t0;
	double last_t = 0;
	while (((double)(qpc_ns() - t0) / 1e9) < secs) {
		memset(rawbuf, 0, sizeof(rawbuf));
		memset(hwb3, 0, sizeof(hwb3));
		memset(hwb6, 0, sizeof(hwb6));
		uint64_t rr = h.get_raw_pose(rawbuf);
		bool ok_h = h.get_hwvr_pose ? h.get_hwvr_pose(hwb3) : false;
		bool ok_6 = h.get_hwvr_6dof_pose ? h.get_hwvr_6dof_pose(hwb6) : false;
		(void)ok_6;
		if (ok_h) {
			okt3++;
		}
		if (ok_6) {
			ok6++;
		}
		float rf[9];
		memcpy(rf, rawbuf, sizeof(rf));
		float hf[8];
		memcpy(hf, hwb3, sizeof(hf));
		polls++;
		bool nz = false;
		for (int i = 0; i < 9; i++) {
			if (fabsf(rf[i]) > 1e-6f) {
				nz = true;
			}
			if (rf[i] < rmin[i]) rmin[i] = rf[i];
			if (rf[i] > rmax[i]) rmax[i] = rf[i];
			rsum[i] += rf[i];
		}
		if (nz) {
			nz_raw++;
		}
		if (have_prev) {
			for (int i = 0; i < 9; i++) {
				if (fabsf(rf[i] - prev[i]) > 1e-5f) {
					changed_raw++;
					break;
				}
			}
		}
		for (int i = 0; i < 9; i++) {
			prev[i] = rf[i];
		}
		have_prev = true;
		double t = (double)(qpc_ns() - t0) / 1e9;
		if (csv != NULL && t - last_t >= 0.005) {
			last_t = t;
			fprintf(csv, "%.4f", t);
			for (int i = 0; i < 9; i++) {
				fprintf(csv, ",%.5f", (double)rf[i]);
			}
			for (int i = 0; i < 8; i++) {
				fprintf(csv, ",%.5f", (double)hf[i]);
			}
			fprintf(csv, "\n");
		}
		if ((qpc_ns() - last_log) > 1000000000ull) {
			last_log = qpc_ns();
			logf_("probe t=%.1fs ok=%d ok6=%d rr=%llu raw=(%.3f %.3f %.3f | %.3f %.3f %.3f | %.2f %.2f %.2f) hwvr=(%.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f)\n",
			      t, (int)ok_h, (int)ok_6, (unsigned long long)rr, rf[0], rf[1], rf[2], rf[3],
			      rf[4], rf[5], rf[6], rf[7], rf[8], hf[0], hf[1], hf[2], hf[3], hf[4], hf[5],
			      hf[6], hf[7]);
		}
		Sleep(1);
	}
	double dur = (double)(qpc_ns() - t0) / 1e9;
	logf_("probe done: %.2fs polls=%llu rate=%.0f/s nz=%llu changed=%llu ok3=%llu ok6=%llu\n", dur,
	      (unsigned long long)polls, (double)polls / dur, (unsigned long long)nz_raw,
	      (unsigned long long)changed_raw, (unsigned long long)okt3, (unsigned long long)ok6);
	for (int i = 0; i < 9; i++) {
		logf_("  raw[%d] mean=%.4f min=%.4f max=%.4f\n", i, mean9(&rsum[i], (int)polls),
		      rmin[i], rmax[i]);
	}
	if (csv != NULL) {
		fclose(csv);
		logf_("probe csv: %s\n", PROBE_CSV);
	}
	hmd_stop(&h);
	return 0;
}

/* ------------------------------------------------------------- selftest */

static int
mode_selftest(void)
{
	int fails = 0;
	printf("hwrx-3dof selftest\n");

	/* 1. upright, still: q -> identity, euler 0. */
	{
		struct hwrx_ahrs a;
		hwrx_ahrs_init(&a);
		bool ok = false;
		for (int i = 0; i < 400; i++) {
			float acc[3] = {0.0f, 9.81f, 0.0f};
			float gyr[3] = {0.0f, 0.0f, 0.0f};
			float mag[3] = {0.0f, -10.0f, -38.0f};
			ok = hwrx_ahrs_update(&a, acc, gyr, mag, 0.002f);
		}
		float yaw, pitch, roll;
		hwrx_ahrs_euler_deg(&a, &yaw, &pitch, &roll);
		bool pass = ok && a.calibrated && fabsf(yaw) < 1.0f && fabsf(pitch) < 1.0f && fabsf(roll) < 1.0f;
		printf("[1] upright static: cal=%d yaw=%.2f pitch=%.2f roll=%.2f %s\n", (int)a.calibrated,
		       (double)yaw, (double)pitch, (double)roll, pass ? "PASS" : "FAIL");
		if (!pass) fails++;
	}

	/* 2. tilted 25 deg nose-down (pitch): accel rotated in sensor frame. */
	{
		struct hwrx_ahrs a;
		hwrx_ahrs_init(&a);
		/* R = Rx(+25deg): sensor->world. accel in sensor = R^T * (0,9.81,0). */
		/* R = Rx(theta) = [[1,0,0],[0,c,-s],[0,s,c]]; R^T*(0,9.81,0) = (0, c*9.81, -s*9.81)? */
		float th = 25.0f * 3.14159265f / 180.0f;
		float c = cosf(th), s = sinf(th);
		float acc[3] = {0.0f, c * 9.81f, -s * 9.81f};
		float gyr[3] = {0.0f, 0.0f, 0.0f};
		float mag[3] = {0.0f, -10.0f, -38.0f};
		for (int i = 0; i < 400; i++) {
			hwrx_ahrs_update(&a, acc, gyr, mag, 0.002f);
		}
		float yaw, pitch, roll;
		hwrx_ahrs_euler_deg(&a, &yaw, &pitch, &roll);
		bool pass = fabsf(pitch - 25.0f) < 2.5f || fabsf(pitch + 25.0f) < 2.5f;
		printf("[2] pitch static: yaw=%.2f pitch=%.2f roll=%.2f (want |pitch|~25) %s\n", (double)yaw,
		       (double)pitch, (double)roll, pass ? "PASS" : "FAIL");
		if (!pass) fails++;
	}

	/* 3. yaw rotation 60 deg at 1 rad/s. */
	{
		struct hwrx_ahrs a;
		hwrx_ahrs_init(&a);
		float acc[3] = {0.0f, 9.81f, 0.0f};
		float gyr0[3] = {0.0f, 0.0f, 0.0f};
		float mag[3] = {0.0f, -10.0f, -38.0f};
		for (int i = 0; i < 250; i++) {
			hwrx_ahrs_update(&a, acc, gyr0, mag, 0.002f);
		}
		float gyr[3] = {0.0f, 1.0f, 0.0f};
		int n = (int)(1.0471976f / (1.0f * 0.002f)); /* 60 deg  = 1.0472 rad */
		for (int i = 0; i < n; i++) {
			/* pure yaw about world Y: sensor-frame mag rotates by Ry(-yaw) */
			float yaw = 1.0f * (i + 1) * 0.002f;
			float cy = cosf(yaw), sy = sinf(yaw);
			/* m_s = Ry(-yaw) * m_w : x' = x cos - z sin? for Ry(a): x'=x cos + z sin, z' = -x sin + z cos */
			float ms[3] = {mag[0] * cy - mag[2] * sy, mag[1], mag[0] * sy + mag[2] * cy};
			hwrx_ahrs_update(&a, acc, gyr, ms, 0.002f);
		}
		float yaw, pitch, roll;
		hwrx_ahrs_euler_deg(&a, &yaw, &pitch, &roll);
		bool pass = fabsf(yaw - 60.0f) < 4.0f;
		printf("[3] yaw +60deg: yaw=%.2f pitch=%.2f roll=%.2f %s\n", (double)yaw, (double)pitch,
		       (double)roll, pass ? "PASS" : "FAIL");
		if (!pass) fails++;
	}

	/* 4. zero_yaw. */
	{
		struct hwrx_ahrs a;
		hwrx_ahrs_init(&a);
		float acc[3] = {0.0f, 9.81f, 0.0f};
		float gyr0[3] = {0.0f, 0.0f, 0.0f};
		float mag[3] = {0.0f, -10.0f, -38.0f};
		for (int i = 0; i < 250; i++) {
			hwrx_ahrs_update(&a, acc, gyr0, mag, 0.002f);
		}
		float gyr[3] = {0.0f, 1.0f, 0.0f};
		for (int i = 0; i < 200; i++) {
			hwrx_ahrs_update(&a, acc, gyr, mag, 0.002f);
		}
		hwrx_ahrs_zero_yaw(&a);
		float yaw, pitch, roll;
		hwrx_ahrs_euler_deg(&a, &yaw, &pitch, &roll);
		bool pass = fabsf(yaw) < 0.5f;
		printf("[4] zero_yaw: yaw=%.3f %s\n", (double)yaw, pass ? "PASS" : "FAIL");
		if (!pass) fails++;
	}

	printf("selftest %s (%d failed)\n", fails == 0 ? "OK" : "FAILED", fails);
	return fails == 0 ? 0 : 1;
}

int
main(int argc, char **argv)
{
	const char *mode = (argc > 1) ? argv[1] : "run";
	if (strcmp(mode, "selftest") == 0) {
		return mode_selftest();
	}
	g_log = fopen(g_log_path, "w");
	if (g_log == NULL) {
		/* Installed copy on another drive: the dev log path does not exist,
		 * write the log next to the exe instead. */
		char exe[MAX_PATH] = {0};
		char local[MAX_PATH + 32];
		if (GetModuleFileNameA(NULL, exe, sizeof(exe)) != 0) {
			char *s = strrchr(exe, '\\');
			if (s != NULL) { s[1] = 0; snprintf(local, sizeof(local), "%shwrx-3dof.log", exe); g_log = fopen(local, "w"); }
		}
	}
	if (g_log == NULL) {
		g_log = stderr;
	}
	/* 1225-opt3 C1-b: 1 ms timer resolution. This process polls the glasses IMU
	 * (getRawPose, ~650 Hz) in a Sleep(1) loop; without timeBeginPeriod that
	 * Sleep is one 15.6 ms tick (measured 15.77 ms = 63 Hz), so the AHRS was fed
	 * ~63 samples per second and published at 63 Hz. Requesting 1 ms turns
	 * Sleep(1) into ~2 ms (measured 2.04 ms = 489 Hz). Released by the OS at
	 * process exit. */
	timeBeginPeriod(1);
	if (strcmp(mode, "simulate") == 0) {
		return mode_simulate();
	}
	if (strcmp(mode, "probe") == 0) {
		double secs = (argc > 2) ? atof(argv[2]) : 10.0;
		return mode_probe(secs > 0 ? secs : 10.0);
	}
	if (strcmp(mode, "run") == 0) {
		return mode_run();
	}
	printf("usage: hwrx-3dof.exe [run|simulate|probe [secs]|selftest]\n");
	return 1;
}