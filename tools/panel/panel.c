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
#include <commdlg.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <wchar.h>

/* Controller profile / button map contract shared with the runtime
 * (Local\HuaweiXR_Ctrl). Pure POD header, no runtime deps. */
#include "../../monado/src/xrt/auxiliary/util/hwrx_ctrl_shm.h"
#include "../../monado/src/xrt/auxiliary/util/hwrx_ext_shm.h"
#include "../layer/hwrx_layer.h"
#include "../common/hwrx_launcher.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "ole32.lib")

#define WND_CLASS L"HWRX_PANEL"
#define WND_TITLE L"HUAWEI XR  \x63A7\x5236\x4E2D\x5FC3" /* control centre */
#define HWRX_HOTKEY_EMERGENCY 0x4852 /* Ctrl+Alt+Shift+Q：应急停止运行时并关闭控制中心 */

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
static wchar_t g_selfcheck_exe[600];
static wchar_t g_root_w[600];
static wchar_t g_reset_ps1[600];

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

	wcscpy_s(g_root_w, _countof(g_root_w), root);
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

	/* Display probe used after runtime start and by the startup status. */
	if (!p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\hwrx-display-reset.ps1", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\packaging\\hwrx-display-reset.ps1", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\switch\\hwrx-display-reset.ps1", root), tmp))) {
		tmp[0] = 0;
	}
	wcscpy_s(g_reset_ps1, _countof(g_reset_ps1), tmp);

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

	/* Same three places as the switcher: next to the panel, tools\selfcheck in
	 * the dev tree, tools in the package. */
	if (!p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx-selfcheck.exe", self), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\selfcheck\\hwrx-selfcheck.exe", root), tmp)) &&
	    !p_exists((swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\hwrx-selfcheck.exe", root), tmp))) {
		tmp[0] = 0;
	}
	wcscpy_s(g_selfcheck_exe, _countof(g_selfcheck_exe), tmp);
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
	P_LAUNCHER,
	P_DISPLAY,
	P_TRACKING,
	P_INPUT,
	P_AREA,
	P_DESKTOP,
	P_PREVIEW,
	P_LAYERS,
	P_CALIB,
	P_BLOCKLIST,
	P_DEBUG,
	P_COUNT,
	/* Desktop sub-cards: not tabs, only used to split the desktop page by mode. */
	P_DPAGE_MODE = 20,
	P_DPAGE_FRONT,
	P_DPAGE_SPACE,
	P_DPAGE_SHARED,
	P_DPAGE_DEV, /* 开发者选项（仅开发者模式显示）：合成器输出窗口任务栏开关 */
};

static const wchar_t *PAGE_NAMES[P_COUNT] = {
        L"\x9996\x9875",                 /* home */
        L"启动器",                       /* launcher */
        L"\x663E\x793A",                 /* display */
        L"\x8DDF\x8E2A",                 /* tracking */
        L"\x8F93\x5165",                 /* input */
        L"\x5B89\x5168\x533A",           /* play area */
        L"\x684C\x9762",                 /* desktop */
        L"预览窗",                       /* preview */
        L"层管理",                       /* OpenXR API layers */
        L"\x6821\x51C6",                 /* calibration */
        L"拦截名单",                     /* runtime takeover block list */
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
        {"compositor.present_mode", L"画面呈现模式，决定画面何时送到眼镜（全局生效，呼出菜单不再提供垂直同步开关）。垂直同步（防撕裂）：与眼镜刷新节奏同步，最稳定、画面不撕裂，默认选项；低延迟（不撕裂）：多缓冲降低等待、画面不撕裂，但卡顿时可能跳帧；最低延迟（允许撕裂）：直接提交不等刷新，延迟最低，但快速运动可能出现画面撕裂。设备不支持所选模式时运行时会自动回退到垂直同步并在日志提示；切换时重建画面缓冲，当前会话立即生效。"},
        {"compositor.output_mode", L"画面输出方式。直连（无边框全屏）：画面以无边框全屏直接送往眼镜，延迟低、稳定，桌面不可见，推荐默认；扩展（窗口合成）：通过桌面窗口合成显示，桌面可见、兼容性更好；独占全屏（实验，仅开发者模式可选）：向显卡申请真正的独占全屏，同时自动抑制桌面预览窗并强制保持运行时在前台（抑制预览与保持前台是这一档的固定组合，不可单独关闭）；选中后预览页全部设置不可用。实机测试中真独占仍会因游戏窗口抢占前台而丢失独占状态（保持前台可把帧率恢复到约 89），仅用于调试对比，不建议日常使用。切换后需要重启运行时。"},
        {"compositor.refresh_hz", L"眼镜画面刷新率。自动（跟随屏幕）：不主动改 Windows 显示器模式，由运行时读取眼镜当前刷新率并同步帧节奏；90 赫兹：3200×1600 原生刷新率，动态画面最流畅，默认推荐；70 赫兹：降低刷新率与显卡负载，适合省电或低负载场景，但快速转头时画面更新没那么顺。切换后运行时会重设眼镜显示器刷新率并把合成器帧间隔同步到实际刷新率，需要重启运行时生效；如果当前显示器不支持所选刷新率，会自动保持原刷新率并在日志提示；运行时退出后会恢复切换前的 Windows 显示模式。"},
        {"compositor.display_output", L"运行时不再自动识别显卡和显示输出，默认未选择。请在列表中手动选择实际连接眼镜的显卡与输出口；列表只对最可能的候选做标注，不会替你做选择。未选择或保存的选择当前不可用时，运行时不会启动，也不会自动改用其他显示器；选择保存后下次启动直接使用这个输出。"},
        {"compositor.allow_non_huawei_output", L"仅开发者选项显示。默认关闭：选择非华为显示器（标识不含 HWV0003 / HUAWEIAV03 / VR Glass，且分辨率不是 3200x1600）时，运行时强制用普通窗口输出，避免双眼画面盖住桌面。打开后，非华为显示器也按正常 VR 输出方式（无边框全屏/置顶等）输出。保存并重启运行时生效。"},
        {"compositor.compat_mode", L"仅开发者选项显示，默认关闭。模拟器兼容：①部分模拟器/兼容层会把投影层提交矩形报得比交换链大（如 1536×1600 的交换链提交 1600×1600），严格校验会返回 XR_ERROR_SWAPCHAIN_RECT_INVALID 并导致游戏黑屏；开启后只裁剪投影层的越界矩形。②开启后把 predictedDisplayPeriod 按实际下一帧间隔回报，避免 Venture 模拟器游戏慢动作（关闭时固定回报物理刷新周期，符合 PC/SteamVR 习惯，OFXR 等层可正常工作）。普通 PC VR（含配合 OFXR）请保持关闭；保存并重启运行时生效。"},
        {"compositor.scale_percent", L"合成器输出分辨率的百分比，降低可省显卡开销，但画面会变软。仅开发者选项可见。超过 100% 时像素数量按平方增加：显卡性能不足会掉帧，运行时重复显示上一帧并继续更新头显姿态，运动中会出现拖影、重影，建议保持 100%。"},
        {"compositor.preferred_image_count", L"交换链图像数量（1–4），就是输出端同时准备几块画面缓冲；3 张为通用默认（三重缓冲），实测画面稳定、资源占用比 4 张低。仅开发者选项可见。"},
        {"compositor.use_display_timing", L"用面板的真实刷新时序安排送帧，关掉则按估算时间。"},
        {"compositor.compute", L"用计算着色器做畸变校正，省采样器但更占用显卡计算队列。"},
        {"compositor.null_compositor", L"只跑空合成器，不出图，用于排查驱动链路。"},
        {"compositor.window_taskbar", L"合成器输出窗口（把画面送到眼镜的那块窗口）是否在任务栏显示图标。默认关：按工具窗口创建，不占任务栏也不进 Alt+Tab，任务栏只留「控制中心」；打开则恢复任务栏条目。只在开发者选项打开时显示，保存后重启运行时生效。"},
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
        {"driver.disable", L"停用本驱动，用于排查是不是我们挡住了官方链路。"},
        {"driver.origin_from_vendor", L"以头显为原点（用户选定的方案）：地面由头高减眼高反推。"},
        {"driver.vendor_frame", L"直接使用厂商坐标系，不做额外轴变换。"},
	{"render.pose_honest_ts", L"（1225改进3·D1，开发者选项专用）诚实时间戳：posehost 只有在厂商位姿数值真的变化时才推进采样时间戳，取轮询窗中点；重复的同值样本沿用旧时间戳。默认关（与旧行为一致）。打开后请配合「放宽外推上限」一起看，否则外推仍会被 1 帧上限卡住。保存并重启运行时生效。"},
	{"render.pose_lead_relax", L"（1225改进3·D2，开发者选项专用）把每帧位姿外推的时长上限从 1 个刷新周期（90 赫兹时约 11.1 毫秒）放宽到 1.5 个（约 16.7 毫秒），让偏旧的诚实时间戳样本也能补齐。默认关；快速转头若见过冲就关回去。保存并重启运行时生效。"},
        {"play_area.eye", L"合成器认定的眼高，米。地面 = 眼高取负。"},
        {"input.stick_deadzone_center", L"摇杆中心死区半径，低于此值视为不动；自动表示用驱动默认。"},
        {"input.stick_deadzone_outer", L"摇杆外圈死区，超过此值直接算满量程；自动表示用驱动默认。"},
        {"input.trigger_threshold", L"扳机有效档位（0~4）：扳机原始档位达到该档及以上时，二值扳机才算按下。默认 2 与旧行为一致；0 最灵敏（始终有效），4 要压到底才有效。保存后重启运行时生效。"},
        {"cf20.enabled", L"启用 CF20 蓝牙手柄（3DoF 固定位置）。只在纯 3DoF（未接 6DoF 套件）时作为兜底，套件优先。保存后重启运行时生效。默认关。"},
        {"cf20.profile", L"设备档案序号：对应 tools\\fusion\\profiles 目录下按文件名排序的 JSON 档案，0=cf20-default.json。决定按键映射、轴向、IMU 轴向和左右手角色；保存后立即切换，不用重启运行时。"},
        {"cf20.offset_right_m", L"CF20 手柄相对头显的右偏移，米。默认 0.16（右手）。保存后立即生效，不用重启运行时。"},
        {"cf20.offset_up_m", L"CF20 手柄相对头显的上下偏移，米，上正下负。默认 -0.15（下方 15 cm）。保存后立即生效。"},
        {"cf20.offset_forward_m", L"CF20 手柄相对头显的前偏移，米，默认 0.35（前方 35 cm）。沿头显水平朝向前推，不含俯仰。保存后立即生效。"},
        {"cf20.deadzone", L"CF20 触摸板中心死区（径向 0~0.5），默认 0.15。保存后立即生效。"},
        {"play_area.radius", L"圆柱安全区半径，米，0 表示按矩形宽深自动取。圆柱只作可视围栏：上报给应用的舞台边界永远是矩形，半径模式下发的是内接正方形（边长 = 1.414 × 半径）。"},
        {"play_area.warn", L"警告带宽度，米。离边界小于这个距离就亮围栏。"},
        {"play_area.width", L"矩形安全区宽，米，半径不为 0 时忽略。"},
        {"play_area.depth", L"矩形安全区深，米，半径不为 0 时忽略。"},
        {"play_area.center_x", L"安全区中心在 X 方向的偏移，米，0 表示跟随原点。"},
        {"play_area.center_z", L"安全区中心在 Z 方向的偏移，米，0 表示跟随原点。"},
        {"compositor.log", L"合成器日志级别。信息：记录启动和主要事件（默认）；警告：只记录警告和错误；错误：只记录严重错误；调试：记录逐帧细节，排查问题时使用。"},
        {"desktop.enabled", L"没有 VR 应用在跑时，把 Windows 桌面画到眼前一块屏幕上，用的是眼镜那块屏做扩展显示器。"},
        {"desktop.auto", L"开着：只在没有 VR 应用运行时显示桌面，应用启动后自动隐藏；关掉：无论是否有 VR 应用都保持显示，覆盖在应用画面前。"},
        {"desktop.distance_pct", L"屏幕远近，50 对应 1.5 m，往右更远（最远 2.4 m），往左更近（最近 0.6 m）。"},
        {"desktop.height_pct", L"屏幕高度，50 正对眼睛，往上是把屏幕抬起来，往下压到视线下方。"},
        {"desktop.distance_m", L"屏幕离眼睛多远，米。近一点字大、视野压迫，远一点像看电视。"},
        {"desktop.width_m", L"屏幕大小（屏幕宽度，米）：和距离一起决定它在视野里占多大。观影模式与固定在空间模式都可调。"},
        {"desktop.curvature_deg", L"屏幕弯曲角度：仅“放在眼前”模式可调；其他模式固定为平面且不可选。0 是平面，越大越像影院环幕；调整曲率时屏幕中心位置不变。"},
        {"desktop.follow_center", L"跟随中心（仅“固定在空间”且连接 6DoF 套件时可用）：屏幕中心固定在空间中不动，但屏面始终转向头显，像一块广告牌。你可以围着屏幕转圈，始终看到正对且完整的桌面。3DoF 下自动关闭且不可选。"},
        {"desktop.opacity", L"屏幕不透明度，1 为完全不透明；调低可以透出真实环境（类似透视）。"},
        {"driver.log", L"驱动日志级别。信息：记录启动和主要事件（默认）；警告：只记录警告和错误；错误：只记录严重错误；调试：记录位姿与畸变的逐帧细节，排查问题时使用。"},
        {"driver.seated_app_mode", L"座位型应用兼容。自动识别（默认）：当应用没有请求地面或舞台空间、只有本地或视图空间时，或者进程是欧卡、美卡时，按座位型把参考原点放在眼睛高度（应用看到的头高约为零，不叠加站姿眼高和地面平移）；始终座位型：所有应用都按座位型处理；关闭：不启用这项兼容。控制中心里的站姿、坐姿手动档继续保留。"},
        {"debug.csv", L"把采样数据写成 CSV，分析抖动时用。"},
        {"debug.debug_gui", L"打开调试界面。"},
        {"debug.print_options", L"启动时打印构建选项与运行时选项。"},
        {"debug.debug_entrypoints", L"打印进程间通信（IPC）入口调用，排查卡在哪个调用上。"},
        {"developer.enabled", L"开发者选项：打开后显示纯调试项（原点偏移、渲染缩放、图像缓冲数、独占全屏（实验：抑制预览+强制保持前台）、日志/调试开关等）、「调试」页和输入页的按键映射；所有仅开发者可见的设置名称前都会加【开发者】标记。保存后生效。这是开发者模式的唯一开关（头显呼出菜单里不再单独设置）。"},
};

static const wchar_t *
desc_of(int idx);


static const struct setting SETTINGS[] = {
        /* display */
        /* compositor.present_mode 的配置文件值仍保留 fifo/mailbox/immediate 供运行时使用，
         * 菜单界面通过 enum_display_label() 显示为中文。 */
        S("compositor", "present_mode", "呈现模式", K_ENUM, "fifo|mailbox|immediate", 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "output_mode", "画面输出方式", K_ENUM, "direct|extended", 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "refresh_hz", "刷新率", K_ENUM, "auto|70|90", 0, 0, 0, 0, P_DISPLAY),
        /* 显示输出选择由 P_DISPLAY 页的自定义列表卡绘制（不走通用枚举行）；
         * 仍作为设置项保存在配置里，初始为空，必须由用户显式选择。 */
        S("compositor", "display_output", "显示输出", K_ENUM, NULL, 0, 0, 0, 0, P_DISPLAY),
        /* 仅开发者模式：允许非华为显示器也按正常 VR 输出方式输出；由显示输出卡片下方自定义行绘制。 */
        S("compositor", "allow_non_huawei_output", "非华为设备也正常输出（强制退出运行时 Ctrl+Alt+Shift+Q）", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        /* 仅开发者模式：启动器页的兼容开关；裁剪越界的投影层矩形，默认关闭。 */
        S("compositor", "compat_mode", "兼容模式", K_BOOL, NULL, 0, 0, 0, 0, P_LAUNCHER),
        S("compositor", "scale_percent", "渲染缩放", K_NUM, NULL, 50, 150, 5, 0, P_DISPLAY),
        S("compositor", "preferred_image_count", "图像缓冲数", K_NUM_NULL, NULL, 1, 4, 1, 0, P_DISPLAY),
        S("compositor", "use_display_timing", "使用显示时序", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "compute", "计算着色器", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("runtime", "idle_session", "待机会话", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("compositor", "null_compositor", "空合成器", K_BOOL, NULL, 0, 0, 0, 0, P_DISPLAY),
        S("render", "viewport_scale_percent", "视口缩放", K_NUM, NULL, 50, 150, 5, 0, P_DISPLAY),
        S("render", "ipd_mm", "瞳距 IPD", K_NUM, NULL, 55, 71, 0.5f, 1, P_DISPLAY),
        S("render", "origin_offset_x", "原点偏移 X", K_NUM, NULL, -0.3f, 0.3f, 0.005f, 3, P_DISPLAY),
        S("render", "origin_offset_y", "原点偏移 Y", K_NUM, NULL, -0.3f, 0.3f, 0.005f, 3, P_DISPLAY),
        S("render", "origin_offset_z", "原点偏移 Z", K_NUM, NULL, -0.3f, 0.3f, 0.005f, 3, P_DISPLAY),

        /* tracking */
        S("driver", "disable", "停用驱动", K_BOOL, NULL, 0, 0, 0, 0, P_TRACKING),
        S("driver", "origin_from_vendor", "以头显为原点", K_BOOL, NULL, 0, 0, 0, 0, P_TRACKING),
        S("driver", "vendor_frame", "厂商坐标系", K_BOOL, NULL, 0, 0, 0, 0, P_TRACKING),
        S("driver", "seated_app_mode", "座位型应用兼容", K_ENUM, "auto|force|off", 0, 0, 0, 0, P_TRACKING),
        S("play_area", "eye", "合成器眼高", K_NUM, NULL, 0.9f, 2.0f, 0.01f, 2, P_TRACKING),

        /* input */
        S("input", "stick_deadzone_center", "摇杆死区 内", K_NUM_NULL, NULL, 0, 0.4f, 0.01f, 2, P_INPUT),
        S("input", "stick_deadzone_outer", "摇杆死区 外", K_NUM_NULL, NULL, 0.5f, 1, 0.01f, 2, P_INPUT),
        S("input", "trigger_threshold", "扳机有效档位", K_NUM, NULL, 0, 4, 1, 0, P_INPUT),

        /* CF20 BLE fixed-position 3DoF handheld (tools/fusion/hwrx-fusion.exe).
         * enabled is read at runtime start; offsets/deadzone are also pushed
         * live to Local\HuaweiXR_ExtInput on save. */
        S("cf20", "enabled", "启用 CF20 蓝牙手柄", K_BOOL, NULL, 0, 0, 0, 0, P_INPUT),
        S("cf20", "profile", "设备档案序号", K_NUM, NULL, 0, 15, 1, 0, P_INPUT),
        S("cf20", "offset_right_m", "CF20 右偏移（米）", K_NUM, NULL, -0.5f, 0.5f, 0.01f, 2, P_INPUT),
        S("cf20", "offset_up_m", "CF20 上下偏移（米，上正）", K_NUM, NULL, -0.5f, 0.3f, 0.01f, 2, P_INPUT),
        S("cf20", "offset_forward_m", "CF20 前偏移（米）", K_NUM, NULL, 0.0f, 0.8f, 0.01f, 2, P_INPUT),
        S("cf20", "deadzone", "CF20 触摸板死区", K_NUM, NULL, 0.0f, 0.5f, 0.01f, 2, P_INPUT),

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
        S("desktop", "auto", "仅无应用时显示", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_MODE),
        S("desktop", "mode", "运行方式", K_ENUM, "放在眼前|固定在空间", 0, 0, 0, 0, P_DPAGE_MODE),
        /* 模式 1：开机直接放在眼前（跟随头部，纯 2D 屏幕）。 */
        S("desktop", "distance_pct", "屏幕远近", K_NUM, NULL, 0, 100, 5, 0, P_DPAGE_FRONT),
        S("desktop", "height_pct", "屏幕高度", K_NUM, NULL, 0, 100, 5, 0, P_DPAGE_FRONT),
        /* 模式 2：固定在空间某一位置。 */
        S("desktop", "distance_m", "屏幕距离", K_NUM, NULL, 0.4f, 6, 0.05f, 2, P_DPAGE_SPACE),
        S("desktop", "follow_center", "跟随中心", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_SPACE),
        /* 共用画面设置。 */
        S("desktop", "width_m", "屏幕大小", K_NUM, NULL, 0.3f, 8, 0.05f, 2, P_DPAGE_SHARED),
        S("desktop", "curvature_deg", "屏幕曲率", K_NUM, NULL, 0, 160, 5, 0, P_DPAGE_SHARED),
        S("desktop", "opacity", "不透明度", K_NUM, NULL, 0.1f, 1, 0.05f, 2, P_DPAGE_SHARED),

        /* 开发者选项（仅开发者模式）：合成器输出窗口（眼镜画面那块）是否占任务栏。
         * 默认关 = WS_EX_TOOLWINDOW，不出现在任务栏/Alt+Tab；保存后重启运行时生效。 */
        S("compositor", "window_taskbar", "输出窗口显示在任务栏", K_BOOL, NULL, 0, 0, 0, 0, P_DPAGE_DEV),

        /* 合成器内右眼平面桌面预览窗（预览页自定义绘制；width/height 联动比例）。 */
        S("preview", "enabled", "桌面预览窗", K_BOOL, NULL, 0, 0, 0, 0, P_PREVIEW),
        S("preview", "aspect", "画面比例", K_ENUM, "16:9|4:3|1:1", 0, 0, 0, 0, P_PREVIEW),
        S("preview", "width", "预览分辨率宽", K_NUM, NULL, 640, 1600, 160, 0, P_PREVIEW),
        S("preview", "height", "预览分辨率高", K_NUM, NULL, 360, 1600, 90, 0, P_PREVIEW),
        S("preview", "fps", "预览帧率", K_ENUM, "15|30|60", 0, 0, 0, 0, P_PREVIEW),

        /* debug */
        S("compositor", "log", "合成器日志", K_ENUM, "info|warn|error|debug", 0, 0, 0, 0, P_DEBUG),
        S("driver", "log", "驱动日志", K_ENUM, "info|warn|error|debug", 0, 0, 0, 0, P_DEBUG),
        S("debug", "csv", "CSV 记录", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "debug_gui", "调试界面", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "print_options", "打印选项", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("debug", "debug_entrypoints", "调试入口", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),

        /* 1225改进3 r3 (D1/D2): pose timing switches, P_DEBUG = developer only. */
        S("render", "pose_honest_ts", "诚实时间戳", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),
        S("render", "pose_lead_relax", "放宽外推上限", K_BOOL, NULL, 0, 0, 0, 0, P_DEBUG),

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
static char g_val[NSET][512];
/* Value as it was on disk when the file was loaded: anything that differs is
 * an unsaved edit, and gets a dot in front of its label. */
static char g_orig[NSET][512];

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
			if (vlen > 511) {
				vlen = 511;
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
		"    \"_note\": \"VR desktop overlay (hwrx-overlay.exe desktop). On save these keys are flattened to hwrx.desktop.state, which the overlay hot-reloads within 0.5 s - no runtime restart needed.\",\n"
		"    \"enabled\": true,\n"
		"    \"auto\": true,\n"
		"    \"mode\": \"放在眼前\",\n"
		"    \"distance_m\": 1.3,\n"
		"    \"width_m\": 1.8,\n"
		"    \"curvature_deg\": 0.0,\n"
		"    \"opacity\": 1.0,\n"
		"    \"distance_pct\": 50.0,\n"
		"    \"height_pct\": 50.0,\n"
		"    \"follow_center\": false\n"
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
	    {"\"mode\"", "\"mode\": \"放在眼前\""},
	    {"\"distance_pct\"", "\"distance_pct\": 50"},
	    {"\"height_pct\"", "\"height_pct\": 50"},
	    {"\"follow_center\"", "\"follow_center\": false"},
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

/* 1225改进3 r3: same rule for the two pose timing keys that live in "render"
 * but are shown on the debug page. Configs written before r3 have no such
 * keys; the byte-patch writer can only replace values of keys already in the
 * file, so insert whatever is missing before the render object's closing
 * brace, with the comma taken care of (same pattern as ensure_desktop_keys). */
static void
ensure_render_pose_keys(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"render\"");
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
	    {"\"pose_honest_ts\"", "\"pose_honest_ts\": false"},
	    {"\"pose_lead_relax\"", "\"pose_lead_relax\": false"},
	};
	/* Last value inside the object decides whether we need a leading comma. */
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	char add[512];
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

	/* Drop the whitespace between the last value and the closing brace, so
	 * the original newline/indent does not turn into an empty line. */
	int pre = (int)(p + 1 - t);
	int suf = pre;
	while (suf < n && (t[suf] == ' ' || t[suf] == '\n' || t[suf] == '\r' || t[suf] == '\t')) {
		suf++;
	}
	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)pre, f);
	fwrite(add, 1, (size_t)o, f);
	fwrite(t + suf, 1, (size_t)(n - suf), f);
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

static void
ensure_preview_section(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	if (strstr(t, "\"preview\"") != NULL) {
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
	    ",\n  \"preview\": {\n"
	    "    \"enabled\": true,\n"
	    "    \"aspect\": \"16:9\",\n"
	    "    \"width\": 960,\n"
	    "    \"height\": 540,\n"
	    "    \"fps\": 30\n"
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

/* Configs written before compositor.window_taskbar existed have no such key in
 * the compositor object; the byte-patch writer can only replace values of keys
 * already present, so insert the default (false) once at startup. */
static void
ensure_compositor_taskbar_key(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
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
	char *have = strstr(open, "\"window_taskbar\"");
	if (have != NULL && have < close) {
		free(t);
		return;
	}
	/* Last non-blank char before the closing brace decides the leading comma. */
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	static const char blk_nocomma[] = ",\n    \"window_taskbar\": false";
	static const char blk_comma[] = "\n    \"window_taskbar\": false";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);
	int cut = (int)(p + 1 - t);

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)cut, f);
	fwrite(blk, 1, blen, f);
	fwrite(t + cut, 1, (size_t)(n - cut), f);
	fclose(f);
	free(t);
}

/* 刷新率设置（compositor.refresh_hz）是新增键；旧配置没有它时补上 auto，
 * 与默认配置和运行时行为保持一致。 */
static void
ensure_compositor_refresh_key(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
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
	char *have = strstr(open, "\"refresh_hz\"");
	if (have != NULL && have < close) {
		free(t);
		return;
	}
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	static const char blk_nocomma[] = ",\n    \"refresh_hz\": \"auto\"";
	static const char blk_comma[] = "\n    \"refresh_hz\": \"auto\"";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);
	int cut = (int)(p + 1 - t);

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)cut, f);
	fwrite(blk, 1, blen, f);
	fwrite(t + cut, 1, (size_t)(n - cut), f);
	fclose(f);
	free(t);
}

/* 显示输出选择（compositor.display_output）是新增键；旧配置没有它时补上空字符串，
 * 表示尚未选择，必须由用户在「显示」页手动选择后保存。 */
static void
ensure_compositor_display_output_key(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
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
	char *have = strstr(open, "\"display_output\"");
	if (have != NULL && have < close) {
		free(t);
		return;
	}
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	static const char blk_nocomma[] = ",\n    \"display_output\": \"\"";
	static const char blk_comma[] = "\n    \"display_output\": \"\"";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);
	int cut = (int)(p + 1 - t);

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)cut, f);
	fwrite(blk, 1, blen, f);
	fwrite(t + cut, 1, (size_t)(n - cut), f);
	fclose(f);
	free(t);
}

/* 找到 open 指向的 JSON 对象的配对右花括号，扫描时忽略字符串内的括号
 * （display_output 等值内可能包含 {GUID}）与转义字符。 */
static char *
json_object_end(const char *open)
{
	if (open == NULL || *open != '{') {
		return NULL;
	}
	int depth = 0;
	bool in_str = false;
	for (const char *p = open; *p != '\0'; p++) {
		if (in_str) {
			if (*p == '\\' && p[1] != '\0') {
				p++;
			} else if (*p == '"') {
				in_str = false;
			}
			continue;
		}
		if (*p == '"') {
			in_str = true;
		} else if (*p == '{') {
			depth++;
		} else if (*p == '}') {
			depth--;
			if (depth == 0) {
				return (char *)p;
			}
		}
	}
	return NULL;
}

/* 非华为设备正常输出开关（compositor.allow_non_huawei_output）是新增键；
 * 旧配置没有它时补上 false，默认保持桌面安全窗口模式。 */
static void
ensure_compositor_allow_non_huawei_key(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	if (open == NULL) {
		free(t);
		return;
	}
	char *close = json_object_end(open);
	if (close == NULL) {
		free(t);
		return;
	}
	char *have = strstr(open, "\"allow_non_huawei_output\"");
	if (have != NULL && have < close) {
		free(t);
		return;
	}
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	static const char blk_nocomma[] = ",\n    \"allow_non_huawei_output\": false";
	static const char blk_comma[] = "\n    \"allow_non_huawei_output\": false";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);
	int cut = (int)(p + 1 - t);

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)cut, f);
	fwrite(blk, 1, blen, f);
	fwrite(t + cut, 1, (size_t)(n - cut), f);
	fclose(f);
	free(t);
}

/* 兼容模式（compositor.compat_mode）是新增键；旧配置没有它时补上 false，
 * 默认保持严格 OpenXR 矩形校验。仅开发者模式可见，保存并重启运行时生效。 */
static void
ensure_compositor_compat_mode_key(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	if (open == NULL) {
		free(t);
		return;
	}
	char *close = json_object_end(open);
	if (close == NULL) {
		free(t);
		return;
	}
	char *have = strstr(open, "\"compat_mode\"");
	if (have != NULL && have < close) {
		free(t);
		return;
	}
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	static const char blk_nocomma[] = ",\n    \"compat_mode\": false";
	static const char blk_comma[] = "\n    \"compat_mode\": false";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);
	int cut = (int)(p + 1 - t);

	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)cut, f);
	fwrite(blk, 1, blen, f);
	fwrite(t + cut, 1, (size_t)(n - cut), f);
	fclose(f);
	free(t);
}

/* 非开发者模式下不允许保留兼容模式=true：关闭开发者选项后必须退回默认
 * false，避免隐藏开关仍在后台生效。 */
