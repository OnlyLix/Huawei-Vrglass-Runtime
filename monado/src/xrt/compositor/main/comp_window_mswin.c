// Copyright 2019-2022, Collabora, Ltd.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Microsoft Windows window code.
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup comp_main
 */

#include <stdlib.h>
#include <string.h>
#include "xrt/xrt_compiler.h"
#include "main/comp_window.h"
#include "main/hwrx_ctrl.h"
#include "util/u_misc.h"
#include "os/os_threading.h"


#undef ALLOW_CLOSING_WINDOW

/*
 *
 * Private structs.
 *
 */

/*!
 * A Microsoft Windows window.
 *
 * @implements comp_target_swapchain
 */
struct comp_window_mswin
{
	struct comp_target_swapchain base;
	struct os_thread_helper oth;

	ATOM window_class;
	HINSTANCE instance;
	HWND window;


	bool fullscreen_requested;
	bool should_exit;
	bool thread_started;
	bool thread_exited;

	//! Monitor chosen at init time, and its work area.
	HMONITOR monitor;
	RECT monitor_rect;
	//! 所选显示器的设备名，用于检测热插拔或显示器重新分配。
	WCHAR monitor_device[64];
	//! 由 WM_DISPLAYCHANGE / WM_DEVICECHANGE 置位，由窗口循环消费。
	bool display_dirty;

	//! True when the user asked for an exclusive fullscreen mode switch.
	bool want_exclusive;
	//! True when the user asked to stay windowed during bring-up.
	bool want_windowed;
	//! True when the output window should keep a taskbar entry (HWRX_WINDOW_TASKBAR=1).
	//! Default off: the window is created as a tool window so it stays out of the
	//! taskbar and Alt+Tab; it is the glasses output, not a window the user clicks.
	bool want_taskbar;
	//! True when the saved output is a normal desktop monitor (not a Huawei VR Glass
	//! panel). Such an output is always shown as a normal, non-topmost window with a
	//! taskbar/Alt+Tab entry so a wrong selection can never trap the desktop.
	bool desktop_output;
	//! Requested display refresh rate in Hz from HWRX_REFRESH_HZ (0 = auto/current).
	int want_refresh_hz;
	//! Actual refresh rate applied to monitor/compositor pacing at init.
	int active_refresh_hz;
	//! Original display mode saved before a mode/refresh switch so teardown restores it.
	DEVMODEW saved_mode;
	bool have_saved_mode;
	//! True when we actually switched the display mode and must restore it.
	bool display_mode_changed;
};

#ifndef DBT_DEVICEARRIVAL
#define DBT_DEVICEARRIVAL 0x8000
#define DBT_DEVICEREMOVECOMPLETE 0x8004
#define DBT_DEVNODES_CHANGED 0x0007
#endif

static WCHAR szWindowClass[] = L"Monado";
static WCHAR szWindowData[] = L"MonadoWindow";

#define COMP_ERROR_GETLASTERROR(C, MSG_WITH_PLACEHOLDER, MSG_WITHOUT_PLACEHOLDER)                                      \
	do {                                                                                                           \
		DWORD err = GetLastError();                                                                            \
		char *buf = NULL;                                                                                      \
		if (0 != FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM, NULL, err,        \
		                        LANG_SYSTEM_DEFAULT, (LPSTR)&buf, 256, NULL)) {                                \
			COMP_ERROR(C, MSG_WITH_PLACEHOLDER, buf);                                                      \
			LocalFree(buf);                                                                                \
		} else {                                                                                               \
			COMP_ERROR(C, MSG_WITHOUT_PLACEHOLDER);                                                        \
		}                                                                                                      \
	} while (0)
/*
 *
 * Functions.
 *
 */

static void
draw_window(HWND hWnd, struct comp_window_mswin *cwm)
{
	ValidateRect(hWnd, NULL);
}

/*!
 * X on the window only *requests* shutdown, the window stays alive.
 *
 * It used to DestroyWindow right here: the window thread kept spinning and
 * the present path kept using the handle while the main thread was already
 * tearing the compositor down -> 0xc0000005 on a destroyed window.
 * Now the window thread only signals a named event; the service main loop
 * (ipc_server main_loop) asks clients to quit, joins this thread, then tears down.
 */

#define HWRX_CLOSE_EVENT_NAME L"Local\\HwrxServiceCloseRequest"

static void
hwrx_window_request_close(struct comp_window_mswin *cwm)
{
	HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, HWRX_CLOSE_EVENT_NAME);
	if (h == NULL) {
		COMP_ERROR(cwm->base.base.c, "WM_CLOSE: cannot open the close event (%lu)", GetLastError());
		return;
	}
	SetEvent(h);
	CloseHandle(h);
	COMP_INFO(cwm->base.base.c, "WM_CLOSE: graceful exit requested, window kept until teardown");
}

static LRESULT CALLBACK
WndProc(HWND hWnd, unsigned int message, WPARAM wParam, LPARAM lParam)
{
	struct comp_window_mswin *cwm = GetPropW(hWnd, szWindowData);

	if (!cwm) {
		// This is before we've set up our window, or for some other helper window...
		// We might want to handle messages differently in here.
		return DefWindowProcW(hWnd, message, wParam, lParam);
	}
	switch (message) {
	case WM_ACTIVATEAPP: {
		// P5-9: on Windows a fullscreen window that is not the foreground
		// window is demoted by the compositor/driver to ~30 Hz presents
		// (measured: vkQueuePresentKHR blocks 20-27 ms, loop settles at
		// 30.0 fps within ~1.5 s of losing foreground, back to 90 the
		// moment it is foreground again). Report focus changes so the
		// window loop can react.
		struct comp_compositor *c = cwm->base.base.c;
		COMP_INFO(c, "HWRX-FG window %s foreground", wParam ? "gained" : "lost");
		break;
	}
	case WM_PAINT:
		// COMP_INFO(c, "WM_PAINT");
		draw_window(hWnd, cwm);
		break;
	case WM_DISPLAYCHANGE:
		cwm->display_dirty = true;
		break;
	case WM_DEVICECHANGE:
		if (wParam == DBT_DEVICEARRIVAL || wParam == DBT_DEVICEREMOVECOMPLETE || wParam == DBT_DEVNODES_CHANGED) {
			cwm->display_dirty = true;
		}
		break;
	case WM_QUIT:
		// COMP_INFO(c, "WM_QUIT");
		PostQuitMessage(0);
		break;
	case WM_CLOSE:
		// COMP_INFO(c, "WM_CLOSE");
		hwrx_window_request_close(cwm);
		break;
	case WM_DESTROY:
		// COMP_INFO(c, "WM_DESTROY");
		// Post a quit message and return.
		PostQuitMessage(0);
		break;
	default: return DefWindowProcW(hWnd, message, wParam, lParam);
	}
	return 0;
}


static inline struct vk_bundle *
get_vk(struct comp_window_mswin *cwm)
{
	return &cwm->base.base.c->base.vk;
}

// Defined further down, needed by destroy.
static void
comp_window_mswin_leave_exclusive(struct comp_window_mswin *w);

static void
comp_window_mswin_destroy(struct comp_target *ct)
{
	struct comp_window_mswin *cwm = (struct comp_window_mswin *)ct;

	COMP_INFO(ct->c, "TEARDOWN mswin: thread destroy start");
	// Stop the Windows thread first, destroy also stops the thread.
	os_thread_helper_destroy(&cwm->oth);
	COMP_INFO(ct->c, "TEARDOWN mswin: thread gone");

	// Give the panel back its original mode before we go away.
	comp_window_mswin_leave_exclusive(cwm);
	COMP_INFO(ct->c, "TEARDOWN mswin: exclusive released");

	comp_target_swapchain_cleanup(&cwm->base);
	COMP_INFO(ct->c, "TEARDOWN mswin: swapchain cleaned");

	//! @todo

	free(ct);
}

static void
comp_window_mswin_update_window_title(struct comp_target *ct, const char *title)
{
	//! @todo
}

/*
 *
 * Monitor selection and fullscreen helpers.
 *
 */

/*!
 * 显示输出选择结果。
 */
enum mswin_pick_status
{
	MSWIN_PICK_OK = 0,
	MSWIN_PICK_NOT_SELECTED,
	MSWIN_PICK_NOT_FOUND,
};

/*!
 * State used while scanning the monitors.
 */
struct mswin_monitor_pick
{
	//! Index of the explicitly requested monitor, -1 if not using an index.
	int requested_index;
	//! Substring of the device name to match, NULL for none.
	const char *requested_name;
	//! Exact monitor device name from EnumDisplayDevices, NULL for none.
	const wchar_t *requested_device;

