// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Runtime menu overlay role: the settings panel that used to live
 *         inside the compositor (comp_sysui.c). Same geometry, same row
 *         layout, same interaction (menu key toggles, ray from the right hand
 *         by default, trigger clicks, trigger of the other hand hands the ray
 *         over), but rendered with Direct2D / DirectWrite in its own
 *         XR_EXTX_overlay session and talking to the runtime through
 *         Local\HuaweiXR_Ctrl.
 */
#include "ov_roles.h"
#include "ov_menu_guard.h"
#include "ov_perf.h"
#include "ov_gun.h"
#include "ov_eagle_mesh.h"
#include "ov_hand_mesh.h"
#include "../common/hwrx_launcher.h"

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <stdlib.h>
#include <string.h>

using Microsoft::WRL::ComPtr;

#define SU_W 640
#define SU_H 750

/* Geometry in the world. */
#define SU_DIST 0.70f
#define SU_W_M 0.62f
#define SU_H_M (SU_W_M * (float)SU_H / (float)SU_W)

/* Rows: pixel rectangle of each item inside the texture. */
#define SU_ROW_X 24
#define SU_ROW_W (SU_W - 2 * SU_ROW_X)
#define SU_ROW_Y0 64
#define SU_ROW_H 40
#define SU_ROW_MAX 16
#define SU_CALIB_ROW_COUNT 15

/* Step buttons inside the value rows. */
#define SU_BTN_W 52
#define SU_BTN_MINUS_X 496
#define SU_BTN_PLUS_X 556
#define SU_VALUE_RIGHT 484
#define SU_REMOVE_W 88
#define SU_REMOVE_X (SU_W - SU_ROW_X - SU_REMOVE_W)
#define SU_LAUNCH_PAGE_MAX 10

enum
{
	SU_CLOSED = 0,
	SU_MENU,
};

enum
{
	SU_K_HEADER = 0, /*!< section title row, not clickable */
	SU_K_RECENTER,
	SU_K_IPD,
	SU_K_DIST,
	SU_K_SIZE,
	SU_K_MONITOR,
	SU_K_PASSTHRU,
	SU_K_PERF,
	SU_K_GUNSOUND,
	SU_K_GUNVIB,
	SU_K_CALIB,
	SU_K_CURV,
	SU_K_HEIGHT,
	SU_K_GUNYAW,
	SU_K_GUNPITCH,
	SU_K_CF20_YAW,
	SU_K_CF20_PITCH,
	SU_K_CTRL_CAL_L,
	SU_K_CTRL_CAL_R,
	SU_K_CTRL_CAL_RESET,
	SU_K_DONE,
	SU_K_CLOSE,
	SU_K_LAUNCHER,     /* main page row -> launcher page */
	SU_K_LAUNCH_ITEM,  /* launcher shortcut row (arg: entry index) */
	SU_K_LAUNCH_ADD,   /* launcher add program button */
	SU_K_LAUNCH_BACK,  /* launcher back to main page */
};

enum
{
	SU_PART_ROW = 0,
	SU_PART_MINUS = 1,
	SU_PART_PLUS = 2,
	SU_PART_REMOVE = 3,
};

struct su_row
{
	int kind;
	const wchar_t *label;
	int arg = 0;
};

/* Calibration space page (kept identical; 瞳距 stays here, removed from the main menu).
 * 枪口偏航/俯仰 trim the 6DoF kit hand frame; CF20 偏航/俯仰 do the same job for the
 * fixed-position 3DoF hand pose (its -Z is already the aiming direction, so the
 * default is 0/0 instead of the kit's 35 deg grip tilt). */
static const su_row SU_CALIB_ROWS[SU_CALIB_ROW_COUNT] = {
    {SU_K_IPD, L"瞳距"},          {SU_K_DIST, L"桌面距离"},   {SU_K_SIZE, L"桌面大小"},
    {SU_K_CURV, L"曲率"},         {SU_K_HEIGHT, L"高度"},     {SU_K_GUNYAW, L"枪口偏航"},
    {SU_K_GUNPITCH, L"枪口俯仰"}, {SU_K_CF20_YAW, L"CF20 偏航"}, {SU_K_CF20_PITCH, L"CF20 俯仰"},
    {SU_K_HEADER, L"6DoF 手柄校准"},
    {SU_K_CTRL_CAL_L, L"左手校准"},
    {SU_K_CTRL_CAL_R, L"右手校准"},
    {SU_K_CTRL_CAL_RESET, L"恢复默认"},
    {SU_K_DONE, L"校准完成"},     {SU_K_CLOSE, L"关闭"},
};

static bool
kind_has_steps(int kind)
{
	return kind == SU_K_IPD || kind == SU_K_DIST || kind == SU_K_SIZE || kind == SU_K_MONITOR ||
	       kind == SU_K_CURV || kind == SU_K_HEIGHT ||
	       kind == SU_K_GUNSOUND || kind == SU_K_GUNVIB || kind == SU_K_GUNYAW || kind == SU_K_GUNPITCH ||
	       kind == SU_K_CF20_YAW || kind == SU_K_CF20_PITCH;
}

static bool
kind_is_ctrl_cal(int kind)
{
	return kind == SU_K_CTRL_CAL_L || kind == SU_K_CTRL_CAL_R || kind == SU_K_CTRL_CAL_RESET;
}

static bool
kind_is_launch_item(int kind)
{
	return kind == SU_K_LAUNCH_ITEM;
}

/* Hamilton quaternion helpers (xyzw), used by the 6DoF calibration flow. */
static void
cq_mul(const float a[4], const float b[4], float out[4])
{
	float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
	float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
	float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
	float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
	out[0] = x;
	out[1] = y;
	out[2] = z;
	out[3] = w;
}

static void
cq_conj(const float q[4], float out[4])
{
	out[0] = -q[0];
	out[1] = -q[1];
	out[2] = -q[2];
	out[3] = q[3];
}

static void
cq_normalize(float q[4])
{
	float n = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
	if (n > 1e-6f) {
		float inv = 1.0f / n;
		q[0] *= inv;
		q[1] *= inv;
		q[2] *= inv;
		q[3] *= inv;
	} else {
		q[0] = q[1] = q[2] = 0.0f;
		q[3] = 1.0f;
	}
}

/* ------------------------------------------------------------------ D2D */

struct MenuGfx
{
	ComPtr<ID2D1Factory> factory;
	ComPtr<IDWriteFactory> dwrite;
	ComPtr<IDWriteTextFormat> f_title;
	ComPtr<IDWriteTextFormat> f_label;
	ComPtr<IDWriteTextFormat> f_value_r;
	ComPtr<IDWriteTextFormat> f_btn;
	ComPtr<IDWriteTextFormat> f_hint;
	ComPtr<IDWriteTextFormat> f_status;
	ID2D1SolidColorBrush *bg = NULL, *bar = NULL, *title = NULL, *hover = NULL, *btn = NULL, *btn_hover = NULL,
	                     *btn_border = NULL, *btn_border_hover = NULL, *white = NULL, *value = NULL, *hint = NULL,
	                     *status = NULL, *cursor = NULL;
	bool ready = false;

