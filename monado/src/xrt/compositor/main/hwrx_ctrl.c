// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Runtime side of the overlay control channel. See hwrx_ctrl.h.
 *
 * Plain ASCII on purpose (MSVC C4819 / code page 936).
 */

#include "hwrx_ctrl.h"

#include "util/hwrx_ctrl_shm.h"
#include "util/hwrx_sysui.h"
#include "util/hwrx_tune.h"
#include "util/u_logging.h"

#include "main/hwrx_settings.h"
#include "main/comp_passthrough.h"
#include "../../drivers/huawei/huawei_interface.h"

#include "os/os_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

static bool g_inited = false;
static HANDLE g_ctrl_handle = NULL;
static struct hwrx_shm_ctrl *g_ctrl = NULL;
static HANDLE g_input_handle = NULL;
static struct hwrx_shm_input_block *g_input = NULL;
/* 性能监控 HUD 共享内存：由运行时每秒写入一次 present/compose 窗口统计，
 * HUD 关闭时不读取、不产生额外采样。 */
static HANDLE g_perf_handle = NULL;
static struct hwrx_shm_perf *g_perf = NULL;

static uint32_t g_last_cmd_seq[HWRX_ROLE_COUNT];
static bool g_main_visible = false;
static bool g_calib_active = false;
static float g_ipd_mm = 65.0f; /* default software IPD (user-tuned value 65 mm) */
static int32_t g_ctrl_profile = 0; /* 0 = Touch (oculus/touch_controller), 1 = Generic */
static int32_t g_btn_map[HWRX_BTN_COUNT] = {
	HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY, HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU,
	HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY, HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU_SYSTEM,
};
static uint64_t g_input_seq = 0;
static int32_t g_ctrl_calib_valid[2] = {0, 0};
static float g_ctrl_calib_q[2][4] = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
static uint32_t g_ctrl_calib_gen = 0;
/* 主菜单「垂直同步」全局开关：1=开（FIFO），0=关（IMMEDIATE）；gen 每次菜单切换递增。 */
static bool g_vsync_on = true;
static uint32_t g_vsync_gen = 0;
static CRITICAL_SECTION g_state_lock;
static bool g_state_lock_ready = false;

/* ------------------------------------------------- 6DoF controller calib */

static void
ctrl_calib_publish(void)
{
	if (g_ctrl == NULL) {
		return;
	}
#ifdef _WIN32
	InterlockedIncrement((volatile LONG *)&g_ctrl->ctrl_calib_seq); /* odd: writing */
	MemoryBarrier();
#endif
	g_ctrl->ctrl_calib_gen = g_ctrl_calib_gen;
	for (int h = 0; h < 2; h++) {
		g_ctrl->ctrl_calib_valid[h] = g_ctrl_calib_valid[h];
		for (int k = 0; k < 4; k++) {
			g_ctrl->ctrl_calib_q[h][k] = g_ctrl_calib_q[h][k];
		}
	}
#ifdef _WIN32
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&g_ctrl->ctrl_calib_seq); /* even: stable */
#endif
}

static void
ctrl_calib_path(char *out, size_t n)
{
	const char *state = hwrx_settings_path();
	snprintf(out, n, "%s.ctrl6dof", (state != NULL && state[0] != '\0') ? state : "hwrx.desktop.state");
}

static void
ctrl_calib_reset_defaults(void)
{
	for (int h = 0; h < 2; h++) {
		g_ctrl_calib_valid[h] = 0;
		g_ctrl_calib_q[h][0] = 0.0f;
		g_ctrl_calib_q[h][1] = 0.0f;
		g_ctrl_calib_q[h][2] = 0.0f;
		g_ctrl_calib_q[h][3] = 1.0f;
	}
}

static void
ctrl_calib_save_to_file(void)
{
	char path[600];
	ctrl_calib_path(path, sizeof(path));
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		U_LOG_W("HWRX-CTRL: cannot write %s", path);
		return;
	}
	for (int h = 0; h < 2; h++) {
		fprintf(f, "%d %.9g %.9g %.9g %.9g\n", (int)g_ctrl_calib_valid[h],
		        (double)g_ctrl_calib_q[h][0], (double)g_ctrl_calib_q[h][1], (double)g_ctrl_calib_q[h][2],
		        (double)g_ctrl_calib_q[h][3]);
	}
	fclose(f);
}