	//! Number of monitors seen so far.
	int seen;
	//! Best match found, if any.
	HMONITOR best;
	RECT best_rect;
	//! True when a match was found.
	bool matched;
};

static BOOL CALLBACK
mswin_monitor_enum_proc(HMONITOR hm, HDC hdc, LPRECT rect, LPARAM data)
{
	(void)hdc;
	(void)rect;
	struct mswin_monitor_pick *pick = (struct mswin_monitor_pick *)data;

	MONITORINFOEXW mi;
	U_ZERO(&mi);
	mi.cbSize = sizeof(mi);
	if (!GetMonitorInfoW(hm, (MONITORINFO *)&mi)) {
		return TRUE;
	}

	const RECT work = mi.rcMonitor;

	// Explicit panel device name (from the saved display output choice) is the
	// only match accepted for a saved choice: never fall back to another screen.
	if (pick->requested_device != NULL) {
		if (_wcsicmp(mi.szDevice, pick->requested_device) == 0) {
			pick->best = hm;
			pick->best_rect = work;
			pick->matched = true;
			return FALSE;
		}
		pick->seen++;
		return TRUE;
	}

	// Legacy explicit device-name substring (e.g. HWV0003 or DISPLAY2).
	if (pick->requested_name != NULL) {
		WCHAR wide[64];
		U_ZERO(wide);
		MultiByteToWideChar(CP_ACP, 0, pick->requested_name, -1, wide, 64);
		if (wcsstr(mi.szDevice, wide) != NULL) {
			pick->best = hm;
			pick->best_rect = work;
			pick->matched = true;
			return FALSE;
		}
		pick->seen++;
		return TRUE;
	}

	// Legacy explicit monitor index (0, 1, ...); kept for test scripts only.
	if (pick->requested_index >= 0) {
		if (pick->seen == pick->requested_index) {
			pick->best = hm;
			pick->best_rect = work;
			pick->matched = true;
			return FALSE;
		}
		pick->seen++;
		return TRUE;
	}

	// No explicit request: do not auto-select anything.
	pick->seen++;
	return TRUE;
}

/*!
 * 将 UTF-8 字段转为宽字符；面板保存的稳定标识把反斜杠统一写成 '/'，
 * 这里转换回 Windows 的 '\'，避免 JSON 字符串里出现转义反斜杠。
 */
static bool
mswin_copy_token_field(const char *s, size_t len, wchar_t *dst, size_t cap)
{
	if (dst == NULL || cap == 0) {
		return false;
	}
	dst[0] = 0;
	if (len == 0) {
		return true;
	}
	int n = MultiByteToWideChar(CP_UTF8, 0, s, (int)len, dst, (int)cap - 1);
	if (n <= 0) {
		dst[0] = 0;
		return false;
	}
	dst[n] = 0;
	for (int i = 0; i < n; i++) {
		if (dst[i] == L'/') {
			dst[i] = L'\\';
		}
	}
	return true;
}

/*!
 * 解析稳定显示输出标识：
 *   HWRX_OUTPUT|1|<adapter_id>|<monitor_id>|<device_name>
 * 字段里的 Windows 反斜杠由面板统一编码为 '/'。
 */
static bool
mswin_parse_output_choice(const char *env,
                          wchar_t *adapter_id,
                          size_t adapter_cap,
                          wchar_t *monitor_id,
                          size_t monitor_cap,
                          wchar_t *device_name,
                          size_t device_cap)
{
	if (env == NULL || strncmp(env, "HWRX_OUTPUT|1|", 14) != 0) {
		return false;
	}
	const char *a = env + 14;
	const char *b1 = strchr(a, '|');
	if (b1 == NULL) {
		return false;
	}
	const char *m = b1 + 1;
	const char *b2 = strchr(m, '|');
	if (b2 == NULL) {
		return false;
	}
	const char *d = b2 + 1;
	return mswin_copy_token_field(a, (size_t)(b1 - a), adapter_id, adapter_cap) &&
	       mswin_copy_token_field(m, (size_t)(b2 - m), monitor_id, monitor_cap) &&
	       mswin_copy_token_field(d, strlen(d), device_name, device_cap);
}

/*!
 * 按用户保存的适配器 + 显示器 PnP 标识查找对应的 \\.\DISPLAYx 设备名。
 * 找不到就返回 false，绝不回退到其他显卡或显示器。
 */
static bool
mswin_find_display_device_for_choice(const wchar_t *adapter_id,
                                     const wchar_t *monitor_id,
                                     const wchar_t *device_name,
                                     wchar_t *out,
                                     size_t cap)
{
	out[0] = 0;
	DISPLAY_DEVICEW dd;
	U_ZERO(&dd);
	dd.cb = sizeof(dd);
	for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
		if (adapter_id[0] != 0 && _wcsicmp(dd.DeviceID, adapter_id) != 0) {
			continue;
		}
		if (monitor_id[0] == 0) {
			if (device_name[0] == 0 || _wcsicmp(dd.DeviceName, device_name) == 0) {
				wcsncpy_s(out, cap, dd.DeviceName, _TRUNCATE);
				return true;
			}
			continue;
		}
		DISPLAY_DEVICEW mon;
		U_ZERO(&mon);
		mon.cb = sizeof(mon);
		for (DWORD j = 0; EnumDisplayDevicesW(dd.DeviceName, j, &mon, 0); j++) {
			if (_wcsicmp(mon.DeviceID, monitor_id) == 0) {
				wcsncpy_s(out, cap, dd.DeviceName, _TRUNCATE);
				return true;
			}
		}
	}
	return false;
}

/*!
 * 归一化 PnP 路径用于跨 API 比较：去掉 \\?\ 前缀，'#' 统一成 '\'，转小写。
 */
static void
mswin_normalize_pnp_path(const wchar_t *src, wchar_t *dst, size_t cap)
{
	if (dst == NULL || cap == 0) {
		return;
	}
	dst[0] = 0;
	if (src == NULL) {
		return;
	}
	while (*src == L'\\' || *src == L'?' || *src == L'/') {
		src++;
	}
	size_t o = 0;
	for (; *src != 0 && o + 1 < cap; src++) {
		wchar_t c = *src;
		if (c == L'#') {
			c = L'\\';
		} else if (c == L'/') {
			c = L'\\';
		}
		if (c >= L'A' && c <= L'Z') {
			c = (wchar_t)(c - L'A' + L'a');
		}
		dst[o++] = c;
	}
	dst[o] = 0;
}

/*!
 * 从 MONITOR\HWV0003\{class}\0006 这种 PnP 标识里取出硬件 ID 段（HWV0003）。
 */
static void
mswin_monitor_hwid(const wchar_t *monitor_id, wchar_t *out, size_t cap)
{
	if (out == NULL || cap == 0) {
		return;
	}
	out[0] = 0;
	if (monitor_id == NULL) {
		return;
	}
	const wchar_t *p = monitor_id;
	if (_wcsnicmp(p, L"MONITOR\\", 8) == 0) {
		p += 8;
	}
	const wchar_t *e = wcschr(p, L'\\');
	size_t len = e != NULL ? (size_t)(e - p) : wcslen(p);
	if (len >= cap) {
		len = cap - 1;
	}
	wcsncpy_s(out, cap, p, len);
	/* 归一化后的 QDC 目标路径全为小写，这里也转小写再做包含匹配。 */
	for (size_t i = 0; i < len; i++) {
		if (out[i] >= L'A' && out[i] <= L'Z') {
			out[i] = (wchar_t)(out[i] - L'A' + L'a');
		}
	}
}

/*!
 * 查询当前活动路径（含 HMD / 虚拟模式输出），按保存的适配器 PnP、显示器 PnP
 * 和 GDI 设备名匹配，并返回该路径的源适配器 LUID 与目标设备路径。
 * 匹配失败时不回退到其他路径。
 */