	bool
	init(void)
	{
		if (ready) {
			return true;
		}
		HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), NULL,
		                               (void **)factory.GetAddressOf());
		if (FAILED(hr) || factory.Get() == NULL) {
			ov_log("menu: D2D1CreateFactory failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)dwrite.GetAddressOf());
		if (FAILED(hr) || dwrite.Get() == NULL) {
			ov_log("menu: DWriteCreateFactory failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		auto mk = [&](float size, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT h, ComPtr<IDWriteTextFormat> &out) {
			HRESULT r = dwrite->CreateTextFormat(L"Microsoft YaHei UI", NULL, w, DWRITE_FONT_STYLE_NORMAL,
			                                     DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &out);
			if (FAILED(r)) {
				r = dwrite->CreateTextFormat(L"Microsoft YaHei", NULL, w, DWRITE_FONT_STYLE_NORMAL,
				                             DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &out);
			}
			if (FAILED(r)) {
				ov_log("menu: CreateTextFormat(%f) failed 0x%08lx", (double)size, (unsigned long)r);
				return false;
			}
			out->SetTextAlignment(h);
			out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
			return true;
		};
		if (!mk(30.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, f_title) ||
		    !mk(24.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, f_label) ||
		    !mk(22.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, f_value_r) ||
		    !mk(32.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, f_btn) ||
		    !mk(15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, f_hint) ||
		    !mk(15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, f_status)) {
			return false;
		}
		ready = true;
		return true;
	}

	void
	make_brushes(ID2D1RenderTarget *rt)
	{
		auto c = [&](float r, float g, float b, float a, ID2D1SolidColorBrush **out) {
			rt->CreateSolidColorBrush(D2D1::ColorF(r, g, b, a), out);
		};
		c(0.05f, 0.06f, 0.08f, 0.92f, &bg);
		c(0.20f, 0.55f, 1.00f, 1.0f, &bar);
		c(0.85f, 0.92f, 1.00f, 1.0f, &title);
		c(0.16f, 0.42f, 0.85f, 0.85f, &hover);
		c(0.16f, 0.30f, 0.50f, 1.0f, &btn);
		c(0.22f, 0.60f, 1.00f, 1.0f, &btn_hover);
		c(0.62f, 0.82f, 1.00f, 0.98f, &btn_border);
		c(1.00f, 0.95f, 0.65f, 1.0f, &btn_border_hover);
		c(1.0f, 1.0f, 1.0f, 1.0f, &white);
		c(0.45f, 0.90f, 1.0f, 1.0f, &value);
		c(0.75f, 0.80f, 0.90f, 0.9f, &hint);
		c(0.55f, 0.95f, 0.65f, 1.0f, &status);
		c(1.0f, 0.85f, 0.25f, 1.0f, &cursor);
	}
};

/* ------------------------------------------------------------------ menu */

struct Menu;
struct MenuRt
{
	/* Owned typed BGRA texture that Direct2D renders into.  The runtime's
	 * swapchain images are TYPELESS, which Direct2D refuses, so each image
	 * gets a typed copy target and the result is CopyResource'd over. */
	ID3D11Texture2D *own = NULL;
	ID2D1RenderTarget *rt = NULL;
	uint64_t ver = 0;
};

/* Aim pose = hand pose * yaw(local +Y) * pitch(local +X) (degrees).  The gun
 * model, the laser beam and the menu hit test all use this pose, so the
 * adjustable offsets in the calibration menu line up the muzzle with the ray. */
static hwrx_shm_pose
aim_pose_of(const hwrx_shm_pose &h, float yaw_deg, float pitch_deg)
{
	float hy = yaw_deg * (float)(M_PI / 180.0) * 0.5f;
	float hp = pitch_deg * (float)(M_PI / 180.0) * 0.5f;
	float cy = cosf(hy), sy = sinf(hy), cp = cosf(hp), sp = sinf(hp);
	/* q_off = q_yaw * q_pitch (Hamilton, xyzw) */
	float ox = cy * sp;
	float oy = sy * cp;
	float oz = -sy * sp;
	float ow = cy * cp;
	/* q = h * q_off */
	float hx = h.qx, hyy = h.qy, hz = h.qz, hw = h.qw;
	hwrx_shm_pose out = h;
	out.qx = hw * ox + hx * ow + hyy * oz - hz * oy;
	out.qy = hw * oy - hx * oz + hyy * ow + hz * ox;
	out.qz = hw * oz + hx * oy - hyy * ox + hz * ow;
	out.qw = hw * ow - hx * ox - hyy * oy - hz * oz;
	return out;
}

struct Menu
{
	MenuGfx gfx;
	std::vector<MenuRt> rts;

	int state = SU_CLOSED;
	int hover_item = -1;
	int hover_part = SU_PART_ROW;
	bool dirty = true;
	uint64_t menu_ver = 0;

	bool prev_menu = false;
	/* menu key hold -> recenter (reset gaze) after 1.5 s */
	bool menu_hold_active = false;
	bool menu_long_done = false;
	long long menu_hold_t0_ms = 0;
	bool prev_trigger[2] = {false, false};
	bool swallow[2] = {false, false};
	int ray_hand = -1;
	int click_hand = 1;
	bool pending_click = false;
	uint64_t last_seq = 0;
	bool have_input = false;
	hwrx_shm_input last_in;

	bool have_head = false;
	hwrx_shm_pose last_head;

	bool ray_hit = false;
	float ray_x = 0, ray_y = 0;

	wchar_t status[96] = {0};
	long long status_until_ms = 0;

	bool calib_active = false;
	bool last_calib = false;
	/* Launcher page: shortcuts shared with hwrx-panel via hwrx.desktop.state.launcher. */
	bool launcher_active = false;
	std::vector<hwrx_launcher_entry> launcher_items;
	std::vector<std::wstring> launcher_row_names;
	int launcher_last_idx = -1;
	long long launcher_last_click_ms = 0;
	long long launcher_poll_ms = 0;
	HANDLE launcher_pick_proc = NULL;
	bool pt_on = false;
	/* 性能监控 HUD：开关持久化在同目录伴生文件 hwrx.desktop.state.perf_hud，开启后即使菜单
	 * 关闭也在注视点左下方显示一排绿色精简数据；关闭时释放全部采样资源。 */
	bool perf_on = false;
	OvPerfHud perf;
	/* Visible rows depend on state / calib, so the list is rebuilt whenever one
	 * of those changes instead of being a fixed static table. */
	std::vector<su_row> cur_rows;
	std::vector<ov_monitor_info> monitors;
	int monitor_index = -1;
	float ipd_mm = 64.0f;
	/* Last IPD we asked the runtime to apply; keeps the display from flickering
	 * back for the frame(s) before the runtime publishes the new value. */
	float ipd_sent = -1.0f;
	long long ipd_sent_ms = 0;
	HANDLE calib_proc = NULL;

	/* cached values for external-change detection */
	float c_dist = -1, c_size = -1, c_curv = -1, c_height = -1, c_ipd = -1;
	float c_snd = -1, c_vib = -1;
	long long last_cfg_ms = 0;

	/* Grip aim offset (degrees) applied on top of the 6DoF hand pose, for the gun
	 * model, the laser and the menu ray.  Live setting: gun_yaw / gun_pitch.
	 * Fixed-position 3DoF hands (CF20) use their own trim, cf20_gun_yaw /
	 * cf20_gun_pitch (default 0/0: their -Z is already the pointing direction). */
	float gun_yaw = 0.0f, gun_pitch = 35.0f;
	float cf20_gun_yaw = 0.0f, cf20_gun_pitch = 0.0f;
	bool hand_fixed[2] = {false, false};
	hwrx_shm_pose aim[2];
	bool aim_valid[2] = {false, false};
	long long last_aim_ms = 0;

	/* 6DoF controller calibration: per-hand correction published by the runtime
	 * in the control block, mirrored here so the menu can show defaults and
	 * compose a re-calibration on top of an existing correction. */
	bool ctrl_cal_valid[2] = {false, false};
	float ctrl_cal_q[2][4] = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
	uint32_t ctrl_cal_gen = 0;
	int calib_sample_hand = -1;     /* -1 idle, 0 left, 1 right: waiting for target aim */
	bool calib_wait_release = false; /* swallow the trigger press that started sampling */
	bool calib_capture = false;      /* trigger edge seen; sample after menu pose is known */

	/* menu pointer gun + laser (ov_gun.cpp) */
	OvGun *gun = NULL;
	float beam_len = OV_GUN_RAY_LEN;

	void
	mark_dirty(void)
	{
		dirty = true;
	}

	void
	set_status(const wchar_t *text)
	{
		wcsncpy_s(status, 96, text, _TRUNCATE);
		status_until_ms = (long long)GetTickCount64() + 2500;
		mark_dirty();
	}

	void
	refresh_monitors(void)
	{
		ov_monitor_info list[16];
		int n = ov_monitors_enumerate(list, 16);
		monitors.clear();
		for (int i = 0; i < n; i++) {
			monitors.push_back(list[i]);
		}
		char cur[64] = {0};
		hwrx_settings_get_str("monitor", cur, sizeof(cur));
		char cur_id[192] = {0};
		hwrx_settings_get_str("monitor_id", cur_id, sizeof(cur_id));
		monitor_index = -1;
		/* Stable PnP id wins over \\.\DISPLAYn because Windows renumbers
		 * adapters after hotplug / topology changes. */
		if (cur_id[0] != '\0') {
			for (int i = 0; i < (int)monitors.size(); i++) {
				if (_stricmp(monitors[i].id, cur_id) == 0) {
					monitor_index = i;
					break;
				}
			}
		}
		if (monitor_index < 0 && cur[0] != '\0') {
			for (int i = 0; i < (int)monitors.size(); i++) {
				if (_stricmp(monitors[i].device, cur) == 0) {
					monitor_index = i;
					break;
				}
			}
		}
		if (monitor_index < 0 && !monitors.empty()) {
			monitor_index = ov_monitors_default_index(monitors.data(), (int)monitors.size());
		}
	}

	void
	refresh_launcher(bool *changed = NULL)
	{
		struct hwrx_launcher_entry tmp[HWRX_LAUNCHER_MAX];
		int n = 0;
		wchar_t sw[1200], file[1200];
		if (hwrx_launcher_state_w(hwrx_settings_path(), sw, 1200) &&
		    hwrx_launcher_state_to_launcher_file(sw, file, 1200)) {
			n = hwrx_launcher_load(file, tmp, HWRX_LAUNCHER_MAX);
		}
		bool diff = ((int)launcher_items.size() != n);
		if (!diff) {
			for (int i = 0; i < n; i++) {
				if (_wcsicmp(launcher_items[i].path, tmp[i].path) != 0) {
					diff = true;
					break;
				}
			}
		}
		if (diff) {
			launcher_items.assign(tmp, tmp + n);
		}
		if (changed != NULL) {
			*changed = diff;
		}
	}

	void
	rebuild_rows(void)
	{
		cur_rows.clear();
		if (calib_active) {
			for (int i = 0; i < SU_CALIB_ROW_COUNT; i++) {
				cur_rows.push_back(SU_CALIB_ROWS[i]);
			}
			return;
		}
		if (launcher_active) {
			refresh_launcher();
			launcher_row_names.clear();
			cur_rows.push_back(su_row{SU_K_HEADER, L"启动器（双击启动，右侧移除）", 0});
			int show = (int)launcher_items.size();
			if (show > SU_LAUNCH_PAGE_MAX) {
				show = SU_LAUNCH_PAGE_MAX;
			}
			launcher_row_names.reserve(show);
			for (int i = 0; i < show; i++) {
				launcher_row_names.push_back(launcher_items[i].name[0] ? launcher_items[i].name
				                                                      : launcher_items[i].path);
			}
			if (show == 0) {
				cur_rows.push_back(su_row{SU_K_HEADER, L"暂无快捷方式：在控制中心「启动器」页拖入 .exe/.lnk", 0});
			}
			for (int i = 0; i < show; i++) {
				cur_rows.push_back(su_row{SU_K_LAUNCH_ITEM, launcher_row_names[i].c_str(), i});
			}
			cur_rows.push_back(su_row{SU_K_LAUNCH_ADD, L"添加程序…", 0});
			cur_rows.push_back(su_row{SU_K_LAUNCH_BACK, L"返回", 0});
			return;
		}
		refresh_monitors();
		/* Main page, grouped. 音量 and 瞳距 were removed (瞳距 lives in 校准空间);
		 * 手柄模式 / 按键映射 / 开发者模式 live in the control centre (hwrx-panel)
		 * only, so this menu carries just the in-headset quick settings. */
		cur_rows.push_back(su_row{SU_K_HEADER, L"显示", 0});
		cur_rows.push_back(su_row{SU_K_RECENTER, L"重置视角", 0});
		cur_rows.push_back(su_row{SU_K_DIST, L"桌面距离", 0});
		cur_rows.push_back(su_row{SU_K_SIZE, L"桌面大小", 0});
		cur_rows.push_back(su_row{SU_K_MONITOR, L"切换屏幕", 0});
		cur_rows.push_back(su_row{SU_K_PASSTHRU, L"相机透视", 0});
		cur_rows.push_back(su_row{SU_K_PERF, L"性能监控", 0});
		/* 桌面预览窗的设置不在这里：预览窗由控制中心/配置管理，呼出菜单只留显示与输入。 */
		cur_rows.push_back(su_row{SU_K_HEADER, L"输入", 0});
		cur_rows.push_back(su_row{SU_K_GUNSOUND, L"开枪声音", 0});
		cur_rows.push_back(su_row{SU_K_GUNVIB, L"开枪震感", 0});
		cur_rows.push_back(su_row{SU_K_CALIB, L"校准空间", 0});
		cur_rows.push_back(su_row{SU_K_LAUNCHER, L"启动器", 0});
		cur_rows.push_back(su_row{SU_K_CLOSE, L"关闭", 0});
	}

	const su_row *
	rows(void) const
	{
		return cur_rows.empty() ? NULL : cur_rows.data();
	}

	int
	rows_count(void) const
	{
		return (int)cur_rows.size();
	}

	float
	getf(const char *key, float def)
	{
		float v = def;
		if (!hwrx_settings_get(key, &v)) {
			return def;
		}
		return v;
	}

	float
	value_of(int kind)
	{
		switch (kind) {
		case SU_K_IPD: return ipd_mm;
		case SU_K_DIST: return getf("distance", 1.30f);
		case SU_K_SIZE: return getf("width", 1.80f);
		case SU_K_CURV: return getf("curvature", 0.0f);
		case SU_K_HEIGHT: return getf("height_pct", 50.0f);
		case SU_K_GUNSOUND: return getf("gun_sound", 0.0f);
		case SU_K_GUNVIB: return getf("gun_vib", 70.0f);
		case SU_K_GUNYAW: return getf("gun_yaw", 0.0f);
		case SU_K_GUNPITCH: return getf("gun_pitch", 35.0f);
		case SU_K_CF20_YAW: return getf("cf20_gun_yaw", 0.0f);
		case SU_K_CF20_PITCH: return getf("cf20_gun_pitch", 0.0f);
		default: return 0.0f;
		}
	}

	void
	format_value(int kind, float v, wchar_t *buf, size_t n)
	{
		switch (kind) {
		case SU_K_IPD:
			if (fabsf(v - roundf(v)) < 0.05f) {
				swprintf(buf, n, L"%.0f mm", (double)v);
			} else {
				swprintf(buf, n, L"%.1f mm", (double)v);
			}
			break;
		case SU_K_DIST:
		case SU_K_SIZE: swprintf(buf, n, L"%.2f 米", (double)v); break;
		case SU_K_CURV: swprintf(buf, n, L"%.0f", (double)v); break;
		case SU_K_HEIGHT: swprintf(buf, n, L"%.0f%%", (double)v); break;
		case SU_K_GUNYAW:
		case SU_K_GUNPITCH:
		case SU_K_CF20_YAW:
		case SU_K_CF20_PITCH: swprintf(buf, n, L"%.0f°", (double)v); break;
		case SU_K_GUNSOUND:
		case SU_K_GUNVIB:
			if (v < 0.5f) {
				swprintf(buf, n, L"关");
			} else {
				swprintf(buf, n, L"%.0f%%", (double)v);
			}
			break;
		case SU_K_MONITOR:
			if (!monitors.empty() && monitor_index >= 0 && monitor_index < (int)monitors.size()) {
				swprintf(buf, n, L"%d/%d %dx%d", monitor_index + 1, (int)monitors.size(), monitors[monitor_index].width,
				         monitors[monitor_index].height);
			} else {
				swprintf(buf, n, L"无可用屏幕");
			}
			break;
		default: buf[0] = 0; break;
		}
	}
};

/* Capture one 6DoF calibration sample: the user points the selected controller
 * at the menu centre crosshair and presses its trigger. Build a world-upright
 * orientation whose -Z points from the controller to the target, then convert
 * the difference from the current (possibly already calibrated) pose into a
 * right-multiplied correction quaternion and send it to the runtime. */
static void
ctrl_calib_capture(Menu &m, struct hwrx_shm_ctrl *ctrl, int hand, float tx, float ty, float tz)
{
	if (hand < 0 || hand > 1) {
		return;
	}
	const hwrx_shm_pose &hp = m.last_in.hand[hand];
	if (!m.last_in.hand_valid[hand] || m.last_in.hand_fixed[hand]) {
		m.set_status(L"6DoF 手柄未连接，无法校准");
		ov_log("menu: ctrl6dof calib capture rejected hand=%d (not a live 6DoF hand)", hand);
		return;
	}
	float dx = tx - hp.px, dy = ty - hp.py, dz = tz - hp.pz;
	float dist = sqrtf(dx * dx + dy * dy + dz * dz);
	if (dist < 0.15f || dist > 5.0f) {
		m.set_status(L"手柄离准星太远，请重新指向准星");
		ov_log("menu: ctrl6dof calib capture rejected hand=%d dist=%.3f", hand, (double)dist);
		return;
	}
	float fx = dx / dist, fy = dy / dist, fz = dz / dist;
	float horiz = sqrtf(fx * fx + fz * fz);
	if (horiz < 0.05f) {
		m.set_status(L"请水平指向准星后重试");
		ov_log("menu: ctrl6dof calib capture rejected hand=%d (vertical aim)", hand);
		return;
	}
	float yaw = atan2f(-fx, -fz);
	float pitch = asinf(fy > 1.0f ? 1.0f : (fy < -1.0f ? -1.0f : fy));
	float dq[4];
	float qx, qy, qz, qw;
	ov_quat_yaw_pitch(yaw, pitch, &qx, &qy, &qz, &qw);
	dq[0] = qx;
	dq[1] = qy;
	dq[2] = qz;
	dq[3] = qw;

	float cur[4] = {hp.qx, hp.qy, hp.qz, hp.qw};
	float cur_conj[4];
	cq_conj(cur, cur_conj);
	float inc[4];
	cq_mul(cur_conj, dq, inc);
	cq_normalize(inc);

	float oldq[4] = {m.ctrl_cal_q[hand][0], m.ctrl_cal_q[hand][1], m.ctrl_cal_q[hand][2], m.ctrl_cal_q[hand][3]};
	if (!m.ctrl_cal_valid[hand]) {
		oldq[0] = oldq[1] = oldq[2] = 0.0f;
		oldq[3] = 1.0f;
	}
	float newq[4];
	cq_mul(oldq, inc, newq);
	cq_normalize(newq);

	if (ctrl != NULL) {
		ctrl->ctrl_calib_cmd_q[0] = newq[0];
		ctrl->ctrl_calib_cmd_q[1] = newq[1];
		ctrl->ctrl_calib_cmd_q[2] = newq[2];
		ctrl->ctrl_calib_cmd_q[3] = newq[3];
		MemoryBarrier();
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_CTRL_CALIB_SET, 0.0f, 0.0f, hand, 0);
	}
	for (int k = 0; k < 4; k++) {
		m.ctrl_cal_q[hand][k] = newq[k];
	}
	m.ctrl_cal_valid[hand] = true;
	m.set_status(hand == 0 ? L"左手校准已保存" : L"右手校准已保存");
	ov_log("menu: ctrl6dof calib saved %s yaw=%.1f pitch=%.1f q=(%.5f %.5f %.5f %.5f)", hand == 0 ? "L" : "R",
	       (double)(yaw * 180.0f / (float)M_PI), (double)(pitch * 180.0f / (float)M_PI), (double)newq[0],
	       (double)newq[1], (double)newq[2], (double)newq[3]);
	m.mark_dirty();
}