static void
ensure_compat_mode_dev_guard(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	bool dev_on = false;
	char *dev = strstr(t, "\"developer\"");
	if (dev != NULL) {
		char *o = strchr(dev, '{');
		char *c = o ? json_object_end(o) : NULL;
		char *e = o ? strstr(o, "\"enabled\"") : NULL;
		if (o != NULL && c != NULL && e != NULL && e < c) {
			char *colon = strchr(e, ':');
			if (colon != NULL && colon < c) {
				char *v = colon + 1;
				while (v < c && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
					v++;
				}
				if (v + 4 <= c && strncmp(v, "true", 4) == 0) {
					dev_on = true;
				}
			}
		}
	}
	if (dev_on) {
		free(t);
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	char *close = open ? json_object_end(open) : NULL;
	if (open == NULL || close == NULL) {
		free(t);
		return;
	}
	char *key = strstr(open, "\"compat_mode\"");
	if (key == NULL || key >= close) {
		free(t);
		return;
	}
	char *colon = strchr(key, ':');
	if (colon == NULL || colon >= close) {
		free(t);
		return;
	}
	char *v = colon + 1;
	while (v < close && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
		v++;
	}
	if (v + 4 <= close && strncmp(v, "true", 4) == 0) {
		static const char repl[] = "false";
		size_t rlen = strlen(repl);
		char *out = (char *)malloc((size_t)n + 2);
		if (out != NULL) {
			size_t head = (size_t)(v - t);
			size_t tail = (size_t)(n - (int)(head + 4));
			memcpy(out, t, head);
			memcpy(out + head, repl, rlen);
			memcpy(out + head + rlen, v + 4, tail);
			size_t total = head + rlen + tail;
			FILE *f = fopen(CONFIG_PATH, "wb");
			if (f != NULL) {
				fwrite(out, 1, total, f);
				fclose(f);
			}
			free(out);
		}
	}
	free(t);
}

/* 图像缓冲数的通用默认值是 3 张（三重缓冲）。旧配置里可能是 null（自动），
 * 这里统一迁移成 3；配置里没有这个键时也补上，保证新老安装行为一致。
 * 共享呈现模式下运行时仍会按设备能力夹取，不受这里影响。 */
static void
ensure_preferred_image_count_default(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	char *close = open ? strchr(open, '}') : NULL;
	if (open == NULL || close == NULL) {
		free(t);
		return;
	}
	char *key = strstr(open, "\"preferred_image_count\"");
	if (key != NULL && key < close) {
		char *colon = strchr(key, ':');
		if (colon == NULL || colon >= close) {
			free(t);
			return;
		}
		char *v = colon + 1;
		while (v < close && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
			v++;
		}
		/* 只替换 null，用户明确选过的 1/2/3/4 一律保留。 */
		if (v + 4 <= close && strncmp(v, "null", 4) == 0) {
			char *out = (char *)malloc((size_t)n + 1);
			if (out != NULL) {
				size_t head = (size_t)(v - t);
				size_t tail = (size_t)(n - (int)(head + 4));
				memcpy(out, t, head);
				out[head] = '3';
				memcpy(out + head + 1, v + 4, tail);
				size_t total = head + 1 + tail;
				FILE *f = fopen(CONFIG_PATH, "wb");
				if (f != NULL) {
					fwrite(out, 1, total, f);
					fclose(f);
				}
				free(out);
			}
		}
		free(t);
		return;
	}
	/* 旧配置没有 preferred_image_count 键：在 compositor 右花括号前补上默认 3。 */
	char *p = close - 1;
	while (p > open && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) {
		p--;
	}
	bool had_comma = (*p == ',');
	static const char blk_nocomma[] = ",\n    \"preferred_image_count\": 3";
	static const char blk_comma[] = "\n    \"preferred_image_count\": 3";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	size_t blen = strlen(blk);
	int cut = (int)(p + 1 - t);
	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f != NULL) {
		fwrite(t, 1, (size_t)cut, f);
		fwrite(blk, 1, blen, f);
		fwrite(t + cut, 1, (size_t)(n - cut), f);
		fclose(f);
	}
	free(t);
}

/* 非开发者模式下不允许保留实验性的独占全屏值：如果配置被手工改成了
 * exclusive，或旧配置残留，启动时退回 direct（直连无边框全屏）。 */
static void
ensure_output_mode_dev_guard(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	bool dev_on = false;
	char *dev = strstr(t, "\"developer\"");
	if (dev != NULL) {
		char *o = strchr(dev, '{');
		char *c = o ? json_object_end(o) : NULL;
		char *e = o ? strstr(o, "\"enabled\"") : NULL;
		if (o != NULL && c != NULL && e != NULL && e < c) {
			char *colon = strchr(e, ':');
			if (colon != NULL && colon < c) {
				char *v = colon + 1;
				while (v < c && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
					v++;
				}
				if (v + 4 <= c && strncmp(v, "true", 4) == 0) {
					dev_on = true;
				}
			}
		}
	}
	if (dev_on) {
		free(t);
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	char *close = open ? strchr(open, '}') : NULL;
	if (open == NULL || close == NULL) {
		free(t);
		return;
	}
	char *key = strstr(open, "\"output_mode\"");
	if (key == NULL || key >= close) {
		free(t);
		return;
	}
	char *colon = strchr(key, ':');
	if (colon == NULL || colon >= close) {
		free(t);
		return;
	}
	char *v = colon + 1;
	while (v < close && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
		v++;
	}
	static const char excl[] = "\"exclusive\"";
	size_t elen = strlen(excl);
	if ((size_t)(close - v) > elen && strncmp(v, excl, elen) == 0) {
		static const char direct[] = "\"direct\"";
		size_t dlen = strlen(direct);
		char *out = (char *)malloc((size_t)n + 1);
		if (out != NULL) {
			size_t head = (size_t)(v - t);
			size_t tail = (size_t)(n - (int)(head + elen));
			memcpy(out, t, head);
			memcpy(out + head, direct, dlen);
			memcpy(out + head + dlen, v + elen, tail);
			size_t total = head + dlen + tail;
			FILE *f = fopen(CONFIG_PATH, "wb");
			if (f != NULL) {
				fwrite(out, 1, total, f);
				fclose(f);
			}
			free(out);
		}
	}
	free(t);
}

/* 非开发者模式下不允许保留「非华为设备也正常输出」=true：这是仅开发者模式
 * 可见的开关，关闭开发者选项后必须退回默认 false，避免隐藏选项仍在后台生效。 */
static void
ensure_allow_non_huawei_dev_guard(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	bool dev_on = false;
	char *dev = strstr(t, "\"developer\"");
	if (dev != NULL) {
		char *o = strchr(dev, '{');
		char *c = o ? json_object_end(o) : NULL;
		char *e = o ? strstr(o, "\"enabled\"") : NULL;
		if (o != NULL && c != NULL && e != NULL && e < c) {
			char *colon = strchr(e, ':');
			if (colon != NULL && colon < c) {
				char *v = colon + 1;
				while (v < c && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
					v++;
				}
				if (v + 4 <= c && strncmp(v, "true", 4) == 0) {
					dev_on = true;
				}
			}
		}
	}
	if (dev_on) {
		free(t);
		return;
	}
	char *sec = strstr(t, "\"compositor\"");
	if (sec == NULL) {
		free(t);
		return;
	}
	char *open = strchr(sec, '{');
	char *close = open ? json_object_end(open) : NULL;
	if (open == NULL || close == NULL) {
		free(t);
		return;
	}
	char *key = strstr(open, "\"allow_non_huawei_output\"");
	if (key == NULL || key >= close) {
		free(t);
		return;
	}
	char *colon = strchr(key, ':');
	if (colon == NULL || colon >= close) {
		free(t);
		return;
	}
	char *v = colon + 1;
	while (v < close && (*v == ' ' || *v == '\n' || *v == '\r' || *v == '\t')) {
		v++;
	}
	if (v + 4 <= close && strncmp(v, "true", 4) == 0) {
		static const char repl[] = "false";
		size_t rlen = strlen(repl);
		char *out = (char *)malloc((size_t)n + 2);
		if (out != NULL) {
			size_t head = (size_t)(v - t);
			size_t tail = (size_t)(n - (int)(head + 4));
			memcpy(out, t, head);
			memcpy(out + head, repl, rlen);
			memcpy(out + head + rlen, v + 4, tail);
			size_t total = head + rlen + tail;
			FILE *f = fopen(CONFIG_PATH, "wb");
			if (f != NULL) {
				fwrite(out, 1, total, f);
				fclose(f);
			}
			free(out);
		}
	}
	free(t);
}

/* Configs written before the CF20 card existed have no "cf20" section; the
 * byte-patch writer can only replace existing keys, so insert the defaults
 * once at startup. */
static void
ensure_cf20_section(void)
{
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	if (strstr(t, "\"cf20\"") != NULL) {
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
	int p = root - 1;
	while (p >= 0 && (t[p] == ' ' || t[p] == '\n' || t[p] == '\r' || t[p] == '\t')) {
		p--;
	}
	bool had_comma = (p >= 0 && t[p] == ',');
	static const char blk_nocomma[] =
	    ",\n  \"cf20\": {\n"
	    "    \"_note\": \"CF20 BLE fixed-position 3DoF handheld (tools/fusion/hwrx-fusion.exe). "
	    "Only used while the 6DoF kit is absent; kit wins.\",\n"
	    "    \"enabled\": false,\n"
	    "    \"profile\": 0,\n"
	    "    \"offset_right_m\": 0.16,\n"
	    "    \"offset_up_m\": -0.15,\n"
	    "    \"offset_forward_m\": 0.35,\n"
	    "    \"deadzone\": 0.15\n"
	    "  }";
	static const char blk_comma[] =
	    "\n  \"cf20\": {\n"
	    "    \"_note\": \"CF20 BLE fixed-position 3DoF handheld (tools/fusion/hwrx-fusion.exe). "
	    "Only used while the 6DoF kit is absent; kit wins.\",\n"
	    "    \"enabled\": false,\n"
	    "    \"profile\": 0,\n"
	    "    \"offset_right_m\": 0.16,\n"
	    "    \"offset_up_m\": -0.15,\n"
	    "    \"offset_forward_m\": 0.35,\n"
	    "    \"deadzone\": 0.15\n"
	    "  }";
	const char *blk = had_comma ? blk_comma : blk_nocomma;
	FILE *f = fopen(CONFIG_PATH, "wb");
	if (f == NULL) {
		free(t);
		return;
	}
	fwrite(t, 1, (size_t)root, f);
	fwrite(blk, 1, strlen(blk), f);
	fwrite(t + root, 1, (size_t)(n - root), f);
	fclose(f);
	free(t);
}

/* Rewrite each affected line with its new value, leaving everything else. */
static bool
config_save(void){
	char *out = (char *)malloc((size_t)g_text_len + 8192);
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
/* 显示输出选择（手动，不自动识别）                                     */
/* ------------------------------------------------------------------ */

#define MAX_OUTPUT_CHOICES 24
#define OUTPUT_TOKEN_MAX 384

struct display_output_choice
{
	char token[OUTPUT_TOKEN_MAX];
	char adapter_key[200];
	char adapter_luid[32];
	wchar_t label[300];
	int score;
	int tag; /* 0=无标注, 1=可能, 2=最可能 */
	bool active;
	bool primary;
	bool huawei;
	bool hmd;
	bool virtual_mode;
};

static struct display_output_choice g_out_choices[MAX_OUTPUT_CHOICES];
static int g_out_choice_n;
static ULONGLONG g_out_choice_tick;

enum display_output_status
{
	DISPLAY_OUTPUT_OK = 0,
	DISPLAY_OUTPUT_EMPTY,
	DISPLAY_OUTPUT_UNSAVED,
	DISPLAY_OUTPUT_MISSING,
};

static int
display_output_setting_index(void)
{
	for (int i = 0; i < NSET; i++) {
		if (strcmp(SETTINGS[i].section, "compositor") == 0 &&
		    strcmp(SETTINGS[i].key, "display_output") == 0) {
			return i;
		}
	}
	return -1;
}

static bool
display_output_row(int idx)
{
	return idx >= 0 && idx < NSET && strcmp(SETTINGS[idx].section, "compositor") == 0 &&
	       strcmp(SETTINGS[idx].key, "display_output") == 0;
}

static bool
display_allow_non_huawei_row(int idx)
{
	return idx >= 0 && idx < NSET && strcmp(SETTINGS[idx].section, "compositor") == 0 &&
	       strcmp(SETTINGS[idx].key, "allow_non_huawei_output") == 0;
}

/* 面板保存的显示输出标识使用 '/' 代替 Windows 反斜杠，保证可以直接写进 JSON。 */
static void
output_token_field(const wchar_t *src, char *dst, int cap)
{
	if (cap <= 0) {
		return;
	}
	dst[0] = '\0';
	if (src == NULL || src[0] == 0) {
		return;
	}
	char tmp[OUTPUT_TOKEN_MAX];
	int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, tmp, (int)sizeof(tmp), NULL, NULL);
	if (n <= 0) {
		return;
	}
	int o = 0;
	for (int i = 0; tmp[i] != '\0' && o < cap - 1; i++) {
		char c = tmp[i];
		if (c == '\\' || c == '"') {
			c = '/';
		}
		dst[o++] = c;
	}
	dst[o] = '\0';
}

static void
output_monitor_model(const wchar_t *monitor_id, const wchar_t *fallback, wchar_t *out, int cap)
{
	if (cap <= 0) {
		return;
	}
	out[0] = 0;
	const wchar_t *p = monitor_id;
	if (p != NULL && _wcsnicmp(p, L"MONITOR\\", 8) == 0) {
		p += 8;
		const wchar_t *e = wcschr(p, L'\\');
		size_t len = e != NULL ? (size_t)(e - p) : wcslen(p);
		if (len > 0) {
			if (len > (size_t)cap - 1) {
				len = (size_t)cap - 1;
			}
			wcsncpy_s(out, (size_t)cap, p, len);
			return;
		}
	}
	if (fallback != NULL) {
		wcsncpy_s(out, (size_t)cap, fallback, _TRUNCATE);
	}
}

static bool
output_is_huawei_monitor(const wchar_t *monitor_id, const wchar_t *monitor_str, DWORD width, DWORD height)
{
	/* 任一项满足即按华为 VR Glass 输出处理：PnP/名称标识，或眼镜分辨率 3200x1600。 */
	if (width == 3200 && height == 1600) {
		return true;
	}
	if (monitor_id != NULL &&
	    (wcsstr(monitor_id, L"HWV0003") != NULL || wcsstr(monitor_id, L"HUAWEIAV03") != NULL)) {
		return true;
	}
	if (monitor_str != NULL &&
	    (wcsstr(monitor_str, L"HWV0003") != NULL || wcsstr(monitor_str, L"HUAWEIAV03") != NULL ||
	     wcsstr(monitor_str, L"VR Glass") != NULL)) {
		return true;
	}
	return false;
}

static void
panel_normalize_pnp(const wchar_t *src, wchar_t *dst, int cap)
{
	if (cap <= 0) {
		return;
	}
	dst[0] = 0;
	if (src == NULL) {
		return;
	}
	while (*src == L'\\' || *src == L'?' || *src == L'/') {
		src++;
	}
	int o = 0;
	for (; *src != 0 && o + 1 < cap; src++) {
		wchar_t c = *src;
		if (c == L'#' || c == L'/') {
			c = L'\\';
		}
		if (c >= L'A' && c <= L'Z') {
			c = (wchar_t)(c - L'A' + L'a');
		}
		dst[o++] = c;
	}
	dst[o] = 0;
}

static void
panel_monitor_hwid(const wchar_t *path, wchar_t *out, int cap)
{
	if (cap <= 0) {
		return;
	}
	out[0] = 0;
	if (path == NULL) {
		return;
	}
	wchar_t norm[512] = {0};
	panel_normalize_pnp(path, norm, 512);
	const wchar_t *p = norm;
	if (_wcsnicmp(p, L"monitor\\", 8) == 0) {
		p += 8;
	} else if (_wcsnicmp(p, L"display\\", 8) == 0) {
		p += 8;
	}
	const wchar_t *e = wcschr(p, L'\\');
	int len = e != NULL ? (int)(e - p) : (int)wcslen(p);
	if (len >= cap) {
		len = cap - 1;
	}
	wcsncpy_s(out, (size_t)cap, p, (size_t)len);
}

static bool
panel_find_enum_adapter_for_view(const wchar_t *view, DISPLAY_DEVICEW *out_dd)
{
	DISPLAY_DEVICEW dd;
	memset(&dd, 0, sizeof(dd));
	dd.cb = sizeof(dd);
	for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
		if ((dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) != 0) {
			continue;
		}
		if (view != NULL && view[0] != 0 && _wcsicmp(dd.DeviceName, view) == 0) {
			*out_dd = dd;
			return true;
		}
	}
	/* 设备名变化时按 QDC 适配器 PnP 路径匹配 EnumDisplayDevices 的 DeviceID。 */
	if (view != NULL && view[0] != 0) {
		wchar_t vnorm[512] = {0};
		panel_normalize_pnp(view, vnorm, 512);
		for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
			if ((dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) != 0) {
				continue;
			}
			wchar_t dnorm[512] = {0};
			panel_normalize_pnp(dd.DeviceID, dnorm, 512);
			if (dnorm[0] != 0 && (wcsstr(vnorm, dnorm) != NULL || wcsstr(dnorm, vnorm) != NULL)) {
				*out_dd = dd;
				return true;
			}
		}
	}
	return false;
}

static void
panel_format_luid(const LUID *luid, char *out, int cap)
{
	if (cap > 0) {
		snprintf(out, (size_t)cap, "%08X:%08X", (unsigned)luid->HighPart, (unsigned)luid->LowPart);
	}
}

/*
 * QueryDisplayConfig 活动路径枚举（含 HMD / 虚拟模式），比 EnumDisplayDevices
 * 多了源适配器 LUID、目标显示器 PnP 路径与 HMD 标记，用于保存稳定身份和启动校验。
 */
static bool
refresh_display_outputs_qdc(void)
{
	const UINT32 flags = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE | QDC_INCLUDE_HMD;
	UINT32 path_count = 0;
	UINT32 mode_count = 0;
	LONG qr = GetDisplayConfigBufferSizes(flags, &path_count, &mode_count);
	if (qr != ERROR_SUCCESS || path_count == 0 || path_count > 256) {
		return false;
	}
	DISPLAYCONFIG_PATH_INFO *paths = (DISPLAYCONFIG_PATH_INFO *)calloc(path_count, sizeof(*paths));
	DISPLAYCONFIG_MODE_INFO *modes = (DISPLAYCONFIG_MODE_INFO *)calloc(mode_count ? mode_count : 1, sizeof(*modes));
	if (paths == NULL || modes == NULL) {
		free(paths);
		free(modes);
		return false;
	}
	qr = QueryDisplayConfig(flags, &path_count, paths, &mode_count, modes, NULL);
	if (qr != ERROR_SUCCESS) {
		free(paths);
		free(modes);
		return false;
	}

	for (UINT32 i = 0; i < path_count && g_out_choice_n < MAX_OUTPUT_CHOICES; i++) {
		const DISPLAYCONFIG_PATH_INFO *p = &paths[i];
		if (p->sourceInfo.id == 0xffffffffu || p->targetInfo.id == 0xffffffffu) {
			continue;
		}
		DISPLAYCONFIG_SOURCE_DEVICE_NAME src;
		memset(&src, 0, sizeof(src));
		src.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		src.header.size = sizeof(src);
		src.header.adapterId = p->sourceInfo.adapterId;
		src.header.id = p->sourceInfo.id;
		if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS || src.viewGdiDeviceName[0] == 0) {
			continue;
		}
		DISPLAYCONFIG_TARGET_DEVICE_NAME tgt;
		memset(&tgt, 0, sizeof(tgt));
		tgt.header.type = (DISPLAYCONFIG_DEVICE_INFO_TYPE)DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
		tgt.header.size = sizeof(tgt);
		tgt.header.adapterId = p->targetInfo.adapterId;
		tgt.header.id = p->targetInfo.id;
		if (DisplayConfigGetDeviceInfo(&tgt.header) != ERROR_SUCCESS) {
			continue;
		}

		DISPLAY_DEVICEW dd;
		memset(&dd, 0, sizeof(dd));
		dd.cb = sizeof(dd);
		bool have_adapter = panel_find_enum_adapter_for_view(src.viewGdiDeviceName, &dd);
		if (!have_adapter) {
			continue;
		}
		/* 从 QDC 目标路径取硬件 ID（如 HWV0003 / IVO061F），用于匹配枚举子显示器。 */
		wchar_t hwid[128] = {0};
		panel_monitor_hwid(tgt.monitorDevicePath, hwid, 128);
		DISPLAY_DEVICEW mon;
		memset(&mon, 0, sizeof(mon));
		mon.cb = sizeof(mon);
		bool have_mon = false;
		wchar_t mon_model[128] = L"";
		for (DWORD j = 0; EnumDisplayDevicesW(dd.DeviceName, j, &mon, 0); j++) {
			wchar_t mhw[128] = {0};
			panel_monitor_hwid(mon.DeviceID, mhw, 128);
			if (hwid[0] != 0 && _wcsicmp(mhw, hwid) == 0) {
				have_mon = true;
				break;
			}
		}
		wchar_t monitor_token_w[256] = {0};
		if (have_mon) {
			wcsncpy_s(monitor_token_w, _countof(monitor_token_w), mon.DeviceID, _TRUNCATE);
			output_monitor_model(mon.DeviceID, mon.DeviceString, mon_model, 128);
		} else {
			/* HMD 直连/虚拟模式可能没有 MONITOR 子节点，直接用目标路径硬件 ID。 */
			swprintf_s(monitor_token_w, _countof(monitor_token_w), L"MONITOR\\%ls\\QDC", hwid);
			swprintf_s(mon_model, _countof(mon_model), L"%ls", hwid);
		}
		if (monitor_token_w[0] == 0) {
			continue;
		}

		DWORD cur_w = 0, cur_h = 0;
		DEVMODEW cur_dm;
		memset(&cur_dm, 0, sizeof(cur_dm));
		cur_dm.dmSize = sizeof(cur_dm);
		DEVMODEW reg_dm;
		memset(&reg_dm, 0, sizeof(reg_dm));
		reg_dm.dmSize = sizeof(reg_dm);
		bool mode_ok = EnumDisplaySettingsW(src.viewGdiDeviceName, ENUM_CURRENT_SETTINGS, &cur_dm) != 0 ||
		               EnumDisplaySettingsW(src.viewGdiDeviceName, ENUM_REGISTRY_SETTINGS, &reg_dm) != 0;
		if (mode_ok) {
			cur_w = cur_dm.dmSize != 0 ? cur_dm.dmPelsWidth : reg_dm.dmPelsWidth;
			cur_h = cur_dm.dmSize != 0 ? cur_dm.dmPelsHeight : reg_dm.dmPelsHeight;
		}

		char adapter_utf8[200] = "";
		char monitor_utf8[200] = "";
		char device_utf8[80] = "";
		output_token_field(dd.DeviceID, adapter_utf8, (int)sizeof(adapter_utf8));
		output_token_field(monitor_token_w, monitor_utf8, (int)sizeof(monitor_utf8));
		output_token_field(src.viewGdiDeviceName, device_utf8, (int)sizeof(device_utf8));
		if (adapter_utf8[0] == 0 || monitor_utf8[0] == 0 || device_utf8[0] == 0) {
			continue;
		}
		char token[OUTPUT_TOKEN_MAX];
		snprintf(token, sizeof(token), "HWRX_OUTPUT|1|%s|%s|%s", adapter_utf8, monitor_utf8, device_utf8);
		bool dup = false;
		for (int k = 0; k < g_out_choice_n; k++) {
			if (strcmp(g_out_choices[k].token, token) == 0) {
				dup = true;
				break;
			}
		}
		if (dup) {
			continue;
		}

		struct display_output_choice *c = &g_out_choices[g_out_choice_n];
		memset(c, 0, sizeof(*c));
		snprintf(c->token, sizeof(c->token), "%s", token);
		snprintf(c->adapter_key, sizeof(c->adapter_key), "%s", adapter_utf8);
		panel_format_luid(&p->sourceInfo.adapterId, c->adapter_luid, (int)sizeof(c->adapter_luid));
		bool primary = (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
		bool active = (p->flags & DISPLAYCONFIG_PATH_ACTIVE) != 0;
		c->active = active;
		c->primary = primary;
		c->hmd = (p->targetInfo.statusFlags & DISPLAYCONFIG_TARGET_IS_HMD) != 0;
		c->virtual_mode = (p->flags & DISPLAYCONFIG_PATH_SUPPORT_VIRTUAL_MODE) != 0;
		const wchar_t *friendly = tgt.monitorFriendlyDeviceName[0] != 0 ? tgt.monitorFriendlyDeviceName
		                                                               : (have_mon ? mon.DeviceString : hwid);
		c->huawei = output_is_huawei_monitor(have_mon ? mon.DeviceID : tgt.monitorDevicePath, friendly,
		                                     cur_w, cur_h);
		swprintf_s(c->label, _countof(c->label), L"%ls → %ls  %ls%ls%ls%ls%ls", dd.DeviceString,
		           mon_model[0] ? mon_model : friendly, src.viewGdiDeviceName,
		           primary ? L"（主显示器）" : L"", active ? L"" : L"（未激活）",
		           c->hmd ? L"（HMD）" : L"", c->virtual_mode && c->hmd ? L"（虚拟模式）" : L"");
		if (c->huawei) {
			c->score = active ? 100 : 90;
		} else if (active && !primary) {
			c->score = 40;
		} else if (active) {
			c->score = 20;
		} else {
			c->score = 5;
		}
		g_out_choice_n++;
	}

	free(paths);
	free(modes);
	return g_out_choice_n > 0;
}

static void
refresh_display_outputs_legacy(void)
{
	DISPLAY_DEVICEW dd;
	memset(&dd, 0, sizeof(dd));
	dd.cb = sizeof(dd);
	for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
		if ((dd.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) != 0) {
			continue;
		}
		bool active = (dd.StateFlags & 0x1u) != 0;
		bool primary = (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
		DWORD cur_w = 0;
		DWORD cur_h = 0;
		DEVMODEW cur_dm;
		memset(&cur_dm, 0, sizeof(cur_dm));
		cur_dm.dmSize = sizeof(cur_dm);
		if (EnumDisplaySettingsW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &cur_dm) ||
		    EnumDisplaySettingsW(dd.DeviceName, ENUM_REGISTRY_SETTINGS, &cur_dm)) {
			cur_w = cur_dm.dmPelsWidth;
			cur_h = cur_dm.dmPelsHeight;
		}
		char adapter_utf8[200] = "";
		output_token_field(dd.DeviceID, adapter_utf8, (int)sizeof(adapter_utf8));

		DISPLAY_DEVICEW mon;
		for (DWORD j = 0;; j++) {
			memset(&mon, 0, sizeof(mon));
			mon.cb = sizeof(mon);
			if (!EnumDisplayDevicesW(dd.DeviceName, j, &mon, 0)) {
				break;
			}
			if (g_out_choice_n >= MAX_OUTPUT_CHOICES) {
				break;
			}
			char monitor_utf8[200] = "";
			char device_utf8[80] = "";
			output_token_field(mon.DeviceID, monitor_utf8, (int)sizeof(monitor_utf8));
			output_token_field(dd.DeviceName, device_utf8, (int)sizeof(device_utf8));
			if (adapter_utf8[0] == 0 && monitor_utf8[0] == 0 && device_utf8[0] == 0) {
				continue;
			}
			char token[OUTPUT_TOKEN_MAX];
			snprintf(token, sizeof(token), "HWRX_OUTPUT|1|%s|%s|%s", adapter_utf8, monitor_utf8,
			         device_utf8);
			bool dup = false;
			for (int k = 0; k < g_out_choice_n; k++) {
				if (strcmp(g_out_choices[k].token, token) == 0) {
					dup = true;
					break;
				}
			}
			if (dup) {
				continue;
			}

			struct display_output_choice *c = &g_out_choices[g_out_choice_n];
			memset(c, 0, sizeof(*c));
			snprintf(c->token, sizeof(c->token), "%s", token);
			snprintf(c->adapter_key, sizeof(c->adapter_key), "%s", adapter_utf8);
			c->active = active;
			c->primary = primary;
			c->huawei = output_is_huawei_monitor(mon.DeviceID, mon.DeviceString, cur_w, cur_h);
			wchar_t model[64] = L"";
			output_monitor_model(mon.DeviceID, mon.DeviceString, model, 64);
			swprintf_s(c->label, _countof(c->label), L"%ls → %ls  %ls%ls%ls", dd.DeviceString, model,
			           dd.DeviceName, primary ? L"（主显示器）" : L"", active ? L"" : L"（未激活）");
			if (c->huawei) {
				c->score = active ? 100 : 90;
			} else if (active && !primary) {
				c->score = 40;
			} else if (active) {
				c->score = 20;
			} else {
				c->score = 5;
			}
			g_out_choice_n++;
		}
	}

	bool have_huawei = false;
	for (int i = 0; i < g_out_choice_n; i++) {
		if (g_out_choices[i].huawei) {
			have_huawei = true;
			break;
		}
	}
	if (have_huawei) {
		for (int i = 0; i < g_out_choice_n; i++) {
			if (g_out_choices[i].huawei) {
				continue;
			}
			for (int j = 0; j < g_out_choice_n; j++) {
				if (g_out_choices[j].huawei &&
				    strcmp(g_out_choices[i].adapter_key, g_out_choices[j].adapter_key) == 0) {
					if (g_out_choices[i].score < 60) {
						g_out_choices[i].score = 60;
					}
					break;
				}
			}
		}
	}

	/* 最可能的排在前面；同分保持枚举顺序，避免每次刷新乱跳。 */
	for (int i = 1; i < g_out_choice_n; i++) {
		struct display_output_choice key = g_out_choices[i];
		int j = i - 1;
		while (j >= 0 && (g_out_choices[j].score < key.score ||
		                  (g_out_choices[j].score == key.score && !g_out_choices[j].active && key.active))) {
			g_out_choices[j + 1] = g_out_choices[j];
			j--;
		}
		g_out_choices[j + 1] = key;
	}

	int possible_left = 2;
	for (int i = 0; i < g_out_choice_n; i++) {
		struct display_output_choice *c = &g_out_choices[i];
		c->tag = 0;
		if (c->score >= 100) {
			c->tag = 2;
		} else if (c->score >= 60) {
			c->tag = 1;
		} else if (c->score >= 40 && possible_left > 0) {
			c->tag = 1;
			possible_left--;
		}
	}
}

static void
refresh_display_outputs(bool force)
{
	ULONGLONG now = GetTickCount64();
	if (!force && g_out_choice_tick != 0 && now - g_out_choice_tick < 1500) {
		return;
	}
	g_out_choice_tick = now;
	g_out_choice_n = 0;
	if (refresh_display_outputs_qdc()) {
		/* 与旧枚举保持一致的排序/标注逻辑。 */
	} else {
		refresh_display_outputs_legacy();
	}

	bool have_huawei = false;
	for (int i = 0; i < g_out_choice_n; i++) {
		if (g_out_choices[i].huawei) {
			have_huawei = true;
			break;
		}
	}
	if (have_huawei) {
		for (int i = 0; i < g_out_choice_n; i++) {
			if (g_out_choices[i].huawei) {
				continue;
			}
			for (int j = 0; j < g_out_choice_n; j++) {
				if (g_out_choices[j].huawei &&
				    strcmp(g_out_choices[i].adapter_key, g_out_choices[j].adapter_key) == 0) {
					if (g_out_choices[i].score < 60) {
						g_out_choices[i].score = 60;
					}
					break;
				}
			}
		}
	}
	/* 最可能的排在前面；同分保持枚举顺序，避免每次刷新乱跳。 */
	for (int i = 1; i < g_out_choice_n; i++) {
		struct display_output_choice key = g_out_choices[i];
		int j = i - 1;
		while (j >= 0 && (g_out_choices[j].score < key.score ||
		                  (g_out_choices[j].score == key.score && !g_out_choices[j].active && key.active))) {
			g_out_choices[j + 1] = g_out_choices[j];
			j--;
		}
		g_out_choices[j + 1] = key;
	}
	int possible_left = 2;
	for (int i = 0; i < g_out_choice_n; i++) {
		struct display_output_choice *c = &g_out_choices[i];
		c->tag = 0;
		if (c->score >= 100) {
			c->tag = 2;
		} else if (c->score >= 60) {
			c->tag = 1;
		} else if (c->score >= 40 && possible_left > 0) {
			c->tag = 1;
			possible_left--;
		}
	}
}