static bool
mswin_query_selected_output_path(const wchar_t *adapter_id,
                                 const wchar_t *monitor_id,
                                 const wchar_t *device_name,
                                 LUID *out_luid,
                                 wchar_t *out_view,
                                 size_t view_cap,
                                 wchar_t *out_monitor_path,
                                 size_t monitor_path_cap,
                                 wchar_t *out_adapter_path,
                                 size_t adapter_path_cap)
{
	const UINT32 flags = QDC_ONLY_ACTIVE_PATHS | QDC_VIRTUAL_MODE_AWARE | QDC_INCLUDE_HMD;
	UINT32 path_count = 0;
	UINT32 mode_count = 0;
	LONG qr = GetDisplayConfigBufferSizes(flags, &path_count, &mode_count);
	if (qr != ERROR_SUCCESS) {
		return false;
	}
	if (path_count == 0 || path_count > 256) {
		return false;
	}
	DISPLAYCONFIG_PATH_INFO *paths = calloc(path_count, sizeof(*paths));
	DISPLAYCONFIG_MODE_INFO *modes = calloc(mode_count ? mode_count : 1, sizeof(*modes));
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

	wchar_t adapter_norm[512] = {0};
	wchar_t hwid[128] = {0};
	mswin_normalize_pnp_path(adapter_id, adapter_norm, ARRAY_SIZE(adapter_norm));
	mswin_monitor_hwid(monitor_id, hwid, ARRAY_SIZE(hwid));

	bool found = false;
	for (UINT32 i = 0; i < path_count; i++) {
		DISPLAYCONFIG_SOURCE_DEVICE_NAME src = {0};
		src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
		src.header.size = sizeof(src);
		src.header.adapterId = paths[i].sourceInfo.adapterId;
		src.header.id = paths[i].sourceInfo.id;
		if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) {
			continue;
		}
		DISPLAYCONFIG_TARGET_DEVICE_NAME tgt = {0};
		tgt.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
		tgt.header.size = sizeof(tgt);
		tgt.header.adapterId = paths[i].targetInfo.adapterId;
		tgt.header.id = paths[i].targetInfo.id;
		if (DisplayConfigGetDeviceInfo(&tgt.header) != ERROR_SUCCESS) {
			continue;
		}
		DISPLAYCONFIG_ADAPTER_NAME adap = {0};
		adap.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
		adap.header.size = sizeof(adap);
		adap.header.adapterId = paths[i].sourceInfo.adapterId;
		LONG ar = DisplayConfigGetDeviceInfo(&adap.header);

		wchar_t qdc_adapter_norm[512] = {0};
		wchar_t qdc_mon_norm[512] = {0};
		if (ar == ERROR_SUCCESS) {
			mswin_normalize_pnp_path(adap.adapterDevicePath, qdc_adapter_norm,
			                         ARRAY_SIZE(qdc_adapter_norm));
		}
		mswin_normalize_pnp_path(tgt.monitorDevicePath, qdc_mon_norm, ARRAY_SIZE(qdc_mon_norm));

		bool adapter_ok = false;
		if (adapter_norm[0] != 0) {
			if (qdc_adapter_norm[0] != 0 && wcsstr(qdc_adapter_norm, adapter_norm) != NULL) {
				adapter_ok = true;
			} else {
				/* 有些系统 GET_ADAPTER_NAME 失败，退回用 GDI 设备名 + EnumDisplayDevices 校验。 */
				DISPLAY_DEVICEW dd;
				U_ZERO(&dd);
				dd.cb = sizeof(dd);
				wchar_t dev_norm[128] = {0};
				mswin_normalize_pnp_path(device_name, dev_norm, ARRAY_SIZE(dev_norm));
				for (DWORD k = 0; EnumDisplayDevicesW(NULL, k, &dd, 0); k++) {
					wchar_t dd_norm[512] = {0};
					wchar_t ddn[128] = {0};
					mswin_normalize_pnp_path(dd.DeviceID, dd_norm, ARRAY_SIZE(dd_norm));
					mswin_normalize_pnp_path(dd.DeviceName, ddn, ARRAY_SIZE(ddn));
					if (wcsstr(adapter_norm, dd_norm) != NULL &&
					    _wcsicmp(ddn, src.viewGdiDeviceName) == 0) {
						adapter_ok = true;
						break;
					}
				}
				(void)dev_norm;
			}
		} else {
			adapter_ok = true;
		}
		if (!adapter_ok) {
			continue;
		}

		bool monitor_ok = false;
		if (monitor_id[0] == 0) {
			monitor_ok = true;
		} else if (hwid[0] != 0 && wcsstr(qdc_mon_norm, hwid) != NULL) {
			monitor_ok = true;
		} else {
			wchar_t friendly_norm[128] = {0};
			mswin_normalize_pnp_path(tgt.monitorFriendlyDeviceName, friendly_norm, ARRAY_SIZE(friendly_norm));
			wchar_t mon_norm[512] = {0};
			mswin_normalize_pnp_path(monitor_id, mon_norm, ARRAY_SIZE(mon_norm));
			if (friendly_norm[0] != 0 && (wcsstr(mon_norm, friendly_norm) != NULL ||
			                              wcsstr(qdc_mon_norm, friendly_norm) != NULL)) {
				monitor_ok = true;
			}
		}
		if (!monitor_ok) {
			continue;
		}

		bool device_ok = (device_name[0] == 0 || _wcsicmp(device_name, src.viewGdiDeviceName) == 0);
		/* 设备名可能在重连后从 DISPLAY42 变成其他编号；如果适配器/显示器硬件 ID
		 * 唯一匹配，允许接受新设备名。存在多个同型号显示器时设备名用于区分。 */
		if (!device_ok) {
			int same_hw = 0;
			for (UINT32 j = 0; j < path_count; j++) {
				if (j == i) {
					continue;
				}
				DISPLAYCONFIG_SOURCE_DEVICE_NAME s2 = {0};
				s2.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				s2.header.size = sizeof(s2);
				s2.header.adapterId = paths[j].sourceInfo.adapterId;
				s2.header.id = paths[j].sourceInfo.id;
				DISPLAYCONFIG_TARGET_DEVICE_NAME t2 = {0};
				t2.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
				t2.header.size = sizeof(t2);
				t2.header.adapterId = paths[j].targetInfo.adapterId;
				t2.header.id = paths[j].targetInfo.id;
				if (DisplayConfigGetDeviceInfo(&s2.header) == ERROR_SUCCESS &&
				    DisplayConfigGetDeviceInfo(&t2.header) == ERROR_SUCCESS) {
					wchar_t n2[512] = {0};
					mswin_normalize_pnp_path(t2.monitorDevicePath, n2, ARRAY_SIZE(n2));
					if (hwid[0] != 0 && wcsstr(n2, hwid) != NULL &&
					    _wcsicmp(s2.viewGdiDeviceName, device_name) == 0) {
						same_hw++;
					}
				}
			}
			if (same_hw > 0) {
				continue;
			}
		}

		if (out_luid != NULL) {
			*out_luid = paths[i].sourceInfo.adapterId;
		}
		if (out_view != NULL && view_cap > 0) {
			wcsncpy_s(out_view, view_cap, src.viewGdiDeviceName, _TRUNCATE);
		}
		if (out_monitor_path != NULL && monitor_path_cap > 0) {
			wcsncpy_s(out_monitor_path, monitor_path_cap, tgt.monitorDevicePath, _TRUNCATE);
		}
		if (out_adapter_path != NULL && adapter_path_cap > 0) {
			if (ar == ERROR_SUCCESS) {
				wcsncpy_s(out_adapter_path, adapter_path_cap, adap.adapterDevicePath, _TRUNCATE);
			} else {
				out_adapter_path[0] = 0;
			}
		}
		found = true;
		break;
	}

	free(paths);
	free(modes);
	return found;
}

/*!
 * 运行时 Vulkan 初始化前调用：从 XRT_COMPOSITOR_MONITOR 解析所选显示输出的
 * 当前 DXGI adapter LUID，并校验源适配器和目标显示器路径。
 */
bool
comp_window_mswin_resolve_selected_adapter_luid(xrt_luid_t *out_luid,
                                                wchar_t *out_device_name,
                                                size_t out_device_cap)
{
	const char *mon_env = getenv("XRT_COMPOSITOR_MONITOR");
	if (mon_env == NULL || mon_env[0] == '\0') {
		return false;
	}
	if (strncmp(mon_env, "HWRX_OUTPUT|", 12) != 0) {
		/* 测试脚本的序号/名称模式不参与 LUID 强制匹配。 */
		return false;
	}
	wchar_t adapter_id[256] = {0};
	wchar_t monitor_id[256] = {0};
	wchar_t device_name[64] = {0};
	if (!mswin_parse_output_choice(mon_env, adapter_id, ARRAY_SIZE(adapter_id), monitor_id,
	                               ARRAY_SIZE(monitor_id), device_name, ARRAY_SIZE(device_name))) {
		return false;
	}
	wchar_t chosen_device[64] = {0};
	if (!mswin_find_display_device_for_choice(adapter_id, monitor_id, device_name, chosen_device,
	                                          ARRAY_SIZE(chosen_device))) {
		/* 设备名变化时仍让 QueryDisplayConfig 按适配器 + 显示器硬件 ID 尝试匹配。 */
		chosen_device[0] = 0;
	}
	wchar_t qdc_view[64] = {0};
	LUID luid = {0};
	if (!mswin_query_selected_output_path(adapter_id, monitor_id,
	                                      chosen_device[0] ? chosen_device : device_name, &luid,
	                                      qdc_view, ARRAY_SIZE(qdc_view), NULL, 0, NULL, 0)) {
		return false;
	}
	if (out_luid != NULL) {
		memcpy(out_luid->data, &luid, sizeof(luid));
	}
	if (out_device_name != NULL && out_device_cap > 0) {
		wcsncpy_s(out_device_name, out_device_cap, qdc_view, _TRUNCATE);
	}
	return true;
}