static void
render_menu(Menu &m, ID2D1RenderTarget *rt)
{
	if (m.gfx.bg == NULL) {
		m.gfx.make_brushes(rt);
	}
	rt->BeginDraw();
	rt->SetTransform(D2D1::Matrix3x2F::Identity());
	rt->Clear(D2D1::ColorF(0, 0, 0, 0));

	const su_row *rows = m.rows();
	rt->FillRectangle(D2D1::RectF(0, 0, (float)SU_W, (float)SU_H), m.gfx.bg);
	rt->FillRectangle(D2D1::RectF(0, 0, (float)SU_W, 4.0f), m.gfx.bar);

	const wchar_t *title = m.calib_sample_hand >= 0 ? L"6DoF 手柄校准"
	                                                 : (m.calib_active ? L"清晰度校准"
	                                                                   : (m.launcher_active ? L"启动器" : L"运行时设置"));
	rt->DrawText(title, (UINT32)wcslen(title), m.gfx.f_title.Get(), D2D1::RectF(32, 8, 600, 62), m.gfx.title,
	             D2D1_DRAW_TEXT_OPTIONS_CLIP);

	for (int i = 0; i < m.rows_count(); i++) {
		float ry = (float)(SU_ROW_Y0 + SU_ROW_H * i);
		int kind = rows[i].kind;
		if (kind == SU_K_HEADER) {
			/* Group title: small dim text, no hover highlight, not clickable. */
			rt->DrawText(rows[i].label, (UINT32)wcslen(rows[i].label), m.gfx.f_hint.Get(),
			             D2D1::RectF(44, ry + 2, 300, ry + SU_ROW_H - 2), m.gfx.hint, D2D1_DRAW_TEXT_OPTIONS_CLIP);
			continue;
		}
		bool hovered = m.ray_hit && m.hover_item == i;
		if (hovered) {
			rt->FillRectangle(D2D1::RectF((float)SU_ROW_X, ry + 3, (float)(SU_ROW_X + SU_ROW_W), ry + SU_ROW_H - 5),
			                  m.gfx.hover);
		}
		rt->DrawText(rows[i].label, (UINT32)wcslen(rows[i].label), m.gfx.f_label.Get(),
		             D2D1::RectF(48, ry + 2,
		                         kind_is_launch_item(kind) ? (float)(SU_REMOVE_X - 8) : 310.0f,
		                         ry + SU_ROW_H - 2),
		             m.gfx.white, D2D1_DRAW_TEXT_OPTIONS_CLIP);
		if (kind_is_launch_item(kind)) {
			bool hov_rm = hovered && m.hover_part == SU_PART_REMOVE;
			D2D1_RECT_F rm_rc = D2D1::RectF((float)SU_REMOVE_X, ry + 4,
			                                (float)(SU_REMOVE_X + SU_REMOVE_W), ry + SU_ROW_H - 4);
			rt->FillRoundedRectangle(D2D1::RoundedRect(rm_rc, 7.0f, 7.0f),
			                         hov_rm ? m.gfx.btn_hover : m.gfx.btn);
			rt->DrawRoundedRectangle(D2D1::RoundedRect(rm_rc, 7.0f, 7.0f),
			                         hov_rm ? m.gfx.btn_border_hover : m.gfx.btn_border,
			                         hov_rm ? 3.0f : 2.0f);
			const wchar_t *rm_label = L"移除";
			rt->DrawText(rm_label, (UINT32)wcslen(rm_label), m.gfx.f_hint.Get(),
			             D2D1::RectF((float)SU_REMOVE_X + 26.0f, ry + 7.0f,
			                         (float)(SU_REMOVE_X + SU_REMOVE_W), ry + SU_ROW_H - 5.0f),
			             m.gfx.white, D2D1_DRAW_TEXT_OPTIONS_CLIP);
		}
		if (kind == SU_K_PASSTHRU || kind == SU_K_PERF) {
			bool on = (kind == SU_K_PASSTHRU) ? m.pt_on : m.perf_on;
			const wchar_t *t = on ? L"开" : L"关";
			rt->DrawText(t, (UINT32)wcslen(t), m.gfx.f_value_r.Get(),
			             D2D1::RectF(300, ry + 2, (float)SU_VALUE_RIGHT, ry + SU_ROW_H - 2), m.gfx.value,
			             D2D1_DRAW_TEXT_OPTIONS_CLIP);
		}
		if (kind == SU_K_CTRL_CAL_L || kind == SU_K_CTRL_CAL_R) {
			int hand = (kind == SU_K_CTRL_CAL_L) ? 0 : 1;
			const wchar_t *t = m.ctrl_cal_valid[hand] ? L"已校准" : L"默认";
			rt->DrawText(t, (UINT32)wcslen(t), m.gfx.f_value_r.Get(),
			             D2D1::RectF(300, ry + 2, (float)SU_VALUE_RIGHT, ry + SU_ROW_H - 2), m.gfx.value,
			             D2D1_DRAW_TEXT_OPTIONS_CLIP);
		}
		if (kind_has_steps(kind)) {
			wchar_t buf[64];
			m.format_value(kind, m.value_of(kind), buf, 64);
			rt->DrawText(buf, (UINT32)wcslen(buf), m.gfx.f_value_r.Get(),
			             D2D1::RectF(300, ry + 2, (float)SU_VALUE_RIGHT, ry + SU_ROW_H - 2), m.gfx.value,
			             D2D1_DRAW_TEXT_OPTIONS_CLIP);
			bool hov_minus = hovered && m.hover_part == SU_PART_MINUS;
			bool hov_plus = hovered && m.hover_part == SU_PART_PLUS;
			D2D1_RECT_F minus_rc = D2D1::RectF((float)SU_BTN_MINUS_X, ry + 4,
			                                   (float)(SU_BTN_MINUS_X + SU_BTN_W), ry + SU_ROW_H - 4);
			D2D1_RECT_F plus_rc = D2D1::RectF((float)SU_BTN_PLUS_X, ry + 4,
			                                  (float)(SU_BTN_PLUS_X + SU_BTN_W), ry + SU_ROW_H - 4);
			rt->FillRoundedRectangle(D2D1::RoundedRect(minus_rc, 7.0f, 7.0f),
			                         hov_minus ? m.gfx.btn_hover : m.gfx.btn);
			rt->FillRoundedRectangle(D2D1::RoundedRect(plus_rc, 7.0f, 7.0f),
			                         hov_plus ? m.gfx.btn_hover : m.gfx.btn);
			rt->DrawRoundedRectangle(D2D1::RoundedRect(minus_rc, 7.0f, 7.0f),
			                         hov_minus ? m.gfx.btn_border_hover : m.gfx.btn_border,
			                         hov_minus ? 3.0f : 2.0f);
			rt->DrawRoundedRectangle(D2D1::RoundedRect(plus_rc, 7.0f, 7.0f),
			                         hov_plus ? m.gfx.btn_border_hover : m.gfx.btn_border,
			                         hov_plus ? 3.0f : 2.0f);
			/* Thick bar glyphs stay crisp and obvious instead of relying on a
			 * small font glyph for +/-. */
			float mcx = (float)SU_BTN_MINUS_X + SU_BTN_W * 0.5f;
			float pcx = (float)SU_BTN_PLUS_X + SU_BTN_W * 0.5f;
			float ccy = ry + SU_ROW_H * 0.5f;
			rt->FillRectangle(D2D1::RectF(mcx - 12.0f, ccy - 2.5f, mcx + 12.0f, ccy + 2.5f), m.gfx.white);
			rt->FillRectangle(D2D1::RectF(pcx - 12.0f, ccy - 2.5f, pcx + 12.0f, ccy + 2.5f), m.gfx.white);
			rt->FillRectangle(D2D1::RectF(pcx - 2.5f, ccy - 12.0f, pcx + 2.5f, ccy + 12.0f), m.gfx.white);
		}
	}

	if (m.calib_sample_hand >= 0) {
		const wchar_t *hint = m.calib_wait_release ? L"请松开扳机，再对准中心准星按一次"
		                                           : L"将手柄指向中心准星（圆环朝上），按扳机采样";
		rt->DrawText(hint, (UINT32)wcslen(hint), m.gfx.f_hint.Get(), D2D1::RectF(32, SU_H - 40, SU_W - 32, SU_H - 8),
		             m.gfx.status, D2D1_DRAW_TEXT_OPTIONS_CLIP);
		float cx = (float)SU_W * 0.5f, cy = (float)SU_H * 0.5f;
		rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 30.0f, 30.0f), m.gfx.white, 3.0f);
		rt->DrawLine(D2D1::Point2F(cx - 48.0f, cy), D2D1::Point2F(cx - 12.0f, cy), m.gfx.white, 3.0f);
		rt->DrawLine(D2D1::Point2F(cx + 12.0f, cy), D2D1::Point2F(cx + 48.0f, cy), m.gfx.white, 3.0f);
		rt->DrawLine(D2D1::Point2F(cx, cy - 48.0f), D2D1::Point2F(cx, cy - 12.0f), m.gfx.white, 3.0f);
		rt->DrawLine(D2D1::Point2F(cx, cy + 12.0f), D2D1::Point2F(cx, cy + 48.0f), m.gfx.white, 3.0f);
	} else {
		const wchar_t *hint = L"扳机点击  长按菜单键重置注视点";
		rt->DrawText(hint, (UINT32)wcslen(hint), m.gfx.f_hint.Get(), D2D1::RectF(32, SU_H - 40, 380, SU_H - 8), m.gfx.hint,
		             D2D1_DRAW_TEXT_OPTIONS_CLIP);
	}
	if (m.status[0] != 0 && m.calib_sample_hand < 0) {
		rt->DrawText(m.status, (UINT32)wcslen(m.status), m.gfx.f_status.Get(),
		             D2D1::RectF(360, SU_H - 40, SU_W - 32, SU_H - 8), m.gfx.status, D2D1_DRAW_TEXT_OPTIONS_CLIP);
	}
	/* The pointer itself is drawn by the gun overlay (beam + end dot), so the
	 * old square cursor inside the menu texture is gone. */
	HRESULT hr = rt->EndDraw();
	if (FAILED(hr)) {
		ov_log("menu: EndDraw failed 0x%08lx", (unsigned long)hr);
	}
}