static const wchar_t *
display_output_status_text(enum display_output_status st)
{
	switch (st) {
	case DISPLAY_OUTPUT_EMPTY: return L"尚未选择显示输出：请先在「显示」页选择实际连接眼镜的输出并保存";
	case DISPLAY_OUTPUT_UNSAVED: return L"显示输出选择尚未保存：请先点击「保存并重启运行时」";
	case DISPLAY_OUTPUT_MISSING: return L"已保存的显示输出当前不可用：请在「显示」页重新选择";
	default: return L"";
	}
}

static void
display_output_current(char *out, int cap)
{
	if (cap <= 0) {
		return;
	}
	out[0] = '\0';
	int idx = display_output_setting_index();
	if (idx < 0 || g_val[idx][0] == '\0' || is_null(g_val[idx])) {
		return;
	}
	val_unquote(idx, out, cap);
}

/* 比较两个显示输出标识是否指向同一块屏。token 的末段 `//./DISPLAYn` 是
 * Windows 临时 GDI 设备名，系统重启/重插后可能改号（如 DISPLAY42 → DISPLAY4）；
 * 前两段 adapter PCI 路径和 MONITOR PnP 路径才是稳定身份。设备名只作为完整
 * 标识的一部分保留，真正判定时忽略它，否则重启后会误报“已保存的显示输出
 * 当前不可用”。 */
static bool
display_output_tokens_same_target(const char *a, const char *b)
{
	if (a == NULL || b == NULL) {
		return false;
	}
	if (strcmp(a, b) == 0) {
		return true;
	}
	static const char prefix[] = "HWRX_OUTPUT|1|";
	const size_t plen = sizeof(prefix) - 1;
	if (strncmp(a, prefix, plen) != 0 || strncmp(b, prefix, plen) != 0) {
		return false;
	}
	const char *a1 = strchr(a + plen, '|');
	const char *b1 = strchr(b + plen, '|');
	if (a1 == NULL || b1 == NULL) {
		return false;
	}
	const char *a2 = strchr(a1 + 1, '|');
	const char *b2 = strchr(b1 + 1, '|');
	if (a2 == NULL || b2 == NULL) {
		return false;
	}
	size_t alen = (size_t)(a1 - (a + plen));
	size_t blen = (size_t)(b1 - (b + plen));
	size_t mlen = (size_t)(a2 - (a1 + 1));
	size_t nlen = (size_t)(b2 - (b1 + 1));
	if (alen == 0 || mlen == 0 || alen != blen || mlen != nlen) {
		return false;
	}
	return _strnicmp(a + plen, b + plen, alen) == 0 &&
	       _strnicmp(a1 + 1, b1 + 1, mlen) == 0;
}

/* 在当前枚举结果中查找保存的显示输出：先精确比较；未命中时再按稳定身份
 * （适配器 + 显示器 PnP）唯一匹配。若存在多个同稳定身份的候选（例如两块
 * 同型号屏且都没拿到实例号），不猜测，返回 -1 让用户重新选择。 */
static int
display_output_find_choice(const char *saved)
{
	if (saved == NULL || saved[0] == '\0') {
		return -1;
	}
	int fuzzy = -1;
	int fuzzy_count = 0;
	for (int i = 0; i < g_out_choice_n; i++) {
		if (strcmp(g_out_choices[i].token, saved) == 0) {
			return i;
		}
		if (display_output_tokens_same_target(saved, g_out_choices[i].token)) {
			fuzzy = i;
			fuzzy_count++;
		}
	}
	return fuzzy_count == 1 ? fuzzy : -1;
}

/* 运行前提检查：空 / 未保存 / 已保存但当前不在可选列表中。 */
static enum display_output_status
display_output_status(bool force_refresh)
{
	char cur[512];
	display_output_current(cur, (int)sizeof(cur));
	if (cur[0] == '\0') {
		return DISPLAY_OUTPUT_EMPTY;
	}
	int idx = display_output_setting_index();
	if (idx >= 0 && is_changed(idx)) {
		return DISPLAY_OUTPUT_UNSAVED;
	}
	refresh_display_outputs(force_refresh);
	if (display_output_find_choice(cur) >= 0) {
		return DISPLAY_OUTPUT_OK;
	}
	return DISPLAY_OUTPUT_MISSING;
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

/* 把旧配置里过期的 GDI 设备名刷新为当前枚举到的规范 token，并同步写回当前
 * 眼镜档案。只在适配器 + 显示器 PnP 稳定身份唯一命中时执行。 */
static bool
display_output_migrate_saved_token(void)
{
	int idx = display_output_setting_index();
	if (idx < 0 || g_val[idx][0] == '\0' || is_null(g_val[idx])) {
		return false;
	}
	char cur[512];
	val_unquote(idx, cur, (int)sizeof(cur));
	if (cur[0] == '\0') {
		return false;
	}
	refresh_display_outputs(true);
	int found = display_output_find_choice(cur);
	if (found < 0) {
		return false;
	}
	const char *canonical = g_out_choices[found].token;
	if (strcmp(canonical, cur) == 0) {
		return false; /* 已经是当前设备名，无需刷写 */
	}
	char quoted[OUTPUT_TOKEN_MAX + 4];
	snprintf(quoted, sizeof(quoted), "\"%s\"", canonical);
	snprintf(g_val[idx], sizeof(g_val[idx]), "%s", quoted);
	snprintf(g_orig[idx], sizeof(g_orig[idx]), "%s", quoted);
	bool ok = config_save();
	if (ok && g_dev.present && g_dev.serial[0] != '\0') {
		char dir[256];
		snprintf(dir, sizeof(dir), "%s\\%s", PROFILE_ROOT, g_dev.serial);
		char dst[320];
		snprintf(dst, sizeof(dst), "%s\\hwrx.config.json", dir);
		CopyFileA(CONFIG_PATH, dst, FALSE);
	}
	return ok;
}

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
	g_svc_running = false;
	g_host_running = false;
	/* 两个进程名共用一次进程快照，而不是每秒 2 次各遍历一遍完整进程表。 */
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap != INVALID_HANDLE_VALUE) {
		PROCESSENTRY32W pe = {0};
		pe.dwSize = sizeof(pe);
		if (Process32FirstW(snap, &pe)) {
			do {
				if (!g_svc_running && _wcsicmp(pe.szExeFile, L"monado-service.exe") == 0) {
					g_svc_running = true;
				}
				if (!g_host_running && _wcsicmp(pe.szExeFile, L"posehost.exe") == 0) {
					g_host_running = true;
				}
				if (g_svc_running && g_host_running) break;
			} while (Process32NextW(snap, &pe));
		}
		CloseHandle(snap);
	}
	g_tracking = pose_shm_alive();
}

static void
runtime_stop(void)
{
	/* Ask first, force second: taskkill without /F posts WM_CLOSE, which makes
	 * hwrx-desktop exit through its own quit path and makes monado-service set
	 * its close event and tear down from the main loop (up to ~3 s for XR
	 * clients). Only what is still alive after that is terminated. */
	system("taskkill /IM hwrx-desktop.exe >nul 2>&1");
	system("taskkill /IM monado-service.exe >nul 2>&1");
	system("taskkill /IM posehost.exe >nul 2>&1");
	for (int i = 0; i < 50; i++) {
		if (!proc_running(L"hwrx-desktop.exe") && !proc_running(L"monado-service.exe") &&
		    !proc_running(L"posehost.exe"))
			break;
		Sleep(100);
	}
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

/* ------------------------------------------------------------------ */
/* Startup / close state machine                                      */
/* ------------------------------------------------------------------ */
/* Flow requested for the control centre:
 *   open window immediately -> "正在启动"
 *   close assistant + SteamVR -> "启动成功"
 *   then start runtime -> probe glasses -> show connected / missing
 * X button: "正在关闭" -> cleanup runtime -> close window only.
 * OpenVR row: same cleanup -> close window -> open official assistant. */
#define HWRX_WM_CLOSE_NOW (WM_APP + 0x51)

static int g_boot_mode = 0;
static int g_boot_direct = 0; /* --boot-direct: wait for an already-open official assistant to be closed before starting */
static volatile LONG g_closing = 0;
static volatile LONG g_abort_boot = 0;
static volatile LONG g_close_requested = 0;
static volatile LONG g_close_open_assistant = 0;
/* While this control centre is open on the OpenXR side, our runtime is kept
 * alive: stop/fix anything that would hand the glasses or the OpenXR loader
 * to another runtime, and restart monado-service if it dies on its own. */
static volatile LONG g_keep_runtime = 1;
/* 管理员权限启动保护：提升权限后 Windows 的 Vulkan loader 会忽略
 * VK_DRIVER_FILES/VK_ICD_FILENAMES，只读系统注册的驱动；本机系统项为空，
 * 于是运行时枚举不到显卡并反复重启。控制中心检测到自身被提权时只提醒，
 * 不自动或手动拉起运行时，也不进入看护重试。 */
static int g_elevated = 0;
#define HWRX_ELEVATED_STATUS L"当前为管理员权限：请关闭本窗口，改用普通权限重新打开控制中心"
#define HWRX_ELEVATED_DETAIL L"当前以管理员权限运行控制中心。\n\nVulkan 加载器在管理员权限下会忽略显卡驱动配置，运行时将无法枚举到显卡并反复重启。\n\n请关闭本窗口，然后以普通权限重新打开控制中心。"
static volatile LONG g_runtime_worker_busy = 0;
static volatile LONG g_light_busy = 0;
static volatile LONG g_conflict_busy = 0;
static volatile LONG g_sync_busy = 0;
static ULONGLONG g_last_keep_try = 0;
static int g_keep_fail_count = 0;
static int g_keep_gave_up = 0;
static ULONGLONG g_last_conflict_clean = 0;
static ULONGLONG g_last_openxr_check = 0;
static wchar_t g_phase_text[200];

static void say(const wchar_t *msg);

static int
panel_process_is_elevated(void)
{
	HANDLE tok = NULL;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
	TOKEN_ELEVATION te;
	DWORD got = 0;
	int elevated = 0;
	if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &got) && te.TokenIsElevated) {
		elevated = 1;
	}
	CloseHandle(tok);
	return elevated;
}

static void
set_phase_text(const wchar_t *text)
{
	wcsncpy_s(g_phase_text, _countof(g_phase_text), text ? text : L"", _TRUNCATE);
	if (g_main != NULL) {
		InvalidateRect(g_main, NULL, FALSE);
	}
}

/* Small diagnostic log for the boot/close state machine. Written next to the
 * installed runtime so a failed close can be diagnosed without a debugger. */
static void
boot_log(const wchar_t *fmt, ...)
{
	if (g_root_w[0] == 0) {
		return;
	}
	wchar_t path[700];
	wchar_t line[600];
	swprintf_s(path, _countof(path), L"%ls\\hwrx-panel-boot.log", g_root_w);
	SYSTEMTIME st;
	GetLocalTime(&st);
	int n = swprintf_s(line, _countof(line), L"[%02u:%02u:%02u.%03u] ",
	                   (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond, (unsigned)st.wMilliseconds);
	va_list ap;
	va_start(ap, fmt);
	if (n >= 0 && n < (int)_countof(line)) {
		_vsnwprintf_s(line + n, _countof(line) - (size_t)n, _TRUNCATE, fmt, ap);
	}
	va_end(ap);
	FILE *f = NULL;
	if (_wfopen_s(&f, path, L"a, ccs=UTF-8") == 0 && f != NULL) {
		fwprintf(f, L"%ls\n", line);
		fclose(f);
	}
}

static DWORD
run_cmd_wait(const wchar_t *cmdline, DWORD timeout_ms, volatile LONG *abort_flag)
{
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	ZeroMemory(&pi, sizeof(pi));
	wchar_t cmdbuf[1400];
	if (cmdline == NULL || wcslen(cmdline) >= _countof(cmdbuf)) {
		return 0xFFFFFFFFu;
	}
	wcscpy_s(cmdbuf, _countof(cmdbuf), cmdline);
	if (!CreateProcessW(NULL, cmdbuf, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		return 0xFFFFFFFFu;
	}
	DWORD code = 0xFFFFFFFFu;
	ULONGLONG start = GetTickCount64();
	for (;;) {
		DWORD w = WaitForSingleObject(pi.hProcess, 100);
		if (w == WAIT_OBJECT_0) {
			GetExitCodeProcess(pi.hProcess, &code);
			break;
		}
		if ((abort_flag != NULL && *abort_flag) || GetTickCount64() - start > timeout_ms) {
			TerminateProcess(pi.hProcess, 0xFFFFFFFFu);
			break;
		}
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return code;
}

static DWORD
run_ps_wait(const wchar_t *script, const wchar_t *extra_args, DWORD timeout_ms, volatile LONG *abort_flag)
{
	if (script == NULL || script[0] == 0) {
		return 0xFFFFFFFFu;
	}
	wchar_t cmd[1200];
	swprintf_s(cmd, _countof(cmd),
	           L"powershell.exe -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%ls\" %ls",
	           script, extra_args ? extra_args : L"");
	return run_cmd_wait(cmd, timeout_ms, abort_flag);
}

static int read_active_runtime_value(DWORD wow, wchar_t *out, DWORD cap_chars);

static bool
path_in_dir(const wchar_t *path, const wchar_t *dir)
{
	if (path == NULL || dir == NULL) return false;
	size_t n = wcslen(dir);
	while (n > 0 && (dir[n - 1] == L'\\' || dir[n - 1] == L'/')) n--;
	if (n == 0) return false;
	if (_wcsnicmp(path, dir, n) != 0) return false;
	return path[n] == L'\\' || path[n] == L'/';
}

static bool
path_in_our_root(const wchar_t *path)
{
	if (g_root_w[0] == 0) return false;
	return path_in_dir(path, g_root_w);
}

/* Collect install folders of every OpenXR runtime registered on this PC
 * (HKLM Khronos OpenXR AvailableRuntimes + current ActiveRuntime, 64 and 32
 * bit views), excluding our own runtime.  Any process running from one of
 * those folders belongs to another OpenXR runtime stack (SteamVR, Oculus,
 * Virtual Desktop, another Monado/VectorXR/OXFR install, ...), so the
 * control centre can recognise and stop it without a hard-coded name list. */
#define HWRX_MAX_RT_DIRS 32
static void
add_other_runtime_dir(wchar_t (*dirs)[600], int *ndirs, const wchar_t *manifest)
{
	if (manifest == NULL || manifest[0] == 0) return;
	wchar_t tmp[700];
	wcsncpy_s(tmp, _countof(tmp), manifest, _TRUNCATE);
	wchar_t *s = wcsrchr(tmp, L'\\');
	if (s == NULL) return;
	*s = 0;
	if (tmp[0] == 0 || path_in_our_root(tmp)) return;
	for (int i = 0; i < *ndirs; i++) {
		if (_wcsicmp(dirs[i], tmp) == 0) return;
	}
	if (*ndirs < HWRX_MAX_RT_DIRS) {
		wcsncpy_s(dirs[*ndirs], 600, tmp, _TRUNCATE);
		(*ndirs)++;
	}
}

static int
collect_other_runtime_dirs(wchar_t (*dirs)[600])
{
	int nd = 0;
	static const DWORD views[2] = { KEY_WOW64_64KEY, KEY_WOW64_32KEY };
	for (int v = 0; v < 2; v++) {
		HKEY k = NULL;
		if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
		                  L"SOFTWARE\\Khronos\\OpenXR\\1\\AvailableRuntimes",
		                  0, KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS | views[v], &k) == ERROR_SUCCESS && k != NULL) {
			for (DWORD idx = 0; idx < 256; idx++) {
				wchar_t name[700];
				DWORD nlen = _countof(name);
				DWORD type = 0, data = 0, bytes = sizeof(data);
				LONG r = RegEnumValueW(k, idx, name, &nlen, NULL, &type, (LPBYTE)&data, &bytes);
				if (r == ERROR_NO_MORE_ITEMS) break;
				if (r != ERROR_SUCCESS) continue;
				if (type == REG_SZ || type == REG_EXPAND_SZ) {
					add_other_runtime_dir(dirs, &nd, name);
				}
			}
			RegCloseKey(k);
		}
		wchar_t active[700];
		if (read_active_runtime_value(views[v], active, _countof(active))) {
			add_other_runtime_dir(dirs, &nd, active);
		}
	}
	return nd;
}

static int
find_other_runtime_procs(DWORD *pids, int maxp)
{
	if (maxp <= 0) return 0;
	wchar_t dirs[HWRX_MAX_RT_DIRS][600];
	int nd = collect_other_runtime_dirs(dirs);
	if (nd == 0) return 0;
	int n = 0;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return 0;
	PROCESSENTRY32W pe;
	memset(&pe, 0, sizeof(pe));
	pe.dwSize = sizeof(pe);
	DWORD self = GetCurrentProcessId();
	if (Process32FirstW(snap, &pe)) {
		do {
			if (pe.th32ProcessID <= 4 || pe.th32ProcessID == self) continue;
			HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
			if (hp == NULL) continue;
			wchar_t path[700];
			DWORD cap = _countof(path);
			bool match = false;
			if (QueryFullProcessImageNameW(hp, 0, path, &cap)) {
				if (!path_in_our_root(path)) {
					for (int i = 0; i < nd; i++) {
						if (path_in_dir(path, dirs[i])) {
							match = true;
							break;
						}
					}
				}
			}
			CloseHandle(hp);
			if (match) {
				if (n < maxp) pids[n++] = pe.th32ProcessID;
				else return n;
			}
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
	return n;
}

/* 热点路径冲突检查。旧实现每 500 ms 按每个已知进程名遍历一次完整进程表（共 6 次快照），
 * 又在 find_other_runtime_procs() 里重新打开每个进程（仅控制中心就约占一个 CPU 核心的 15%）。
 * 现在一次快照同时覆盖名称列表和运行时目录检查；解析出的路径按 PID 缓存，注册表中的目录列表每 10 秒刷新一次
 * （新进程仍会立即检查，ActiveRuntime 本身另有每 2 秒一次的独立监视）。 */
#define CONFLICT_CACHE_MAX 512
struct conflict_proc_cache
{
	DWORD pid;
	DWORD gen;
	DWORD dirs_ver;
	bool other;
	wchar_t exe[64];
};
static bool
conflict_proc_running(void)
{
	static const wchar_t *names[] = {
		L"HwPCVRAssistant.exe", L"vrserver.exe", L"vrmonitor.exe",
		L"vrcompositor.exe", L"vrdashboard.exe", L"vrwebhelper.exe"
	};
	static wchar_t dirs[HWRX_MAX_RT_DIRS][600];
	static int ndirs = -1;
	static DWORD dirs_ver = 0;
	static DWORD dirs_tick = 0;
	static struct conflict_proc_cache cache[CONFLICT_CACHE_MAX];
	static DWORD gen = 1;

	DWORD now = GetTickCount();
	if (ndirs < 0 || (DWORD)(now - dirs_tick) >= 10000u) {
		wchar_t newdirs[HWRX_MAX_RT_DIRS][600];
		int nnew = collect_other_runtime_dirs(newdirs);
		bool changed = (ndirs != nnew);
		if (!changed) {
			for (int i = 0; i < nnew; i++) {
				if (_wcsicmp(dirs[i], newdirs[i]) != 0) {
					changed = true;
					break;
				}
			}
		}
		if (changed) {
			ndirs = nnew;
			for (int i = 0; i < nnew; i++) {
				wcsncpy_s(dirs[i], _countof(dirs[i]), newdirs[i], _TRUNCATE);
			}
			dirs_ver++;
			if (dirs_ver == 0) dirs_ver = 1;
		}
		dirs_tick = now;
	}
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return false;
	gen++;
	if (gen == 0) gen = 1;
	DWORD self = GetCurrentProcessId();
	bool found = false;
	PROCESSENTRY32W pe = {0};
	pe.dwSize = sizeof(pe);
	if (Process32FirstW(snap, &pe)) {
		do {
			DWORD pid = pe.th32ProcessID;
			if (pid <= 4 || pid == self) continue;
			for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
				if (_wcsicmp(pe.szExeFile, names[i]) == 0) {
					found = true;
					break;
				}
			}
			if (found) break;
			if (ndirs <= 0) continue;

			int slot = -1;
			int free_slot = -1;
			for (int k = 0; k < CONFLICT_CACHE_MAX; k++) {
				if (cache[k].pid == pid) {
					slot = k;
					break;
				}
				if (free_slot < 0 && cache[k].pid == 0) free_slot = k;
			}
			if (slot < 0) {
				slot = (free_slot >= 0) ? free_slot : 0;
				memset(&cache[slot], 0, sizeof(cache[slot]));
				cache[slot].pid = pid;
			}
			if (_wcsicmp(cache[slot].exe, pe.szExeFile) != 0) {
				wcsncpy_s(cache[slot].exe, _countof(cache[slot].exe), pe.szExeFile, _TRUNCATE);
				cache[slot].dirs_ver = 0;
				cache[slot].other = false;
			}
			cache[slot].gen = gen;
			if (cache[slot].dirs_ver != dirs_ver) {
				bool other = false;
				HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
				if (hp != NULL) {
					wchar_t path[700];
					DWORD cap = _countof(path);
					if (QueryFullProcessImageNameW(hp, 0, path, &cap) && !path_in_our_root(path)) {
						for (int i = 0; i < ndirs; i++) {
							if (path_in_dir(path, dirs[i])) {
								other = true;
								break;
							}
						}
					}
					CloseHandle(hp);
				}
				cache[slot].other = other;
				cache[slot].dirs_ver = dirs_ver;
			}
			if (cache[slot].other) {
				found = true;
				break;
			}
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
	for (int k = 0; k < CONFLICT_CACHE_MAX; k++) {
		if (cache[k].pid != 0 && cache[k].gen != gen) cache[k].pid = 0;
	}
	return found;
}

static void
close_conflicting_apps(void)
{
	static const wchar_t *names[] = {
		L"HwPCVRAssistant.exe", L"vrserver.exe", L"vrmonitor.exe",
		L"vrcompositor.exe", L"vrdashboard.exe", L"vrwebhelper.exe"
	};
	boot_log(L"closing conflicts begin");
	for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
		wchar_t cmd[256];
		swprintf_s(cmd, _countof(cmd), L"taskkill.exe /IM %ls", names[i]);
		DWORD rc = run_cmd_wait(cmd, 3000, NULL);
		if (proc_running(names[i])) {
			boot_log(L"taskkill %ls rc=%lu still running", names[i], rc);
		}
	}
	Sleep(300);
	for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
		if (proc_running(names[i])) {
			wchar_t cmd[256];
			swprintf_s(cmd, _countof(cmd), L"taskkill.exe /F /IM %ls", names[i]);
			DWORD rc = run_cmd_wait(cmd, 3000, NULL);
			boot_log(L"taskkill /F %ls rc=%lu", names[i], rc);
		}
	}
	/* Any process running from another registered OpenXR runtime's folder. */
	for (int pass = 0; pass < 2; pass++) {
		DWORD pids[HWRX_MAX_RT_DIRS];
		int np = find_other_runtime_procs(pids, HWRX_MAX_RT_DIRS);
		if (np <= 0) break;
		for (int i = 0; i < np; i++) {
			wchar_t cmd[256];
			swprintf_s(cmd, _countof(cmd), L"taskkill.exe /F /PID %lu", (unsigned long)pids[i]);
			DWORD rc = run_cmd_wait(cmd, 3000, NULL);
			boot_log(L"taskkill /F /PID %lu (other OpenXR runtime) rc=%lu", (unsigned long)pids[i], rc);
		}
		Sleep(200);
	}
	for (int i = 0; i < 15; i++) {
		if (!conflict_proc_running()) break;
		if (g_abort_boot) break;
		Sleep(100);
	}
	/* The official assistant is manifested requireAdministrator whenever it
	 * was started through ShellExecute runas, so a medium-integrity panel gets
	 * Access Denied from taskkill /F. Hand that case to the elevated scheduled
	 * task installed with the runtime (HwrxStopConflicts), which closes the
	 * assistant, SteamVR and any other registered OpenXR runtime silently
	 * without a UAC prompt. */
	if (conflict_proc_running()) {
		boot_log(L"still running after direct taskkill, triggering HwrxStopConflicts");
		DWORD rc = run_cmd_wait(L"schtasks.exe /Run /TN HwrxStopConflicts", 8000, NULL);
		boot_log(L"schtasks /Run HwrxStopConflicts rc=%lu", rc);
		if (rc == 0) {
			for (int i = 0; i < 200; i++) {
				if (!conflict_proc_running()) break;
				if (g_abort_boot) break;
				Sleep(100);
			}
		}
	}
	for (int i = 0; i < 50; i++) {
		if (!conflict_proc_running()) break;
		if (g_abort_boot) break;
		Sleep(100);
	}
	if (conflict_proc_running()) {
		boot_log(L"WARNING: conflicts remain after elevated stop task");
	} else {
		boot_log(L"conflicts closed");
	}
}

static bool
probe_glasses_now(void)
{
	if (g_reset_ps1[0] == 0) {
		return false;
	}
	DWORD rc = run_ps_wait(g_reset_ps1, L"-Quiet -ProbeOnly", 20000, &g_abort_boot);
	return rc == 0;
}

static void
spawn_overlay_after_close(void)
{
	if (g_switch_exe[0] == 0) {
		return;
	}
	wchar_t cmd[700];
	swprintf_s(cmd, _countof(cmd), L"\"%ls\" --overlay-only", g_switch_exe);
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	ZeroMemory(&pi, sizeof(pi));
	if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
	                   DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
	                   NULL, NULL, &si, &pi)) {
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}
}

static void
format_runtime_failure(DWORD rc, wchar_t *out, size_t out_count)
{
	const wchar_t *why = L"运行时启动脚本异常（详见安装目录 panel_guard.log）";
	switch (rc) {
	case 2: why = L"官方助手正在占用面板"; break;
	case 3: why = L"未检测到眼镜面板（请检查 HDMI/DP 转 Type-C 与供电）"; break;
	case 6: why = L"尚未选择显示输出（请到「显示」页选择并保存）"; break;
	case 7: why = L"已保存的显示输出不可用（请到「显示」页重新选择）"; break;
	case 8: why = L"当前以管理员权限运行（请用普通权限重新打开控制中心）"; break;
	case 9: why = L"运行时服务启动后立即退出（详见安装目录 panel_runtime.log）"; break;
	case 0xFFFFFFFFu: why = L"启动脚本未执行、被中止或执行超时"; break;
	default: break;
	}
	swprintf_s(out, out_count, L"%ls（错误码 %lu）", why, (unsigned long)rc);
}

/* Shared boot/restart body: close whatever owns the glasses, start our stack
 * while keeping this control centre window alive, then probe the glasses.
 * One recovery attempt (display reset -> start again) mirrors the hand-over. */
static DWORD
launch_runtime_and_probe(bool *glasses_out)
{
	if (glasses_out) *glasses_out = false;
	if (g_run_ps1[0] == 0) return 0xFFFFFFFFu;
	wchar_t extra[128] = L"";
	wchar_t script_copy[600];
	wcscpy_s(script_copy, _countof(script_copy), g_run_ps1);
	if (wcsstr(script_copy, L"run_runtime.ps1") != NULL) {
		swprintf_s(extra, _countof(extra), L"-BootPanelPid %lu", (unsigned long)GetCurrentProcessId());
	}
	DWORD rc = run_ps_wait(g_run_ps1, extra, 600000, &g_abort_boot);
	if (g_abort_boot) return rc;
	if (rc != 0) {
		/* Same single recovery attempt as the switch: let the display reset
		 * run once, then re-check the runtime guard. */
		run_ps_wait(g_reset_ps1, L"-Quiet", 60000, &g_abort_boot);
		if (!g_abort_boot) {
			Sleep(1500);
			rc = run_ps_wait(g_run_ps1, extra, 600000, &g_abort_boot);
		}
	}
	/* run_runtime.ps1 returns as soon as the stack is launched; if the service
	 * dies immediately (ICD / display failure) treat it as a failed start here
	 * so the keeper can count it, show the reason and eventually stop retrying. */
	if (!g_abort_boot && rc == 0) {
		Sleep(1200);
		runtime_refresh();
		if (!g_svc_running) {
			rc = 9;
		}
	}
	if (!g_abort_boot && glasses_out) {
		*glasses_out = probe_glasses_now();
	}
	return rc;
}

static DWORD WINAPI
boot_worker(void *unused)
{
	(void)unused;
	DWORD rc = 0xFFFFFFFFu;
	bool glasses = false;
	/* Mandatory first line: close the exclusive programs while the menu
	 * shows "正在启动". Direct launch (OpenXR.exe) first waits for a running
	 * official assistant to be closed by the user instead of killing it. */
	set_phase_text(L"正在启动");
	if (g_boot_direct && proc_running(L"HwPCVRAssistant.exe")) {
		boot_log(L"direct boot: official assistant is running, waiting for user to close it");
		set_phase_text(L"官方助手已打开，请关闭");
		while (!g_abort_boot && proc_running(L"HwPCVRAssistant.exe")) {
			Sleep(200);
		}
		if (g_abort_boot) {
			goto done;
		}
		boot_log(L"direct boot: official assistant closed, starting boot flow");
		set_phase_text(L"正在启动");
	}
	close_conflicting_apps();
	if (g_abort_boot) {
		goto done;
	}
	set_phase_text(L"启动成功");
	Sleep(450);
	if (g_abort_boot) {
		goto done;
	}

	set_phase_text(L"启动成功 · 正在启动运行时…");
	rc = launch_runtime_and_probe(&glasses);
	if (g_abort_boot) {
		goto done;
	}
	if (rc == 0) {
		g_keep_fail_count = 0;
		g_keep_gave_up = 0;
		set_phase_text(glasses ? L"启动成功 · 已检测到眼镜" : L"启动成功 · 未检测到眼镜接入");
	} else {
		wchar_t why[200];
		wchar_t text[360];
		format_runtime_failure(rc, why, _countof(why));
		swprintf_s(text, _countof(text), L"运行时启动失败：%ls", why);
		set_phase_text(text);
		boot_log(L"boot: runtime launch failed rc=%lu (%ls)", (unsigned long)rc, why);
	}
done:
	runtime_refresh();
	g_last_keep_try = GetTickCount64();
	InterlockedExchange(&g_runtime_worker_busy, 0);
	return 0;
}

static void
start_boot_flow(void)
{
	if (g_elevated) {
		InterlockedExchange(&g_keep_runtime, 0);
		set_phase_text(HWRX_ELEVATED_STATUS);
		boot_log(L"boot blocked: elevated process; please reopen control centre without administrator privileges");
		return;
	}
	enum display_output_status dst = display_output_status(false);
	if (dst != DISPLAY_OUTPUT_OK) {
		const wchar_t *m = display_output_status_text(dst);
		set_phase_text(m);
		boot_log(L"boot blocked: %ls", m);
		return;
	}
	InterlockedExchange(&g_abort_boot, 0);
	InterlockedExchange(&g_runtime_worker_busy, 1);
	g_keep_gave_up = 0;
	g_keep_fail_count = 0;
	set_phase_text(L"正在启动");
	HANDLE t = CreateThread(NULL, 0, boot_worker, NULL, 0, NULL);
	if (t != NULL) {
		CloseHandle(t);
	} else {
		InterlockedExchange(&g_runtime_worker_busy, 0);
	}
}