/*!
 * 读取用户配置的显示器刷新率（HWRX_REFRESH_HZ）。
 * 返回 0 表示自动，跟随 Windows 当前显示器刷新率；其他返回 30..144 的整数 Hz。
 */
static int
hwrx_requested_refresh_hz(void)
{
	const char *e = getenv("HWRX_REFRESH_HZ");
	if (e == NULL || e[0] == '\0' || strcmp(e, "0") == 0 || _stricmp(e, "auto") == 0) {
		return 0;
	}
	int hz = atoi(e);
	if (hz < 30 || hz > 144) {
		return 0;
	}
	return hz;
}

/*!
 * 判断所选输出是否按华为 VR Glass 处理：标识/名称含 HWV0003、HUAWEIAV03、
 * VR Glass / VRGlass，或当前显示模式为眼镜面板分辨率 3200x1600（满足任一即可）。
 * 分辨率判断优先读取所选设备的当前 DEVMODE，失败时退回 monitor_rect。
 */
static bool
mswin_output_is_huawei_glass(const char *env, const wchar_t *monitor_device, const RECT *monitor_rect)
{
	if (env != NULL &&
	    (strstr(env, "HWV0003") != NULL || strstr(env, "HUAWEIAV03") != NULL ||
	     strstr(env, "VR Glass") != NULL || strstr(env, "VRGlass") != NULL)) {
		return true;
	}
	DWORD width = 0;
	DWORD height = 0;
	if (monitor_device != NULL && monitor_device[0] != 0) {
		DEVMODEW dm;
		U_ZERO(&dm);
		dm.dmSize = sizeof(dm);
		if (EnumDisplaySettingsW(monitor_device, ENUM_CURRENT_SETTINGS, &dm)) {
			width = dm.dmPelsWidth;
			height = dm.dmPelsHeight;
		}
	}
	if (width == 0 && monitor_rect != NULL) {
		width = (DWORD)(monitor_rect->right - monitor_rect->left);
		height = (DWORD)(monitor_rect->bottom - monitor_rect->top);
	}
	return width == 3200 && height == 1600;
}

/*!
 * Pick the monitor we render to, honouring the explicit user selection.
 *
 *   XRT_COMPOSITOR_MONITOR   用户保存的稳定显示输出标识
 *                             HWRX_OUTPUT|1|<adapter_id>|<monitor_id>|<device_name>
 *                             兼容测试脚本的显示器序号或设备名子串
 *   XRT_COMPOSITOR_EXCLUSIVE  1 = try an exclusive fullscreen mode switch
 *   XRT_COMPOSITOR_WINDOWED   1 = stay a normal window, no fullscreen
 *   HWRX_WINDOW_TASKBAR       1 = keep a taskbar / Alt+Tab entry for the output
 *                             window (default 0: tool window, no taskbar entry)
 *   HWRX_ALLOW_NON_HUAWEI_OUTPUT
 *                             1 = 开发者选项「非华为设备也正常输出」：非华为显示器
 *                             也按普通 VR 输出方式输出，不强制桌面安全窗口
 *   HWRX_REFRESH_HZ           auto/0 = 跟随当前显示器刷新率；70/90 = 切到指定刷新率
 *
 * 未选择、或保存的输出当前不可用时返回非 OK：不会自动改用其他显示器。
 */
static enum mswin_pick_status
comp_window_mswin_pick_monitor(struct comp_window_mswin *w, bool log_result)
{
	const char *mon_env = getenv("XRT_COMPOSITOR_MONITOR");
	const char *excl_env = getenv("XRT_COMPOSITOR_EXCLUSIVE");
	const char *win_env = getenv("XRT_COMPOSITOR_WINDOWED");

	w->want_exclusive = excl_env != NULL && excl_env[0] == '1';
	w->want_windowed = win_env != NULL && win_env[0] == '1';
	w->want_refresh_hz = hwrx_requested_refresh_hz();
	{
		const char *tb_env = getenv("HWRX_WINDOW_TASKBAR");
		w->want_taskbar = tb_env != NULL && tb_env[0] == '1';
	}
	w->desktop_output = false;
	const char *allow_non_huawei_env = getenv("HWRX_ALLOW_NON_HUAWEI_OUTPUT");
	const bool allow_non_huawei = allow_non_huawei_env != NULL &&
	                              (strcmp(allow_non_huawei_env, "1") == 0 ||
	                               _stricmp(allow_non_huawei_env, "true") == 0);

	const bool had_monitor = w->monitor != NULL;

	if (mon_env == NULL || mon_env[0] == '\0') {
		w->monitor = NULL;
		w->monitor_rect.left = 0;
		w->monitor_rect.top = 0;
		w->monitor_rect.right = 1280;
		w->monitor_rect.bottom = 720;
		w->monitor_device[0] = 0;
		if (log_result) {
			COMP_INFO(w->base.base.c,
			          "display output not selected: XRT_COMPOSITOR_MONITOR is empty; choose it in control center (Display)");
		}
		return MSWIN_PICK_NOT_SELECTED;
	}

	struct mswin_monitor_pick pick;
	U_ZERO(&pick);
	pick.requested_index = -1;

	wchar_t chosen_device[64];
	U_ZERO(chosen_device);

	enum mswin_pick_status status = MSWIN_PICK_NOT_FOUND;
	if (strncmp(mon_env, "HWRX_OUTPUT|", 12) == 0) {
		wchar_t adapter_id[256];
		wchar_t monitor_id[256];
		wchar_t device_name[64];
		U_ZERO(adapter_id);
		U_ZERO(monitor_id);
		U_ZERO(device_name);
		if (mswin_parse_output_choice(mon_env, adapter_id, ARRAY_SIZE(adapter_id), monitor_id,
		                              ARRAY_SIZE(monitor_id), device_name, ARRAY_SIZE(device_name))) {
			LUID luid = {0};
			wchar_t qdc_view[64] = {0};
			wchar_t qdc_monitor[256] = {0};
			wchar_t qdc_adapter[256] = {0};
			if (mswin_query_selected_output_path(adapter_id, monitor_id, device_name, &luid,
			                                     qdc_view, ARRAY_SIZE(qdc_view), qdc_monitor,
			                                     ARRAY_SIZE(qdc_monitor), qdc_adapter,
			                                     ARRAY_SIZE(qdc_adapter))) {
				wcsncpy_s(chosen_device, ARRAY_SIZE(chosen_device), qdc_view, _TRUNCATE);
				pick.requested_device = chosen_device;
				status = MSWIN_PICK_OK;
				if (log_result) {
					COMP_INFO(w->base.base.c,
					          "display output validated by QueryDisplayConfig: source adapter LUID=0x%08lX:%08lX "
					          "view=%ls target=%ls adapter=%ls",
					          (unsigned long)luid.HighPart, (unsigned long)luid.LowPart, qdc_view,
					          qdc_monitor, qdc_adapter);
				}
			}
		}
	} else {
		char *end = NULL;
		long idx = strtol(mon_env, &end, 10);
		if (end != NULL && *end == '\0' && idx >= 0) {
			pick.requested_index = (int)idx;
		} else {
			pick.requested_name = mon_env;
		}
		status = MSWIN_PICK_OK;
	}

	if (status == MSWIN_PICK_OK) {
		EnumDisplayMonitors(NULL, NULL, mswin_monitor_enum_proc, (LPARAM)&pick);
		if (pick.best == NULL || !pick.matched) {
			status = MSWIN_PICK_NOT_FOUND;
		}
	}

	if (status == MSWIN_PICK_OK) {
		w->monitor = pick.best;
		w->monitor_rect = pick.best_rect;
		MONITORINFOEXW chosen;
		U_ZERO(&chosen);
		chosen.cbSize = sizeof(chosen);
		if (GetMonitorInfoW(pick.best, (MONITORINFO *)&chosen)) {
			wcsncpy_s(w->monitor_device, _countof(w->monitor_device), chosen.szDevice, _TRUNCATE);
		} else {
			w->monitor_device[0] = 0;
		}
		if (log_result) {
			COMP_INFO(w->base.base.c, "compositor monitor: %ls %ldx%ld at (%ld,%ld)", w->monitor_device,
			          (long)(w->monitor_rect.right - w->monitor_rect.left),
			          (long)(w->monitor_rect.bottom - w->monitor_rect.top), (long)w->monitor_rect.left,
			          (long)w->monitor_rect.top);
		}
		/* 普通桌面显示器（不是华为眼镜、也不是 3200x1600 眼镜分辨率）默认强制
		 * 普通窗口输出：不置顶、不独占全屏、带任务栏和 Alt+Tab 项，也不改桌面
		 * 刷新率/不强抢前台。开发者选项打开 allow_non_huawei_output 时，允许
		 * 非华为显示器也按正常 VR 输出方式输出。 */
		if (mon_env != NULL && strncmp(mon_env, "HWRX_OUTPUT|", 12) == 0 &&
		    !allow_non_huawei &&
		    !mswin_output_is_huawei_glass(mon_env, w->monitor_device, &w->monitor_rect)) {
			w->desktop_output = true;
			w->want_windowed = true;
			w->want_exclusive = false;
			w->want_taskbar = true;
			w->want_refresh_hz = 0;
		}
		return MSWIN_PICK_OK;
	}

	w->monitor = NULL;
	w->monitor_rect.left = 0;
	w->monitor_rect.top = 0;
	w->monitor_rect.right = 1280;
	w->monitor_rect.bottom = 720;
	w->monitor_device[0] = 0;
	if (log_result || had_monitor) {
		COMP_INFO(w->base.base.c,
		          "selected display output unavailable (%s); not falling back to another display; reconnect it or choose again in control center",
		          mon_env);
	}
	return status;
}