/* 性能监控开关保存在与 hwrx.desktop.state 同名的伴生文件（.perf_hud）中：
 * 控制中心保存设置时会整体重写 hwrx.desktop.state，放在伴生文件可避免开关
 * 被控制中心覆盖，也无需改动控制中心代码。 */
static bool
perf_hud_load(void)
{
	char path[600];
	snprintf(path, sizeof(path), "%s.perf_hud", hwrx_settings_path());
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return false;
	}
	char buf[16] = {0};
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	return n > 0 && (buf[0] == '1' || strstr(buf, "on") != NULL);
}

static void
perf_hud_save(bool on)
{
	char path[600];
	snprintf(path, sizeof(path), "%s.perf_hud", hwrx_settings_path());
	FILE *f = fopen(path, "wb");
	if (f != NULL) {
		fputs(on ? "1\n" : "0\n", f);
		fclose(f);
	}
}

/* -------------------------------------------------------------- actions */

static void
spawn_calib(Menu &m)
{
	if (m.calib_proc != NULL) {
		if (WaitForSingleObject(m.calib_proc, 0) == WAIT_OBJECT_0) {
			CloseHandle(m.calib_proc);
			m.calib_proc = NULL;
		} else {
			return; /* already running */
		}
	}
	std::wstring exe = ov_module_path();
	std::wstring cmd = L"\"" + exe + L"\" calib";
	std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
	cmdline.push_back(0);
	STARTUPINFOW si;
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof(pi));
	if (CreateProcessW(exe.c_str(), cmdline.data(), NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		CloseHandle(pi.hThread);
		m.calib_proc = pi.hProcess;
		ov_log("menu: calibration overlay spawned pid=%lu", (unsigned long)pi.dwProcessId);
	} else {
		ov_log("menu: spawn calibration overlay failed err=%lu", (unsigned long)GetLastError());
	}
}

static void
kill_calib(Menu &m)
{
	if (m.calib_proc != NULL) {
		TerminateProcess(m.calib_proc, 0);
		WaitForSingleObject(m.calib_proc, 300);
		CloseHandle(m.calib_proc);
		m.calib_proc = NULL;
	}
}

