// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  HUAWEI XR control centre: one window for every runtime setting.
 *
 * Layout is a left page list and a right column of cards, all drawn with
 * Direct2D and DirectWrite. No web view, no runtime, one process of a few
 * megabytes: the settings are text patched inside hwrx.config.json so the file
 * keeps its comments and formatting, and the device page reads the glass
 * identity straight from its HID interface.
 *
 * Pages: home (device + factory + runtime), display, tracking, input, play
 * area, calibration, debug.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <wchar.h>

/* Controller profile / button map contract shared with the runtime
 * (Local\HuaweiXR_Ctrl). Pure POD header, no runtime deps. */
#include "../../monado/src/xrt/auxiliary/util/hwrx_ctrl_shm.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "ole32.lib")

#define WND_CLASS L"HWRX_PANEL"
#define WND_TITLE L"HUAWEI XR  \x63A7\x5236\x4E2D\x5FC3" /* control centre */

/* All of these are filled in once at start-up from the folder this exe lives in
 * (see resolve_layout below), so the same binary works from the dev tree and
 * from a copied package. */
static char g_cfg_path[512];
static char g_floor_path[512];
static char g_recal_path[512];
static char g_profiles[512];
static char g_service_exe[512];
static char g_state_path[512];
static char g_light_log[512];
static char g_edit_log[512];
static wchar_t g_run_ps1[600];
static wchar_t g_light_ps1[600];
static wchar_t g_switch_exe[600];
static wchar_t g_assistant_exe[600];

#define CONFIG_PATH g_cfg_path
#define FLOOR_PATH g_floor_path
#define RECAL_PATH g_recal_path
#define PROFILE_ROOT g_profiles
#define SERVICE_EXE g_service_exe

static int
p_exists(const wchar_t *p)
{
	return p != NULL && p[0] != 0 && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static void
p_dirname(wchar_t *p)
{
	wchar_t *s = wcsrchr(p, L'\\');
	if (s != NULL && s > p + 2) *s = 0;
}

static void
to_ansi(const wchar_t *w, char *out, int cap)
{
	WideCharToMultiByte(CP_ACP, 0, w, -1, out, cap, NULL, NULL);
}

/* <root> is the folder that owns this tools\panel tree: the one holding
 * hwrx.config.json, or runtime\monado-service.exe, or the dev build folder.
 * Walk up from our own exe so a copied package needs no edit. */
static void
resolve_layout(void)
{
	wchar_t self[512];
	wchar_t tmp[600];
	wchar_t root[512];

	GetModuleFileNameW(NULL, self, _countof(self));
	p_dirname(self);
	wcscpy_s(root, _countof(root), self);
	for (int i = 0; i < 4; i++) {
		swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx.config.json", root);
		if (p_exists(tmp)) break;
		swprintf_s(tmp, _countof(tmp), L"%ls\\runtime\\monado-service.exe", root);
		if (p_exists(tmp)) break;
		swprintf_s(tmp, _countof(tmp), L"%ls\\build\\src\\xrt\\targets\\service\\monado-service.exe", root);
		if (p_exists(tmp)) break;
		wchar_t before[512];
		wcscpy_s(before, _countof(before), root);
		p_dirname(root);
		if (wcscmp(before, root) == 0) break;
	}

	swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx.config.json", root);
	to_ansi(tmp, g_cfg_path, (int)_countof(g_cfg_path));
	swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx.floor.txt", root);
	to_ansi(tmp, g_floor_path, (int)_countof(g_floor_path));
	swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx.recal", root);
	to_ansi(tmp, g_recal_path, (int)_countof(g_recal_path));
	swprintf_s(tmp, _countof(tmp), L"%ls\\profiles", root);
	to_ansi(tmp, g_profiles, (int)_countof(g_profiles));
	swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx.desktop.state", root);
	to_ansi(tmp, g_state_path, (int)_countof(g_state_path));
	swprintf_s(tmp, _countof(tmp), L"%ls\\panel_light.log", root);
	to_ansi(tmp, g_light_log, (int)_countof(g_light_log));
	swprintf_s(tmp, _countof(tmp), L"%ls\\panel_edit.log", root);
	to_ansi(tmp, g_edit_log, (int)_countof(g_edit_log));

	swprintf_s(tmp, _countof(tmp), L"%ls\\build\\src\\xrt\\targets\\service\\monado-service.exe", root);
	if (!p_exists(tmp)) swprintf_s(tmp, _countof(tmp), L"%ls\\runtime\\monado-service.exe", root);
	to_ansi(tmp, g_service_exe, (int)_countof(g_service_exe));

	if (!p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\panel\\run_runtime.ps1", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\run_runtime.ps1", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\start.ps1", root), tmp))) {
		tmp[0] = 0;
	}
	wcscpy_s(g_run_ps1, _countof(g_run_ps1), tmp);

	if (!p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\panel\\light_panel.ps1", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\light_panel.ps1", root), tmp))) {
		tmp[0] = 0;
	}
	wcscpy_s(g_light_ps1, _countof(g_light_ps1), tmp);

	/* The dev tree keeps the switcher in tools\switch, the package keeps it in
	 * tools next to the panel. Missing this made the OpenVR row a dead button:
	 * g_switch_exe stayed empty and switch_mode() returned without a word. */
	if (!p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx-switch.exe", self), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\switch\\hwrx-switch.exe", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\hwrx-switch.exe", root), tmp))) {
		tmp[0] = 0;
	}
	wcscpy_s(g_switch_exe, _countof(g_switch_exe), tmp);

	/* 11.0.0.105 always installs into a "HwPCVR Assistant" subfolder of the
	 * folder you pick, so look there first and keep the flat layout as fallback.
	 * The dev tree keeps the portable suite next door, hence ..\suite\official. */
	if (!p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\official\\HwPCVR Assistant\\HwPCVRAssistant.exe", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\official\\HwPCVRAssistant.exe", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\..\\suite\\official\\HwPCVR Assistant\\HwPCVRAssistant.exe", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\official\\HwPCVR Assistant\\HwPCVRAssistant.exe", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\official\\HwPCVRAssistant.exe", root), tmp))) {
		wcscpy_s(tmp, _countof(tmp), L"D:\\Program Files (x86)\\HwPCVR Assistant\\HwPCVRAssistant.exe");
	}
	wcscpy_s(g_assistant_exe, _countof(g_assistant_exe), tmp);
}

/* ------------------------------------------------------------------ */
/* Settings model                                                      */
/* ------------------------------------------------------------------ */

enum kind
{
	K_BOOL,
	K_ENUM,
	K_NUM,
	K_NUM_NULL,
};

struct setting
{
	const char *section;
	const char *key;
	const char *label;
	int kind;
	const char *opts; /* '|' separated, enum only */
	float min, max, step;
	int dec;
	int page;
};

enum page
{
	P_HOME = 0,
	P_DISPLAY,
	P_TRACKING,
	P_INPUT,
	P_AREA,
	P_DESKTOP,
	P_CALIB,
	P_DEBUG,
	P_COUNT,
	/* Desktop sub-cards: not tabs, only used to split the desktop page by mode. */
	P_DPAGE_MODE = 20,
	P_DPAGE_FRONT,
	P_DPAGE_SPACE,
	P_DPAGE_PERF,
	P_DPAGE_SHARED,
};

static const wchar_t *PAGE_NAMES[P_COUNT] = {
        L"\x9996\x9875",                 /* home */
        L"\x663E\x793A",                 /* display */
        L"\x8DDF\x8E2A",                 /* tracking */
        L"\x8F93\x5165",                 /* input */
        L"\x5B89\x5168\x533A",           /* play area */
        L"\x684C\x9762",                 /* desktop */
        L"\x6821\x51C6",                 /* calibration */
        L"\x8C03\x8BD5",                 /* debug */
};

#define S(set, key, label, kind, opts, mn, mx, st, dec, page) {set, key, label, kind, opts, mn, mx, st, dec, page}

/* One line per setting, shown when the pointer rests on its row. Kept in its
 * own table so the setting rows above stay readable, and keyed by
 * "section.key" because plain keys repeat (log, ...). No trailing note about
 * saving here: that is stated once in the tooltip footer. */
static const struct
{
	const char *sk;
	const wchar_t *text;
} DESCS[] = {
        {"compositor.present_mode", L"送给 Vulkan 的呈现模式。fifo 最稳（默认，与 OpenXR 的 xrWaitFrame 阻塞节拍一致）；mailbox 低延迟不撕裂但可能丢帧；immediate 延迟最低但可能撕裂。驱动不支持所选模式时运行时会自动回退 fifo 并在日志提示。"},
        {"compositor.output_mode", L"直连：独占全屏直接呈现（延迟最低，桌面不可见）。扩展：普通窗口，桌面可见、走桌面合成器。切换后需要重启运行时。"},
        {"compositor.scale_percent", L"合成器输出分辨率的百分比，降低可省 GPU，画面会变软。仅开发者选项可见。"},
        {"compositor.preferred_image_count", L"交换链图像数量，自动表示交给运行时按模式决定。"},
        {"compositor.use_display_timing", L"用面板的真实刷新时序安排送帧，关掉则按估算时间。"},
        {"compositor.compute", L"用计算着色器做畸变，省采样器但吃 GPU 计算队列。"},
        {"compositor.null_compositor", L"只跑空合成器，不出图，用于排查驱动链路。"},
        {"compositor.print_modes", L"启动时把可用显示模式打印到日志。"},
        {"render.viewport_scale_percent", L"应用推荐渲染尺寸的缩放（50–150%）。默认 100%；超过 100% 会让推荐尺寸大于原生面板（受设备最大尺寸限制），部分应用可能出现交换链分配失败或掉帧等兼容问题，运行时会在日志里记兼容性提醒，遇到就调回 100%。"},
        {"render.ipd_mm", L"软件瞳距（55–71 mm），只改左右眼视图位姿。镜片机械中心固定 64 mm，畸变/色差校正仍按 64 mm；设成与眼睛实际瞳距接近的值，偏离大时边缘可能彩边或重影。"},
        {"runtime.idle_session", L"待机会话。开启时最后一个应用退出后仍占着显示，眼镜不黑、桌面镜像继续在；关掉则随最后一个客户端一起收工。改动需要重启运行时生效。"},
        {"render.dist_gain", L"畸变强度整体增益，1.0 为厂商原厂，>1 更凹，<1 更平。"},
        {"render.distortion_off", L"彻底关掉畸变重采样，用于对比原厂参数是否正确。"},
        {"render.dist_edge", L"边缘裁剪，把畸变后落到屏幕外的采样向内收，消除黑边。"},
        {"render.ca_left", L"左眼色差校正开关，红蓝通道分开采样。"},
        {"render.ca_right", L"右眼色差校正开关，右眼通常比左眼更需要。"},
        {"render.ca_sign", L"色差校正方向，正负号决定红蓝谁在外圈，配反了彩边更重。"},
        {"render.origin_offset_x", L"跟踪原点在 X 方向的整体偏移，米。只在启动时读一次，改完要重启运行时才生效。"},
        {"render.origin_offset_y", L"跟踪原点在 Y 方向的整体偏移，米，用来补偿眼高误差。只在启动时读一次，改完要重启运行时。"},
        {"render.origin_offset_z", L"跟踪原点在 Z 方向的整体偏移，米。只在启动时读一次，改完要重启运行时。"},
        {"render.fov_left", L"左眼总视场角（左右合计，度），厂商约 90°（半角 40–46° 为有效范围，超出会被运行时夹回）。仅开发者选项可见。"},
        {"render.fov_right", L"右眼总视场角（左右合计，度），厂商约 90°（半角 40–46° 为有效范围，超出会被运行时夹回）。仅开发者选项可见。"},
        {"driver.autorecenter", L"启动时把当前朝向当成正前方，避免每次都要重摆姿势。"},
        {"driver.disable", L"停用本驱动，用于排查是不是我们挡住了官方链路。"},
        {"driver.origin_from_vendor", L"以头显为原点（用户选定的方案）：地面由头高减眼高反推。"},
        {"driver.vendor_frame", L"直接使用厂商坐标系，不做额外轴变换。"},
        {"render.predict", L"位姿预测开关。开：更跟手但有抖动；关：稳但拖影。"},
        {"render.predict_gain", L"预测增益，1.0 按厂商速度外推，>1 更激进。"},
        {"render.predict_extra_ms", L"在运行时按 predictedDisplayTime 给的位姿上再多推的毫秒数。非 0 等于二次预测，应用若也外推会过冲、静止时呼吸；只用来测延迟，平时留 0。"},
        {"play_area.eye", L"合成器认定的眼高，米。地面 = 眼高取负。"},
        {"input.hands", L"手柄总开关，关掉只剩头显。"},
        {"input.stick_deadzone_center", L"摇杆中心死区半径，低于此值视为不动；自动表示用驱动默认。"},
        {"input.stick_deadzone_outer", L"摇杆外圈死区，超过此值直接算满量程；自动表示用驱动默认。"},
        {"input.trigger_threshold", L"扳机有效档位（0~4）：扳机原始档位达到该档及以上时，二值扳机才算按下。默认 2 与旧行为一致；0 最灵敏（始终有效），4 要压到底才有效。保存后重启运行时生效。"},
        {"play_area.radius", L"圆柱安全区半径，米，0 表示按矩形宽深自动取。圆柱只作可视围栏：上报给应用的 STAGE 边界永远是矩形，半径模式下发的是内接正方形（边长 = 1.414 × 半径）。"},
        {"play_area.warn", L"警告带宽度，米。离边界小于这个距离就亮围栏。"},
        {"play_area.width", L"矩形安全区宽，米，半径不为 0 时忽略。"},
        {"play_area.depth", L"矩形安全区深，米，半径不为 0 时忽略。"},
        {"play_area.center_x", L"安全区中心在 X 方向的偏移，米，0 表示跟随原点。"},
        {"play_area.center_z", L"安全区中心在 Z 方向的偏移，米，0 表示跟随原点。"},
        {"compositor.log", L"合成器日志级别，调 debug 才有逐帧细节。"},
        {"desktop.enabled", L"没有 VR 应用在跑时，把 Windows 桌面画到眼前一块屏幕上，用的是眼镜那块屏做扩展显示器。"},
        {"desktop.auto", L"开着：只要眼镜作为扩展屏接入，桌面模式自己出现；关掉：只能手动启动 hwrx-desktop.exe。"},
        {"desktop.brightness", L"画面亮度，50 是原样，往上是提亮（桌面偏暗时用），往下压暗，夜里看不刺眼。"},
        {"desktop.distance_pct", L"屏幕远近，50 对应 1.5 m，往右更远（最远 2.4 m），往左更近（最近 0.6 m）。"},
        {"desktop.height_pct", L"屏幕高度，50 正对眼睛，往上是把屏幕抬起来，往下压到视线下方。"},
        {"desktop.distance_m", L"屏幕离眼睛多远，米。近一点字大、视野压迫，远一点像看电视。"},
        {"desktop.width_m", L"屏幕的宽度，米。和距离一起决定它在视野里占多大。"},
        {"desktop.curvature_deg", L"屏幕弯曲角度：0 是平面，越大越像影院环幕。官方默认 20°，先在眼镜里看边缘是否平直再动。"},
        {"desktop.distort", L"镜片畸变校正：按出厂 c0..c5 曲线做反向预畸变，抵消镜片桶形畸变，画面才是平的、四边才看得全。默认开；关掉就是原始直出（会看到鼓起来的画面、边缘被裁）。"},
        {"desktop.enlarge", L"畸变取样倍率：预畸变要从更宽的视场取样，默认 1.60 刚好够到四角；画面四角发糊或被裁就往大调（最多 2.0）。"},
        {"desktop.ss", L"超采样倍率：中间眼图的分辨率=面板半边高×这个倍数。预畸变会把中心放大 1.4 倍，1.0 会明显发虚；默认 2.5（4000×4000）更锐但吃显存，2.0（3200×3200）更省。"},
        {"desktop.render_opt", L"渲染优化：桌面帧在显卡上直接搬，不过内存，省一大截带宽（1440p 每帧 14 MB）。建议开；个别显卡有兼容问题再关掉，关了会走老路。"},
        {"desktop.lock_view", L"视角锁定：在“跟随贴脸”的基础上再把双眼视差也去掉（纯 2D 画面），看久了更不容易晕。"},
        {"desktop.multiscreen", L"多屏模式：把每块显示器按桌面上的位置拼成一整张超宽屏。只有一块显示器时和不开启一样；需要“渲染优化”一起开着。"},
        {"desktop.opacity", L"屏幕不透明度，1 为完全不透明；调低可以透出真实环境（类似透视）。"},
        {"desktop.follow", L"屏幕跟随头部：带死区，转头不马上拖走，停下再慢慢跟上。"},
        {"desktop.free", L"自由模式：屏幕钉在空间里不动，你走动它不跟；但屏幕正中心始终正对眼睛（像一块广告牌）。打开后按一次「视角重置」，它会挂到眼前这个位置，之后你可以走开、绕到侧面看。"},
        {"desktop.deadzone_deg", L"（旧慢跟随算法用）跟随时屏幕已直接贴在眼前，此项仅作兼容保留，改了不影响画面。"},
        {"desktop.hold_deg", L"（旧慢跟随算法用）跟随时屏幕已直接贴在眼前，此项仅作兼容保留。"},
        {"desktop.tau_s", L"（旧慢跟随算法用）跟随时屏幕已直接贴在眼前，此项仅作兼容保留。"},
        {"desktop.max_speed_deg", L"（旧慢跟随算法用）跟随时屏幕已直接贴在眼前，此项仅作兼容保留。"},
        {"desktop.pitch_follow", L"（旧慢跟随算法用）跟随时屏幕已直接贴在眼前，此项仅作兼容保留。"},
        {"desktop.rot_left", L"左眼那半块屏在光机里转着装的，这里给它单独补一个旋转，刻度 90°，顺/逆都行。右面那颗「默认」回到当前这套眼镜上验证过的值。"},
        {"desktop.rot_right", L"右眼那半块屏的旋转，和左眼各管各的，刻度 90°，顺/逆都行。右面那颗「默认」回到当前这套眼镜上验证过的值。"},
        {"desktop.pixel1to1", L"开着：桌面的长边正好铺满单眼的一整幅画面，一个桌面像素对一个屏像素，文字最清楚（此时“屏幕宽度”由距离算出来，不再生效）。"},
        {"driver.log", L"驱动日志级别，查位姿与畸变问题用 debug。"},
        {"debug.hud", L"头显里叠加的测试 HUD（YAW/PIT/ROL 与网格）。"},
        {"debug.csv", L"把采样数据写成 CSV，分析抖动时用。"},
        {"debug.grid", L"头显里叠加测试网格，用来目测畸变与跟随。"},
        {"debug.client_cheap", L"客户端省电模式，降低刷新频率换功耗。"},
        {"debug.debug_gui", L"打开调试界面。"},
        {"debug.print_options", L"启动时打印构建选项与运行时选项。"},
        {"debug.debug_entrypoints", L"打印 IPC 入口调用，排查卡在哪个调用上。"},
        {"developer.enabled", L"开发者选项：打开后显示纯调试项（原点偏移、渲染缩放、日志/调试开关等）、「调试」页和输入页的按键映射；保存后生效。这是开发者模式的唯一开关（头显呼出菜单里不再单独设置）。"},
};

