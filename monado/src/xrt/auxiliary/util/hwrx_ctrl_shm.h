// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared memory contract between the runtime (monado-service /
 *         openxr_monado) and the standalone overlay applications
 *         (hwrx-overlay.exe desktop|menu|calib).
 *
 * Pure POD + static inline helpers, no runtime headers, so the same file is
 * compiled into the service, the OpenXR client DLL and the overlay tools.
 *
 * Two named blocks, both in the session local namespace:
 *
 *  Local\HuaweiXR_Ctrl
 *      runtime -> overlays: state (calibration open, live IPD, recenter
 *      generation, main application visible, runtime heartbeat)
 *      overlays -> runtime: one command slot per overlay role, single writer
 *      desktop overlay -> calib overlay: the frozen desktop anchor frame
 *  Local\HuaweiXR_Input
 *      runtime -> overlays: the controller / head pose snapshot the old
 *      in-compositor menu read directly (hwrx_sysui_input).
 *
 * Seqlocks: every multi-field section carries a 32-bit sequence counter that
 * is odd while being written and even when stable.
 *
 * Pure ASCII on purpose (MSVC C4819).
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define HWRX_CTRL_SHM_NAME "Local\\HuaweiXR_Ctrl"
#define HWRX_INPUT_SHM_NAME "Local\\HuaweiXR_Input"
#define HWRX_PERF_SHM_NAME "Local\\HuaweiXR_Perf"
#define HWRX_CTRL_SHM_MAGIC 0x48575258u /* 'HWRX' */
#define HWRX_CTRL_SHM_VERSION 1u
#define HWRX_PERF_SHM_MAGIC 0x48575250u /* 'HWRP' */
#define HWRX_PERF_SHM_VERSION 3u

/* Overlay roles; index into hwrx_shm_ctrl::slots. */
enum hwrx_shm_role
{
	HWRX_ROLE_DESKTOP = 0,
	HWRX_ROLE_MENU = 1,
	HWRX_ROLE_CALIB = 2,
	HWRX_ROLE_COUNT = 3,
};

/* Commands an overlay can send to the runtime. */
enum hwrx_shm_cmd_kind
{
	HWRX_CMD_NONE = 0,
	HWRX_CMD_RECENTER = 1,    /*!< re-anchor the session heading (bumps recenter_gen) */
	HWRX_CMD_SET_IPD = 2,     /*!< f0 = software IPD in millimetres (55..71) */
	HWRX_CMD_CALIB_OPEN = 3,  /*!< calibration space became visible */
	HWRX_CMD_CALIB_DONE = 4,  /*!< calibration space closed */
	HWRX_CMD_PASSTHROUGH = 5, /*!< f0 = 1 on / 0 off: camera passthrough background */
	HWRX_CMD_SET_PROFILE = 6, /*!< f0 = 0 Touch (oculus/touch_controller) / 1 Generic */
	HWRX_CMD_SET_BUTTON = 7,  /*!< i0 = button index (0..11, -1 = reset all), i1 = target (0..8) */

	/* Reserved command kinds for the future space calibration (spacecal)
	 * module, see 06-文档/空间校准-spacecal-接口预留-20261223.md.
	 * The current runtime ignores them (default: break in hwrx_ctrl.c).
	 * Do not renumber. */
	HWRX_CMD_SPACECAL_BEGIN = 8,  /*!< f0 = constraint (0 yaw_only / 1 full_6dof), i0 = provider id */
	HWRX_CMD_SPACECAL_FEED = 9,   /*!< i0 = source device index, i1 = target device index */
	HWRX_CMD_SPACECAL_APPLY = 10, /*!< i0 = profile / target index (0 = active profile) */
	HWRX_CMD_SPACECAL_CANCEL = 11,/*!< cancel the current sampling session */

	/* 6DoF controller calibration flow (overlay menu -> runtime).
	 * SET: i0 = hand (0 left / 1 right); the correction quaternion (xyzw)
	 *      is staged in hwrx_shm_ctrl::ctrl_calib_cmd_q before sending.
	 * RESET: clear both hands and restore the factory-overlay defaults.
	 * Do not renumber. */
	HWRX_CMD_CTRL_CALIB_SET = 12,
	HWRX_CMD_CTRL_CALIB_RESET = 13,