static void
spawn_launcher_pick(Menu &m)
{
	if (m.launcher_pick_proc != NULL) {
		if (WaitForSingleObject(m.launcher_pick_proc, 0) == WAIT_OBJECT_0) {
			CloseHandle(m.launcher_pick_proc);
			m.launcher_pick_proc = NULL;
		} else {
			m.set_status(L"添加文件窗口已在桌面打开");
			return;
		}
	}
	wchar_t sw[1200];
	if (!hwrx_launcher_state_w(hwrx_settings_path(), sw, 1200)) {
		m.set_status(L"无法确定启动器配置目录");
		return;
	}
	std::wstring exe = ov_module_path();
	std::wstring cmd = L"\"" + exe + L"\" pick \"" + sw + L"\"";
	std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
	cmdline.push_back(0);
	STARTUPINFOW si;
	memset(&si, 0, sizeof(si));
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi;
	memset(&pi, 0, sizeof(pi));
	if (CreateProcessW(exe.c_str(), cmdline.data(), NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		CloseHandle(pi.hThread);
		m.launcher_pick_proc = pi.hProcess;
		m.set_status(L"已打开添加文件窗口（请到桌面选择）");
		ov_log("menu: launcher picker spawned pid=%lu", (unsigned long)pi.dwProcessId);
	} else {
		m.set_status(L"打开文件选择窗口失败");
		ov_log("menu: spawn launcher picker failed err=%lu", (unsigned long)GetLastError());
	}
}

static void
launcher_launch_item(Menu &m, int idx)
{
	wchar_t err[256];
	if (hwrx_launcher_launch_index(hwrx_settings_path(), idx, err, _countof(err))) {
		wchar_t msg[160];
		const wchar_t *nm = (idx >= 0 && idx < (int)m.launcher_items.size()) ? m.launcher_items[idx].name : L"程序";
		swprintf_s(msg, _countof(msg), L"已启动：%ls", nm);
		m.set_status(msg);
		ov_log("menu: launcher launched item=%d", idx);
	} else {
		m.set_status(err[0] ? err : L"启动失败");
		ov_log("menu: launcher launch item=%d failed", idx);
	}
}

static void
launcher_remove_item(Menu &m, int idx)
{
	wchar_t err[256];
	if (hwrx_launcher_remove_index(hwrx_settings_path(), idx, err, _countof(err))) {
		m.refresh_launcher();
		m.rebuild_rows();
		m.set_status(L"已移除启动器条目");
		ov_log("menu: launcher removed item=%d", idx);
	} else {
		m.set_status(err[0] ? err : L"移除失败");
	}
}

static void
activate(Menu &m, struct hwrx_shm_ctrl *ctrl, int kind, int part, int arg)
{
	m.status[0] = 0;
	switch (kind) {
	case SU_K_RECENTER:
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_RECENTER, 0, 0, 0, 0);
		ov_log("menu: recenter requested");
		m.set_status(L"已回正");
		break;
	case SU_K_IPD: {
		float mm = m.ipd_mm;
		if (part == SU_PART_MINUS) {
			mm -= 1.0f;
		} else if (part == SU_PART_PLUS) {
			mm += 1.0f;
		} else {
			break;
		}
		if (mm < 55.0f) mm = 55.0f;
		if (mm > 71.0f) mm = 71.0f;
		m.ipd_mm = mm;
		m.c_ipd = mm;
		m.ipd_sent = mm;
		m.ipd_sent_ms = (long long)GetTickCount64();
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_SET_IPD, mm, 0, 0, 0);
		ov_log("menu: ipd -> %.1f mm", (double)mm);
		m.mark_dirty();
		break;
	}
	case SU_K_DIST:
	case SU_K_SIZE: {
		const char *key = (kind == SU_K_DIST) ? "distance" : "width";
		float v = m.getf(key, kind == SU_K_DIST ? 1.30f : 1.80f);
		if (part == SU_PART_MINUS) {
			v -= (kind == SU_K_DIST) ? 0.18f : 0.20f;
		} else if (part == SU_PART_PLUS) {
			v += (kind == SU_K_DIST) ? 0.18f : 0.20f;
		} else {
			break;
		}
		if (kind == SU_K_DIST) {
			if (v < 0.6f) v = 0.6f;
			if (v > 2.4f) v = 2.4f;
			hwrx_settings_set("distance", v);
			hwrx_settings_set("distance_pct", (v - 0.6f) / 0.018f);
			m.c_dist = v;
		} else {
			if (v < 0.3f) v = 0.3f;
			if (v > 8.0f) v = 8.0f;
			hwrx_settings_set("width", v);
			m.c_size = v;
		}
		ov_log("menu: %s=%.2f", key, (double)v);
		m.mark_dirty();
		break;
	}
	case SU_K_MONITOR: {
		if (m.monitors.empty()) {
			m.set_status(L"未找到可用屏幕");
			break;
		}
		int n = (int)m.monitors.size();
		int idx = m.monitor_index;
		if (idx < 0 || idx >= n) {
			idx = ov_monitors_default_index(m.monitors.data(), n);
		}
		if (idx < 0) {
			idx = 0;
		}
		if (part == SU_PART_MINUS) {
			idx = (idx + n - 1) % n;
		} else if (part == SU_PART_PLUS) {
			idx = (idx + 1) % n;
		} else {
			break;
		}
		bool ok = true;
		if (m.monitors[idx].id[0] != '\0') {
			ok = hwrx_settings_set_str2("monitor_id", m.monitors[idx].id, "monitor",
			                            m.monitors[idx].device);
		} else {
			ok = hwrx_settings_set_str("monitor", m.monitors[idx].device);
		}
		if (!ok) {
			m.set_status(L"切换屏幕保存失败");
			ov_log("menu: monitor save failed (%s [%s])", m.monitors[idx].device, m.monitors[idx].id);
			break;
		}
		m.monitor_index = idx;
		ov_log("menu: monitor -> %s [%s] (%d/%d %dx%d)", m.monitors[idx].device, m.monitors[idx].id, idx + 1, n,
		       m.monitors[idx].width, m.monitors[idx].height);
		wchar_t msg[96];
		swprintf(msg, 96, L"已切到屏幕 %d/%d (%dx%d)", idx + 1, n, m.monitors[idx].width, m.monitors[idx].height);
		m.set_status(msg);
		m.mark_dirty();
		break;
	}
	case SU_K_CURV: {
		float v = m.getf("curvature", 0.0f);
		if (part == SU_PART_MINUS) v -= 5.0f;
		else if (part == SU_PART_PLUS) v += 5.0f;
		else break;
		if (v < 0.0f) v = 0.0f;
		if (v > 160.0f) v = 160.0f;
		hwrx_settings_set("curvature", v);
		m.c_curv = v;
		ov_log("menu: curvature=%.0f", (double)v);
		m.mark_dirty();
		break;
	}
	case SU_K_HEIGHT: {
		float v = m.getf("height_pct", 50.0f);
		if (part == SU_PART_MINUS) v -= 5.0f;
		else if (part == SU_PART_PLUS) v += 5.0f;
		else break;
		if (v < 0.0f) v = 0.0f;
		if (v > 100.0f) v = 100.0f;
		hwrx_settings_set("height_pct", v);
		m.c_height = v;
		ov_log("menu: height_pct=%.0f", (double)v);
		m.mark_dirty();
		break;
	}
	case SU_K_PASSTHRU: {
		bool on = !m.pt_on;
		m.pt_on = on;
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_PASSTHROUGH, on ? 1.0f : 0.0f, 0, 0, 0);
		ov_log("menu: passthrough -> %d", (int)on);
		m.set_status(on ? L"相机透视 开" : L"相机透视 关");
		break;
	}
	case SU_K_PERF: {
		bool on = !m.perf_on;
		m.perf_on = on;
		perf_hud_save(on);
		ov_log("menu: perf_hud -> %d", (int)on);
		m.set_status(on ? L"性能监控 开" : L"性能监控 关");
		break;
	}
	case SU_K_GUNSOUND:
	case SU_K_GUNVIB: {
		const char *key = (kind == SU_K_GUNSOUND) ? "gun_sound" : "gun_vib";
		float v = m.getf(key, kind == SU_K_GUNSOUND ? 0.0f : 70.0f);
		if (part == SU_PART_MINUS) v -= 10.0f;
		else if (part == SU_PART_PLUS) v += 10.0f;
		else break;
		if (v < 0.0f) v = 0.0f;
		if (v > 100.0f) v = 100.0f;
		hwrx_settings_set(key, v);
		if (kind == SU_K_GUNSOUND) m.c_snd = v;
		else m.c_vib = v;
		ov_log("menu: %s=%.0f", key, (double)v);
		m.mark_dirty();
		break;
	}
	case SU_K_GUNYAW:
	case SU_K_GUNPITCH:
	case SU_K_CF20_YAW:
	case SU_K_CF20_PITCH: {
		bool is_cf20 = (kind == SU_K_CF20_YAW || kind == SU_K_CF20_PITCH);
		bool is_yaw = (kind == SU_K_GUNYAW || kind == SU_K_CF20_YAW);
		const char *key = is_cf20 ? (is_yaw ? "cf20_gun_yaw" : "cf20_gun_pitch")
		                          : (is_yaw ? "gun_yaw" : "gun_pitch");
		float def = is_cf20 ? 0.0f : (is_yaw ? 0.0f : 35.0f);
		float v = m.getf(key, def);
		if (part == SU_PART_MINUS) v -= 5.0f;
		else if (part == SU_PART_PLUS) v += 5.0f;
		else break;
		if (is_yaw) {
			if (v < -180.0f) v = -180.0f;
			if (v > 180.0f) v = 180.0f;
		} else {
			if (v < -90.0f) v = -90.0f;
			if (v > 90.0f) v = 90.0f;
		}
		if (is_cf20) {
			if (is_yaw) m.cf20_gun_yaw = v;
			else m.cf20_gun_pitch = v;
		} else {
			if (is_yaw) m.gun_yaw = v;
			else m.gun_pitch = v;
		}
		hwrx_settings_set(key, v);
		ov_log("menu: %s=%.0f", key, (double)v);
		/* re-aim the guns right now so the user sees the change while clicking */
		for (int i = 0; i < 2; i++) {
			if (m.aim_valid[i]) {
				bool fx = m.hand_fixed[i];
				bool cal6 = (!fx && m.ctrl_cal_valid[i]);
				float yaw = fx ? m.cf20_gun_yaw : (cal6 ? 0.0f : m.gun_yaw);
				float pitch = fx ? m.cf20_gun_pitch : (cal6 ? 0.0f : m.gun_pitch);
				m.aim[i] = aim_pose_of(m.last_in.hand[i], yaw, pitch);
			}
		}
		m.mark_dirty();
		break;
	}
	case SU_K_CTRL_CAL_L:
	case SU_K_CTRL_CAL_R: {
		int hand = (kind == SU_K_CTRL_CAL_L) ? 0 : 1;
		if (!m.last_in.hand_valid[hand] || m.last_in.hand_fixed[hand]) {
			m.set_status(L"6DoF 手柄未连接，无法校准");
			ov_log("menu: ctrl6dof calib %s start rejected (no live 6DoF hand)", hand == 0 ? "L" : "R");
			break;
		}
		m.calib_sample_hand = hand;
		m.calib_wait_release = true;
		m.calib_capture = false;
		m.ray_hand = hand;
		m.status[0] = 0;
		ov_log("menu: ctrl6dof calib %s sampling start (point at centre crosshair)", hand == 0 ? "L" : "R");
		m.mark_dirty();
		break;
	}
	case SU_K_CTRL_CAL_RESET:
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_CTRL_CALIB_RESET, 0, 0, 0, 0);
		for (int h = 0; h < 2; h++) {
			m.ctrl_cal_valid[h] = false;
			m.ctrl_cal_q[h][0] = m.ctrl_cal_q[h][1] = m.ctrl_cal_q[h][2] = 0.0f;
			m.ctrl_cal_q[h][3] = 1.0f;
		}
		m.calib_sample_hand = -1;
		m.calib_wait_release = false;
		m.calib_capture = false;
		m.set_status(L"已恢复手柄默认");
		ov_log("menu: ctrl6dof calib RESET requested");
		m.mark_dirty();
		break;
	case SU_K_CALIB:
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_CALIB_OPEN, 0, 0, 0, 0);
		spawn_calib(m);
		ov_log("menu: calibration space on");
		m.last_calib = true;
		m.mark_dirty();
		break;
	case SU_K_LAUNCHER:
		m.launcher_active = true;
		m.launcher_last_idx = -1;
		m.rebuild_rows();
		m.set_status(L"启动器");
		ov_log("menu: launcher page on");
		m.mark_dirty();
		break;
	case SU_K_LAUNCH_BACK:
		m.launcher_active = false;
		m.rebuild_rows();
		m.mark_dirty();
		break;
	case SU_K_LAUNCH_ADD:
		spawn_launcher_pick(m);
		m.mark_dirty();
		break;
	case SU_K_DONE:
		hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_CALIB_DONE, 0, 0, 0, 0);
		kill_calib(m);
		ov_log("menu: calibration finished, space closed");
		m.state = SU_CLOSED;
		m.mark_dirty();
		break;
	case SU_K_CLOSE:
	default:
		m.state = SU_CLOSED;
		m.mark_dirty();
		break;
	}
}