static const wchar_t *
desc_of(int idx);


static const struct setting SETTINGS[] = {
        /* display */
        /* compositor.present_mode is selectable again: fifo (default),
         * mailbox, immediate; the runtime falls back to fifo when the surface
         * does not support the selected mode. */
        S("compositor", "present_mode", "呈现模式", K_ENUM, "fifo|mailbox|immediate", 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "output_mode", "直连/扩展", K_ENUM, "direct|extended", 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "scale_percent", "渲染缩放", K_NUM, NULL, 50, 150, 5, 0, P_DISPLAY),
        S("compositor", "preferred_image_count", "图像缓冲数", K_NUM_NULL, NULL, 1, 4, 1, 0, P_DISPLAY),
        S("compositor", "use_display_timing", "使用显示时序", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "compute", "计算着色器", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("runtime", "idle_session", "待机会话", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "null_compositor", "空合成器", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "print_modes", "打印显示模式", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("render", "viewport_scale_percent", "视口缩放", K_NUM, NULL, 50, 150, 5, 0, P_DISPLAY),
        S("render", "ipd_mm", "瞳距 IPD", K_NUM, NULL, 55, 71, 0.5f, 1, P_DISPLAY),
        S("render", "origin_offset_x", "原点偏移 X", K_NUM, NULL, -0.3f, 0.3f, 0.005f, 3, P_DISPLAY),
        S("render", "origin_offset_y", "原点偏移 Y", K_NUM, NULL, -0.3f, 0.3f, 0.005f, 3, P_DISPLAY),
        S("render", "origin_offset_z", "原点偏移 Z", K_NUM, NULL, -0.3f, 0.3f, 0.005f, 3, P_DISPLAY),

        /* tracking */
        S("driver", "disable", "停用驱动", K_BOOL, NULL, 0, 0, 0, 0, P_TRACKING),
        S("driver", "origin_from_vendor", "以头显为原点", K_BOOL, NULL, 0, 0, 0, 0, P_TRACKING),
        S("driver", "vendor_frame", "厂商坐标系", K_BOOL, NULL, 0, 0, 0, 0, P_TRACKING),
        S("play_area", "eye", "合成器眼高", K_NUM, NULL, 0.9f, 2.0f, 0.01f, 2, P_TRACKING),

        /* input */
        S("input", "hands", "手柄", K_BOOL, NULL, 0, 0, 0, 0, P_INPUT),
        S("input", "stick_deadzone_center", "摇杆死区 内", K_NUM_NULL, NULL, 0, 0.4f, 0.01f, 2, P_INPUT),
        S("input", "stick_deadzone_outer", "摇杆死区 外", K_NUM_NULL, NULL, 0.5f, 1, 0.01f, 2, P_INPUT),
        S("input", "trigger_threshold", "扳机有效档位", K_NUM, NULL, 0, 4, 1, 0, P_INPUT),

        /* play area */
        S("play_area", "radius", "半径", K_NUM, NULL, 0, 3, 0.05f, 2, P_AREA),
        S("play_area", "warn", "警告带宽度", K_NUM, NULL, 0.1f, 1, 0.05f, 2, P_AREA),
        S("play_area", "width", "矩形宽", K_NUM, NULL, 0.5f, 5, 0.1f, 2, P_AREA),
        S("play_area", "depth", "矩形深", K_NUM, NULL, 0.5f, 5, 0.1f, 2, P_AREA),
        S("play_area", "center_x", "中心 X", K_NUM, NULL, -2, 2, 0.05f, 2, P_AREA),
        S("play_area", "center_z", "中心 Z", K_NUM, NULL, -2, 2, 0.05f, 2, P_AREA),

        /* desktop mode: no application running, the Windows desktop on a screen
         * in front of the wearer (same idea as the vendor HwVRDesktop). */
        S("desktop", "enabled", "桌面模式", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_MODE),
        S("desktop", "auto", "连入自动打开", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_MODE),
        S("desktop", "mode", "运行方式", K_ENUM, "放在眼前|固定在空间", 0, 0, 0, 0, P_DPAGE_MODE),
        /* 模式 1：开机直接放在眼前（跟随头部）。 */
        S("desktop", "distance_pct", "屏幕远近", K_NUM, NULL, 0, 100, 5, 0, P_DPAGE_FRONT),
        S("desktop", "height_pct", "屏幕高度", K_NUM, NULL, 0, 100, 5, 0, P_DPAGE_FRONT),
        S("desktop", "lock_view", "视角锁定", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_FRONT),
        /* 模式 2：固定在空间某一位置。 */
        S("desktop", "distance_m", "屏幕距离", K_NUM, NULL, 0.4f, 6, 0.05f, 2, P_DPAGE_SPACE),
        S("desktop", "width_m", "屏幕宽度", K_NUM, NULL, 0.3f, 8, 0.05f, 2, P_DPAGE_SPACE),
        S("desktop", "pixel1to1", "像素 1:1", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_SPACE),
        /* 桌面性能选项（共用）。 */
        S("desktop", "ss", "超采样倍率", K_NUM, NULL, 1, 2.5f, 0.5f, 1, P_DPAGE_PERF),
        S("desktop", "enlarge", "畸变取样倍率", K_NUM, NULL, 1, 2, 0.05f, 2, P_DPAGE_PERF),
        S("desktop", "render_opt", "渲染优化", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_PERF),
        /* 共用画面设置。 */
        S("desktop", "brightness", "亮度调节", K_NUM, NULL, 0, 100, 5, 0, P_DPAGE_SHARED),
        S("desktop", "curvature_deg", "屏幕曲率", K_NUM, NULL, 0, 160, 5, 0, P_DPAGE_SHARED),
        S("desktop", "distort", "镜片畸变校正", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_SHARED),
        S("desktop", "opacity", "不透明度", K_NUM, NULL, 0.1f, 1, 0.05f, 2, P_DPAGE_SHARED),
        S("desktop", "rot_left", "左眼旋转", K_ENUM, "0|90 顺|180|90 逆", 0, 0, 0, 0, P_DPAGE_SHARED),
        S("desktop", "rot_right", "右眼旋转", K_ENUM, "0|90 顺|180|90 逆", 0, 0, 0, 0, P_DPAGE_SHARED),

        /* debug */
        S("compositor", "log", "合成器日志", K_ENUM, "info|warn|error|debug", 0, 0, 0, 0, P_DEBUG),
        S("driver", "log", "驱动日志", K_ENUM, "info|warn|error|debug", 0, 0, 0, 0, P_DEBUG),
        S("debug", "hud", "HUD", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "csv", "CSV 记录", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "grid", "网格", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "client_cheap", "客户端省电", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "debug_gui", "调试界面", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "print_options", "打印选项", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "debug_entrypoints", "调试入口", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),

        /* developer switch: drawn on the home page, its own section so old
         * configs pick it up through ensure_developer_section(). */
        S("developer", "enabled", "开发者选项", K_BOOL, NULL, 0, 0, 0, 0, P_HOME),
};

#define NSET (int)(sizeof(SETTINGS) / sizeof(SETTINGS[0]))

static const wchar_t *
desc_of(int idx)
{
	if (idx < 0 || idx >= NSET) {
		return NULL;
	}
	char sk[96];
	snprintf(sk, sizeof(sk), "%s.%s", SETTINGS[idx].section, SETTINGS[idx].key);
	for (size_t i = 0; i < sizeof(DESCS) / sizeof(DESCS[0]); i++) {
		if (strcmp(DESCS[i].sk, sk) == 0) {
			return DESCS[i].text;
		}
	}
	return NULL;
}



/* JSON text of every value, e.g. "true", "63.0", "\"fifo\"", "null". */
static char g_val[NSET][48];
/* Value as it was on disk when the file was loaded: anything that differs is
 * an unsaved edit, and gets a dot in front of its label. */
static char g_orig[NSET][48];

static void
orig_sync(void)
{
	for (int i = 0; i < NSET; i++) {
		snprintf(g_orig[i], sizeof(g_orig[i]), "%s", g_val[i]);
	}
}

static bool
is_changed(int idx)
{
	return g_val[idx][0] != '\0' && strcmp(g_val[idx], g_orig[idx]) != 0;
}

/* Where each value lives inside the config text: line index and byte span. */
struct loc
{
	int line;
	int start;
	int end;
};

static struct loc g_loc[NSET];

/* lines of the config file */
static char *g_text;
static int g_text_len;
struct line
{
	int start;
	int end; /* one past the last byte, excluding CR/LF */
};
static struct line g_lines[1024];
static int g_nlines;

/* ------------------------------------------------------------------ */
/* Small utilities                                                     */
/* ------------------------------------------------------------------ */

static void
widen(const char *src, wchar_t *dst, int cap)
{
	MultiByteToWideChar(CP_UTF8, 0, src, -1, dst, cap);
}

static bool
is_null(const char *v)
{
	return strcmp(v, "null") == 0;
}

static bool
val_bool(int i)
{
	return strcmp(g_val[i], "true") == 0;
}

static float
val_num(int i)
{
	if (is_null(g_val[i])) {
		return NAN;
	}
	return (float)atof(g_val[i]);
}

static void
val_unquote(int i, char *out, int cap)
{
	const char *s = g_val[i];
	if (s[0] == '"') {
		s++;
	}
	int n = 0;
	while (*s != '\0' && *s != '"' && n < cap - 1) {
		out[n++] = *s++;
	}
	out[n] = '\0';
}

static void
set_num(int i, float v)
{
	const struct setting *s = &SETTINGS[i];
	if (v < s->min) {
		v = s->min;
	}
	if (v > s->max) {
		v = s->max;
	}
	snprintf(g_val[i], sizeof(g_val[i]), "%.*f", s->dec, (double)v);
}

/* ------------------------------------------------------------------ */
/* Config file: parse into value table, patch values back              */
/* ------------------------------------------------------------------ */

static int
load_file(const char *path, char **out)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return 0;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *buf = (char *)malloc((size_t)n + 1);
	if (buf == NULL) {
		fclose(f);
		return 0;
	}
	size_t rd = fread(buf, 1, (size_t)n, f);
	fclose(f);
	buf[rd] = '\0';
	*out = buf;
	return (int)rd;
}

static void
split_lines(void)
{
	g_nlines = 0;
	int i = 0;
	while (i < g_text_len && g_nlines < 1024) {
		int start = i;
		while (i < g_text_len && g_text[i] != '\n') {
			i++;
		}
		int end = i;
		if (end > start && g_text[end - 1] == '\r') {
			end--;
		}
		g_lines[g_nlines].start = start;
		g_lines[g_nlines].end = end;
		g_nlines++;
		i++; /* skip the newline */
	}
}

/* Parse "  \"section\": {" and "    \"key\": value," lines. */
static void
parse_config(void)
{
	char section[48] = "";
	for (int l = 0; l < g_nlines; l++) {
		const char *p = g_text + g_lines[l].start;
		int len = g_lines[l].end - g_lines[l].start;

		int indent = 0;
		while (indent < len && p[indent] == ' ') {
			indent++;
		}
		if (indent + 2 >= len || p[indent] != '"') {
			continue;
		}
		const char *q = (const char *)memchr(p + indent + 1, '"', (size_t)(len - indent - 2));
		if (q == NULL) {
			continue;
		}
		char name[48];
		int nlen = (int)(q - (p + indent + 1));
		if (nlen <= 0 || nlen > 47) {
			continue;
		}
		memcpy(name, p + indent + 1, (size_t)nlen);
		name[nlen] = '\0';

		const char *rest = q + 1;
		while (*rest == ' ') {
			rest++;
		}
		if (indent == 2 && *rest == ':') {
			snprintf(section, sizeof(section), "%s", name);
			continue;
		}
		if (indent != 4 || *rest != ':') {
			continue;
		}
		rest++;
		while (*rest == ' ') {
			rest++;
		}
		int vstart = (int)(rest - p);
		int vend = vstart;
		/* value runs to the trailing comma or end of line */
		bool instr = false;
		while (vend < len) {
			char c = p[vend];
			if (c == '"') {
				instr = !instr;
			} else if (c == ',' && !instr) {
				break;
			}
			vend++;
		}
		while (vend > vstart && p[vend - 1] == ' ') {
			vend--;
		}

		for (int i = 0; i < NSET; i++) {
			if (strcmp(SETTINGS[i].section, section) != 0 || strcmp(SETTINGS[i].key, name) != 0) {
				continue;
			}
			g_loc[i].line = l;
			g_loc[i].start = vstart;
			g_loc[i].end = vend;
			int vlen = vend - vstart;
			if (vlen > 47) {
				vlen = 47;
			}
			memcpy(g_val[i], p + vstart, (size_t)vlen);
			g_val[i][vlen] = '\0';
			break;
		}
	}
}

static bool
config_load(void)
{
	g_text_len = load_file(CONFIG_PATH, &g_text);
	if (g_text_len == 0) {
		return false;
	}
	split_lines();
	parse_config();
	orig_sync();
	return true;
}

/* Configs written before the desktop page existed have no "desktop" section:
 * the byte-patch writer can only replace values of keys that are already in the
 * file, so the page would show zeros and a save would leave them out again.
 * Patch a default section in once, at startup, before anything reads it. */
static void
ensure_desktop_section(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	if (strstr(t, "\"desktop\"") != NULL) {
		free(t);
		return;
	}
	int root = -1;
	for (int i = n - 1; i >= 0; i--) {
		if (t[i] == '}') {
			root = i;
			break;
		}
	}
	if (root < 0) {
		free(t);
		return;
	}

	static const char blk[] =
		",\n  \"desktop\": {\n"
		"    \"_note\": \"desktop mode window (tools\\\\desktop\\\\hwrx-desktop). On save these keys are flattened to hwrx.desktop.state, which the window hot-reloads within 0.5 s - no runtime restart needed.\",\n"
		"    \"enabled\": true,\n"
		"    \"auto\": true,\n"
		"    \"distance_m\": 1.3,\n"
		"    \"width_m\": 1.8,\n"
		"    \"curvature_deg\": 0.0,\n"
		"    \"distort\": true,\n"
		"    \"enlarge\": 1.6,\n"		"    \"ss\": 2.5,\n"
		"    \"opacity\": 1.0,\n"
		"    \"follow\": true,\n"		"    \"free\": true,\n"
		"    \"deadzone_deg\": 6.0,\n"
		"    \"hold_deg\": 2.0,\n"
		"    \"tau_s\": 1.0,\n"
		"    \"max_speed_deg\": 100.0,\n"
		"    \"pitch_follow\": 0.6,\n"
		"    \"rot_left\": \"90 逆\",\n"
		"    \"rot_right\": \"90 顺\",\n"
		"    \"pixel1to1\": false,\n"
		"    \"brightness\": 50.0,\n"
		"    \"distance_pct\": 50.0,\n"
		"    \"height_pct\": 50.0,\n"
		"    \"render_opt\": true,\n"
		"    \"lock_view\": false,\n"
		"    \"multiscreen\": false\n"
		"  }";

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)root, f);
	fwrite(blk, 1, sizeof(blk) - 1, f);
	fwrite(t + root, 1, (size_t)(n - root), f);
	fclose(f);
	free(t);
}

