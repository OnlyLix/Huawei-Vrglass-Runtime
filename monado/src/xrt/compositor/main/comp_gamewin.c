// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shrink the foreground game desktop window to 320x180 at the top-left.
 */
#include "comp_gamewin.h"

#include "main/comp_compositor.h"
#include "main/comp_desktop_preview.h"
#include "main/hwrx_settings.h"

#include "util/u_logging.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct comp_gamewin
{
	struct comp_compositor *c;
	bool enabled;
	bool restored_pending_state;
	bool shrunk;
	HWND target;
	DWORD target_pid;
	LONG_PTR style;
	LONG_PTR exstyle;
	RECT rect;
	WINDOWPLACEMENT wp;
	RECT actual_rect;
	bool have_actual_rect;
	int64_t last_repin_ns;
	int64_t last_poll_ns;
	int64_t session_last_ns;
};

// Set from the IPC server when a real (non-overlay) OpenXR client session exists.
static volatile LONG g_gamewin_active_pid = 0;

void
comp_gamewin_set_active_app_pid(int32_t pid)
{
	InterlockedExchange(&g_gamewin_active_pid, (LONG)(pid > 0 ? pid : 0));
}

static DWORD
gw_active_pid(void)
{
	return (DWORD)InterlockedCompareExchange(&g_gamewin_active_pid, 0, 0);
}

bool
comp_gamewin_has_active_app(void)
{
	return gw_active_pid() != 0;
}

static bool
gw_enabled_from_env(void)
{
	const char *s = getenv("HWRX_SHRINK_GAME");
	if (s == NULL || s[0] == '\0') {
		return true;
	}
	return !(s[0] == '0' || s[0] == 'f' || s[0] == 'F' || s[0] == 'n' || s[0] == 'N');
}

static void
gw_state_path(char *out, size_t n)
{
	const char *base = hwrx_settings_path();
	const char *slash = base ? strrchr(base, '\\') : NULL;
	if (slash == NULL) {
		slash = base ? strrchr(base, '/') : NULL;
	}
	if (slash != NULL) {
		size_t dlen = (size_t)(slash - base) + 1;
		if (dlen + 32 < n) {
			memcpy(out, base, dlen);
			snprintf(out + dlen, n - dlen, "hwrx.gamewin.state");
			return;
		}
	}
	snprintf(out, n, "hwrx.gamewin.state");
}

static void
gw_clear_state_file(void)
{
	char path[512];
	gw_state_path(path, sizeof(path));
	DeleteFileA(path);
}

static void
gw_save_state_file(struct comp_gamewin *g)
{
	if (!g->shrunk || g->target == NULL) {
		return;
	}
	char path[512];
	gw_state_path(path, sizeof(path));
	FILE *f = fopen(path, "w");
	if (f == NULL) {
		return;
	}
	fprintf(f, "hwnd=%llu\n", (unsigned long long)(uintptr_t)g->target);
	fprintf(f, "style=%lld\nexstyle=%lld\n", (long long)g->style, (long long)g->exstyle);
	fprintf(f, "left=%ld\ntop=%ld\nright=%ld\nbottom=%ld\n", g->rect.left, g->rect.top, g->rect.right,
	        g->rect.bottom);
	fprintf(f, "showcmd=%u\n", (unsigned)g->wp.showCmd);
	fclose(f);
}

static bool
gw_restore_from_values(HWND hwnd, LONG_PTR style, LONG_PTR exstyle, RECT rect, UINT showcmd)
{
	if (hwnd == NULL || !IsWindow(hwnd)) {
		return false;
	}
	SetWindowLongPtrW(hwnd, GWL_STYLE, style);
	SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exstyle);
	if (showcmd == SW_SHOWMAXIMIZED) {
		WINDOWPLACEMENT wp;
		memset(&wp, 0, sizeof(wp));
		wp.length = sizeof(wp);
		wp.showCmd = SW_SHOWMAXIMIZED;
		wp.rcNormalPosition = rect;
		// SetWindowPlacement restores geometry/state without activating or
		// raising the window, so restoring after Alt+Tab never steals focus.
		SetWindowPlacement(hwnd, &wp);
	} else {
		SetWindowPos(hwnd, NULL, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
		             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
	}
	return true;
}