/*!
 * 保存切换前的显示器模式，退出或重新选屏时按原值精确恢复。
 */
static bool
comp_window_mswin_save_mode(struct comp_window_mswin *w)
{
	if (w->monitor_device[0] == 0) {
		return false;
	}
	DEVMODEW dm;
	U_ZERO(&dm);
	dm.dmSize = sizeof(dm);
	if (!EnumDisplaySettingsW(w->monitor_device, ENUM_CURRENT_SETTINGS, &dm)) {
		return false;
	}
	w->saved_mode = dm;
	w->have_saved_mode = true;
	return true;
}

static int
comp_window_mswin_current_hz(struct comp_window_mswin *w)
{
	if (w->monitor_device[0] == 0) {
		return 0;
	}
	DEVMODEW dm;
	U_ZERO(&dm);
	dm.dmSize = sizeof(dm);
	if (!EnumDisplaySettingsW(w->monitor_device, ENUM_CURRENT_SETTINGS, &dm)) {
		return 0;
	}
	return (int)dm.dmDisplayFrequency;
}

/*!
 * 把当前显示器真实刷新率同步到合成器帧间隔，保证 xrWaitFrame / 合成节拍
 * 与眼镜面板一致（自动档也按 Windows 当前模式走）。
 */
static void
comp_window_mswin_sync_refresh(struct comp_window_mswin *w)
{
	int hz = comp_window_mswin_current_hz(w);
	if (hz <= 0) {
		hz = w->want_refresh_hz > 0 ? w->want_refresh_hz : 90;
	}
	w->active_refresh_hz = hz;
	uint64_t interval_ns = 1000000000ull / (uint64_t)hz;
	struct comp_compositor *c = w->base.base.c;
	if (c == NULL) {
		return;
	}
	c->frame_interval_ns = interval_ns;
	c->settings.nominal_frame_interval_ns = interval_ns;
	if (c->xdev != NULL && c->xdev->hmd != NULL) {
		c->xdev->hmd->screens[0].nominal_frame_interval_ns = interval_ns;
	}
	compositor_update_refresh_rate_info(c);
	COMP_INFO(c, "HWRX refresh: monitor=%ls requested=%dHz(0=auto) effective=%dHz interval=%.3fms",
	          w->monitor_device, w->want_refresh_hz, hz, (double)interval_ns / 1000000.0);
}

/*!
 * 扩展（窗口）模式不切全屏分辨率，但刷新率设置仍要作用到眼镜显示器上。
 */
static void
comp_window_mswin_apply_refresh_only(struct comp_window_mswin *w)
{
	if (w->monitor_device[0] == 0 || w->want_refresh_hz <= 0) {
		return;
	}
	int cur_hz = comp_window_mswin_current_hz(w);
	if (cur_hz == w->want_refresh_hz) {
		return;
	}
	comp_window_mswin_save_mode(w);
	DEVMODEW dm;
	U_ZERO(&dm);
	dm.dmSize = sizeof(dm);
	if (!EnumDisplaySettingsW(w->monitor_device, ENUM_CURRENT_SETTINGS, &dm)) {
		return;
	}
	dm.dmDisplayFrequency = (DWORD)w->want_refresh_hz;
	dm.dmFields = DM_PELSHEIGHT | DM_PELSWIDTH | DM_DISPLAYFREQUENCY;
	LONG res = ChangeDisplaySettingsExW(w->monitor_device, &dm, NULL, 0, NULL);
	if (res == DISP_CHANGE_SUCCESSFUL) {
		w->display_mode_changed = true;
		COMP_INFO(w->base.base.c, "HWRX refresh: monitor %ls switched %d -> %d Hz",
		          w->monitor_device, cur_hz, w->want_refresh_hz);
	} else {
		COMP_INFO(w->base.base.c,
		          "HWRX refresh: monitor %ls switch to %d Hz failed (code %ld), keeping %d Hz",
		          w->monitor_device, w->want_refresh_hz, (long)res, cur_hz);
	}
}

/*!
 * Try to switch the monitor to an exclusive fullscreen mode.
 */
static bool
comp_window_mswin_enter_exclusive(struct comp_window_mswin *w)
{
	if (w->monitor == NULL) {
		return false;
	}

	MONITORINFOEXW mi;
	U_ZERO(&mi);
	mi.cbSize = sizeof(mi);
	if (!GetMonitorInfoW(w->monitor, (MONITORINFO *)&mi)) {
		return false;
	}

	DEVMODEW cur;
	U_ZERO(&cur);
	cur.dmSize = sizeof(cur);
	if (!EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &cur)) {
		return false;
	}
	w->saved_mode = cur;
	w->have_saved_mode = true;

	DEVMODEW dm = cur;
	dm.dmPelsWidth = (DWORD)(w->monitor_rect.right - w->monitor_rect.left);
	dm.dmPelsHeight = (DWORD)(w->monitor_rect.bottom - w->monitor_rect.top);
	dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
	if (w->want_refresh_hz > 0) {
		dm.dmDisplayFrequency = (DWORD)w->want_refresh_hz;
		dm.dmFields |= DM_DISPLAYFREQUENCY;
	}

	LONG res = ChangeDisplaySettingsExW(mi.szDevice, &dm, NULL, CDS_FULLSCREEN, NULL);
	if (res != DISP_CHANGE_SUCCESSFUL && w->want_refresh_hz > 0) {
		COMP_INFO(w->base.base.c,
		          "HWRX refresh: %d Hz not accepted with fullscreen mode (code %ld), keeping %lu Hz",
		          w->want_refresh_hz, (long)res, (unsigned long)cur.dmDisplayFrequency);
		/* 刷新率组合不被接受时退回只切分辨率，保持原有可用行为。 */
		dm = cur;
		dm.dmPelsWidth = (DWORD)(w->monitor_rect.right - w->monitor_rect.left);
		dm.dmPelsHeight = (DWORD)(w->monitor_rect.bottom - w->monitor_rect.top);
		dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
		res = ChangeDisplaySettingsExW(mi.szDevice, &dm, NULL, CDS_FULLSCREEN, NULL);
	}
	if (res != DISP_CHANGE_SUCCESSFUL) {
		COMP_INFO(w->base.base.c, "exclusive fullscreen failed (code %ld), using borderless", (long)res);
		return false;
	}

	w->display_mode_changed = true;
	COMP_INFO(w->base.base.c, "exclusive fullscreen engaged on %ls (%ldx%ld @ %lu Hz)", mi.szDevice,
	          (long)dm.dmPelsWidth, (long)dm.dmPelsHeight, (unsigned long)dm.dmDisplayFrequency);
	return true;
}

