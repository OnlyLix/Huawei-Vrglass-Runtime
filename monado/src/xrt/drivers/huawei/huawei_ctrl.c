// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Huawei VR Glass 6DoF kit controller devices.
 * @ingroup drv_huawei
 *
 * The two controllers ride on the 6DoF kit's vendor HID interface
 * (VID 0x12D1, PID 0x3A09, report length 128). That same interface also
 * carries the kit IMU and the camera stream control, so this driver only
 * reads the button and stick bytes out of it.
 *
 * Byte map, measured one key at a time against the real hardware:
 *
 *   left hand
 *     49  bit1   menu
 *     49  bit3   thumbstick click
 *     49  bit4   Y
 *     49  bit5   X
 *     74  bit2   trigger
 *     82  bit4   trigger mirror bit
 *     76  bit2   grip
 *     79, 81     thumbstick X / Y, signed bytes, about +-6 at full deflection
 *
 *   right hand
 *     85  bit1   red ball (system)
 *     85  bit3   thumbstick click
 *     85  bit4   B
 *     85  bit5   A
 *     110 bit2   trigger
 *     118 bit4   trigger mirror bit
 *     112 bit2   grip
 *     115, 117   thumbstick X / Y, signed bytes, same encoding as the left
 *
 * The stick is not an analog axis: the kit reports a quantized direction
 * vector, so both bytes are normalized by the measured full scale.
 */

#include "xrt/xrt_device.h"

#include "os/os_time.h"

#include "math/m_api.h"
#include "math/m_mathinclude.h"

#include "util/u_debug.h"
#include "util/u_device.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/u_var.h"

#include "huawei_interface.h"
#include "huawei_math.h"
#include "hwrx_shm.h"
#include "util/hwrx_ctrl_shm.h"
#include "util/hwrx_ext_shm.h"
#include "util/hwrx_sysui.h"

#include <stdio.h>
#include <stdlib.h>
#include <stddef.h> // offsetof, for the shared block layout

//! Latest head pose in the local frame (defined in huawei_hmd.c, declared in
//! huawei_internal.h). Used by the external 3DoF handheld anchor.
extern struct xrt_pose g_last_head;
extern bool g_last_head_valid;

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#endif


#ifdef _WIN32

#define HW_CTRL_VID 0x12D1
#define HW_CTRL_PID 0x3A09
#define HW_CTRL_REPORT_LEN 128

/*!
 * State shared by both controllers, filled by one reader thread.
 */
struct huawei_ctrl_shared
{
	CRITICAL_SECTION lock;
	HANDLE hid;
	HANDLE thread;
	volatile LONG running;
	bool inited;
	int refcount;
};

struct huawei_ctrl_buttons
{
	// Left hand.
	bool l_trigger;
	bool l_grip;
	bool l_x;
	bool l_y;
	bool l_menu;
	bool l_stick_click;
	float l_sx;
	float l_sy;
	float l_trig_v;

	// Right hand.
	bool r_trigger;
	bool r_grip;
	bool r_a;
	bool r_b;
	bool r_ball;
	bool r_stick_click;
	float r_sx;
	float r_sy;
	float r_trig_v;

	// Set once a frame has been parsed, used by the u_var panel to show that
	// the reader thread is alive. valid/last_ms let the input bridge distinguish
	// a fresh real controller report from stale buttons after the kit is gone.
	bool have_frame;
	bool valid;
	uint32_t frames;
	uint32_t last_ms;
};

static struct huawei_ctrl_shared g_ctrl_shared;
static struct huawei_ctrl_buttons g_ctrl_buttons;
static uint8_t g_ctrl_battery_level[2];
static bool g_ctrl_battery_valid[2];

/*
 * Controller 6DoF poses ride in the same block posehost publishes for the head
 * (layout in hwrx_shm.h, shared with the host so the two cannot drift). Each
 * hand gets a full hwrx_dev_pose: position, orientation, both velocities, the
 * tracking result and the vendor's own timestamp.
 */
#define HW_CTRL_SHM_NAME HWRX_SHM_NAME
#define HW_CTRL_SHM_SIZE HWRX_SHM_SIZE
#define HW_CTRL_SLOT_BASE ((int)offsetof(struct hwrx_shm_block, ctrl))
#define HW_CTRL_SLOT_SIZE ((int)sizeof(struct hwrx_dev_pose))

/*!
 * Haptic request slots, written by the runtime and consumed by the pose
 * service, which hands them to the vendor driver as VREvent haptic events.
 */
#define HW_CTRL_HAP_BASE ((int)offsetof(struct hwrx_shm_block, haptic))
#define HW_CTRL_HAP_SIZE ((int)sizeof(struct hwrx_haptic))

/*!
 * The vendor firmware treats amplitude 0 as "maximum", so a silent pulse has to
 * be sent as this small value instead of zero.
 */
#define HW_CTRL_HAP_MIN_AMP 0.03f
#define HW_CTRL_HAP_MAX_DUR 5.0f
#define HW_CTRL_HAP_DEF_DUR 0.1f

static HANDLE g_pose_map;
static const volatile char *g_pose_view;
static bool g_pose_writable;
static uint64_t g_pose_last_try_ms;

//! Controllers tracked by the pose thread, indexed 0 = left, 1 = right.
static struct huawei_ctrl *g_pose_targets[2];

/* Per-hand grip correction written by the calibration menu (local metres).
 * Defaults baked from the user-verified hwrx.cal.txt (handL/handR); when that
 * file is present its values are loaded over these. */
static struct xrt_vec3 g_hand_off[2] = {
	{-0.0396f, -0.0101f, 0.0028f},
	{-0.0396f, 0.0101f, -0.0028f},
};
static HANDLE g_pose_thread;
static volatile LONG g_pose_running;

/*!
 * Open the pose block lazily; the pose service may start after the driver.
 */
static const volatile char *
hw_ctrl_pose_block(void)
{
	uint64_t now = GetTickCount64();
	if (g_pose_view != NULL) {
		return g_pose_view;
	}
	if (now - g_pose_last_try_ms < 1000) {
		return NULL;
	}
	g_pose_last_try_ms = now;

	g_pose_map = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, HW_CTRL_SHM_NAME);
	if (g_pose_map == NULL) {
		g_pose_map = OpenFileMappingA(FILE_MAP_READ, FALSE, HW_CTRL_SHM_NAME);
		if (g_pose_map == NULL) {
			return NULL;
		}
		g_pose_writable = false;
	} else {
		g_pose_writable = true;
	}
	g_pose_view = (const volatile char *)MapViewOfFile(g_pose_map, FILE_MAP_READ | FILE_MAP_WRITE,
	                                                   0, 0, HW_CTRL_SHM_SIZE);
	if (g_pose_view == NULL) {
		g_pose_view = (const volatile char *)MapViewOfFile(g_pose_map, FILE_MAP_READ, 0, 0,
		                                                   HW_CTRL_SHM_SIZE);
		g_pose_writable = false;
	}
	if (g_pose_view == NULL) {
		CloseHandle(g_pose_map);
		g_pose_map = NULL;
		return NULL;
	}
	fprintf(stderr, "HUAWEI_CTRL pose block attached (%s)\n",
	        g_pose_writable ? "read-write" : "read-only, haptics unavailable");
	fflush(stderr);
	return g_pose_view;
}

/*!
 * Master switch for haptics, so the buzz can be turned off without a rebuild.
 *
 * Disabled when any of these is true:
 *  - environment variable HUAWEI_HAPTIC is "0" or "off"
 *  - file %LOCALAPPDATA%\HuaweiXR\haptic.off exists
 *  - file runtime root\haptic.off exists
 */
static bool
hw_ctrl_haptic_enabled(void)
{
	const char *env = getenv("HUAWEI_HAPTIC");
	if (env != NULL && (env[0] == '0' || env[0] == 'o' || env[0] == 'O')) {
		return false;
	}
	const char *local = getenv("LOCALAPPDATA");
	if (local != NULL && local[0] != '\0') {
		char path[MAX_PATH];
		snprintf(path, sizeof(path), "%s\\HuaweiXR\\haptic.off", local);
		if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
			return false;
		}
	}
	if (GetFileAttributesA("D:\\huawei\\monado\\haptic.off") != INVALID_FILE_ATTRIBUTES) {
		return false;
	}
	return true;
}

/*!
 * Publish one haptic pulse for a controller. The pose service polls the sequence
 * number and forwards amplitude/duration to the vendor driver.
 */
static bool
hw_ctrl_write_haptic(bool left, float amplitude, float duration_s)
{
	const volatile char *v = hw_ctrl_pose_block();
	if (v == NULL || !g_pose_writable) {
		return false;
	}
	if (!(amplitude >= 0.0f)) {
		amplitude = 0.0f;
	}
	if (amplitude > 1.0f) {
		amplitude = 1.0f;
	}
	if (amplitude < HW_CTRL_HAP_MIN_AMP) {
		amplitude = HW_CTRL_HAP_MIN_AMP;
	}
	if (!(duration_s > 0.0f)) {
		duration_s = HW_CTRL_HAP_DEF_DUR;
	}
	if (duration_s > HW_CTRL_HAP_MAX_DUR) {
		duration_s = HW_CTRL_HAP_MAX_DUR;
	}

	volatile char *slot = (volatile char *)v + HW_CTRL_HAP_BASE + (left ? 0 : HW_CTRL_HAP_SIZE);
	float *fields = (float *)(slot + sizeof(int32_t));
	fields[0] = amplitude;
	fields[1] = duration_s;
	_ReadWriteBarrier();
	InterlockedIncrement((volatile LONG *)slot);
	return true;
}

/*!
 * Copy one controller slot, rejecting torn reads. Returns false when the block
 * is not there yet or the slot has never been written.
 */
static bool
hw_ctrl_read_slot(bool left, struct hwrx_dev_pose *out)
{
	const volatile char *v = hw_ctrl_pose_block();
	if (v == NULL) {
		return false;
	}
	int32_t s1 = *(volatile int32_t *)(v + 4);
	if (s1 <= 0) {
		return false;
	}
	const volatile char *slot = v + HW_CTRL_SLOT_BASE + (left ? 0 : HW_CTRL_SLOT_SIZE);

	// The publisher runs at the display rate and bumps the sequence for every
	// controller, so a single pass is often torn. Retry briefly instead of
	// reporting a lost pose.
	for (int attempt = 0; attempt < 6; attempt++) {
		s1 = *(volatile int32_t *)(v + 4);
		memcpy(out, (const void *)slot, sizeof(*out));
		_ReadWriteBarrier();
		int32_t s2 = *(volatile int32_t *)(v + 4);
		if (s1 == s2 && out->tick_ms != 0) {
			/* tick_ms is stamped by the producer (posehost) on every publish.
			 * A slot untouched for over a second means posehost is gone or hung:
			 * drop it so the controller reports "pose lost" instead of staying
			 * "tracked" at a frozen position. */
			if ((uint32_t)((uint32_t)GetTickCount64() - out->tick_ms) > 1000u) {
				return false;
			}
			return true;
		}
		Sleep(0);
	}
	return false;
}

/*!
 * Per axis, per direction full scale. The kit reports a quantized direction
 * vector whose extremes are not symmetric (for example -7 / +5), so dividing
 * by one constant leaves full deflection short of 1.0. The peaks start at the
 * measured values and grow if the user pushes harder, which keeps a full push
 * at exactly 1.0.
 */
struct hw_stick_cal
{
	int32_t pos;
	int32_t neg;
	int64_t t_pos;
	int64_t t_neg;
};

static struct hw_stick_cal g_cal_lx = {5, 6, 0, 0};
static struct hw_stick_cal g_cal_ly = {5, 7, 0, 0};
static struct hw_stick_cal g_cal_rx = {5, 6, 0, 0};
static struct hw_stick_cal g_cal_ry = {5, 6, 0, 0};

// Dead zone shape: a circle around the centre. Everything inside radius
// HW_CTRL_STICK_DZ_IN reads as exactly zero, everything outside
// 1 - HW_CTRL_STICK_DZ_OUT reads as exactly one. Both are configurable at
// runtime through the environment so a calibration tool can drive them later:
//   HUAWEI_STICK_DZ      centre radius      (default 0.31)
//   HUAWEI_STICK_DZ_OUT  outer rim width    (default 0.05)
DEBUG_GET_ONCE_FLOAT_OPTION(huawei_stick_dz_in, "HUAWEI_STICK_DZ", 0.31f)
DEBUG_GET_ONCE_FLOAT_OPTION(huawei_stick_dz_out, "HUAWEI_STICK_DZ_OUT", 0.05f)

// How long a direction may go without reaching the current peak before the
// peak is lowered by one step. Keeps the full scale at what this unit can
// actually reach, instead of a value guessed from another unit.
#define HW_CTRL_PEAK_DECAY_MS 2500

/*!
 * The kit quantizes the stick to whole steps of about 6 counts at full
 * deflection, so a decayed peak below HW_CTRL_PEAK_MIN would make a normal
 * push read as more than 1.0 and a short one read as nearly full. Keep the
 * floor at the value measured on real units, otherwise the centre becomes
 * jumpy and a full push no longer lands on 1.0.
 */
#define HW_CTRL_PEAK_MIN 5

/*!
 * The trigger is not an 8-bit axis on this kit: byte 74 / 110 carries a level
 * from 0 to 4 and nothing in between. The official driver exposes it as a
 * value input, so map the five levels onto an evenly spaced ramp instead of
 * reporting it as a plain button.
 */
#define HW_CTRL_TRIG_MAX 4

// Trigger press threshold: the raw 0..4 level at which the binary trigger
// starts reporting "pressed". Default 2 preserves the old mapping. 0 makes
// it permanently pressed, 4 requires the trigger to be fully pulled.
DEBUG_GET_ONCE_FLOAT_OPTION(huawei_trig_threshold, "HUAWEI_TRIG_THRESHOLD", 2.0f)