static DWORD WINAPI
close_worker(void *param)
{
	BOOL to_official = (param != NULL) ? TRUE : FALSE;
	if (g_switch_exe[0] != 0) {
		wchar_t cmd[700];
		swprintf_s(cmd, _countof(cmd), L"\"%ls\" --cleanup-runtime --keep-panel", g_switch_exe);
		run_cmd_wait(cmd, 180000, NULL);
	}
	InterlockedExchange(&g_close_open_assistant, to_official ? 1 : 0);
	InterlockedExchange(&g_close_requested, 1);
	if (g_main != NULL) {
		PostMessageW(g_main, HWRX_WM_CLOSE_NOW, 0, 0);
	}
	return 0;
}

static void
begin_close(bool to_official)
{
	if (InterlockedCompareExchange(&g_closing, 1, 0) != 0) {
		return;
	}
	InterlockedExchange(&g_abort_boot, 1);
	InterlockedExchange(&g_keep_runtime, 0);
	InterlockedExchange(&g_close_open_assistant, to_official ? 1 : 0);
	set_phase_text(L"正在关闭");
	if (g_main != NULL) {
		InvalidateRect(g_main, NULL, FALSE);
		UpdateWindow(g_main);
	}
	HANDLE t = CreateThread(NULL, 0, close_worker, (LPVOID)(INT_PTR)(to_official ? 1 : 0), 0, NULL);
	if (t != NULL) CloseHandle(t);
}

/* Panel light-up: HID PC-mode command + forced extend mode, in the background.
 * The button just kicks the script; the home page reads its log back. */
static ULONGLONG g_light_tick;

/* Bumped by the "视角重置" button; the desktop program re-anchors whenever it
 * sees the value change, so no restart is needed. */
static ULONGLONG g_recenter_stamp;
static unsigned long long g_preview_reset_stamp;

/* The glasses USB link lives behind PnP, so the button needs an elevated
 * helper. The installed HwrxStopConflicts task already runs elevated as the
 * logged-on user; leave a marker next to its script, then trigger the task.
 * If the task is unavailable (dev tree), run light_panel.ps1 directly.
 * The light helper has to stop the runtime while it re-initialises the panel,
 * so a worker waits for the light result and then brings the runtime back up:
 * an open control centre is the OpenXR side, and the runtime must stay alive
 * for as long as it is on screen. */
static size_t g_light_dbg_got;
static DWORD g_light_dbg_err;
static size_t
read_light_tail(char *buf, size_t cap)
{
	if (cap == 0) return 0;
	buf[0] = '\0';
	/* Wide CreateFileW with full sharing: fopen can fail with a sharing
	 * violation while Windows PowerShell's redirection still owns the log. */
	wchar_t path[700];
	swprintf_s(path, _countof(path), L"%ls\\panel_light.log", g_root_w);
	HANDLE h = CreateFileW(path, GENERIC_READ,
	                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) { g_light_dbg_err = GetLastError(); return 0; }
	LARGE_INTEGER sz;
	if (!GetFileSizeEx(h, &sz)) {
		CloseHandle(h);
		return 0;
	}
	long long n = (long long)sz.QuadPart;
	long long want_ll = (n < (long long)cap - 1) ? n : (long long)cap - 1;
	if (want_ll < 0) want_ll = 0;
	long long from = n - want_ll;
	LARGE_INTEGER pos;
	pos.QuadPart = from;
	if (!SetFilePointerEx(h, pos, NULL, FILE_BEGIN)) {
		CloseHandle(h);
		return 0;
	}
	DWORD want = (DWORD)want_ll;
	DWORD got = 0;
	if (!ReadFile(h, buf, want, &got, NULL)) got = 0;
	CloseHandle(h);
	/* Windows PowerShell's *>> redirection writes UTF-16LE while
	 * Add-Content -Encoding UTF8 writes UTF-8, so the file is mixed.  Drop
	 * NUL padding bytes so strstr()/strchr() can reach the UTF-8 marker at
	 * the end instead of stopping at the first UTF-16 NUL. */
	size_t w = 0;
	for (DWORD i = 0; i < got; i++) {
		unsigned char c = (unsigned char)buf[i];
		if (c == 0) continue;
		if ((c == 0xFF || c == 0xFE) && i + 1 < got && (i == 0 || (unsigned char)buf[i - 1] == 0)) continue;
		buf[w++] = (char)c;
	}
	buf[w] = '\0';
	g_light_dbg_got = w;
	g_light_dbg_err = 0;
	return w;
}

static DWORD WINAPI
light_worker(void *unused)
{
	(void)unused;
	bool ok = false;
	bool queued = false;
	wchar_t req[700];
	swprintf_s(req, _countof(req), L"%ls\\tools\\cycle-glasses.req", g_root_w);
	HANDLE h = CreateFileW(req, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
	                       FILE_ATTRIBUTE_NORMAL, NULL);
	if (h != INVALID_HANDLE_VALUE) {
		DWORD wrote = 0;
		WriteFile(h, "1", 1, &wrote, NULL);
		CloseHandle(h);
		queued = (wrote == 1);
	}
	if (queued) {
		DWORD rc = run_cmd_wait(L"schtasks.exe /Run /TN HwrxStopConflicts", 8000, NULL);
		if (rc != 0) {
			DeleteFileW(req);
			queued = false;
		}
	}
	if (queued) {
		ULONGLONG deadline = GetTickCount64() + 45000;
		while (GetTickCount64() < deadline) {
			if (g_closing || g_abort_boot) break;
			char buf[1400];
			if (read_light_tail(buf, sizeof(buf)) > 0) {
				if (strstr(buf, "[light] OK") != NULL) {
					ok = true;
					break;
				}
				if (strstr(buf, "[light] TIMEOUT") != NULL) break;
			}
			Sleep(300);
		}
	} else if (g_light_ps1[0] != 0) {
		run_ps_wait(g_light_ps1, L"", 45000, &g_abort_boot);
		char buf[1400];
		if (read_light_tail(buf, sizeof(buf)) > 0 && strstr(buf, "[light] OK") != NULL) ok = true;
	}
	g_light_tick = 0;
	if (g_boot_mode) {
		boot_log(L"light_worker result: ok=%d queued=%d got=%lu err=%lu root=%ls",
		         ok ? 1 : 0, queued ? 1 : 0, (unsigned long)g_light_dbg_got, (unsigned long)g_light_dbg_err, g_root_w);
	}
	if (g_closing || g_abort_boot) {
		InterlockedExchange(&g_light_busy, 0);
		return 0;
	}

	/* Let any earlier worker finish, then own the restart ourselves. */
	bool got_busy = false;
	for (int i = 0; i < 150; i++) {
		if (g_closing) break;
		if (InterlockedCompareExchange(&g_runtime_worker_busy, 1, 0) == 0) {
			got_busy = true;
			break;
		}
		Sleep(200);
	}
	if (!got_busy) {
		InterlockedExchange(&g_light_busy, 0);
		return 0;
	}
	InterlockedExchange(&g_abort_boot, 0);
	enum display_output_status dst = display_output_status(false);
	if (dst != DISPLAY_OUTPUT_OK) {
		const wchar_t *m = display_output_status_text(dst);
		if (g_boot_mode) set_phase_text(m);
		else say(m);
		InterlockedExchange(&g_runtime_worker_busy, 0);
		InterlockedExchange(&g_light_busy, 0);
		return 0;
	}
	if (g_boot_mode) {
		set_phase_text(ok ? L"点亮完成 · 正在启动运行时…" : L"点亮未确认 · 正在启动运行时…");
	} else {
		say(ok ? L"已点亮，正在启动运行时…" : L"点亮未确认，正在启动运行时…");
	}
	close_conflicting_apps();
	DWORD rc = 0xFFFFFFFFu;
	bool glasses = false;
	if (!g_abort_boot && !g_closing) {
		rc = launch_runtime_and_probe(&glasses);
	}
	runtime_refresh();
	if (rc == 0 && !g_svc_running) rc = 9;
	if (rc == 0) {
		g_keep_fail_count = 0;
		g_keep_gave_up = 0;
	}
	wchar_t why[200];
	why[0] = 0;
	if (rc != 0) {
		format_runtime_failure(rc, why, _countof(why));
		boot_log(L"light: runtime launch failed rc=%lu (%ls)", (unsigned long)rc, why);
	}
	if (!g_closing) {
		wchar_t text[300];
		if (g_boot_mode) {
			if (rc == 0) {
				set_phase_text(glasses ? (ok ? L"点亮完成 · 运行时已启动" : L"运行时已启动")
				                       : L"运行时已启动 · 未检测到眼镜接入");
			} else {
				swprintf_s(text, _countof(text), L"点亮完成 · 运行时启动失败：%ls", why);
				set_phase_text(text);
			}
		} else {
			if (rc == 0) {
				set_phase_text(L"");
				say(L"点亮完成，运行时已启动");
			} else {
				swprintf_s(text, _countof(text), L"点亮后运行时启动失败：%ls", why);
				set_phase_text(text);
				say(text);
			}
		}
	}
	g_last_keep_try = GetTickCount64();
	InterlockedExchange(&g_runtime_worker_busy, 0);
	InterlockedExchange(&g_light_busy, 0);
	return 0;
}

static void
panel_light(void)
{
	if (g_closing) return;
	if (g_elevated) {
		set_phase_text(HWRX_ELEVATED_STATUS);
		say(HWRX_ELEVATED_STATUS);
		return;
	}
	enum display_output_status dst = display_output_status(false);
	if (dst != DISPLAY_OUTPUT_OK) {
		const wchar_t *m = display_output_status_text(dst);
		if (g_boot_mode) set_phase_text(m);
		else say(m);
		return;
	}
	if (InterlockedCompareExchange(&g_light_busy, 1, 0) != 0) {
		say(L"正在点亮眼镜，请稍候…");
		return;
	}
	if (g_runtime_worker_busy) {
		InterlockedExchange(&g_light_busy, 0);
		say(L"运行时正在启动或重启，请稍候再点亮");
		return;
	}
	g_light_tick = GetTickCount64();
	/* Fresh run: never let the worker read the previous cycle's OK line. */
	wchar_t light_log_w[700];
	swprintf_s(light_log_w, _countof(light_log_w), L"%ls\\panel_light.log", g_root_w);
	DeleteFileW(light_log_w);
	if (g_boot_mode) set_phase_text(L"正在点亮眼镜…");
	say(L"正在点亮眼镜，完成后自动启动运行时…");
	HANDLE t = CreateThread(NULL, 0, light_worker, NULL, 0, NULL);
	if (t != NULL) {
		CloseHandle(t);
	} else {
		g_light_tick = 0;
		InterlockedExchange(&g_light_busy, 0);
		say(L"点亮线程启动失败，请重试");
	}
}

/* Short status for the home page: busy / lit / not lit. */
static const wchar_t *
panel_light_state(void)
{
	static wchar_t msg[96] = L"\x2014";
	static ULONGLONG last_read;
	ULONGLONG now = GetTickCount64();
	if (g_light_tick != 0 && now - g_light_tick < 10000) {
		return L"点亮中\x2026";
	}
	if (last_read != 0 && now - last_read < 500) {
		return msg;
	}
	last_read = now;

	char buf[700];
	size_t got = read_light_tail(buf, sizeof(buf));
	if (got == 0) {
		wcscpy_s(msg, 96, L"\x2014");
		return msg;
	}

	/* Last status line wins: the log is shared by repeated light cycles. */
	int kind = 0; /* 0 busy, 1 lit, 2 timeout, 3 see log */
	char *p = buf;
	while (p != NULL && *p != '\0') {
		char *e = strchr(p, '\n');
		if (e != NULL) {
			*e = '\0';
		}
		if (strstr(p, "[light] OK") != NULL) {
			kind = 1;
		} else if (strstr(p, "[light] TIMEOUT") != NULL) {
			kind = 2;
		} else if (strstr(p, "exit=") != NULL) {
			kind = 3;
		}
		if (e == NULL) {
			break;
		}
		p = e + 1;
	}
	if (kind == 1) {
		wcscpy_s(msg, 96, L"已点亮");
	} else if (kind == 2) {
		wcscpy_s(msg, 96, L"没亮：检查插拔/线");
	} else if (kind == 3) {
		wcscpy_s(msg, 96, L"见 panel_light.log");
	} else {
		wcscpy_s(msg, 96, L"点亮中\x2026");
	}
	return msg;
}

/* ------------------------------------------------------------------ */
/* Keep the OpenXR side alive while the control centre is open         */
/* ------------------------------------------------------------------ */
/* Requirement: an open OpenXR control centre always has our runtime running,
 * and no other runtime (official assistant / SteamVR / a hijacked ActiveRuntime)
 * is allowed to take over. The control centre calls this from its 500 ms timer.
 * All process/registry work runs in short-lived worker threads so the UI never
 * blocks; one worker per job at a time, with a cooldown to avoid kill loops. */
static int
read_active_runtime_value(DWORD wow, wchar_t *out, DWORD cap_chars)
{
	out[0] = 0;
	HKEY k = NULL;
	LONG rc = RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", 0,
	                        KEY_QUERY_VALUE | wow, &k);
	if (rc != ERROR_SUCCESS || k == NULL) return 0;
	DWORD type = 0;
	DWORD bytes = (cap_chars > 1 ? cap_chars - 1 : 0) * (DWORD)sizeof(wchar_t);
	LONG q = RegQueryValueExW(k, L"ActiveRuntime", NULL, &type, (LPBYTE)out, &bytes);
	RegCloseKey(k);
	if (q != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
		out[0] = 0;
		return 0;
	}
	out[cap_chars - 1] = 0;
	return 1;
}

static bool
active_runtime_view_is_ours(DWORD wow, const wchar_t *want)
{
	wchar_t got[700];
	if (!read_active_runtime_value(wow, got, _countof(got))) return false;
	wchar_t *p = got;
	while (*p == L' ' || *p == L'\t') p++;
	size_t n = wcslen(p);
	while (n > 0 && (p[n - 1] == L' ' || p[n - 1] == L'\t' || p[n - 1] == L'\r' || p[n - 1] == L'\n')) {
		p[--n] = 0;
	}
	if (n >= 2 && p[0] == L'"' && p[n - 1] == L'"') {
		p[n - 1] = 0;
		p++;
	}
	return _wcsicmp(p, want) == 0;
}

static bool
openxr_views_are_ours(void)
{
	if (g_root_w[0] == 0) return true;
	wchar_t m64[700], m32[700];
	swprintf_s(m64, _countof(m64), L"%ls\\runtime\\openxr_hwrx.json", g_root_w);
	swprintf_s(m32, _countof(m32), L"%ls\\runtime\\openxr_hwrx_x86.json", g_root_w);
	/* Dev tree has no packaged manifests; run_runtime.ps1 deliberately leaves
	 * the system runtime alone there, so do not churn the registry. */
	if (GetFileAttributesW(m64) == INVALID_FILE_ATTRIBUTES) return true;
	bool ok64 = active_runtime_view_is_ours(KEY_WOW64_64KEY, m64);
	if (GetFileAttributesW(m32) == INVALID_FILE_ATTRIBUTES) return ok64;
	return ok64 && active_runtime_view_is_ours(KEY_WOW64_32KEY, m32);
}

static DWORD WINAPI
keeper_conflicts_worker(void *unused)
{
	(void)unused;
	close_conflicting_apps();
	g_last_conflict_clean = GetTickCount64();
	InterlockedExchange(&g_conflict_busy, 0);
	return 0;
}

static DWORD WINAPI
keeper_sync_worker(void *unused)
{
	(void)unused;
	if (g_switch_exe[0] != 0) {
		wchar_t cmd[700];
		swprintf_s(cmd, _countof(cmd), L"\"%ls\" --sync-openxr", g_switch_exe);
		run_cmd_wait(cmd, 20000, NULL);
	}
	g_last_openxr_check = GetTickCount64();
	InterlockedExchange(&g_sync_busy, 0);
	return 0;
}

static DWORD WINAPI
keeper_restart_worker(void *unused)
{
	(void)unused;
	if (g_elevated || g_closing || g_abort_boot) {
		InterlockedExchange(&g_runtime_worker_busy, 0);
		return 0;
	}
	boot_log(L"keeper: runtime is down while control centre is open, restarting");
	if (g_boot_mode) {
		set_phase_text(L"正在启动运行时…");
	} else {
		say(L"正在启动运行时…");
	}
	if (!g_abort_boot && !g_closing) {
		close_conflicting_apps();
	}
	DWORD rc = 0xFFFFFFFFu;
	bool glasses = false;
	if (!g_abort_boot && !g_closing) {
		rc = launch_runtime_and_probe(&glasses);
	}
	runtime_refresh();
	wchar_t fail_why[200];
	fail_why[0] = 0;
	if (rc == 0 && g_svc_running) {
		g_keep_fail_count = 0;
		g_keep_gave_up = 0;
	} else {
		if (rc == 0) rc = 9;
		format_runtime_failure(rc, fail_why, _countof(fail_why));
		if (g_keep_fail_count < 5) g_keep_fail_count++;
		if (g_keep_fail_count >= 5) g_keep_gave_up = 1;
		boot_log(L"keeper: runtime launch failed rc=%lu attempt=%d/5 gave_up=%d (%ls)",
		         (unsigned long)rc, g_keep_fail_count, g_keep_gave_up, fail_why);
	}
	if (!g_closing) {
		wchar_t text[420];
		if (rc == 0 && g_svc_running) {
			if (g_boot_mode) {
				set_phase_text(glasses ? L"运行时已自动恢复" : L"运行时已自动恢复 · 未检测到眼镜接入");
			} else {
				set_phase_text(L"");
				say(L"运行时已自动恢复");
			}
		} else {
			swprintf_s(text, _countof(text),
			           g_keep_gave_up
			               ? L"运行时启动失败：%ls（已连续失败 5 次，停止自动重试，请检查后手动重试）"
			               : L"运行时启动失败：%ls（%d/5，稍后自动重试）",
			           fail_why, g_keep_fail_count);
			set_phase_text(text);
			say(text);
		}
	}
	g_last_keep_try = GetTickCount64();
	InterlockedExchange(&g_runtime_worker_busy, 0);
	return 0;
}

static void
runtime_keeper_tick(void)
{
	if (!g_keep_runtime || g_closing || g_close_requested) return;
	if (g_elevated) return;
	if (g_keep_gave_up) return;
	if (g_light_busy || g_runtime_worker_busy) return;
	ULONGLONG now = GetTickCount64();

	/* 不允许其他运行时在我们的 OpenXR 一侧工作。冲突判定结果缓存 1 秒：定时器每秒触发 2 次，
	 * 单次检查已足以在 1 秒轮询间隔内捕获抢占者。 */
	static ULONGLONG last_conflict_scan;
	static bool conflict_seen;
	if (now - last_conflict_scan >= 1000) {
		last_conflict_scan = now;
		conflict_seen = conflict_proc_running();
	}
	if (conflict_seen) {
		if (now - g_last_conflict_clean > 4000 &&
		    InterlockedCompareExchange(&g_conflict_busy, 1, 0) == 0) {
			boot_log(L"keeper: conflicting runtime detected, closing");
			if (g_boot_mode) set_phase_text(L"检测到其他运行时 · 正在关闭…");
			HANDLE t = CreateThread(NULL, 0, keeper_conflicts_worker, NULL, 0, NULL);
			if (t != NULL) CloseHandle(t);
			else InterlockedExchange(&g_conflict_busy, 0);
		}
		return;
	}

	if (!g_svc_running) {
		/* 显示输出尚未选择/已保存的选择当前不可用时，不自动重试启动运行时。 */
		if (display_output_status(false) != DISPLAY_OUTPUT_OK) {
			return;
		}
		/* Retry with backoff instead of hammering run_runtime.ps1 every few
		 * seconds when the glasses or panel is not available: 3s, 6s, 12s,
		 * 24s, capped at 30s. A successful start resets the counter. */
		DWORD backoff = 3000;
		if (g_keep_fail_count > 0) {
			backoff = 3000u << (g_keep_fail_count > 4 ? 4 : g_keep_fail_count - 1);
			if (backoff > 30000) backoff = 30000;
		}
		if (now - g_last_keep_try < backoff) return;
		if (InterlockedCompareExchange(&g_runtime_worker_busy, 1, 0) != 0) return;
		if (g_closing) {
			InterlockedExchange(&g_runtime_worker_busy, 0);
			return;
		}
		InterlockedExchange(&g_abort_boot, 0);
		g_last_keep_try = now;
		HANDLE t = CreateThread(NULL, 0, keeper_restart_worker, NULL, 0, NULL);
		if (t != NULL) CloseHandle(t);
		else InterlockedExchange(&g_runtime_worker_busy, 0);
		return;
	}

	/* Keep the system OpenXR loader pointed at this copy as well. */
	if (now - g_last_openxr_check >= 2000) {
		g_last_openxr_check = now;
		if (!openxr_views_are_ours() &&
		    InterlockedCompareExchange(&g_sync_busy, 1, 0) == 0) {
			boot_log(L"keeper: ActiveRuntime changed, re-syncing");
			HANDLE t = CreateThread(NULL, 0, keeper_sync_worker, NULL, 0, NULL);
			if (t != NULL) CloseHandle(t);
			else InterlockedExchange(&g_sync_busy, 0);
		}
	}
}

/* Manual restart (e.g. "保存并重启运行时") must go through the same guard so
 * the keeper timer cannot start a second run_runtime.ps1 at the same time. */
static void
kick_runtime_restart(const wchar_t *msg)
{
	if (g_closing) return;
	if (g_elevated) {
		InterlockedExchange(&g_keep_runtime, 0);
		set_phase_text(HWRX_ELEVATED_STATUS);
		say(HWRX_ELEVATED_STATUS);
		boot_log(L"runtime start blocked: elevated process");
		return;
	}
	/* A manual start/restart also clears the automatic retry give-up state. */
	g_keep_gave_up = 0;
	g_keep_fail_count = 0;
	enum display_output_status dst = display_output_status(false);
	if (dst != DISPLAY_OUTPUT_OK) {
		const wchar_t *m = display_output_status_text(dst);
		if (g_boot_mode) set_phase_text(m);
		else say(m);
		return;
	}
	if (InterlockedCompareExchange(&g_runtime_worker_busy, 1, 0) != 0) {
		say(L"运行时正在启动或重启，请稍候…");
		return;
	}
	InterlockedExchange(&g_abort_boot, 0);
	g_last_keep_try = GetTickCount64();
	if (msg != NULL) {
		if (g_boot_mode) set_phase_text(msg);
		else say(msg);
	}
	HANDLE t = CreateThread(NULL, 0, keeper_restart_worker, NULL, 0, NULL);
	if (t != NULL) {
		CloseHandle(t);
	} else {
		InterlockedExchange(&g_runtime_worker_busy, 0);
	}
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

static void
text_right(const wchar_t *s, float x, float y, float w, float h, IDWriteTextFormat *fmt, D2D1_COLOR_F c)
{
	DWRITE_TEXT_ALIGNMENT old = fmt->GetTextAlignment();
	fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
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
	A_ASSIST,
	A_MODE,  /* the single OpenXR <-> OpenVR switch */
	A_RECENTER,
	A_LIGHT,
	A_SELFCHECK,   /* write hwrx_selfcheck.txt for an issue report */
	A_APPLY_FACTORY,
	A_APPLY_CAL,
	A_SAVE,
	A_REVERT,
	A_SAVE_RESTART,
	A_PROFILE,     /* toggle controller profile Touch <-> Generic (applied at once) */
	A_BTNMAP_DEC,  /* arg: button index, previous target */
	A_BTNMAP_INC,  /* arg: button index, next target */
	A_BTNMAP_RESET,/* restore the default button map */
	A_CF20_RECENTER, /* ask hwrx-fusion.exe to reset the CF20 recenter origin */
	A_CF20_CONNECT,  /* scan for an unknown CF20, connect and archive it */
	A_CF20_FORGET,   /* disconnect current CF20 and remove it from the archive */
	A_CF20_PROFILE_NEXT, /* cycle to the next CF20 profile in profiles/ */
	A_CF20_PROFILES_OPEN, /* open the profiles directory in Explorer */
	A_CF20_PROFILE_NEW,   /* duplicate the active CF20 profile as custom-N.json */
	A_CF20_PROFILE_DELETE,/* delete the active non-default CF20 profile */
	A_CF20_ROLE_TOGGLE,   /* flip active CF20 profile role left/right */
	A_PREV_RES_DEC,      /* previous resolution preset for current preview aspect */
	A_PREV_RES_INC,      /* next resolution preset for current preview aspect */
	A_PREV_RESET,        /* ask the runtime to recreate/reshow the preview window */
	A_LAYER_TOGGLE,      /* arg: layer index from last scan */
	A_LAYER_DISABLE_ALL, /* restore default: all layers disabled, per-app rules cleared */
	A_LAYER_ADD_APP,     /* arg: layer index; pick an exe and add an enable rule */
	A_LAYER_RULE_TOGGLE, /* arg: per-app rule index from last scan */
	A_LAYER_RULE_DELETE, /* arg: per-app rule index */
	A_LAYER_RULES_CLEAR, /* clear per-app rules only */
	A_BLOCK_REMOVE,      /* arg: entry index in blocked-runtimes.txt */
	A_OUTPUT_PICK,       /* arg: index in g_out_choices; 手动选择显示输出 */
	A_LAUNCH_ADD,        /* pick exe/lnk and add to launcher */
	A_LAUNCH_ROW,        /* arg: launcher item index; single-click select */
	A_LAUNCH_RUN,        /* arg: launcher item index; launch with active GPU env */
	A_LAUNCH_REMOVE,     /* arg: launcher item index */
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

/* Launcher page state: entries are loaded from hwrx.desktop.state.launcher on
 * page entry and after add/remove/drop.  Launching only affects the child's
 * environment (hwrx_launcher_launch_index). */
static struct hwrx_launcher_entry g_launch_items[HWRX_LAUNCHER_MAX];
static int g_launch_n;
static int g_launch_sel = -1;
/* True when at least one unsaved edit belongs to a setting that only takes
 * effect after the runtime restarts; the header then offers only
 * "保存并重启运行时" instead of "保存". */
static bool g_dirty_restart;

static bool
setting_needs_restart(int idx)
{
	if (idx < 0 || idx >= NSET) {
		return false;
	}
	const struct setting *s = &SETTINGS[idx];
	/* These are written to hwrx.desktop.state (desktop/preview/IPD) or pushed
	 * live over the ext shared memory (CF20 offsets/profile/deadzone), so a
	 * plain save is enough. */
	if (strcmp(s->section, "desktop") == 0 || strcmp(s->section, "preview") == 0) {
		return false;
	}
	if (strcmp(s->section, "developer") == 0) {
		return false;
	}
	if (strcmp(s->section, "render") == 0 && strcmp(s->key, "ipd_mm") == 0) {
		return false;
	}
	if (strcmp(s->section, "cf20") == 0) {
		return strcmp(s->key, "enabled") == 0;
	}
	return true;
}

static void
refresh_dirty(void)
{
	g_dirty = false;
	g_dirty_restart = false;
	for (int i = 0; i < NSET; i++) {
		if (!is_changed(i)) {
			continue;
		}
		g_dirty = true;
		if (setting_needs_restart(i)) {
			g_dirty_restart = true;
		}
	}
}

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

static void
launcher_reload(void)
{
	wchar_t state_w[1200];
	wchar_t file[1200];
	g_launch_n = 0;
	if (!hwrx_launcher_state_w(g_state_path, state_w, _countof(state_w)) ||
	    !hwrx_launcher_state_to_launcher_file(state_w, file, _countof(file))) {
		return;
	}
	g_launch_n = hwrx_launcher_load(file, g_launch_items, HWRX_LAUNCHER_MAX);
	if (g_launch_sel >= g_launch_n) {
		g_launch_sel = -1;
	}
}

static bool
launcher_add_one(const wchar_t *path)
{
	wchar_t err[256];
	if (!hwrx_launcher_add_path(g_state_path, path, err, _countof(err))) {
		say(err[0] ? err : L"添加启动器条目失败");
		return false;
	}
	launcher_reload();
	wchar_t msg[256];
	swprintf_s(msg, _countof(msg), L"已添加到启动器：%ls", path);
	say(msg);
	return true;
}

static void
launcher_launch(int idx)
{
	wchar_t err[256];
	if (idx < 0 || idx >= g_launch_n) {
		return;
	}
	if (hwrx_launcher_launch_index(g_state_path, idx, err, _countof(err))) {
		wchar_t msg[256];
		swprintf_s(msg, _countof(msg), L"已启动（仅该程序使用当前显卡）：%ls", g_launch_items[idx].name);
		say(msg);
	} else {
		say(err[0] ? err : L"启动失败");
	}
}

static void
launcher_remove(int idx)
{
	wchar_t err[256];
	if (hwrx_launcher_remove_index(g_state_path, idx, err, _countof(err))) {
		launcher_reload();
		say(L"已移除启动器条目");
	} else {
		say(err[0] ? err : L"移除失败");
	}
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
/* Runtime takeover block list (blocked-runtimes.txt)                  */
/* Written by hwrx-guard.exe when another OpenXR runtime tries to take */
/* over; this page only shows entries and can move them out. Moving an */
/* entry out takes effect the next time the runtime (and its guard)    */
/* restarts, because the running guard keeps its loaded copy.          */
/* ------------------------------------------------------------------ */

#define BLOCK_MAX 128
#define BLOCK_FILE_MAX (256 * 1024)

struct block_item
{
	wchar_t dir[600];
	wchar_t exe[260];
	wchar_t name[260];
	wchar_t reason[360];
	wchar_t seen[80];
	wchar_t source[120];
	int line_no; /* 0-based physical line index in the file */
};

static struct block_item g_block[BLOCK_MAX];
static int g_block_n;
static bool g_block_loaded;

static int
block_path(wchar_t *out, int cap)
{
	if (g_root_w[0] == 0) {
		out[0] = 0;
		return 0;
	}
	swprintf_s(out, cap, L"%ls\\blocked-runtimes.txt", g_root_w);
	return 1;
}

static char *
block_read_file(DWORD *size_out)
{
	*size_out = 0;
	wchar_t path[700];
	if (!block_path(path, _countof(path))) return NULL;
	HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return NULL;
	LARGE_INTEGER sz;
	if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > BLOCK_FILE_MAX) {
		CloseHandle(h);
		return NULL;
	}
	DWORD n = (DWORD)sz.QuadPart;
	char *buf = (char *)malloc(n + 1);
	if (buf == NULL) {
		CloseHandle(h);
		return NULL;
	}
	DWORD got = 0;
	if (n > 0 && !ReadFile(h, buf, n, &got, NULL)) got = 0;
	CloseHandle(h);
	buf[got] = '\0';
	*size_out = got;
	return buf;
}

static void
utf8_to_wide(const char *s, int len, wchar_t *out, int cap)
{
	int n = 0;
	if (len > 0 && cap > 1) {
		n = MultiByteToWideChar(CP_UTF8, 0, s, len, out, cap - 1);
		if (n < 0) n = 0;
	}
	out[n] = 0;
}

static void
trim_wide(wchar_t *s)
{
	size_t n = wcslen(s);
	while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t' || s[n - 1] == L'\r' || s[n - 1] == L'\n')) {
		s[--n] = 0;
	}
	wchar_t *p = s;
	while (*p == L' ' || *p == L'\t') p++;
	if (p != s) memmove(s, p, (wcslen(p) + 1) * sizeof(wchar_t));
	while (n > 0 && (s[n - 1] == L'\\' || s[n - 1] == L'/')) s[--n] = 0;
}

/* Split one UTF-8 line by TAB into at most 6 wide fields. */
static void
block_parse_line(const char *line, int len, int line_no, struct block_item *it)
{
	wchar_t wide[1200];
	utf8_to_wide(line, len, wide, _countof(wide));
	/* Strip UTF-8 BOM decoded to U+FEFF and any trailing CR. */
	wchar_t *p = wide;
	if (*p == 0xFEFF) p++;
	size_t n = wcslen(p);
	while (n > 0 && (p[n - 1] == L'\r' || p[n - 1] == L'\n')) p[--n] = 0;

	wchar_t *fields[6] = {0};
	int nf = 0;
	fields[nf++] = p;
	for (wchar_t *q = p; *q != 0 && nf < 6; q++) {
		if (*q == L'\t') {
			*q = 0;
			fields[nf++] = q + 1;
		}
	}
	for (int i = 0; i < nf; i++) {
		trim_wide(fields[i]);
	}
	if (nf < 2 || fields[0][0] == 0 || fields[1][0] == 0) return;
	memset(it, 0, sizeof(*it));
	wcsncpy_s(it->dir, _countof(it->dir), fields[0], _TRUNCATE);
	wcsncpy_s(it->exe, _countof(it->exe), fields[1], _TRUNCATE);
	if (nf > 2) wcsncpy_s(it->name, _countof(it->name), fields[2], _TRUNCATE);
	if (nf > 3) wcsncpy_s(it->reason, _countof(it->reason), fields[3], _TRUNCATE);
	if (nf > 4) wcsncpy_s(it->seen, _countof(it->seen), fields[4], _TRUNCATE);
	if (nf > 5) wcsncpy_s(it->source, _countof(it->source), fields[5], _TRUNCATE);
	if (it->name[0] == 0) wcsncpy_s(it->name, _countof(it->name), it->exe, _TRUNCATE);
	it->line_no = line_no;
}

static void
block_load(void)
{
	g_block_n = 0;
	g_block_loaded = true;
	DWORD size = 0;
	char *buf = block_read_file(&size);
	if (buf == NULL) return;
	size_t start = 0;
	if (size >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
	    (unsigned char)buf[2] == 0xBF) {
		start = 3;
	}
	int line_no = 0;
	size_t pos = start;
	while (pos <= size) {
		size_t end = pos;
		while (end < size && buf[end] != '\n') end++;
		size_t len = end - pos;
		if (len > 0 && buf[pos + len - 1] == '\r') len--;
		/* skip blank and comment lines */
		size_t k = 0;
		while (k < len && (buf[pos + k] == ' ' || buf[pos + k] == '\t')) k++;
		if (k < len && buf[pos + k] != '#') {
			if (g_block_n < BLOCK_MAX) {
				block_parse_line(buf + pos, (int)len, line_no, &g_block[g_block_n]);
				if (g_block[g_block_n].exe[0] != 0) g_block_n++;
			}
		}
		line_no++;
		if (end >= size) break;
		pos = end + 1;
	}
	free(buf);
}

/* A removed entry is remembered as a tombstone so the guard does not simply
 * re-add the same process on the next runtime session when it is found again
 * through AvailableRuntimes/ActiveRuntime scanning. One line per removal:
 *   exe_dir<TAB>exe_name<TAB>removed_at
 * The guard treats a tombstone as an explicit "do not block this" decision. */
static void
block_append_tombstone(const struct block_item *it)
{
	wchar_t path[700], line[1400];
	swprintf_s(path, _countof(path), L"%ls\\blocked-removals.txt", g_root_w);
	SYSTEMTIME st;
	GetLocalTime(&st);
	swprintf_s(line, _countof(line), L"%ls\t%ls\t%04d-%02d-%02d %02d:%02d:%02d\r\n",
	           it->dir, it->exe, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
	HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
	                       FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) return;
	LARGE_INTEGER sz;
	sz.QuadPart = 0;
	GetFileSizeEx(h, &sz);
	DWORD wrote = 0;
	if (sz.QuadPart == 0) {
		const unsigned char bom[3] = {0xEF, 0xBB, 0xBF};
		WriteFile(h, bom, 3, &wrote, NULL);
	}
	int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, NULL, 0, NULL, NULL);
	if (bytes > 1) {
		char *u8 = (char *)malloc((size_t)bytes);
		if (u8 != NULL) {
			WideCharToMultiByte(CP_UTF8, 0, line, -1, u8, bytes, NULL, NULL);
			WriteFile(h, u8, (DWORD)(bytes - 1), &wrote, NULL);
			free(u8);
		}
	}
	CloseHandle(h);
}