/*!
 * Restore the display mode changed on entry, if any.
 */
static void
comp_window_mswin_leave_exclusive(struct comp_window_mswin *w)
{
	if (!w->display_mode_changed || w->monitor_device[0] == 0) {
		return;
	}

	LONG res = DISP_CHANGE_BADMODE;
	if (w->have_saved_mode) {
		DEVMODEW restore = w->saved_mode;
		restore.dmFields = DM_PELSHEIGHT | DM_PELSWIDTH | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
		res = ChangeDisplaySettingsExW(w->monitor_device, &restore, NULL, 0, NULL);
		if (res != DISP_CHANGE_SUCCESSFUL) {
			res = ChangeDisplaySettingsExW(w->monitor_device, NULL, NULL, 0, NULL);
		}
	} else {
		res = ChangeDisplaySettingsExW(w->monitor_device, NULL, NULL, 0, NULL);
	}

	w->display_mode_changed = false;
	w->have_saved_mode = false;
	COMP_INFO(w->base.base.c, "exclusive fullscreen released on %ls (restore result %ld)", w->monitor_device,
	          (long)res);
}

/*!
 * Borderless fullscreen: strip the frame and cover the monitor exactly.
 */
static void
comp_window_mswin_fullscreen(struct comp_window_mswin *w)
{
	if (w->window == NULL) {
		return;
	}

	SetWindowLongW(w->window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
	SetWindowPos(w->window, HWND_TOP, w->monitor_rect.left, w->monitor_rect.top,
	             w->monitor_rect.right - w->monitor_rect.left, w->monitor_rect.bottom - w->monitor_rect.top,
	             SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

static VkResult
comp_window_mswin_create_surface(struct comp_window_mswin *w, VkSurfaceKHR *out_surface)
{
	struct vk_bundle *vk = get_vk(w);
	VkResult ret;

	VkWin32SurfaceCreateInfoKHR surface_info = {
	    .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
	    .hinstance = w->instance,
	    .hwnd = w->window,
	};

#ifdef VK_EXT_full_screen_exclusive
	// VK_EXT_full_screen_exclusive: VkWin32SurfaceCreateInfoKHR.pNext must stay NULL (current spec),
	// so the surface is created plain and the FSE structs are chained on the swapchain create info.
	// Record the monitor here for VkSurfaceFullScreenExclusiveWin32InfoEXT.
	w->base.fse_hmonitor = NULL;
	const bool want_fse = w->want_exclusive && !w->want_windowed && vk->has_EXT_full_screen_exclusive;
	if (want_fse) {
		w->base.fse_hmonitor = (void *)(w->monitor != NULL ? w->monitor
		                                                   : MonitorFromWindow(w->window, MONITOR_DEFAULTTOPRIMARY));
		COMP_INFO(w->base.base.c, "HWRX-FSE VK_EXT_full_screen_exclusive available, will request on swapchain (hmonitor=%p)",
		          w->base.fse_hmonitor);
	} else if (!vk->has_EXT_full_screen_exclusive) {
		COMP_INFO(w->base.base.c, "HWRX-FSE VK_EXT_full_screen_exclusive not available, using borderless");
	}
#endif

	VkSurfaceKHR surface = VK_NULL_HANDLE;
	ret = vk->vkCreateWin32SurfaceKHR( //
	    vk->instance,                  //
	    &surface_info,                 //
	    NULL,                          //
	    &surface);                     //
	if (ret != VK_SUCCESS) {
		COMP_ERROR(w->base.base.c, "vkCreateWin32SurfaceKHR: %s", vk_str_result(ret));
		return ret;
	}

	VK_NAME_SURFACE(vk, surface, "comp_window_mswin surface");
	*out_surface = surface;

	return VK_SUCCESS;
}

static bool
comp_window_mswin_init_swapchain(struct comp_target *ct, uint32_t width, uint32_t height)
{
	struct comp_window_mswin *cwm = (struct comp_window_mswin *)ct;
	VkResult ret;

	ret = comp_window_mswin_create_surface(cwm, &cwm->base.surface.handle);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(ct->c, "Failed to create surface '%s'!", vk_str_result(ret));
		return false;
	}

	//! @todo

	return true;
}


static void
comp_window_mswin_flush(struct comp_target *ct)
{
	//! @todo
}

/*!
 * Optional foreground guard (kept for debugging, OFF by default).
 *
 * It was added while the 30 Hz drop was blamed on background-window
 * throttling. The real cause turned out to be the NVIDIA driver setting
 * "Background Application Max Frame Rate = 30". Taking the foreground also
 * steals keyboard focus from whatever the user is typing in, so it is now
 * disabled unless HWRX_KEEP_FOREGROUND=1 is set explicitly.
 *
 * Mode: HWRX_KEEP_FOREGROUND = "1"/"on"/"always" force foreground every
 * check; anything else or unset = off. "auto"/"session" = only while an
 * OpenXR client is committing frames.
 */
static int
hwrx_keep_fg_mode(void)
{
	const char *e = getenv("HWRX_KEEP_FOREGROUND");
	if (e == NULL || e[0] == '\0' || e[0] == '0') {
		return 0;
	}
	if (strcmp(e, "auto") == 0 || strcmp(e, "session") == 0) {
		return 1;
	}
	return 2;
}

static void
hwrx_fg_guard(HWND hWnd)
{
	if (hWnd == NULL) {
		return;
	}
	HWND fg = GetForegroundWindow();
	if (fg == hWnd) {
		return;
	}
	DWORD cur = GetCurrentThreadId();
	DWORD fg_tid = GetWindowThreadProcessId(fg, NULL);
	BOOL attached = FALSE;
	if (fg_tid != 0 && fg_tid != cur) {
		attached = AttachThreadInput(cur, fg_tid, TRUE);
	}
	BringWindowToTop(hWnd);
	BOOL ok = SetForegroundWindow(hWnd);
	if (!ok) {
		// Classic unlock: a synthetic Alt tap lets this thread set foreground.
		keybd_event(VK_MENU, 0, 0, 0);
		keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
		ok = SetForegroundWindow(hWnd);
	}
	if (attached) {
		AttachThreadInput(cur, fg_tid, FALSE);
	}
	(void)ok;
}

/*!
 * 在显示器热插拔或桌面布局变化后，把已有的全屏（或窗口化）输出窗口移动/缩放到新选中的显示器。
 * 移动同一个 HWND 可保持 Vulkan surface 与交换链存活，无需重建窗口。
 */
static void
comp_window_mswin_reposition(struct comp_window_mswin *w)
{
	if (w->window == NULL || w->monitor == NULL) {
		return;
	}
	if (w->display_mode_changed) {
		comp_window_mswin_leave_exclusive(w);
	}
	const bool fullscreen = !w->want_windowed;
	const LONG mon_w = w->monitor_rect.right - w->monitor_rect.left;
	const LONG mon_h = w->monitor_rect.bottom - w->monitor_rect.top;
	const LONG cx = fullscreen ? mon_w : mon_w / 2;
	const LONG cy = fullscreen ? mon_h : mon_h / 2;
	const int x = (int)(w->monitor_rect.left + (fullscreen ? 0 : mon_w / 4));
	const int y = (int)(w->monitor_rect.top + (fullscreen ? 0 : mon_h / 4));
	const DWORD style = fullscreen ? (WS_POPUP | WS_VISIBLE) : WS_OVERLAPPEDWINDOW;
	const DWORD exstyle = w->want_taskbar ? 0 : WS_EX_TOOLWINDOW;
	SetWindowLongW(w->window, GWL_STYLE, (LONG)style);
	SetWindowLongW(w->window, GWL_EXSTYLE, (LONG)exstyle);
	SetWindowPos(w->window, fullscreen ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, (int)cx, (int)cy,
	             SWP_FRAMECHANGED | SWP_SHOWWINDOW);
	if (fullscreen) {
		SetWindowPos(w->window, HWND_TOPMOST, x, y, (int)cx, (int)cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
	}
	if (w->want_exclusive && fullscreen) {
		comp_window_mswin_enter_exclusive(w);
	} else if (w->want_refresh_hz > 0) {
		comp_window_mswin_apply_refresh_only(w);
	}
	comp_window_mswin_sync_refresh(w);
	COMP_INFO(w->base.base.c, "display change: output window retargeted to %ls %ldx%ld at (%d,%d) fullscreen=%d",
	          w->monitor_device, (long)cx, (long)cy, x, y, (int)fullscreen);
}

static void
comp_window_mswin_window_loop(struct comp_window_mswin *cwm)
{
	struct comp_target *ct = &cwm->base.base;

	// Borderless fullscreen by default during bring-up, a plain window
	// when XRT_COMPOSITOR_WINDOWED=1 is set (the "extended" output mode).
	const bool fullscreen = !cwm->want_windowed;

	const LONG mon_w = cwm->monitor_rect.right - cwm->monitor_rect.left;
	const LONG mon_h = cwm->monitor_rect.bottom - cwm->monitor_rect.top;
	// Extended mode: a real, half size window in the middle of the panel.
	// The swapchain keeps the full panel resolution (DWM scales it down),
	// but the desktop around the window stays visible and usable, which is
	// the whole point of that mode.
	const LONG init_w = fullscreen ? mon_w : mon_w / 2;
	const LONG init_h = fullscreen ? mon_h : mon_h / 2;
	// Always place on the chosen monitor. In windowed mode this is a normal
	// bordered window sitting on that monitor instead of the main display.
	const int init_x = (int)(cwm->monitor_rect.left + (fullscreen ? 0 : mon_w / 4));
	const int init_y = (int)(cwm->monitor_rect.top + (fullscreen ? 0 : mon_h / 4));
	const DWORD style = fullscreen ? (WS_POPUP | WS_VISIBLE) : WS_OVERLAPPEDWINDOW;

	COMP_INFO(ct->c, "Creating window, fullscreen=%d, %ldx%ld at (%d,%d)", (int)fullscreen, (long)init_w,
	          (long)init_h, init_x, init_y);
	// Topmost matters on Windows: a fullscreen window that other windows can
	// cover is composed by DWM at a reduced rate, which shows up as present
	// blocking for several vblanks. Keeping it topmost lets the flip reach the
	// display directly.
	//
	// Tool window by default: the output window is the glasses picture, not
	// something the user clicks, so it must not add a second taskbar entry
	// (or an Alt+Tab slot) next to the control centre. compositor.window_taskbar
	// (HWRX_WINDOW_TASKBAR=1) brings the taskbar entry back for developer use.
	DWORD exstyle = fullscreen ? WS_EX_TOPMOST : 0;
	if (!cwm->want_taskbar) {
		exstyle |= WS_EX_TOOLWINDOW;
	}
	COMP_INFO(ct->c, "HWRX output window taskbar entry=%d (exstyle=0x%lx)", (int)cwm->want_taskbar,
	          (unsigned long)exstyle);
	cwm->window = CreateWindowExW(exstyle, szWindowClass, L"Monado", style, init_x, init_y, init_w, init_h, NULL, NULL,
	                              cwm->instance, NULL);
	if (cwm->window == NULL) {
		COMP_ERROR_GETLASTERROR(ct->c, "Failed to create window: %s", "Failed to create window");
		// parent thread will be notified (by caller) that we have exited.
		return;
	}

	COMP_INFO(ct->c, "Setting window properties and showing window");
	SetPropW(cwm->window, szWindowData, cwm);
	SetWindowLongPtr(cwm->window, GWLP_USERDATA, (LONG_PTR)(cwm));
	ShowWindow(cwm->window, SW_SHOW);
	UpdateWindow(cwm->window);

	if (fullscreen) {
		// Pin it to the monitor after the fact, some drivers nudge the
		// initial position around.
		SetWindowPos(cwm->window, HWND_TOPMOST, init_x, init_y, init_w, init_h,
		             SWP_NOACTIVATE | SWP_SHOWWINDOW);
	}

	COMP_INFO(ct->c, "Unblocking parent thread");
	// Unblock the parent thread now that we're successfully running.
	{
		os_thread_helper_lock(&cwm->oth);
		cwm->thread_started = true;
		os_thread_helper_signal_locked(&cwm->oth);
		os_thread_helper_unlock(&cwm->oth);
	}
	COMP_INFO(ct->c, "Starting the Windows window message loop");

	const int fg_mode = cwm->desktop_output ? 0 : hwrx_keep_fg_mode();
	COMP_INFO(ct->c, "HWRX-FG keep-foreground mode=%d (0=off 1=session-only 2=always)", fg_mode);
	ULONGLONG last_fg_check = 0;
	ULONGLONG last_fg_log = 0;
	ULONGLONG last_monitor_check = GetTickCount64();
	bool output_loss_handled = false;

	while (os_thread_helper_is_running(&cwm->oth)) {
		/* 阻塞等待消息到达（或最多 100 ms 用于周期检查），避免在 PeekMessageW 上空转并占满一个 CPU 核心。 */
		MsgWaitForMultipleObjectsEx(0, NULL, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
		// force handling messages.
		MSG msg;
		while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
#ifdef ALLOW_CLOSING_WINDOW
			/// @todo We need to bubble this up to multi-compositor
			/// and the state tracker (as "instance lost")
			if (msg.message == WM_QUIT) {
				COMP_INFO(cwm->base.base.c, "Got WM_QUIT message");
				return;
			}
			if (msg.message == WM_DESTROY) {
				COMP_INFO(cwm->base.base.c, "Got WM_DESTROY message");
				return;
			}
			if (cwm->should_exit) {
				COMP_INFO(cwm->base.base.c, "Got 'should_exit' flag.");
				return;
			}
#endif
		}
		ULONGLONG now = GetTickCount64();
		/* 热插拔/显示布局看门狗：只跟随用户选定的显示输出。
		 * WM_DISPLAYCHANGE 是快速路径；1 秒轮询用于兜底那些不会为每次 PnP 事件广播该消息的驱动。
		 * 选定的输出暂时消失时不改用其他显示器，恢复后再自动定位回去。 */
		if (cwm->display_dirty || now - last_monitor_check >= 1000) {
			cwm->display_dirty = false;
			last_monitor_check = now;
			HMONITOR old_monitor = cwm->monitor;
			RECT old_rect = cwm->monitor_rect;
			WCHAR old_device[64];
			wcsncpy_s(old_device, _countof(old_device), cwm->monitor_device, _TRUNCATE);
			(void)comp_window_mswin_pick_monitor(cwm, false);
			if (cwm->monitor != NULL) {
				output_loss_handled = false;
				bool changed = old_monitor == NULL || _wcsicmp(old_device, cwm->monitor_device) != 0 ||
				               old_rect.left != cwm->monitor_rect.left || old_rect.top != cwm->monitor_rect.top ||
				               old_rect.right != cwm->monitor_rect.right ||
				               old_rect.bottom != cwm->monitor_rect.bottom;
				if (changed) {
					COMP_INFO(ct->c, "display change: monitor %ls %ldx%ld at (%ld,%ld) -> %ls %ldx%ld at (%ld,%ld)",
					          old_device, (long)(old_rect.right - old_rect.left),
					          (long)(old_rect.bottom - old_rect.top), (long)old_rect.left, (long)old_rect.top,
					          cwm->monitor_device, (long)(cwm->monitor_rect.right - cwm->monitor_rect.left),
					          (long)(cwm->monitor_rect.bottom - cwm->monitor_rect.top),
					          (long)cwm->monitor_rect.left, (long)cwm->monitor_rect.top);
					comp_window_mswin_reposition(cwm);
				}
			} else if (!output_loss_handled) {
				/* 已选显示器被拔掉/消失后，不能把旧的置顶全屏窗口留在桌面坐标系里：
				 * Windows 重新布局桌面后它会盖住主屏且 Alt+Tab 切不走。先隐藏并取消
				 * 置顶，但运行时继续工作、等待显示器重新连接或用户主动停止，避免
				 * 插口松动导致整场游戏被强行重启。恢复后由上面 monitor != NULL 分支
				 * 重新定位并显示同一个输出窗口。 */
				COMP_INFO(ct->c, "selected display output disappeared; hiding output window, keeping runtime alive and waiting for reconnect or user stop");
				ShowWindow(cwm->window, SW_HIDE);
				SetWindowPos(cwm->window, HWND_NOTOPMOST, 0, 0, 0, 0,
				             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_HIDEWINDOW);
				output_loss_handled = true;
			}
		}
		if (fg_mode != 0) {
			if (now - last_fg_check >= 400) {
				last_fg_check = now;
				bool want = (fg_mode == 2) || hwrx_ctrl_main_app_visible();
				if (want && GetForegroundWindow() != cwm->window) {
					hwrx_fg_guard(cwm->window);
					if (GetForegroundWindow() == cwm->window && now - last_fg_log >= 5000) {
						last_fg_log = now;
						COMP_INFO(ct->c, "HWRX-FG took foreground (mode=%d client_active=%d)",
						          fg_mode, (int)hwrx_ctrl_main_app_visible());
					}
				}
			}
		}
	}
	if (cwm->window != NULL) {
		// Got shut down by app code, not by a window message, so we still need to clean up our window.
		if (0 == DestroyWindow(cwm->window)) {
			COMP_ERROR_GETLASTERROR(ct->c, "DestroyWindow failed: %s", "DestroyWindow failed");
		}
		cwm->window = NULL;
	}
}

static void
comp_window_mswin_mark_exited(struct comp_window_mswin *cwm)
{
	// Unblock the parent thread to advise of our exit
	os_thread_helper_lock(&cwm->oth);
	cwm->thread_exited = true;
	os_thread_helper_signal_locked(&cwm->oth);
	os_thread_helper_unlock(&cwm->oth);
}

static void
comp_window_mswin_thread(struct comp_window_mswin *cwm)
{
	struct comp_target *ct = &cwm->base.base;

	WNDCLASSEXW wcex;
	U_ZERO(&wcex);
	wcex.cbSize = sizeof(WNDCLASSEXW);
	wcex.style = CS_HREDRAW | CS_VREDRAW;

	wcex.lpfnWndProc = WndProc;
	wcex.cbClsExtra = 0;
	wcex.cbWndExtra = 0;
	wcex.hInstance = cwm->instance;
	wcex.lpszClassName = szWindowClass;
	wcex.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
//! @todo icon
#if 0
	wcex.hIcon          = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_SAMPLEGUI));
	wcex.lpszMenuName   = MAKEINTRESOURCEW(IDC_SAMPLEGUI);
	wcex.hIconSm        = LoadIcon(wcex.hInstance, MAKEINTRESOURCE(IDI_SMALL));
#endif
	COMP_INFO(ct->c, "Registering window class");
	if (0 == RegisterClassExW(&wcex)) {
		COMP_ERROR_GETLASTERROR(ct->c, "Failed to register window class: %s",
		                        "Failed to register window class");
		comp_window_mswin_mark_exited(cwm);
		return;
	}

	comp_window_mswin_window_loop(cwm);

	COMP_INFO(ct->c, "Unregistering window class");
	if (0 == UnregisterClassW(szWindowClass, NULL)) {
		COMP_ERROR_GETLASTERROR(ct->c, "Failed to unregister window class: %s",
		                        "Failed to unregister window class");
	}

	comp_window_mswin_mark_exited(cwm);
}

static void *
comp_window_mswin_thread_func(void *ptr)
{

	struct comp_window_mswin *cwm = (struct comp_window_mswin *)ptr;
	os_thread_name_self("Compositor Window Message Thread");

	comp_window_mswin_thread(cwm);
	os_thread_helper_signal_stop(&cwm->oth);
	COMP_INFO(cwm->base.base.c, "Windows window message thread now exiting.");
	return NULL;
}

static bool
comp_window_mswin_init(struct comp_target *ct)
{
	struct comp_window_mswin *cwm = (struct comp_window_mswin *)ct;
	// Ask for physical pixel monitor rectangles so the chosen rect matches
	// the panel resolution. Prefer the per monitor v2 context, fall back to
	// the legacy system wide call.
	if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
		SetProcessDPIAware();
	}
	cwm->instance = GetModuleHandle(NULL);

	// Pull the panel size from the device, falling back to 1280x720.
	uint32_t w = 1280;
	uint32_t h = 720;
	if (ct->c != NULL && ct->c->xdev != NULL && ct->c->xdev->hmd != NULL) {
		const int pw = ct->c->xdev->hmd->screens[0].w_pixels;
		const int ph = ct->c->xdev->hmd->screens[0].h_pixels;
		if (pw > 0 && ph > 0) {
			w = (uint32_t)pw;
			h = (uint32_t)ph;
		}
	}
	ct->width = w;
	ct->height = h;
	COMP_INFO(ct->c, "panel size from device: %ux%u", w, h);

	enum mswin_pick_status pick_status = comp_window_mswin_pick_monitor(cwm, true);
	if (pick_status == MSWIN_PICK_NOT_SELECTED) {
		COMP_ERROR(ct->c,
		           "No display output selected; choose and save one in control center (Display page); auto selection is disabled");
		return false;
	}
	if (pick_status != MSWIN_PICK_OK) {
		COMP_ERROR(ct->c,
		           "Selected display output is unavailable; choose it again in control center (Display page); no fallback");
		return false;
	}
	comp_window_mswin_save_mode(cwm);

	if (cwm->want_exclusive) {
		comp_window_mswin_enter_exclusive(cwm);
	} else {
		comp_window_mswin_apply_refresh_only(cwm);
	}
	comp_window_mswin_sync_refresh(cwm);

	if (os_thread_helper_start(&cwm->oth, comp_window_mswin_thread_func, cwm) != 0) {
		COMP_ERROR(ct->c, "Failed to start Windows window message thread");
		return false;
	}

	// Wait for thread to start, create window, etc.
	os_thread_helper_lock(&cwm->oth);
	while (!cwm->thread_started && !cwm->thread_exited) {
		os_thread_helper_wait_locked(&cwm->oth);
	}
	bool ret = cwm->thread_started && !cwm->thread_exited;
	os_thread_helper_unlock(&cwm->oth);
	return ret;
}