/* Same story for keys added after a section already existed. Anything missing is
 * inserted just before the desktop object's closing brace, with the comma taken
 * care of, so old configs pick up new parameters and the file stays valid JSON.
 * (The first version hooked after the pitch_follow line and produced ",,," and
 * missing commas - never again.) */
static void
ensure_desktop_keys(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"desktop\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	if (open == NULL) {
		free(t);
		return;
	}
	char *close = strchr(open, '}');
	if (close == NULL) {
		free(t);
		return;
	}
	static const struct {
		const char *probe;
		const char *line;
	} keys[] = {
	    {"\"rot_left\"", "\"rot_left\": \"90 逆\""},
	    {"\"mode\"", "\"mode\": \"放在眼前\""},
	    {"\"rot_right\"", "\"rot_right\": \"90 顺\""},
	    {"\"pixel1to1\"", "\"pixel1to1\": false"},
	    {"\"brightness\"", "\"brightness\": 50"},
	    {"\"distance_pct\"", "\"distance_pct\": 50"},
	    {"\"height_pct\"", "\"height_pct\": 50"},
	    {"\"render_opt\"", "\"render_opt\": true"},
	    {"\"lock_view\"", "\"lock_view\": false"},
	    {"\"multiscreen\"", "\"multiscreen\": false"},
	    {"\"free\"", "\"free\": true"},
	    {"\"distort\"", "\"distort\": true"},
	    {"\"enlarge\"", "\"enlarge\": 1.6"},
	    {"\"ss\"", "\"ss\": 2.5"},
	};
	/* Last value inside the object decides whether we need a leading comma. */
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');

	char add[1024];
	int o = 0;
	o += snprintf(add + o, sizeof(add) - (size_t)o, "%s", had_comma ? "\n" : ",\n");
	int first = 1;
	size_t k;
	for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
		if (strstr(t, keys[k].probe) != NULL) {
			continue;
		}
		if (!first) {
			o += snprintf(add + o, sizeof(add) - (size_t)o, ",\n");
		}
		o += snprintf(add + o, sizeof(add) - (size_t)o, "    %s", keys[k].line);
		first = 0;
	}
	if (first) { /* nothing missing */
		free(t);
		return;
	}
	o += snprintf(add + o, sizeof(add) - (size_t)o, "\n  ");

	int cut = (int)(p + 1 - t);
	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)cut, f);
	fwrite(add, 1, (size_t)o, f);
	fwrite(t + cut, 1, (size_t)(n - cut), f);
	fclose(f);
	free(t);
}

/* Configs written before the developer switch existed have no "developer"
 * section; the byte-patch writer can only replace values of keys that are
 * already in the file, so insert a default section once at startup. */
static void
ensure_developer_section(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	if (strstr(t, "\"developer\"") != NULL) {
		free(t);
		return;
	}
	int root = -1;
	for (int i = n - 1; i >= 0; i--) {
		if (t[i] == '}') {
			root = i;
			break;
		}
	}
	if (root < 0) {
		free(t);
		return;
	}
	/* The last section may already end with a comma; look back at the last
	 * non-blank character before root to decide. */
	int p = root - 1;
	while (p >= 0 && (t[p] == ' ' || t[p] == '\n' || t[p] == '\r' || t[p] == '\t')) {
		p--;
	}
	bool had_comma = (p >= 0 && t[p] == ',');
	static const char blk_nocomma[] = ",\n  \"developer\": {\n    \"enabled\": false\n  }";
	static const char blk_comma[] = "\n  \"developer\": {\n    \"enabled\": false\n  }";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);

	/* Rebuild: text[0..root) + block + text[root..n) */
	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)root, f);
	fwrite(blk, 1, blen, f);
	fwrite(t + root, 1, (size_t)(n - root), f);
	fclose(f);
	free(t);
}

/* Rewrite each affected line with its new value, leaving everything else. */
static bool
config_save(void){
	char *out = (char *)malloc((size_t)g_text_len + 4096);
	if (out == NULL) {
		return false;
	}
	int o = 0;
	for (int l = 0; l < g_nlines; l++) {
		const char *p = g_text + g_lines[l].start;
		int len = g_lines[l].end - g_lines[l].start;

		int si = -1;
		for (int i = 0; i < NSET; i++) {
			if (g_loc[i].line == l && g_loc[i].start >= 0) {
				si = i;
				break;
			}
		}
		if (si < 0) {
			memcpy(out + o, p, (size_t)len);
			o += len;
		} else {
			memcpy(out + o, p, (size_t)g_loc[si].start);
			o += g_loc[si].start;
			int vlen = (int)strlen(g_val[si]);
			memcpy(out + o, g_val[si], (size_t)vlen);
			o += vlen;
			int tail = len - g_loc[si].end;
			memcpy(out + o, p + g_loc[si].end, (size_t)tail);
			o += tail;
		}
		if (l + 1 < g_nlines || (g_text_len > 0 && g_text[g_lines[l].end] == '\r')) {
			out[o++] = '\r';
			out[o++] = '\n';
		}
	}

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(out);
		return false;
	}
	fwrite(out, 1, (size_t)o, f);
	fclose(f);
	free(out);
	return true;
}

/* ------------------------------------------------------------------ */
/* Device page data                                                    */
/* ------------------------------------------------------------------ */

struct device_info
{
	bool present;
	int score;
	char model[64];
	char serial[64];
	char vidpid[32];
	char kit_product[64];
	char kit_serial[64];
};

static struct device_info g_dev;
static char g_profile_note[128];

static void
probe_devices(void)
{
	memset(&g_dev, 0, sizeof(g_dev));

	GUID guid;
	HidD_GetHidGuid(&guid);
	HDEVINFO set = SetupDiGetClassDevsA(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (set == INVALID_HANDLE_VALUE) {
		return;
	}

	for (DWORD idx = 0; idx < 64; idx++) {
		SP_DEVICE_INTERFACE_DATA did = {0};
		did.cbSize = sizeof(did);
		if (!SetupDiEnumDeviceInterfaces(set, NULL, &guid, idx, &did)) {
			break;
		}
		DWORD need = 0;
		SetupDiGetDeviceInterfaceDetailW(set, &did, NULL, 0, &need, NULL);
		if (need == 0) {
			continue;
		}
		SP_DEVICE_INTERFACE_DETAIL_DATA_W *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(need);
		if (det == NULL) {
			continue;
		}
		det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
		if (SetupDiGetDeviceInterfaceDetailW(set, &did, det, need, &need, NULL) && det->DevicePath != NULL) {
			HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			                       NULL, OPEN_EXISTING, 0, NULL);
			if (h != INVALID_HANDLE_VALUE) {
				wchar_t wp[256];
				char prod[128] = "";
				char serial[128] = "";
				if (HidD_GetProductString(h, wp, sizeof(wp))) {
					WideCharToMultiByte(CP_UTF8, 0, wp, -1, prod, sizeof(prod), NULL, NULL);
				}
				if (HidD_GetSerialNumberString(h, wp, sizeof(wp))) {
					WideCharToMultiByte(CP_UTF8, 0, wp, -1, serial, sizeof(serial), NULL, NULL);
				}
				/* Several Huawei interfaces answer to "GLASS": the one with a
				 * real per-unit serial is the device itself, the others carry a
				 * placeholder "1". Prefer the CV10 model and the longest serial. */
				if (strstr(prod, "HUAWEI GLASS") != NULL) {
					int score = (int)strlen(serial);
					if (strstr(prod, "CV10") != NULL) {
						score += 100;
					}
					if (score > g_dev.score) {
						g_dev.score = score;
						g_dev.present = true;
						snprintf(g_dev.model, sizeof(g_dev.model), "%s", prod);
						snprintf(g_dev.serial, sizeof(g_dev.serial), "%s", serial);
						char path[512];
						WideCharToMultiByte(CP_UTF8, 0, det->DevicePath, -1, path, sizeof(path), NULL, NULL);
						char *vid = strstr(path, "vid_");
						char *pid = strstr(path, "pid_");
						if (vid != NULL && pid != NULL) {
							snprintf(g_dev.vidpid, sizeof(g_dev.vidpid), "%.4s:%.4s", vid + 4, pid + 4);
						} else {
							HIDP_CAPS caps;
							PHIDP_PREPARSED_DATA prep = NULL;
							if (HidD_GetPreparsedData(h, &prep)) {
								if (HidP_GetCaps(prep, &caps) == HIDP_STATUS_SUCCESS) {
									snprintf(g_dev.vidpid, sizeof(g_dev.vidpid), "HID %04X:%04X",
									         caps.UsagePage, caps.Usage);
								}
								HidD_FreePreparsedData(prep);
							}
						}
					}
				} else if (strstr(prod, "6DoF") != NULL) {
					snprintf(g_dev.kit_product, sizeof(g_dev.kit_product), "%s", prod);
					snprintf(g_dev.kit_serial, sizeof(g_dev.kit_serial), "%s", serial);
				}
				CloseHandle(h);
			}
		}
		free(det);
	}
	SetupDiDestroyDeviceInfoList(set);
}

/* ------------------------------------------------------------------ */
/* Runtime status                                                      */
/* ------------------------------------------------------------------ */

static bool g_svc_running;
static bool g_host_running;
static bool g_tracking;

static bool
proc_running(const wchar_t *name)
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) {
		return false;
	}
	PROCESSENTRY32W pe = {0};
	pe.dwSize = sizeof(pe);
	bool found = false;
	if (Process32FirstW(snap, &pe)) {
		do {
			if (_wcsicmp(pe.szExeFile, name) == 0) {
				found = true;
				break;
			}
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
	return found;
}

static bool
pose_shm_alive(void)
{
	HANDLE m = OpenFileMappingA(FILE_MAP_READ, FALSE, "Local\\HuaweiXR_Pose6D");
	if (m == NULL) {
		return false;
	}
	const unsigned char *p = (const unsigned char *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 256);
	bool ok = false;
	if (p != NULL) {
		unsigned magic;
		memcpy(&magic, p, 4);
		ok = (magic == 0x37504858u); /* 'XHP7' */
		UnmapViewOfFile(p);
	}
	CloseHandle(m);
	return ok;
}

static void
runtime_refresh(void)
{
	g_svc_running = proc_running(L"monado-service.exe");
	g_host_running = proc_running(L"posehost.exe");
	g_tracking = pose_shm_alive();
}

/* Start/stop through a small PowerShell helper, which applies the config to
 * the environment the same way the test scripts do. */
static void
run_powershell_script(const wchar_t *script)
{
	wchar_t cmd[512];
	swprintf_s(cmd, 512, L"powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%ls\"", script);
	STARTUPINFOW si = {0};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION pi = {0};
	if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
	}
}

static void
runtime_start(void)
{
	run_powershell_script(g_run_ps1);
}

static void
runtime_stop(void)
{
	system("taskkill /IM hwrx-desktop.exe /F >nul 2>&1");
	system("taskkill /IM monado-service.exe /F >nul 2>&1");
	system("taskkill /IM posehost.exe /F >nul 2>&1");
}

/* The vendor assistant and our runtime cannot both own the glasses: posehost
 * holds the HID/SLAM session through the same Hmd.dll the assistant uses, and
 * the assistant dies with exit code 1 when it loses that race. So switching is
 * a hand-over, not a co-existence. */