static int
hw_ctrl_trig_threshold(void)
{
	int v = (int)(debug_get_float_option_huawei_trig_threshold() + 0.5f);
	if (v < 0) {
		v = 0;
	}
	if (v > HW_CTRL_TRIG_MAX) {
		v = HW_CTRL_TRIG_MAX;
	}
	return v;
}

static void
hw_stick_track(struct hw_stick_cal *cal, int raw, int64_t now_ms)
{
	if (raw > 0) {
		if (raw > cal->pos) {
			cal->pos = raw;
			cal->t_pos = now_ms;
		} else if (now_ms - cal->t_pos > HW_CTRL_PEAK_DECAY_MS) {
			if (cal->pos > HW_CTRL_PEAK_MIN) {
				cal->pos--;
			}
			cal->t_pos = now_ms;
		}
	} else if (raw < 0) {
		int m = -raw;
		if (m > cal->neg) {
			cal->neg = m;
			cal->t_neg = now_ms;
		} else if (now_ms - cal->t_neg > HW_CTRL_PEAK_DECAY_MS) {
			if (cal->neg > HW_CTRL_PEAK_MIN) {
				cal->neg--;
			}
			cal->t_neg = now_ms;
		}
	}
}

static float
hw_stick_axis(int raw, struct hw_stick_cal *cal)
{
	float v;
	if (raw > 0) {
		v = (float)raw / (float)cal->pos;
	} else if (raw < 0) {
		v = (float)raw / (float)cal->neg;
	} else {
		return 0.0f;
	}
	if (v > 1.0f) {
		v = 1.0f;
	} else if (v < -1.0f) {
		v = -1.0f;
	}
	return v;
}

/*!
 * Turn one stick's raw pair into a normalized vector, applying a circular dead
 * zone around the centre and a rim that snaps to full deflection.
 */
static void
hw_stick_apply(int raw_x, int raw_y, struct hw_stick_cal *cal_x, struct hw_stick_cal *cal_y, float *out_x, float *out_y)
{
	float x = hw_stick_axis(raw_x, cal_x);
	float y = hw_stick_axis(raw_y, cal_y);
	float r = sqrtf(x * x + y * y);

	const float dz = debug_get_float_option_huawei_stick_dz_in();
	const float odz = debug_get_float_option_huawei_stick_dz_out();
	const float span = 1.0f - dz - odz;

	if (r <= dz || span <= 0.0f) {
		*out_x = 0.0f;
		*out_y = 0.0f;
		return;
	}

	// Stretch the remaining travel back to the unit circle, keeping the
	// direction the user is pushing in untouched.
	float k = (r - dz) / (r * span);
	float r_new = r * k;
	if (r_new > 1.0f) {
		k = 1.0f / r;
	}

	*out_x = x * k;
	*out_y = y * k;
}

/*!
 * Find and open the kit HID interface. Returns INVALID_HANDLE_VALUE when the
 * kit is not plugged in.
 */
static HANDLE
hw_ctrl_open(void)
{
	GUID guid;
	HidD_GetHidGuid(&guid);

	HDEVINFO devs = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (devs == INVALID_HANDLE_VALUE) {
		return INVALID_HANDLE_VALUE;
	}

	HANDLE out = INVALID_HANDLE_VALUE;
	SP_DEVICE_INTERFACE_DATA did;
	did.cbSize = sizeof(did);

	for (DWORD i = 0; SetupDiEnumDeviceInterfaces(devs, NULL, &guid, i, &did); i++) {
		DWORD need = 0;
		SetupDiGetDeviceInterfaceDetailW(devs, &did, NULL, 0, &need, NULL);
		if (need == 0) {
			continue;
		}

		PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)calloc(1, need);
		if (detail == NULL) {
			continue;
		}
		detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

		if (!SetupDiGetDeviceInterfaceDetailW(devs, &did, detail, need, &need, NULL)) {
			free(detail);
			continue;
		}

		HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
		                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		free(detail);
		if (h == INVALID_HANDLE_VALUE) {
			continue;
		}

		HIDD_ATTRIBUTES attr;
		attr.Size = sizeof(attr);
		if (HidD_GetAttributes(h, &attr) && attr.VendorID == HW_CTRL_VID && attr.ProductID == HW_CTRL_PID) {
			out = h;
			break;
		}
		CloseHandle(h);
	}

	SetupDiDestroyDeviceInfoList(devs);
	return out;
}

static DWORD WINAPI
hw_ctrl_thread(LPVOID param)
{
	(void)param;

	unsigned char buf[HW_CTRL_REPORT_LEN];
	DWORD got = 0;

	// Optional raw report capture, so we can see which bytes of the kit report
	// we are not using yet. HUAWEI_CTRL_RAW points at the dump file (giving a
	// plain "1" uses the default path). Format: tick_ms,128 hex bytes, one
	// line per report.
	FILE *raw = NULL;
	char *raw_env = getenv("HUAWEI_CTRL_RAW");
	if (raw_env != NULL && raw_env[0] != '\0') {
		const char *path = (strcmp(raw_env, "1") == 0) ? "D:\\huawei\\monado\\ctrl_raw.txt" : raw_env;
		if (fopen_s(&raw, path, "w") != 0) {
			raw = NULL;
		} else {
			static char raw_buf[1 << 16];
			setvbuf(raw, raw_buf, _IOFBF, sizeof(raw_buf));
			U_LOG_W("controller raw dump -> %s", path);
		}
	}
	uint32_t raw_frames = 0;
	uint8_t last_battery_log[2] = {0xff, 0xff};

	/* Diagnostics: this reader is the only path that turns the kit's HID
	 * reports into button state, so make it observable. Counters are printed
	 * every 3 s to stderr (-> panel_runtime.log). */
	uint64_t diag_ms = GetTickCount64();
	uint32_t diag_ok = 0, diag_short = 0, diag_fail = 0, diag_consec_fail = 0;
	unsigned long diag_last_err = 0;
	fprintf(stderr, "HUAWEI_CTRL hid reader started handle=%p\n", (void *)g_ctrl_shared.hid);
	fflush(stderr);

	while (g_ctrl_shared.running) {
		if (!ReadFile(g_ctrl_shared.hid, buf, HW_CTRL_REPORT_LEN, &got, NULL)) {
			DWORD err = GetLastError();
			diag_last_err = (unsigned long)err;
			diag_fail++;
			diag_consec_fail++;
			if (diag_consec_fail == 1 || diag_consec_fail == 20) {
				fprintf(stderr, "HUAWEI_CTRL hid read failed err=%lu consec=%u\n", diag_last_err,
				        diag_consec_fail);
				fflush(stderr);
			}
			/* A stale handle (kit re-enumerated by an unplug/replug or a USB
			 * reset) fails forever: close it and look the device up again. */
			if (diag_consec_fail >= 20) {
				CloseHandle(g_ctrl_shared.hid);
				g_ctrl_shared.hid = hw_ctrl_open();
				if (g_ctrl_shared.hid != INVALID_HANDLE_VALUE) {
					diag_consec_fail = 0;
					fprintf(stderr, "HUAWEI_CTRL hid reopened handle=%p\n", (void *)g_ctrl_shared.hid);
					fflush(stderr);
				} else {
					Sleep(500);
				}
				continue;
			}
			Sleep(20);
			continue;
		}
		diag_consec_fail = 0;
		if (got < HW_CTRL_REPORT_LEN) {
			diag_short++;
			/* Never spin on short reads: the old loop turned a 0-byte read
			 * into a 100 % CPU busy loop that also never updated buttons. */
			Sleep(1);
			continue;
		}
		diag_ok++;

		if (raw != NULL) {
			static const char hexd[] = "0123456789abcdef";
			char line[512];
			int n = 0;
			unsigned long long ms = (unsigned long long)GetTickCount64();
			n = sprintf_s(line, sizeof(line), "%llu,", ms);
			for (int i = 0; i < HW_CTRL_REPORT_LEN; i++) {
				line[n++] = hexd[(buf[i] >> 4) & 0xF];
				line[n++] = hexd[buf[i] & 0xF];
			}
			line[n++] = '\n';
			fwrite(line, 1, (size_t)n, raw);
			if ((++raw_frames % 200) == 0) {
				fflush(raw);
			}
		}

		struct huawei_ctrl_buttons b = {0};

		/* Per-hand presence/capacity byte: 100 while that controller is awake,
		 * 0 once its battery is pulled or it goes to sleep. When a hand is
		 * asleep the kit keeps streaming the same 128-byte frame with a hash
		 * block in its offsets; parsing button bits / sticks from that block
		 * produces phantom menu presses, trigger clicks and stick pushes. */
		bool l_present = buf[72] >= 1 && buf[72] <= 100;
		bool r_present = buf[108] >= 1 && buf[108] <= 100;
		int trig_th = hw_ctrl_trig_threshold();

		// Left hand.
		// Byte 74 carries a 0..4 trigger level, not a bit: the low nibble is
		// the level and bit 2 is the "past the press threshold" bit the old
		// mapping used. Keep both, level wins.
		if (l_present) {
			int l_trig_lvl = (int)(buf[74] & 0x07);
			if (l_trig_lvl > HW_CTRL_TRIG_MAX) {
				l_trig_lvl = HW_CTRL_TRIG_MAX;
			}
			b.l_trig_v = (float)l_trig_lvl / (float)HW_CTRL_TRIG_MAX;
			b.l_trigger = (l_trig_lvl >= trig_th) || ((buf[82] & 0x10) != 0);
			b.l_grip = (buf[76] & 0x04) != 0;
			b.l_x = (buf[49] & 0x20) != 0;
			b.l_y = (buf[49] & 0x10) != 0;
			b.l_menu = (buf[49] & 0x02) != 0;
			b.l_stick_click = (buf[49] & 0x08) != 0;
		}
		int64_t now_ms = (int64_t)GetTickCount64();
		int lx = l_present ? (int)(int8_t)buf[79] : 0;
		int ly = l_present ? (int)(int8_t)buf[81] : 0;
		int rx = r_present ? (int)(int8_t)buf[115] : 0;
		int ry = r_present ? (int)(int8_t)buf[117] : 0;
		// The kit quantizes the stick to a small direction vector: a real full
		// deflection never exceeds about +-7 counts. When the controllers are
		// asleep the kit keeps streaming its 1 kHz frame with a hash block in
		// the same offset range, and those bytes (e.g. -23 / -109) used to be
		// read as a permanent full push on the left stick. Anything outside a
		// plausible stick range is not stick data, so treat it as centred.
		if (lx < -8 || lx > 8) lx = 0;
		if (ly < -8 || ly > 8) ly = 0;
		if (rx < -8 || rx > 8) rx = 0;
		if (ry < -8 || ry > 8) ry = 0;
		if (l_present) {
			hw_stick_track(&g_cal_lx, lx, now_ms);
			hw_stick_track(&g_cal_ly, ly, now_ms);
		}
		if (r_present) {
			hw_stick_track(&g_cal_rx, rx, now_ms);
			hw_stick_track(&g_cal_ry, ry, now_ms);
		}
		b.l_sx = 0.0f;
		b.l_sy = 0.0f;
		if (l_present) {
			hw_stick_apply(lx, ly, &g_cal_lx, &g_cal_ly, &b.l_sx, &b.l_sy);
		}

		// Right hand.
		if (r_present) {
			int r_trig_lvl = (int)(buf[110] & 0x07);
			if (r_trig_lvl > HW_CTRL_TRIG_MAX) {
				r_trig_lvl = HW_CTRL_TRIG_MAX;
			}
			b.r_trig_v = (float)r_trig_lvl / (float)HW_CTRL_TRIG_MAX;
			b.r_trigger = (r_trig_lvl >= trig_th) || ((buf[118] & 0x10) != 0);
			b.r_grip = (buf[112] & 0x04) != 0;
			b.r_a = (buf[85] & 0x20) != 0;
			b.r_b = (buf[85] & 0x10) != 0;
			b.r_ball = (buf[85] & 0x02) != 0;
			b.r_stick_click = (buf[85] & 0x08) != 0;
		}
		// The red ball is passed straight through to the application as its
		// menu/system button. No runtime-side long-press action: calibration /
		// recenter is only triggered from the runtime menu (HWRX_CMD_RECENTER).
		b.r_sx = 0.0f;
		b.r_sy = 0.0f;
		if (r_present) {
			hw_stick_apply(rx, ry, &g_cal_rx, &g_cal_ry, &b.r_sx, &b.r_sy);
		}

		EnterCriticalSection(&g_ctrl_shared.lock);
		b.have_frame = true;
		b.valid = true;
		b.last_ms = (uint32_t)GetTickCount64();
		b.frames = g_ctrl_buttons.frames + 1;
		g_ctrl_buttons = b;
		/* Each hand's block ends with two bytes: presence/capacity at
		 * buf[72]/buf[108] (100 while the controller is active, 0 once its
		 * battery is pulled or it goes to sleep) and remaining charge at
		 * buf[73]/buf[109] (90, matching Huawei PC VR Assistant's L 90% / R 90%).
		 * Verified 2026-12-26: pulling the left battery leaves buf[72]=0 and
		 * buf[73]=90 while the official assistant shows "未连接"; both fields
		 * also read 0/90 while asleep. Gate on 72/108 first so a missing or
		 * sleeping controller is never reported as 90%. Accept 1..100 only. */
		g_ctrl_battery_level[0] = buf[73];
		g_ctrl_battery_level[1] = buf[109];
		g_ctrl_battery_valid[0] = buf[72] >= 1 && buf[72] <= 100 && buf[73] >= 1 && buf[73] <= 100;
		g_ctrl_battery_valid[1] = buf[108] >= 1 && buf[108] <= 100 && buf[109] >= 1 && buf[109] <= 100;
		bool bv0 = g_ctrl_battery_valid[0];
		bool bv1 = g_ctrl_battery_valid[1];
		uint8_t bl = buf[73];
		uint8_t br = buf[109];
		LeaveCriticalSection(&g_ctrl_shared.lock);
		if ((bv0 || bv1) &&
		    (last_battery_log[0] != (bv0 ? bl : 0) || last_battery_log[1] != (bv1 ? br : 0))) {
			last_battery_log[0] = bv0 ? bl : 0;
			last_battery_log[1] = bv1 ? br : 0;
			fprintf(stderr, "HUAWEI_CTRL battery left=%u%%%s right=%u%%%s (bytes 72/73=%u/%u 108/109=%u/%u)\n",
			        (unsigned)bl, bv0 ? "" : "(invalid)", (unsigned)br, bv1 ? "" : "(invalid)",
			        (unsigned)buf[72], (unsigned)buf[73], (unsigned)buf[108], (unsigned)buf[109]);
			fflush(stderr);
		}

		{
			uint64_t nowd = GetTickCount64();
			if (nowd - diag_ms >= 3000) {
				diag_ms = nowd;
				fprintf(stderr,
				        "HUAWEI_CTRL hid diag ok=%u short=%u fail=%u err=%lu got=%lu "
				        "b49=%02x b74=%02x b76=%02x b85=%02x b110=%02x b112=%02x\n",
				        diag_ok, diag_short, diag_fail, diag_last_err, (unsigned long)got, buf[49], buf[74],
				        buf[76], buf[85], buf[110], buf[112]);
				fflush(stderr);
				diag_ok = 0;
				diag_short = 0;
				diag_fail = 0;
			}
		}
	}

	return 0;
}