XRT_MAYBE_UNUSED static void
comp_window_mswin_configure(struct comp_window_mswin *w, int32_t width, int32_t height)
{
	if (w->base.base.c->settings.fullscreen && !w->fullscreen_requested) {
		COMP_DEBUG(w->base.base.c, "Setting full screen");
		comp_window_mswin_fullscreen(w);
		w->fullscreen_requested = true;
	}
}

#ifdef ALLOW_CLOSING_WINDOW
/// @todo This is somehow triggering crashes in the multi-compositor, which is trying to run without things it needs,
/// even though it didn't do this when we called the parent impl instead of inlining it.
static bool
comp_window_mswin_configure_check_ready(struct comp_target *ct)
{
	struct comp_window_mswin *cwm = (struct comp_window_mswin *)ct;
	return os_thread_helper_is_running(&cwm->oth) && cwm->base.swapchain.handle != VK_NULL_HANDLE;
}
#endif

struct comp_target *
comp_window_mswin_create(struct comp_compositor *c)
{
	struct comp_window_mswin *w = U_TYPED_CALLOC(struct comp_window_mswin);
	if (os_thread_helper_init(&w->oth) != 0) {
		COMP_ERROR(c, "Failed to init Windows window message thread");
		free(w);
		return NULL;
	}

	// The display timing code hasn't been tested on Windows and may be broken.
	comp_target_swapchain_init_and_set_fnptrs(&w->base, COMP_TARGET_FORCE_FAKE_DISPLAY_TIMING);

	w->base.base.name = "MS Windows";
	w->base.display = VK_NULL_HANDLE;
	w->base.base.destroy = comp_window_mswin_destroy;
	w->base.base.flush = comp_window_mswin_flush;
	w->base.base.init_pre_vulkan = comp_window_mswin_init;
	w->base.base.init_post_vulkan = comp_window_mswin_init_swapchain;
	w->base.base.set_title = comp_window_mswin_update_window_title;
#ifdef ALLOW_CLOSING_WINDOW
	w->base.base.check_ready = comp_window_mswin_configure_check_ready;
#endif
	w->base.base.c = c;

	return &w->base.base;
}


/*
 *
 * Factory
 *
 */

static const char *instance_extensions[] = {
    VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
};

static bool
detect(const struct comp_target_factory *ctf, struct comp_compositor *c)
{
	return false;
}

static bool
create_target(const struct comp_target_factory *ctf, struct comp_compositor *c, struct comp_target **out_ct)
{
	struct comp_target *ct = comp_window_mswin_create(c);
	if (ct == NULL) {
		return false;
	}

	*out_ct = ct;

	return true;
}

const struct comp_target_factory comp_target_factory_mswin = {
    .name = "Microsoft Windows(TM)",
    .identifier = "mswin",
    .requires_vulkan_for_create = false,
    .is_deferred = true,
    .required_instance_version = 0,
    .required_instance_extensions = instance_extensions,
    .required_instance_extension_count = ARRAY_SIZE(instance_extensions),
    .optional_device_extensions = NULL,
    .optional_device_extension_count = 0,
    .detect = detect,
    .create_target = create_target,
};