static bool
assistant_running(void)
{
	return proc_running(L"HwPCVRAssistant.exe");
}

static void
run_exe(const wchar_t *path)
{
	wchar_t cmd[512];
	swprintf_s(cmd, 512, L"\"%ls\"", path);
	STARTUPINFOW si = {0};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi = {0};
	if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
	}
}

static void
assistant_launch(void)
{
	runtime_stop();
	/* taskkill only acknowledges the request; the assistant's single-instance
	 * mutex stays owned until posehost has really exited. Waiting on the
	 * processes (5 s ceiling) is what keeps the assistant from starting into a
	 * still-owned slot and vanishing in under a second. */
	for (int i = 0; i < 50; i++) {
		if (!proc_running(L"posehost.exe") && !proc_running(L"monado-service.exe")) break;
		Sleep(100);
	}
	if (g_assistant_exe[0] != 0) run_exe(g_assistant_exe);
}

/* One button, two worlds. The work itself is the very same hand-over the row in
 * the assistant's nav uses, so the two entrances can never drift apart: we just
 * fire off hwrx-switch.exe in its headless mode and let it report back. */
static HANDLE
switch_mode_handle(void)
{
	if (g_switch_exe[0] == 0) return NULL;
	wchar_t cmd[512];
	swprintf_s(cmd, 512, L"\"%ls\" %ls", g_switch_exe, g_svc_running ? L"--to-official" : L"--to-runtime");

	STARTUPINFOW si = {0};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	PROCESS_INFORMATION pi = {0};
	if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return NULL;
	CloseHandle(pi.hThread);
	return pi.hProcess;
}

static void
switch_mode(void)
{
	HANDLE h = switch_mode_handle();
	if (h != NULL) CloseHandle(h);
}

/* Leaving our side means the whole runtime goes down and the assistant comes
 * back. Both exits do exactly this: hide the window, wait for the hand-over
 * process to finish, make sure our services are really gone, then close. */
static HWND g_main;

static void
close_after_handover(void)
{
	if (g_main != NULL) ShowWindow(g_main, SW_HIDE);
	HANDLE hs = switch_mode_handle();
	if (hs != NULL) {
		WaitForSingleObject(hs, 30000);
		CloseHandle(hs);
	}
	for (int i = 0; i < 60; i++) {
		if (!proc_running(L"monado-service.exe") && !proc_running(L"hwrx-desktop.exe")) break;
		Sleep(200);
	}
	if (g_main != NULL) DestroyWindow(g_main);
}

/* Panel light-up: HID PC-mode command + forced extend mode, in the background.
 * The button just kicks the script; the home page reads its log back. */
static ULONGLONG g_light_tick;

/* Bumped by the "视角重置" button; the desktop program re-anchors whenever it
 * sees the value change, so no restart is needed. */
static ULONGLONG g_recenter_stamp;

static void
panel_light(void)
{
	g_light_tick = GetTickCount64();
	if (g_light_ps1[0] != 0) run_powershell_script(g_light_ps1);
}

/* Short status for the home page: busy / lit / not lit. */
static const wchar_t *
panel_light_state(void)
{
	static wchar_t msg[96] = L"\x2014";
	static ULONGLONG last_read;
	ULONGLONG now = GetTickCount64();
	if (g_light_tick != 0 && now - g_light_tick < 30000) {
		return L"点亮中\x2026";
	}
	if (last_read != 0 && now - last_read < 500) {
		return msg;
	}
	last_read = now;

	FILE *f = fopen(g_light_log, "rb");
	if (f == NULL) {
		wcscpy_s(msg, 96, L"\x2014");
		return msg;
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	long from = (n > 600) ? n - 600 : 0;
	fseek(f, from, SEEK_SET);
	char buf[700];
	size_t got = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[got] = '\0';

	if (strstr(buf, "OK:") != NULL || strstr(buf, "OK after") != NULL) {
		wcscpy_s(msg, 96, L"已点亮");
	} else if (strstr(buf, "TIMEOUT") != NULL) {
		wcscpy_s(msg, 96, L"没亮：检查插拔/线");
	} else if (strstr(buf, "exit=") != NULL) {
		wcscpy_s(msg, 96, L"见 panel_light.log");
	} else {
		wcscpy_s(msg, 96, L"点亮中\x2026");
	}
	return msg;
}

/* ------------------------------------------------------------------ */
/* Calibration page data                                               */
/* ------------------------------------------------------------------ */

static float g_height_cm = 175.0f;
static float g_seated_cm = 130.0f;
static int g_seated_mode = 0; /* 0 = standing, 1 = seated */
static float g_floor_off = 0.0f;
static bool g_calib_loaded;

static void
calib_load(void)
{
	FILE *f = fopen(FLOOR_PATH, "r");
	if (f == NULL) {
		return;
	}
	char line[128];
	while (fgets(line, sizeof(line), f) != NULL) {
		float v = 0;
		char mode[32] = {0};
		if (sscanf(line, "height_cm=%f", &v) == 1) {
			g_height_cm = v;
		} else if (sscanf(line, "seated_height_cm=%f", &v) == 1) {
			g_seated_cm = v;
		} else if (sscanf(line, "mode=%31s", mode) == 1) {
			g_seated_mode = (_stricmp(mode, "seated") == 0) ? 1 : 0;
		} else if (sscanf(line, "floor_offset_m=%f", &v) == 1) {
			g_floor_off = v;
		}
	}
	fclose(f);
	g_calib_loaded = true;
}

/* Write the body data to hwrx.floor.txt. recal=1 also drops hwrx.recal so the
 * runtime takes a fresh reference; recal=0 (mode toggle) only changes the eye
 * height and the driver shifts the vertical reference, leaving the ground and
 * heading alone. */
static void
calib_save(int recal)
{
	FILE *f = fopen(FLOOR_PATH, "w");
	if (f != NULL) {
		fprintf(f, "height_cm=%.0f\nseated_height_cm=%.0f\nmode=%s\nfloor_offset_m=%.3f\n",
		        (double)g_height_cm, (double)g_seated_cm, g_seated_mode ? "seated" : "standing",
		        (double)g_floor_off);
		fclose(f);
	}
	if (!recal) {
		return;
	}
	f = fopen(RECAL_PATH, "w");
	if (f != NULL) {
		fprintf(f, "1\r\n");
		fclose(f);
	}
}

static void
calib_apply(void)
{
	calib_save(1);
}

/* ------------------------------------------------------------------ */
/* Direct2D resources                                                  */
/* ------------------------------------------------------------------ */

static ID2D1Factory *g_d2d;
static IDWriteFactory *g_dw;
static ID2D1HwndRenderTarget *g_rt;
static ID2D1SolidColorBrush *g_brush;
static D2D1_SIZE_U g_rt_size; /* pixel size currently backing g_rt */

static IDWriteTextFormat *g_f_title;   /* 26 */
static IDWriteTextFormat *g_f_h2;      /* 15 */
static IDWriteTextFormat *g_f_body;    /* 14 */
static IDWriteTextFormat *g_f_small;   /* 12 */

#define C_BG D2D1::ColorF(0.0f, 0.0f, 0.0f)                /* 纯黑底：和官方一致的观感 */
#define C_SIDE D2D1::ColorF(0.0f, 0.0f, 0.0f)
#define C_CARD D2D1::ColorF(0.110f, 0.122f, 0.152f)
#define C_LINE D2D1::ColorF(0.150f, 0.165f, 0.200f)
#define C_TEXT D2D1::ColorF(0.910f, 0.925f, 0.949f)
#define C_DIM D2D1::ColorF(0.540f, 0.580f, 0.640f)
#define C_ACCENT D2D1::ColorF(0.240f, 0.480f, 1.000f)
#define C_GOOD D2D1::ColorF(0.290f, 0.800f, 0.500f)
#define C_WARN D2D1::ColorF(0.950f, 0.620f, 0.250f)
#define C_OFF D2D1::ColorF(0.170f, 0.190f, 0.230f)

static IDWriteTextFormat *
make_format(float size, DWRITE_TEXT_ALIGNMENT align)
{
	IDWriteTextFormat *fmt = NULL;
	g_dw->CreateTextFormat(L"Microsoft YaHei UI", NULL, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
	                       DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &fmt);
	if (fmt != NULL) {
		fmt->SetTextAlignment(align);
		fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
	}
	return fmt;
}

static void
create_resources(void)
{
	D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
	DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)&g_dw);
	g_f_title = make_format(24, DWRITE_TEXT_ALIGNMENT_LEADING);
	g_f_h2 = make_format(15, DWRITE_TEXT_ALIGNMENT_LEADING);
	g_f_body = make_format(14, DWRITE_TEXT_ALIGNMENT_LEADING);
	g_f_small = make_format(12, DWRITE_TEXT_ALIGNMENT_LEADING);
}

static void
ensure_target(HWND hwnd)
{
	if (g_rt != NULL) {
		return;
	}
	RECT rc;
	GetClientRect(hwnd, &rc);
	D2D1_SIZE_U size = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);
	g_d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
	                              D2D1::HwndRenderTargetProperties(hwnd, size), &g_rt);
	if (g_rt != NULL) {
		g_rt_size = size;
		g_rt->CreateSolidColorBrush(C_TEXT, &g_brush);
		g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
	}
}

static void
fill(float x0, float y0, float x1, float y1, D2D1_COLOR_F c)
{
	g_brush->SetColor(c);
	g_rt->FillRectangle(D2D1::RectF(x0, y0, x1, y1), g_brush);
}

static void
card(float x0, float y0, float x1, float y1)
{
	g_brush->SetColor(C_CARD);
	g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x1, y1), 10.0f, 10.0f), g_brush);
}

static void
text(const wchar_t *s, float x, float y, float w, float h, IDWriteTextFormat *fmt, D2D1_COLOR_F c)
{
	g_brush->SetColor(c);
	g_rt->DrawTextW(s, (UINT32)wcslen(s), fmt, D2D1::RectF(x, y, x + w, y + h), g_brush);
}

static void
text_center(const wchar_t *s, float x, float y, float w, float h, IDWriteTextFormat *fmt, D2D1_COLOR_F c)
{
	DWRITE_TEXT_ALIGNMENT old = fmt->GetTextAlignment();
	fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
	text(s, x, y, w, h, fmt, c);
	fmt->SetTextAlignment(old);
}

/* ------------------------------------------------------------------ */
/* UI state                                                            */
/* ------------------------------------------------------------------ */

enum act
{
	A_NONE = 0,
	A_PAGE,
	A_ROW,   /* arg: setting index */
	A_DEC,
	A_INC,
	A_DEF,   /* arg: setting index, restore the shipped default */
	A_START,
	A_STOP,
	A_ASSIST,
	A_MODE,  /* the single OpenXR <-> OpenVR switch */
	A_RECENTER,
	A_LIGHT,
	A_APPLY_FACTORY,
	A_APPLY_CAL,
	A_SAVE,
	A_REVERT,
	A_SAVE_RESTART,
	A_PROFILE,     /* toggle controller profile Touch <-> Generic (applied at once) */
	A_BTNMAP_DEC,  /* arg: button index, previous target */
	A_BTNMAP_INC,  /* arg: button index, next target */
	A_BTNMAP_RESET,/* restore the default button map */
};

struct hit
{
	D2D1_RECT_F r;
	int act;
	int arg;
};

static struct hit g_hits[512];
static int g_nhits;

static int g_page = P_HOME;
static float g_scroll;
static float g_content_h;
static int g_hover = -1;
static wchar_t g_status[160] = L"就绪";
static DWORD g_status_until;
static ULONGLONG g_last_dev_probe;
static bool g_dirty;

/* Controller profile / button map: edited on the 输入 page, pushed straight to
 * the runtime through the control block (no 保存 step) and mirrored into the
 * companion files next to hwrx.desktop.state so the display also reflects
 * changes made elsewhere. */
static int g_ctrl_profile = 0; /* 0 Touch, 1 Generic */
static int32_t g_btn_map[HWRX_BTN_COUNT];

/* Tooltip state: which setting the pointer is on, and where the pointer is. */
static int g_tip = -1;
static float g_tip_x, g_tip_y;

static void
add_hit(float x0, float y0, float x1, float y1, int act, int arg)
{
	if (g_nhits >= 512) {
		return;
	}
	g_hits[g_nhits].r = D2D1::RectF(x0, y0, x1, y1);
	g_hits[g_nhits].act = act;
	g_hits[g_nhits].arg = arg;
	g_nhits++;
}

static void
say(const wchar_t *msg)
{
	wcsncpy_s(g_status, 160, msg, _TRUNCATE);
	g_status_until = GetTickCount() + 4000;
}

/* The desktop mode process is not part of the runtime: it polls one small text
 * file for its live parameters, so saving here is what makes them take effect.
 * Keys are the short names hwrx-desktop reads (see tools/desktop/README.txt). */
#define DESKTOP_STATE g_state_path

static int
set_index(const char *section, const char *key)
{
	for (int i = 0; i < NSET; i++) {
		if (strcmp(SETTINGS[i].section, section) == 0 && strcmp(SETTINGS[i].key, key) == 0) {
			return i;
		}
	}
	return -1;
}

/* 「开发者选项」: hidden by default; when enabled the pure debug rows and the
 * 调试 page become visible (and the developer switch itself is on 首页). */
static bool
dev_enabled(void)
{
	int i = set_index("developer", "enabled");
	return i >= 0 && g_val[i][0] != '\0' && val_bool(i);
}

/* ------------------------------------------------------------------ */
/* Controller profile (Touch/Generic) + button map                     */
/* Live runtime state, not hwrx.config.json: applied through the       */
/* control block the moment a button is clicked, persisted by both     */
/* the runtime and this panel into companion files next to             */
/* hwrx.desktop.state. These two settings live only here (the in-VR     */
/* menu no longer carries them).                                       */
/* ------------------------------------------------------------------ */

static const int32_t k_panel_btn_map_default[HWRX_BTN_COUNT] = {
    HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY,
    HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU,
    HWRX_BTN_TGT_TRIGGER, HWRX_BTN_TGT_GRIP, HWRX_BTN_TGT_PRIMARY, HWRX_BTN_TGT_SECONDARY,
    HWRX_BTN_TGT_STICK_CLICK, HWRX_BTN_TGT_MENU_SYSTEM,
};

static const wchar_t *PANEL_BTN_NAMES[HWRX_BTN_COUNT] = {
    L"左 扳机", L"左 握持", L"左 X键", L"左 Y键", L"左 摇杆按下", L"左 菜单键",
    L"右 扳机", L"右 握持", L"右 A键", L"右 B键", L"右 摇杆按下", L"右 红球",
};

static const wchar_t *PANEL_BTN_TARGETS[HWRX_BTN_TGT_COUNT] = {
    L"无", L"扳机", L"握持", L"主键", L"副键", L"摇杆按下", L"菜单", L"系统", L"菜单+系统",
};

static void
ctrl_companion_path(const char *suffix, char *out, size_t n)
{
	snprintf(out, n, "%s.%s", g_state_path, suffix);
}