static bool
block_remove_at(int idx)
{
	if (idx < 0 || idx >= g_block_n) return false;
	int target_line = g_block[idx].line_no;
	wchar_t path[700], tmp[720];
	if (!block_path(path, _countof(path))) return false;
	swprintf_s(tmp, _countof(tmp), L"%ls.tmp", path);

	DWORD size = 0;
	char *buf = block_read_file(&size);
	if (buf == NULL) return false;
	HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		free(buf);
		return false;
	}
	size_t start = 0;
	if (size >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
	    (unsigned char)buf[2] == 0xBF) {
		start = 3;
	}
	DWORD wrote = 0;
	bool ok = true;
	if (start == 3) {
		ok = WriteFile(h, buf, 3, &wrote, NULL) && wrote == 3;
	}
	size_t pos = start;
	int line_no = 0;
	while (ok && pos < size) {
		size_t end = pos;
		while (end < size && buf[end] != '\n') end++;
		size_t copy_end = (end < size) ? end + 1 : end;
		if (line_no != target_line) {
			DWORD w = (DWORD)(copy_end - pos);
			DWORD done = 0;
			if (!WriteFile(h, buf + pos, w, &done, NULL) || done != w) ok = false;
		}
		line_no++;
		pos = copy_end;
	}
	CloseHandle(h);
	free(buf);
	if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(tmp);
		return false;
	}
	block_append_tombstone(&g_block[idx]);
	return true;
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

/* ------------------------------------------------------------------ */
/* CF20 external-input live bridge (Local\HuaweiXR_ExtInput)           */
/* ------------------------------------------------------------------ */

static int
setting_index_of(const char *section, const char *key)
{
	for (int i = 0; i < NSET; i++) {
		if (strcmp(SETTINGS[i].section, section) == 0 && strcmp(SETTINGS[i].key, key) == 0) {
			return i;
		}
	}
	return -1;
}

static struct hwrx_ext_shm *
cf20_panel_map(DWORD access)
{
	HANDLE h = OpenFileMappingA(access, FALSE, HWREXT_SHM_NAME);
	if (h == NULL) {
		return NULL;
	}
	struct hwrx_ext_shm *s =
	    (struct hwrx_ext_shm *)MapViewOfFile(h, access, 0, 0, sizeof(*s));
	CloseHandle(h); /* view keeps its own reference */
	if (s == NULL) {
		return NULL;
	}
	if (s->magic != HWREXT_SHM_MAGIC || s->version != HWREXT_SHM_VERSION) {
		UnmapViewOfFile(s);
		return NULL;
	}
	return s;
}

static bool
cf20_panel_connected(void)
{
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_READ);
	if (s == NULL) {
		return false;
	}
	uint32_t now = (uint32_t)GetTickCount64();
	bool ok = false;
	if ((uint32_t)(now - s->tick_ms) <= 3000u) {
		for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
			const struct hwrx_ext_device *d = &s->dev[i];
			if (d->active && d->connected && d->source == HWREXT_SOURCE_CF20_BLE &&
			    d->quat_valid && (uint32_t)(now - d->tick_ms) <= 3000u) {
				ok = true;
				break;
			}
		}
	}
	UnmapViewOfFile(s);
	return ok;
}

/* Current CF20 hand role (HWREXT_ROLE_LEFT / RIGHT), right when unknown. */
static uint32_t
cf20_panel_role(void)
{
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_READ);
	if (s == NULL) {
		return HWREXT_ROLE_RIGHT;
	}
	uint32_t role = HWREXT_ROLE_RIGHT;
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		const struct hwrx_ext_device *d = &s->dev[i];
		if (d->active && d->source == HWREXT_SOURCE_CF20_BLE) {
			role = d->role;
			break;
		}
	}
	UnmapViewOfFile(s);
	return role;
}

static const char *
hwrx_source_name(uint32_t src)
{
	switch (src) {
	case HWREXT_SOURCE_CF20_BLE: return "CF20";
	case HWREXT_SOURCE_BLE_HID: return "BLE HID";
	case HWREXT_SOURCE_XINPUT: return "XInput";
	case HWREXT_SOURCE_RAW_HID: return "Raw HID";
	case HWREXT_SOURCE_STEAMVR_TRACKER: return "Tracker";
	default: return "Other";
	}
}

static const char *
hwrx_role_name(uint32_t role)
{
	switch (role) {
	case HWREXT_ROLE_LEFT: return "左手";
	case HWREXT_ROLE_RIGHT: return "右手";
	case HWREXT_ROLE_HEAD: return "头部";
	case HWREXT_ROLE_WAIST: return "腰部";
	default: return "未知";
	}
}

/* Summarize every active slot published by hwrx-fusion (not only CF20) so
 * XInput and future backends are visible in the control centre too. */
static void
cf20_panel_device_summary(char *out, size_t n)
{
	if (out == NULL || n == 0) {
		return;
	}
	out[0] = '\0';
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_READ);
	if (s == NULL) {
		snprintf(out, n, "未启动");
		return;
	}
	uint32_t now = (uint32_t)GetTickCount64();
	if ((uint32_t)(now - s->tick_ms) > 3000u) {
		UnmapViewOfFile(s);
		snprintf(out, n, "未启动或已停止");
		return;
	}
	size_t used = 0;
	int shown = 0;
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		const struct hwrx_ext_device *d = &s->dev[i];
		if (!d->active) {
			continue;
		}
		bool fresh = (uint32_t)(now - d->tick_ms) <= 3000u;
		char one[96];
		snprintf(one, sizeof(one), "%s%s%s%s%s", shown > 0 ? " / " : "", hwrx_source_name(d->source),
		         "(", hwrx_role_name(d->role), ")");
		size_t len = strlen(one);
		if (used + len + 12 >= n) {
			break;
		}
		memcpy(out + used, one, len + 1);
		used += len;
		if (fresh && d->connected) {
			char st[64];
			if (d->source == HWREXT_SOURCE_CF20_BLE) {
				if (d->battery_flags & 1u) {
					snprintf(st, sizeof(st), "[在线 电量%u%%]", (unsigned)d->battery_level);
				} else {
					snprintf(st, sizeof(st), "[在线 电量未知]");
				}
			} else {
				snprintf(st, sizeof(st), "[在线]");
			}
			size_t sl = strlen(st);
			if (used + sl + 1 < n) {
				memcpy(out + used, st, sl + 1);
				used += sl;
			}
		} else {
			const char *st = "[离线]";
			size_t sl = strlen(st);
			if (used + sl + 1 < n) {
				memcpy(out + used, st, sl + 1);
				used += sl;
			}
		}
		shown++;
	}
	UnmapViewOfFile(s);
	if (shown == 0) {
		snprintf(out, n, "无");
	}
}

static void
kit_panel_battery_summary(char *out, size_t n)
{
	HANDLE map = OpenFileMappingA(FILE_MAP_READ, FALSE, HWRX_INPUT_SHM_NAME);
	if (map == NULL) {
		snprintf(out, n, "未连接 / 未启动");
		return;
	}
	struct hwrx_shm_input_block *b = (struct hwrx_shm_input_block *)MapViewOfFile(
	    map, FILE_MAP_READ, 0, 0, sizeof(*b));
	CloseHandle(map);
	if (b == NULL) {
		snprintf(out, n, "未连接 / 未启动");
		return;
	}
	{
		char l[24] = "未连接", r[24] = "未连接";
		if (b->in.battery_valid[0]) snprintf(l, sizeof(l), "%u%%", (unsigned)b->in.battery_level[0]);
		if (b->in.battery_valid[1]) snprintf(r, sizeof(r), "%u%%", (unsigned)b->in.battery_level[1]);
		snprintf(out, n, "左 %s / 右 %s", l, r);
	}
	UnmapViewOfFile(b);
}

#define PANEL_MAX_PROFILES 32

static int __cdecl
prof_name_cmp(const void *a, const void *b)
{
	return _stricmp((const char *)a, (const char *)b);
}

static bool
fusion_profiles_dir(char *out, size_t n)
{
	const char *env = getenv("HWRX_FUSION_PROFILES");
	if (env != NULL && env[0] != '\0' && GetFileAttributesA(env) != INVALID_FILE_ATTRIBUTES) {
		snprintf(out, n, "%s", env);
		return true;
	}
	char base[MAX_PATH];
	GetModuleFileNameA(NULL, base, MAX_PATH);
	char *slash = strrchr(base, '\\');
	if (slash != NULL) {
		*slash = '\0';
	}
	const char *rels[] = {"fusion\\profiles", "..\\fusion\\profiles", "profiles", "..\\..\\tools\\fusion\\profiles"};
	for (size_t i = 0; i < sizeof(rels) / sizeof(rels[0]); i++) {
		char cand[MAX_PATH];
		snprintf(cand, sizeof(cand), "%s\\%s", base, rels[i]);
		DWORD attr = GetFileAttributesA(cand);
		if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
			char full[MAX_PATH];
			if (GetFullPathNameA(cand, MAX_PATH, full, NULL) > 0) {
				snprintf(out, n, "%s", full);
			} else {
				snprintf(out, n, "%s", cand);
			}
			return true;
		}
	}
	return false;
}

/* Sorted CF20-source profile file names (same ordering hwrx-fusion uses). */
static int
fusion_profile_files(const char *dir, char names[][MAX_PATH], int max)
{
	char pat[MAX_PATH];
	snprintf(pat, sizeof(pat), "%s\\*.json", dir);
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(pat, &fd);
	int n = 0;
	if (h != INVALID_HANDLE_VALUE) {
		do {
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
				continue;
			}
			char full[MAX_PATH];
			snprintf(full, sizeof(full), "%s\\%s", dir, fd.cFileName);
			FILE *f = fopen(full, "rb");
			bool is_cf20 = false;
			if (f != NULL) {
				char buf[4096];
				size_t got = fread(buf, 1, sizeof(buf) - 1, f);
				fclose(f);
				buf[got] = '\0';
				is_cf20 = strstr(buf, "\"cf20_ble\"") != NULL;
			}
			if (is_cf20 && n < max) {
				snprintf(names[n], MAX_PATH, "%s", fd.cFileName);
				n++;
			}
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	if (n > 1) {
		qsort(names, (size_t)n, MAX_PATH, prof_name_cmp);
	}
	return n;
}

static bool cf20_panel_profile_info(char *list, size_t n, uint32_t *count, uint32_t *req);

/* Active CF20 profile index: live shared-memory value when the dispatcher is
 * running, otherwise the saved config value (so file operations still target
 * the profile the user selected). */
static int
cf20_panel_current_index(int count)
{
	uint32_t req = 0;
	bool live = cf20_panel_profile_info(NULL, 0, NULL, &req);
	int ip = setting_index_of("cf20", "profile");
	int cur = 0;
	if (live) {
		cur = (int)req;
	} else if (ip >= 0) {
		cur = (int)lroundf(val_num(ip));
	}
	if (cur < 0 || cur >= count) {
		cur = 0;
	}
	return cur;
}

static void
fusion_profiles_touch_reload(const char *dir)
{
	char p[MAX_PATH];
	snprintf(p, sizeof(p), "%s\\.reload", dir);
	FILE *f = fopen(p, "wb");
	if (f != NULL) {
		fprintf(f, "%llu\n", (unsigned long long)GetTickCount64());
		fclose(f);
	}
}

/* Copy src to dst, replacing the top-level "name" string when possible so
 * duplicated profiles do not show the same display name. */
static bool
copy_profile_renamed(const char *src, const char *dst, const char *newname)
{
	FILE *f = fopen(src, "rb");
	if (f == NULL) {
		return false;
	}
	static char buf[65536];
	static char out[66000];
	size_t got = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[got] = '\0';
	const char *p = strstr(buf, "\"name\"");
	size_t out_len = 0;
	bool replaced = false;
	if (p != NULL) {
		const char *colon = strchr(p + 6, ':');
		const char *a = colon != NULL ? strchr(colon, '"') : NULL;
		const char *b = a != NULL ? strchr(a + 1, '"') : NULL;
		if (b != NULL) {
			size_t pre = (size_t)(a + 1 - buf);
			size_t nn = strlen(newname);
			size_t post = got - (size_t)(b - buf);
			if (pre + nn + post + 1 < sizeof(out)) {
				memcpy(out, buf, pre);
				memcpy(out + pre, newname, nn);
				memcpy(out + pre + nn, b, post);
				out_len = pre + nn + post;
				replaced = true;
			}
		}
	}
	if (!replaced) {
		memcpy(out, buf, got);
		out_len = got;
	}
	FILE *w = fopen(dst, "wb");
	if (w == NULL) {
		return false;
	}
	bool ok = fwrite(out, 1, out_len, w) == out_len;
	fclose(w);
	return ok;
}

/* Flip top-level "role" between left and right in a CF20 profile JSON.
 * Returns true on success and reports whether the new role is left. */
static bool
profile_flip_role(const char *path, bool *now_left)
{
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return false;
	}
	static char buf[65536];
	static char out[66000];
	size_t got = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[got] = '\0';
	const char *p = strstr(buf, "\"role\"");
	if (p == NULL) {
		return false;
	}
	const char *colon = strchr(p + 6, ':');
	const char *a = colon != NULL ? strchr(colon, '"') : NULL;
	const char *b = a != NULL ? strchr(a + 1, '"') : NULL;
	if (a == NULL || b == NULL) {
		return false;
	}
	bool was_left = ((size_t)(b - a - 1) == 4 && _strnicmp(a + 1, "left", 4) == 0);
	const char *nv = was_left ? "right" : "left";
	size_t pre = (size_t)(a + 1 - buf);
	size_t nn = strlen(nv);
	size_t post = got - (size_t)(b - buf);
	if (pre + nn + post + 1 >= sizeof(out)) {
		return false;
	}
	memcpy(out, buf, pre);
	memcpy(out + pre, nv, nn);
	memcpy(out + pre + nn, b, post);
	size_t out_len = pre + nn + post;
	FILE *w = fopen(path, "wb");
	if (w == NULL) {
		return false;
	}
	bool ok = fwrite(out, 1, out_len, w) == out_len;
	fclose(w);
	if (ok && now_left != NULL) {
		*now_left = !was_left;
	}
	return ok;
}

static void
cf20_panel_profile(char *out, size_t n)
{
	if (out == NULL || n == 0) {
		return;
	}
	out[0] = '\0';
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_READ);
	if (s == NULL) {
		return;
	}
	uint32_t now = (uint32_t)GetTickCount64();
	if ((uint32_t)(now - s->tick_ms) <= 3000u && s->active_profile[0] != '\0') {
		snprintf(out, n, "%s", s->active_profile);
	}
	UnmapViewOfFile(s);
}

static bool
cf20_panel_profile_info(char *list, size_t n, uint32_t *count, uint32_t *req)
{
	if (list != NULL && n > 0) {
		list[0] = '\0';
	}
	if (count != NULL) {
		*count = 0;
	}
	if (req != NULL) {
		*req = 0;
	}
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_READ);
	if (s == NULL) {
		return false;
	}
	uint32_t now = (uint32_t)GetTickCount64();
	bool ok = (uint32_t)(now - s->tick_ms) <= 3000u;
	if (ok) {
		if (count != NULL) {
			*count = s->profile_count;
		}
		if (req != NULL) {
			*req = s->profile_req;
		}
		if (list != NULL && n > 0) {
			snprintf(list, n, "%s", s->profile_list);
		}
	}
	UnmapViewOfFile(s);
	return ok;
}

static bool
cf20_panel_archive_path(char *out, size_t n)
{
	char buf[512] = {0};
	DWORD len = GetEnvironmentVariableA("HWRX_FUSION_CACHE", buf, (DWORD)sizeof(buf));
	if (len > 0 && len < sizeof(buf)) {
		snprintf(out, n, "%s", buf);
		return true;
	}
	len = GetEnvironmentVariableA("LOCALAPPDATA", buf, (DWORD)sizeof(buf));
	if (len > 0 && len < sizeof(buf)) {
		snprintf(out, n, "%s\\HuaweiXR\\fusion_cache.txt", buf);
		return true;
	}
	return false;
}

/* Count archived CF20 devices and return the last archived name (UTF-8->wide). */
static int
cf20_panel_archive_last(wchar_t *name_w, size_t nw)
{
	if (name_w != NULL && nw > 0) {
		name_w[0] = L'\0';
	}
	char path[512] = {0};
	if (!cf20_panel_archive_path(path, sizeof(path))) {
		return 0;
	}
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return 0;
	}
	int count = 0;
	int legacy_pending = 0;
	char last[128] = {0};
	char line[512];
	while (fgets(line, sizeof(line), f) != NULL) {
		size_t l = strlen(line);
		while (l > 0 && (line[l - 1] == '\r' || line[l - 1] == '\n')) {
			line[--l] = '\0';
		}
		if (strncmp(line, "dev=", 4) == 0) {
			const char *bar = strchr(line + 4, '|');
			const char *nm = bar != NULL ? bar + 1 : "";
			snprintf(last, sizeof(last), "%s", nm);
			count++;
		} else if (strncmp(line, "addr=", 5) == 0) {
			legacy_pending = 1;
		} else if (strncmp(line, "name=", 5) == 0 && legacy_pending) {
			snprintf(last, sizeof(last), "%s", line + 5);
			count++;
			legacy_pending = 0;
		}
	}
	fclose(f);
	if (name_w != NULL && nw > 0 && last[0] != '\0') {
		MultiByteToWideChar(CP_UTF8, 0, last, -1, name_w, (int)nw);
	}
	return count;
}

static bool
cf20_panel_request_connect(void)
{
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_ALL_ACCESS);
	if (s == NULL) {
		return false;
	}
	uint32_t now = (uint32_t)GetTickCount64();
	if ((uint32_t)(now - s->tick_ms) > 3000u) {
		UnmapViewOfFile(s);
		return false;
	}
	InterlockedIncrement((volatile LONG *)&s->connect_req);
	UnmapViewOfFile(s);
	return true;
}

static bool
cf20_panel_request_forget(void)
{
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_ALL_ACCESS);
	if (s == NULL) {
		return false;
	}
	uint32_t now = (uint32_t)GetTickCount64();
	if ((uint32_t)(now - s->tick_ms) > 3000u) {
		UnmapViewOfFile(s);
		return false;
	}
	InterlockedIncrement((volatile LONG *)&s->forget_req);
	UnmapViewOfFile(s);
	return true;
}

static void
cf20_panel_push_offsets(void)
{
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_ALL_ACCESS);
	if (s == NULL) {
		return; /* runtime/helper not running: values still saved in config */
	}
	int ir = setting_index_of("cf20", "offset_right_m");
	int iu = setting_index_of("cf20", "offset_up_m");
	int iff = setting_index_of("cf20", "offset_forward_m");
	int idz = setting_index_of("cf20", "deadzone");
	if (ir >= 0 && iu >= 0 && iff >= 0 && idz >= 0) {
		InterlockedIncrement((volatile LONG *)&s->cfg_seq);
		s->offset[0] = val_num(ir);
		s->offset[1] = val_num(iu);
		s->offset[2] = val_num(iff);
		s->deadzone = val_num(idz);
		InterlockedIncrement((volatile LONG *)&s->cfg_seq);
	}
	int ip = setting_index_of("cf20", "profile");
	if (ip >= 0) {
		float pv = val_num(ip);
		uint32_t want = pv > 0.0f ? (uint32_t)(pv + 0.5f) : 0u;
		if (s->profile_req != want) {
			s->profile_req = want;
			InterlockedIncrement((volatile LONG *)&s->profile_gen);
		}
	}
	UnmapViewOfFile(s);
}

static bool
cf20_panel_recenter(void)
{
	struct hwrx_ext_shm *s = cf20_panel_map(FILE_MAP_ALL_ACCESS);
	if (s == NULL) {
		return false;
	}
	InterlockedIncrement((volatile LONG *)&s->recenter_req);
	UnmapViewOfFile(s);
	return true;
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
	    {"render", "origin_offset_x"},
	    {"render", "origin_offset_y"},
	    {"render", "origin_offset_z"},
	    {"render", "fov_left"},
	    {"render", "fov_right"},
	    {"driver", "disable"},
	    {"driver", "origin_from_vendor"},
	    {"driver", "vendor_frame"},
	    {"input", "stick_deadzone_center"},
	    {"input", "stick_deadzone_outer"},
	    {"play_area", "radius"},
	    {"compositor", "window_taskbar"},
	    {"compositor", "allow_non_huawei_output"},
	    {"compositor", "compat_mode"},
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
	/* 「独占全屏（实验）」只在开发者选项打开时出现在选项列表里；
	 * 它是「抑制预览+强制保持前台」的固定组合，仅开发者模式可选。普通用户只能在直连（无边框全屏）与扩展（窗口合成）之间切换。 */
	if (strcmp(s->section, "compositor") == 0 && strcmp(s->key, "output_mode") == 0) {
		return dev_enabled() ? "direct|extended|exclusive" : "direct|extended";
	}
	return s->opts;
}

/* 枚举项在界面上的中文显示文本。配置文件里仍保存原始值（如 fifo/immediate）供运行时读取；
 * 菜单界面不显示这些英文键值，只做显示映射，不参与保存。 */