static void
ctrl_calib_load_from_file(void)
{
	ctrl_calib_reset_defaults();
	char path[600];
	ctrl_calib_path(path, sizeof(path));
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return;
	}
	for (int h = 0; h < 2; h++) {
		int v = 0;
		float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
		if (fscanf(f, "%d %f %f %f %f", &v, &x, &y, &z, &w) != 5) {
			break;
		}
		float n2 = x * x + y * y + z * z + w * w;
		if (v != 0 && n2 > 1e-6f) {
			float inv = 1.0f / sqrtf(n2);
			g_ctrl_calib_valid[h] = 1;
			g_ctrl_calib_q[h][0] = x * inv;
			g_ctrl_calib_q[h][1] = y * inv;
			g_ctrl_calib_q[h][2] = z * inv;
			g_ctrl_calib_q[h][3] = w * inv;
		}
	}
	fclose(f);
}

/* ------------------------------------------------------------ state write */

static void
ctrl_publish_state_locked_proto(void)
{
	if (g_ctrl == NULL) {
		return;
	}
	if (g_state_lock_ready) {
		EnterCriticalSection(&g_state_lock);
	}
#ifdef _WIN32
	InterlockedIncrement((volatile LONG *)&g_ctrl->state_seq); /* odd: writing */
	MemoryBarrier();
#endif
	g_ctrl->state.calib_active = g_calib_active ? 1 : 0;
	g_ctrl->state.ipd_mm = g_ipd_mm;
	g_ctrl->state.recenter_gen = hwrx_sysui_recenter_generation();
	g_ctrl->state.main_app_visible = g_main_visible ? 1u : 0u;
	g_ctrl->state.passthrough = comp_passthrough_is_enabled() ? 1 : 0;
	g_ctrl->state.ctrl_profile = g_ctrl_profile;
	g_ctrl->state.pose_6dof = huawei_kit_connected() ? 1 : 0;
	for (int bi = 0; bi < HWRX_BTN_COUNT; bi++) {
		g_ctrl->state.btn_map[bi] = g_btn_map[bi];
	}
#ifdef _WIN32
	g_ctrl->state.runtime_tick_ms = (uint32_t)(GetTickCount64() & 0xffffffffu);
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&g_ctrl->state_seq); /* even: stable */
#endif
	if (g_state_lock_ready) {
		LeaveCriticalSection(&g_state_lock);
	}
}

/* --------------------------------------------------------- IPD persistence */

/*! Keep hwrx.config.json in sync so the IPD survives a runtime restart
 *  (run_runtime.ps1 turns render.ipd_mm into OXR_DEBUG_IPD_MM). */
static void
ctrl_persist_ipd_mm(float mm)
{
	const char *env = getenv("HWRX_CONFIG_JSON");
	char path[512];
	snprintf(path, sizeof(path), "%s",
	         (env != NULL && env[0] != '\0') ? env : "D:\\huawei\\monado\\hwrx.config.json");

	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return;
	}
	static char buf[65536];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';

	char *key = strstr(buf, "\"ipd_mm\"");
	if (key == NULL) {
		return;
	}
	char *p = strchr(key, ':');
	if (p == NULL) {
		return;
	}
	p++;
	while (*p == ' ' || *p == '\t') {
		p++;
	}
	char *num = p;
	while ((*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '+') {
		p++;
	}
	if (p == num) {
		return;
	}

	char val[32];
	snprintf(val, sizeof(val), "%.1f", (double)mm);
	size_t pre = (size_t)(num - buf);
	size_t post = n - (size_t)(p - buf);
	static char out[65536];
	if (pre + strlen(val) + post + 1 >= sizeof(out)) {
		return;
	}
	memcpy(out, buf, pre);
	memcpy(out + pre, val, strlen(val));
	memcpy(out + pre + strlen(val), p, post);
	size_t olen = pre + strlen(val) + post;
	out[olen] = '\0';

	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.ipd.tmp", path);
	FILE *g = fopen(tmp, "wb");
	if (g == NULL) {
		return;
	}
	size_t w = fwrite(out, 1, olen, g);
	fclose(g);
	if (w != olen || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileA(tmp);
		return;
	}
	U_LOG_I("HWRX-CTRL: ipd %.1f mm saved to %s", (double)mm, path);
}