/* ------------------------------------------------------------- per frame */

static void
menu_tick(Menu &m, struct hwrx_shm_ctrl *ctrl, const struct hwrx_shm_input_block *inp_blk, const hwrx_shm_state *st)
{
	ov_gun_tick(m.gun, (uint64_t)GetTickCount64());

	/* --- calibration state / live IPD from the runtime --- */
	bool calib_now = st->calib_active != 0;
	if (st->ipd_mm > 10.0f) {
		bool take = m.ipd_sent < 0.0f || fabsf(st->ipd_mm - m.ipd_sent) < 0.05f ||
		            (long long)GetTickCount64() - m.ipd_sent_ms > 500;
		if (take) {
			if (fabsf(m.ipd_mm - st->ipd_mm) > 0.05f) {
				m.mark_dirty();
			}
			m.ipd_mm = st->ipd_mm;
			m.ipd_sent = -1.0f;
		}
	}

	if (calib_now != m.calib_active) {
		m.calib_active = calib_now;
		/* The calibration space takes over the visible list while it is open. */
		if (m.state != SU_CLOSED) {
			m.rebuild_rows();
			m.mark_dirty();
		}
		ov_log("menu: calib_active -> %d", (int)calib_now);
	}
	m.last_calib = calib_now;

	/* --- passthrough state from the runtime --- */
	bool pt_now = st->passthrough != 0;
	if (pt_now != m.pt_on) {
		m.pt_on = pt_now;
		m.mark_dirty();
	}

	/* --- 6DoF controller calibration published by the runtime --- */
	{
		int32_t cv[2] = {0, 0};
		float cq[2][4] = {{0.0f, 0.0f, 0.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 1.0f}};
		uint32_t cg = 0;
		if (hwrx_shm_ctrl_calib_read(ctrl, cv, cq, &cg)) {
			bool changed = (cg != m.ctrl_cal_gen);
			for (int h = 0; h < 2; h++) {
				bool bv = cv[h] != 0;
				if (bv != m.ctrl_cal_valid[h]) {
					changed = true;
				}
				m.ctrl_cal_valid[h] = bv;
				for (int k = 0; k < 4; k++) {
					if (fabsf(cq[h][k] - m.ctrl_cal_q[h][k]) > 1e-6f) {
						changed = true;
					}
					m.ctrl_cal_q[h][k] = cq[h][k];
				}
			}
			m.ctrl_cal_gen = cg;
			if (changed) {
				m.mark_dirty();
			}
		}
	}

	/* Clean up a dead calibration process and make sure the runtime knows. */
	if (m.calib_proc != NULL && WaitForSingleObject(m.calib_proc, 0) == WAIT_OBJECT_0) {
		CloseHandle(m.calib_proc);
		m.calib_proc = NULL;
		if (calib_now) {
			hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_CALIB_DONE, 0, 0, 0, 0);
			ov_log("menu: calibration process exited by itself, closing space");
		}
		calib_now = false;
		m.calib_active = false;
		m.last_calib = false;
		if (m.state != SU_CLOSED) {
			m.rebuild_rows();
		}
		m.mark_dirty();
	}

	/* Launcher picker finished / launcher list changed from the desktop panel. */
	if (m.launcher_pick_proc != NULL && WaitForSingleObject(m.launcher_pick_proc, 0) == WAIT_OBJECT_0) {
		CloseHandle(m.launcher_pick_proc);
		m.launcher_pick_proc = NULL;
		if (m.launcher_active) {
			bool changed = false;
			m.refresh_launcher(&changed);
			if (changed) {
				m.rebuild_rows();
			}
			m.mark_dirty();
		}
	}
	if (m.launcher_active && ov_due(&m.launcher_poll_ms, 1000)) {
		bool changed = false;
		m.refresh_launcher(&changed);
		if (changed) {
			m.rebuild_rows();
			m.mark_dirty();
		}
	}

	/* --- external value changes (panel / settings file) --- */
	if (ov_due(&m.last_cfg_ms, 600)) {
		float d = m.getf("distance", 1.30f), s = m.getf("width", 1.80f), c = m.getf("curvature", 0.0f),
		      h = m.getf("height_pct", 50.0f), sd = m.getf("gun_sound", 0.0f), vb = m.getf("gun_vib", 70.0f);
		if (m.c_dist < 0) {
			m.c_dist = d;
			m.c_size = s;
			m.c_curv = c;
			m.c_height = h;
		}
		if (m.c_snd < 0) {
			m.c_snd = sd;
			m.c_vib = vb;
		}
		if (fabsf(d - m.c_dist) > 0.001f || fabsf(s - m.c_size) > 0.001f || fabsf(c - m.c_curv) > 0.001f ||
		    fabsf(h - m.c_height) > 0.001f || fabsf(sd - m.c_snd) > 0.5f || fabsf(vb - m.c_vib) > 0.5f) {
			m.c_dist = d;
			m.c_size = s;
			m.c_curv = c;
			m.c_height = h;
			m.c_snd = sd;
			m.c_vib = vb;
			m.mark_dirty();
		}
	}

	/* --- input snapshot --- */
	if (inp_blk == NULL) {
		return;
	}
	hwrx_shm_input in;
	if (!hwrx_shm_input_read(inp_blk, &in)) {
		return;
	}
	m.last_in = in;
	m.have_input = true;

	if (in.head_valid) {
		m.last_head = in.head;
		m.have_head = true;
	} else if (m.have_head) {
		in.head = m.last_head;
	} else {
		/* No head pose yet: still let the menu open, straight ahead at 1.6 m. */
		memset(&in.head, 0, sizeof(in.head));
		in.head.qw = 1.0f;
		in.head.py = 1.6f;
		m.last_head = in.head;
		m.have_head = true;
	}

	bool guard_enabled = ov_menu_require_input_device() && !ov_gun_test_mode();
	bool input_ok = ov_menu_input_present(&in);

	// A menu opened while an input device was present must not stay stuck if
	// the device disappears (e.g. kit unplugged into glasses-only 3DoF).
	if (guard_enabled && !input_ok && m.state != SU_CLOSED) {
		ov_log("menu: auto closed (no valid input device)");
		m.state = SU_CLOSED;
		m.hover_item = -1;
		m.ray_hit = false;
		m.pending_click = false;
		m.calib_sample_hand = -1;
		m.calib_wait_release = false;
		m.calib_capture = false;
		m.status[0] = 0;
		m.mark_dirty();
	}

	bool fresh = in.source_seq != m.last_seq;
	m.last_seq = in.source_seq;

	if (fresh) {
		bool prev_menu = m.prev_menu;
		bool menu_edge = in.menu && !prev_menu;
		m.prev_menu = in.menu;
		if (ov_gun_test_mode() && m.state == SU_CLOSED) {
			menu_edge = true;
		}
		if (guard_enabled && !input_ok) {
			menu_edge = false;
		}

		if (menu_edge) {
			if (m.state == SU_CLOSED) {
				ov_log("menu: opened (ray hand %d, hand_valid L%d R%d)", m.ray_hand, (int)in.hand_valid[0],
				       (int)in.hand_valid[1]);
				m.state = SU_MENU;
				m.status[0] = 0;
				m.hover_item = -1;
				m.launcher_active = false;
				m.launcher_last_idx = -1;
				m.rebuild_rows();
				m.ray_hand = in.hand_valid[1] ? 1 : (in.hand_valid[0] ? 0 : -1);
				if (ov_gun_test_mode() && m.ray_hand < 0) {
					m.ray_hand = 1; /* self-test without controllers */
				}
				m.swallow[0] = in.trigger[0] != 0;
				m.swallow[1] = in.trigger[1] != 0;
				m.prev_trigger[0] = in.trigger[0] != 0;
				m.prev_trigger[1] = in.trigger[1] != 0;
				m.mark_dirty();
			} else {
				ov_log("menu: closed");
				m.state = SU_CLOSED;
				m.calib_sample_hand = -1;
				m.calib_wait_release = false;
				m.calib_capture = false;
				m.mark_dirty();
			}
		} else if (in.menu && !prev_menu && guard_enabled && !input_ok) {
			ov_log("menu: menu key ignored (no valid input device)");
		}

		bool edge[2] = {in.trigger[0] && !m.prev_trigger[0], in.trigger[1] && !m.prev_trigger[1]};
		for (int i = 0; i < 2; i++) {
			if (!in.trigger[i]) {
				m.swallow[i] = false;
			}
		}

		if (m.state != SU_CLOSED) {
			if (m.ray_hand < 0) {
				m.ray_hand = in.hand_valid[1] ? 1 : (in.hand_valid[0] ? 0 : -1);
			}
			m.pending_click = false;
			if (m.calib_sample_hand >= 0) {
				/* Calibration sampling owns the selected hand's trigger and
				 * suppresses row clicks. Wait for the starting click to be
				 * released, then capture the next trigger press. */
				int sh = m.calib_sample_hand;
				if (!in.hand_valid[sh] || in.hand_fixed[sh]) {
					m.calib_sample_hand = -1;
					m.calib_wait_release = false;
					m.calib_capture = false;
					m.set_status(L"6DoF 手柄已断开，校准取消");
					ov_log("menu: ctrl6dof calib cancelled (hand %d invalid/fixed)", sh);
				} else if (m.calib_wait_release) {
					if (!in.trigger[sh]) {
						m.calib_wait_release = false;
						m.mark_dirty();
					}
				} else if (edge[sh]) {
					m.calib_capture = true;
				}
			} else {
				/* Each trigger fires its own hand's pistol and makes that hand the
				 * pointer (right trigger = right gun, left trigger = left gun). */
				for (int h = 0; h < 2; h++) {
					if (edge[h] && in.hand_valid[h] && !m.swallow[h]) {
						if (m.ray_hand != h) {
							m.ray_hand = h;
							m.mark_dirty();
							ov_log("menu: pointer hand -> %d", h);
						}
						m.click_hand = h;
						m.pending_click = true;
						break;
					}
				}
			}
		}

		m.prev_trigger[0] = in.trigger[0] != 0;
		m.prev_trigger[1] = in.trigger[1] != 0;
		if (m.pending_click) {
			m.swallow[m.click_hand] = false;
		}
	} else if (m.state == SU_CLOSED) {
		m.pending_click = false;
	}

	/* --- menu key held for 1.5 s: reset the gaze centre (recenter) --- */
	{
		long long now_ms = (long long)GetTickCount64();
		if (in.menu && (!guard_enabled || input_ok)) {
			if (!m.menu_hold_active) {
				m.menu_hold_active = true;
				m.menu_long_done = false;
				m.menu_hold_t0_ms = now_ms;
			} else if (!m.menu_long_done && now_ms - m.menu_hold_t0_ms >= 1500) {
				m.menu_long_done = true;
				hwrx_shm_send_cmd(ctrl, HWRX_ROLE_MENU, HWRX_CMD_RECENTER, 0, 0, 0, 0);
				m.set_status(L"已重置注视点");
				ov_log("menu: menu key held 1.5s -> recenter (gaze reset)");
			}
		} else {
			m.menu_hold_active = false;
			m.menu_long_done = false;
		}
	}

	/* --- per-hand aim poses (hand frame + its own yaw/pitch trim), refreshed with
	 *     the settings: gun_yaw/gun_pitch for the 6DoF kit hand, cf20_gun_yaw/
	 *     cf20_gun_pitch for the fixed-position 3DoF (CF20) hand --- */
	if (ov_due(&m.last_aim_ms, 150)) {
		m.gun_yaw = m.getf("gun_yaw", 0.0f);
		m.gun_pitch = m.getf("gun_pitch", 35.0f);
		m.cf20_gun_yaw = m.getf("cf20_gun_yaw", 0.0f);
		m.cf20_gun_pitch = m.getf("cf20_gun_pitch", 0.0f);
	}
	for (int i = 0; i < 2; i++) {
		m.aim_valid[i] = in.hand_valid[i] != 0;
		m.hand_fixed[i] = in.hand_fixed[i] != 0;
		if (m.aim_valid[i]) {
			bool fx = m.hand_fixed[i];
			bool cal6 = (!fx && m.ctrl_cal_valid[i]);
			/* A calibrated 6DoF hand is already corrected by the runtime, so the
			 * legacy 35 deg overlay tilt / old saved gun trim must not stack on it. */
			float yaw = fx ? m.cf20_gun_yaw : (cal6 ? 0.0f : m.gun_yaw);
			float pitch = fx ? m.cf20_gun_pitch : (cal6 ? 0.0f : m.gun_pitch);
			m.aim[i] = aim_pose_of(in.hand[i], yaw, pitch);
		}
	}

	if (m.state == SU_CLOSED) {
		m.pending_click = false;
		m.calib_sample_hand = -1;
		m.calib_wait_release = false;
		m.calib_capture = false;
		m.status[0] = 0;
		m.ray_hit = false;
		m.hover_item = -1;
		return;
	}

	/* --- menu quad in front of the head, facing its yaw (kept level so it is
	 *     always in front of the eyes regardless of head pitch) --- */
	hwrx_shm_pose head = in.head;
	float yaw = ov_yaw_of(head.qx, head.qy, head.qz, head.qw);
	float yq_x, yq_y, yq_z, yq_w;
	ov_quat_yaw_pitch(yaw, 0.0f, &yq_x, &yq_y, &yq_z, &yq_w);
	float fwd_x, fwd_y, fwd_z;
	ov_quat_rotate(yq_x, yq_y, yq_z, yq_w, 0.0f, 0.0f, -1.0f, &fwd_x, &fwd_y, &fwd_z);
	float mpx = head.px + fwd_x * SU_DIST;
	float mpy = head.py + fwd_y * SU_DIST;
	float mpz = head.pz + fwd_z * SU_DIST;

	float right_x, right_y, right_z, up_x, up_y, up_z;
	ov_quat_rotate(yq_x, yq_y, yq_z, yq_w, 1.0f, 0.0f, 0.0f, &right_x, &right_y, &right_z);
	ov_quat_rotate(yq_x, yq_y, yq_z, yq_w, 0.0f, 1.0f, 0.0f, &up_x, &up_y, &up_z);

	/* Sample once the menu target position for this frame is known. */
	if (m.calib_capture) {
		m.calib_capture = false;
		int sh = m.calib_sample_hand;
		m.calib_sample_hand = -1;
		m.calib_wait_release = false;
		ctrl_calib_capture(m, ctrl, sh, mpx, mpy, mpz);
	}

	int h = m.ray_hand;
	bool hit = false;
	float u = 0.0f, v = 0.0f;
	float beam_len = OV_GUN_RAY_LEN;
	if (h >= 0 && m.aim_valid[h]) {
		const hwrx_shm_pose &hp = m.aim[h];
		float dir_x, dir_y, dir_z;
		ov_quat_rotate(hp.qx, hp.qy, hp.qz, hp.qw, 0.0f, 0.0f, -1.0f, &dir_x, &dir_y, &dir_z);
		/* The pointer ray leaves the muzzle (right gun: ov_eagle_mesh.h) or the
		 * index finger tip (left hand: ov_hand_mesh.h), along the aim forward. */
		float off_x, off_y, off_z;
		float mx = ((h == 1) ? OV_EAGLE_MUZZLE_X : OV_HAND_TIP_X) * OV_MENU_MODEL_SCALE;
		float my = ((h == 1) ? OV_EAGLE_MUZZLE_Y : OV_HAND_TIP_Y) * OV_MENU_MODEL_SCALE;
		float mz = ((h == 1) ? OV_EAGLE_MUZZLE_Z : OV_HAND_TIP_Z) * OV_MENU_MODEL_SCALE;
		ov_quat_rotate(hp.qx, hp.qy, hp.qz, hp.qw, mx, my, mz, &off_x, &off_y, &off_z);
		float ox = hp.px + off_x, oy = hp.py + off_y, oz = hp.pz + off_z;
		float rel_x = mpx - ox, rel_y = mpy - oy, rel_z = mpz - oz;
		float denom = ov_dot3(dir_x, dir_y, dir_z, fwd_x, fwd_y, fwd_z);
		if (fabsf(denom) > 1e-4f) {
			float t = ov_dot3(rel_x, rel_y, rel_z, fwd_x, fwd_y, fwd_z) / denom;
			if (t > 0.02f && t < 4.0f) {
				float hx = ox + dir_x * t, hy = oy + dir_y * t, hz = oz + dir_z * t;
				float lx = hx - mpx, ly = hy - mpy, lz = hz - mpz;
				float rx = ov_dot3(lx, ly, lz, right_x, right_y, right_z);
				float ry = ov_dot3(lx, ly, lz, up_x, up_y, up_z);
				u = 0.5f + rx / SU_W_M;
				v = 0.5f - ry / SU_H_M;
				if (u >= 0.0f && u <= 1.0f && v >= 0.0f && v <= 1.0f) {
					hit = true;
					beam_len = t;
				}
			}
		}
	}
	m.beam_len = beam_len;

	int prev_item = m.hover_item;
	int prev_part = m.hover_part;
	m.ray_hit = hit;
	m.hover_item = -1;
	m.hover_part = SU_PART_ROW;
	if (hit && m.calib_sample_hand < 0) {
		m.ray_x = u * SU_W;
		m.ray_y = v * SU_H;
		int row = (int)((m.ray_y - SU_ROW_Y0) / SU_ROW_H);
		if (row >= 0 && row < m.rows_count() && m.ray_x >= SU_ROW_X && m.ray_x <= SU_ROW_X + SU_ROW_W) {
			int rkind = m.rows()[row].kind;
			if (rkind != SU_K_HEADER) {
				m.hover_item = row;
				if (kind_is_launch_item(rkind)) {
					if (m.ray_x >= SU_REMOVE_X && m.ray_x < SU_REMOVE_X + SU_REMOVE_W) {
						m.hover_part = SU_PART_REMOVE;
					}
				} else if (kind_has_steps(rkind)) {
					if (m.ray_x >= SU_BTN_MINUS_X && m.ray_x < SU_BTN_MINUS_X + SU_BTN_W) {
						m.hover_part = SU_PART_MINUS;
					} else if (m.ray_x >= SU_BTN_PLUS_X && m.ray_x < SU_BTN_PLUS_X + SU_BTN_W) {
						m.hover_part = SU_PART_PLUS;
					}
				}
			}
		}
	}
	if (m.hover_item != prev_item || m.hover_part != prev_part) {
		m.mark_dirty();
	}

	if (fresh && m.pending_click) {
		m.pending_click = false;
		if (hit && m.hover_item >= 0) {
			int item = m.hover_item;
			int part = m.hover_part;
			int kind = m.rows()[item].kind;
			int arg = m.rows()[item].arg;
			if (kind_is_launch_item(kind)) {
				if (part == SU_PART_REMOVE) {
					launcher_remove_item(m, arg);
				} else {
					long long now_ms = (long long)GetTickCount64();
					if (m.launcher_last_idx == arg && now_ms - m.launcher_last_click_ms <= 700) {
						m.launcher_last_idx = -1;
						m.launcher_last_click_ms = 0;
						launcher_launch_item(m, arg);
					} else {
						m.launcher_last_idx = arg;
						m.launcher_last_click_ms = now_ms;
						wchar_t msg[160];
						const wchar_t *nm = (arg >= 0 && arg < (int)m.launcher_items.size())
						                        ? m.launcher_items[arg].name
						                        : L"程序";
						swprintf_s(msg, _countof(msg), L"再次点击启动：%ls", nm);
						m.set_status(msg);
					}
				}
				m.mark_dirty();
			} else {
				bool simple = (kind == SU_K_RECENTER || kind == SU_K_CALIB || kind == SU_K_DONE ||
				               kind == SU_K_CLOSE || kind == SU_K_PASSTHRU || kind == SU_K_PERF ||
				               kind == SU_K_LAUNCHER || kind == SU_K_LAUNCH_ADD ||
				               kind == SU_K_LAUNCH_BACK || kind_is_ctrl_cal(kind));
				if (simple || part == SU_PART_MINUS || part == SU_PART_PLUS) {
					activate(m, ctrl, kind, part, arg);
				}
			}
		} else {
			ov_log("menu: click with no item under the ray (hit=%d item=%d)", (int)hit, m.hover_item);
		}
		/* Every trigger press in the menu is a shot: press tick now, then the
		 * bang (recoil + flash + sound + shot vibration). Fired after activate()
		 * so a click on 开枪声音/开枪震感 previews the value just chosen. */
		if (m.state != SU_CLOSED && m.gun != NULL) {
			ov_gun_fire(m.gun, m.click_hand);
		}
	}

	if (m.status[0] != 0 && (long long)GetTickCount64() > m.status_until_ms) {
		m.status[0] = 0;
		m.mark_dirty();
	}
}