static void
ctrl_panel_load(void)
{
	/* profile */
	char path[600];
	ctrl_companion_path("ctrl_profile", path, sizeof(path));
	int prof = 0;
	FILE *f = fopen(path, "rb");
	if (f != NULL) {
		char buf[32] = {0};
		size_t r = fread(buf, 1, sizeof(buf) - 1, f);
		(void)r;
		fclose(f);
		if (strstr(buf, "generic") != NULL || buf[0] == '1') {
			prof = 1;
		}
	}
	g_ctrl_profile = prof;

	/* button map */
	memcpy(g_btn_map, k_panel_btn_map_default, sizeof(g_btn_map));
	ctrl_companion_path("btnmap", path, sizeof(path));
	f = fopen(path, "rb");
	if (f != NULL) {
		char buf[256] = {0};
		size_t r = fread(buf, 1, sizeof(buf) - 1, f);
		(void)r;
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
}

static void
ctrl_panel_persist_profile(void)
{
	char path[600];
	ctrl_companion_path("ctrl_profile", path, sizeof(path));
	FILE *f = fopen(path, "wb");
	if (f != NULL) {
		fputs(g_ctrl_profile == 1 ? "generic\n" : "touch\n", f);
		fclose(f);
	}
}

static void
ctrl_panel_persist_btnmap(void)
{
	char path[600];
	ctrl_companion_path("btnmap", path, sizeof(path));
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	for (int i = 0; i < HWRX_BTN_COUNT; i++) {
		fprintf(f, "%d%s", (int)g_btn_map[i], i + 1 < HWRX_BTN_COUNT ? "," : "\n");
	}
	fclose(f);
}

/* Queue one command to the running runtime. Returns false when the runtime's
 * control block is absent (runtime stopped). */
static bool
ctrl_panel_send(int kind, float f0, int i0, int i1)
{
	struct hwrx_shm_ctrl *c = (struct hwrx_shm_ctrl *)hwrx_shm_open_existing(HWRX_CTRL_SHM_NAME,
	                                                                       sizeof(struct hwrx_shm_ctrl));
	if (c == NULL) {
		return false;
	}
	bool ok = c->magic == HWRX_CTRL_SHM_MAGIC && c->version == HWRX_CTRL_SHM_VERSION;
	if (ok) {
		hwrx_shm_send_cmd(c, HWRX_ROLE_MENU, kind, f0, 0.0f, i0, i1);
	}
	UnmapViewOfFile(c);
	return ok;
}

/* 开发者选项 is the single developer-mode switch: mirror it into the companion
 * file so any reader of the old in-VR "dev_mode" state sees the same value. */
static void
dev_mode_sync(void)
{
	char path[600];
	snprintf(path, sizeof(path), "%s.dev_mode", g_state_path);
	FILE *f = fopen(path, "wb");
	if (f != NULL) {
		fputs(dev_enabled() ? "1\n" : "0\n", f);
		fclose(f);
	}
}

/* Rows that are pure tuning/debug: they only matter while developing the
 * runtime, so the normal UI hides them. */
static bool
setting_is_dev(int idx)
{
	const struct setting *s = &SETTINGS[idx];
	if (s->page == P_DEBUG) {
		return true;
	}
	static const struct
	{
		const char *section;
		const char *key;
	} devkeys[] = {
	    {"compositor", "scale_percent"},
	    {"compositor", "preferred_image_count"},
	    {"compositor", "use_display_timing"},
	    {"compositor", "compute"},
	    {"compositor", "null_compositor"},
	    {"compositor", "print_modes"},
	    {"render", "origin_offset_x"},
	    {"render", "origin_offset_y"},
	    {"render", "origin_offset_z"},
	    {"render", "fov_left"},
	    {"render", "fov_right"},
	    {"render", "predict_gain"},
	    {"render", "predict_extra_ms"},
	    {"driver", "disable"},
	    {"driver", "origin_from_vendor"},
	    {"driver", "vendor_frame"},
	    {"input", "stick_deadzone_center"},
	    {"input", "stick_deadzone_outer"},
	    {"play_area", "radius"},
	};
	for (size_t i = 0; i < sizeof(devkeys) / sizeof(devkeys[0]); i++) {
		if (strcmp(s->section, devkeys[i].section) == 0 && strcmp(s->key, devkeys[i].key) == 0) {
			return true;
		}
	}
	return false;
}

static float
dval(const char *key, float fallback)
{
	int i = set_index("desktop", key);
	if (i < 0 || g_val[i][0] == '\0' || is_null(g_val[i])) {
		return fallback;
	}
	return (float)atof(g_val[i]);
}

static int
dbool(const char *key, int fallback)
{
	int i = set_index("desktop", key);
	if (i < 0 || g_val[i][0] == '\0') {
		return fallback;
	}
	return val_bool(i) ? 1 : 0;
}

/* Desktop mode has a third "move to eyes" option that only exists in developer
 * mode; all other enums use their static option list. */
static const char *
setting_opts(const struct setting *s)
{
	if (strcmp(s->section, "desktop") == 0 && strcmp(s->key, "mode") == 0) {
		return dev_enabled() ? "放在眼前|固定在空间|平移到眼前" : "放在眼前|固定在空间";
	}
	return s->opts;
}

/* Index of the current value inside an enum's '|' list, -1 when unknown. */
static int
enum_index(const char *section, const char *key)
{
	int i = set_index(section, key);
	if (i < 0 || SETTINGS[i].kind != K_ENUM || setting_opts(&SETTINGS[i]) == NULL) {
		return -1;
	}
	char cur[64];
	val_unquote(i, cur, sizeof(cur));
	const char *p = setting_opts(&SETTINGS[i]);
	int k = 0;
	while (p != NULL && *p != '\0') {
		const char *e = strchr(p, '|');
		size_t len = e ? (size_t)(e - p) : strlen(p);
		if (strlen(cur) == len && strncmp(cur, p, len) == 0) {
			return k;
		}
		k++;
		p = e ? e + 1 : NULL;
	}
	return -1;
}

/* 0 = 放在眼前, 1 = 固定在空间, 2 = 平移到眼前 (developer only). */
static int
desktop_mode_index(void)
{
	int m = enum_index("desktop", "mode");
	if (m < 0) {
		return 0;
	}
	if (m == 2 && !dev_enabled()) {
		return 0;
	}
	return m;
}

static bool
desktop_key_in(const char *key, const char *const *keys)
{
	for (int i = 0; keys[i] != NULL; i++) {
		if (strcmp(key, keys[i]) == 0) {
			return true;
		}
	}
	return false;
}

/* A row is disabled when it belongs to a mode that is not active. Disabled
 * rows stay visible (dimmed) so the user can see what switching back enables. */
static bool
setting_disabled(int idx)
{
	const struct setting *s = &SETTINGS[idx];
	if (strcmp(s->section, "desktop") != 0) {
		return false;
	}
	static const char *const front_keys[] = {"distance_pct", "height_pct", "lock_view", NULL};
	static const char *const space_keys[] = {"distance_m", "width_m", "pixel1to1", NULL};
	int m = desktop_mode_index();
	if (desktop_key_in(s->key, front_keys)) {
		return m != 0;
	}
	if (desktop_key_in(s->key, space_keys)) {
		return m != 1;
	}
	return false;
}

static int
rot_state_deg(const char *key)
{
	/* enum order is 0 / 90 顺 / 180 / 90 逆 */
	static const int deg[4] = {0, 90, 180, 270};
	int k = enum_index("desktop", key);
	if (k < 0 || k > 3) {
		return (strcmp(key, "rot_right") == 0) ? 90 : 270;
	}
	return deg[k];
}

/* Keys written by the runtime itself (passthrough switch, IPD) live in the same
 * state file; desktop_state_write() rewrites the whole file, so carry them over. */
static int
state_read_int(const char *key, int fallback)
{
	FILE *f = fopen(DESKTOP_STATE, "rb");
	if (f == NULL) {
		return fallback;
	}
	char buf[2048];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';
	size_t klen = strlen(key);
	char *p = buf;
	while (*p != '\0') {
		char *eol = strchr(p, '\n');
		if (eol != NULL) {
			*eol = '\0';
		}
		if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
			return atoi(p + klen + 1);
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	return fallback;
}

static void
desktop_state_write(void)
{
	int keep_passthrough = state_read_int("passthrough", 0);
	char keep_ipd[32];
	keep_ipd[0] = '\0';
	{
		FILE *rf = fopen(DESKTOP_STATE, "rb");
		if (rf != NULL) {
			char buf[2048];
			size_t n = fread(buf, 1, sizeof(buf) - 1, rf);
			fclose(rf);
			buf[n] = '\0';
			char *p = strstr(buf, "\nipd_mm=");
			if (p == NULL && strncmp(buf, "ipd_mm=", 7) == 0) {
				p = buf - 1;
			}
			if (p != NULL) {
				p += 1 + 7;
				size_t i = 0;
				while (p[i] != '\0' && p[i] != '\n' && p[i] != '\r' && i + 1 < sizeof(keep_ipd)) {
					keep_ipd[i] = p[i];
					i++;
				}
				keep_ipd[i] = '\0';
			}
		}
	}
	FILE *f = NULL;
	if (fopen_s(&f, DESKTOP_STATE, "w") != 0 || f == NULL) {
		return;
	}
	fprintf(f, "on=%d\n", dbool("enabled", 1));
	fprintf(f, "auto=%d\n", dbool("auto", 1));
	fprintf(f, "distance=%.2f\n", dval("distance_m", 1.3f));
	fprintf(f, "width=%.2f\n", dval("width_m", 1.8f));
	fprintf(f, "curvature=%.0f\n", dval("curvature_deg", 0.0f));
	fprintf(f, "distort=%d\n", dbool("distort", 1));
	fprintf(f, "enlarge=%.2f\n", dval("enlarge", 1.60f));
	fprintf(f, "ss=%.1f\n", dval("ss", 2.5f));
	fprintf(f, "opacity=%.2f\n", dval("opacity", 1.0f));
	fprintf(f, "follow=%d\n", desktop_mode_index() == 0 ? 1 : 0);
	fprintf(f, "free=%d\n", desktop_mode_index() == 1 ? 1 : 0);
	fprintf(f, "deadzone=%.0f\n", dval("deadzone_deg", 6.0f));
	fprintf(f, "hold=%.0f\n", dval("hold_deg", 2.0f));
	fprintf(f, "tau=%.2f\n", dval("tau_s", 1.0f));
	fprintf(f, "maxspeed=%.0f\n", dval("max_speed_deg", 100.0f));
	fprintf(f, "pitch=%.2f\n", dval("pitch_follow", 0.6f));
	fprintf(f, "rot_left=%d\n", rot_state_deg("rot_left"));
	fprintf(f, "rot_right=%d\n", rot_state_deg("rot_right"));
	fprintf(f, "pixel1to1=%d\n", dbool("pixel1to1", 0));
	/* Vendor "电脑投屏设置" page, same semantics as the assistant. */
	fprintf(f, "brightness=%.0f\n", dval("brightness", 50.0f));
	fprintf(f, "distance_pct=%.0f\n", dval("distance_pct", 50.0f));
	fprintf(f, "height_pct=%.0f\n", dval("height_pct", 50.0f));
	fprintf(f, "render_opt=%d\n", dbool("render_opt", 1));
	fprintf(f, "lock_view=%d\n", dbool("lock_view", 0));
	fprintf(f, "multiscreen=%d\n", dbool("multiscreen", 0));
	fprintf(f, "recenter=%llu\n", (unsigned long long)g_recenter_stamp);
	fprintf(f, "passthrough=%d\n", keep_passthrough);
	{
		/* The IPD row in this panel is the source of truth for the state file:
		 * the runtime polls ipd_mm from hwrx.desktop.state and applies it live. */
		const char *ipd_out = NULL;
		for (int i = 0; i < NSET; i++) {
			if (strcmp(SETTINGS[i].key, "ipd_mm") == 0 && g_val[i][0] != '\0') {
				ipd_out = g_val[i];
				break;
			}
		}
		if (ipd_out != NULL) {
			fprintf(f, "ipd_mm=%s\n", ipd_out);
		} else if (keep_ipd[0] != '\0') {
			fprintf(f, "ipd_mm=%s\n", keep_ipd);
		}
	}
	fclose(f);
}

/* Write config and mirror it into the per-unit profile. */
static void
save_all(void)
{
	if (!config_save()) {
		say(L"保存失败：配置无法写入");
		return;
	}
	desktop_state_write();
	dev_mode_sync();
	if (g_dev.present && g_dev.serial[0] != '\0') {
		char dir[256];
		snprintf(dir, sizeof(dir), "%s\\%s", PROFILE_ROOT, g_dev.serial);
		CreateDirectoryA(PROFILE_ROOT, NULL);
		CreateDirectoryA(dir, NULL);
		char dst[320];
		snprintf(dst, sizeof(dst), "%s\\hwrx.config.json", dir);
		CopyFileA(CONFIG_PATH, dst, FALSE);
	}
	g_dirty = false;
	orig_sync();
	say(L"已保存到配置");
}

/* Two Glass units share one config file on disk, so each unit keeps its own
 * snapshot under profiles\<serial>. When a different unit shows up (or at
 * startup), restore that unit's snapshot before anyone edits anything. */
static char g_loaded_serial[64];

static void
profile_apply_if_new(void)
{
	if (!g_dev.present || g_dev.serial[0] == '\0') {
		return;
	}
	if (strcmp(g_loaded_serial, g_dev.serial) == 0) {
		return;
	}
	snprintf(g_loaded_serial, sizeof(g_loaded_serial), "%s", g_dev.serial);

	char src[320];
	snprintf(src, sizeof(src), "%s\\%s\\hwrx.config.json", PROFILE_ROOT, g_dev.serial);
	if (GetFileAttributesA(src) == INVALID_FILE_ATTRIBUTES) {
		return; /* first time on this unit: the live config becomes its snapshot */
	}
	if (CopyFileA(src, CONFIG_PATH, FALSE)) {
		ensure_desktop_section();
		ensure_desktop_keys();
		ensure_developer_section();
		config_load();
		desktop_state_write();
		/* keep the unit's snapshot in step, so the next start does not undo it */
		CopyFileA(CONFIG_PATH, src, FALSE);
		say(L"已载入本机档案");
	}
}

/* ------------------------------------------------------------------ */
/* Painting                                                            */
/* ------------------------------------------------------------------ */

static float g_win_w, g_win_h;
static const float SIDE_W = 208.0f;
static const float ROW_H = 46.0f;

static void
draw_toggle(float x, float y, bool on, int idx, bool disabled)
{
	float w = 62.0f, h = 26.0f;
	float x0 = x - w, y0 = y;
	D2D1_COLOR_F tc = disabled ? D2D1::ColorF(0.20f, 0.21f, 0.24f)
	                          : (on ? C_ACCENT : C_OFF);
	g_brush->SetColor(tc);
	g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x0 + w, y0 + h), 13.0f, 13.0f), g_brush);
	float kx = on ? (x0 + w - 13.0f) : (x0 + 13.0f);
	g_brush->SetColor(disabled ? D2D1::ColorF(0.35f, 0.36f, 0.39f)
	                           : D2D1::ColorF(0.95f, 0.96f, 0.98f));
	g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, y0 + h * 0.5f), 9.0f, 9.0f), g_brush);
	if (!disabled) {
		add_hit(x0, y0, x0 + w, y0 + h, A_ROW, idx);
	}
}