static void
hw_ctrl_start(void)
{
	if (!g_ctrl_shared.inited) {
		InitializeCriticalSection(&g_ctrl_shared.lock);
		g_ctrl_shared.inited = true;
		g_ctrl_shared.hid = INVALID_HANDLE_VALUE;
		g_ctrl_shared.thread = NULL;
		g_ctrl_shared.running = 0;
	}

	if (g_ctrl_shared.refcount++ > 0) {
		return;
	}

	g_ctrl_shared.hid = hw_ctrl_open();
	if (g_ctrl_shared.hid == INVALID_HANDLE_VALUE) {
		return;
	}

	g_ctrl_shared.running = 1;
	g_ctrl_shared.thread = CreateThread(NULL, 0, hw_ctrl_thread, NULL, 0, NULL);
}

static void
hw_ctrl_stop(void)
{
	if (g_ctrl_shared.refcount <= 0) {
		return;
	}
	if (--g_ctrl_shared.refcount > 0) {
		return;
	}

	g_ctrl_shared.running = 0;
	if (g_ctrl_shared.hid != INVALID_HANDLE_VALUE) {
		CancelIoEx(g_ctrl_shared.hid, NULL);
	}
	if (g_ctrl_shared.thread != NULL) {
		WaitForSingleObject(g_ctrl_shared.thread, 1000);
		CloseHandle(g_ctrl_shared.thread);
		g_ctrl_shared.thread = NULL;
	}
	if (g_ctrl_shared.hid != INVALID_HANDLE_VALUE) {
		CloseHandle(g_ctrl_shared.hid);
		g_ctrl_shared.hid = INVALID_HANDLE_VALUE;
	}
}

static bool
hw_ctrl_available(void)
{
	return g_ctrl_shared.hid != INVALID_HANDLE_VALUE;
}

/*!
 * Probe the kit HID interface without starting the reader thread. Used by the
 * prober to decide whether to expose the two controllers at all.
 */
bool
huawei_ctrl_kit_present(void)
{
	if (g_ctrl_shared.inited) {
		return g_ctrl_shared.hid != INVALID_HANDLE_VALUE;
	}

	HANDLE h = hw_ctrl_open();
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	CloseHandle(h);
	return true;
}

/*!
 * Optional external 3DoF handheld enabled for this session. run_runtime.ps1
 * maps cf20.enabled in hwrx.config.json to HWRX_CF20_ENABLE (1/0) before
 * starting monado-service; when the variable is absent (manual testing), a
 * live Local\HuaweiXR_ExtInput block from hwrx-fusion.exe also counts.
 */
bool
huawei_cf20_enabled(void)
{
	char buf[32] = {0};
	size_t len = 0;
	if (getenv_s(&len, buf, sizeof(buf), "HWRX_CF20_ENABLE") == 0 && len > 0) {
		return buf[0] == '1' || buf[0] == 't' || buf[0] == 'T' || buf[0] == 'y' ||
		       buf[0] == 'Y';
	}
	HANDLE h = OpenFileMappingA(FILE_MAP_READ, FALSE, HWREXT_SHM_NAME);
	if (h == NULL) {
		return false;
	}
	struct hwrx_ext_shm *v =
	    (struct hwrx_ext_shm *)MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(*v));
	bool ok = v != NULL && v->magic == HWREXT_SHM_MAGIC && v->version == HWREXT_SHM_VERSION;
	if (v != NULL) {
		UnmapViewOfFile(v);
	}
	CloseHandle(h);
	return ok;
}

/*!
 * Live kit-connected check: the mode switch between 6DoF (kit plugged in) and
 * glasses-only 3DoF (kit absent). Unlike huawei_ctrl_kit_present() this keeps
 * re-enumerating the HID interface, so an unplug while the runtime is running
 * is noticed too.
 *
 * Presence is reported at once, but an absent report is held for
 * HWRX_KIT_ABSENT_HOLD_MS. While the plug makes contact the USB device
 * re-enumerates and the HID interface vanishes for a second or two at a time;
 * without the hold each bounce flipped the tracking mode
 * 6DoF -> 3DoF -> 6DoF, restarted posehost, re-pinned the reference and reset
 * the CF20 origin again (8 recenter pushes in 18 s during the 2026-12-25
 * hotplug test). A real unplug still switches to 3DoF after the hold.
 *
 * 1225-opt3 C2 (OPT-007): the enumeration (SetupDi + CreateFileW, 1-10 ms)
 * used to run on whichever thread's call happened to be the first after the
 * 1 s cache expired - the frame thread (huawei_hmd_get_tracked_pose), the
 * 10 ms controller pose thread and the floor thread all call this. Now a
 * dedicated thread owns the probe (same ~1 s cadence, same hold logic) and
 * every caller only reads one aligned word.
 */
#define HWRX_KIT_ABSENT_HOLD_MS 4000u

static volatile LONG g_kit_connected = 0;   //!< 0 = absent, 1 = present (after hold).
static volatile LONG g_kit_probe_state = 0; //!< 0 = idle, 1 = first probe running, 2 = thread owns it.

static LONG
hw_ctrl_probe_kit_once(void)
{
	HANDLE h = hw_ctrl_open();
	if (h != INVALID_HANDLE_VALUE) {
		CloseHandle(h);
		return 1;
	}
	return 0;
}

static DWORD WINAPI
hw_ctrl_kit_probe_thread(LPVOID param)
{
	(void)param;
	bool last = g_kit_connected != 0;
	uint64_t absent_since_ms = 0;
	for (;;) {
		bool present = hw_ctrl_probe_kit_once() != 0;
		if (present) {
			last = true;
			absent_since_ms = 0;
		} else if (!last) {
			/* Never seen present yet: stay absent. */
		} else if (absent_since_ms == 0) {
			/* First miss: start the hold, keep reporting connected. */
			absent_since_ms = GetTickCount64();
		} else if (GetTickCount64() - absent_since_ms >= HWRX_KIT_ABSENT_HOLD_MS) {
			last = false;
			absent_since_ms = 0;
		}
		InterlockedExchange(&g_kit_connected, last ? 1 : 0);
		/* ~1 s between probes, the cadence the old 1 s cache had. The probe
		 * itself costs a few ms, so 950 ms keeps the period close to 1 s. */
		Sleep(950);
	}
	return 0;
}

bool
huawei_kit_connected(void)
{
	if (InterlockedCompareExchange(&g_kit_probe_state, 1, 0) == 0) {
		/* First call in the process: probe once synchronously so callers do not
		 * see a false "absent" during startup, then hand polling to the thread. */
		InterlockedExchange(&g_kit_connected, hw_ctrl_probe_kit_once());
		if (CreateThread(NULL, 0, hw_ctrl_kit_probe_thread, NULL, 0, NULL) == NULL) {
			/* No thread available: behave like the old on-demand probe and
			 * retry the thread on the next call. */
			InterlockedExchange(&g_kit_probe_state, 0);
		} else {
			InterlockedExchange(&g_kit_probe_state, 2);
		}
	} else {
		/* Another thread holds the one-time startup probe: wait for it (bounded)
		 * instead of reporting a premature "absent". */
		for (int i = 0; i < 1000 && g_kit_probe_state == 1; i++) {
			Sleep(1);
		}
	}
	return g_kit_connected != 0;
}

/*!
 * True when the 6DoF kit is plugged in AND at least one kit controller is
 * actually awake: its pose slot must be fresh (posehost is still publishing)
 * and carry a real 6DoF fix. A plugged kit whose controllers went to sleep
 * keeps the HID handle open and keeps streaming empty frames, so
 * huawei_kit_connected() alone would wrongly mask the CF20 fallback handheld.
 * A short 5 s hold avoids flipping sources during a brief tracking loss; once
 * the kit controllers wake up they take priority again immediately.
 */
/*!
 * Per-hand variant of huawei_kit_controllers_active(): true only while THAT
 * kit controller is awake and publishing a valid 6DoF pose. The CF20 fills in
 * for whichever hand slot the kit is not currently driving, so a sleeping or
 * missing kit hand never blocks the external handheld (all handhelds are
 * equivalent once the kit can sleep).
 */
static bool
huawei_kit_controller_active(bool left)
{
	if (!huawei_kit_connected()) {
		return false;
	}
	if (hw_ctrl_pose_block() == NULL) {
		/* Pose service not up yet: keep kit priority until it can be judged. */
		return true;
	}
	struct hwrx_dev_pose slot;
	memset(&slot, 0, sizeof(slot));
	return hw_ctrl_read_slot(left, &slot) && (slot.flags & HWRX_F_POSE_VALID) != 0 && slot.result == 200;
}

bool
huawei_kit_controllers_active(void)
{
	return huawei_kit_controller_active(true) || huawei_kit_controller_active(false);
}
#else // !_WIN32

static void
hw_ctrl_start(void)
{}

static void
hw_ctrl_stop(void)
{}

static bool
hw_ctrl_available(void)
{
	return false;
}

bool
huawei_ctrl_kit_present(void)
{
	return false;
}

bool
huawei_cf20_enabled(void)
{
	return false;
}

bool
huawei_kit_connected(void)
{
	return false;
}

bool
huawei_kit_controllers_active(void)
{
	return false;
}
#endif // _WIN32


/*
 *
 * Controller devices.
 *
 */

struct huawei_ctrl
{
	struct xrt_device base;
	bool left;
	struct xrt_pose grip_pose;
	//! Fixed rotation that turns the grip pose into the aim (pointer) pose.
	struct xrt_quat aim_offset;
	//! Vendor velocity of the last sample, already in our local frame.
	bool has_vel;
	struct xrt_vec3 lin_vel;
	struct xrt_vec3 ang_vel;
	//! Vendor timestamp of the sample behind grip_pose, used to extrapolate.
	int64_t pose_ns;
	//! Vendor tracking result of that sample.
	uint32_t vendor_result;
	enum u_logging_level log_level;

	// Live copies of our own fields, kept for the u_var debug panel so the
	// buttons can be checked without an OpenXR client.
	bool dbg_trigger;
	bool dbg_grip;
	bool dbg_primary;
	bool dbg_secondary;
	bool dbg_stick_click;
	bool dbg_menu;
	bool dbg_system;
	struct xrt_vec2 dbg_stick;

	// Last reported button mask, used to log only on edges.
	uint32_t last_mask;

	//! True when the last sample had a usable 6DoF pose from the tracking kit.
	bool pose_tracked;
	//! True when pose_tracked comes from the external 3DoF input helper
	//! (fixed-position controller): orientation tracked, position synthetic.
	bool pose_source_cf20;

	//! When the current tracking run started, used to debounce short dropouts.
	uint64_t pose_lost_since_ms;

	//! Accumulated vendor re-anchor offset, so a SLAM jump does not teleport the hand.
	struct xrt_vec3 rb_offset;
	//! Previous raw vendor position, for jump detection.
	float prev_raw[3];
	bool has_prev_raw;
};

enum hw_ctrl_input_index
{
	HW_CTRL_GRIP = 0,
	HW_CTRL_AIM,
	HW_CTRL_PALM,
	HW_CTRL_TRIGGER,
	HW_CTRL_TRIGGER_TOUCH,
	HW_CTRL_SQUEEZE,
	HW_CTRL_STICK,
	HW_CTRL_STICK_CLICK,
	HW_CTRL_STICK_TOUCH,
	HW_CTRL_PRIMARY,
	HW_CTRL_PRIMARY_TOUCH,
	HW_CTRL_SECONDARY,
	HW_CTRL_SECONDARY_TOUCH,
	HW_CTRL_MENU,
	HW_CTRL_SYSTEM,
	/* Mirror slots with khr/generic_controller enum names. They carry the same
	 * values as the Touch slots above; when the runtime is switched to Generic
	 * mode (menu: 手柄模式) the resolver binds the generic profile against
	 * these, while Touch mode keeps reading the Touch slots. */
	HW_CTRL_G_GRIP,
	HW_CTRL_G_AIM,
	HW_CTRL_G_GRIP_SURFACE,
	HW_CTRL_G_TRIGGER,
	HW_CTRL_G_SQUEEZE,
	HW_CTRL_G_STICK,
	HW_CTRL_G_STICK_CLICK,
	HW_CTRL_G_PRIMARY,
	HW_CTRL_G_SECONDARY,
	HW_CTRL_G_MENU,
	HW_CTRL_G_SYSTEM,
	HW_CTRL_INPUT_COUNT,
};