/* ------------------------------------------------- controller profile persist */

/*! Small companion file next to the settings file: "touch" or "generic".
 *  Kept outside hwrx.desktop.state on purpose - the control centre rewrites
 *  that file wholesale and only carries a few known keys over. */
static void
ctrl_profile_path(char *out, size_t n)
{
	const char *state = hwrx_settings_path();
	snprintf(out, n, "%s.ctrl_profile", (state != NULL && state[0] != '\0') ? state : "hwrx.desktop.state");
}

static void
ctrl_persist_ctrl_profile(int32_t profile)
{
	char path[600];
	ctrl_profile_path(path, sizeof(path));
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	fputs(profile == 1 ? "generic\n" : "touch\n", f);
	fclose(f);
}

static int32_t
ctrl_load_ctrl_profile(void)
{
	char path[600];
	ctrl_profile_path(path, sizeof(path));
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return 0;
	}
	char buf[32] = {0};
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	(void)n;
	fclose(f);
	if (strstr(buf, "generic") != NULL || (buf[0] == '1' && (buf[1] == '\n' || buf[1] == '\r' || buf[1] == '\0'))) {
		return 1;
	}
	return 0;
}

/* ------------------------------------------------- button map persist */

static const int32_t k_btn_map_default[HWRX_BTN_COUNT] = {
	HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY, HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU,
	HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY, HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU_SYSTEM,
};

/*! Companion file: 12 comma separated target ids. Same reasoning as the
 *  ctrl_profile file - the control centre rewrites hwrx.desktop.state. */
static void
ctrl_btnmap_path(char *out, size_t n)
{
	const char *state = hwrx_settings_path();
	snprintf(out, n, "%s.btnmap", (state != NULL && state[0] != '\0') ? state : "hwrx.desktop.state");
}

static void
ctrl_persist_btn_map(void)
{
	char path[600];
	ctrl_btnmap_path(path, sizeof(path));
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	for (int i = 0; i < HWRX_BTN_COUNT; i++) {
		fprintf(f, "%d%s", (int)g_btn_map[i], i + 1 < HWRX_BTN_COUNT ? "," : "\n");
	}
	fclose(f);
}

static void
ctrl_load_btn_map(void)
{
	memcpy(g_btn_map, k_btn_map_default, sizeof(g_btn_map));
	char path[600];
	ctrl_btnmap_path(path, sizeof(path));
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return;
	}
	char buf[256] = {0};
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	(void)n;
	fclose(f);
	const char *p = buf;
	for (int i = 0; i < HWRX_BTN_COUNT; i++) {
		char *end = NULL;
		long v = strtol(p, &end, 10);
		if (end == p) {
			break;
		}
		if (v >= 0 && v < HWRX_BTN_TGT_COUNT) {
			g_btn_map[i] = (int32_t)v;
		}
		p = end;
		if (*p == ',') {
			p++;
		}
	}
}

/* --------------------------------------------------------------- commands */