static void
draw_row(float x, float y, float w, int idx)
{
	const struct setting *s = &SETTINGS[idx];
	bool disabled = setting_disabled(idx);

	wchar_t label[128];
	widen(s->label, label, 128);

	/* Whole row is hoverable so the tooltip works over the label too; the
	 * buttons drawn below are added later and win the hit test. */
	add_hit(x, y, x + w, y + ROW_H, A_NONE, idx);

	/* hover highlight */
	if (idx == g_hover && !disabled) {
		g_brush->SetColor(D2D1::ColorF(0.14f, 0.155f, 0.19f));
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - 8, y + 4, x + w, y + ROW_H - 4), 6, 6), g_brush);
	}

	text(label, x, y, w * 0.55f, ROW_H, g_f_body, disabled ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);

	/* An edited but unsaved row says so, right before its value. */
	if (is_changed(idx)) {
		g_brush->SetColor(C_ACCENT);
		g_rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + w - 226, y + ROW_H * 0.5f), 3.5f, 3.5f), g_brush);
	}

	float rx = x + w;
	wchar_t buf[96];

	if (s->kind == K_BOOL) {
		draw_toggle(rx - 4, y + (ROW_H - 26) / 2, val_bool(idx), idx, disabled);
		return;
	}

	if (s->kind == K_ENUM) {
		/* The value is bytes from the json; widen() decodes UTF-8 properly,
		 * which %hs would not do under the ANSI code page. */
		char cur[64];
		wchar_t cw[64];
		val_unquote(idx, cur, sizeof(cur));
		widen(cur, cw, 64);
		swprintf_s(buf, 96, L"\x2039  %ls  \x203A", cw);
		text_center(buf, rx - 200, y, 200, ROW_H, g_f_body,
		            disabled ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);
		if (!disabled) {
			add_hit(rx - 200, y, rx - 130, y + ROW_H, A_DEC, idx);
			add_hit(rx - 70, y, rx - 4, y + ROW_H, A_INC, idx);
		}
		return;
	}

	if (s->kind == K_NUM_NULL && is_null(g_val[idx])) {
		text_center(L"\x2039  自动  \x203A", rx - 200, y, 200, ROW_H, g_f_body, C_DIM);
		if (!disabled) {
			add_hit(rx - 200, y, rx - 130, y + ROW_H, A_DEC, idx);
			add_hit(rx - 70, y, rx - 4, y + ROW_H, A_INC, idx);
		}
		return;
	}

	float v = val_num(idx);
	const wchar_t *unit = L"";
	wchar_t num[64];
	swprintf_s(num, 64, L"%g", (double)v);
	swprintf_s(buf, 96, L"\x2039  %ls %ls  \x203A", num, unit);
	text_center(buf, rx - 200, y, 200, ROW_H, g_f_body,
	            disabled ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);
	if (!disabled) {
		add_hit(rx - 200, y, rx - 130, y + ROW_H, A_DEC, idx);
		add_hit(rx - 70, y, rx - 4, y + ROW_H, A_INC, idx);
	}
}

/* Card with section title and its rows; returns the bottom y. */
static float
draw_section_card(float x, float y, float w, const char *section, const wchar_t *title, int page)
{
	int rows[64];
	int n = 0;
	for (int i = 0; i < NSET && n < 64; i++) {
		if (SETTINGS[i].page == page && strcmp(SETTINGS[i].section, section) == 0) {
			if (setting_is_dev(i) && !dev_enabled()) {
				continue;
			}
			rows[n++] = i;
		}
	}
	if (n == 0) {
		return y;
	}

	float h = 46.0f + n * ROW_H + 10.0f;
	card(x, y, x + w, y + h);
	if (strcmp(section, "desktop") == 0 && page == P_DPAGE_MODE) {
		/* 恢复默认 resets the whole page. The third mode's "move to eyes"
		 * recenter chip is hidden unless developer mode enables that mode. */
		float w1 = 96.0f;
		float by0 = y + 8.0f;
		float bx1 = x + w - 20.0f;
		float bx0 = bx1;
		if (dev_enabled() && desktop_mode_index() == 2) {
			bx0 = bx1 - 92.0f;
			g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
			g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by0, bx1, by0 + 22.0f), 11, 11), g_brush);
			text_center(L"平移到眼前", bx0, by0, bx1 - bx0, 22.0f, g_f_small, C_TEXT);
			add_hit(bx0, by0, bx1, by0 + 22.0f, A_RECENTER, 0);
			bx1 = bx0 - 8.0f;
		}

		bx0 = bx1 - w1;
		g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by0, bx1, by0 + 22.0f), 11, 11), g_brush);
		text_center(L"恢复默认", bx0, by0, bx1 - bx0, 22.0f, g_f_small, C_TEXT);
		int li = set_index("desktop", "rot_left");
		add_hit(bx0, by0, bx1, by0 + 22.0f, A_DEF, li >= 0 ? li : 0);
	}
	text(title, x + 20, y + 10, w - 140, 24, g_f_small, C_DIM);

	float ry = y + 40;
	for (int k = 0; k < n; k++) {
		draw_row(x + 20, ry, w - 40, rows[k]);
		ry += ROW_H;
	}
	return y + h + 14;
}

static void
draw_home(float x, float y, float w)
{
	wchar_t buf[256];

	/* Device card */
	float h = 46.0f + 5 * 28.0f + 12.0f;
	card(x, y, x + w, y + h);
	text(L"设备", x + 20, y + 10, w - 40, 24, g_f_small, C_DIM);

	struct
	{
		const wchar_t *k;
		const char *v;
	} rows[5];
	char present[16];
	snprintf(present, sizeof(present), "%s", g_dev.present ? "已连接" : "未检测到");
	rows[0].k = L"状态";
	rows[0].v = present;
	rows[1].k = L"型号";
	rows[1].v = g_dev.model[0] ? g_dev.model : "-";
	rows[2].k = L"序列号";
	rows[2].v = g_dev.serial[0] ? g_dev.serial : "-";
	rows[3].k = L"接口";
	rows[3].v = g_dev.vidpid[0] ? g_dev.vidpid : "-";
	rows[4].k = L"6DoF 套件";
	rows[4].v = g_dev.kit_product[0] ? g_dev.kit_product : "-";

	float ry = y + 42;
	for (int i = 0; i < 5; i++) {
		text(rows[i].k, x + 20, ry, 140, 28, g_f_body, C_DIM);
		widen(rows[i].v, buf, 256);
		D2D1_COLOR_F c = (i == 0 && g_dev.present) ? C_GOOD : C_TEXT;
		text(buf, x + 160, ry, w - 200, 28, g_f_body, c);
		ry += 28;
	}
	y += h + 14;

	/* Factory optics card */
	h = 46.0f + 4 * 28.0f + 12.0f;
	card(x, y, x + w, y + h);
	text(L"出厂光学（模型内置）", x + 20, y + 10, w - 40, 24, g_f_small, C_DIM);
	const wchar_t *fk[4] = {L"面板", L"刷新率", L"单眼视场角", L"标称瞳距"};
	const wchar_t *fv[4] = {L"3200 \x00D7 1600", L"90 Hz", L"\x00B1 45\x00B0", L"64 mm"};
	ry = y + 42;
	for (int i = 0; i < 4; i++) {
		text(fk[i], x + 20, ry, 140, 28, g_f_body, C_DIM);
		text(fv[i], x + 160, ry, w - 200, 28, g_f_body, C_TEXT);
		ry += 28;
	}
	y += h - 6;

	text(L"畸变多项式 c0..c5", x + 20, y + 6, 200, 24, g_f_small, C_DIM);
	text(L"0.99896  0.36990  \x2212 0.48527  2.30600  \x2212 3.27699  1.60400", x + 20, y + 26, w - 40, 24,
	     g_f_small, C_TEXT);

	y += 56;

	/* Apply button */
	float bw = 220, bh = 36;
	card(x, y, x + bw, y + bh);
	text_center(L"应用出厂值到显示配置", x, y + 2, bw, bh - 2, g_f_body, C_ACCENT);
	add_hit(x, y, x + bw, y + bh, A_APPLY_FACTORY, 0);
	y += bh + 16;

	/* Runtime card */
	h = 46.0f + 4 * 28.0f + 56.0f;
	card(x, y, x + w, y + h);
	text(L"运行时", x + 20, y + 10, w - 40, 24, g_f_small, C_DIM);
	ry = y + 42;
	text(L"服务", x + 20, ry, 140, 28, g_f_body, C_DIM);
	text(g_svc_running ? L"运行中" : L"已停止", x + 160, ry, 160, 28, g_f_body, g_svc_running ? C_GOOD : C_DIM);
	ry += 28;
	text(L"位姿流", x + 20, ry, 140, 28, g_f_body, C_DIM);
	text(g_tracking ? L"在线" : L"无数据", x + 160, ry, 160, 28, g_f_body, g_tracking ? C_GOOD : C_DIM);
	ry += 28;
	text(L"眼镜面板", x + 20, ry, 140, 28, g_f_body, C_DIM);
	text(panel_light_state(), x + 160, ry, w - 200, 28, g_f_body, C_TEXT);
	ry += 28;
	text(L"官方助手", x + 20, ry, 140, 28, g_f_body, C_DIM);
	text(assistant_running() ? L"运行中（与我们的运行时互斥）" : L"未运行",
	     x + 160, ry, w - 200, 28, g_f_body, assistant_running() ? C_WARN : C_DIM);

	float bx = x + 20;
	float by = y + h - 48;

	/* One switch instead of 启动 / 停止 / 切到官方助手: whichever side you are
	 * on, the button is named after the other one and does the whole hand-over
	 * (pressing OpenVR stops our runtime and opens the official assistant). */
	card(bx, by, bx + 160, by + 34);
	text_center(g_svc_running ? L"OpenVR" : L"OpenXR", bx, by, 160, 34, g_f_body, C_ACCENT);
	add_hit(bx, by, bx + 160, by + 34, A_MODE, 0);

	bx += 172;
	card(bx, by, bx + 140, by + 34);
	text_center(L"点亮眼镜", bx, by, 140, 34, g_f_body, C_TEXT);
	add_hit(bx, by, bx + 140, by + 34, A_LIGHT, 0);

	y += h + 14;

	/* 开发者选项：默认关；打开后显示纯调试项与「调试」页 */
	{
		int di = set_index("developer", "enabled");
		float hh = 46.0f + ROW_H + 10.0f;
		card(x, y, x + w, y + hh);
		text(L"开发者", x + 20, y + 10, w - 140, 24, g_f_small, C_DIM);
		if (di >= 0) {
			float ry2 = y + 40;
			text(L"开发者选项（显示纯调试项与调试页）", x + 20, ry2, w - 140, ROW_H, g_f_body, C_TEXT);
			draw_toggle(x + w - 24, ry2 + (ROW_H - 26) / 2, val_bool(di), di, false);
		}
		y += hh + 14;
	}
	g_content_h = y;
}