DEBUG_GET_ONCE_LOG_OPTION(huawei_ctrl_log, "HUAWEI_LOG", U_LOGGING_INFO)

#define CTRL_TRACE(hc, ...) U_LOG_XDEV_IFL_T(&hc->base, hc->log_level, __VA_ARGS__)
#define CTRL_INFO(hc, ...) U_LOG_XDEV_IFL_I(&hc->base, hc->log_level, __VA_ARGS__)

static inline struct huawei_ctrl *
huawei_ctrl(struct xrt_device *xdev)
{
	return (struct huawei_ctrl *)xdev;
}

static void
huawei_ctrl_destroy(struct xrt_device *xdev)
{
	struct huawei_ctrl *hc = huawei_ctrl(xdev);

	hw_ctrl_stop();

#ifdef _WIN32
	g_pose_targets[hc->left ? 0 : 1] = NULL;
#endif

	u_var_remove_root(hc);
	u_device_free(&hc->base);
}

#ifdef _WIN32

/*
 * Optional external 3DoF handheld input (CF20 over BLE, published by
 * tools/fusion/hwrx-fusion.exe in Local\HuaweiXR_ExtInput).
 *
 * Priority rule: the 6DoF kit wins while connected AND its controllers are awake
 * (huawei_kit_controllers_active()). Kit absent or controllers asleep -> CF20. The helper
 * reports orientation relative to its recenter origin; the driver anchors the
 * hand at head position + head-yaw * configured offset and aligns the hand's
 * initial heading with the head yaw captured at the recenter edge, matching
 * the reference CF20 SteamVR driver without ever claiming 6DoF.
 */
struct hw_ext_snapshot
{
	bool connected;
	uint32_t source;
	uint32_t role;
	uint32_t caps;    //!< HWREXT_CAP_* advertised by the active device profile.
	uint32_t buttons; //!< Logical mask already mapped by the active profile.
	uint32_t phys_buttons; //!< 6DoF physical button mask (CF20), 0 if unused.
	float trigger;
	float stick[2];
	bool quat_valid;
	struct xrt_quat q;
	uint32_t gen;
	float off[3];
	float deadzone;
	char id[HWREXT_ID_LEN];
	char profile[HWREXT_PROFILE_LEN];
};

struct hw_ext_ctx
{
	HANDLE map;
	struct hwrx_ext_shm *view;
	bool writable; //!< map has write access, so recenter_req can be bumped
	uint64_t last_try_ms;
	uint32_t last_gen;
	struct xrt_quat heading;
	bool heading_valid;
	uint64_t last_log_ms;
	bool recenter_gen_valid;
	uint32_t last_sysui_gen;
};

static struct hw_ext_ctx g_ext;

static bool
hw_ext_open(void)
{
	if (g_ext.map == NULL) {
		uint64_t now = GetTickCount64();
		if (now - g_ext.last_try_ms < 500) {
			return false;
		}
		g_ext.last_try_ms = now;
		/* Write access is needed to ask hwrx-fusion.exe for an origin reset on
		 * the in-headset recenter; fall back to read-only if the helper created
		 * the block read-only for us. */
		HANDLE h = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, HWREXT_SHM_NAME);
		DWORD access = FILE_MAP_ALL_ACCESS;
		if (h == NULL) {
			h = OpenFileMappingA(FILE_MAP_READ, FALSE, HWREXT_SHM_NAME);
			access = FILE_MAP_READ;
		}
		if (h == NULL) {
			return false;
		}
		struct hwrx_ext_shm *v =
		    (struct hwrx_ext_shm *)MapViewOfFile(h, access, 0, 0, sizeof(*v));
		if (v == NULL) {
			CloseHandle(h);
			return false;
		}
		g_ext.map = h;
		g_ext.view = v;
		g_ext.writable = (access == FILE_MAP_ALL_ACCESS);
		g_ext.last_gen = 0;
		g_ext.heading_valid = false;
	}
	struct hwrx_ext_shm *v = g_ext.view;
	return v != NULL && v->magic == HWREXT_SHM_MAGIC && v->version == HWREXT_SHM_VERSION;
}

static void
hw_ext_drop_map(void)
{
	if (g_ext.view != NULL) {
		UnmapViewOfFile(g_ext.view);
		g_ext.view = NULL;
	}
	if (g_ext.map != NULL) {
		CloseHandle(g_ext.map);
		g_ext.map = NULL;
	}
	g_ext.writable = false;
	g_ext.last_gen = 0;
	g_ext.heading_valid = false;
}

static bool
hw_ext_read_ex(bool left, bool strict_role, struct hw_ext_snapshot *s)
{
	memset(s, 0, sizeof(*s));
	if (!hw_ext_open()) {
		return false;
	}
	struct hwrx_ext_shm *v = g_ext.view;
	uint32_t now = (uint32_t)GetTickCount64();
	if ((uint32_t)(now - v->tick_ms) > 5000u) {
		// Dispatcher is gone or wedged: drop the mapping so a restarted
		// helper gets picked up on the next call.
		hw_ext_drop_map();
		return false;
	}

	// Tear-free read of the live offset/deadzone edited by the control centre.
	s->off[0] = HWREXT_DEFAULT_OFF_RIGHT;
	s->off[1] = HWREXT_DEFAULT_OFF_UP;
	s->off[2] = HWREXT_DEFAULT_OFF_FORWARD;
	s->deadzone = HWREXT_DEFAULT_DEADZONE;
	uint32_t s1 = v->cfg_seq;
	if ((s1 & 1u) == 0u && s1 != 0u) {
		float o0 = v->offset[0], o1 = v->offset[1], o2 = v->offset[2];
		float dz = v->deadzone;
		uint32_t s2 = v->cfg_seq;
		if (s1 == s2) {
			s->off[0] = o0;
			s->off[1] = o1;
			s->off[2] = o2;
			if (dz >= 0.0f && dz <= 0.9f) {
				s->deadzone = dz;
			}
		}
	}

	uint32_t want_role = left ? HWREXT_ROLE_LEFT : HWREXT_ROLE_RIGHT;
	int pick = -1;
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		const struct hwrx_ext_device *d = &v->dev[i];
		if (!d->active || !d->connected) {
			continue;
		}
		if (strict_role ? (d->role != want_role) : (d->source != HWREXT_SOURCE_CF20_BLE)) {
			continue;
		}
		if ((uint32_t)(now - d->tick_ms) > 3000u) {
			continue;
		}
		pick = i;
		break;
	}
	if (pick < 0) {
		return false;
	}
	const struct hwrx_ext_device *d = &v->dev[pick];
	s->connected = true;
	s->source = d->source;
	s->role = d->role;
	s->caps = d->caps;
	s->buttons = d->buttons;
	s->phys_buttons = d->phys_buttons;
	s->trigger = d->trigger;
	s->stick[0] = d->stick[0];
	s->stick[1] = d->stick[1];
	if (d->quat_valid) {
		s->quat_valid = true;
		s->q.x = d->quat[0];
		s->q.y = d->quat[1];
		s->q.z = d->quat[2];
		s->q.w = d->quat[3];
		math_quat_normalize(&s->q);
	}
	s->gen = v->recenter_gen;
	strncpy_s(s->id, sizeof(s->id), d->id, _TRUNCATE);
	strncpy_s(s->profile, sizeof(s->profile), d->profile, _TRUNCATE);
	return true;
}

//! Fresh snapshot for the hand this controller represents (role-based).
static bool
hw_ext_input_snapshot(bool left, struct hw_ext_snapshot *s)
{
	return hw_ext_read_ex(left, true, s);
}

//! CF20 snapshot regardless of its assigned role, for cross-hand buttons.
static bool
hw_ext_cf20_snapshot(struct hw_ext_snapshot *s)
{
	return hw_ext_read_ex(false, false, s);
}

//! OR a CF20 physical-button mask into the 6DoF kit button state.
static void
hw_ctrl_buttons_add_phys(const struct hw_ext_snapshot *cf, struct huawei_ctrl_buttons *b)
{
	if (cf == NULL) {
		return;
	}
	const uint32_t p = cf->phys_buttons;
	if ((p & HWREXT_PBTN_L_TRIGGER) != 0) { b->l_trigger = true; if (cf->trigger > b->l_trig_v) b->l_trig_v = cf->trigger; }
	if ((p & HWREXT_PBTN_L_GRIP) != 0) b->l_grip = true;
	if ((p & HWREXT_PBTN_L_X) != 0) b->l_x = true;
	if ((p & HWREXT_PBTN_L_Y) != 0) b->l_y = true;
	if ((p & HWREXT_PBTN_L_STICK) != 0) b->l_stick_click = true;
	if ((p & HWREXT_PBTN_L_MENU) != 0) b->l_menu = true;
	if ((p & HWREXT_PBTN_R_TRIGGER) != 0) { b->r_trigger = true; if (cf->trigger > b->r_trig_v) b->r_trig_v = cf->trigger; }
	if ((p & HWREXT_PBTN_R_GRIP) != 0) b->r_grip = true;
	if ((p & HWREXT_PBTN_R_A) != 0) b->r_a = true;
	if ((p & HWREXT_PBTN_R_B) != 0) b->r_b = true;
	if ((p & HWREXT_PBTN_R_STICK) != 0) b->r_stick_click = true;
	if ((p & HWREXT_PBTN_R_BALL) != 0) b->r_ball = true;
	// Trigger is digital on CF20; some profiles leave the analog field at 0.
	if (b->l_trigger && b->l_trig_v <= 0.0f) b->l_trig_v = 1.0f;
	if (b->r_trigger && b->r_trig_v <= 0.0f) b->r_trig_v = 1.0f;
}

static void
hw_ext_refresh_pose(struct huawei_ctrl *hc)
{
	/* In-headset recenter (menu long-press / home long-press, Ctrl+Alt+R) re-pins
	 * the HMD heading. The CF20 orientation is relative to its own origin, so ask
	 * hwrx-fusion.exe to drop that origin at the same moment: the attitude the
	 * controller has right now becomes "wand pointing forward", exactly like the
	 * 6DoF kit hand, whose orientation lives in the freshly re-pinned world
	 * frame. Without this the CF20 ray stays anchored to whatever attitude the
	 * controller happened to have when the helper connected. */
	if (hw_ext_open() && g_ext.writable) {
		uint32_t sgen = hwrx_sysui_recenter_generation();
		if (!g_ext.recenter_gen_valid) {
			g_ext.recenter_gen_valid = true;
			g_ext.last_sysui_gen = sgen;
		} else if (sgen != g_ext.last_sysui_gen) {
			g_ext.last_sysui_gen = sgen;
			InterlockedIncrement((volatile LONG *)&g_ext.view->recenter_req);
			fprintf(stderr, "HUAWEI_CTRL CF20: runtime recenter gen=%u -> fusion origin reset requested\n",
			        (unsigned)sgen);
			fflush(stderr);
		}
	}
	struct hw_ext_snapshot s;
	bool have = hw_ext_input_snapshot(hc->left, &s);
	// Buttons-only devices (e.g. XInput gamepads without IMU) advertise no
	// orientation capability; synthesize a fixed hand pose in front of the
	// head (position = head + yaw * offset, orientation = current head yaw)
	// so their buttons still drive a usable controller. Devices that claim
	// orientation but have no valid quaternion yet keep waiting.
	bool synth_fixed_orientation = have && !s.quat_valid && (s.caps & HWREXT_CAP_ORIENTATION) == 0;
	if (!have || (!s.quat_valid && !synth_fixed_orientation) || !g_last_head_valid) {
		if (hc->pose_tracked && hc->pose_source_cf20) {
			fprintf(stderr, "HUAWEI_CTRL CF20 %s 3DoF pose lost\n", hc->left ? "L" : "R");
			fflush(stderr);
			hc->pose_tracked = false;
			hc->pose_source_cf20 = false;
		}
		return;
	}

	// Capture the head yaw on the recenter edge (helper increments gen when it
	// sets a new origin) so "controller pointing forward" means world forward.
	if (s.gen != g_ext.last_gen) {
		g_ext.last_gen = s.gen;
		hw_yaw_only(&g_last_head.orientation, &g_ext.heading);
		g_ext.heading_valid = true;
	}

	// Position: head position + head-yaw * (right, up, forward) in OpenXR axes.
	struct xrt_quat head_yaw;
	hw_yaw_only(&g_last_head.orientation, &head_yaw);
	struct xrt_vec3 off_local = {s.off[0], s.off[1], -s.off[2]};
	struct xrt_vec3 off_world;
	hw_quat_rotate(&head_yaw, &off_local, &off_world);

	struct xrt_pose pose;
	pose.position.x = g_last_head.position.x + off_world.x;
	pose.position.y = g_last_head.position.y + off_world.y;
	pose.position.z = g_last_head.position.z + off_world.z;

	struct xrt_quat qout;
	if (synth_fixed_orientation) {
		qout = head_yaw;
	} else if (g_ext.heading_valid) {
		hw_quat_mul(&g_ext.heading, &s.q, &qout);
		math_quat_normalize(&qout);
	} else {
		qout = s.q;
	}
	pose.orientation = qout;

	hc->grip_pose = pose;
	hc->pose_ns = 0;
	hc->has_vel = false;
	hc->vendor_result = 200;
	if (!hc->pose_tracked || !hc->pose_source_cf20) {
		fprintf(stderr, "HUAWEI_CTRL CF20 %s 3DoF pose acquired (fixed offset %.2f/%.2f/%.2f)\n",
		        hc->left ? "L" : "R", (double)s.off[0], (double)s.off[1], (double)s.off[2]);
		fflush(stderr);
	}
	hc->pose_tracked = true;
	hc->pose_source_cf20 = true;
	hc->pose_lost_since_ms = 0;

	uint64_t now = GetTickCount64();
	if (now - g_ext.last_log_ms > 5000) {
		g_ext.last_log_ms = now;
		fprintf(stderr,
		        "HUAWEI_CTRL CF20 %s pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.4f) "
		        "buttons=0x%02x stick=(%.2f %.2f)\n",
		        hc->left ? "L" : "R", pose.position.x, pose.position.y, pose.position.z,
		        pose.orientation.x, pose.orientation.y, pose.orientation.z,
		        pose.orientation.w, (unsigned)s.buttons, (double)s.stick[0],
		        (double)s.stick[1]);
		fflush(stderr);
	}
}