static void
gw_restore(struct comp_gamewin *g, bool delete_file)
{
	if (g->shrunk && g->target != NULL) {
		if (IsWindow(g->target)) {
			gw_restore_from_values(g->target, g->style, g->exstyle, g->rect, g->wp.showCmd);
			if (g->c != NULL) {
				COMP_INFO(g->c, "gamewin: restored hwnd=%p to (%ld,%ld)-(%ld,%ld)", (void *)g->target,
				          g->rect.left, g->rect.top, g->rect.right, g->rect.bottom);
			}
		} else if (g->c != NULL) {
			COMP_INFO(g->c, "gamewin: target hwnd=%p gone, nothing to restore", (void *)g->target);
		}
	}
	g->shrunk = false;
	g->target = NULL;
	g->target_pid = 0;
	if (delete_file) {
		gw_clear_state_file();
	}
}

static bool
gw_class_excluded(const wchar_t *cls)
{
	if (cls == NULL) {
		return false;
	}
	static const wchar_t *const bad[] = {
	    L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"ConsoleWindowClass",
	    L"CASCADIA_HOSTING_WINDOW_CLASS", L"Windows.UI.Core.CoreWindow", L"ApplicationFrameWindow",
	    L"MultitaskingViewFrame", L"ForegroundStaging", L"Shell_InputSwitchTopLevelWindow", NULL,
	};
	for (int i = 0; bad[i] != NULL; i++) {
		if (wcscmp(cls, bad[i]) == 0) {
			return true;
		}
	}
	return false;
}

static bool
gw_process_excluded(HWND hwnd)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	if (pid == 0 || pid == GetCurrentProcessId()) {
		return true;
	}
	HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (h == NULL) {
		return false;
	}
	wchar_t path[MAX_PATH];
	DWORD n = (DWORD)ARRAYSIZE(path);
	bool bad = false;
	if (QueryFullProcessImageNameW(h, 0, path, &n)) {
		const wchar_t *base = wcsrchr(path, L'\\');
		base = base ? base + 1 : path;
		if (_wcsnicmp(base, L"hwrx-", 5) == 0 || _wcsnicmp(base, L"monado-service", 14) == 0 ||
		    _wcsnicmp(base, L"posehost", 8) == 0 || _wcsicmp(base, L"explorer.exe") == 0 ||
		    _wcsicmp(base, L"StartMenuExperienceHost.exe") == 0 || _wcsicmp(base, L"SearchHost.exe") == 0 ||
		    _wcsicmp(base, L"ShellExperienceHost.exe") == 0 || _wcsicmp(base, L"TextInputHost.exe") == 0 ||
		    _wcsicmp(base, L"ApplicationFrameHost.exe") == 0 || _wcsicmp(base, L"SystemSettings.exe") == 0 ||
		    _wcsicmp(base, L"LockApp.exe") == 0 || _wcsicmp(base, L"HwPCVRAssistant.exe") == 0) {
			bad = true;
		}
	}
	CloseHandle(h);
	return bad;
}

static bool
gw_eligible(HWND hwnd, void *preview_hwnd)
{
	if (hwnd == NULL || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd) || hwnd == preview_hwnd) {
		return false;
	}
	HWND root = GetAncestor(hwnd, GA_ROOT);
	if (root == NULL || root != hwnd) {
		hwnd = root;
	}
	if (hwnd == GetDesktopWindow() || hwnd == GetShellWindow()) {
		return false;
	}
	wchar_t cls[128] = {0};
	GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
	if (gw_class_excluded(cls)) {
		return false;
	}
	if (gw_process_excluded(hwnd)) {
		return false;
	}
	LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
	LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	if ((ex & WS_EX_TOOLWINDOW) != 0 || (style & WS_VISIBLE) == 0) {
		return false;
	}
	RECT rc;
	if (!GetWindowRect(hwnd, &rc)) {
		return false;
	}
	if (rc.right - rc.left < 160 || rc.bottom - rc.top < 120) {
		return false;
	}
	return true;
}