static void
ctrl_handle_cmd(int role, int kind, float f0, float f1, int i0, int i1)
{
	(void)f1;
	(void)i0;
	(void)i1;
	switch (kind) {
	case HWRX_CMD_RECENTER:
		hwrx_sysui_recenter_heading();
		U_LOG_I("HWRX-CTRL: recenter requested by role %d", role);
		break;
	case HWRX_CMD_SET_IPD: {
		float mm = f0;
		if (mm < 55.0f) {
			mm = 55.0f;
		}
		if (mm > 71.0f) {
			mm = 71.0f;
		}
		g_ipd_mm = mm;
		hwrx_tune_set_ipd_m(mm / 1000.0f);
		hwrx_settings_set("ipd_mm", mm);
		ctrl_persist_ipd_mm(mm);
		U_LOG_I("HWRX-CTRL: ipd=%.1f mm (role %d)", (double)mm, role);
		break;
	}
	case HWRX_CMD_CALIB_OPEN:
		if (!g_calib_active) {
			g_calib_active = true;
			U_LOG_I("HWRX-CTRL: calibration space on (role %d)", role);
		}
		break;
	case HWRX_CMD_CALIB_DONE:
		if (g_calib_active) {
			g_calib_active = false;
			U_LOG_I("HWRX-CTRL: calibration space closed (role %d)", role);
		}
		break;
	case HWRX_CMD_PASSTHROUGH:
		comp_passthrough_set_enabled(f0 > 0.5f);
		U_LOG_I("HWRX-CTRL: passthrough=%d (role %d)", f0 > 0.5f ? 1 : 0, role);
		break;
	case HWRX_CMD_SET_PROFILE: {
		int32_t p = f0 >= 0.5f ? 1 : 0;
		if (p != g_ctrl_profile) {
			g_ctrl_profile = p;
			ctrl_persist_ctrl_profile(p);
			U_LOG_I("HWRX-CTRL: ctrl_profile=%s (role %d)", p == 1 ? "generic" : "touch", role);
			ctrl_publish_state_locked_proto();
		}
		break;
	}
	case HWRX_CMD_SET_BUTTON: {
		if (i0 < 0) {
			memcpy(g_btn_map, k_btn_map_default, sizeof(g_btn_map));
			ctrl_persist_btn_map();
			U_LOG_I("HWRX-CTRL: btn_map reset to default (role %d)", role);
			ctrl_publish_state_locked_proto();
		} else if (i0 < HWRX_BTN_COUNT && i1 >= 0 && i1 < HWRX_BTN_TGT_COUNT) {
			if (g_btn_map[i0] != i1) {
				g_btn_map[i0] = i1;
				ctrl_persist_btn_map();
				U_LOG_I("HWRX-CTRL: btn_map[%d] -> %d (role %d)", i0, i1, role);
				ctrl_publish_state_locked_proto();
			}
		}
		break;
	}
	case HWRX_CMD_CTRL_CALIB_SET: {
		int h = i0;
		if (h < 0 || h > 1 || g_ctrl == NULL) {
			break;
		}
		float x = g_ctrl->ctrl_calib_cmd_q[0];
		float y = g_ctrl->ctrl_calib_cmd_q[1];
		float z = g_ctrl->ctrl_calib_cmd_q[2];
		float w = g_ctrl->ctrl_calib_cmd_q[3];
		float n2 = x * x + y * y + z * z + w * w;
		if (n2 < 1e-6f || n2 > 4.0f) {
			U_LOG_W("HWRX-CTRL: 6dof calib rejected hand=%d q-norm2=%.4f", h, (double)n2);
			break;
		}
		float inv = 1.0f / sqrtf(n2);
		g_ctrl_calib_valid[h] = 1;
		g_ctrl_calib_q[h][0] = x * inv;
		g_ctrl_calib_q[h][1] = y * inv;
		g_ctrl_calib_q[h][2] = z * inv;
		g_ctrl_calib_q[h][3] = w * inv;
		g_ctrl_calib_gen++;
		ctrl_calib_save_to_file();
		ctrl_calib_publish();
		U_LOG_I("HWRX-CTRL: 6dof calib SET %s q=(%.5f %.5f %.5f %.5f) (role %d)", h == 0 ? "L" : "R",
		        (double)g_ctrl_calib_q[h][0], (double)g_ctrl_calib_q[h][1], (double)g_ctrl_calib_q[h][2],
		        (double)g_ctrl_calib_q[h][3], role);
		break;
	}
	case HWRX_CMD_CTRL_CALIB_RESET:
		ctrl_calib_reset_defaults();
		g_ctrl_calib_gen++;
		/* Also clear legacy overlay gun trims saved by older builds/states. */
		hwrx_settings_set("gun_yaw", 0.0f);
		hwrx_settings_set("gun_pitch", 35.0f);
		ctrl_calib_save_to_file();
		ctrl_calib_publish();
		U_LOG_I("HWRX-CTRL: 6dof calib RESET to factory defaults (role %d)", role);
		break;
	case HWRX_CMD_VSYNC: {
		bool on = f0 > 0.5f;
		bool changed = (on != g_vsync_on);
		g_vsync_on = on;
		g_vsync_gen++;
		U_LOG_I("HWRX-CTRL: vsync=%d (%s, role %d, gen=%u, changed=%d)", on ? 1 : 0,
		        on ? "FIFO" : "IMMEDIATE", role, (unsigned)g_vsync_gen, changed ? 1 : 0);
		break;
	}
	case HWRX_CMD_NONE:
	default: break;
	}
}