	/* Global vertical-sync toggle from the menu overlay (all apps share the
	 * runtime compositor): f0 = 1 on (FIFO), 0 off (IMMEDIATE).
	 * Do not renumber. */
	HWRX_CMD_VSYNC = 14,
};

/* Number of remappable physical controller buttons (6 per hand):
 * L: trigger, grip, X, Y, stick click, menu
 * R: trigger, grip, A, B, stick click, red ball */
#define HWRX_BTN_COUNT 12

/* Logical targets a physical button can be mapped to. */
enum hwrx_btn_target
{
	HWRX_BTN_TGT_NONE = 0,
	HWRX_BTN_TGT_TRIGGER = 1,
	HWRX_BTN_TGT_GRIP = 2,
	HWRX_BTN_TGT_PRIMARY = 3,
	HWRX_BTN_TGT_SECONDARY = 4,
	HWRX_BTN_TGT_STICK_CLICK = 5,
	HWRX_BTN_TGT_MENU = 6,
	HWRX_BTN_TGT_SYSTEM = 7,
	HWRX_BTN_TGT_MENU_SYSTEM = 8,
	HWRX_BTN_TGT_COUNT = 9,
};

struct hwrx_shm_pose
{
	float px, py, pz;
	float qx, qy, qz, qw;
};

/*! Mirror of struct hwrx_sysui_input (util/hwrx_sysui.h). */
struct hwrx_shm_input
{
	uint32_t head_valid;
	struct hwrx_shm_pose head;
	uint32_t hand_valid[2]; /*!< 0 = left, 1 = right */
	uint32_t hand_fixed[2]; /*!< 1 = fixed-position 3DoF source (CF20), 0 = 6DoF kit */
	struct hwrx_shm_pose hand[2];
	uint32_t menu;
	uint32_t trigger[2];
	uint32_t grip[2];
	uint32_t battery_valid[2];
	uint32_t battery_level[2];
	float stick[2][2];
	uint32_t input_valid; /*!< 1 = fresh controller/remote state present */
	uint64_t source_seq;
};

/*! One command slot, owned by a single overlay role. */
struct hwrx_shm_cmd
{
	volatile uint32_t seq; /*!< incremented after the fields are written */
	int32_t kind;
	float f0;
	float f1;
	int32_t i0;
	int32_t i1;
};

struct hwrx_shm_state
{
	int32_t calib_active;     /*!< 1 while the calibration space is open */
	float ipd_mm;             /*!< current software IPD */
	uint32_t recenter_gen;    /*!< mirrors hwrx_sysui_recenter_generation() */
	uint32_t main_app_visible;/*!< 1 while a primary OpenXR application is visible */
	uint32_t runtime_tick_ms; /*!< GetTickCount() heartbeat of the runtime poll */
	int32_t passthrough;      /*!< 1 while camera passthrough background is on */
	int32_t ctrl_profile;     /*!< 0 Touch (oculus/touch_controller), 1 Generic (khr/generic_controller) */
	int32_t btn_map[HWRX_BTN_COUNT]; /*!< physical button -> hwrx_btn_target */
	int32_t pose_6dof;        /*!< 1 while the 6DoF kit is connected (3DoF fallback otherwise) */
};

struct hwrx_shm_ctrl
{
	volatile uint32_t magic;
	volatile uint32_t version;

	/* runtime -> overlays, seqlock state_seq */
	volatile uint32_t state_seq;
	struct hwrx_shm_state state;

	/* overlay -> runtime, one single-writer slot per role */
	struct hwrx_shm_cmd slots[HWRX_ROLE_COUNT];

	/* desktop overlay -> calib overlay, seqlock anchor_seq */
	volatile uint32_t anchor_seq;
	volatile uint32_t anchor_valid;
	volatile float anchor_px, anchor_py, anchor_pz;
	volatile float anchor_yaw, anchor_pitch;
	volatile float anchor_glide; /*!< 1 while a recenter glide is running */
	volatile float anchor_tex_aspect; /*!< desktop texture height / width */