#else

static void
hw_ext_refresh_pose(struct huawei_ctrl *hc)
{
	(void)hc;
}

#endif

/* Per-hand calibration correction published by the runtime control channel
 * (overlay menu -> hwrx_ctrl.c -> Local\HuaweiXR_Ctrl). Returns 1 when the
 * hand has an active correction; otherwise the caller keeps the factory frame. */
static int
hw_ctrl_get_calib_q(bool left, struct xrt_quat *out)
{
	const struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
	if (ctrl == NULL) {
		return 0;
	}
	int32_t valid[2];
	float q[2][4];
	if (!hwrx_shm_ctrl_calib_read(ctrl, valid, q, NULL)) {
		return 0;
	}
	int h = left ? 0 : 1;
	if (!valid[h]) {
		return 0;
	}
	out->x = q[h][0];
	out->y = q[h][1];
	out->z = q[h][2];
	out->w = q[h][3];
	return 1;
}

static void
hw_ctrl_refresh_pose(struct huawei_ctrl *hc)
{
#ifdef _WIN32
	if (!huawei_kit_controller_active(hc->left)) {
		// This kit hand is asleep or the kit is absent: fill THIS hand from the
		// external fixed-position 3DoF helper (CF20), if a matching one is
		// connected. The other kit hand, if awake, keeps driving its own slot.
		hw_ext_refresh_pose(hc);
		if (hc->pose_source_cf20) {
			return;
		}
		// No external fallback for this hand either: drop tracking so the stale
		// slot never keeps this controller advertised as tracked.
		if (hc->pose_tracked) {
			CTRL_INFO(hc, "%s 6DoF pose lost (kit hand asleep/absent, no fallback)",
			          hc->left ? "LEFT" : "RIGHT");
			hc->pose_tracked = false;
		}
		hc->pose_source_cf20 = false;
		hc->pose_lost_since_ms = 0;
		return;
	}
	hc->pose_source_cf20 = false;
	struct hwrx_dev_pose slot;
	// result 200 is the only value that carries a real 6DoF pose. 201 arrives
	// with a placeholder (0, 1.7, 1.6) when the kit has no fix, and using that
	// puts a ghost hand a metre and a half away from the user, so it must not
	// overwrite the last good pose.
	if (hw_ctrl_read_slot(hc->left, &slot) && (slot.flags & HWRX_F_POSE_VALID) != 0 &&
	    slot.result == 200) {
		/* The controller samples live in the same vendor world as the head and are
	 * converted with the same reference. */
	float raw[3] = {slot.pos[0], slot.pos[1], slot.pos[2]};
		/* No per-controller re-anchor offset any more: the hand is converted
		 * with the exact same reference (base_p / base_q / floor_y) as the head,
		 * which the head reader carries or re-pins whenever the vendor world
		 * re-anchors.  The old rb_offset added the jump a second time on top of
		 * that (and could not follow the yaw of a re-anchor, nor the re-pin of a
		 * runaway recovery), which is what left hand and safety ring in the
		 * wrong place after a controller came back from tracking loss. */
		float fixed[3] = {raw[0], raw[1], raw[2]};

		// Reject samples that sit nowhere near the user: those are map glitches,
		// not hands.
		float head_raw[3];
		bool near_head = true;
		if (huawei_hmd_raw_head_vendor(head_raw)) {
			float ex = fixed[0] - head_raw[0];
			float ey = fixed[1] - head_raw[1];
			float ez = fixed[2] - head_raw[2];
			float hd = sqrtf(ex * ex + ey * ey + ez * ez);
			/* Far (> 2.2 m) or inside the headset (< 8 cm): neither is a hand.
			 * The second bound catches the kit's "just acquired" placeholder
			 * that sits at the headset position before the ring is really
			 * locked (seen in panel_runtime.log: acquired at the head point,
			 * lost again 400 ms later). */
			if (hd > 2.2f || hd < 0.08f) {
				near_head = false;
				static uint64_t last_rej_ms[2];
				int ridx = hc->left ? 0 : 1;
				uint64_t nowr = GetTickCount64();
				if (nowr - last_rej_ms[ridx] > 1000) {
					last_rej_ms[ridx] = nowr;
					fprintf(stderr,
					        "HUAWEI_CTRL_REJ %s sample rejected: dist to head %.3f m\n",
					        hc->left ? "L" : "R", (double)hd);
					fflush(stderr);
				}
			}
		}

		struct xrt_pose pose;
		if (near_head && huawei_hmd_vendor_to_local(fixed, slot.quat, &pose)) {
			/* The vendor's controller orientation lives in a different body
			 * frame than the HMD: measured on device (2026-12-23, stationary
			 * grip pointing at the menu) the vendor +Z axis maps to world up
			 * and the pointing axis -Y maps to forward, while the OpenXR grip
			 * frame wants +Y up and -Z forward. Right-multiply by the 180 deg
			 * rotation about the (Y+Z)/sqrt(2) diagonal that swaps +Z <-> +Y
			 * (and flips X so the frame stays right handed): after this the
			 * controller's forward (-Z) and up (+Y) line up with the head and
			 * the menu ray/gun barrel point where the user points. */
			/* 2026-12-23 04:06 真机采样（gun_orient_record.md §C）：把两只手柄
			 * “圆环朝上、指向正前”握在手里时，厂商帧是 X→右、Y→后、Z→下，
			 * 即 指向轴=-Y、上=-Z。厂商→本地本身是 +90°X，再右乘 -90°X
			 * 抵消掉，握持时正好落在模型帧（x 右、y 上、-z 前）：
			 * 枪身正立、枪口/指尖朝前，射线沿瞄准前向射出。
			 * 枪口偏航/俯仰是 overlay 的实时微调（ov_menu.cpp 默认 0/0）。 */
			static const struct xrt_quat q_ctrl_aim = {0.70710678f, 0.0f, 0.0f, -0.70710678f};
			struct xrt_quat q_aim;
			hw_quat_mul(&pose.orientation, &q_ctrl_aim, &q_aim);
			math_quat_normalize(&q_aim);
			pose.orientation = q_aim;

			/* Per-hand user calibration (right-multiplied in the same local
			 * model/aim frame the OpenXR grip/aim poses and the overlay use).
			 * It is applied before the pose is stored, so both third-party
			 * apps and the overlay read the same corrected orientation. */
			struct xrt_quat q_cal;
			if (hw_ctrl_get_calib_q(hc->left, &q_cal)) {
				struct xrt_quat q_calibrated;
				hw_quat_mul(&pose.orientation, &q_cal, &q_calibrated);
				math_quat_normalize(&q_calibrated);
				pose.orientation = q_calibrated;
			}

			/* Calibration correction, in the same local frame the app uses. */
			pose.position.x += g_hand_off[hc->left ? 0 : 1].x;
			pose.position.y += g_hand_off[hc->left ? 0 : 1].y;
			pose.position.z += g_hand_off[hc->left ? 0 : 1].z;
			hc->grip_pose = pose;
			hc->pose_ns = (int64_t)(slot.ts_qpc * (uint64_t)os_ns_per_qpc_tick_get());
			// P1-3: the vendor may fill poseTimeOffset (OpenVR DriverPose_t). A
			// positive value means the pose describes a moment in the future,
			// so fold it into the sample timestamp instead of throwing it away.
			if ((slot.flags & HWRX_F_HAS_PTO) != 0 && slot.pto > -0.5f && slot.pto < 0.5f) {
				hc->pose_ns += (int64_t)(slot.pto * 1e9f);
			}
			hc->vendor_result = slot.result;
			hc->has_vel = false;
			if ((slot.flags & (HWRX_F_HAS_VELOCITY | HWRX_F_HAS_ANGVEL)) != 0) {
				struct xrt_vec3 lv, av;
				if (huawei_hmd_vendor_vec_to_local(slot.vel, &lv) &&
				    huawei_hmd_vendor_vec_to_local(slot.angvel, &av)) {
					hc->lin_vel = lv;
					hc->ang_vel = av;
					hc->has_vel = true;
				}
			}
			if (!hc->pose_tracked) {
				CTRL_INFO(hc, "%s 6DoF pose acquired, pos=(%.3f %.3f %.3f)",
				          hc->left ? "LEFT" : "RIGHT", pose.position.x, pose.position.y,
				          pose.position.z);
			}
			hc->pose_tracked = true;
			hc->pose_lost_since_ms = 0;
			{
				// Temporary diagnostic: the pose the application will see.
				// 默认关，HWRX_DIAG_RAW=1 才打印（优化清单 OPT-006）。
				static uint64_t last_ms[2];
				int idx = hc->left ? 0 : 1;
				uint64_t now = GetTickCount64();
				if (hwrx_diag_raw() && now - last_ms[idx] > 600) {
					last_ms[idx] = now;
					fprintf(stderr,
					        "HUAWEI_CTRL_DIAG %s local pos=(%.3f %.3f %.3f) q=(%.3f %.3f %.3f %.3f)\n",
					        hc->left ? "L" : "R", pose.position.x, pose.position.y, pose.position.z,
					        pose.orientation.x, pose.orientation.y, pose.orientation.z,
					        pose.orientation.w);
					fflush(stderr);
				}
			}
			return;
		}
	}
	if (hc->pose_tracked) {
		// A torn read or a single bad frame is not a lost controller: only drop
		// tracking after a real gap, otherwise the pose flickers in the app.
		uint64_t now = GetTickCount64();
		if (hc->pose_lost_since_ms == 0) {
			hc->pose_lost_since_ms = now;
		} else if (now - hc->pose_lost_since_ms > 400) {
			CTRL_INFO(hc, "%s 6DoF pose lost", hc->left ? "LEFT" : "RIGHT");
			hc->pose_tracked = false;
			hc->pose_lost_since_ms = 0;
		}
		return;
	}
	hc->pose_lost_since_ms = 0;
#endif
}

#ifdef _WIN32
static DWORD WINAPI
hw_ctrl_pose_thread(void *arg)
{
	(void)arg;
	uint64_t dbg_ms = 0;
	while (InterlockedCompareExchange(&g_pose_running, 1, 1) != 0) {
		huawei_hmd_poll_head();
		for (int i = 0; i < 2; i++) {
			struct huawei_ctrl *hc = g_pose_targets[i];
			if (hc != NULL) {
				hw_ctrl_refresh_pose(hc);
			}
		}
		{
			uint64_t nowd = GetTickCount64();
			if (hwrx_diag_raw() && nowd - dbg_ms > 2000) {
				dbg_ms = nowd;
				for (int i = 0; i < 2; i++) {
					struct huawei_ctrl *hc = g_pose_targets[i];
					struct hwrx_dev_pose sl;
					memset(&sl, 0, sizeof(sl));
					bool ok = hc ? hw_ctrl_read_slot(hc->left, &sl) : false;
					float hd[3];
					float dist = -1.0f;
					if (ok && huawei_hmd_raw_head_vendor(hd)) {
						float dx = sl.pos[0] - hd[0], dy = sl.pos[1] - hd[1],
						      dz = sl.pos[2] - hd[2];
						dist = sqrtf(dx * dx + dy * dy + dz * dz);
					}
					fprintf(stderr,
					        "HUAWEI_CTRL_DBG i=%d hc=%d ok=%d flags=0x%x res=%d tick=%u "
					        "tracked=%d dist=%.2f\n",
					        i, hc != NULL, (int)ok, (unsigned)(ok ? sl.flags : 0u),
					        ok ? (int)sl.result : 0, (unsigned)(ok ? sl.tick_ms : 0u),
					        hc ? (int)hc->pose_tracked : -1, (double)dist);
				}
				fflush(stderr);
			}
		}
		Sleep(10);
	}
	return 0;
}

static void
hw_ctrl_pose_thread_start(void)
{
	if (g_pose_thread != NULL) {
		return;
	}
	InterlockedExchange(&g_pose_running, 1);
	g_pose_thread = CreateThread(NULL, 0, hw_ctrl_pose_thread, NULL, 0, NULL);
	fprintf(stderr, "HUAWEI_CTRL pose thread handle=%p\n", (void *)g_pose_thread);
	fflush(stderr);
}
#endif

/*!
 * Self test: pulse both controllers alternately on a timer so the whole chain
 * (driver -> pose block -> pose service -> vendor driver -> motor) can be
 * checked with no OpenXR client at all.
 * Enabled with HUAWEI_HAPTIC_TEST=<interval ms>.
 */