bool
ov_run_menu(OvXr *x)
{
	Menu *m = new Menu();
	if (!m->gfx.init()) {
		delete m;
		ov_xr_fini(x);
		return false;
	}

	int64_t fmt = 0;
	bool is_bgra = true, is_srgb = false;
	if (!ov_xr_pick_format(x, false, true, &fmt, &is_bgra, &is_srgb)) {
		delete m;
		ov_xr_fini(x);
		return false;
	}
	XrSwapchain sc = XR_NULL_HANDLE;
	std::vector<XrSwapchainImageD3D11KHR> images;
	if (!ov_xr_create_swapchain(x, SU_W, SU_H, fmt, &sc, &images)) {
		delete m;
		ov_xr_fini(x);
		return false;
	}
	m->rts.resize(images.size());
	m->perf_on = perf_hud_load();
	m->rebuild_rows();
	m->gun = ov_gun_create(x, fmt);
	if (m->gun == NULL) {
		ov_log("menu: gun renderer unavailable, menu runs without the pointer gun");
	}

	XrCompositionLayerQuad q_layer;
	struct hwrx_shm_ctrl *ctrl = NULL;
	const struct hwrx_shm_input_block *inp_blk = NULL;
	hwrx_shm_state st;

	ov_xr_run_frames(x, [&](const XrFrameState &fs, std::vector<const XrCompositionLayerBaseHeader *> &layers) {
		ctrl = hwrx_shm_get_ctrl();
		inp_blk = hwrx_shm_get_input();
		memset(&st, 0, sizeof(st));
		if (ctrl == NULL || !hwrx_shm_state_read(ctrl, &st)) {
			/* No runtime control block yet: nothing sensible to do. */
			Sleep(10);
			return;
		}

		menu_tick(*m, ctrl, inp_blk, &st);

		/* 性能监控 HUD：资源创建/销毁在帧外的 pre_frame 回调完成（OpenXR 禁止
		 * 在帧内建/销毁交换链）；这里只采样并提交，关闭时立即不画。 */
		bool perf_on = m->perf_on && m->perf.active;
		if (perf_on) {
			m->perf.sample((long long)GetTickCount64());
		}
		bool menu_open = (m->state != SU_CLOSED);
		if (!menu_open) {
			return;
		}

		/* Recompute the pose for this frame (the tick uses the same head).
		 * Quad layer coordinates live in STAGE space; locate the eyes there so
		 * the menu lands in front of the real head even if the shm head pose is
		 * expressed in another origin. */
		const hwrx_shm_pose *headp = m->have_input ? &m->last_in.head : &m->last_head;
		struct OvStageFix fix;
		ov_stage_fix_compute(x, fs.predictedDisplayTime, headp, &fix);
		hwrx_shm_pose head = fix.head;

		if (menu_open) {
			float yaw = ov_yaw_of(head.qx, head.qy, head.qz, head.qw);
			float yq_x, yq_y, yq_z, yq_w;
			ov_quat_yaw_pitch(yaw, 0.0f, &yq_x, &yq_y, &yq_z, &yq_w);
			float fwd_x, fwd_y, fwd_z;
			ov_quat_rotate(yq_x, yq_y, yq_z, yq_w, 0.0f, 0.0f, -1.0f, &fwd_x, &fwd_y, &fwd_z);
			float mpx = head.px + fwd_x * SU_DIST;
			float mpy = head.py + fwd_y * SU_DIST;
			float mpz = head.pz + fwd_z * SU_DIST;

			uint32_t idx = 0;
			XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
			XrResult r = xrAcquireSwapchainImage(sc, &ai, &idx);
			if (r == XR_SUCCESS) {
				XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
				wi.timeout = XR_INFINITE_DURATION;
				r = xrWaitSwapchainImage(sc, &wi);
				if (r == XR_SUCCESS) {
					if (m->dirty) {
						m->menu_ver++;
						m->dirty = false;
					}
					bool copied = false;
					if (idx < m->rts.size()) {
						MenuRt &mr = m->rts[idx];
						if (mr.rt == NULL) {
							D3D11_TEXTURE2D_DESC od = {};
							od.Width = SU_W;
							od.Height = SU_H;
							od.MipLevels = 1;
							od.ArraySize = 1;
							od.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
							od.SampleDesc.Count = 1;
							od.Usage = D3D11_USAGE_DEFAULT;
							od.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
							HRESULT hr = x->dev->CreateTexture2D(&od, NULL, &mr.own);
							if (SUCCEEDED(hr) && mr.own != NULL) {
								IDXGISurface *surf = NULL;
								hr = mr.own->QueryInterface(__uuidof(IDXGISurface), (void **)&surf);
								if (SUCCEEDED(hr) && surf != NULL) {
									D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
									    D2D1_RENDER_TARGET_TYPE_DEFAULT,
									    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
									                      D2D1_ALPHA_MODE_PREMULTIPLIED),
									    0.0f, 0.0f);
									hr = m->gfx.factory->CreateDxgiSurfaceRenderTarget(surf, &props, &mr.rt);
									surf->Release();
								}
								if (mr.rt == NULL) {
									ov_log("menu: D2D target creation failed 0x%08lx", (unsigned long)hr);
								}
							} else {
								ov_log("menu: CreateTexture2D(menu RT) failed 0x%08lx", (unsigned long)hr);
							}
						}
						if (mr.rt != NULL && mr.ver != m->menu_ver && mr.own != NULL) {
							render_menu(*m, mr.rt);
							mr.ver = m->menu_ver;
							x->ctx->CopyResource(images[idx].texture, mr.own);
							copied = true;
						}
					}
					if (copied) {
						x->ctx->Flush();
					}
					XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
					xrReleaseSwapchainImage(sc, &ri);

					memset(&q_layer, 0, sizeof(q_layer));
					q_layer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
					q_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
					q_layer.space = x->stage_space;
					q_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
					q_layer.subImage.swapchain = sc;
					q_layer.subImage.imageRect.offset.x = 0;
					q_layer.subImage.imageRect.offset.y = 0;
					q_layer.subImage.imageRect.extent.width = SU_W;
					q_layer.subImage.imageRect.extent.height = SU_H;
					q_layer.subImage.imageArrayIndex = 0;
					q_layer.pose.orientation = {yq_x, yq_y, yq_z, yq_w};
					q_layer.pose.position = {mpx, mpy, mpz};
					q_layer.size = {SU_W_M, SU_H_M};
					layers.push_back((const XrCompositionLayerBaseHeader *)&q_layer);

					/* Guns + SteamVR-like lasers (one gun per tracked hand), drawn on top of the menu. */
					if (m->gun != NULL) {
						hwrx_shm_pose aim_l = m->aim[0], aim_r = m->aim[1];
						/* Hand poses come from the runtime control block (same origin as
						 * the shm head); move them into the STAGE frame used by the layers. */
						if (fix.have) {
							aim_l.px += fix.dx;
							aim_l.py += fix.dy;
							aim_l.pz += fix.dz;
							aim_r.px += fix.dx;
							aim_r.py += fix.dy;
							aim_r.pz += fix.dz;
						}
						const hwrx_shm_pose *gl = m->aim_valid[0] ? &aim_l : NULL;
						const hwrx_shm_pose *gr = m->aim_valid[1] ? &aim_r : NULL;
						if (gl != NULL || gr != NULL || ov_gun_test_mode()) {
							static int test_frames = 0;
							if (ov_gun_test_mode() && test_frames++ == 30) {
								ov_gun_fire(m->gun, m->ray_hand);
							}
							float bl = (m->ray_hand == 0) ? m->beam_len : OV_GUN_RAY_LEN;
							float br = (m->ray_hand == 1) ? m->beam_len : OV_GUN_RAY_LEN;
							ov_gun_frame(m->gun, x, fs.predictedDisplayTime, gl, gr, bl, br, &fix.head,
							             m->ipd_mm * 0.001f, layers);
						}
					}
				} else {
					XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
					xrReleaseSwapchainImage(sc, &ri);
				}
			}
		}

		}, [&]() {
		/* 帧外：根据开关开始/停止 HUD 采样（只写共享内存文本，不发图层）。关闭后
		 * stop() 立即释放 PDH 查询与映射；菜单关闭时回调只每秒采样并回到 40ms 休眠。 */
		if (m->perf_on && !m->perf.active) {
			if (!m->perf.start(x)) {
				m->perf_on = false;
				perf_hud_save(false);
				m->set_status(L"性能监控不可用");
				m->mark_dirty();
			}
		} else if (!m->perf_on && m->perf.active) {
			m->perf.stop();
		}
	});

	kill_calib(*m);
	m->perf.stop();
	ov_gun_destroy(m->gun);
	m->gun = NULL;
	for (auto &mr : m->rts) {
		if (mr.rt != NULL) {
			mr.rt->Release();
			mr.rt = NULL;
		}
		if (mr.own != NULL) {
			mr.own->Release();
			mr.own = NULL;
		}
	}
	xrDestroySwapchain(sc);
	delete m;
	return true;
}