	/* Seated-app compatibility handshake (driver.seated_app_mode). The OpenXR
	 * state tracker that evaluates the mode runs inside the application
	 * process (openxr_monado.dll), while the driver that applies the reference
	 * origin height lives in monado-service: these two plain words carry the
	 * decision across the process boundary. Appended at the end so older
	 * binaries that map the previous smaller size keep working.
	 *   seated_mode: service -> app, 0 auto (default) / 1 force / 2 off,
	 *                published from HWRX_SEATED_APP_MODE at runtime start.
	 *   seated_app:  app -> service, 1 while the active session runs in
	 *                seated-app mode.
	 *   seated_tick_ms: app heartbeat (monotonic ms) rewritten every frame by
	 *                the seated session; lets the service drop a stale request
	 *                if the app dies without ending/destroying its session. */
	volatile int32_t seated_mode;
	volatile int32_t seated_app;
	volatile uint32_t seated_tick_ms;

	/* 6DoF controller calibration (per-hand correction quaternion applied on
	 * top of the kit's factory grip frame). Appended at the end for the same
	 * backwards-compatibility reason as the seated handshake above.
	 *   ctrl_calib_seq:  seqlock guarding valid/q/gen below
	 *   ctrl_calib_gen:  bumped whenever valid/q change
	 *   valid[2]:        1 = calibrated, 0 = factory default
	 *   q[2][4]:         xyzw right-multiplied correction, hand 0=L 1=R
	 *   cmd_q[4]:        overlay -> runtime payload for CTRL_CALIB_SET */
	volatile uint32_t ctrl_calib_seq;
	volatile uint32_t ctrl_calib_gen;
	volatile int32_t ctrl_calib_valid[2];
	volatile float ctrl_calib_q[2][4];
	volatile float ctrl_calib_cmd_q[4];

	/* Developer-only compatibility mode (compositor.compat_mode): service ->
	 * application, published from HWRX_COMPAT_MODE at runtime start. 1 enables
	 * emulator compatibility: clamp out-of-bounds projection image rectangles
	 * to the swapchain bounds (default 0 keeps strict validation) and report
	 * predictedDisplayPeriod as the actual spacing between predicted display
	 * times for Venture-style emulators (default 0 reports the physical
	 * display refresh period, matching SteamVR-style PC runtimes).
	 * Appended at the end for the same compatibility reason as above. */
	volatile int32_t compat_mode;
};

struct hwrx_shm_input_block
{
	volatile uint32_t seq; /*!< seqlock */
	struct hwrx_shm_input in;
};

/* Runtime performance snapshot for the in-headset HUD. Published once per
 * second by monado-service (present/compose windows), read by the menu
 * overlay only while the user has enabled the performance monitor. A
 * separate mapping keeps the existing ctrl block layout unchanged. */
struct hwrx_shm_perf
{
	volatile uint32_t magic;
	volatile uint32_t version;
	volatile uint32_t seq;       /*!< seqlock guarding all fields below */
	volatile uint32_t valid;     /*!< 1 once present stats have been published */
	volatile float present_rate; /*!< present calls per second (= output fps) */
	volatile float present_mean_ms;
	volatile float present_p95_ms;
	volatile float present_p99_ms;
	volatile float compose_rate;
	volatile float compose_mean_ms;
	volatile float compose_p95_ms;
	volatile float compose_p99_ms;
	/* 主应用（游戏）实际向 OpenXR 运行时提交帧的速率（xrEndFrame/图层提交次数每秒），
	 * 不是合成器输出帧率；app_tick_ms 为最近一次发布时刻，过期后 HUD 显示 --。 */
	volatile float app_rate;
	volatile uint32_t app_tick_ms;
	volatile uint32_t fullscreen_exclusive; /*!< 1 when present path is FSE */
	volatile uint32_t tick_ms;              /*!< writer heartbeat */

	/* HUD 文本由菜单 overlay 写入、运行时畸变着色器直接绘制，不作为额外图层提交。
	 * hud_seq 单独一把 seqlock，避免与运行时每秒写 present/compose 统计的 seq 互相干扰。 */
	volatile uint32_t hud_on;                /*!< 菜单「性能监控」开关，1=显示 */
	volatile uint32_t hud_seq;               /*!< seqlock guarding hud_on/hud_text/hud_tick_ms */
	volatile uint32_t hud_tick_ms;           /*!< 菜单心跳（GetTickCount 低 32 位） */
	char hud_text[64];                       /*!< 形如 "FPS 90 | GPU 39% | CPU 17% | 11.1MS" */
};