static DWORD WINAPI
hw_ctrl_haptic_test_thread(void *unused)
{
	(void)unused;
	const char *env = getenv("HUAWEI_HAPTIC_TEST");
	int32_t interval_ms = env ? (int32_t)atoi(env) : 0;
	if (interval_ms <= 0) {
		return 0;
	}
	fprintf(stderr, "HUAWEI_CTRL haptic self test: alternating L/R every %d ms\n", interval_ms);
	fflush(stderr);

	bool left = true;
	while (true) {
		if (hw_ctrl_write_haptic(left, 0.6f, 0.08f)) {
			fprintf(stderr, "HUAWEI_CTRL haptic self test pulse %s\n", left ? "L" : "R");
		} else {
			fprintf(stderr, "HUAWEI_CTRL haptic self test: pose block not writable yet\n");
		}
		fflush(stderr);
		left = !left;
		Sleep((DWORD)interval_ms);
	}
	return 0;
}

/* Parse "L:trig,grip;R:trig,menu" into per-hand bitmasks (test-only injection). */
static void
hw_ctrl_fake_parse(const char *s, unsigned int *fl, unsigned int *fr)
{
	*fl = 0;
	*fr = 0;
	if (s == NULL) {
		return;
	}
	const char *p = s;
	unsigned int *cur = fl;
	while (*p != 0) {
		if (p[0] == 'L' && p[1] == ':') {
			cur = fl;
			p += 2;
			continue;
		}
		if (p[0] == 'R' && p[1] == ':') {
			cur = fr;
			p += 2;
			continue;
		}
		if (strncmp(p, "trig", 4) == 0) {
			*cur |= 1u;
			p += 4;
		} else if (strncmp(p, "grip", 4) == 0) {
			*cur |= 2u;
			p += 4;
		} else if (strncmp(p, "prim", 4) == 0) {
			*cur |= 4u;
			p += 4;
		} else if (strncmp(p, "sec", 3) == 0) {
			*cur |= 8u;
			p += 3;
		} else if (strncmp(p, "stick", 5) == 0) {
			*cur |= 16u;
			p += 5;
		} else if (strncmp(p, "menu", 4) == 0) {
			*cur |= 32u;
			p += 4;
		} else if (strncmp(p, "sys", 3) == 0) {
			*cur |= 64u;
			p += 3;
		} else {
			p++;
		}
		if (*p == ',' || *p == ';') {
			p++;
		}
	}
}

static void
hw_ctrl_fake_poll(unsigned int *fl, unsigned int *fr)
{
	static unsigned int sfl = 0, sfr = 0;
	static uint64_t fake_last_ns = 0;
	static int fake_first = 1;
	uint64_t fake_now = os_monotonic_get_ns();
	if (fake_first) {
		fake_first = 0;
		hw_ctrl_fake_parse(getenv("HWRX_FAKE_BUTTONS"), &sfl, &sfr);
		fake_last_ns = fake_now;
	} else if (fake_now - fake_last_ns > 100ULL * 1000 * 1000) {
		fake_last_ns = fake_now;
		FILE *hf = fopen("D:\\huawei\\monado\\hwrx.fakebtn", "r");
		if (hf != NULL) {
			char fb[128] = {0};
			size_t n = fread(fb, 1, 127, hf);
			(void)n;
			fclose(hf);
			for (int i = 0; i < 127; i++) {
				if (fb[i] == '\n' || fb[i] == '\r') {
					fb[i] = 0;
				}
			}
			hw_ctrl_fake_parse(fb, &sfl, &sfr);
		}
	}
	*fl = sfl;
	*fr = sfr;
}

static void
hw_ctrl_haptic_test_start(void)
{
	static volatile LONG started = 0;
	if (InterlockedCompareExchange(&started, 1, 0) != 0) {
		return;
	}
	CreateThread(NULL, 0, hw_ctrl_haptic_test_thread, NULL, 0, NULL);
}

/* ------------------------------------------------------------------------
 * Button remap: physical button index -> logical target (see hwrx_ctrl_shm.h)
 * ------------------------------------------------------------------------ */

enum hw_ctrl_phys_btn
{
	HW_BTN_L_TRIGGER = 0,
	HW_BTN_L_GRIP = 1,
	HW_BTN_L_X = 2,
	HW_BTN_L_Y = 3,
	HW_BTN_L_STICK = 4,
	HW_BTN_L_MENU = 5,
	HW_BTN_R_TRIGGER = 6,
	HW_BTN_R_GRIP = 7,
	HW_BTN_R_A = 8,
	HW_BTN_R_B = 9,
	HW_BTN_R_STICK = 10,
	HW_BTN_R_BALL = 11,
	HW_BTN_COUNT = 12,
};

/*! Same defaults as the runtime table in hwrx_ctrl.c. */
static const int32_t k_hw_btn_map_default[HW_BTN_COUNT] = {
	HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY,
	HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU,
	HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY,
	HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU_SYSTEM,
};

struct hw_ctrl_logical
{
	bool trigger;
	bool grip;
	bool primary;
	bool secondary;
	bool stick_click;
	bool menu;      /*!< targets MENU or MENU_SYSTEM */
	bool menu_pure; /*!< only target MENU; this one toggles the runtime overlay */
	bool system;    /*!< targets SYSTEM or MENU_SYSTEM */
	float trig_v;
};

static void
hw_ctrl_btn_map_load(int32_t out[HW_BTN_COUNT])
{
	memcpy(out, k_hw_btn_map_default, sizeof(k_hw_btn_map_default));
	const struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
	if (ctrl == NULL) {
		return;
	}
	struct hwrx_shm_state st;
	if (!hwrx_shm_state_read(ctrl, &st)) {
		return;
	}
	/* All-zero means the runtime has not published a table yet: keep defaults. */
	bool any = false;
	for (int i = 0; i < HW_BTN_COUNT; i++) {
		if (st.btn_map[i] != 0) {
			any = true;
			break;
		}
	}
	if (!any) {
		return;
	}
	for (int i = 0; i < HW_BTN_COUNT; i++) {
		if (st.btn_map[i] >= 0 && st.btn_map[i] < HWRX_BTN_TGT_COUNT) {
			out[i] = st.btn_map[i];
		}
	}
}

static void
hw_ctrl_logical_from_buttons(const struct huawei_ctrl_buttons *b,
                             bool left,
                             const int32_t map[HW_BTN_COUNT],
                             struct hw_ctrl_logical *out)
{
	memset(out, 0, sizeof(*out));
	const int base = left ? 0 : 6;
	bool phys[6];
	if (left) {
		phys[0] = b->l_trigger;
		phys[1] = b->l_grip;
		phys[2] = b->l_x;
		phys[3] = b->l_y;
		phys[4] = b->l_stick_click;
		phys[5] = b->l_menu;
	} else {
		phys[0] = b->r_trigger;
		phys[1] = b->r_grip;
		phys[2] = b->r_a;
		phys[3] = b->r_b;
		phys[4] = b->r_stick_click;
		phys[5] = b->r_ball;
	}
	float analog = left ? b->l_trig_v : b->r_trig_v;
	for (int i = 0; i < 6; i++) {
		int t = map[base + i];
		bool on = phys[i];
		switch (t) {
		case HWRX_BTN_TGT_TRIGGER:
			// Only the physical trigger carries the analog step value.
			if (i == 0 && analog > out->trig_v) {
				out->trig_v = analog;
			}
			if (on) {
				out->trigger = true;
			}
			break;
		case HWRX_BTN_TGT_GRIP:
			if (on) {
				out->grip = true;
			}
			break;
		case HWRX_BTN_TGT_PRIMARY:
			if (on) {
				out->primary = true;
			}
			break;
		case HWRX_BTN_TGT_SECONDARY:
			if (on) {
				out->secondary = true;
			}
			break;
		case HWRX_BTN_TGT_STICK_CLICK:
			if (on) {
				out->stick_click = true;
			}
			break;
		case HWRX_BTN_TGT_MENU:
			if (on) {
				out->menu = true;
				out->menu_pure = true;
			}
			break;
		case HWRX_BTN_TGT_SYSTEM:
			if (on) {
				out->system = true;
			}
			break;
		case HWRX_BTN_TGT_MENU_SYSTEM:
			if (on) {
				out->menu = true;
				out->system = true;
			}
			break;
		default: break;
		}
	}
	if (out->trigger && out->trig_v < 1.0f) {
		out->trig_v = 1.0f;
	}
}

static xrt_result_t
huawei_ctrl_update_inputs(struct xrt_device *xdev)
{
	struct huawei_ctrl *hc = huawei_ctrl(xdev);

	struct huawei_ctrl_buttons b = {0};
#ifdef _WIN32
	if (g_ctrl_shared.inited) {
		EnterCriticalSection(&g_ctrl_shared.lock);
		b = g_ctrl_buttons;
		LeaveCriticalSection(&g_ctrl_shared.lock);
	}
	/* Test-only virtual button injection. Initial value from HWRX_FAKE_BUTTONS
	 * ("L:trig,grip;R:trig,menu"); then re-read every 100 ms from the file
	 * runtime root\hwrx.fakebtn if it exists. ORed on top of the real report
	 * so automated OpenXR action tests can drive the input path without a human. */
	{
		unsigned int fl = 0, fr = 0;
		hw_ctrl_fake_poll(&fl, &fr);
		if (hc->left) {
			if (fl & 1u) { b.l_trigger = true; b.l_trig_v = 1.0f; }
			if (fl & 2u) b.l_grip = true;
			if (fl & 4u) b.l_x = true;
			if (fl & 8u) b.l_y = true;
			if (fl & 16u) b.l_stick_click = true;
			if (fl & 32u) b.l_menu = true;
		} else {
			if (fr & 1u) { b.r_trigger = true; b.r_trig_v = 1.0f; }
			if (fr & 2u) b.r_grip = true;
			if (fr & 4u) b.r_a = true;
			if (fr & 8u) b.r_b = true;
			if (fr & 16u) b.r_stick_click = true;
			if (fr & 64u) b.r_ball = true;
		}
	}
#endif

#ifdef _WIN32
	// CF20 exposes the 6DoF controller's physical button mask; feed it into
	// the same remap table so editing 6DoF mappings also changes CF20.
	struct hw_ext_snapshot cf = {0};
	bool have_cf = false;
	bool cf_is_phys = false;
	if (hw_ext_cf20_snapshot(&cf)) {
		have_cf = true;
		cf_is_phys = (cf.source == HWREXT_SOURCE_CF20_BLE);
		if (cf_is_phys) {
			hw_ctrl_buttons_add_phys(&cf, &b);
		}
	}
#endif

	int32_t btn_map[HW_BTN_COUNT];
	hw_ctrl_btn_map_load(btn_map);
	struct hw_ctrl_logical lg;
	hw_ctrl_logical_from_buttons(&b, hc->left, btn_map, &lg);

	bool trigger = lg.trigger;
	bool grip = lg.grip;
	bool primary = lg.primary;
	bool secondary = lg.secondary;
	bool stick_click = lg.stick_click;
	bool menu = lg.menu;
	bool system = lg.system;
	float sx = hc->left ? b.l_sx : b.r_sx;
	float sy = hc->left ? b.l_sy : b.r_sy;
	// Trigger travels in five steps on this kit; report the step as a fraction
	// so games that do analog actions (shooting, throttle) still work.
	float trig_v = lg.trig_v;

#ifdef _WIN32
	// External fixed-position 3DoF handhelds. CF20 already went through the
	// 6DoF remap table above; only attach its stick axes to its own hand.
	// Older logical-only devices keep the direct overlay path.
	if (have_cf) {
		if (cf_is_phys) {
			bool cf_left = (cf.role == HWREXT_ROLE_LEFT);
			if (hc->left == cf_left) {
				sx = cf.stick[0];
				sy = cf.stick[1];
			}
		} else {
			trigger = (cf.buttons & HWREXT_LBTN_TRIGGER) != 0;
			trig_v = trigger ? (cf.trigger > 0.0f ? cf.trigger : 1.0f) : 0.0f;
			grip = (cf.buttons & HWREXT_LBTN_GRIP) != 0;
			stick_click = (cf.buttons & HWREXT_LBTN_STICK_CLICK) != 0;
			primary = (cf.buttons & HWREXT_LBTN_PRIMARY) != 0;
			secondary = (cf.buttons & HWREXT_LBTN_SECONDARY) != 0;
			menu = (cf.buttons & HWREXT_LBTN_MENU) != 0;
			system = (cf.buttons & HWREXT_LBTN_SYSTEM) != 0;
			sx = cf.stick[0];
			sy = cf.stick[1];
		}
	}
#endif

	hw_ctrl_refresh_pose(hc);

	uint64_t now = os_monotonic_get_ns();

	for (uint32_t i = 0; i < xdev->input_count; i++) {
		xdev->inputs[i].active = true;
		xdev->inputs[i].timestamp = now;
	}

	xdev->inputs[HW_CTRL_TRIGGER].value.vec1.x = trig_v;
	xdev->inputs[HW_CTRL_SQUEEZE].value.vec1.x = grip ? 1.0f : 0.0f;
	xdev->inputs[HW_CTRL_STICK].value.vec2.x = sx;
	xdev->inputs[HW_CTRL_STICK].value.vec2.y = sy;
	xdev->inputs[HW_CTRL_STICK_CLICK].value.boolean = stick_click;
	xdev->inputs[HW_CTRL_PRIMARY].value.boolean = primary;
	xdev->inputs[HW_CTRL_SECONDARY].value.boolean = secondary;
	xdev->inputs[HW_CTRL_MENU].value.boolean = menu;
	xdev->inputs[HW_CTRL_SYSTEM].value.boolean = system;
	// The kit has no capacitive sensors. Touch-style inputs are derived from
	// the press state so apps binding them (hover hints, trigger-touch actions)
	// stay active instead of reading as permanently untouched.
	xdev->inputs[HW_CTRL_TRIGGER_TOUCH].value.boolean = trig_v > 0.0f;
	xdev->inputs[HW_CTRL_STICK_TOUCH].value.boolean = (sx > 0.05f || sx < -0.05f || sy > 0.05f || sy < -0.05f);
	xdev->inputs[HW_CTRL_PRIMARY_TOUCH].value.boolean = primary;
	xdev->inputs[HW_CTRL_SECONDARY_TOUCH].value.boolean = secondary;

	// Generic-profile mirrors (identical values, see enum comment).
	xdev->inputs[HW_CTRL_G_TRIGGER].value.vec1.x = trig_v;
	xdev->inputs[HW_CTRL_G_SQUEEZE].value.vec1.x = grip ? 1.0f : 0.0f;
	xdev->inputs[HW_CTRL_G_STICK].value.vec2.x = sx;
	xdev->inputs[HW_CTRL_G_STICK].value.vec2.y = sy;
	xdev->inputs[HW_CTRL_G_STICK_CLICK].value.boolean = stick_click;
	xdev->inputs[HW_CTRL_G_PRIMARY].value.boolean = primary;
	xdev->inputs[HW_CTRL_G_SECONDARY].value.boolean = secondary;
	xdev->inputs[HW_CTRL_G_MENU].value.boolean = menu;
	xdev->inputs[HW_CTRL_G_SYSTEM].value.boolean = system;

	hc->dbg_trigger = trigger;
	hc->dbg_grip = grip;
	hc->dbg_primary = primary;
	hc->dbg_secondary = secondary;
	hc->dbg_stick_click = stick_click;
	hc->dbg_menu = menu;
	hc->dbg_system = system;
	hc->dbg_stick.x = sx;
	hc->dbg_stick.y = sy;

	uint32_t mask = (trigger ? 0x01u : 0u) | (grip ? 0x02u : 0u) | (primary ? 0x04u : 0u) |
	                (secondary ? 0x08u : 0u) | (stick_click ? 0x10u : 0u) | (menu ? 0x20u : 0u) |
	                (system ? 0x40u : 0u);
	if (mask != hc->last_mask) {
		hc->last_mask = mask;
#ifdef _WIN32
		static int cf_diag = -1;
		if (cf_diag < 0) {
			cf_diag = (getenv("HWRX_CF20_DIAG") != NULL) ? 1 : 0;
		}
		if (cf_diag && cf_is_phys) {
			fprintf(stderr, "HUAWEI_CTRL CF20MAP %s mask=0x%02x trig=%d grip=%d prim=%d sec=%d stick=%d menu=%d sys=%d\n",
			        hc->left ? "LEFT" : "RIGHT", mask, trigger, grip, primary, secondary,
			        stick_click, menu, system);
			fflush(stderr);
		}
#endif
		CTRL_INFO(hc, "%s mask=0x%02x trig=%d grip=%d prim=%d sec=%d stick=%d menu=%d sys=%d stickxy=(%.2f,%.2f)",
		          hc->left ? "LEFT" : "RIGHT", mask, trigger, grip, primary, secondary, stick_click,
		          menu, system, sx, sy);
	}

	return XRT_SUCCESS;
}