static void
draw_calib(float x, float y, float w)
{
	wchar_t buf[128];

	float h = 46.0f + 4 * ROW_H + 12.0f;
	card(x, y, x + w, y + h);
	text(L"身体数据", x + 20, y + 10, w - 40, 24, g_f_small, C_DIM);

	float ry = y + 40;

	/* Stand / seated mode: switches the default eye height only. The ground
	 * reference and heading stay where they are. */
	text(L"模式", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	const wchar_t *m0 = L"站立";
	const wchar_t *m1 = L"坐姿";
	float bx0 = x + w - 220;
	float bx1 = x + w - 114;
	card(bx0, ry + 4, bx0 + 100, ry + ROW_H - 4);
	text_center(m0, bx0, ry + 2, 100, ROW_H - 2, g_f_body,
	            g_seated_mode == 0 ? C_ACCENT : C_DIM);
	add_hit(bx0, ry, bx0 + 100, ry + ROW_H, A_APPLY_CAL + 110, 0);
	card(bx1, ry + 4, bx1 + 100, ry + ROW_H - 4);
	text_center(m1, bx1, ry + 2, 100, ROW_H - 2, g_f_body,
	            g_seated_mode == 1 ? C_ACCENT : C_DIM);
	add_hit(bx1, ry, bx1 + 100, ry + ROW_H, A_APPLY_CAL + 111, 0);
	ry += ROW_H;

	text(L"站立身高", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	swprintf_s(buf, 128, L"\x2039  %.0f cm  \x203A", (double)g_height_cm);
	text_center(buf, x + w - 220, ry, 220, ROW_H, g_f_body, C_TEXT);
	add_hit(x + w - 220, ry, x + w - 150, ry + ROW_H, A_APPLY_CAL + 100, 0);
	add_hit(x + w - 90, ry, x + w - 20, ry + ROW_H, A_APPLY_CAL + 101, 0);
	ry += ROW_H;

	text(L"坐姿身高", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	swprintf_s(buf, 128, L"\x2039  %.0f cm  \x203A", (double)g_seated_cm);
	text_center(buf, x + w - 220, ry, 220, ROW_H, g_f_body, C_TEXT);
	add_hit(x + w - 220, ry, x + w - 150, ry + ROW_H, A_APPLY_CAL + 104, 0);
	add_hit(x + w - 90, ry, x + w - 20, ry + ROW_H, A_APPLY_CAL + 105, 0);
	ry += ROW_H;

	text(L"地面偏移", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	swprintf_s(buf, 128, L"\x2039  %+.2f m  \x203A", (double)g_floor_off);
	text_center(buf, x + w - 220, ry, 220, ROW_H, g_f_body, C_TEXT);
	add_hit(x + w - 220, ry, x + w - 150, ry + ROW_H, A_APPLY_CAL + 102, 0);
	add_hit(x + w - 90, ry, x + w - 20, ry + ROW_H, A_APPLY_CAL + 103, 0);
	y += h + 6;

	text(L"眼高 = 当前模式身高 \x2212 12 cm + 偏移；切换模式只改身高、不动地面，立即生效。改数值后点“应用并重新校准”重取参考。",
	     x + 4, y, w - 8, 24, g_f_small, C_DIM);
	y += 30;

	float bw = 200, bh = 36;
	card(x, y, x + bw, y + bh);
	text_center(L"应用并重新校准", x, y + 2, bw, bh - 2, g_f_body, C_ACCENT);
	add_hit(x, y, x + bw, y + bh, A_APPLY_CAL, 0);
	g_content_h = y + bh + 20;
}

static void
draw_debug(float x, float y, float w)
{
	float ny = draw_section_card(x, y, w, "compositor", L"合成器", P_DEBUG);
	ny = draw_section_card(x, ny, w, "driver", L"驱动", P_DEBUG);
	ny = draw_section_card(x, ny, w, "debug", L"调试开关", P_DEBUG);
	g_content_h = ny;
}

static void
draw_display(float x, float y, float w)
{
	float ny = draw_section_card(x, y, w, "compositor", L"合成与呈现", P_DISPLAY);
	ny = draw_section_card(x, ny, w, "render", L"渲染与光学", P_DISPLAY);
	g_content_h = ny;
}

static void
draw_tracking(float x, float y, float w)
{
	float ny = draw_section_card(x, y, w, "driver", L"原点与坐标系", P_TRACKING);
	ny = draw_section_card(x, ny, w, "render", L"预测", P_TRACKING);
	ny = draw_section_card(x, ny, w, "play_area", L"地面", P_TRACKING);
	g_content_h = ny;
}

static void
draw_input(float x, float y, float w)
{
	float ny = draw_section_card(x, y, w, "input", L"手柄与射线", P_INPUT);
	float rx = x + w - 20.0f;

	/* 手柄模式：Touch / Generic，点击即生效（不用保存），只能在控制中心配置 */
	{
		float h = 46.0f + ROW_H + 34.0f;
		card(x, ny, x + w, ny + h);
		text(L"交互模式", x + 20, ny + 10, w - 40, 24, g_f_small, C_DIM);

		float ry = ny + 42.0f;
		text(L"手柄模式", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
		wchar_t buf[64];
		swprintf_s(buf, 64, L"\x2039  %ls  \x203A", g_ctrl_profile == 1 ? L"Generic" : L"Touch");
		text_center(buf, rx - 200.0f, ry, 200.0f, ROW_H, g_f_body, C_TEXT);
		add_hit(rx - 200.0f, ry, rx - 130.0f, ry + ROW_H, A_PROFILE, 0);
		add_hit(rx - 70.0f, ry, rx - 4.0f, ry + ROW_H, A_PROFILE, 0);

		text(L"Touch：Oculus Touch 档（SteamVR 游戏多数用它）；Generic：khr 通用手柄档。点击即生效，不用保存。",
		     x + 20, ry + ROW_H + 2.0f, w - 40, 24.0f, g_f_small, C_DIM);
		ny += h + 14.0f;
	}

	/* 按键映射：仅开发者选项打开时显示；点 ‹ › 循环目标，立即推给运行时 */
	if (dev_enabled()) {
		float h = 46.0f + HWRX_BTN_COUNT * ROW_H + 36.0f;
		card(x, ny, x + w, ny + h);
		text(L"按键映射（开发者选项）", x + 20, ny + 10, w - 160, 24, g_f_small, C_DIM);

		float bx1 = x + w - 20.0f, bx0 = bx1 - 92.0f, by0 = ny + 8.0f;
		g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by0, bx1, by0 + 22.0f), 11, 11), g_brush);
		text_center(L"恢复默认", bx0, by0, bx1 - bx0, 22.0f, g_f_small, C_TEXT);
		add_hit(bx0, by0, bx1, by0 + 22.0f, A_BTNMAP_RESET, 0);

		float ry = ny + 42.0f;
		for (int i = 0; i < HWRX_BTN_COUNT; i++) {
			text(PANEL_BTN_NAMES[i], x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
			int v = g_btn_map[i];
			if (v < 0 || v >= HWRX_BTN_TGT_COUNT) {
				v = 0;
			}
			wchar_t buf[64];
			swprintf_s(buf, 64, L"\x2039  %ls  \x203A", PANEL_BTN_TARGETS[v]);
			text_center(buf, rx - 200.0f, ry, 200.0f, ROW_H, g_f_body, C_TEXT);
			add_hit(rx - 200.0f, ry, rx - 130.0f, ry + ROW_H, A_BTNMAP_DEC, i);
			add_hit(rx - 70.0f, ry, rx - 4.0f, ry + ROW_H, A_BTNMAP_INC, i);
			ry += ROW_H;
		}
		text(L"点 ‹ 或 › 循环目标（无/扳机/握持/主键/副键/摇杆按下/菜单/系统/菜单+系统），立即生效，不用保存。",
		     x + 20, ry + 6.0f, w - 40, 24.0f, g_f_small, C_DIM);
		ny += h + 14.0f;
	}
	g_content_h = ny;
}

static void
draw_area(float x, float y, float w)
{
	float ny = draw_section_card(x, y, w, "play_area", L"边界", P_AREA);
	g_content_h = ny;
}

static void
draw_desktop(float x, float y, float w)
{
	/* Mode card first, then one card per mode's own settings. Inactive mode
	 * settings stay visible but dimmed and unclickable. The third mode
	 * (manual move-to-eyes) only exists while developer mode is on. */
	float ny = draw_section_card(x, y, w, "desktop", L"桌面模式（无应用时把桌面画进眼镜）", P_DPAGE_MODE);
	ny = draw_section_card(x, ny, w, "desktop", L"模式一：开机直接放在眼前", P_DPAGE_FRONT);
	ny = draw_section_card(x, ny, w, "desktop", L"模式二：固定在空间中某个位置", P_DPAGE_SPACE);
	ny = draw_section_card(x, ny, w, "desktop", L"桌面性能选项", P_DPAGE_PERF);
	ny = draw_section_card(x, ny, w, "desktop", L"桌面画面", P_DPAGE_SHARED);
	text(L"保存后 0.5 秒内生效，不用重启运行时；当前模式以外的设置会变暗并失效。",
	     x + 16, ny + 2, w - 32, 22, g_f_small, C_DIM);
	g_content_h = ny + 30;
}

static void
paint(HWND hwnd)
{
	ensure_target(hwnd);
	if (g_rt == NULL) {
		return;
	}

	RECT rc;
	GetClientRect(hwnd, &rc);
	g_win_w = (float)(rc.right - rc.left);
	g_win_h = (float)(rc.bottom - rc.top);

	/* A window can be resized by the shell without us seeing WM_SIZE in time;
	 * keep the surface in step with the client area or the right column gets
	 * clipped. */
	if (g_rt_size.width != (UINT32)g_win_w || g_rt_size.height != (UINT32)g_win_h) {
		if (g_win_w > 0 && g_win_h > 0) {
			g_rt->Resize(D2D1::SizeU((UINT32)g_win_w, (UINT32)g_win_h));
			g_rt_size = D2D1::SizeU((UINT32)g_win_w, (UINT32)g_win_h);
		}
	}

	g_rt->BeginDraw();
	g_rt->Clear(C_BG);
	g_nhits = 0;

	/* sidebar */
	fill(0, 0, SIDE_W, g_win_h, C_SIDE);

	text(L"HUAWEI XR", 24, 22, SIDE_W - 40, 30, g_f_title, C_TEXT);
	text(L"控制中心", 24, 52, SIDE_W - 40, 22, g_f_small, C_DIM);

	float ny = 96;
	for (int i = 0; i < P_COUNT; i++) {
		if (i == P_DEBUG && !dev_enabled()) {
			continue; /* 调试 page 只在开发者选项打开时出现 */
		}
		bool sel = (i == g_page);
		if (sel) {
			fill(12, ny, SIDE_W - 12, ny + 40, D2D1::ColorF(0.135f, 0.155f, 0.200f));
			fill(12, ny + 8, 15, ny + 32, C_ACCENT);
		}
		text(PAGE_NAMES[i], 28, ny + 4, SIDE_W - 48, 32, g_f_body, sel ? C_TEXT : C_DIM);
		add_hit(0, ny, SIDE_W, ny + 40, A_PAGE, i);
		ny += 44;
	}

	/* status bar is drawn last (see below), so cards cannot cover the toast */
	wchar_t st[200];
	swprintf_s(st, 200, L"%ls", g_status);

	/* content */
	float x = SIDE_W + 28;
	float w = g_win_w - SIDE_W - 56;
	float top = 24;
	text(PAGE_NAMES[g_page], x, top, w, 34, g_f_title, C_TEXT);

	/* Header actions: nothing to save, nothing to show. Once a row is edited
	 * they appear on the right, next to the page title. */
	if (g_dirty) {
		float bh = 28, by = top + 4;
		float rx = x + w;
		float bw1 = 68, bw2 = 68, bw3 = 148;
		float x1 = rx - bw1, x2 = x1 - 8 - bw2, x3 = x2 - 8 - bw3;

		g_brush->SetColor(C_ACCENT);
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x1, by, x1 + bw1, by + bh), 6, 6), g_brush);
		text_center(L"保存", x1, by + 2, bw1, bh - 2, g_f_small, D2D1::ColorF(0.06f, 0.07f, 0.09f));
		add_hit(x1, by, x1 + bw1, by + bh, A_SAVE, 0);

		card(x2, by, x2 + bw2, by + bh);
		text_center(L"撤销", x2, by + 2, bw2, bh - 2, g_f_small, C_TEXT);
		add_hit(x2, by, x2 + bw2, by + bh, A_REVERT, 0);

		card(x3, by, x3 + bw3, by + bh);
		text_center(L"保存并重启运行时", x3, by + 2, bw3, bh - 2, g_f_small, C_TEXT);
		add_hit(x3, by, x3 + bw3, by + bh, A_SAVE_RESTART, 0);
	}
	top += 40;

	float y = top - g_scroll;

	if (g_page == P_HOME) {
		draw_home(x, y, w);
	} else if (g_page == P_DISPLAY) {
		draw_display(x, y, w);
	} else if (g_page == P_TRACKING) {
		draw_tracking(x, y, w);
	} else if (g_page == P_INPUT) {
		draw_input(x, y, w);
	} else if (g_page == P_AREA) {
		draw_area(x, y, w);
	} else if (g_page == P_DESKTOP) {
		draw_desktop(x, y, w);
	} else if (g_page == P_CALIB) {
		draw_calib(x, y, w);
	} else if (g_page == P_DEBUG) {
		draw_debug(x, y, w);
	}

	/* scroll indicator: a thin track on the right edge, drawn only when the
	 * page actually overflows the viewport. */
	/* The content viewport ends where the 34 px footer starts (plus a little
	 * breathing room); using a wrong height here leaves the bottom of long
	 * pages - e.g. the home runtime buttons - unreachable. */
	float view_h = g_win_h - 132.0f;
	float limit = g_content_h - view_h;
	if (limit > 1.0f) {
		float track_t = 24.0f;
		float track_b = g_win_h - 34.0f;
		float track_h = track_b - track_t;
		float thumb_h = track_h * (view_h / g_content_h);
		if (thumb_h < 36.0f) {
			thumb_h = 36.0f;
		}
		float thumb_t = track_t + (g_scroll / limit) * (track_h - thumb_h);
		float sx = g_win_w - 9.0f;
		fill(sx, track_t, sx + 3, track_b, C_CARD);
		fill(sx - 1, thumb_t, sx + 4, thumb_t + thumb_h, C_ACCENT);
	}

	/* tooltip last so it sits on top of everything */
	if (g_tip >= 0) {
		const wchar_t *body = desc_of(g_tip);
		if (body != NULL) {
			wchar_t title[160];
			widen(SETTINGS[g_tip].label, title, 160);

			float tw = 360.0f, pad = 12.0f;
			float tx = g_tip_x + 16.0f, ty = g_tip_y + 20.0f;
			float th = 118.0f;
			if (tx + tw > g_win_w - 12.0f) {
				tx = g_win_w - 12.0f - tw;
			}
			if (ty + th > g_win_h - 44.0f) {
				ty = g_tip_y - th - 12.0f;
			}
			if (tx < SIDE_W + 8.0f) {
				tx = SIDE_W + 8.0f;
			}
			if (ty < 8.0f) {
				ty = 8.0f;
			}

			g_brush->SetColor(D2D1::ColorF(0.10f, 0.11f, 0.14f, 0.98f));
			g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 8, 8), g_brush);
			g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.27f));
			g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 8, 8), g_brush, 1.0f);

			text(title, tx + pad, ty + 8, tw - pad * 2, 24, g_f_body, C_TEXT);
			text(body, tx + pad, ty + 32, tw - pad * 2, 56, g_f_small, D2D1::ColorF(0.78f, 0.80f, 0.84f));
			const wchar_t *foot = g_hover >= 0 && SETTINGS[g_hover].page == P_DESKTOP
				? L"保存后桌面窗口 0.5 秒内更新，不用重启运行时。"
				: L"保存写入 hwrx.config.json；运行时重启后生效。校准页的“应用”是即时生效的。";
			text(foot, tx + pad, ty + th - 26, tw - pad * 2, 22, g_f_small, C_DIM);
		}
	}

	/* status bar: last draw so the toast text is never buried under cards */
	fill(SIDE_W, g_win_h - 34, g_win_w, g_win_h, D2D1::ColorF(0.075f, 0.082f, 0.100f, 0.98f));
	text(st, SIDE_W + 16, g_win_h - 34, g_win_w - SIDE_W - 460, 34, g_f_small,
	     g_status[0] != 0 ? C_TEXT : C_DIM);
	if (g_dirty) {
		text(L"\x25CF  有未保存的修改", g_win_w - 420, g_win_h - 34, 220, 34, g_f_small, C_WARN);
	}
	if (g_dev.present) {
		text(L"设备已连接", g_win_w - 220, g_win_h - 34, 200, 34, g_f_small, C_GOOD);
	} else {
		text(L"设备未连接", g_win_w - 220, g_win_h - 34, 200, 34, g_f_small, C_WARN);
	}

	g_rt->EndDraw();
}

/* ------------------------------------------------------------------ */
/* Interaction                                                         */
/* ------------------------------------------------------------------ */

static int
hit_test(float px, float py)
{
	for (int i = g_nhits - 1; i >= 0; i--) {
		const D2D1_RECT_F *r = &g_hits[i].r;
		if (px >= r->left && px <= r->right && py >= r->top && py <= r->bottom) {
			return i;
		}
	}
	return -1;
}

/* Every edit lands here first: it marks the value dirty and leaves a trace so
 * that "what did I just change" is answerable after the fact. */
static void
mark_edited(int idx)
{
	g_dirty = true;
	FILE *f = fopen(g_edit_log, "a");
	if (f != NULL) {
		fprintf(f, "%s.%s = %s (was %s)\n", SETTINGS[idx].section, SETTINGS[idx].key, g_val[idx],
		        g_orig[idx]);
		fclose(f);
	}
}