#ifdef _WIN32

/*! Open (never create) an existing shared block. Returns NULL when missing. */
static inline void *
hwrx_shm_open_existing(const char *name, size_t size)
{
	HANDLE h = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name);
	if (h == NULL) {
		return NULL;
	}
	void *p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, size);
	CloseHandle(h);
	return p;
}

static inline void
hwrx_shm_barrier(void)
{
	MemoryBarrier();
}

/*! Read the runtime state block (seqlock). Returns 1 on success. */
static inline int
hwrx_shm_state_read(const struct hwrx_shm_ctrl *ctrl, struct hwrx_shm_state *out)
{
	if (ctrl == NULL) {
		return 0;
	}
	for (int tries = 0; tries < 16; tries++) {
		uint32_t s0 = ctrl->state_seq;
		if (s0 & 1u) {
			continue;
		}
		MemoryBarrier();
		struct hwrx_shm_state st;
		st.calib_active = ctrl->state.calib_active;
		st.ipd_mm = ctrl->state.ipd_mm;
		st.recenter_gen = ctrl->state.recenter_gen;
		st.main_app_visible = ctrl->state.main_app_visible;
		st.runtime_tick_ms = ctrl->state.runtime_tick_ms;
		st.passthrough = ctrl->state.passthrough;
		st.ctrl_profile = ctrl->state.ctrl_profile;
		for (int bi = 0; bi < HWRX_BTN_COUNT; bi++) {
			st.btn_map[bi] = ctrl->state.btn_map[bi];
		}
		st.pose_6dof = ctrl->state.pose_6dof;
		MemoryBarrier();
		uint32_t s1 = ctrl->state_seq;
		if (s0 == s1) {
			if (out != NULL) {
				*out = st;
			}
			return 1;
		}
	}
	return 0;
}

/*! Read the 6DoF controller calibration block (seqlock). Returns 1 on success.
 * Invalid hands are returned with the identity quaternion. */
static inline int
hwrx_shm_ctrl_calib_read(const struct hwrx_shm_ctrl *ctrl,
                         int32_t valid_out[2],
                         float q_out[2][4],
                         uint32_t *gen_out)
{
	if (ctrl == NULL) {
		return 0;
	}
	for (int tries = 0; tries < 16; tries++) {
		uint32_t s0 = ctrl->ctrl_calib_seq;
		if (s0 & 1u) {
			continue;
		}
		MemoryBarrier();
		uint32_t gen = ctrl->ctrl_calib_gen;
		int32_t v[2];
		float q[2][4];
		for (int h = 0; h < 2; h++) {
			v[h] = ctrl->ctrl_calib_valid[h];
			for (int k = 0; k < 4; k++) {
				q[h][k] = ctrl->ctrl_calib_q[h][k];
			}
		}
		MemoryBarrier();
		uint32_t s1 = ctrl->ctrl_calib_seq;
		if (s0 == s1) {
			for (int h = 0; h < 2; h++) {
				int ok = (v[h] != 0);
				float n2 = q[h][0] * q[h][0] + q[h][1] * q[h][1] + q[h][2] * q[h][2] + q[h][3] * q[h][3];
				if (!ok || n2 < 1e-6f) {
					v[h] = 0;
					q[h][0] = 0.0f;
					q[h][1] = 0.0f;
					q[h][2] = 0.0f;
					q[h][3] = 1.0f;
				}
				if (valid_out != NULL) valid_out[h] = v[h];
				if (q_out != NULL) {
					for (int k = 0; k < 4; k++) q_out[h][k] = q[h][k];
				}
			}
			if (gen_out != NULL) *gen_out = gen;
			return 1;
		}
	}
	return 0;
}