static xrt_result_t
huawei_ctrl_get_tracked_pose(struct xrt_device *xdev,
                             enum xrt_input_name name,
                             int64_t at_timestamp_ns,
                             struct xrt_space_relation *out_relation)
{
	struct huawei_ctrl *hc = huawei_ctrl(xdev);

	if (name != XRT_INPUT_TOUCH_GRIP_POSE && name != XRT_INPUT_TOUCH_AIM_POSE &&
	    name != XRT_INPUT_SIMPLE_GRIP_POSE && name != XRT_INPUT_SIMPLE_AIM_POSE &&
	    name != XRT_INPUT_GENERIC_PALM_POSE && name != XRT_INPUT_GENERIC_GRIP_POSE &&
	    name != XRT_INPUT_GENERIC_AIM_POSE && name != XRT_INPUT_GENERIC_GRIP_SURFACE_POSE) {
		U_LOG_XDEV_UNSUPPORTED_INPUT(&hc->base, hc->log_level, name);
		return XRT_ERROR_INPUT_UNSUPPORTED;
	}

	// Poses are pulled here rather than in update_inputs: the runtime only calls
	// update_inputs when it polls the buttons, while poses are asked for every
	// frame, which is exactly the rate the tracking kit publishes at.
	hw_ctrl_refresh_pose(hc);

	// Extrapolate along the vendor's own velocity from the sample time to the
	// moment this pose will be displayed. The vendor measures the velocity from
	// the controller IMU, so this is alignment, not re-derivation.
	struct xrt_pose out_pose = hc->grip_pose;
	if (hc->pose_tracked && hc->has_vel && hc->pose_ns > 0 && at_timestamp_ns > hc->pose_ns) {
		float dt = (float)(at_timestamp_ns - hc->pose_ns) / 1e9f;
		if (dt > 0.05f) {
			dt = 0.05f;
		}
		out_pose.position.x += hc->lin_vel.x * dt;
		out_pose.position.y += hc->lin_vel.y * dt;
		out_pose.position.z += hc->lin_vel.z * dt;

		float wm = sqrtf(hc->ang_vel.x * hc->ang_vel.x + hc->ang_vel.y * hc->ang_vel.y +
		                 hc->ang_vel.z * hc->ang_vel.z);
		if (wm > 1e-4f) {
			float ap = wm * dt * 0.5f;
			float s = sinf(ap);
			struct xrt_quat qstep = {hc->ang_vel.x / wm * s, hc->ang_vel.y / wm * s,
			                         hc->ang_vel.z / wm * s, cosf(ap)};
			struct xrt_quat qnew;
			math_quat_rotate(&qstep, &out_pose.orientation, &qnew);
			math_quat_normalize(&qnew);
			out_pose.orientation = qnew;
		}
	}

	if (name == XRT_INPUT_TOUCH_AIM_POSE || name == XRT_INPUT_GENERIC_AIM_POSE ||
	    name == XRT_INPUT_SIMPLE_AIM_POSE) {
		// The vendor reports one device pose; OpenXR also wants an aiming ray.
		// That ray is the grip pose with a fixed rotational offset, tunable from
		// the config so the pointer can be lined up with the physical handle.
		struct xrt_quat qaim;
		math_quat_rotate(&hc->aim_offset, &out_pose.orientation, &qaim);
		math_quat_normalize(&qaim);
		out_pose.orientation = qaim;
	}

	out_relation->pose = out_pose;
	/*
	 * A controller that the kit cannot see is not a valid controller. The pose
	 * stays at the last good sample (no snapping back to the origin, that would
	 * fling the hand across the room), but nothing is advertised as valid or
	 * tracked until the kit finds it again - the SLAM side keeps searching on
	 * its own, we only stop lying to the application in the meantime.
	 */
	enum xrt_space_relation_flags flags = 0;
	if (hc->pose_tracked) {
		flags = (enum xrt_space_relation_flags)(
		    XRT_SPACE_RELATION_ORIENTATION_VALID_BIT | XRT_SPACE_RELATION_POSITION_VALID_BIT |
		    XRT_SPACE_RELATION_ORIENTATION_TRACKED_BIT);
		// External 3DoF handheld: position is a fixed offset from the head, so
		// it is valid but not position-tracked. Never claim 6DoF.
		if (!hc->pose_source_cf20) {
			flags = (enum xrt_space_relation_flags)(
			    flags | XRT_SPACE_RELATION_POSITION_TRACKED_BIT);
		}
		if (hc->has_vel) {
			flags = (enum xrt_space_relation_flags)(
			    flags | XRT_SPACE_RELATION_LINEAR_VELOCITY_VALID_BIT |
			    XRT_SPACE_RELATION_ANGULAR_VELOCITY_VALID_BIT);
			out_relation->linear_velocity = hc->lin_vel;
			out_relation->angular_velocity = hc->ang_vel;
		}
	}
	out_relation->relation_flags = flags;

	return XRT_SUCCESS;
}

static xrt_result_t
huawei_ctrl_set_output(struct xrt_device *xdev,
                       enum xrt_output_name name,
                       const struct xrt_output_value *value)
{
	struct huawei_ctrl *hc = huawei_ctrl(xdev);

	if (name != XRT_OUTPUT_NAME_TOUCH_HAPTIC && name != XRT_OUTPUT_NAME_GENERIC_VIBRATION) {
		U_LOG_XDEV_UNSUPPORTED_OUTPUT(xdev, hc->log_level, name);
		return XRT_ERROR_OUTPUT_UNSUPPORTED;
	}
	if (value->type != XRT_OUTPUT_VALUE_TYPE_VIBRATION) {
		return XRT_ERROR_OUTPUT_UNSUPPORTED;
	}

	float amplitude = value->vibration.amplitude;
	float duration_s = (float)((double)value->vibration.duration_ns / 1000000000.0);
	// 零幅度/零时长表示停止震动或空反馈：OpenXR 应用（含游戏）可能每帧都调用
	// xrApplyHapticFeedback(amp=0)，旧逻辑会把 0 夹到最小幅度并排队一次新脉冲，
	// 同时每帧往 stderr 刷两行日志（实测约 180 行/秒、8KB/秒，连带拖慢 panel
	// 读日志）。这里直接当作“无震动”返回，不写共享内存、不打日志。
	if (!(amplitude > 0.0f) || !(duration_s > 0.0f)) {
		return XRT_SUCCESS;
	}
	if (!hw_ctrl_haptic_enabled()) {
		static int quiet = 0;
		if (quiet < 3) {
			quiet++;
			fprintf(stderr, "HUAWEI_CTRL haptic disabled by switch, pulse ignored\n");
			fflush(stderr);
		}
		return XRT_SUCCESS;
	}
	if (!hw_ctrl_write_haptic(hc->left, amplitude, duration_s)) {
		return XRT_ERROR_OUTPUT_REQUEST_FAILURE;
	}

	// 真脉冲日志做 250ms 限流：连续按住/持续震动时不至于每帧写盘刷屏。
	static ULONGLONG last_log_ms;
	ULONGLONG now_ms = GetTickCount64();
	if (now_ms - last_log_ms >= 250) {
		last_log_ms = now_ms;
		fprintf(stderr, "HUAWEI_CTRL %s haptic amp=%.2f dur=%.3fs\n", hc->left ? "L" : "R",
		        amplitude, duration_s);
		fflush(stderr);
	}
	return XRT_SUCCESS;
}