static const wchar_t *
enum_display_label(const struct setting *s, const char *raw)
{
	if (strcmp(s->section, "compositor") == 0 && strcmp(s->key, "present_mode") == 0) {
		if (strcmp(raw, "fifo") == 0) return L"垂直同步（防撕裂）";
		if (strcmp(raw, "mailbox") == 0) return L"低延迟（不撕裂）";
		if (strcmp(raw, "immediate") == 0) return L"最低延迟（允许撕裂）";
	}
	if (strcmp(s->section, "compositor") == 0 && strcmp(s->key, "output_mode") == 0) {
		/* 直连在本运行时里是眼镜面板上的无边框全屏，不是应用控制型真独占；
		 * exclusive 才是带 FSE 的实验选项，需在开发者选项打开后才可选。 */
		if (strcmp(raw, "direct") == 0) return L"直连（无边框全屏）";
		if (strcmp(raw, "extended") == 0) return L"扩展（窗口合成）";
		if (strcmp(raw, "exclusive") == 0) return L"独占全屏（实验）";
	}
	if (strcmp(s->section, "compositor") == 0 && strcmp(s->key, "refresh_hz") == 0) {
		if (strcmp(raw, "auto") == 0) return L"自动（跟随屏幕）";
		if (strcmp(raw, "90") == 0) return L"90 赫兹";
		if (strcmp(raw, "70") == 0) return L"70 赫兹";
	}
	if (strcmp(s->section, "driver") == 0 && strcmp(s->key, "seated_app_mode") == 0) {
		if (strcmp(raw, "auto") == 0) return L"自动识别";
		if (strcmp(raw, "force") == 0) return L"始终座位型";
		if (strcmp(raw, "off") == 0) return L"关闭";
	}
	if ((strcmp(s->section, "compositor") == 0 || strcmp(s->section, "driver") == 0) &&
	    strcmp(s->key, "log") == 0) {
		if (strcmp(raw, "info") == 0) return L"信息";
		if (strcmp(raw, "warn") == 0) return L"警告";
		if (strcmp(raw, "error") == 0) return L"错误";
		if (strcmp(raw, "debug") == 0) return L"调试";
	}
	if (strcmp(s->section, "preview") == 0 && strcmp(s->key, "fps") == 0) {
		if (strcmp(raw, "15") == 0) return L"15 帧/秒";
		if (strcmp(raw, "30") == 0) return L"30 帧/秒";
		if (strcmp(raw, "60") == 0) return L"60 帧/秒";
	}
	return NULL;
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
dof6_present(void)
{
	return g_dev.kit_product[0] != '\0';
}

static void mark_edited(int idx);

/* follow_center only makes sense in spatial-fixed mode with the 6DoF kit. */
static void
follow_center_autoclear(void)
{
	int fci = set_index("desktop", "follow_center");
	if (fci < 0 || !val_bool(fci)) {
		return;
	}
	if (desktop_mode_index() == 1 && dof6_present()) {
		return;
	}
	snprintf(g_val[fci], sizeof(g_val[fci]), "false");
	mark_edited(fci);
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

/* 当前是否选中了仅开发者可用的「独占全屏（实验）」输出方式。真独占期间
 * 运行时不会创建/显示桌面预览窗，因此相关设置项一并置灰不可操作。 */
static bool
output_mode_is_exclusive(void)
{
	int idx = set_index("compositor", "output_mode");
	if (idx < 0) {
		return false;
	}
	char cur[32];
	val_unquote(idx, cur, sizeof(cur));
	return strcmp(cur, "exclusive") == 0;
}

/* A row is disabled when it belongs to a mode that is not active. Disabled
 * rows stay visible (dimmed) so the user can see what switching back enables. */
static bool
setting_disabled(int idx)
{
	const struct setting *s = &SETTINGS[idx];
	if (strcmp(s->section, "preview") == 0 && output_mode_is_exclusive()) {
		return true;
	}
	if (strcmp(s->section, "desktop") != 0) {
		return false;
	}
	static const char *const front_keys[] = {"distance_pct", "height_pct", NULL};
	static const char *const space_keys[] = {"distance_m", "follow_center", NULL};
	int m = desktop_mode_index();
	if (desktop_key_in(s->key, front_keys)) {
		return m != 0;
	}
	if (strcmp(s->key, "curvature_deg") == 0) {
		return m != 0;
	}
	if (strcmp(s->key, "follow_center") == 0) {
		return m != 1 || !dof6_present();
	}
	if (desktop_key_in(s->key, space_keys)) {
		return m != 1;
	}
	return false;
}

/* Read the shared state file with DELETE sharing so the runtime's atomic
 * rename (temp -> hwrx.desktop.state) is never blocked by the control centre. */
static size_t
state_read_raw(char *buf, size_t cap)
{
	if (buf == NULL || cap < 2) {
		return 0;
	}
	buf[0] = '\0';
	HANDLE h = INVALID_HANDLE_VALUE;
	for (int attempt = 0; attempt < 20; attempt++) {
		h = CreateFileA(DESKTOP_STATE, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		                NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h != INVALID_HANDLE_VALUE) {
			break;
		}
		DWORD err = GetLastError();
		if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
			return 0;
		}
		Sleep(2);
	}
	if (h == INVALID_HANDLE_VALUE) {
		return 0;
	}
	DWORD got = 0;
	size_t n = 0;
	while (n + 1 < cap && ReadFile(h, buf + n, (DWORD)(cap - 1 - n), &got, NULL) && got != 0) {
		n += got;
	}
	CloseHandle(h);
	buf[n] = '\0';
	return n;
}

/* Keys written by the runtime itself (passthrough switch, IPD) live in the same
 * state file; desktop_state_write() rewrites the whole file, so carry them over. */
static int
state_read_int(const char *key, int fallback)
{
	char buf[2048];
	if (state_read_raw(buf, sizeof(buf)) == 0) {
		return fallback;
	}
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

/* Read one string key (e.g. the in-VR menu's selected desktop monitor) so
 * desktop_state_write(), which rewrites the whole file, does not drop it. */
static void
state_read_str(const char *key, char *out, size_t out_cap)
{
	if (out == NULL || out_cap == 0) {
		return;
	}
	out[0] = '\0';
	char buf[2048];
	if (state_read_raw(buf, sizeof(buf)) == 0) {
		return;
	}
	size_t klen = strlen(key);
	char *p = buf;
	while (*p != '\0') {
		char *eol = strchr(p, '\n');
		if (eol != NULL) {
			*eol = '\0';
		}
		if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
			char *cr = strchr(p + klen + 1, '\r');
			if (cr != NULL) {
				*cr = '\0';
			}
			snprintf(out, out_cap, "%s", p + klen + 1);
			return;
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
}

static void
desktop_state_write(void)
{
	int keep_passthrough = state_read_int("passthrough", 0);
	char keep_monitor[128];
	state_read_str("monitor", keep_monitor, sizeof(keep_monitor));
	char keep_monitor_id[192];
	state_read_str("monitor_id", keep_monitor_id, sizeof(keep_monitor_id));
	char keep_ipd[32];
	keep_ipd[0] = '\0';
	{
		char buf[2048];
		if (state_read_raw(buf, sizeof(buf)) > 0) {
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
	int dmode = desktop_mode_index();
	float front_dist = 0.6f + dval("distance_pct", 50.0f) * 0.018f;
	fprintf(f, "distance=%.2f\n", dmode == 0 ? front_dist : dval("distance_m", 1.3f));
	fprintf(f, "width=%.2f\n", dval("width_m", 1.8f));
	fprintf(f, "curvature=%.0f\n", dmode == 0 ? dval("curvature_deg", 0.0f) : 0.0f);
	fprintf(f, "opacity=%.2f\n", dval("opacity", 1.0f));
	fprintf(f, "follow=%d\n", dmode == 0 ? 1 : 0);
	fprintf(f, "fixed=%d\n", dmode == 1 ? 1 : 0);
	fprintf(f, "follow_center=%d\n", (dmode == 1 && dof6_present() && dbool("follow_center", 0)) ? 1 : 0);
	fprintf(f, "distance_pct=%.0f\n", dval("distance_pct", 50.0f));
	fprintf(f, "height_pct=%.0f\n", dval("height_pct", 50.0f));
	{
		int pe = set_index("preview", "enabled");
		fprintf(f, "preview_enabled=%d\n", pe >= 0 && val_bool(pe) ? 1 : 0);
	}
	{
		int ai = enum_index("preview", "aspect");
		fprintf(f, "preview_aspect=%d\n", ai < 0 ? 0 : ai);
	}
	{
		int wi = set_index("preview", "width");
		int hi = set_index("preview", "height");
		fprintf(f, "preview_width=%.0f\n", wi >= 0 ? (double)val_num(wi) : 960.0);
		fprintf(f, "preview_height=%.0f\n", hi >= 0 ? (double)val_num(hi) : 540.0);
	}
	{
		int fi = set_index("preview", "fps");
		int fps = 30;
		if (fi >= 0 && g_val[fi][0] != '\0') {
			fps = atoi(g_val[fi]);
		}
		fprintf(f, "preview_fps=%d\n", fps);
	}
	fprintf(f, "recenter=%llu\n", (unsigned long long)g_recenter_stamp);
	fprintf(f, "passthrough=%d\n", keep_passthrough);
	if (keep_monitor[0] != '\0') {
		fprintf(f, "monitor=%s\n", keep_monitor);
	}
	if (keep_monitor_id[0] != '\0') {
		fprintf(f, "monitor_id=%s\n", keep_monitor_id);
	}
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
	{
		/* Preserve the runtime-facing reset token across ordinary saves; only the
		 * reset button changes it. */
		unsigned long long token = g_preview_reset_stamp;
		if (token == 0) {
			token = (unsigned long long)state_read_int("preview_reset", 0);
		}
		if (token > 0) {
			fprintf(f, "preview_reset=%llu\n", token);
		}
	}
	fclose(f);
}

/* 兼容旧版呼出菜单：旧版可能单独改写 compositor.present_mode。若控制中心本次
 * 没有编辑这一项，保存前先从磁盘重新读取该值，避免用启动时的旧值覆盖外部修改；
 * 如果用户在控制中心改过这一项，则以界面值为准。新版本呼出菜单已不再提供垂直同步开关。 */
static void
present_mode_resync_if_unedited(void)
{
	int idx = set_index("compositor", "present_mode");
	if (idx < 0 || strcmp(g_val[idx], g_orig[idx]) != 0) {
		return;
	}
	char *t = NULL;
	int n = load_file(CONFIG_PATH, &t);
	if (n <= 0 || t == NULL) {
		return;
	}
	const char *k = strstr(t, "\"present_mode\"");
	if (k != NULL) {
		const char *p = k + strlen("\"present_mode\"");
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
		if (*p == ':') {
			p++;
			while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
			if (*p == '"') {
				p++;
				const char *e = strchr(p, '"');
				if (e != NULL) {
					size_t len = (size_t)(e - p);
					if ((len == 3 && _strnicmp(p, "fifo", 3) == 0) ||
					    (len == 7 && _strnicmp(p, "mailbox", 7) == 0) ||
					    (len == 9 && _strnicmp(p, "immediate", 9) == 0)) {
						char v[16];
						memcpy(v, p, len);
						v[len] = '\0';
						/* 这里从磁盘读回的是不带引号的裸值（fifo/mailbox/immediate），
						 * 而 g_val 存放的是 JSON 值片段，config_save() 会原样写回；
						 * 必须补上双引号，否则保存后 present_mode 会变成非法 JSON。 */
						snprintf(g_val[idx], sizeof(g_val[idx]), "\"%s\"", v);
					}
				}
			}
		}
	}
	free(t);
}

/* Write config and mirror it into the per-unit profile. */
static void
save_all(void)
{
	present_mode_resync_if_unedited();
	if (!config_save()) {
		say(L"保存失败：配置无法写入");
		return;
	}
	desktop_state_write();
	dev_mode_sync();
	cf20_panel_push_offsets();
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
	g_dirty_restart = false;
	orig_sync();
	{
		int rsi = set_index("compositor", "scale_percent");
		if (rsi >= 0 && val_num(rsi) > 100.0f) {
			say(L"已保存到配置：注意渲染缩放超过 100%，显卡性能不足时会掉帧并出现拖影，建议保持 100%");
		} else {
			say(L"已保存到配置");
		}
	}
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
		ensure_render_pose_keys();
		ensure_developer_section();
		ensure_cf20_section();
		ensure_preview_section();
		ensure_compositor_taskbar_key();
		ensure_compositor_refresh_key();
		ensure_compositor_display_output_key();
		ensure_compositor_allow_non_huawei_key();
		ensure_compositor_compat_mode_key();
		ensure_preferred_image_count_default();
		ensure_output_mode_dev_guard();
		ensure_allow_non_huawei_dev_guard();
		ensure_compat_mode_dev_guard();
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

/* DPI + window proportional zoom.
 *
 * The whole control-centre UI is laid out in a fixed logical width
 * (UI_BASE_CLIENT_W, matching the default 1180 px outer window at 96 DPI).
 * g_dpi_scale = window DPI / 96; window width zoom = physical client width /
 * (UI_BASE_CLIENT_W * g_dpi_scale); g_view_scale is the product and maps
 * logical DIPs to physical pixels for both Direct2D (via the render target
 * DPI) and mouse hit testing.  Widening or shrinking the window therefore
 * scales every control, card and glyph uniformly and stays vector-sharp. */
#define UI_BASE_CLIENT_W 1165.0f

static float g_dpi_scale = 1.0f;
static float g_view_scale = 1.0f;
static float g_mouse_x = -1.0f, g_mouse_y = -1.0f;

static UINT
ui_dpi_of(HWND hwnd)
{
	UINT dpi = 96;
	if (hwnd != NULL) {
		dpi = GetDpiForWindow(hwnd);
	} else {
		HDC dc = GetDC(NULL);
		if (dc != NULL) {
			dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
			ReleaseDC(NULL, dc);
		}
	}
	if (dpi < 96) dpi = 96;
	if (dpi > 480) dpi = 480;
	return dpi;
}

static void
ui_update_scale(HWND hwnd)
{
	g_dpi_scale = (float)ui_dpi_of(hwnd) / 96.0f;
}

static float
ui_view_scale_for_client(UINT cw)
{
	if (cw == 0 || g_dpi_scale <= 0.0f) {
		return g_dpi_scale > 0.0f ? g_dpi_scale : 1.0f;
	}
	float zoom = (float)cw / (UI_BASE_CLIENT_W * g_dpi_scale);
	if (zoom < 0.2f) zoom = 0.2f;
	if (zoom > 5.0f) zoom = 5.0f;
	return g_dpi_scale * zoom;
}

/* Recompute logical client size and logical<->physical scale from the current
 * client rect and window DPI.  Drawing and hit testing always share the same
 * coordinate mapping. */
static void
ui_sync_metrics(HWND hwnd)
{
	RECT rc;
	if (hwnd == NULL || !GetClientRect(hwnd, &rc)) {
		return;
	}
	UINT cw = (UINT)(rc.right - rc.left);
	UINT ch = (UINT)(rc.bottom - rc.top);
	if (cw == 0 || ch == 0) {
		return;
	}
	ui_update_scale(hwnd);
	g_view_scale = ui_view_scale_for_client(cw);
	g_win_w = (float)cw / g_view_scale;
	g_win_h = (float)ch / g_view_scale;
}

static float
ui_mouse_x(LPARAM lp)
{
	return (g_view_scale > 0.0f ? (float)GET_X_LPARAM(lp) / g_view_scale : (float)GET_X_LPARAM(lp));
}

static float
ui_mouse_y(LPARAM lp)
{
	return (g_view_scale > 0.0f ? (float)GET_Y_LPARAM(lp) / g_view_scale : (float)GET_Y_LPARAM(lp));
}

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

/* Stepper buttons, matching the VR callout menu's obvious "-" / "+" keys.
 * The visual rectangle and add_hit() rectangle are the same x0..x1/y0..y1, so
 * clicking the glyph or any part of the key always works. */
#define PANEL_STEP_BTN_W 44.0f
#define PANEL_STEP_BTN_H 32.0f
#define PANEL_STEP_GAP 8.0f
#define PANEL_VALUE_RIGHT_OFFSET (4.0f + PANEL_STEP_BTN_W + PANEL_STEP_GAP + PANEL_STEP_BTN_W + 12.0f)

static void
draw_step_button(float x0, float y0, float x1, float y1, bool plus, bool disabled, bool hovered)
{
	D2D1_COLOR_F fill_c = disabled ? D2D1::ColorF(0.12f, 0.13f, 0.16f)
	                    : (hovered ? D2D1::ColorF(0.22f, 0.60f, 1.0f) : D2D1::ColorF(0.16f, 0.30f, 0.50f));
	D2D1_COLOR_F edge_c = disabled ? D2D1::ColorF(0.26f, 0.28f, 0.33f)
	                    : (hovered ? D2D1::ColorF(1.0f, 0.95f, 0.65f) : D2D1::ColorF(0.62f, 0.82f, 1.0f));
	D2D1_COLOR_F glyph_c = disabled ? D2D1::ColorF(0.38f, 0.40f, 0.45f)
	                     : (hovered ? D2D1::ColorF(1.0f, 0.98f, 0.86f) : D2D1::ColorF(0.95f, 0.97f, 1.0f));

	g_brush->SetColor(fill_c);
	g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x1, y1), 7.0f, 7.0f), g_brush);
	g_brush->SetColor(edge_c);
	g_rt->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, y0, x1, y1), 7.0f, 7.0f), g_brush,
	                           hovered ? 3.0f : 2.0f);

	float cx = (x0 + x1) * 0.5f;
	float cy = (y0 + y1) * 0.5f;
	float half = 9.0f;
	float thick = 4.0f;
	g_brush->SetColor(glyph_c);
	g_rt->FillRoundedRectangle(
		D2D1::RoundedRect(D2D1::RectF(cx - half, cy - thick * 0.5f, cx + half, cy + thick * 0.5f), thick * 0.5f, thick * 0.5f),
		g_brush);
	if (plus) {
		g_rt->FillRoundedRectangle(
			D2D1::RoundedRect(D2D1::RectF(cx - thick * 0.5f, cy - half, cx + thick * 0.5f, cy + half), thick * 0.5f,
			                  thick * 0.5f),
			g_brush);
	}
}

/* Right-aligned pair of step keys: [−] [+] ending at rx - 4. */
static void
draw_step_buttons(float rx, float y, int dec_act, int inc_act, int arg, bool disabled)
{
	float by0 = y + (ROW_H - PANEL_STEP_BTN_H) * 0.5f;
	float by1 = by0 + PANEL_STEP_BTN_H;
	float plus_x1 = rx - 4.0f;
	float plus_x0 = plus_x1 - PANEL_STEP_BTN_W;
	float minus_x1 = plus_x0 - PANEL_STEP_GAP;
	float minus_x0 = minus_x1 - PANEL_STEP_BTN_W;

	bool hover_minus = !disabled && g_mouse_x >= minus_x0 && g_mouse_x <= minus_x1 &&
	                   g_mouse_y >= by0 && g_mouse_y <= by1;
	bool hover_plus = !disabled && g_mouse_x >= plus_x0 && g_mouse_x <= plus_x1 &&
	                  g_mouse_y >= by0 && g_mouse_y <= by1;
	draw_step_button(minus_x0, by0, minus_x1, by1, false, disabled, hover_minus);
	draw_step_button(plus_x0, by0, plus_x1, by1, true, disabled, hover_plus);
	if (!disabled) {
		add_hit(minus_x0, by0, minus_x1, by1, dec_act, arg);
		add_hit(plus_x0, by0, plus_x1, by1, inc_act, arg);
	}
}

/* Value label area to the left of the two step keys. */
static void
step_value_text(const wchar_t *s, float rx, float y, bool disabled)
{
	text_right(s, rx - PANEL_VALUE_RIGHT_OFFSET - 210.0f, y, 210.0f, ROW_H, g_f_body,
	           disabled ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);
}

static void
draw_row(float x, float y, float w, int idx)
{
	const struct setting *s = &SETTINGS[idx];
	bool disabled = setting_disabled(idx);

	wchar_t label[128];
	wchar_t base_label[96];
	widen(s->label, base_label, 96);
	/* 所有只在开发者选项打开时才出现的设置，统一在名称前加【开发者】标记，
	 * 方便在画面、跟踪、输入、桌面等各页里一眼分辨哪些是隐藏调试项。 */
	if (setting_is_dev(idx)) {
		swprintf_s(label, 128, L"【开发者】%ls", base_label);
	} else {
		wcscpy_s(label, 128, base_label);
	}

	/* Whole row is hoverable so the tooltip works over the label too; the
	 * buttons drawn below are added later and win the hit test. */
	add_hit(x, y, x + w, y + ROW_H, A_NONE, idx);

	/* hover highlight */
	if (idx == g_hover && !disabled) {
		g_brush->SetColor(D2D1::ColorF(0.14f, 0.155f, 0.19f));
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - 8, y + 4, x + w, y + ROW_H - 4), 6, 6), g_brush);
	}

	text(label, x, y, w * 0.55f, ROW_H, g_f_body, disabled ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);

	float rx = x + w;
	/* An edited but unsaved row says so, right before its value. */
	if (is_changed(idx)) {
		g_brush->SetColor(C_ACCENT);
		g_rt->FillEllipse(
			D2D1::Ellipse(D2D1::Point2F(rx - PANEL_VALUE_RIGHT_OFFSET - 210.0f - 14.0f, y + ROW_H * 0.5f), 3.5f, 3.5f),
			g_brush);
	}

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
		const wchar_t *label = enum_display_label(s, cur);
		if (label != NULL) {
			swprintf_s(cw, 64, L"%ls", label);
		} else {
			widen(cur, cw, 64);
		}
		step_value_text(cw, rx, y, disabled);
		draw_step_buttons(rx, y, A_DEC, A_INC, idx, disabled);
		return;
	}

	if (s->kind == K_NUM_NULL && is_null(g_val[idx])) {
		text_right(L"自动", rx - PANEL_VALUE_RIGHT_OFFSET - 210.0f, y, 210.0f, ROW_H, g_f_body, C_DIM);
		draw_step_buttons(rx, y, A_DEC, A_INC, idx, disabled);
		return;
	}

	float v = val_num(idx);
	const wchar_t *unit = L"";
	wchar_t num[64];
	swprintf_s(num, 64, L"%g", (double)v);
	swprintf_s(buf, 96, L"%ls %ls", num, unit);
	step_value_text(buf, rx, y, disabled);
	draw_step_buttons(rx, y, A_DEC, A_INC, idx, disabled);
}

/* Card with section title and its rows; returns the bottom y. */
static float
draw_section_card(float x, float y, float w, const char *section, const wchar_t *title, int page)
{
	int rows[64];
	int n = 0;
	for (int i = 0; i < NSET && n < 64; i++) {
		if (SETTINGS[i].page == page && strcmp(SETTINGS[i].section, section) == 0) {
			if (display_output_row(i)) {
				continue; /* 「显示」页由专用列表卡绘制，不走通用设置行 */
			}
			if (display_allow_non_huawei_row(i)) {
				continue; /* 显示输出列表下方的开发者开关，由卡片自定义行绘制 */
			}
			if (setting_is_dev(i) && !dev_enabled()) {
				continue;
			}
			rows[n++] = i;
		}
	}
	if (n == 0) {
		return y;
	}

	bool cf20_card = (strcmp(section, "cf20") == 0 && page == P_INPUT);
	float h = 46.0f + n * ROW_H + 10.0f + (cf20_card ? 48.0f : 0.0f);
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
		add_hit(bx0, by0, bx1, by0 + 22.0f, A_DEF, 0);
	}
	text(title, x + 20, y + 10, w - 140, 24, g_f_small, C_DIM);

	float ry = y + 40;
	for (int k = 0; k < n; k++) {
		draw_row(x + 20, ry, w - 40, rows[k]);
		ry += ROW_H;
		if (cf20_card && k == 0) {
			/* Under the "启用 CF20 蓝牙手柄" switch: archived device + manual
			 * Bluetooth connect (gray/disabled once connected) + delete archive. */
			bool conn = cf20_panel_connected();
			wchar_t last_w[64] = {0};
			int arc = cf20_panel_archive_last(last_w, 64);
			wchar_t arc_line[112];
			if (arc > 0 && last_w[0] != L'\0') {
				swprintf_s(arc_line, 112, L"已存档手柄（%d）：%ls", arc, last_w);
			} else if (arc > 0) {
				swprintf_s(arc_line, 112, L"已存档手柄（%d）", arc);
			} else {
				swprintf_s(arc_line, 112, L"暂无存档手柄，陌生手柄请点“蓝牙连接”");
			}
			float bh = 28.0f, by = ry + 8.0f;
			text(arc_line, x + 20, by, w - 270, bh, g_f_small, C_DIM);
			float del_x1 = x + w - 20.0f, del_x0 = del_x1 - 88.0f;
			float con_x1 = del_x0 - 8.0f, con_x0 = con_x1 - 96.0f;
			/* 蓝牙连接：未连接可点；连接成功后变灰且不注册点击区域 */
			if (conn) {
				g_brush->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.17f));
				g_rt->FillRoundedRectangle(
				    D2D1::RoundedRect(D2D1::RectF(con_x0, by, con_x1, by + bh), 14, 14), g_brush);
				text_center(L"已连接", con_x0, by, con_x1 - con_x0, bh, g_f_small, C_DIM);
			} else {
				g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
				g_rt->FillRoundedRectangle(
				    D2D1::RoundedRect(D2D1::RectF(con_x0, by, con_x1, by + bh), 14, 14), g_brush);
				text_center(L"蓝牙连接", con_x0, by, con_x1 - con_x0, bh, g_f_small, C_TEXT);
				add_hit(con_x0, by, con_x1, by + bh, A_CF20_CONNECT, 0);
			}
			/* 删除手柄：有存档才可点 */
			if (arc > 0) {
				g_brush->SetColor(D2D1::ColorF(0.32f, 0.18f, 0.18f));
				g_rt->FillRoundedRectangle(
				    D2D1::RoundedRect(D2D1::RectF(del_x0, by, del_x1, by + bh), 14, 14), g_brush);
				text_center(L"删除手柄", del_x0, by, del_x1 - del_x0, bh, g_f_small, C_TEXT);
				add_hit(del_x0, by, del_x1, by + bh, A_CF20_FORGET, 0);
			} else {
				g_brush->SetColor(D2D1::ColorF(0.13f, 0.14f, 0.17f));
				g_rt->FillRoundedRectangle(
				    D2D1::RoundedRect(D2D1::RectF(del_x0, by, del_x1, by + bh), 14, 14), g_brush);
				text_center(L"删除手柄", del_x0, by, del_x1 - del_x0, bh, g_f_small, C_DIM);
			}
			ry += 48.0f;
		}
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
	text_center((g_svc_running || g_boot_mode) ? L"OpenVR" : L"OpenXR", bx, by, 160, 34, g_f_body, C_ACCENT);
	add_hit(bx, by, bx + 160, by + 34, A_MODE, 0);

	bx += 172;
	card(bx, by, bx + 140, by + 34);
	text_center(L"点亮眼镜", bx, by, 140, 34, g_f_body, C_TEXT);
	add_hit(bx, by, bx + 140, by + 34, A_LIGHT, 0);

	/* One click -> hwrx_selfcheck.txt. The first thing a support thread needs,
	 * and the one thing a user will never assemble by hand. */
	bx += 152;
	card(bx, by, bx + 140, by + 34);
	text_center(L"导出自检报告", bx, by, 140, 34, g_f_body, C_TEXT);
	add_hit(bx, by, bx + 140, by + 34, A_SELFCHECK, 0);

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

	float cal_rx = x + w - 20.0f;
	text(L"站立身高", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	swprintf_s(buf, 128, L"%.0f cm", (double)g_height_cm);
	step_value_text(buf, cal_rx, ry, false);
	draw_step_buttons(cal_rx, ry, A_APPLY_CAL + 100, A_APPLY_CAL + 101, 0, false);
	ry += ROW_H;

	text(L"坐姿身高", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	swprintf_s(buf, 128, L"%.0f cm", (double)g_seated_cm);
	step_value_text(buf, cal_rx, ry, false);
	draw_step_buttons(cal_rx, ry, A_APPLY_CAL + 104, A_APPLY_CAL + 105, 0, false);
	ry += ROW_H;

	text(L"地面偏移", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
	swprintf_s(buf, 128, L"%+.2f m", (double)g_floor_off);
	step_value_text(buf, cal_rx, ry, false);
	draw_step_buttons(cal_rx, ry, A_APPLY_CAL + 102, A_APPLY_CAL + 103, 0, false);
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
draw_launcher(float x, float y, float w)
{
	wchar_t buf[1000];
	launcher_reload();

	float hh = 116.0f;
	card(x, y, x + w, y + hh);
	text(L"启动器（仅对启动的进程绑定当前显卡，不修改系统/用户环境）", x + 20, y + 8, w - 40, 24, g_f_h2, C_TEXT);
	text(L"把 .exe 或 .lnk 从资源管理器拖到本页面即可添加；双击条目启动（也可点右侧“启动”）。",
	     x + 20, y + 34, w - 40, 22, g_f_small, C_DIM);
	text(L"启动时读取控制中心当前选中显示输出对应的显卡 ICD，只为该程序进程树设置 Vulkan 环境；"
	     L"控制中心切换显卡并重启运行时后自动跟随。",
	     x + 20, y + 56, w - 40, 36, g_f_small, C_DIM);

	float bw = 132.0f, bh = 34.0f;
	float bx = x + w - 20.0f - bw, by = y + 76.0f;
	card(bx, by, bx + bw, by + bh);
	text_center(L"添加程序…", bx, by + 3, bw, bh - 3, g_f_body, C_ACCENT);
	add_hit(bx, by, bx + bw, by + bh, A_LAUNCH_ADD, 0);
	y += hh + 12.0f;

	/* 仅开发者模式显示的兼容模式开关：放在启动器页，不在头显呼出菜单出现。 */
	int ci = set_index("compositor", "compat_mode");
	if (dev_enabled() && ci >= 0) {
		float ch = 212.0f;
		card(x, y, x + w, y + ch);
		add_hit(x, y, x + w, y + 46.0f, A_NONE, ci);
		if (g_hover == ci) {
			g_brush->SetColor(D2D1::ColorF(0.14f, 0.155f, 0.19f));
			g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 8, y + 4, x + w - 8, y + 44), 6, 6),
			                          g_brush);
		}
		text(L"【开发者】兼容模式（模拟器）", x + 20, y + 8, w - 120, 30, g_f_h2, C_TEXT);
		draw_toggle(x + w - 20.0f, y + 10.0f, val_bool(ci), ci, false);
		text(L"原因一：部分模拟器/兼容层会把投影层提交矩形报得比交换链大（例如交换链 1536×1600，却提交 "
		     L"1600×1600）；严格按 OpenXR 校验会返回 XR_ERROR_SWAPCHAIN_RECT_INVALID，导致应用持续黑屏。",
		     x + 20, y + 48, w - 40, 42, g_f_small, C_DIM);
		text(L"原因二：Venture 等模拟器把 predictedDisplayPeriod 当作游戏世界步进周期。关闭时固定回报屏幕物理刷新"
		     L"周期（PC/SteamVR 习惯，OFXR 等层正常）；开启时按实际下一帧间隔回报，避免模拟器慢动作。",
		     x + 20, y + 96, w - 40, 42, g_f_small, C_DIM);
		text(L"开启后同时启用：仅裁剪投影层越界矩形（其他图层与非法参数仍严格报错），并按实际帧间隔回报周期。"
		     L"普通 PC VR（包括配合 OFXR 使用）请保持关闭，否则 OFXR 可能把 90Hz 误判为低刷新率而闪屏。默认关闭，保存并重启运行时生效。",
		     x + 20, y + 144, w - 40, 58, g_f_small, C_DIM);
		y += ch + 12.0f;
	}

	if (g_launch_n == 0) {
		card(x, y, x + w, y + 82.0f);
		text(L"还没有启动器快捷方式", x + 20, y + 10, w - 40, 24, g_f_body, C_TEXT);
		text(L"可以从桌面把程序或快捷方式拖进来，或点击上方“添加程序…”。", x + 20, y + 40, w - 40, 22, g_f_small,
		     C_DIM);
		g_content_h = y + 104.0f;
		return;
	}

	for (int i = 0; i < g_launch_n; i++) {
		const struct hwrx_launcher_entry *it = &g_launch_items[i];
		float ih = 68.0f;
		card(x, y, x + w, y + ih);
		if (i == g_launch_sel) {
			fill(x + 10, y + 10, x + 14, y + ih - 10, C_ACCENT);
		}
		add_hit(x + 16, y + 4, x + w - 178, y + ih - 4, A_LAUNCH_ROW, i);

		text(it->name[0] ? it->name : it->path, x + 24, y + 6, w - 210, 26, g_f_body, C_TEXT);
		swprintf_s(buf, _countof(buf), L"%ls", it->path);
		text(buf, x + 24, y + 34, w - 210, 24, g_f_small, C_DIM);

		float rem_w = 66.0f, run_w = 76.0f, gap = 8.0f;
		float rem_x = x + w - 20.0f - rem_w;
		float run_x = rem_x - gap - run_w;
		card(run_x, y + 15.0f, run_x + run_w, y + 15.0f + 36.0f);
		text_center(L"启动", run_x, y + 18.0f, run_w, 34.0f, g_f_body, C_ACCENT);
		add_hit(run_x, y + 15.0f, run_x + run_w, y + 51.0f, A_LAUNCH_RUN, i);

		card(rem_x, y + 15.0f, rem_x + rem_w, y + 15.0f + 36.0f);
		text_center(L"移除", rem_x, y + 18.0f, rem_w, 34.0f, g_f_small, C_DIM);
		add_hit(rem_x, y + 15.0f, rem_x + rem_w, y + 51.0f, A_LAUNCH_REMOVE, i);

		y += ih + 10.0f;
	}
	g_content_h = y + 16.0f;
}

static void
draw_blocklist(float x, float y, float w)
{
	wchar_t buf[1000];
	if (!g_block_loaded) block_load();

	float hh = 70.0f;
	card(x, y, x + w, y + hh);
	text(L"运行期抢占防护", x + 20, y + 8, w - 40, 24, g_f_h2, C_TEXT);
	text(L"运行时开启期间，其他 OpenXR 运行时的进程会被结束并写入本名单；移出后下次启动运行时生效。",
	     x + 20, y + 34, w - 40, 26, g_f_small, C_DIM);
	y += hh + 12;

	if (g_block_n == 0) {
		card(x, y, x + w, y + 70);
		text(L"当前没有拦截记录", x + 20, y + 10, w - 40, 24, g_f_body, C_TEXT);
		text(L"被拦截的程序会自动出现在这里，可随时移出。", x + 20, y + 38, w - 40, 22, g_f_small, C_DIM);
		g_content_h = y + 90;
		return;
	}

	for (int i = 0; i < g_block_n; i++) {
		const struct block_item *it = &g_block[i];
		float ih = 104.0f;
		card(x, y, x + w, y + ih);
		float tw = w - 150.0f;
		if (tw < 120.0f) tw = 120.0f;

		swprintf_s(buf, _countof(buf), L"%ls", it->name[0] ? it->name : it->exe);
		text(buf, x + 20, y + 8, tw, 24, g_f_body, C_TEXT);

		swprintf_s(buf, _countof(buf), L"程序: %ls    目录: %ls", it->exe, it->dir);
		text(buf, x + 20, y + 34, tw, 20, g_f_small, C_DIM);

		swprintf_s(buf, _countof(buf), L"原因: %ls", it->reason[0] ? it->reason : L"其他 OpenXR 运行时");
		text(buf, x + 20, y + 54, tw, 20, g_f_small, C_DIM);

		swprintf_s(buf, _countof(buf), L"首次发现: %ls    来源: %ls",
		           it->seen[0] ? it->seen : L"-", it->source[0] ? it->source : L"-");
		text(buf, x + 20, y + 74, tw, 20, g_f_small, C_DIM);

		float bx = x + w - 108.0f, by = y + 14.0f, bw = 88.0f, bh = 34.0f;
		card(bx, by, bx + bw, by + bh);
		text_center(L"移出", bx, by + 2, bw, bh - 2, g_f_body, C_ACCENT);
		add_hit(bx, by, bx + bw, by + bh, A_BLOCK_REMOVE, i);

		y += ih + 10.0f;
	}
	g_content_h = y + 20.0f;
}