/*! Read the desktop anchor frame (seqlock). Returns 1 on success. */
static inline int
hwrx_shm_anchor_read(const struct hwrx_shm_ctrl *ctrl,
                     uint32_t *valid,
                     float *px,
                     float *py,
                     float *pz,
                     float *yaw,
                     float *pitch,
                     float *glide,
                     float *tex_aspect)
{
	if (ctrl == NULL) {
		return 0;
	}
	for (int tries = 0; tries < 16; tries++) {
		uint32_t s0 = ctrl->anchor_seq;
		if (s0 & 1u) {
			continue;
		}
		MemoryBarrier();
		uint32_t v = ctrl->anchor_valid;
		float x = ctrl->anchor_px;
		float y = ctrl->anchor_py;
		float z = ctrl->anchor_pz;
		float ya = ctrl->anchor_yaw;
		float pi = ctrl->anchor_pitch;
		float gl = ctrl->anchor_glide;
		float ta = ctrl->anchor_tex_aspect;
		MemoryBarrier();
		uint32_t s1 = ctrl->anchor_seq;
		if (s0 == s1) {
			if (valid) *valid = v;
			if (px) *px = x;
			if (py) *py = y;
			if (pz) *pz = z;
			if (yaw) *yaw = ya;
			if (pitch) *pitch = pi;
			if (glide) *glide = gl;
			if (tex_aspect) *tex_aspect = ta;
			return 1;
		}
	}
	return 0;
}

/*! Read the input snapshot block (seqlock). Returns 1 on success. */
static inline int
hwrx_shm_input_read(const struct hwrx_shm_input_block *blk, struct hwrx_shm_input *out)
{
	if (blk == NULL) {
		return 0;
	}
	for (int tries = 0; tries < 16; tries++) {
		uint32_t s0 = blk->seq;
		if (s0 & 1u) {
			continue;
		}
		MemoryBarrier();
		struct hwrx_shm_input in;
		in.head_valid = blk->in.head_valid;
		in.head = blk->in.head;
		in.hand_valid[0] = blk->in.hand_valid[0];
		in.hand_valid[1] = blk->in.hand_valid[1];
		in.hand_fixed[0] = blk->in.hand_fixed[0];
		in.hand_fixed[1] = blk->in.hand_fixed[1];
		in.hand[0] = blk->in.hand[0];
		in.hand[1] = blk->in.hand[1];
		in.menu = blk->in.menu;
		in.trigger[0] = blk->in.trigger[0];
		in.trigger[1] = blk->in.trigger[1];
		in.grip[0] = blk->in.grip[0];
		in.grip[1] = blk->in.grip[1];
		in.battery_valid[0] = blk->in.battery_valid[0];
		in.battery_valid[1] = blk->in.battery_valid[1];
		in.battery_level[0] = blk->in.battery_level[0];
		in.battery_level[1] = blk->in.battery_level[1];
		in.stick[0][0] = blk->in.stick[0][0];
		in.stick[0][1] = blk->in.stick[0][1];
		in.stick[1][0] = blk->in.stick[1][0];
		in.stick[1][1] = blk->in.stick[1][1];
		in.input_valid = blk->in.input_valid;
		in.source_seq = blk->in.source_seq;
		MemoryBarrier();
		uint32_t s1 = blk->seq;
		if (s0 == s1) {
			if (out != NULL) {
				*out = in;
			}
			return 1;
		}
	}
	return 0;
}

/*! Read the runtime performance block (seqlock). Returns 1 on success. */
static inline int
hwrx_shm_perf_read(const struct hwrx_shm_perf *p, struct hwrx_shm_perf *out)
{
	if (p == NULL) {
		return 0;
	}
	for (int tries = 0; tries < 16; tries++) {
		uint32_t s0 = p->seq;
		if (s0 & 1u) {
			continue;
		}
		MemoryBarrier();
		struct hwrx_shm_perf t;
		t.magic = p->magic;
		t.version = p->version;
		t.seq = s0;
		t.valid = p->valid;
		t.present_rate = p->present_rate;
		t.present_mean_ms = p->present_mean_ms;
		t.present_p95_ms = p->present_p95_ms;
		t.present_p99_ms = p->present_p99_ms;
		t.compose_rate = p->compose_rate;
		t.compose_mean_ms = p->compose_mean_ms;
		t.compose_p95_ms = p->compose_p95_ms;
		t.compose_p99_ms = p->compose_p99_ms;
		t.app_rate = p->app_rate;
		t.app_tick_ms = p->app_tick_ms;
		t.fullscreen_exclusive = p->fullscreen_exclusive;
		t.tick_ms = p->tick_ms;
		MemoryBarrier();
		uint32_t s1 = p->seq;
		if (s0 == s1) {
			if (out != NULL) {
				*out = t;
			}
			return 1;
		}
	}
	return 0;
}