struct xrt_device *
huawei_ctrl_create(bool left)
{
	enum u_device_alloc_flags flags = U_DEVICE_ALLOC_TRACKING_NONE;
	struct huawei_ctrl *hc =
	    U_DEVICE_ALLOCATE(struct huawei_ctrl, flags, HW_CTRL_INPUT_COUNT, 2);

	/* Which interaction profile this pair declares.
	 *
	 * monado derives the interaction profile from the device name, one profile
	 * per device, so a game that only suggests khr/simple_controller (small
	 * demos, engine exports, old ports) has nothing to bind to and the symptom
	 * is "headset fine, controllers dead". HWRX_CTRL_PROFILE lets the same
	 * build answer that case:
	 *   touch   (default) oculus/touch_controller - unchanged behaviour
	 *   simple            khr/simple_controller   - only select (trigger) + menu
	 *   generic           khr/generic_controller  - uses the mirror slots below
	 * WMR is deliberately absent: microsoft/mixed_reality_controller wants a
	 * touchpad we do not have, so declaring it would hand out half a binding.
	 */
	int profile = 0; /* 0 touch, 1 simple, 2 generic */
	{
		char pbuf[32];
		size_t plen = 0;
		if (getenv_s(&plen, pbuf, sizeof(pbuf), "HWRX_CTRL_PROFILE") == 0 && plen > 0) {
			if (strcmp(pbuf, "simple") == 0) {
				profile = 1;
			} else if (strcmp(pbuf, "generic") == 0) {
				profile = 2;
			}
		}
	}

	/* Controller poses are in the same calibrated floor frame as the head
	 * (see huawei_hmd_create). Keeping the origin as NONE would make the
	 * system builder inject a nominal (+-0.2, 1.3, -0.5) 3DoF hand offset
	 * on top of the real pose. */
	hc->base.tracking_origin->type = XRT_TRACKING_TYPE_OTHER;

	hc->base.update_inputs = huawei_ctrl_update_inputs;
	hc->base.get_tracked_pose = huawei_ctrl_get_tracked_pose;
	hc->base.set_output = huawei_ctrl_set_output;
	hc->base.destroy = huawei_ctrl_destroy;
	// Declared as an Oculus Touch controller by default so that games suggesting
	// the oculus/touch_controller interaction profile bind directly to us instead
	// of going through the khr/generic_controller rebinding (which the games do
	// not suggest and which has no menu/system button at all).
	// HWRX_CTRL_PROFILE switches the declared profile; see the block above.
	hc->base.name = profile == 1 ? XRT_DEVICE_SIMPLE_CONTROLLER
	                : profile == 2 ? XRT_DEVICE_GENERIC_CONTROLLER
	                               : XRT_DEVICE_TOUCH_CONTROLLER;
	hc->base.device_type =
	    left ? XRT_DEVICE_TYPE_LEFT_HAND_CONTROLLER : XRT_DEVICE_TYPE_RIGHT_HAND_CONTROLLER;
	hc->left = left;
	hc->log_level = debug_get_log_option_huawei_ctrl_log();
	hc->last_mask = 0xFFFFFFFFu;

	// Aim ray = grip pose rotated by this. Identity keeps the previous behaviour;
	// HWRX_AIM_Q="x,y,z,w" tilts the pointer without touching the grip pose.
	hc->aim_offset.x = 0.0f;
	hc->aim_offset.y = 0.0f;
	hc->aim_offset.z = 0.0f;
	hc->aim_offset.w = 1.0f;
	{
		char abuf[64];
		size_t alen = 0;
		if (getenv_s(&alen, abuf, sizeof(abuf), "HWRX_AIM_Q") == 0 && alen > 0) {
			sscanf_s(abuf, "%f,%f,%f,%f", &hc->aim_offset.x, &hc->aim_offset.y,
			         &hc->aim_offset.z, &hc->aim_offset.w);
			math_quat_normalize(&hc->aim_offset);
		}
	}

	// A fixed resting pose: there is no hand tracking yet, the controllers
	// hang in front of the user at roughly where hands would be.
	hc->grip_pose.orientation.x = 0.0f;
	hc->grip_pose.orientation.y = 0.0f;
	hc->grip_pose.orientation.z = 0.0f;
	hc->grip_pose.orientation.w = 1.0f;
	hc->grip_pose.position.x = left ? -0.16f : 0.16f;
	hc->grip_pose.position.y = -0.15f;
	hc->grip_pose.position.z = -0.35f;

	hc->base.inputs[HW_CTRL_GRIP].name = XRT_INPUT_TOUCH_GRIP_POSE;
	hc->base.inputs[HW_CTRL_AIM].name = XRT_INPUT_TOUCH_AIM_POSE;
	hc->base.inputs[HW_CTRL_PALM].name = XRT_INPUT_GENERIC_PALM_POSE;
	hc->base.inputs[HW_CTRL_TRIGGER].name = XRT_INPUT_TOUCH_TRIGGER_VALUE;
	hc->base.inputs[HW_CTRL_TRIGGER_TOUCH].name = XRT_INPUT_TOUCH_TRIGGER_TOUCH;
	hc->base.inputs[HW_CTRL_SQUEEZE].name = XRT_INPUT_TOUCH_SQUEEZE_VALUE;
	hc->base.inputs[HW_CTRL_STICK].name = XRT_INPUT_TOUCH_THUMBSTICK;
	hc->base.inputs[HW_CTRL_STICK_CLICK].name = XRT_INPUT_TOUCH_THUMBSTICK_CLICK;
	hc->base.inputs[HW_CTRL_STICK_TOUCH].name = XRT_INPUT_TOUCH_THUMBSTICK_TOUCH;
	if (left) {
		hc->base.inputs[HW_CTRL_PRIMARY].name = XRT_INPUT_TOUCH_X_CLICK;
		hc->base.inputs[HW_CTRL_PRIMARY_TOUCH].name = XRT_INPUT_TOUCH_X_TOUCH;
		hc->base.inputs[HW_CTRL_SECONDARY].name = XRT_INPUT_TOUCH_Y_CLICK;
		hc->base.inputs[HW_CTRL_SECONDARY_TOUCH].name = XRT_INPUT_TOUCH_Y_TOUCH;
		hc->base.inputs[HW_CTRL_MENU].name = XRT_INPUT_TOUCH_MENU_CLICK;
		hc->base.inputs[HW_CTRL_SYSTEM].name = XRT_INPUT_TOUCH_SYSTEM_CLICK;
	} else {
		hc->base.inputs[HW_CTRL_PRIMARY].name = XRT_INPUT_TOUCH_A_CLICK;
		hc->base.inputs[HW_CTRL_PRIMARY_TOUCH].name = XRT_INPUT_TOUCH_A_TOUCH;
		hc->base.inputs[HW_CTRL_SECONDARY].name = XRT_INPUT_TOUCH_B_CLICK;
		hc->base.inputs[HW_CTRL_SECONDARY_TOUCH].name = XRT_INPUT_TOUCH_B_TOUCH;
		hc->base.inputs[HW_CTRL_MENU].name = XRT_INPUT_TOUCH_MENU_CLICK;
		hc->base.inputs[HW_CTRL_SYSTEM].name = XRT_INPUT_TOUCH_SYSTEM_CLICK;
	}

	// Generic-profile mirror slots (same values as the Touch slots above).
	hc->base.inputs[HW_CTRL_G_GRIP].name = XRT_INPUT_GENERIC_GRIP_POSE;
	hc->base.inputs[HW_CTRL_G_AIM].name = XRT_INPUT_GENERIC_AIM_POSE;
	hc->base.inputs[HW_CTRL_G_GRIP_SURFACE].name = XRT_INPUT_GENERIC_GRIP_SURFACE_POSE;
	hc->base.inputs[HW_CTRL_G_TRIGGER].name = XRT_INPUT_GENERIC_TRIGGER_VALUE;
	hc->base.inputs[HW_CTRL_G_SQUEEZE].name = XRT_INPUT_GENERIC_SQUEEZE_VALUE;
	hc->base.inputs[HW_CTRL_G_STICK].name = XRT_INPUT_GENERIC_THUMBSTICK;
	hc->base.inputs[HW_CTRL_G_STICK_CLICK].name = XRT_INPUT_GENERIC_THUMBSTICK_CLICK;
	hc->base.inputs[HW_CTRL_G_PRIMARY].name = XRT_INPUT_GENERIC_PRIMARY_CLICK;
	hc->base.inputs[HW_CTRL_G_SECONDARY].name = XRT_INPUT_GENERIC_SECONDARY_CLICK;
	hc->base.inputs[HW_CTRL_G_MENU].name = XRT_INPUT_SIMPLE_MENU_CLICK;
	hc->base.inputs[HW_CTRL_G_SYSTEM].name = XRT_INPUT_INDEX_SYSTEM_CLICK;

	// khr/simple_controller only defines grip/aim pose, select and menu. The
	// other slots keep their values (update_inputs fills them by index, not by
	// name) but are never bound, which is exactly the intended behaviour.
	if (profile == 1) {
		hc->base.inputs[HW_CTRL_GRIP].name = XRT_INPUT_SIMPLE_GRIP_POSE;
		hc->base.inputs[HW_CTRL_AIM].name = XRT_INPUT_SIMPLE_AIM_POSE;
		hc->base.inputs[HW_CTRL_PRIMARY].name = XRT_INPUT_SIMPLE_SELECT_CLICK;
		hc->base.inputs[HW_CTRL_MENU].name = XRT_INPUT_SIMPLE_MENU_CLICK;
	}

	hc->base.outputs[0].name = XRT_OUTPUT_NAME_TOUCH_HAPTIC;
	hc->base.outputs[1].name = XRT_OUTPUT_NAME_GENERIC_VIBRATION;

	snprintf(hc->base.str, XRT_DEVICE_NAME_LEN, "%s", left ? "Huawei Controller Left" : "Huawei Controller Right");
	snprintf(hc->base.serial, XRT_DEVICE_NAME_LEN, "%s", left ? "Huawei CTRL L" : "Huawei CTRL R");

	hw_ctrl_start();
	hw_ctrl_haptic_test_start();

#ifdef _WIN32
	g_pose_targets[left ? 0 : 1] = hc;
	hw_ctrl_pose_thread_start();
#endif

	CTRL_INFO(hc, "created %s controller, kit hid %s", left ? "left" : "right",
	          hw_ctrl_available() ? "open" : "not available");

	u_var_add_root(hc, left ? "Huawei Controller Left" : "Huawei Controller Right", true);
	u_var_add_pose(hc, &hc->grip_pose, "grip_pose");
	u_var_add_bool(hc, &hc->dbg_trigger, "trigger");
	u_var_add_bool(hc, &hc->dbg_grip, "grip");
	u_var_add_bool(hc, &hc->dbg_primary, left ? "X" : "A");
	u_var_add_bool(hc, &hc->dbg_secondary, left ? "Y" : "B");
	u_var_add_bool(hc, &hc->dbg_stick_click, "stick click");
	u_var_add_bool(hc, &hc->dbg_menu, "menu");
	u_var_add_bool(hc, &hc->dbg_system, "system");
	u_var_add_ro_vec2_f32(hc, &hc->dbg_stick, "stick");

	return &hc->base;
}

/* ------------------------------------------------------------------------
 * Calibration bridge: the compositor menu reads this snapshot.
 * ------------------------------------------------------------------------ */

bool
hwrx_sysui_input_get(struct hwrx_sysui_input *out)
{
	memset(out, 0, sizeof(*out));

	out->head_valid = hwrx_sysui_head(&out->head);

	static uint64_t sequence;
	out->sequence = ++sequence;

	for (int i = 0; i < 2; i++) {
		struct huawei_ctrl *hc = g_pose_targets[i];
		if (hc != NULL && hc->pose_tracked) {
			out->hand[i] = hc->grip_pose;
			out->hand_valid[i] = true;
			out->hand_fixed[i] = hc->pose_source_cf20;
		}
	}

	/* Snapshot of the button state, plus the same test-only virtual button
	 * injection the OpenXR action path uses (HWRX_FAKE_BUTTONS / hwrx.fakebtn),
	 * applied BEFORE the remap table so remapping can be exercised without a
	 * human driving the real controller. */
	struct huawei_ctrl_buttons sb = {0};
	bool hid_fresh = false;
	bool fake_any = false;
	uint8_t battery_level[2] = {0, 0};
	bool battery_valid[2] = {false, false};
#ifdef _WIN32
	if (g_ctrl_shared.inited) {
		EnterCriticalSection(&g_ctrl_shared.lock);
		sb = g_ctrl_buttons;
		for (int h = 0; h < 2; h++) {
			battery_level[h] = g_ctrl_battery_level[h];
			battery_valid[h] = g_ctrl_battery_valid[h];
		}
		LeaveCriticalSection(&g_ctrl_shared.lock);
	}
	hid_fresh = sb.have_frame && sb.valid && (uint32_t)(GetTickCount64() - sb.last_ms) <= 2000u;
	if (hid_fresh) {
		for (int h = 0; h < 2; h++) {
			out->battery_level[h] = battery_level[h];
			out->battery_valid[h] = battery_valid[h];
		}
	}
	{
		unsigned int fl = 0, fr = 0;
		hw_ctrl_fake_poll(&fl, &fr);
		fake_any = (fl | fr) != 0;
		if (fl & 1u) { sb.l_trigger = true; sb.l_trig_v = 1.0f; }
		if (fl & 2u) sb.l_grip = true;
		if (fl & 4u) sb.l_x = true;
		if (fl & 8u) sb.l_y = true;
		if (fl & 16u) sb.l_stick_click = true;
		if (fl & 32u) sb.l_menu = true;
		if (fr & 1u) { sb.r_trigger = true; sb.r_trig_v = 1.0f; }
		if (fr & 2u) sb.r_grip = true;
		if (fr & 4u) sb.r_a = true;
		if (fr & 8u) sb.r_b = true;
		if (fr & 16u) sb.r_stick_click = true;
		if (fr & 64u) sb.r_ball = true;
	}
	// Kit absent / reader stopped: never forward stale button bits
	// (a stuck menu bit from a previous frame used to pop the overlay menu in
	// glasses-only 3DoF sessions where nothing can close it).
	if (!hid_fresh && !fake_any) {
		memset(&sb, 0, sizeof(sb));
	}
#else
	sb = g_ctrl_buttons;
#endif

	bool cf_sys_ok = false;
	struct hw_ext_snapshot cf_sys = {0};
#ifdef _WIN32
	if (hw_ext_cf20_snapshot(&cf_sys)) {
		cf_sys_ok = true;
		if (cf_sys.source == HWREXT_SOURCE_CF20_BLE) {
			hw_ctrl_buttons_add_phys(&cf_sys, &sb);
		}
	}
#endif

	int32_t sys_btn_map[HW_BTN_COUNT];
	hw_ctrl_btn_map_load(sys_btn_map);
	struct hw_ctrl_logical sl, sr;
	hw_ctrl_logical_from_buttons(&sb, true, sys_btn_map, &sl);
	hw_ctrl_logical_from_buttons(&sb, false, sys_btn_map, &sr);
	// Runtime overlay menu key: only buttons explicitly mapped to MENU (target 6).
	// The right red ball defaults to MENU+SYSTEM (target 8) which is for game
	// system actions, so it does not toggle the runtime menu by default.
	out->menu = sl.menu_pure || sr.menu_pure;
	out->trigger[0] = sl.trigger;
	out->trigger[1] = sr.trigger;
	out->grip[0] = sl.grip;
	out->grip[1] = sr.grip;
	out->stick[0].x = sb.l_sx;
	out->stick[0].y = sb.l_sy;
	out->stick[1].x = sb.r_sx;
	out->stick[1].y = sb.r_sy;

bool ext_ok = cf_sys_ok;
#ifdef _WIN32
	if (!huawei_kit_controllers_active()) {
		for (int eh = 0; eh < 2; eh++) {
			struct hw_ext_snapshot cf;
			if (!hw_ext_input_snapshot(eh == 0, &cf) || !cf.connected) {
				continue;
			}
			if (cf.source == HWREXT_SOURCE_CF20_BLE) {
				// CF20 was already folded into sb/sl/sr through the 6DoF
				// remap table above.
				continue;
			}
			ext_ok = true;
			out->menu = out->menu || ((cf.buttons & HWREXT_LBTN_MENU) != 0);
			out->trigger[eh] = (cf.buttons & HWREXT_LBTN_TRIGGER) != 0;
			out->grip[eh] = (cf.buttons & HWREXT_LBTN_GRIP) != 0;
			out->stick[eh].x = cf.stick[0];
			out->stick[eh].y = cf.stick[1];
		}
	}
#endif
	out->input_valid = hid_fresh || fake_any || ext_ok || out->hand_valid[0] || out->hand_valid[1];

	return out->head_valid || out->hand_valid[0] || out->hand_valid[1];
}

void
hwrx_sysui_set_hand_offset(int hand, struct xrt_vec3 offset)
{
	if (hand < 0 || hand > 1) {
		return;
	}
	g_hand_off[hand] = offset;
}

struct xrt_vec3
hwrx_sysui_get_hand_offset(int hand)
{
	if (hand < 0 || hand > 1) {
		struct xrt_vec3 zero = {0.0f, 0.0f, 0.0f};
		return zero;
	}
	return g_hand_off[hand];
}