static void
draw_debug(float x, float y, float w)
{
	float ny = draw_section_card(x, y, w, "compositor", L"合成器", P_DEBUG);
	ny = draw_section_card(x, ny, w, "driver", L"驱动", P_DEBUG);
	ny = draw_section_card(x, ny, w, "debug", L"调试开关", P_DEBUG);
	/* 1225改进3 r3: the two pose timing switches live on the debug page, so
	 * they only exist while developer options are on. */
	ny = draw_section_card(x, ny, w, "render", L"位姿时间", P_DEBUG);
	g_content_h = ny;
}

static float
draw_display_output_card(float x, float y, float w)
{
	refresh_display_outputs(false);
	enum display_output_status st = display_output_status(false);
	char cur[512];
	display_output_current(cur, (int)sizeof(cur));
	int sel_idx = -1;
	for (int i = 0; i < g_out_choice_n; i++) {
		if (strcmp(g_out_choices[i].token, cur) == 0) {
			sel_idx = i;
			break;
		}
	}

	int n = g_out_choice_n;
	bool show_allow = dev_enabled();
	int allow_idx = set_index("compositor", "allow_non_huawei_output");
	float h = (n > 0 ? (110.0f + n * 42.0f + 14.0f) : 156.0f);
	if (show_allow && allow_idx >= 0) {
		h += 46.0f;
	}
	card(x, y, x + w, y + h);
	text(L"显示输出（手动选择）", x + 20, y + 10, w - 40, 24, g_f_small, C_DIM);
	text(L"不自动识别显卡或输出口，必须由你选择；列表只标注最可能的候选。未选择或所选输出不可用时不会启动运行时。",
	     x + 20, y + 36, w - 40, 22, g_f_small, C_DIM);

	wchar_t status_line[700];
	D2D1_COLOR_F sc = C_DIM;
	if (st == DISPLAY_OUTPUT_EMPTY) {
		swprintf_s(status_line, _countof(status_line),
		           L"当前选择：未选择（请点击下方实际连接眼镜的输出，然后保存并重启运行时）");
		sc = C_WARN;
	} else if (st == DISPLAY_OUTPUT_MISSING) {
		swprintf_s(status_line, _countof(status_line),
		           L"当前选择：已保存的输出当前不可用（不会自动改用其他显示器，请重新选择）");
		sc = C_WARN;
	} else if (sel_idx >= 0) {
		swprintf_s(status_line, _countof(status_line), L"当前选择：%ls%ls", g_out_choices[sel_idx].label,
		           st == DISPLAY_OUTPUT_UNSAVED ? L"（尚未保存）" : L"");
		sc = st == DISPLAY_OUTPUT_UNSAVED ? C_WARN : C_GOOD;
	} else {
		swprintf_s(status_line, _countof(status_line), L"当前选择：尚未保存");
		sc = C_WARN;
	}
	text(status_line, x + 20, y + 62, w - 40, 24, g_f_body, sc);

	if (n == 0) {
		text(L"未检测到可选的显示输出。请确认眼镜已连接，或显卡驱动已正确安装。",
		     x + 20, y + 100, w - 40, 24, g_f_body, C_DIM);
		if (show_allow && allow_idx >= 0) {
			draw_row(x + 20, y + 126.0f, w - 40.0f, allow_idx);
		}
		return y + h + 14.0f;
	}

	float ry = y + 96.0f;
	for (int i = 0; i < n; i++) {
		const struct display_output_choice *c = &g_out_choices[i];
		bool sel = (i == sel_idx);
		g_brush->SetColor(sel ? D2D1::ColorF(0.145f, 0.185f, 0.290f) : D2D1::ColorF(0.085f, 0.095f, 0.120f));
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x + 12, ry, x + w - 12, ry + 38), 6, 6),
		                           g_brush);
		if (sel) {
			fill(x + 12, ry + 4, x + 16, ry + 34, C_ACCENT);
		}
		text(sel ? L"●" : L"○", x + 24, ry + 5, 24, 28, g_f_body, sel ? C_ACCENT : C_DIM);
		text(c->label, x + 54, ry + 5, w - 190, 28, g_f_body, C_TEXT);
		if (c->tag == 2) {
			text(L"最可能", x + w - 112, ry + 5, 86, 28, g_f_small, C_GOOD);
		} else if (c->tag == 1) {
			text(L"可能", x + w - 112, ry + 5, 86, 28, g_f_small, C_ACCENT);
		}
		add_hit(x + 12, ry, x + w - 12, ry + 38, A_OUTPUT_PICK, i);
		ry += 42.0f;
	}
	if (show_allow && allow_idx >= 0) {
		draw_row(x + 20, ry, w - 40.0f, allow_idx);
	}
	return y + h + 14.0f;
}

static void
draw_display(float x, float y, float w)
{
	float ny = draw_display_output_card(x, y, w);
	ny = draw_section_card(x, ny, w, "compositor", L"合成与呈现", P_DISPLAY);
	ny = draw_section_card(x, ny, w, "runtime", L"运行时", P_DISPLAY);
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

	/* CF20 蓝牙手柄（3DoF 固定位置）：设置卡 + 状态/回正卡 */
	ny = draw_section_card(x, ny, w, "cf20", L"CF20 蓝牙手柄（3DoF，固定位置）", P_INPUT);
	{
		bool conn = cf20_panel_connected();
		char prof_utf8[HWREXT_PROFILE_LEN] = {0};
		cf20_panel_profile(prof_utf8, sizeof(prof_utf8));
		wchar_t prof_w[HWREXT_PROFILE_LEN + 8] = L"未启动";
		if (prof_utf8[0] != '\0') {
			MultiByteToWideChar(CP_UTF8, 0, prof_utf8, -1, prof_w, (int)(sizeof(prof_w) / sizeof(prof_w[0])));
		}
		char list_utf8[HWREXT_PROFILE_LIST_LEN + 1] = {0};
		uint32_t pcount = 0, preq = 0;
		cf20_panel_profile_info(list_utf8, sizeof(list_utf8), &pcount, &preq);
		wchar_t list_w[HWREXT_PROFILE_LIST_LEN + 1] = {0};
		if (list_utf8[0] != '\0') {
			MultiByteToWideChar(CP_UTF8, 0, list_utf8, -1, list_w, (int)(sizeof(list_w) / sizeof(list_w[0])));
		}
		wchar_t status[320];
		if (pcount > 0) {
			uint32_t cur = (preq < pcount) ? preq : 0;
			swprintf_s(status, 320, L"状态：%ls（套件在位时仍优先用套件）  当前档案：%ls（%u/%u）",
			           conn ? L"已连接" : L"未连接 / 未启动", prof_w, cur + 1, pcount);
		} else {
			swprintf_s(status, 320, L"状态：%ls（套件在位时仍优先用套件）  当前档案：%ls",
			           conn ? L"已连接" : L"未连接 / 未启动", prof_w);
		}
		float h = 192.0f;
		card(x, ny, x + w, ny + h);
		text(status, x + 20, ny + 10, w - 240, 26, g_f_small, conn ? C_TEXT : C_DIM);
		char devs[192] = {0};
		cf20_panel_device_summary(devs, sizeof(devs));
		wchar_t devs_w[200] = {0};
		MultiByteToWideChar(CP_UTF8, 0, devs, -1, devs_w, (int)(sizeof(devs_w) / sizeof(devs_w[0])));
		wchar_t dev_line[320];
		swprintf_s(dev_line, 320, L"外接设备（共享内存）：%ls", devs_w);
		text(dev_line, x + 20, ny + 38.0f, w - 40, 22.0f, g_f_small, C_DIM);
		char kit_batt[128] = {0};
		kit_panel_battery_summary(kit_batt, sizeof(kit_batt));
		wchar_t kit_batt_w[140] = {0};
		MultiByteToWideChar(CP_UTF8, 0, kit_batt, -1, kit_batt_w, 140);
		wchar_t kit_line[240];
		swprintf_s(kit_line, 240, L"6DoF 手柄电量：%ls", kit_batt_w);
		text(kit_line, x + 20, ny + 60.0f, w - 40, 20.0f, g_f_small, C_DIM);

		float bx1 = x + w - 20.0f, bx0 = bx1 - 88.0f, by0 = ny + 10.0f;
		g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx0, by0, bx1, by0 + 26.0f), 13, 13),
		                           g_brush);
		text_center(L"回正", bx0, by0, bx1 - bx0, 26.0f, g_f_small, C_TEXT);
		add_hit(bx0, by0, bx1, by0 + 26.0f, A_CF20_RECENTER, 0);

		if (pcount > 0) {
			float nx1 = bx0 - 8.0f, nx0 = nx1 - 96.0f;
			g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
			g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(nx0, by0, nx1, by0 + 26.0f), 13, 13),
			                           g_brush);
			text_center(L"下一档案", nx0, by0, nx1 - nx0, 26.0f, g_f_small, C_TEXT);
			add_hit(nx0, by0, nx1, by0 + 26.0f, A_CF20_PROFILE_NEXT, 0);
		}

		if (list_w[0] != '\0') {
			wchar_t avail[260];
			swprintf_s(avail, 260, L"可用档案：%ls", list_w);
			text(avail, x + 20, ny + 82.0f, w - 40, 22.0f, g_f_small, C_DIM);
		}
		{
			float by = ny + 108.0f, bh = 26.0f;
			wchar_t role_lbl[40];
			swprintf_s(role_lbl, 40, L"左右手：%ls",
			           cf20_panel_role() == HWREXT_ROLE_LEFT ? L"左手" : L"右手");
			g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
			struct {
				const wchar_t *label;
				float bx0, bx1;
				int act;
			} btns[4] = {
			    {role_lbl, x + 20.0f, x + 150.0f, A_CF20_ROLE_TOGGLE},
			    {L"打开档案目录", x + 162.0f, x + 302.0f, A_CF20_PROFILES_OPEN},
			    {L"新建（复制当前）", x + 314.0f, x + 484.0f, A_CF20_PROFILE_NEW},
			    {L"删除当前", x + 496.0f, x + 606.0f, A_CF20_PROFILE_DELETE},
			};
			for (int bi = 0; bi < 4; bi++) {
				g_brush->SetColor(D2D1::ColorF(0.20f, 0.22f, 0.28f));
				g_rt->FillRoundedRectangle(
				    D2D1::RoundedRect(D2D1::RectF(btns[bi].bx0, by, btns[bi].bx1, by + bh), 13, 13), g_brush);
				text_center(btns[bi].label, btns[bi].bx0, by, btns[bi].bx1 - btns[bi].bx0, bh,
				            g_f_small, C_TEXT);
				add_hit(btns[bi].bx0, by, btns[bi].bx1, by + bh, btns[bi].act, 0);
			}
		}
		text(L"按键与轴向由设备档案决定（tools/fusion/profiles/*.json）；点“下一档案”或在上方设置卡改序号，保存即生效。"
		     L"默认右手固定位置（右 0.16 / 下 0.15 / 前 0.35 m），启用开关重启运行时生效。",
		     x + 20, ny + 142.0f, w - 40, 40.0f, g_f_small, C_DIM);
		ny += h + 14.0f;
	}

	/* 手柄模式：Touch / Generic，点击即生效（不用保存），只能在控制中心配置 */
	{
		float h = 46.0f + ROW_H + 34.0f;
		card(x, ny, x + w, ny + h);
		text(L"交互模式", x + 20, ny + 10, w - 40, 24, g_f_small, C_DIM);

		float ry = ny + 42.0f;
		text(L"手柄模式", x + 20, ry, w * 0.55f, ROW_H, g_f_body, C_TEXT);
		wchar_t buf[64];
		swprintf_s(buf, 64, L"%ls", g_ctrl_profile == 1 ? L"Generic" : L"Touch");
		step_value_text(buf, rx, ry, false);
		draw_step_buttons(rx, ry, A_PROFILE, A_PROFILE, 0, false);

		text(L"Touch：Oculus Touch 档（SteamVR 游戏多数用它）；Generic：khr 通用手柄档。点击即生效，不用保存。",
		     x + 20, ry + ROW_H + 2.0f, w - 40, 24.0f, g_f_small, C_DIM);
		ny += h + 14.0f;
	}

	/* 按键映射：仅开发者选项打开时显示；点 − / + 循环目标，立即推给运行时 */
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
			swprintf_s(buf, 64, L"%ls", PANEL_BTN_TARGETS[v]);
			step_value_text(buf, rx, ry, false);
			draw_step_buttons(rx, ry, A_BTNMAP_DEC, A_BTNMAP_INC, i, false);
			ry += ROW_H;
		}
		text(L"点 − 或 + 循环目标（无/扳机/握持/主键/副键/摇杆按下/菜单/系统/菜单+系统），立即生效，不用保存。",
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
	ny = draw_section_card(x, ny, w, "desktop", L"桌面画面", P_DPAGE_SHARED);
	/* 仅开发者选项打开时才有行：draw_section_card 在 dev 关闭时整卡不画 */
	ny = draw_section_card(x, ny, w, "compositor", L"开发者选项", P_DPAGE_DEV);
	text(L"保存后 0.5 秒内生效，不用重启运行时；当前模式以外的设置会变暗并失效。",
	     x + 16, ny + 2, w - 32, 22, g_f_small, C_DIM);
	g_content_h = ny + 30;
}

static void mark_edited(int idx);

static const int k_prev_presets[3][4][2] = {
    {{640, 360}, {960, 540}, {1280, 720}, {1600, 900}},
    {{640, 480}, {800, 600}, {1024, 768}, {1600, 1200}},
    {{800, 800}, {1200, 1200}, {1600, 1600}, {0, 0}},
};
static const int k_prev_preset_n[3] = {4, 4, 3};

static void
preview_snap_resolution(int aspect, int default_idx)
{
	int ai = set_index("preview", "aspect");
	int wi = set_index("preview", "width");
	int hi = set_index("preview", "height");
	if (ai < 0 || wi < 0 || hi < 0) {
		return;
	}
	if (aspect < 0 || aspect > 2) {
		aspect = 0;
	}
	int n = k_prev_preset_n[aspect];
	int k = default_idx;
	if (k < 0 || k >= n) {
		k = 1;
		if (k >= n) {
			k = n - 1;
		}
	}
	set_num(wi, (float)k_prev_presets[aspect][k][0]);
	set_num(hi, (float)k_prev_presets[aspect][k][1]);
	mark_edited(wi);
	mark_edited(hi);
	(void)ai;
}

static void
draw_preview(float x, float y, float w)
{
	bool blocked = output_mode_is_exclusive();
	float note_h = blocked ? 26.0f : 0.0f;
	float h = 46.0f + 5 * ROW_H + 64.0f + note_h;
	card(x, y, x + w, y + h);
	text(L"桌面预览窗（合成器内，右眼平面画面）", x + 20, y + 10, w - 40, 24, g_f_small, C_DIM);
	if (blocked) {
		text(L"当前画面输出方式为「独占全屏（实验，抑制预览+强制保持前台）」，桌面预览窗不可用；请先到「显示」页切回直连或扩展。",
		     x + 20, y + 32, w - 40, 24, g_f_small, C_WARN);
	}

	float ry = y + 42.0f + note_h;
	int en = set_index("preview", "enabled");
	int asp = set_index("preview", "aspect");
	int wi = set_index("preview", "width");
	int hi = set_index("preview", "height");
	int fps = set_index("preview", "fps");
	if (en >= 0) {
		draw_row(x + 20, ry, w - 40, en);
	}
	ry += ROW_H;
	{
		text(L"重置预览窗", x + 20, ry, (w - 40) * 0.55f, ROW_H, g_f_body,
		     blocked ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);
		float bx0 = x + w - 20 - 132.0f;
		float bx1 = x + w - 20;
		card(bx0, ry + 4, bx1, ry + ROW_H - 4);
		text_center(L"恢复显示", bx0, ry + 6, 132.0f, ROW_H - 8, g_f_body,
		            blocked ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);
		if (!blocked) {
			add_hit(bx0, ry + 4, bx1, ry + ROW_H - 4, A_PREV_RESET, 0);
		}
	}
	ry += ROW_H;
	if (asp >= 0) {
		draw_row(x + 20, ry, w - 40, asp);
	}
	ry += ROW_H;
	if (wi >= 0 && hi >= 0) {
		if (!blocked) {
			add_hit(x + 20, ry, x + w - 20, ry + ROW_H, A_NONE, wi);
		}
		text(L"预览分辨率（随比例联动）", x + 20, ry, (w - 40) * 0.55f, ROW_H, g_f_body,
		     blocked ? D2D1::ColorF(0.36f, 0.38f, 0.42f) : C_TEXT);
		wchar_t buf[64];
		swprintf_s(buf, 64, L"%d \x00D7 %d", (int)(val_num(wi) + 0.5f), (int)(val_num(hi) + 0.5f));
		float rx = x + w - 20.0f;
		step_value_text(buf, rx, ry, blocked);
		draw_step_buttons(rx, ry, A_PREV_RES_DEC, A_PREV_RES_INC, 0, blocked);
	}
	ry += ROW_H;
	if (fps >= 0) {
		draw_row(x + 20, ry, w - 40, fps);
	}
	text(L"比例支持 16:9 / 4:3 / 1:1，画面按比例从右眼画面中心裁剪；分辨率档随比例联动，上限 1600 宽。"
	     L"窗口不抢焦点，仅在 OpenXR 应用运行（VR 会话）时显示，桌面空闲时自动隐藏；默认贴主屏左边。"
	     L"可在 VR 中途打开/关闭，保存后 0.5 秒内热生效；关闭窗口只隐藏，不会中断画面输出。",
	     x + 20, y + 42.0f + note_h + 5 * ROW_H + 4.0f, w - 40, 56.0f, g_f_small, C_DIM);
	g_content_h = y + h + 14.0f;
}