static void
ctrl_poll_commands(void)
{
	if (g_ctrl == NULL) {
		return;
	}
	for (int role = 0; role < HWRX_ROLE_COUNT; role++) {
		struct hwrx_shm_cmd *c = &g_ctrl->slots[role];
		uint32_t s0 = c->seq;
		if (s0 == 0 || s0 == g_last_cmd_seq[role]) {
			continue;
		}
		MemoryBarrier();
		int kind = c->kind;
		float f0 = c->f0;
		float f1 = c->f1;
		int i0 = c->i0;
		int i1 = c->i1;
		MemoryBarrier();
		uint32_t s1 = c->seq;
		if (s0 != s1) {
			continue; /* torn, try again next frame */
		}
		g_last_cmd_seq[role] = s0;
		ctrl_handle_cmd(role, kind, f0, f1, i0, i1);
	}
}

/* ------------------------------------------------------------------ input */

/*! Applied IPD helper: one place so the menu command and the settings poll agree. */
static void
ctrl_apply_ipd_mm(float mm, const char *source)
{
	if (mm < 55.0f) {
		mm = 55.0f;
	}
	if (mm > 71.0f) {
		mm = 71.0f;
	}
	if (fabsf(mm - g_ipd_mm) < 0.01f) {
		return;
	}
	g_ipd_mm = mm;
	hwrx_tune_set_ipd_m(mm / 1000.0f);
	U_LOG_I("HWRX-CTRL: ipd=%.1f mm (%s)", (double)mm, source);
}

/*! Pick up an IPD saved by the control panel (shared state file) without a
 *  runtime restart: the control centre writes ipd_mm into hwrx.desktop.state,
 *  the runtime polls it a few times per second. */
static void
ctrl_poll_settings_ipd(void)
{
	static uint64_t last_ms = 0;
	uint64_t now = GetTickCount64();
	if (last_ms != 0 && now - last_ms < 300) {
		return;
	}
	last_ms = now;
	float mm = 0.0f;
	if (!hwrx_settings_get("ipd_mm", &mm)) {
		return;
	}
	ctrl_apply_ipd_mm(mm, "settings");
}

/*! Carry the seated-app decision from the OpenXR client (openxr_monado.dll,
 *  which evaluates driver.seated_app_mode inside the application process) into
 *  this process, where the driver computes the reference origin height. */
static void
ctrl_poll_seated_app(void)
{
	if (g_ctrl == NULL) {
		return;
	}
	int32_t s = g_ctrl->seated_app;
	uint32_t tick = g_ctrl->seated_tick_ms;
	bool stale = false;
	if (s != 0 && tick != 0) {
		uint32_t now = (uint32_t)(os_monotonic_get_ns() / 1000000ULL);
		if ((uint32_t)(now - tick) > 15000u) {
			/* Owner died without xrEndSession/xrDestroySession. */
			stale = true;
			s = 0;
		}
	}
	static int32_t last = -1;
	if (s != last) {
		last = s;
		hwrx_tune_set_seated_app(s != 0);
		U_LOG_I("HWRX seated-app (service): %s (%s=%d)", s != 0 ? "ON" : "off",
		        stale ? "stale timeout" : "client flag", (int)s);
	}
}