static void
apply_action(int act, int idx)
{
	const struct setting *s = &SETTINGS[idx];

	switch (act) {
	case A_PAGE:
		g_page = idx;
		g_scroll = 0;
		break;

	case A_ROW: {
		if (s->kind == K_BOOL) {
			bool now = !val_bool(idx);
			snprintf(g_val[idx], sizeof(g_val[idx]), "%s", now ? "true" : "false");
			mark_edited(idx);
			/* 自由模式 and 视角锁定 both decide where the screen hangs: one
			 * pins it in the room, the other pins it to your face, so turning
			 * one on turns the other off. */
			if (now && strcmp(s->key, "free") == 0) {
				int li = set_index("desktop", "lock_view");
				if (li >= 0) {
					snprintf(g_val[li], sizeof(g_val[li]), "false");
					mark_edited(li);
				}
			} else if (now && strcmp(s->key, "lock_view") == 0) {
				int fi = set_index("desktop", "free");
				if (fi >= 0) {
					snprintf(g_val[fi], sizeof(g_val[fi]), "false");
					mark_edited(fi);
				}
			}
			if (strcmp(s->section, "developer") == 0 && !now && g_page == P_DEBUG) {
				g_page = P_HOME; /* 调试页随开发者选项关闭而隐藏 */
			}
		}
		break;
	}

	case A_DEF: {
		/* 恢复默认 = the vendor page's defaults: brightness/远近/高度 50,
		 * 曲率 0, 渲染优化开, 视角锁定关, 多屏关, plus our shipped follow
		 * tuning and the rotation pair verified on this unit. */
		static const struct {
			const char *key;
			const char *val;
		} def[] = {
		    {"brightness", "50"},     {"distance_pct", "50"},  {"height_pct", "50"},
		    {"curvature_deg", "0"},   {"render_opt", "true"},  {"distort", "true"},      {"enlarge", "1.60"},      {"ss", "2.5"},  {"lock_view", "false"},
		    {"multiscreen", "false"}, {"distance_m", "1.30"},  {"width_m", "1.80"},
		    {"opacity", "1.00"},      {"follow", "true"},      {"free", "true"},      {"deadzone_deg", "6"},
		    {"hold_deg", "2"},        {"tau_s", "1.00"},       {"max_speed_deg", "100"},
		    {"pitch_follow", "0.60"}, {"pixel1to1", "false"},
		    {"rot_left", "\"90 逆\""}, {"rot_right", "\"90 顺\""},
		};
		size_t k;
		for (k = 0; k < sizeof(def) / sizeof(def[0]); k++) {
			int i = set_index("desktop", def[k].key);
			if (i >= 0) {
				snprintf(g_val[i], sizeof(g_val[i]), "%s", def[k].val);
				mark_edited(i);
			}
		}
		break;
	}

	case A_DEC:
	case A_INC: {
		if (setting_disabled(idx)) {
			break;
		}
		int dir = (act == A_INC) ? 1 : -1;
		if (s->kind == K_ENUM) {
			char cur[32];
			val_unquote(idx, cur, sizeof(cur));
			char opts[128];
			snprintf(opts, sizeof(opts), "%s", setting_opts(s));
			char list[8][24];
			int n = 0;
			char *tok = strtok(opts, "|");
			while (tok != NULL && n < 8) {
				snprintf(list[n], sizeof(list[n]), "%s", tok);
				n++;
				tok = strtok(NULL, "|");
			}
			int cur_i = 0;
			for (int i = 0; i < n; i++) {
				if (strcmp(list[i], cur) == 0) {
					cur_i = i;
				}
			}
			cur_i = (cur_i + dir + n) % n;
			snprintf(g_val[idx], sizeof(g_val[idx]), "\"%s\"", list[cur_i]);
		} else if (s->kind == K_NUM_NULL && is_null(g_val[idx])) {
			set_num(idx, s->min);
		} else {
			float v = val_num(idx) + (float)dir * s->step;
			if (!(v >= s->min)) {
				if (s->kind == K_NUM_NULL) {
					snprintf(g_val[idx], sizeof(g_val[idx]), "null");
					mark_edited(idx);
					break;
				}
				v = s->min;
			}
			if (v > s->max) {
				v = s->max;
			}
			set_num(idx, v);
		}
		mark_edited(idx);
		if (strcmp(s->section, "desktop") == 0 && strcmp(s->key, "mode") == 0) {
			int nm = desktop_mode_index();
			if (nm != 0) {
				int li = set_index("desktop", "lock_view");
				if (li >= 0 && val_bool(li)) {
					snprintf(g_val[li], sizeof(g_val[li]), "false");
					mark_edited(li);
				}
			}
			if (nm != 1) {
				int pi = set_index("desktop", "pixel1to1");
				if (pi >= 0 && val_bool(pi)) {
					snprintf(g_val[pi], sizeof(g_val[pi]), "false");
					mark_edited(pi);
				}
			}
		}
		break;
	}

	case A_SAVE:
		save_all();
		break;

	case A_REVERT:
		config_load();
		g_dirty = false;
		say(L"已放弃未保存的修改");
		break;

	case A_SAVE_RESTART:
		save_all();
		runtime_start();
		say(L"已保存，正在重启运行时");
		break;

	case A_MODE:
		/* The button always carries the name of where you are going. Going back
		 * to the assistant also closes this window once the hand-over is done,
		 * so the runtime side never leaves a second, stale switch behind - the
		 * assistant page keeps the only "OpenXR" the user should ever see. */
		if (g_svc_running) {
			say(L"正在切回官方助手：先停掉我们的运行时，再拉起助手…");
			close_after_handover();
			break;
		}
		if (assistant_running()) {
			say(L"正在切到我们的运行时：先关掉官方助手，再启动运行时…");
		} else {
			say(L"正在启动我们的运行时…");
		}
		switch_mode();
		break;

	case A_START:
		if (assistant_running()) {
			say(L"官方助手正在运行，先关掉它再启动运行时（两者抢同一台眼镜）");
			break;
		}
		runtime_start();
		say(L"正在启动运行时…");
		break;

	case A_STOP:
		runtime_stop();
		say(L"已停止运行时");
		break;

	case A_ASSIST:
		assistant_launch();
		say(L"已停掉我们的运行时，正在拉起官方助手…");
		break;

	case A_RECENTER:
		g_recenter_stamp = GetTickCount64();
		desktop_state_write();
		say(L"已让桌面画面重新居中（眼镜里立刻生效）");
		break;

	case A_LIGHT:
		panel_light();
		say(L"正在点亮眼镜，最多 60 秒；没亮就拔插一次 USB-C");
		break;

	case A_APPLY_FACTORY: {
		int i = 0;
		for (i = 0; i < NSET; i++) {
			if (strcmp(SETTINGS[i].key, "ipd_mm") == 0) {
				set_num(i, 64.0f);
			} else if (strcmp(SETTINGS[i].key, "dist_gain") == 0) {
				set_num(i, 1.0f);
			} else if (strcmp(SETTINGS[i].key, "distortion_off") == 0) {
				snprintf(g_val[i], sizeof(g_val[i]), "false");
			}
		}
		g_dirty = true;
		say(L"已填入出厂值，保存后才生效");
		break;
	}

	case A_APPLY_CAL:
		calib_apply();
		say(L"已写入身高、坐姿身高与地面偏移，运行时将重新取参考");
		break;

	case A_APPLY_CAL + 100: /* standing height -1 */
		g_height_cm -= 1.0f;
		if (g_height_cm < 140) {
			g_height_cm = 140;
		}
		break;
	case A_APPLY_CAL + 101: /* standing height +1 */
		g_height_cm += 1.0f;
		if (g_height_cm > 210) {
			g_height_cm = 210;
		}
		break;
	case A_APPLY_CAL + 102: /* offset -1 cm */
		g_floor_off -= 0.01f;
		if (g_floor_off < -0.15f) {
			g_floor_off = -0.15f;
		}
		break;
	case A_APPLY_CAL + 103: /* offset +1 cm */
		g_floor_off += 0.01f;
		if (g_floor_off > 0.15f) {
			g_floor_off = 0.15f;
		}
		break;
	case A_APPLY_CAL + 104: /* seated height -1 */
		g_seated_cm -= 1.0f;
		if (g_seated_cm < 90) {
			g_seated_cm = 90;
		}
		break;
	case A_APPLY_CAL + 105: /* seated height +1 */
		g_seated_cm += 1.0f;
		if (g_seated_cm > 190) {
			g_seated_cm = 190;
		}
		break;
	case A_APPLY_CAL + 110: /* standing mode: immediate, no recal */
		g_seated_mode = 0;
		calib_save(0);
		say(L"已切换为站立模式：只改变身高，地面不变");
		break;
	case A_APPLY_CAL + 111: /* seated mode: immediate, no recal */
		g_seated_mode = 1;
		calib_save(0);
		say(L"已切换为坐姿模式：只改变身高，地面不变");
		break;

	case A_PROFILE: {
		g_ctrl_profile = g_ctrl_profile == 1 ? 0 : 1;
		ctrl_panel_persist_profile();
		bool live = ctrl_panel_send(HWRX_CMD_SET_PROFILE, g_ctrl_profile == 1 ? 1.0f : 0.0f, 0, 0);
		if (live) {
			say(g_ctrl_profile == 1 ? L"手柄模式已切到 Generic，运行时已生效" : L"手柄模式已切到 Touch，运行时已生效");
		} else {
			say(g_ctrl_profile == 1 ? L"手柄模式已设为 Generic（运行时未启动，下次启动生效）"
			                        : L"手柄模式已设为 Touch（运行时未启动，下次启动生效）");
		}
		break;
	}

	case A_BTNMAP_DEC:
	case A_BTNMAP_INC: {
		int bi = idx;
		if (bi < 0 || bi >= HWRX_BTN_COUNT) {
			break;
		}
		int cur = g_btn_map[bi];
		if (cur < 0 || cur >= HWRX_BTN_TGT_COUNT) {
			cur = 0;
		}
		int np = (act == A_BTNMAP_DEC) ? (cur + HWRX_BTN_TGT_COUNT - 1) % HWRX_BTN_TGT_COUNT
		                               : (cur + 1) % HWRX_BTN_TGT_COUNT;
		g_btn_map[bi] = np;
		ctrl_panel_persist_btnmap();
		bool live = ctrl_panel_send(HWRX_CMD_SET_BUTTON, 0.0f, bi, np);
		say(live ? L"按键映射已保存并立即生效" : L"按键映射已保存（运行时未启动，下次启动生效）");
		break;
	}

	case A_BTNMAP_RESET:
		memcpy(g_btn_map, k_panel_btn_map_default, sizeof(g_btn_map));
		ctrl_panel_persist_btnmap();
		ctrl_panel_send(HWRX_CMD_SET_BUTTON, 0.0f, -1, 0);
		say(L"按键映射已恢复默认");
		break;

	default:
		break;
	}
}

static LRESULT CALLBACK
wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_CREATE:
		SetTimer(hwnd, 1, 500, NULL);
		return 0;

	case WM_SIZE:
		if (g_rt != NULL) {
			g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
			g_rt_size = D2D1::SizeU(LOWORD(lp), HIWORD(lp));
		}
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;

	case WM_TIMER:
		runtime_refresh();
		ctrl_panel_load();
		if (GetTickCount() - g_last_dev_probe > 2000) {
			g_last_dev_probe = GetTickCount();
			probe_devices();
			profile_apply_if_new();
		}
		if (g_status_until != 0 && GetTickCount() > g_status_until) {
			g_status_until = 0;
			wcsncpy_s(g_status, 160, L"就绪", _TRUNCATE);
		}
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;

	case WM_MOUSEMOVE: {
		float x = (float)GET_X_LPARAM(lp);
		float y = (float)GET_Y_LPARAM(lp);
		int h = hit_test(x, y);
		int row = -1;
		if (h >= 0) {
			int a = g_hits[h].act;
			if (a == A_NONE || a == A_ROW || a == A_DEC || a == A_INC) {
				row = g_hits[h].arg;
			}
		}
		bool repaint = false;
		if (row >= 0) {
			if (g_hover != row) {
				g_hover = row;
				repaint = true;
			}
			/* Follow the pointer, but keep the tooltip on this row. */
			g_tip = row;
			g_tip_x = x;
			g_tip_y = y;
			repaint = true;
		} else {
			if (g_hover != -1) {
				g_hover = -1;
				repaint = true;
			}
			if (g_tip != -1) {
				g_tip = -1;
				repaint = true;
			}
		}
		if (repaint) {
			InvalidateRect(hwnd, NULL, FALSE);
		}
		TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, hwnd, 0};
		TrackMouseEvent(&tme);
		return 0;
	}

	case WM_MOUSELEAVE:
		g_hover = -1;
		g_tip = -1;
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;

	case WM_CLOSE:
		if (g_dirty) {
			int r = MessageBoxW(hwnd, L"有未保存的修改。\n\n是：保存并退出\n否：放弃修改并退出",
			                    L"HUAWEI XR 控制中心", MB_YESNO | MB_ICONQUESTION);
			if (r == IDYES) {
				save_all();
			}
		}
		/* Closing this window is the same act as pressing OpenVR: our runtime
		 * goes down and the official assistant comes back, so the two ways out
		 * of our UI can never leave the glasses in a half state. The window is
		 * hidden first and only destroyed once the hand-over has actually
		 * finished, so the user never watches a dead frame while services die. */
		if (g_svc_running) {
			close_after_handover();
			return 0;
		}
		DestroyWindow(hwnd);
		return 0;

	case WM_LBUTTONDOWN: {
		float x = (float)GET_X_LPARAM(lp);
		float y = (float)GET_Y_LPARAM(lp);
		int h = hit_test(x, y);
		if (h >= 0) {
			apply_action(g_hits[h].act, g_hits[h].arg);
			InvalidateRect(hwnd, NULL, FALSE);
		}
		return 0;
	}

	case WM_MOUSEWHEEL: {
		int delta = GET_WHEEL_DELTA_WPARAM(wp);
		g_scroll -= (float)delta / 2.0f;
		float limit = g_content_h - (g_win_h - 132.0f);
		if (limit < 0) {
			limit = 0;
		}
		if (g_scroll > limit) {
			g_scroll = limit;
		}
		if (g_scroll < 0) {
			g_scroll = 0;
		}
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	}

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT: {
		PAINTSTRUCT ps;
		BeginPaint(hwnd, &ps);
		paint(hwnd);
		EndPaint(hwnd, &ps);
		return 0;
	}

	case WM_DESTROY:
		KillTimer(hwnd, 1);
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI
wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
	(void)prev;
	(void)cmd;

	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	resolve_layout();
	create_resources();
	ensure_desktop_section();
	ensure_desktop_keys();
	ensure_developer_section();
	config_load();
	ctrl_panel_load();
	desktop_state_write();
	calib_load();
	probe_devices();
	profile_apply_if_new();
	desktop_state_write();
	runtime_refresh();

	WNDCLASSEXW wc = {0};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = wnd_proc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	wc.hbrBackground = NULL;
	wc.lpszClassName = WND_CLASS;
	RegisterClassExW(&wc);

	/* One control centre at a time: a second launch just brings the first one
	 * forward, so two instances can never fight over the same config file. */
	HANDLE once = CreateMutexW(NULL, FALSE, L"Local\\HuaweiXR_Panel");
	if (once != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
		HWND prev = FindWindowW(WND_CLASS, NULL);
		if (prev != NULL) {
			ShowWindow(prev, SW_RESTORE);
			SetForegroundWindow(prev);
		}
		return 0;
	}

	HWND hwnd = CreateWindowExW(0, WND_CLASS, WND_TITLE, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1180, 780,
	                            NULL, NULL, inst, NULL);
	if (hwnd == NULL) {
		return 1;
	}
	g_main = hwnd;
	/* Keep the window inside the work area on small screens. */
	RECT work;
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	int ww = work.right - work.left - 80;
	int wh = work.bottom - work.top - 60;
	if (ww > 1180) {
		ww = 1180;
	}
	/* 800 was too short for the "首页" page: the runtime card ends with the
	 * OpenVR switch and it was being clipped off the bottom, so the only way out
	 * of runtime mode was invisible. Let the window use the work area height. */
	if (wh > 940) {
		wh = 940;
	}
	SetWindowPos(hwnd, NULL, work.left + (work.right - work.left - ww) / 2, work.top + (work.bottom - work.top - wh) / 2,
	             ww, wh, SWP_NOZORDER);
	ShowWindow(hwnd, show);

	MSG msg;
	while (GetMessageW(&msg, NULL, 0, 0) > 0) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	CoUninitialize();
	return 0;
}