/*! Read the HUD switch/text published by the menu overlay (seqlock). Returns 1 on
 * success; text is NUL terminated and tick_out is the writer's GetTickCount. */
static inline int
hwrx_shm_hud_read(const struct hwrx_shm_perf *p, int *on_out, char *text, size_t cap, uint32_t *tick_out)
{
	if (p == NULL) {
		return 0;
	}
	if (text != NULL && cap > 0) {
		text[0] = '\0';
	}
	for (int tries = 0; tries < 16; tries++) {
		uint32_t s0 = p->hud_seq;
		if (s0 & 1u) {
			continue;
		}
		MemoryBarrier();
		uint32_t on = p->hud_on;
		uint32_t tick = p->hud_tick_ms;
		char tmp[64];
		for (int i = 0; i < 63; i++) {
			tmp[i] = p->hud_text[i];
		}
		tmp[63] = '\0';
		MemoryBarrier();
		uint32_t s1 = p->hud_seq;
		if (s0 == s1) {
			if (on_out != NULL) {
				*on_out = (int)on;
			}
			if (tick_out != NULL) {
				*tick_out = tick;
			}
			if (text != NULL && cap > 0) {
				size_t n = 0;
				while (n + 1 < cap && n < 63 && tmp[n] != '\0') {
					text[n] = tmp[n];
					n++;
				}
				text[n] = '\0';
			}
			return 1;
		}
	}
	return 0;
}

/*! Process-wide cached mapping of the control block (read side only). */
static inline struct hwrx_shm_ctrl *
hwrx_shm_get_ctrl(void)
{
	static struct hwrx_shm_ctrl *g_ptr = NULL;
	struct hwrx_shm_ctrl *p = g_ptr;
	if (p == NULL) {
		p = (struct hwrx_shm_ctrl *)hwrx_shm_open_existing(HWRX_CTRL_SHM_NAME, sizeof(struct hwrx_shm_ctrl));
		if (p != NULL && p->magic == HWRX_CTRL_SHM_MAGIC && p->version == HWRX_CTRL_SHM_VERSION) {
			g_ptr = p;
		} else {
			p = NULL;
		}
	}
	return p;
}

/*! Process-wide cached mapping of the input block. */
static inline const struct hwrx_shm_input_block *
hwrx_shm_get_input(void)
{
	static const struct hwrx_shm_input_block *g_ptr = NULL;
	const struct hwrx_shm_input_block *p = g_ptr;
	if (p == NULL) {
		p = (const struct hwrx_shm_input_block *)hwrx_shm_open_existing(HWRX_INPUT_SHM_NAME,
		                                                               sizeof(struct hwrx_shm_input_block));
		if (p != NULL) {
			g_ptr = p;
		}
	}
	return p;
}

/*! Live IPD in metres published by the runtime; 0 when unavailable. */
static inline float
hwrx_shm_ipd_m(void)
{
	struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
	if (ctrl == NULL) {
		return 0.0f;
	}
	struct hwrx_shm_state st;
	if (!hwrx_shm_state_read(ctrl, &st)) {
		return 0.0f;
	}
	if (st.ipd_mm < 30.0f || st.ipd_mm > 90.0f) {
		return 0.0f;
	}
	return st.ipd_mm / 1000.0f;
}

/*! Queue one command from an overlay role to the runtime. */
static inline void
hwrx_shm_send_cmd(struct hwrx_shm_ctrl *ctrl, int role, int kind, float f0, float f1, int i0, int i1)
{
	if (ctrl == NULL || role < 0 || role >= HWRX_ROLE_COUNT) {
		return;
	}
	struct hwrx_shm_cmd *c = &ctrl->slots[role];
	c->kind = kind;
	c->f0 = f0;
	c->f1 = f1;
	c->i0 = i0;
	c->i1 = i1;
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&c->seq);
}

#endif /* _WIN32 */