static void
ctrl_publish_input(void)
{
	if (g_input == NULL) {
		return;
	}
	struct hwrx_sysui_input in;
	memset(&in, 0, sizeof(in));
	/* Publish even when no pose is valid (e.g. headset not being worn): the
	 * buttons still reach the overlay menu, which falls back to a rest pose. */
	(void)hwrx_sysui_input_get(&in);
#ifdef _WIN32
	InterlockedIncrement((volatile LONG *)&g_input->seq); /* odd: writing */
	MemoryBarrier();
#endif
	g_input->in.head_valid = in.head_valid ? 1u : 0u;
	g_input->in.head.px = in.head.position.x;
	g_input->in.head.py = in.head.position.y;
	g_input->in.head.pz = in.head.position.z;
	g_input->in.head.qx = in.head.orientation.x;
	g_input->in.head.qy = in.head.orientation.y;
	g_input->in.head.qz = in.head.orientation.z;
	g_input->in.head.qw = in.head.orientation.w;
	for (int h = 0; h < 2; h++) {
		g_input->in.hand_valid[h] = in.hand_valid[h] ? 1u : 0u;
		g_input->in.hand_fixed[h] = in.hand_fixed[h] ? 1u : 0u;
		g_input->in.hand[h].px = in.hand[h].position.x;
		g_input->in.hand[h].py = in.hand[h].position.y;
		g_input->in.hand[h].pz = in.hand[h].position.z;
		g_input->in.hand[h].qx = in.hand[h].orientation.x;
		g_input->in.hand[h].qy = in.hand[h].orientation.y;
		g_input->in.hand[h].qz = in.hand[h].orientation.z;
		g_input->in.hand[h].qw = in.hand[h].orientation.w;
		g_input->in.trigger[h] = in.trigger[h] ? 1u : 0u;
		g_input->in.grip[h] = in.grip[h] ? 1u : 0u;
		g_input->in.battery_valid[h] = in.battery_valid[h] ? 1u : 0u;
		g_input->in.battery_level[h] = in.battery_level[h];
		g_input->in.stick[h][0] = in.stick[h].x;
		g_input->in.stick[h][1] = in.stick[h].y;
	}
	g_input->in.menu = in.menu ? 1u : 0u;
	g_input->in.input_valid = in.input_valid ? 1u : 0u;
	g_input->in.source_seq = in.sequence;
	(void)g_input_seq;
#ifdef _WIN32
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&g_input->seq); /* even: stable */
#endif
}

/* ----------------------------------------------------------------- public */

void
hwrx_ctrl_runtime_init(void)
{
	if (g_inited) {
		return;
	}
	g_inited = true;
	InitializeCriticalSection(&g_state_lock);
	g_state_lock_ready = true;

#ifdef _WIN32
	g_ctrl_handle = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
	                                   (DWORD)sizeof(struct hwrx_shm_ctrl), HWRX_CTRL_SHM_NAME);
	if (g_ctrl_handle != NULL) {
		g_ctrl = (struct hwrx_shm_ctrl *)MapViewOfFile(g_ctrl_handle, FILE_MAP_ALL_ACCESS, 0, 0,
		                                               sizeof(struct hwrx_shm_ctrl));
	}
	if (g_ctrl != NULL) {
		memset(g_ctrl, 0, sizeof(*g_ctrl));
		g_ctrl->magic = HWRX_CTRL_SHM_MAGIC;
		g_ctrl->version = HWRX_CTRL_SHM_VERSION;
	} else {
		U_LOG_W("HWRX-CTRL: could not create %s", HWRX_CTRL_SHM_NAME);
	}

	g_input_handle = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
	                                    (DWORD)sizeof(struct hwrx_shm_input_block), HWRX_INPUT_SHM_NAME);
	if (g_input_handle != NULL) {
		g_input = (struct hwrx_shm_input_block *)MapViewOfFile(g_input_handle, FILE_MAP_ALL_ACCESS, 0, 0,
		                                                        sizeof(struct hwrx_shm_input_block));
	}
	if (g_input != NULL) {
		memset(g_input, 0, sizeof(*g_input));
	} else {
		U_LOG_W("HWRX-CTRL: could not create %s", HWRX_INPUT_SHM_NAME);
	}

	g_perf_handle = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, (DWORD)sizeof(struct hwrx_shm_perf),
	                                   HWRX_PERF_SHM_NAME);
	if (g_perf_handle != NULL) {
		g_perf = (struct hwrx_shm_perf *)MapViewOfFile(g_perf_handle, FILE_MAP_ALL_ACCESS, 0, 0,
		                                               sizeof(struct hwrx_shm_perf));
	}
	if (g_perf != NULL) {
		memset(g_perf, 0, sizeof(*g_perf));
		g_perf->magic = HWRX_PERF_SHM_MAGIC;
		g_perf->version = HWRX_PERF_SHM_VERSION;
	} else {
		U_LOG_W("HWRX-CTRL: could not create %s", HWRX_PERF_SHM_NAME);
	}