static void
draw_layers(float x, float y, float w)
{
	struct HwrxLayerList list;
	hwrx_layers_scan(&list);
	struct HwrxAppRule rules[HL_MAX_RULES];
	int nrule = hwrx_layer_list_app_rules(rules, HL_MAX_RULES);
	float rows = (float)(list.count > 0 ? list.count : 1);
	float rules_h = 36.0f + (nrule > 0 ? nrule * 28.0f : 26.0f) + 96.0f;
	float h = 108.0f + rows * 88.0f + rules_h;
	card(x, y, x + w, y + h);
	text(L"OpenXR API Layer 管理器（点一行切换全局启用；右侧“加应用”配置按应用规则）", x + 20, y + 10, w - 40, 24,
	     g_f_small, C_DIM);

	float ry = y + 44.0f;
	if (list.count == 0) {
		text(L"未发现任何已注册或显式路径中的 API Layer。安装外部层软件（如 OpenXR Toolkit）后点“刷新”或重新打开本页。",
		     x + 20, ry + 8, w - 40, ROW_H, g_f_body, C_DIM);
		ry += 88.0f;
	}
	for (int i = 0; i < list.count; i++) {
		struct HwrxLayerInfo *li = &list.items[i];
		add_hit(x + 12, ry, x + w - 12, ry + 82.0f, A_LAYER_TOGGLE, i);
		fill(x + 12, ry, x + w - 12, ry + 82.0f, D2D1::ColorF(0.085f, 0.095f, 0.120f));
		wchar_t wb[512];
		widen(li->name[0] ? li->name : "(unnamed)", wb, 240);
		wchar_t line[768];
		swprintf_s(line, 768, L"%ls  %ls   [%ls]%ls", li->enabled ? L"\x25A0" : L"\x25A1", wb,
		           li->implicit ? L"隐式" : L"显式", li->registered ? L"" : L" (仅环境路径)");
		text(line, x + 24, ry + 4, w - 180, 24, g_f_body, li->enabled ? C_GOOD : C_TEXT);
		widen(li->status, wb, 240);
		text(wb, x + 24, ry + 26, w - 180, 20, g_f_small, li->compatible ? C_GOOD : C_WARN);
		if (li->exts[0] != '\0') {
			wchar_t ex[768];
			widen(li->exts, wb, 400);
			swprintf_s(ex, 768, L"声明扩展: %ls", wb);
			text(ex, x + 24, ry + 44, w - 180, 18, g_f_small, C_DIM);
		} else {
			text(L"声明扩展: 无", x + 24, ry + 44, w - 180, 18, g_f_small, C_DIM);
		}
		widen(li->manifest, wb, 240);
		text(wb, x + 24, ry + 62, w - 180, 18, g_f_small, C_DIM);
		float bx = x + w - 138.0f;
		card(bx, ry + 10, bx + 114.0f, ry + 38.0f);
		text_center(L"加应用…", bx, ry + 13, 114, 24, g_f_small,
		            li->compatible ? C_TEXT : C_DIM);
		if (li->compatible) {
			add_hit(bx, ry + 10, bx + 114.0f, ry + 38.0f, A_LAYER_ADD_APP, i);
		}
		ry += 88.0f;
	}

	/* Per-application rules currently stored in hwrx.layers.txt. */
	ry += 8.0f;
	text(L"按应用规则（用 hwrx-layer.exe --run 游戏.exe 启动时按 exe 名生效；点规则切换启用/禁用）",
	     x + 20, ry, w - 40, 22, g_f_small, C_DIM);
	ry += 28.0f;
	if (nrule == 0) {
		text(L"暂无按应用规则。", x + 24, ry, w - 48, 22, g_f_small, C_DIM);
		ry += 26.0f;
	} else {
		for (int i = 0; i < nrule; i++) {
			wchar_t we[256], wl[256], line[768];
			widen(rules[i].exe, we, 128);
			widen(rules[i].layer, wl, 128);
			swprintf_s(line, 768, L"%ls  →  %ls   [%ls]", we, wl,
			           rules[i].enable ? L"启用" : L"禁用");
			add_hit(x + 16, ry, x + w - 132, ry + 24.0f, A_LAYER_RULE_TOGGLE, i);
			fill(x + 16, ry, x + w - 132, ry + 24.0f, D2D1::ColorF(0.085f, 0.095f, 0.120f));
			text(line, x + 24, ry + 1, w - 180, 22, g_f_small,
			     rules[i].enable ? C_GOOD : C_WARN);
			float dx = x + w - 124.0f;
			card(dx, ry, dx + 100.0f, ry + 24.0f);
			text_center(L"删除", dx, ry + 1, 100, 20, g_f_small, C_TEXT);
			add_hit(dx, ry, dx + 100.0f, ry + 24.0f, A_LAYER_RULE_DELETE, i);
			ry += 28.0f;
		}
	}

	ry += 8.0f;
	card(x + 20, ry, x + 220, ry + 32);
	text_center(L"全部关闭（恢复默认）", x + 20, ry + 3, 200, 28, g_f_small, C_TEXT);
	add_hit(x + 20, ry, x + 220, ry + 32, A_LAYER_DISABLE_ALL, 0);
	card(x + 232, ry, x + 392, ry + 32);
	text_center(L"清空按应用规则", x + 232, ry + 3, 160, 28, g_f_small, C_TEXT);
	add_hit(x + 232, ry, x + 392, ry + 32, A_LAYER_RULES_CLEAR, 0);
	text(L"说明：默认全部关闭；隐式层写 Khronos 注册表（HKLM 项点击时会自动申请管理员权限），显式层写 HKCU 或通过启动器注入 "
	     L"XR_API_LAYER_PATH / XR_ENABLE_API_LAYERS。按应用规则可用上方“加应用…”，再用 hwrx-layer.exe --run 游戏.exe 启动；"
	     L"已运行的应用需重启才装配层。",
	     x + 408, ry - 2, w - 428, 72.0f, g_f_small, C_DIM);
	g_content_h = y + h + 14.0f;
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
	UINT32 cw = (UINT32)(rc.right - rc.left);
	UINT32 ch = (UINT32)(rc.bottom - rc.top);

	/* A window can be resized by the shell without us seeing WM_SIZE in time;
	 * keep the surface in step with the physical client area or the right
	 * column gets clipped. */
	if (g_rt_size.width != cw || g_rt_size.height != ch) {
		if (cw > 0 && ch > 0) {
			g_rt->Resize(D2D1::SizeU(cw, ch));
			g_rt_size = D2D1::SizeU(cw, ch);
		}
	}
	if (cw == 0 || ch == 0) {
		return;
	}

	/* Window width drives a proportional zoom of the whole UI; DPI is folded
	 * into the same scale, so Direct2D re-rasterises every glyph crisp. */
	ui_sync_metrics(hwnd);
	float scale = g_view_scale > 0.0f ? g_view_scale : 1.0f;
	g_win_w = (float)cw / scale;
	g_win_h = (float)ch / scale;

	/* Direct2D's HWND target may already inherit the window DPI, so never add
	 * a second world Scale transform on top of it (that doubled 125% -> 156%
	 * and made the right/bottom clip and mouse hit tests miss).  Pin the
	 * target to exactly 96 * scale DPI and keep drawing in logical DIPs. */
	g_rt->SetDpi(96.0f * scale, 96.0f * scale);
	g_rt->BeginDraw();
	g_rt->SetTransform(D2D1::Matrix3x2F::Identity());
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
	if (g_phase_text[0] != 0) {
		wcsncpy_s(st, _countof(st), g_phase_text, _TRUNCATE);
	} else {
		swprintf_s(st, 200, L"%ls", g_status);
	}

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
		float bw_revert = 68;
		float bw_primary = g_dirty_restart ? 148.0f : 68.0f;
		float x1 = rx - bw_primary;
		float x2 = x1 - 8 - bw_revert;

		/* One primary action only: restart-requiring edits get
		 * "保存并重启运行时" (no plain save); hot-reloadable edits get
		 * "保存" (no restart button). 撤销 stays next to it. */
		g_brush->SetColor(C_ACCENT);
		g_rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x1, by, x1 + bw_primary, by + bh), 6, 6), g_brush);
		text_center(g_dirty_restart ? L"保存并重启运行时" : L"保存", x1, by + 2, bw_primary, bh - 2, g_f_small,
		            D2D1::ColorF(0.06f, 0.07f, 0.09f));
		add_hit(x1, by, x1 + bw_primary, by + bh, g_dirty_restart ? A_SAVE_RESTART : A_SAVE, 0);

		card(x2, by, x2 + bw_revert, by + bh);
		text_center(L"撤销", x2, by + 2, bw_revert, bh - 2, g_f_small, C_TEXT);
		add_hit(x2, by, x2 + bw_revert, by + bh, A_REVERT, 0);
	}
	top += 40;

	float y = top - g_scroll;

	if (g_page == P_HOME) {
		draw_home(x, y, w);
	} else if (g_page == P_LAUNCHER) {
		draw_launcher(x, y, w);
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
	} else if (g_page == P_PREVIEW) {
		draw_preview(x, y, w);
	} else if (g_page == P_LAYERS) {
		draw_layers(x, y, w);
	} else if (g_page == P_CALIB) {
		draw_calib(x, y, w);
	} else if (g_page == P_BLOCKLIST) {
		draw_blocklist(x, y, w);
	} else if (g_page == P_DEBUG) {
		draw_debug(x, y, w);
	}

	/* Each page sets g_content_h from its scrolled y (top - g_scroll). Fold the
	 * scroll back in so g_content_h is the true content height: otherwise the
	 * wheel limit (g_content_h - viewport) shrinks as you scroll and long
	 * pages, like the desktop page, can never reach their last card. */
	g_content_h += g_scroll;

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
			const wchar_t *foot;
			if (g_hover >= 0 && SETTINGS[g_hover].page == P_DESKTOP) {
				foot = L"保存后桌面窗口 0.5 秒内更新，不用重启运行时。";
			} else if (g_hover >= 0 && !setting_needs_restart(g_hover)) {
				foot = L"保存后立即生效，不用重启运行时。";
			} else {
				foot = L"保存并重启运行时后生效；校准页的“应用”是即时生效的。";
			}
			text(foot, tx + pad, ty + th - 26, tw - pad * 2, 22, g_f_small, C_DIM);
		}
	}

	/* status bar: last draw so the toast text is never buried under cards */
	fill(SIDE_W, g_win_h - 34, g_win_w, g_win_h, D2D1::ColorF(0.075f, 0.082f, 0.100f, 0.98f));
	text(st, SIDE_W + 16, g_win_h - 34, g_win_w - SIDE_W - 460, 34, g_f_small,
	     g_elevated ? C_WARN : (g_status[0] != 0 ? C_TEXT : C_DIM));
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
	refresh_dirty();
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
		if (idx == P_BLOCKLIST) block_load(); /* pick up guard's latest edits */
		if (idx == P_LAUNCHER) launcher_reload();
		break;

	case A_ROW: {
		if (setting_disabled(idx)) {
			break;
		}
		if (s->kind == K_BOOL) {
			bool now = !val_bool(idx);
			snprintf(g_val[idx], sizeof(g_val[idx]), "%s", now ? "true" : "false");
			mark_edited(idx);
			if (strcmp(s->section, "developer") == 0 && !now && g_page == P_DEBUG) {
				g_page = P_HOME; /* 调试页随开发者选项关闭而隐藏 */
			}
			/* 关闭开发者选项时，把只属于开发者模式的「独占全屏（实验）」退回
			 * 安全的直连（无边框全屏），避免隐藏选项仍在后台生效。 */
			if (strcmp(s->section, "developer") == 0 && !now) {
				int om = set_index("compositor", "output_mode");
				if (om >= 0) {
					char cur[32];
					val_unquote(om, cur, sizeof(cur));
					if (strcmp(cur, "exclusive") == 0) {
						snprintf(g_val[om], sizeof(g_val[om]), "\"direct\"");
						mark_edited(om);
					}
				}
				int an = set_index("compositor", "allow_non_huawei_output");
				if (an >= 0 && val_bool(an)) {
					snprintf(g_val[an], sizeof(g_val[an]), "false");
					mark_edited(an);
				}
				int cm = set_index("compositor", "compat_mode");
				if (cm >= 0 && val_bool(cm)) {
					snprintf(g_val[cm], sizeof(g_val[cm]), "false");
					mark_edited(cm);
				}
			}
		}
		break;
	}

	case A_DEF: {
		/* 恢复默认 = the desktop overlay defaults: 远近/高度 50, 曲率 0. */
		static const struct {
			const char *key;
			const char *val;
		} def[] = {
		    {"distance_pct", "50"}, {"height_pct", "50"}, {"curvature_deg", "0"},
		    {"distance_m", "1.30"}, {"width_m", "1.80"}, {"follow_center", "false"},
		    {"opacity", "1.00"},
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
		if (strcmp(s->section, "compositor") == 0 && strcmp(s->key, "scale_percent") == 0 &&
		    val_num(idx) > 100.0f) {
			say(L"渲染缩放超过 100%：像素量按平方增加，显卡性能不足时会掉帧并出现拖影，建议保持 100%");
		}
		if (strcmp(s->section, "preview") == 0 && strcmp(s->key, "aspect") == 0) {
			int na = enum_index("preview", "aspect");
			static const int def_idx[3] = {1, 2, 1};
			preview_snap_resolution(na, def_idx[na >= 0 && na < 3 ? na : 0]);
		}
		if (strcmp(s->section, "desktop") == 0 && strcmp(s->key, "mode") == 0) {
			int nm = desktop_mode_index();
			/* follow_center belongs to spatial-fixed mode only; clear it when
			 * leaving that mode to match setting_disabled(). */
			if (nm != 1) {
				int fci = set_index("desktop", "follow_center");
				if (fci >= 0 && val_bool(fci)) {
					snprintf(g_val[fci], sizeof(g_val[fci]), "false");
					mark_edited(fci);
				}
			}
		}
		break;
	}

	case A_SAVE:
		save_all();
		break;

	case A_LAYER_TOGGLE: {
		struct HwrxLayerList list;
		hwrx_layers_scan(&list);
		if (idx < 0 || idx >= list.count) {
			break;
		}
		struct HwrxLayerInfo *li = &list.items[idx];
		char msg[256];
		int want = !li->enabled;
		if (want && !li->compatible) {
			say(L"该层不兼容，不能启用");
			break;
		}
		int rc = hwrx_layer_set_enabled(li->name, want, msg, sizeof(msg));
		if (rc != 0 && strstr(msg, "administrator") != NULL) {
			rc = hwrx_layer_elevated_action(want ? "--enable" : "--disable", li->name, msg, sizeof(msg));
		}
		wchar_t wm[256];
		widen(msg, wm, 256);
		say(wm);
		(void)rc;
		break;
	}

	case A_LAYER_DISABLE_ALL: {
		char msg[256];
		int rc = hwrx_layer_disable_all(msg, sizeof(msg));
		if (rc != 0 && strstr(msg, "administrator") != NULL) {
			rc = hwrx_layer_elevated_action("--disable-all", "", msg, sizeof(msg));
		}
		wchar_t wm[256];
		widen(msg, wm, 256);
		say(wm);
		(void)rc;
		break;
	}

	case A_LAYER_ADD_APP: {
		struct HwrxLayerList list;
		hwrx_layers_scan(&list);
		if (idx < 0 || idx >= list.count) {
			break;
		}
		struct HwrxLayerInfo *li = &list.items[idx];
		if (!li->compatible) {
			say(L"该层不兼容，不能添加启用规则");
			break;
		}
		wchar_t file[1024];
		file[0] = L'\0';
		OPENFILENAMEW ofn;
		memset(&ofn, 0, sizeof(ofn));
		ofn.lStructSize = sizeof(ofn);
		ofn.hwndOwner = GetActiveWindow();
		ofn.lpstrFilter = L"可执行文件 (*.exe)\0*.exe\0所有文件 (*.*)\0*.*\0";
		ofn.lpstrFile = file;
		ofn.nMaxFile = (DWORD)(sizeof(file) / sizeof(file[0]));
		ofn.lpstrTitle = L"选择要应用此层规则的游戏 exe";
		ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
		if (!GetOpenFileNameW(&ofn)) {
			break;
		}
		char path_u8[1024];
		path_u8[0] = '\0';
		WideCharToMultiByte(CP_UTF8, 0, file, -1, path_u8, sizeof(path_u8), NULL, NULL);
		int rc = hwrx_layer_set_app_rule(path_u8, li->name, 1);
		say(rc == 0 ? L"已添加按应用规则（默认启用，可点击规则切换）" : L"添加按应用规则失败");
		break;
	}

	case A_LAYER_RULE_TOGGLE: {
		struct HwrxAppRule rules[HL_MAX_RULES];
		int n = hwrx_layer_list_app_rules(rules, HL_MAX_RULES);
		if (idx < 0 || idx >= n) {
			break;
		}
		int rc = hwrx_layer_set_app_rule(rules[idx].exe, rules[idx].layer, !rules[idx].enable);
		say(rc == 0 ? L"按应用规则已切换" : L"规则保存失败");
		break;
	}

	case A_LAYER_RULE_DELETE: {
		struct HwrxAppRule rules[HL_MAX_RULES];
		int n = hwrx_layer_list_app_rules(rules, HL_MAX_RULES);
		if (idx < 0 || idx >= n) {
			break;
		}
		int rc = hwrx_layer_delete_app_rule(rules[idx].exe, rules[idx].layer);
		say(rc == 0 ? L"按应用规则已删除" : L"规则删除失败");
		break;
	}

	case A_LAYER_RULES_CLEAR: {
		int rc = hwrx_layer_clear_app_rules();
		say(rc == 0 ? L"已清空按应用规则" : L"清空规则失败");
		break;
	}

	case A_BLOCK_REMOVE: {
		if (idx < 0 || idx >= g_block_n) {
			break;
		}
		wchar_t nm[260];
		wcsncpy_s(nm, _countof(nm), g_block[idx].name[0] ? g_block[idx].name : g_block[idx].exe, _TRUNCATE);
		if (block_remove_at(idx)) {
			block_load();
			say(L"已移出拦截名单，下次启动运行时生效");
			(void)nm;
		} else {
			say(L"移出失败，请检查 blocked-runtimes.txt 是否可写");
		}
		break;
	}

	case A_PREV_RESET: {
		if (output_mode_is_exclusive()) {
			say(L"当前为独占全屏（实验，抑制预览+强制保持前台），桌面预览窗不可用，请先切回直连或扩展");
			break;
		}
		int pe = set_index("preview", "enabled");
		if (pe >= 0 && !val_bool(pe)) {
			snprintf(g_val[pe], sizeof(g_val[pe]), "true");
			mark_edited(pe);
		}
		int prev = state_read_int("preview_reset", 0);
		unsigned long long token = GetTickCount64() / 1000ULL;
		if ((unsigned long long)prev >= token) {
			token = (unsigned long long)prev + 1;
		}
		g_preview_reset_stamp = token;
		desktop_state_write();
		say(L"已重置预览窗（眼镜里恢复显示并回到左边缘）");
		break;
	}

	case A_PREV_RES_DEC:
	case A_PREV_RES_INC: {
		if (output_mode_is_exclusive()) {
			break;
		}
		int ai = enum_index("preview", "aspect");
		if (ai < 0 || ai > 2) {
			ai = 0;
		}
		int wi = set_index("preview", "width");
		int hi = set_index("preview", "height");
		if (wi < 0 || hi < 0) {
			break;
		}
		int n = k_prev_preset_n[ai];
		int curw = (int)(val_num(wi) + 0.5f);
		int cur = 0;
		int bestd = 1 << 30;
		for (int i = 0; i < n; i++) {
			int d = abs(k_prev_presets[ai][i][0] - curw);
			if (d < bestd) {
				bestd = d;
				cur = i;
			}
		}
		cur = (cur + (act == A_PREV_RES_INC ? 1 : -1) + n) % n;
		set_num(wi, (float)k_prev_presets[ai][cur][0]);
		set_num(hi, (float)k_prev_presets[ai][cur][1]);
		mark_edited(wi);
		mark_edited(hi);
		break;
	}

	case A_REVERT:
		config_load();
		g_dirty = false;
		g_dirty_restart = false;
		say(L"已放弃未保存的修改");
		break;

	case A_OUTPUT_PICK: {
		refresh_display_outputs(false);
		if (idx < 0 || idx >= g_out_choice_n) {
			break;
		}
		int ci = display_output_setting_index();
		if (ci < 0) {
			break;
		}
		snprintf(g_val[ci], sizeof(g_val[ci]), "\"%s\"", g_out_choices[idx].token);
		mark_edited(ci);
		say(L"已选择显示输出，点击「保存并重启运行时」后生效");
		break;
	}

	case A_SAVE_RESTART: {
		int rsi = set_index("compositor", "scale_percent");
		if (rsi >= 0 && val_num(rsi) > 100.0f) {
			wchar_t msg[512];
			swprintf_s(msg, 512,
			           L"渲染缩放当前为 %d%%，超过 100%%。\n\n"
			           L"像素数量会按平方增加；显卡性能不足时会掉帧，并因重复显示旧帧在运动中表现为拖影/重影。\n\n"
			           L"建议保持 100%%。仍要保存并重启运行时吗？",
			           (int)(val_num(rsi) + 0.5f));
			if (MessageBoxW(GetForegroundWindow(), msg, L"渲染缩放提示", MB_YESNO | MB_ICONWARNING) != IDYES) {
				break;
			}
		}
		save_all();
		kick_runtime_restart(L"已保存，正在重启运行时");
		break;
	}

	case A_MODE:
		/* The button always carries the name of where you are going. On the
		 * runtime side (including a boot that failed before services came up),
		 * OpenVR first runs the shared close logic ("正在关闭" + cleanup), then
		 * closes this window and only afterwards opens the official assistant. */
		if (g_svc_running || g_boot_mode) {
			begin_close(true);
			break;
		}
		{
			enum display_output_status dst = display_output_status(false);
			if (dst != DISPLAY_OUTPUT_OK) {
				say(display_output_status_text(dst));
				g_page = P_DISPLAY;
				g_scroll = 0;
				break;
			}
		}
		if (assistant_running()) {
			say(L"正在切到我们的运行时：先关掉官方助手，再启动运行时…");
		} else {
			say(L"正在启动我们的运行时…");
		}
		if (g_elevated) {
			set_phase_text(HWRX_ELEVATED_STATUS);
			say(HWRX_ELEVATED_STATUS);
			g_page = P_DISPLAY;
			g_scroll = 0;
			break;
		}
		switch_mode();
		break;

	case A_START:
		if (assistant_running()) {
			say(L"官方助手正在运行，先关掉它再启动运行时（两者抢同一台眼镜）");
			break;
		}
		kick_runtime_restart(L"正在启动运行时…");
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
		say(L"正在点亮眼镜，完成后自动启动运行时…");
		break;

	case A_SELFCHECK: {
		if (g_selfcheck_exe[0] == 0) {
			say(L"找不到 hwrx-selfcheck.exe，无法生成自检报告");
			break;
		}
		wchar_t cmd[768];
		swprintf_s(cmd, _countof(cmd), L"\"%ls\"", g_selfcheck_exe);
		STARTUPINFOW si2;
		PROCESS_INFORMATION pi2;
		ZeroMemory(&si2, sizeof(si2));
		si2.cb = sizeof(si2);
		ZeroMemory(&pi2, sizeof(pi2));
		if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si2, &pi2)) {
			CloseHandle(pi2.hThread);
			CloseHandle(pi2.hProcess);
			say(L"已生成 hwrx_selfcheck.txt（安装目录下），可直接贴到 issue");
		} else {
			say(L"自检工具启动失败，检查一下安装目录是否被安全软件拦住");
		}
		break;
	}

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
		refresh_dirty();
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

	case A_CF20_ROLE_TOGGLE: {
		char dir[MAX_PATH];
		if (!fusion_profiles_dir(dir, sizeof(dir))) {
			say(L"未找到 tools\\fusion\\profiles 目录");
			break;
		}
		char files[PANEL_MAX_PROFILES][MAX_PATH];
		int n = fusion_profile_files(dir, files, PANEL_MAX_PROFILES);
		if (n <= 0) {
			say(L"没有可切换的 CF20 档案");
			break;
		}
		int cur = cf20_panel_current_index(n);
		char path[MAX_PATH];
		snprintf(path, sizeof(path), "%s\\%s", dir, files[cur]);
		bool now_left = false;
		if (!profile_flip_role(path, &now_left)) {
			say(L"无法修改当前档案的左右手角色");
			break;
		}
		fusion_profiles_touch_reload(dir);
		wchar_t msg[128];
		swprintf_s(msg, 128, L"CF20 已切换为%ls（扳机/握持同步切换，位置偏移请按需调整）",
		           now_left ? L"左手" : L"右手");
		say(msg);
		break;
	}

	case A_CF20_PROFILE_NEXT: {
		char list_utf8[HWREXT_PROFILE_LIST_LEN + 1] = {0};
		uint32_t pc = 0, req = 0;
		int ip = setting_index_of("cf20", "profile");
		if (cf20_panel_profile_info(list_utf8, sizeof(list_utf8), &pc, &req) && pc > 0 && ip >= 0) {
			uint32_t cur = (req < pc) ? req : 0;
			uint32_t next = (cur + 1u) % pc;
			set_num(ip, (float)next);
			save_all();
			cf20_panel_push_offsets();
			wchar_t msg[96];
			swprintf_s(msg, 96, L"已切换 CF20 档案 %u/%u", next + 1u, pc);
			say(msg);
		} else {
			say(L"CF20 调度器未运行或未发现档案，无法切换");
		}
		break;
	}

	case A_CF20_PROFILES_OPEN: {
		char dir[MAX_PATH];
		if (!fusion_profiles_dir(dir, sizeof(dir))) {
			say(L"未找到 tools\\fusion\\profiles 目录");
			break;
		}
		char files[PANEL_MAX_PROFILES][MAX_PATH];
		int n = fusion_profile_files(dir, files, PANEL_MAX_PROFILES);
		int cur = cf20_panel_current_index(n);
		wchar_t dirw[MAX_PATH], filew[MAX_PATH], args[MAX_PATH * 3];
		MultiByteToWideChar(CP_UTF8, 0, dir, -1, dirw, MAX_PATH);
		if (n > 0) {
			MultiByteToWideChar(CP_UTF8, 0, files[cur], -1, filew, MAX_PATH);
			swprintf_s(args, MAX_PATH * 3, L"/select,\"%ls\\%ls\"", dirw, filew);
		} else {
			swprintf_s(args, MAX_PATH * 3, L"\"%ls\"", dirw);
		}
		ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
		say(L"已在资源管理器中打开当前档案");
		break;
	}

	case A_CF20_PROFILE_NEW: {
		char dir[MAX_PATH];
		if (!fusion_profiles_dir(dir, sizeof(dir))) {
			say(L"未找到 tools\\fusion\\profiles 目录");
			break;
		}
		char files[PANEL_MAX_PROFILES][MAX_PATH];
		int n = fusion_profile_files(dir, files, PANEL_MAX_PROFILES);
		if (n <= 0) {
			say(L"没有可复制的 CF20 档案");
			break;
		}
		int cur = cf20_panel_current_index(n);
		char src[MAX_PATH], dst[MAX_PATH], base[64], fname[80];
		snprintf(src, sizeof(src), "%s\\%s", dir, files[cur]);
		int pick = 1;
		for (; pick < 1000; pick++) {
			snprintf(base, sizeof(base), "custom-%d", pick);
			snprintf(fname, sizeof(fname), "%s.json", base);
			snprintf(dst, sizeof(dst), "%s\\%s", dir, fname);
			if (GetFileAttributesA(dst) == INVALID_FILE_ATTRIBUTES) {
				break;
			}
		}
		if (pick >= 1000 || !copy_profile_renamed(src, dst, base)) {
			say(L"新建档案失败：无法写入 profiles 目录");
			break;
		}
		fusion_profiles_touch_reload(dir);
		Sleep(150); /* let hwrx-fusion rescan before we select the new entry */
		char files2[PANEL_MAX_PROFILES][MAX_PATH];
		int n2 = fusion_profile_files(dir, files2, PANEL_MAX_PROFILES);
		int newidx = 0;
		for (int i = 0; i < n2; i++) {
			if (_stricmp(files2[i], fname) == 0) {
				newidx = i;
				break;
			}
		}
		int ip = setting_index_of("cf20", "profile");
		if (ip >= 0) {
			set_num(ip, (float)newidx);
			mark_edited(ip);
		}
		save_all();
		cf20_panel_push_offsets();
		wchar_t msg[160];
		swprintf_s(msg, 160, L"已新建并切换到档案 %hs（已保存）", fname);
		say(msg);
		break;
	}

	case A_CF20_PROFILE_DELETE: {
		char dir[MAX_PATH];
		if (!fusion_profiles_dir(dir, sizeof(dir))) {
			say(L"未找到 tools\\fusion\\profiles 目录");
			break;
		}
		char files[PANEL_MAX_PROFILES][MAX_PATH];
		int n = fusion_profile_files(dir, files, PANEL_MAX_PROFILES);
		if (n <= 1) {
			say(L"至少保留一个 CF20 档案，不能删除");
			break;
		}
		int cur = cf20_panel_current_index(n);
		if (_stricmp(files[cur], "cf20-default.json") == 0) {
			say(L"默认档案 cf20-default.json 不可删除");
			break;
		}
		wchar_t filew[MAX_PATH], msg[256];
		MultiByteToWideChar(CP_UTF8, 0, files[cur], -1, filew, MAX_PATH);
		swprintf_s(msg, 256, L"删除当前 CF20 档案“%ls”？\n删除后会切回默认档案，操作不可撤销。", filew);
		if (MessageBoxW(GetForegroundWindow(), msg, L"HUAWEI XR 控制中心", MB_YESNO | MB_ICONWARNING) != IDYES) {
			break;
		}
		char full[MAX_PATH];
		snprintf(full, sizeof(full), "%s\\%s", dir, files[cur]);
		if (!DeleteFileA(full)) {
			say(L"删除档案失败（文件可能被占用）");
			break;
		}
		fusion_profiles_touch_reload(dir);
		Sleep(150);
		int ip = setting_index_of("cf20", "profile");
		if (ip >= 0) {
			set_num(ip, 0.0f);
			mark_edited(ip);
		}
		save_all();
		cf20_panel_push_offsets();
		say(L"已删除当前档案并切回默认档案");
		break;
	}

	case A_CF20_CONNECT:
		if (cf20_panel_connected()) {
			say(L"CF20 已连接，无需重复连接");
		} else if (cf20_panel_request_connect()) {
			say(L"已请求连接 CF20：正在搜索蓝牙手柄，请保持手柄开机");
		} else {
			say(L"CF20 调度器未运行（先启用开关并重启运行时）");
		}
		break;

	case A_CF20_FORGET: {
		wchar_t nm[64] = {0};
		int arc = cf20_panel_archive_last(nm, 64);
		if (arc <= 0) {
			say(L"没有已存档的手柄可删除");
			break;
		}
		wchar_t msg[256];
		if (cf20_panel_connected()) {
			swprintf_s(msg, 256, L"删除已存档手柄“%ls”并断开当前连接？\n删除后再次使用需重新点“蓝牙连接”建档。", nm);
		} else {
			swprintf_s(msg, 256, L"删除已存档手柄“%ls”？\n删除后再次使用需重新点“蓝牙连接”建档。", nm);
		}
		if (MessageBoxW(GetForegroundWindow(), msg, L"HUAWEI XR 控制中心", MB_YESNO | MB_ICONWARNING) != IDYES) {
			break;
		}
		if (cf20_panel_request_forget()) {
			say(nm[0] != L'\0' ? L"已请求删除手柄存档并断开连接" : L"已请求删除手柄存档");
		} else {
			char path[512] = {0};
			if (cf20_panel_archive_path(path, sizeof(path)) && DeleteFileA(path)) {
				say(L"已删除存档手柄（调度器未运行）");
			} else {
				say(L"删除存档失败：调度器未运行且无法删除存档文件");
			}
		}
		break;
	}

	case A_CF20_RECENTER:
		if (cf20_panel_recenter()) {
			say(L"已请求 CF20 回正（当前朝向记为前方）");
		} else {
			say(L"CF20 未连接或未启动（先在输入页启用并重启运行时）");
		}
		break;

	case A_LAUNCH_ADD: {
		wchar_t err[256];
		int before = g_launch_n;
		if (!hwrx_launcher_pick_and_add(g_state_path, err, _countof(err))) {
			say(err[0] ? err : L"添加程序失败");
		} else {
			launcher_reload();
			if (g_launch_n > before) {
				say(L"已添加启动器程序");
			} else {
				say(L"已取消添加或程序已在列表中");
			}
		}
		break;
	}

	case A_LAUNCH_ROW:
		g_launch_sel = idx;
		break;

	case A_LAUNCH_RUN:
		launcher_launch(idx);
		break;

	case A_LAUNCH_REMOVE:
		launcher_remove(idx);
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
		RegisterHotKey(hwnd, HWRX_HOTKEY_EMERGENCY, MOD_CONTROL | MOD_ALT | MOD_SHIFT, 'Q');
		DragAcceptFiles(hwnd, TRUE);
		return 0;

	case WM_DROPFILES: {
		HDROP hDrop = (HDROP)wp;
		UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
		int added = 0;
		for (UINT i = 0; i < count; i++) {
			wchar_t path[HWRX_LAUNCHER_PATH_MAX];
			if (DragQueryFileW(hDrop, i, path, _countof(path)) == 0) {
				continue;
			}
			if (!hwrx_launcher_supported_path(path)) {
				continue;
			}
			if (launcher_add_one(path)) {
				added++;
			}
		}
		DragFinish(hDrop);
		if (added > 0) {
			g_page = P_LAUNCHER;
			g_scroll = 0;
			InvalidateRect(hwnd, NULL, FALSE);
		}
		return 0;
	}

	case WM_LBUTTONDBLCLK: {
		ui_sync_metrics(hwnd);
		float x = ui_mouse_x(lp);
		float y = ui_mouse_y(lp);
		int h = hit_test(x, y);
		if (h >= 0 && g_hits[h].act == A_LAUNCH_ROW) {
			g_page = P_LAUNCHER;
			launcher_launch(g_hits[h].arg);
			InvalidateRect(hwnd, NULL, FALSE);
		}
		return 0;
	}

	case WM_HOTKEY:
		if ((int)wp == HWRX_HOTKEY_EMERGENCY) {
			/* 应急逃生：输出窗口全屏/置顶盖住桌面或异常切不走时，立即停止
			 * 运行时并关闭控制中心，不走未保存确认弹窗。 */
			if (g_closing || g_close_requested) {
				return 0;
			}
			InterlockedExchange(&g_keep_runtime, 0);
			set_phase_text(L"应急停止");
			begin_close(false);
		}
		return 0;

	case WM_SIZE:
		if (g_rt != NULL) {
			g_rt->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
			g_rt_size = D2D1::SizeU(LOWORD(lp), HIWORD(lp));
		}
		ui_sync_metrics(hwnd);
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;

	case WM_DPICHANGED: {
		/* Moved to a monitor with another Windows display scale: adopt the
		 * new factor and resize to the shell's suggested physical rect. */
		UINT dpi = HIWORD(wp);
		if (dpi < 96) dpi = 96;
		if (dpi > 480) dpi = 480;
		g_dpi_scale = (float)dpi / 96.0f;
		const RECT *sug = (const RECT *)lp;
		if (sug != NULL) {
			SetWindowPos(hwnd, NULL, sug->left, sug->top, sug->right - sug->left, sug->bottom - sug->top,
			             SWP_NOZORDER | SWP_NOACTIVATE);
		}
		ui_sync_metrics(hwnd);
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;
	}

	case WM_TIMER: {
		BOOL visible = IsWindowVisible(hwnd);
		DWORD now = GetTickCount();
		/* 隐藏到后台（--boot 启动完成后窗口被隐藏）时控制中心不需要 2 Hz 刷新状态和
		 * 每 2 秒枚举全部 HID 接口；把定时器本身从 500ms 降到 2s，状态刷新跟随定时器，
		 * 设备探测降到 30 秒，并跳过对隐藏窗口的无效重绘，降低后台空转 CPU。
		 * 窗口重新可见时立刻恢复 500ms，不增加前台交互延迟。 */
		static int timer_ms = -1;
		int want_ms = visible ? 500 : 2000;
		if (timer_ms != want_ms) {
			timer_ms = want_ms;
			SetTimer(hwnd, 1, (UINT)want_ms, NULL);
		}
		if (visible) {
			runtime_refresh();
			ctrl_panel_load();
		}
		runtime_keeper_tick();
		DWORD dev_interval = visible ? 2000u : 30000u;
		if ((DWORD)(now - g_last_dev_probe) > dev_interval) {
			g_last_dev_probe = now;
			probe_devices();
			profile_apply_if_new();
			follow_center_autoclear();
		}
		if (g_status_until != 0 && now > g_status_until) {
			g_status_until = 0;
			wcsncpy_s(g_status, 160, L"就绪", _TRUNCATE);
		}
		if (visible) {
			InvalidateRect(hwnd, NULL, FALSE);
		}
		return 0;
	}

	case WM_MOUSEMOVE: {
		ui_sync_metrics(hwnd);
		float x = ui_mouse_x(lp);
		float y = ui_mouse_y(lp);
		g_mouse_x = x;
		g_mouse_y = y;
		int h = hit_test(x, y);
		int row = -1;
		if (h >= 0) {
			int a = g_hits[h].act;
			if (a == A_NONE || a == A_ROW || a == A_DEC || a == A_INC) {
				row = g_hits[h].arg;
			}
		}
		bool repaint = true; /* also refreshes stepper button hover */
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
		g_mouse_x = -1.0f;
		g_mouse_y = -1.0f;
		InvalidateRect(hwnd, NULL, FALSE);
		return 0;

	case WM_CLOSE:
		/* Top-right X: show "正在关闭" immediately, clean the runtime in a
		 * worker, and close this window once cleanup finishes. It does not
		 * bring the official assistant back; the OpenVR row does that. */
		if (g_closing || g_close_requested) {
			return 0;
		}
		if (g_dirty) {
			int r = MessageBoxW(hwnd, L"有未保存的修改。\n\n是：保存并退出\n否：放弃修改并退出",
			                    L"HUAWEI XR 控制中心", MB_YESNO | MB_ICONQUESTION);
			if (r == IDYES) {
				save_all();
			}
		}
		begin_close(false);
		return 0;

	case HWRX_WM_CLOSE_NOW:
		InterlockedExchange(&g_close_requested, 1);
		InvalidateRect(hwnd, NULL, FALSE);
		UpdateWindow(hwnd);
		DestroyWindow(hwnd);
		return 0;

	case WM_LBUTTONDOWN: {
		ui_sync_metrics(hwnd);
		float x = ui_mouse_x(lp);
		float y = ui_mouse_y(lp);
		int h = hit_test(x, y);
		if (g_boot_mode) {
			boot_log(L"click x=%.0f y=%.0f nhits=%d hit=%d", x, y, g_nhits, h);
		}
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

static int
panel_cli_output_check(void)
{
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argv == NULL) {
		return 7;
	}
	const wchar_t *tokenw = NULL;
	bool list_only = false;
	for (int i = 1; i < argc; i++) {
		if (wcscmp(argv[i], L"--check-output") == 0 && i + 1 < argc) {
			tokenw = argv[i + 1];
			i++;
		} else if (wcscmp(argv[i], L"--list-outputs") == 0) {
			list_only = true;
		}
	}
	refresh_display_outputs(true);
	if (list_only) {
		for (int i = 0; i < g_out_choice_n; i++) {
			printf("CHOICE|%d|%s|%s|%d|%d\n", i, g_out_choices[i].adapter_luid,
			       g_out_choices[i].token, g_out_choices[i].huawei ? 1 : 0, g_out_choices[i].active ? 1 : 0);
		}
		fflush(stdout);
		LocalFree(argv);
		return g_out_choice_n > 0 ? 0 : 7;
	}
	char token[OUTPUT_TOKEN_MAX * 2] = "";
	if (tokenw != NULL) {
		WideCharToMultiByte(CP_UTF8, 0, tokenw, -1, token, (int)sizeof(token), NULL, NULL);
	}
	int found = display_output_find_choice(token);
	if (found >= 0) {
		printf("OK|%s|%s\n", g_out_choices[found].adapter_luid, g_out_choices[found].token);
	} else {
		printf("MISSING|choices=%d|%s\n", g_out_choice_n, token);
	}
	fflush(stdout);
	LocalFree(argv);
	return found >= 0 ? 0 : 7;
}

int WINAPI
wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show)
{
	(void)prev;
	if (cmd != NULL &&
	    (wcsstr(cmd, L"--check-output") != NULL || wcsstr(cmd, L"--list-outputs") != NULL)) {
		return panel_cli_output_check();
	}
	/* Be DPI aware before creating any window: on 125%/150%/200% Windows
	 * display scaling, a DPI-unaware window is bitmap-stretched by DWM and all
	 * text looks blurry.  Per-monitor v2 lets us render at native pixels. */
	if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
		SetProcessDPIAware();
	}
	ui_update_scale(NULL);
	g_view_scale = g_dpi_scale;

	if (cmd != NULL && wcsstr(cmd, L"--boot-direct") != NULL) {
		g_boot_mode = 1;
		g_boot_direct = 1;
	} else if (cmd != NULL && wcsstr(cmd, L"--boot") != NULL) {
		g_boot_mode = 1;
	}

	CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	resolve_layout();
	g_elevated = panel_process_is_elevated();
	if (g_elevated) {
		InterlockedExchange(&g_keep_runtime, 0);
		set_phase_text(HWRX_ELEVATED_STATUS);
		boot_log(L"elevated process detected: runtime start and keeper disabled");
	}
	block_load();
	create_resources();
	ensure_desktop_section();
	ensure_desktop_keys();
	ensure_render_pose_keys();
	ensure_developer_section();
	ensure_cf20_section();
	ensure_preview_section();
	ensure_compositor_taskbar_key();
	ensure_compositor_refresh_key();
	ensure_compositor_display_output_key();
	ensure_compositor_allow_non_huawei_key();
	ensure_compositor_compat_mode_key();
	ensure_preferred_image_count_default();
	ensure_output_mode_dev_guard();
	ensure_allow_non_huawei_dev_guard();
	ensure_compat_mode_dev_guard();
	config_load();
	ctrl_panel_load();
	desktop_state_write();
	calib_load();
	probe_devices();
	profile_apply_if_new();
	if (display_output_migrate_saved_token()) {
		boot_log(L"display output saved token refreshed to current device name");
	}
	follow_center_autoclear();
	desktop_state_write();
	runtime_refresh();

	WNDCLASSEXW wc = {0};
	wc.cbSize = sizeof(wc);
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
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

	HWND hwnd = CreateWindowExW(0, WND_CLASS, WND_TITLE, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
	                            (int)(1180.0f * g_dpi_scale + 0.5f), (int)(780.0f * g_dpi_scale + 0.5f), NULL, NULL, inst,
	                            NULL);
	if (hwnd == NULL) {
		return 1;
	}
	g_main = hwnd;
	ui_update_scale(hwnd);
	ui_sync_metrics(hwnd);
	/* Keep the window inside the work area on small screens (work area is in
	 * physical pixels because this process is per-monitor DPI aware). */
	RECT work;
	SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
	int ww = (int)(1180.0f * g_dpi_scale + 0.5f);
	int wh = (int)(940.0f * g_dpi_scale + 0.5f);
	int max_w = work.right - work.left - 80;
	int max_h = work.bottom - work.top - 60;
	if (ww > max_w) {
		ww = max_w;
	}
	/* 800 was too short for the "首页" page: the runtime card ends with the
	 * OpenVR switch and it was being clipped off the bottom, so the only way out
	 * of runtime mode was invisible. Let the window use the work area height. */
	if (wh > max_h) {
		wh = max_h;
	}
	if (ww < 480) {
		ww = 480;
	}
	if (wh < 360) {
		wh = 360;
	}
	SetWindowPos(hwnd, NULL, work.left + (work.right - work.left - ww) / 2, work.top + (work.bottom - work.top - wh) / 2,
	             ww, wh, SWP_NOZORDER);
	ui_sync_metrics(hwnd);
	ShowWindow(hwnd, show);

	if (g_elevated) {
		MessageBoxW(hwnd, HWRX_ELEVATED_DETAIL, L"请用普通权限启动控制中心", MB_OK | MB_ICONWARNING);
	}

	if (g_boot_mode) {
		start_boot_flow();
	}

	MSG msg;
	while (GetMessageW(&msg, NULL, 0, 0) > 0) {
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	if (g_close_open_assistant) {
		spawn_overlay_after_close();
	}

	CoUninitialize();
	return 0;
}