static void
gw_corner_for(HWND hwnd, int *sx, int *sy)
{
	RECT wa = {0, 0, 0, 0};
	HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
	MONITORINFO mi;
	memset(&mi, 0, sizeof(mi));
	mi.cbSize = sizeof(mi);
	if (mon != NULL && GetMonitorInfoW(mon, &mi)) {
		wa = mi.rcWork;
	} else if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
		wa.left = 0;
		wa.top = 0;
		wa.right = GetSystemMetrics(SM_CXSCREEN);
		wa.bottom = GetSystemMetrics(SM_CYSCREEN);
	}
	int x = (int)wa.right - 320;
	int y = (int)wa.top;
	if (x < (int)wa.left) {
		x = (int)wa.left;
	}
	if (y < (int)wa.top) {
		y = (int)wa.top;
	}
	*sx = x;
	*sy = y;
}

static bool
gw_shrink_window(struct comp_gamewin *g, HWND hwnd)
{
	if (!gw_eligible(hwnd, comp_desktop_preview_hwnd(g->c != NULL ? g->c->preview : NULL))) {
		return false;
	}
	DWORD active_pid = gw_active_pid();
	DWORD win_pid = 0;
	GetWindowThreadProcessId(hwnd, &win_pid);
	if (active_pid == 0 || win_pid == 0 || win_pid != active_pid) {
		// Never touch windows that don't belong to the active OpenXR app.
		return false;
	}
	WINDOWPLACEMENT wp;
	memset(&wp, 0, sizeof(wp));
	wp.length = sizeof(wp);
	if (!GetWindowPlacement(hwnd, &wp)) {
		return false;
	}
	if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_SHOWMINNOACTIVE) {
		return false;
	}
	g->target = hwnd;
	g->target_pid = win_pid;
	g->style = GetWindowLongPtrW(hwnd, GWL_STYLE);
	g->exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
	g->wp = wp;
	GetWindowRect(hwnd, &g->rect);
	int sx = 0;
	int sy = 0;
	gw_corner_for(hwnd, &sx, &sy);
	SetWindowPos(hwnd, NULL, sx, sy, 320, 180,
	             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
	RECT actual = {0};
	GetWindowRect(hwnd, &actual);
	if (actual.left != sx || actual.top != sy || actual.right - actual.left != 320 ||
	    actual.bottom - actual.top != 180) {
		// Some games re-center themselves while handling WM_SIZE; apply the
		// corner placement once more and let the tick keep it pinned.
		SetWindowPos(hwnd, NULL, sx, sy, 320, 180,
		             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
		GetWindowRect(hwnd, &actual);
	}
	g->actual_rect = actual;
	g->have_actual_rect = true;
	g->shrunk = true;
	gw_save_state_file(g);
	if (g->c != NULL) {
		COMP_INFO(g->c,
		          "gamewin: shrank hwnd=%p to 320x180 at top-right (%d,%d), actual (%ld,%ld)-(%ld,%ld), was "
		          "(%ld,%ld)-(%ld,%ld) showCmd=%u",
		          (void *)hwnd, sx, sy, actual.left, actual.top, actual.right, actual.bottom, g->rect.left,
		          g->rect.top, g->rect.right, g->rect.bottom, (unsigned)wp.showCmd);
	}
	return true;
}

static void
gw_restore_pending_file(struct comp_gamewin *g)
{
	char path[512];
	gw_state_path(path, sizeof(path));
	FILE *f = fopen(path, "r");
	if (f == NULL) {
		return;
	}
	unsigned long long hwnd_v = 0;
	long long style = 0, ex = 0;
	long left = 0, top = 0, right = 0, bottom = 0;
	unsigned showcmd = 0;
	char line[256];
	while (fgets(line, sizeof(line), f) != NULL) {
		if (sscanf(line, "hwnd=%llu", &hwnd_v) == 1) continue;
		if (sscanf(line, "style=%lld", &style) == 1) continue;
		if (sscanf(line, "exstyle=%lld", &ex) == 1) continue;
		if (sscanf(line, "left=%ld", &left) == 1) continue;
		if (sscanf(line, "top=%ld", &top) == 1) continue;
		if (sscanf(line, "right=%ld", &right) == 1) continue;
		if (sscanf(line, "bottom=%ld", &bottom) == 1) continue;
		if (sscanf(line, "showcmd=%u", &showcmd) == 1) continue;
	}
	fclose(f);
	HWND hwnd = (HWND)(uintptr_t)hwnd_v;
	if (hwnd != NULL && IsWindow(hwnd)) {
		RECT rc = {left, top, right, bottom};
		if (gw_restore_from_values(hwnd, (LONG_PTR)style, (LONG_PTR)ex, rc, showcmd)) {
			if (g->c != NULL) {
				COMP_INFO(g->c, "gamewin: restored residual shrunk window hwnd=%p from previous run", (void *)hwnd);
			}
		}
	}
	gw_clear_state_file();
	g->restored_pending_state = true;
}

struct comp_gamewin *
comp_gamewin_create(struct comp_compositor *c)
{
	struct comp_gamewin *g = U_TYPED_CALLOC(struct comp_gamewin);
	g->c = c;
	g->enabled = gw_enabled_from_env();
	gw_restore_pending_file(g);
	return g;
}

void
comp_gamewin_restore(struct comp_gamewin *g)
{
	if (g == NULL) {
		return;
	}
	gw_restore(g, true);
}

void
comp_gamewin_destroy(struct comp_gamewin **ptr)
{
	if (ptr == NULL || *ptr == NULL) {
		return;
	}
	struct comp_gamewin *g = *ptr;
	gw_restore(g, true);
	free(g);
	*ptr = NULL;
}

bool
comp_gamewin_is_shrunk(struct comp_gamewin *g)
{
	return g != NULL && g->shrunk;
}

void
comp_gamewin_tick(struct comp_gamewin *g, bool session_active, int64_t now_ns)
{
	if (g == NULL) {
		return;
	}
	if (session_active) {
		g->session_last_ns = now_ns;
	}
	if (!g->enabled) {
		gw_restore(g, true);
		return;
	}
	if (!session_active) {
		gw_restore(g, true);
		return;
	}
	DWORD active_pid = gw_active_pid();
	if (active_pid == 0 || (g->shrunk && g->target_pid != active_pid)) {
		// No real OpenXR app (idle/overlay-only), or the app changed: restore.
		gw_restore(g, true);
		if (active_pid == 0) {
			return;
		}
	}
	if (now_ns - g->last_poll_ns < 500 * 1000 * 1000LL) {
		if (g->shrunk && g->target != NULL && !IsWindow(g->target)) {
			gw_restore(g, true);
		}
		return;
	}
	g->last_poll_ns = now_ns;
	HWND fg = GetForegroundWindow();
	HWND root = fg ? GetAncestor(fg, GA_ROOT) : NULL;
	if (root != NULL) {
		fg = root;
	}
	if (g->shrunk) {
		if (g->target == NULL || !IsWindow(g->target)) {
			gw_restore(g, true);
		} else {
			// Keep the game shrunk for the whole VR session even after the user
			// Alt+Tabs to another app. Restoring here used to re-maximize and
			// activate the game, making it steal focus back from other apps.
			// Also keep the miniature pinned to the top-right corner in case the
			// game re-centers itself while handling WM_SIZE.
			if (!IsIconic(g->target) && IsWindowVisible(g->target) &&
			    (now_ns - g->last_repin_ns >= 1000000000LL)) {
				int sx = 0, sy = 0;
				gw_corner_for(g->target, &sx, &sy);
				RECT cur = {0};
				if (GetWindowRect(g->target, &cur)) {
					bool at_corner = cur.left == sx && cur.top == sy && cur.right - cur.left == 320 &&
					                 cur.bottom - cur.top == 180;
					if (!at_corner) {
						g->last_repin_ns = now_ns;
						SetWindowPos(g->target, NULL, sx, sy, 320, 180,
						             SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
						RECT after = {0};
						if (GetWindowRect(g->target, &after) &&
						    (!g->have_actual_rect || memcmp(&after, &g->actual_rect, sizeof(RECT)) != 0)) {
							g->actual_rect = after;
							g->have_actual_rect = true;
							if (g->c != NULL) {
								COMP_INFO(g->c,
								          "gamewin: re-pinned hwnd=%p to top-right (%d,%d), actual "
								          "(%ld,%ld)-(%ld,%ld)",
								          (void *)g->target, sx, sy, after.left, after.top, after.right,
								          after.bottom);
							}
						}
					}
				}
			}
			return;
		}
	}
	if (fg != NULL) {
		gw_shrink_window(g, fg);
	}
}