#endif

	/* Seed the live IPD override so the compositor renderer and the session
	 * view poses agree from the first frame. */
	{
		float ipd_mm = 65.0f; /* default 65 mm when neither env nor settings file provides one */
		const char *env = getenv("OXR_DEBUG_IPD_MM");
		if (env != NULL && env[0] != '\0' && atof(env) > 0.0) {
			ipd_mm = (float)atof(env);
		} else if (!hwrx_settings_get("ipd_mm", &ipd_mm)) {
			ipd_mm = 65.0f;
		}
		g_ipd_mm = ipd_mm;
		hwrx_tune_set_ipd_m(ipd_mm / 1000.0f);
		// Keep the shared state in step with what we actually started with, so the
		// settings poll below does not pull a stale value back in.
		hwrx_settings_set("ipd_mm", ipd_mm);
		U_LOG_I("HWRX-CTRL: ready, ipd %.1f mm, ctrl=%p input=%p", (double)ipd_mm, (void *)g_ctrl, (void *)g_input);
	}

	g_ctrl_profile = ctrl_load_ctrl_profile();
	U_LOG_I("HWRX-CTRL: controller profile %s", g_ctrl_profile == 1 ? "generic" : "touch");
	ctrl_load_btn_map();
	ctrl_calib_load_from_file();
	ctrl_calib_publish();
	U_LOG_I("HWRX-CTRL: 6dof calib loaded L=%d R=%d", (int)g_ctrl_calib_valid[0], (int)g_ctrl_calib_valid[1]);

	/* Publish the configured seated-app mode for clients: run_runtime.ps1 maps
	 * driver.seated_app_mode (hwrx.config.json) to HWRX_SEATED_APP_MODE here;
	 * the game process started by Steam normally has no HWRX_* environment. */
	if (g_ctrl != NULL) {
		const char *sm = getenv("HWRX_SEATED_APP_MODE");
		int32_t mode = 0; /* auto */
		if (sm != NULL && sm[0] != '\0') {
			if (_stricmp(sm, "force") == 0 || strcmp(sm, "1") == 0) {
				mode = 1;
			} else if (_stricmp(sm, "off") == 0 || strcmp(sm, "0") == 0) {
				mode = 2;
			}
		}
		g_ctrl->seated_mode = mode;
		U_LOG_I("HWRX-CTRL: seated-app mode published to clients: %d (%s)", (int)mode, mode == 1 ? "force" : (mode == 2 ? "off" : "auto"));

		/* Developer-only compatibility mode: games started by Steam have no
		 * HWRX_* environment, so publish the configured switch to clients. */
		const char *cm = getenv("HWRX_COMPAT_MODE");
		int32_t compat = 0;
		if (cm != NULL && cm[0] != '\0' &&
		    (strcmp(cm, "1") == 0 || _stricmp(cm, "true") == 0 || _stricmp(cm, "on") == 0)) {
			compat = 1;
		}
		g_ctrl->compat_mode = compat;
		U_LOG_I("HWRX-CTRL: compat-mode published to clients: %d", (int)compat);
	}

	ctrl_publish_state_locked_proto();
}

void
hwrx_ctrl_runtime_poll(void)
{
	if (!g_inited) {
		return;
	}
	ctrl_poll_commands();
	ctrl_poll_settings_ipd();
	ctrl_poll_seated_app();
	ctrl_publish_input();
	ctrl_publish_state_locked_proto();
}

void
hwrx_ctrl_set_main_app_visible(bool visible)
{
	if (g_main_visible == visible) {
		/* Still refresh the published copy in case it was reset. */
		if (g_ctrl != NULL) {
			ctrl_publish_state_locked_proto();
		}
		return;
	}
	g_main_visible = visible;
	U_LOG_I("HWRX-CTRL: main application visible=%d", (int)visible);
	ctrl_publish_state_locked_proto();
}

bool
hwrx_ctrl_main_app_visible(void)
{
	return g_main_visible;
}

float
hwrx_ctrl_ipd_mm(void)
{
	return g_ipd_mm;
}

bool
hwrx_ctrl_calib_active(void)
{
	return g_calib_active;
}

bool
hwrx_ctrl_vsync_on(void)
{
	return g_vsync_on;
}

uint32_t
hwrx_ctrl_vsync_generation(void)
{
	return g_vsync_gen;
}

/* 写性能快照：seqlock 奇偶序号包住字段写入，读者最多重试 16 次。 */
static void
perf_begin_write(void)
{
	if (g_perf == NULL) {
		return;
	}
#ifdef _WIN32
	InterlockedIncrement((volatile LONG *)&g_perf->seq); /* odd: writing */
	MemoryBarrier();
#endif
}

static void
perf_end_write(void)
{
	if (g_perf == NULL) {
		return;
	}
#ifdef _WIN32
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&g_perf->seq); /* even: stable */
	g_perf->tick_ms = (uint32_t)GetTickCount();
#endif
}

void
hwrx_ctrl_publish_perf_present(double rate, double mean_ms, double p95_ms, double p99_ms, bool fse)
{
	if (g_perf == NULL) {
		return;
	}
	/* present 和 compose 各自每秒回调一次，分别加锁写入各自字段即可；
	 * 用同一个 seqlock 保证 HUD 读到的一组值属于同一个稳定时刻。 */
	perf_begin_write();
	g_perf->present_rate = (float)rate;
	g_perf->present_mean_ms = (float)mean_ms;
	g_perf->present_p95_ms = (float)p95_ms;
	g_perf->present_p99_ms = (float)p99_ms;
	g_perf->fullscreen_exclusive = fse ? 1u : 0u;
	g_perf->valid = 1u;
	perf_end_write();
}

void
hwrx_ctrl_publish_perf_compose(double rate, double mean_ms, double p95_ms, double p99_ms)
{
	if (g_perf == NULL) {
		return;
	}
	perf_begin_write();
	g_perf->compose_rate = (float)rate;
	g_perf->compose_mean_ms = (float)mean_ms;
	g_perf->compose_p95_ms = (float)p95_ms;
	g_perf->compose_p99_ms = (float)p99_ms;
	perf_end_write();
}

void
hwrx_ctrl_publish_perf_app(double rate)
{
	if (g_perf == NULL) {
		return;
	}
	perf_begin_write();
	g_perf->app_rate = (float)rate;
#ifdef _WIN32
	g_perf->app_tick_ms = (uint32_t)GetTickCount();
#endif
	perf_end_write();
}

bool
hwrx_ctrl_hud_read(char *out, size_t cap)
{
	if (g_perf == NULL) {
		return false;
	}
	int on = 0;
	uint32_t tick = 0;
	char tmp[64];
	if (!hwrx_shm_hud_read(g_perf, &on, tmp, sizeof(tmp), &tick) || on == 0) {
		return false;
	}
#ifdef _WIN32
	/* Menu writes a heartbeat every second; hide stale text if it died. */
	if ((uint32_t)(GetTickCount() - tick) > 3000u) {
		return false;
	}
#endif
	if (out == NULL || cap == 0) {
		return false;
	}
	size_t n = 0;
	while (n + 1 < cap && tmp[n] != '\0') {
		out[n] = tmp[n];
		n++;
	}
	out[n] = '\0';
	return n > 0;
}