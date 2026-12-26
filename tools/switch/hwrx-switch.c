/*
 * hwrx-switch.c - a single "OpenXR" button that lives on top of the official
 * HwPCVR Assistant window, without touching a single byte of the assistant.
 *
 * The official UI is a native 2 MB exe with no symbols, so nothing here patches
 * it. Instead we create a frameless, top-most, same-colour strip and keep it
 * glued to the top-right corner of the assistant's client area. It follows
 * move / resize / minimise / restore / close and scales with the window.
 *
 * Clicking the button performs the handover:
 *   1. stop HwPCVRAssistant + the whole SteamVR stack,
 *   2. wait for the glasses panel to come back to Windows,
 *   3. start our own runtime (posehost + monado-service + desktop mode).
 * If the panel never comes back, the assistant is restarted so the user is
 * never left with a black headset and no way back.
 *
 * Build: see build.cmd. No CRT beyond the static one, no third party libs.
 *
 * Usage:
 *   hwrx-switch.exe [--target NAME] [--color RRGGBB] [--no-handover]
 *                   [--debug] [--w-pct N] [--h-pct N]
 */

#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shellapi.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <tlhelp32.h>

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

/* ------------------------------------------------------------------ config */

static wchar_t g_target_exe[64] = L"HwPCVRAssistant.exe";
static COLORREF g_bg = RGB(0x22, 0x26, 0x2E);
static COLORREF g_fg = RGB(0xEC, 0xEF, 0xF4);
static int g_w_pct = 13;   /* button width  = client width  * pct / 100 */
static int g_h_pct = 5;    /* button height = client height * pct / 100 */
static int g_no_handover = 0;
static int g_debug = 0;
static int g_official_only = 0; /* --official: only guarantee one assistant */
static int g_mode_to = 0;       /* --to-runtime(1)/--to-official(2)/--cleanup-runtime(3)/--overlay-only(4) */
static int g_top_inset = -1;   /* -1 = auto: skip the caption if the window
                                * uses an extended frame (client starts at the
                                * window top, buttons drawn over the client) */
static int g_right_inset = 0;  /* push the strip left of the caption buttons */
static int g_sidebar = 0;      /* --anchor sidebar: sit inside the assistant's
                                * own nav column, under the last item */
static int g_bx = 16;          /* sidebar geometry, device independent px */
static int g_by = 407;
static int g_bw = 193;
static int g_bh = 34;
static COLORREF g_hot_bg = RGB(0x14, 0x1A, 0x2E);
static int g_launch_mode = 0;  /* --launch: start the assistant, wait until its
                                * page is fully laid out, then show the button */
static int g_stable_ms = 800;  /* how long the window rect must hold still */
static int g_gate_open = 0;    /* button may be shown once this flips */

static wchar_t g_assistant_exe[512] =
	L"D:\\Program Files (x86)\\HwPCVR Assistant\\HwPCVRAssistant.exe";
static wchar_t g_assistant_dir[512] = L"D:\\Program Files (x86)\\HwPCVR Assistant";
static const wchar_t *k_assistant_installed = L"D:\\Program Files (x86)\\HwPCVR Assistant\\HwPCVRAssistant.exe";
/* One-time elevation, reused forever: a scheduled task with "highest
 * privileges" is started with schtasks, which asks for nothing. The marker is
 * written by make-assistant-task.ps1 when the task really exists. */
#define k_assistant_task L"HwrxAssistantLaunch"
static const wchar_t *k_assistant_task_marker =
	L"D:\\huawei\\suite\\tools\\assistant-task.enabled";
static int g_assistant_override = 0;
static int g_show_paths = 0;
static int g_sync_openxr = 0;   /* --sync-openxr: only make ActiveRuntime ours */
static int g_restore_runtime = 0; /* --restore-runtime: restore pre-session ActiveRuntime */
static int g_keep_panel = 0;    /* --keep-panel: caller closes its own panel */

/* Where this exe lives, and the folder it belongs to. Everything else is
 * derived from here, so the same binary works from the dev tree
 * (runtime root\tools\switch) and from a copied package (X:\anywhere\tools)
 * without a single absolute path baked in. */
static wchar_t g_self_dir[512];
static wchar_t g_root[512];
static wchar_t g_runtime_ps1[600];
static wchar_t g_reset_ps1[600];

static void logline(const char *fmt, ...);
static DWORD run_runtime_script(DWORD timeout_ms);
static DWORD reset_display(DWORD timeout_ms);
static int sync_active_runtime(const wchar_t *mode);
static int proc_alive(const wchar_t *exe);
static void stop_our_runtime(void);

static int
file_exists(const wchar_t *p)
{
	return p != NULL && p[0] != 0 && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static void
dirname_of(wchar_t *p)
{
	wchar_t *s = wcsrchr(p, L'\\');
	if (s != NULL && s > p + 2) *s = 0;   /* keep the "D:" drive part */
}

/* Try one relative path under our own folder and every ancestor of it, so a
 * moved or copied folder still finds its scripts. */
static int
pick_upwards(const wchar_t *rel, wchar_t *out, int cap)
{
	wchar_t a[512];
	wcscpy_s(a, _countof(a), g_self_dir);
	for (int depth = 0; depth < 5 && wcslen(a) > 3; depth++) {
		swprintf_s(out, (size_t)cap, L"%ls\\%ls", a, rel);
		if (file_exists(out)) return 1;
		dirname_of(a);
	}
	out[0] = 0;
	return 0;
}

/* The real root is the ancestor that carries the build tree. Walking up beats
 * guessing from the leaf name: this exe lives one level deeper than the old
 * assumption, and a wrong root silently sent the OpenXR target file into
 * tools\switch\ where the elevated helper never looks. */
static int
probe_root(wchar_t *out, size_t cap)
{
	wchar_t a[600];
	wcscpy_s(a, _countof(a), g_self_dir);
	size_t len = wcslen(a);
	while (len > 3 && a[len - 1] == L'\\') {
		a[--len] = 0;
	}
	for (int i = 0; i < 4; i++) {
		wchar_t probe[700];
		/* Dev build tree keeps build\openxr_monado-dev.json; an installed copy
		 * carries runtime\openxr_hwrx.json (or at least the runtime binaries). */
		swprintf_s(probe, _countof(probe), L"%ls\\build\\openxr_monado-dev.json", a);
		if (GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES) {
			wcscpy_s(out, cap, a);
			return 1;
		}
		swprintf_s(probe, _countof(probe), L"%ls\\runtime\\openxr_hwrx.json", a);
		if (GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES) {
			wcscpy_s(out, cap, a);
			return 1;
		}
		swprintf_s(probe, _countof(probe), L"%ls\\runtime\\monado-service.exe", a);
		if (GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES) {
			wcscpy_s(out, cap, a);
			return 1;
		}
		wchar_t before[600];
		wcscpy_s(before, _countof(before), a);
		dirname_of(a);
		if (wcscmp(before, a) == 0 || wcslen(a) < 4) break;
	}
	return 0;
}

static void
resolve_layout(void)
{
	GetModuleFileNameW(NULL, g_self_dir, _countof(g_self_dir));
	dirname_of(g_self_dir);

	wchar_t env[512];
	DWORD n = GetEnvironmentVariableW(L"HWRX_ROOT", env, _countof(env));
	if (n > 0 && n < _countof(env)) {
		wcscpy_s(g_root, _countof(g_root), env);
	} else if (probe_root(g_root, _countof(g_root))) {
		/* Found by the build tree itself: works for <root>\tools,
		 * <root>\tools\switch and any copied package alike. */
	} else {
		/* We normally live in <root>\tools: then root is one level up. g_self_dir
		 * arrives with a trailing separator, so drop it first - otherwise the
		 * "leaf" is empty and the root stays <root>\tools\switch (that bug put
		 * openxr.target one folder too deep and the registry swap never ran). */
		wcscpy_s(g_root, _countof(g_root), g_self_dir);
		size_t len = wcslen(g_root);
		while (len > 3 && g_root[len - 1] == L'\\') {
			g_root[--len] = 0;
		}
		const wchar_t *leaf = wcsrchr(g_root, L'\\');
		leaf = (leaf != NULL) ? leaf + 1 : g_root;
		if (_wcsicmp(leaf, L"tools") == 0 || _wcsicmp(leaf, L"bin") == 0) dirname_of(g_root);
	}

	if (!pick_upwards(L"tools\\panel\\run_runtime.ps1", g_runtime_ps1, 600) &&
	    !pick_upwards(L"run_runtime.ps1", g_runtime_ps1, 600) &&
	    !pick_upwards(L"start.ps1", g_runtime_ps1, 600)) {
		g_runtime_ps1[0] = 0;
	}
	if (!pick_upwards(L"hwrx-display-reset.ps1", g_reset_ps1, 600) &&
	    !pick_upwards(L"tools\\hwrx-display-reset.ps1", g_reset_ps1, 600)) {
		g_reset_ps1[0] = 0;
	}
	logline("layout: exe=%ls runtime=%ls reset=%ls", g_self_dir, g_runtime_ps1, g_reset_ps1);
}


/* ------------------------------------------------------------------ state  */

static HWND g_target = NULL;
static HWND g_overlay = NULL;
static HFONT g_font = NULL;
static HBRUSH g_br_bg = NULL;
static HBRUSH g_br_hot = NULL;
static HBRUSH g_br_busy = NULL;
static int g_hot = 0;
static int g_busy = 0;
static int g_hover_tracked = 0;
static wchar_t g_label[64] = L"OpenXR";
static HWINEVENTHOOK g_hook = NULL;
static UINT_PTR g_timer = 0;
static HANDLE g_single = NULL;

/* -------------------------------------------------------------- utilities  */

static void
logline(const char *fmt, ...)
{
	/* Always next to the exe, never in whatever directory we happened to be
	 * launched from: the panel and the shortcut both start us with a different
	 * working directory, and a log that moves around is useless. */
	static char path[MAX_PATH];
	if (path[0] == 0) {
		GetModuleFileNameA(NULL, path, MAX_PATH);
		char *slash = strrchr(path, '\\');
		if (slash != NULL) {
			slash[1] = 0;
			strcat_s(path, MAX_PATH, "hwrx-switch.log");
		} else {
			strcpy_s(path, MAX_PATH, "hwrx-switch.log");
		}
	}

	FILE *f = NULL;
	if (fopen_s(&f, path, "a") != 0 || f == NULL) return;
	SYSTEMTIME st;
	GetLocalTime(&st);
	fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fprintf(f, "\n");
	fclose(f);
}

static void
set_label(const wchar_t *s)
{
	wcsncpy_s(g_label, _countof(g_label), s, _TRUNCATE);
	if (g_overlay != NULL) InvalidateRect(g_overlay, NULL, TRUE);
}

static BOOL
proc_name_of(HWND h, wchar_t *out, int cch)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(h, &pid);
	if (pid == 0) return FALSE;
	HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (hp == NULL) return FALSE;
	wchar_t path[1024];
	DWORD n = (DWORD)_countof(path);
	BOOL ok = QueryFullProcessImageNameW(hp, 0, path, &n);
	CloseHandle(hp);
	if (!ok) return FALSE;
	const wchar_t *base = wcsrchr(path, L'\\');
	base = (base != NULL) ? base + 1 : path;
	wcsncpy_s(out, cch, base, _TRUNCATE);
	return TRUE;
}

struct find_ctx
{
	HWND best;
	LONG best_area;
};

static BOOL CALLBACK
find_proc(HWND h, LPARAM lp)
{
	struct find_ctx *c = (struct find_ctx *)lp;
	if (!IsWindowVisible(h)) return TRUE;
	if (GetWindow(h, GW_OWNER) != NULL) return TRUE;
	wchar_t name[128];
	if (!proc_name_of(h, name, (int)_countof(name))) return TRUE;
	if (_wcsicmp(name, g_target_exe) != 0) return TRUE;
	RECT rc;
	if (!GetClientRect(h, &rc)) return TRUE;
	LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
	if (area > c->best_area) {
		c->best_area = area;
		c->best = h;
	}
	return TRUE;
}

static HWND
locate_target(void)
{
	struct find_ctx c = {NULL, 0};
	EnumWindows(find_proc, (LPARAM)&c);
	return c.best;
}

static int
count_monitors(void)
{
	return GetSystemMetrics(SM_CMONITORS);
}

static void
kill_by_name(const wchar_t *exe)
{
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return;
	PROCESSENTRY32W pe;
	ZeroMemory(&pe, sizeof(pe));
	pe.dwSize = sizeof(pe);
	if (Process32FirstW(snap, &pe)) {
		do {
			if (_wcsicmp(pe.szExeFile, exe) != 0) continue;
			HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
			if (hp == NULL) continue;
			TerminateProcess(hp, 0);
			CloseHandle(hp);
			logline("killed %ls pid=%lu", exe, (unsigned long)pe.th32ProcessID);
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
}

/* The single-instance rule has to be true at the moment the other side starts,
 * not merely "we asked it to stop a second ago". taskkill returns as soon as the
 * request is accepted, and a process still unwinding keeps the vendor's
 * assistant mutex alive - starting the assistant into that window makes it exit
 * after 0.7 s and the page never appears. So the hand-over waits for the actual
 * evidence, with the 5 s ceiling the control centre uses everywhere. */
static int
wait_mutex_free(const wchar_t *name, DWORD timeout_ms)
{
	DWORD t0 = GetTickCount();
	for (;;) {
		HANDLE h = OpenMutexW(SYNCHRONIZE, FALSE, name);
		if (h == NULL) {
			logline("mutex %ls is free after %lu ms", name, (unsigned long)(GetTickCount() - t0));
			return 1;
		}
		CloseHandle(h);
		if (GetTickCount() - t0 >= timeout_ms) {
			logline("mutex %ls still owned after %lu ms, giving up waiting", name,
				(unsigned long)timeout_ms);
			return 0;
		}
		Sleep(50);
	}
}

/* Defined further down, used by the launcher path above it. */
static DWORD run_blocking(const wchar_t *exe, const wchar_t *args, DWORD timeout_ms);

static int
assistant_process_count(void)
{
	int n = 0;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return 0;
	PROCESSENTRY32W pe;
	ZeroMemory(&pe, sizeof(pe));
	pe.dwSize = sizeof(pe);
	if (Process32FirstW(snap, &pe)) {
		do {
			if (_wcsicmp(pe.szExeFile, g_target_exe) == 0) n++;
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
	return n;
}

static void
wait_process_gone(const wchar_t *exe, DWORD timeout_ms)
{
	DWORD t0 = GetTickCount();
	for (;;) {
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		int alive = 0;
		if (snap != INVALID_HANDLE_VALUE) {
			PROCESSENTRY32W pe;
			ZeroMemory(&pe, sizeof(pe));
			pe.dwSize = sizeof(pe);
			if (Process32FirstW(snap, &pe)) {
				do {
					if (_wcsicmp(pe.szExeFile, exe) == 0) { alive = 1; break; }
				} while (Process32NextW(snap, &pe));
			}
			CloseHandle(snap);
		}
		if (!alive) {
			logline("%ls gone after %lu ms", exe, (unsigned long)(GetTickCount() - t0));
			return;
		}
		if (GetTickCount() - t0 >= timeout_ms) {
			logline("%ls still alive after %lu ms", exe, (unsigned long)timeout_ms);
			return;
		}
		Sleep(50);
	}
}

/* A helper that lost its assistant page used to keep the single-instance mutex
 * for good: every later click on the launcher then exited silently with
 * "overlay already running" and the button never came back. Two guards: the
 * owner lets go when its page has been gone for a while, and a newcomer clears
 * such a corpse instead of giving up. */

static DWORD g_self_pid;
static int g_other_overlay_visible;

static BOOL CALLBACK
find_overlay_cb(HWND h, LPARAM lp)
{
	(void)lp;
	DWORD pid = 0;
	GetWindowThreadProcessId(h, &pid);
	if (pid == g_self_pid) return TRUE;
	wchar_t cls[64];
	if (GetClassNameW(h, cls, _countof(cls)) == 0) return TRUE;
	if (wcscmp(cls, L"HwrxSwitchOverlay") != 0) return TRUE;
	if (!IsWindowVisible(h)) return TRUE;
	g_other_overlay_visible = 1;
	return FALSE;
}

static int
overlay_visible_elsewhere(void)
{
	g_self_pid = GetCurrentProcessId();
	g_other_overlay_visible = 0;
	EnumWindows(find_overlay_cb, 0);
	return g_other_overlay_visible;
}

static void
kill_other_switches(void)
{
	DWORD self = GetCurrentProcessId();
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return;
	PROCESSENTRY32W pe;
	ZeroMemory(&pe, sizeof(pe));
	pe.dwSize = sizeof(pe);
	if (Process32FirstW(snap, &pe)) {
		do {
			if (_wcsicmp(pe.szExeFile, L"hwrx-switch.exe") != 0) continue;
			if (pe.th32ProcessID == self) continue;
			HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
			if (hp == NULL) continue;
			TerminateProcess(hp, 0);
			CloseHandle(hp);
			logline("cleared stale helper pid=%lu", (unsigned long)pe.th32ProcessID);
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
}

static void
start_detached(const wchar_t *exe, const wchar_t *args, const wchar_t *workdir,
               DWORD *out_pid){
	wchar_t cmd[2048];
	if (args != NULL && args[0] != 0) {
		_snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" %s", exe, args);
	} else {
		_snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\"", exe);
	}
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_SHOWNORMAL;
	ZeroMemory(&pi, sizeof(pi));
	if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, workdir, &si, &pi)) {
		logline("CreateProcess failed for %ls (err %lu)", exe, GetLastError());
		if (out_pid != NULL) *out_pid = 0;
		return;
	}
	logline("started %ls pid=%lu", exe, (unsigned long)pi.dwProcessId);
	if (out_pid != NULL) *out_pid = pi.dwProcessId;
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
}

/*
 * The official assistant must exist exactly once. A second copy starts another
 * HID/driver session, both try to own the panel, and the result is the classic
 * "one window lights up, the other shows black" bug. So: if it is already
 * running, bring its window forward instead of spawning a twin.
 *
 * Called with g_target_exe (HwPCVRAssistant.exe by default).
 */
static BOOL
ensure_single_assistant(void)
{
	HWND existing = locate_target();
	DWORD pids[4];
	int n = 0;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap != INVALID_HANDLE_VALUE) {
		PROCESSENTRY32W pe;
		ZeroMemory(&pe, sizeof(pe));
		pe.dwSize = sizeof(pe);
		if (Process32FirstW(snap, &pe)) {
			do {
				if (_wcsicmp(pe.szExeFile, g_target_exe) == 0 && n < 4) pids[n++] = pe.th32ProcessID;
			} while (Process32NextW(snap, &pe));
		}
		CloseHandle(snap);
	}

	if (n == 0) {
		if (!wait_mutex_free(L"HwPCVRAssistant.exe", 5000)) {
			/* Our runtime (posehost) still owns the assistant's single-instance
			 * mutex: starting the assistant now would only produce a window that
			 * dies in under a second. One owner at a time, by the control centre. */
			logline("ensure_single_assistant: assistant slot is held by our runtime, not starting");
			return FALSE;
		}
		DWORD pid = 0;
		/* Preferred path: a "highest privileges" scheduled task created once by
		 * make-assistant-task.ps1. schtasks /run raises no UAC prompt at all,
		 * which is what keeps the assistant page from being preceded by a
		 * consent dialog every single launch. */
		BOOL viaTask = FALSE;
		/* The old dev tree wrote a marker at a fixed D:\ path; packaged
		 * installs do not. Ask the task scheduler directly when the marker is
		 * absent so a normal user PC can still reuse an existing task. */
		if (GetFileAttributesW(k_assistant_task_marker) != INVALID_FILE_ATTRIBUTES ||
		    run_blocking(L"schtasks.exe", L"/Query /TN " k_assistant_task, 4000) == 0) {
			DWORD rc = run_blocking(L"schtasks.exe", L"/Run /TN " k_assistant_task, 8000);
			logline("ensure_single_assistant: schtasks /Run -> %lu", (unsigned long)rc);
			for (int i = 0; i < 40; i++) {
				Sleep(250);
				if (assistant_process_count() > 0) { viaTask = TRUE; break; }
			}
			if (!viaTask) logline("ensure_single_assistant: task did not bring anything up, falling back");
		}
		if (!viaTask) {
			start_detached(g_assistant_exe, NULL, g_assistant_dir, &pid);
			if (pid == 0) {
				/* The assistant's manifest requires elevation, so CreateProcess
				 * fails with ERROR_ELEVATION_REQUIRED (740) when we are not an
				 * administrator. Ask the shell to raise a UAC prompt instead. */
				HINSTANCE r = ShellExecuteW(NULL, L"runas", g_assistant_exe, NULL, g_assistant_dir, SW_SHOWNORMAL);
				logline("ensure_single_assistant: elevated launch -> %lld", (long long)(INT_PTR)r);
			}
		}
		/* The suite copy is only a file-level copy of the official install. If
		 * it refuses to come up (its own integrity file, a missing driver
		 * registration), fall back to the installed original so the glasses
		 * never end up with no assistant at all. */
		for (int i = 0; i < 20; i++) {
			Sleep(500);
			if (locate_target() != NULL) return TRUE;
		}
		if (_wcsicmp(g_assistant_exe, k_assistant_installed) != 0 &&
		    GetFileAttributesW(k_assistant_installed) != INVALID_FILE_ATTRIBUTES) {
			DWORD pid2 = 0;
			logline("suite copy did not come up, falling back to %ls", k_assistant_installed);
			start_detached(k_assistant_installed, NULL, L"D:\\Program Files (x86)\\HwPCVR Assistant", &pid2);
			if (pid2 == 0) {
				ShellExecuteW(NULL, L"runas", k_assistant_installed, NULL,
				              L"D:\\Program Files (x86)\\HwPCVR Assistant", SW_SHOWNORMAL);
			}
		}
		return TRUE;
	}

	/* Already running. More than one process means an earlier twin survived a
	 * failed handover: keep the first, drop the rest, then activate. */
	for (int i = 1; i < n; i++) {
		HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE, pids[i]);
		if (hp != NULL) {
			TerminateProcess(hp, 0);
			CloseHandle(hp);
			logline("ensure_single_assistant: dropped twin pid=%lu", (unsigned long)pids[i]);
		}
	}
	if (existing != NULL) {
		if (IsIconic(existing)) ShowWindow(existing, SW_RESTORE);
		SetForegroundWindow(existing);
		logline("ensure_single_assistant: activated existing %p", (void *)existing);
	}
	return TRUE;
}

/* -------------------------------------------------------------- the overlay */

static void
reposition(void)
{
	static RECT last = {0, 0, 0, 0};
	static int last_shown = 0;

	if (g_target == NULL || !IsWindow(g_target)) {
		if (g_overlay != NULL && last_shown) {
			ShowWindow(g_overlay, SW_HIDE);
			last_shown = 0;
		}
		return;
	}
	/* Nothing is drawn before the page has settled in --launch mode. */
	if (!g_gate_open) {
		if (last_shown) {
			ShowWindow(g_overlay, SW_HIDE);
			last_shown = 0;
		}
		return;
	}
	if (IsIconic(g_target) || !IsWindowVisible(g_target)) {
		if (last_shown) {
			ShowWindow(g_overlay, SW_HIDE);
			last_shown = 0;
		}
		return;
	}
	RECT rc;
	if (!GetClientRect(g_target, &rc)) return;
	POINT origin = {0, 0};
	if (!ClientToScreen(g_target, &origin)) return;

	int cw = rc.right - rc.left;
	int ch = rc.bottom - rc.top;

	RECT want;

	if (g_sidebar) {
		/* Native nav row: fixed size in device independent pixels so it keeps
		 * the assistant's own rhythm whatever the window is resized to. */
		UINT dpi = GetDpiForWindow(g_target);
		int x = MulDiv(g_bx, (int)dpi, 96);
		int y = MulDiv(g_by, (int)dpi, 96);
		int w = MulDiv(g_bw, (int)dpi, 96);
		int h = MulDiv(g_bh, (int)dpi, 96);
		if (cw < w + x + 8 || ch < h + y + 8) {
			if (last_shown) {
				ShowWindow(g_overlay, SW_HIDE);
				last_shown = 0;
			}
			return;
		}
		want.left = origin.x + x;
		want.top = origin.y + y;
		want.right = want.left + w;
		want.bottom = want.top + h;
	} else {
		if (cw < 120 || ch < 80) {
			if (last_shown) {
				ShowWindow(g_overlay, SW_HIDE);
				last_shown = 0;
			}
			return;
		}
		int w = cw * g_w_pct / 100;
		int h = ch * g_h_pct / 100;
		if (w < 104) w = 104;
		if (w > 260) w = 260;
		if (h < 26) h = 26;
		if (h > 46) h = 46;
		int margin = h / 3;

		/* Where the client area really starts. With an extended frame the client
		 * rect begins at the window top and the caption buttons are painted over
		 * it, so sitting at y = client top would bury the strip under them. */
		RECT wr;
		GetWindowRect(g_target, &wr);
		LONG caption_gap = origin.y - wr.top;
		int top_inset = g_top_inset;
		if (top_inset < 0) {
			if (caption_gap < 10) {
				UINT dpi = GetDpiForWindow(g_target);
				top_inset = MulDiv(32, (int)dpi, 96); /* caption button band */
			} else {
				top_inset = 0;
			}
		}

		want.left = origin.x + cw - w - margin - g_right_inset;
		want.top = origin.y + top_inset + margin / 2;
		want.right = want.left + w;
		want.bottom = want.top + h;
	}

	if (last_shown && EqualRect(&last, &want)) return;
	last = want;
	int ww = want.right - want.left;
	int wh = want.bottom - want.top;
	logline("place %ld,%ld %dx%d (client %dx%d at %ld,%ld)", want.left, want.top, ww, wh, cw, ch,
	        origin.x, origin.y);

	SetWindowPos(g_overlay, HWND_TOPMOST, want.left, want.top, ww, wh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
	last_shown = 1;

	/* Font follows the strip height so the text scales with the window. In
	 * sidebar mode it is locked to the assistant's own 15 px item label. */
	if (g_font != NULL) DeleteObject(g_font);
	int fh = g_sidebar ? -MulDiv(15, (int)GetDpiForWindow(g_target), 96)
	                   : -MulDiv(want.bottom - want.top, 42, 100);
	g_font = CreateFontW(fh, 0, 0, 0, g_sidebar ? FW_NORMAL : FW_SEMIBOLD, FALSE, FALSE, FALSE,
	                     DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
	                     CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
	                     g_sidebar ? L"Microsoft YaHei UI" : L"Segoe UI");

	/* A popup that is shown and resized from inside a timer handler does not
	 * always get its first WM_PAINT: the strip came up as an empty black bar
	 * (PrintWindow confirmed a blank surface) and only appeared after something
	 * else invalidated it. Paint it synchronously here, before we return. */
	RedrawWindow(g_overlay, NULL, NULL,
	             RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

/* A line icon in the assistant's own style: rounded headset outline with two
 * lenses, stroke scaled with size, drawn in the label colour. */
static void
draw_headset_icon(HDC dc, int x, int y, int s, COLORREF col)
{
	int stroke = s / 12;
	if (stroke < 1) stroke = 1;
	HPEN pen = CreatePen(PS_SOLID, stroke, col);
	HGDIOBJ op = SelectObject(dc, pen);
	HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
	RoundRect(dc, x, y + s / 5, x + s, y + s * 4 / 5, s / 3, s / 3);
	Ellipse(dc, x + s / 6, y + s * 2 / 5, x + s * 5 / 12, y + s * 3 / 5);
	Ellipse(dc, x + s * 7 / 12, y + s * 2 / 5, x + s * 5 / 6, y + s * 3 / 5);
	SelectObject(dc, ob);
	SelectObject(dc, op);
	DeleteObject(pen);
}

static void
paint(HWND h)
{
	PAINTSTRUCT ps;
	HDC dc = BeginPaint(h, &ps);
	RECT rc;
	GetClientRect(h, &rc);
	if (g_sidebar) {
		/* Same flat background as the nav column, no border: the row has to be
		 * indistinguishable from the ones the assistant draws itself. */
		HBRUSH bg = CreateSolidBrush(g_bg);
		FillRect(dc, &rc, bg);
		DeleteObject(bg);

		if (g_hot || g_busy) {
			HBRUSH hb = CreateSolidBrush(g_busy ? RGB(0x0C, 0x10, 0x1F) : g_hot_bg);
			HGDIOBJ ob = SelectObject(dc, hb);
			HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
			int r = rc.bottom / 8;
			if (r < 4) r = 4;
			RoundRect(dc, rc.left + 1, rc.top + 1, rc.right - 1, rc.bottom - 1, r * 2, r * 2);
			SelectObject(dc, ob);
			SelectObject(dc, op);
			DeleteObject(hb);
		}

		UINT dpi = GetDpiForWindow(g_target);
		int pad = MulDiv(14, (int)dpi, 96);
		int icon = MulDiv(18, (int)dpi, 96);
		int gap = MulDiv(10, (int)dpi, 96);
		int top = (rc.bottom - icon) / 2;
		draw_headset_icon(dc, pad, top, icon, g_fg);

		RECT tr = rc;
		tr.left = pad + icon + gap;
		tr.right -= MulDiv(6, (int)dpi, 96);
		SetBkMode(dc, TRANSPARENT);
		SetTextColor(dc, g_fg);
		HGDIOBJ of = SelectObject(dc, g_font);
		DrawTextW(dc, g_label, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
		SelectObject(dc, of);

		EndPaint(h, &ps);
		return;
	}

	HBRUSH b = g_busy ? g_br_busy : (g_hot ? g_br_hot : g_br_bg);
	HPEN pen = CreatePen(PS_SOLID, 1, g_debug ? RGB(0x60, 0x60, 0x60) : RGB(0x3A, 0x40, 0x4C));
	HGDIOBJ ob = SelectObject(dc, b);
	HGDIOBJ op = SelectObject(dc, pen);
	int r = rc.bottom / 4;
	if (r < 4) r = 4;
	RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, r * 2, r * 2);
	SelectObject(dc, ob);
	SelectObject(dc, op);
	DeleteObject(pen);

	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, g_busy ? RGB(0x9A, 0xA3, 0xB2) : g_fg);
	HGDIOBJ of = SelectObject(dc, g_font);
	DrawTextW(dc, g_label, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
	SelectObject(dc, of);

	EndPaint(h, &ps);
}

/* ---------------------------------------------------------------- handover */

/* Run a helper synchronously and hand back its exit code. Used for the panel
 * guard: the script is the only thing that knows whether the glasses are still
 * a healthy DisplayPort monitor, and it already tries to recover them. */
/* Helper binaries are always taken from the system directory, never through
 * PATH. A user (or an installer) leaving System32 out of PATH used to turn
 * every handover into "powershell.exe failed (err 2)" and a failed switch. */
static const wchar_t *
resolve_system_tool(const wchar_t *exe)
{
	static wchar_t buf[MAX_PATH];

	if (wcschr(exe, L'\\') || wcschr(exe, L'/')) {
		return exe;
	}

	wchar_t dir[MAX_PATH];
	UINT n = GetSystemDirectoryW(dir, MAX_PATH);
	if (n == 0 || n >= MAX_PATH) {
		return exe;
	}

	/* powershell.exe does not live in System32 itself but one level down. */
	static const wchar_t *const sub[] = {
	    L"",
	    L"\\WindowsPowerShell\\v1.0",
	};
	for (size_t i = 0; i < _countof(sub); i++) {
		_snwprintf_s(buf, _countof(buf), _TRUNCATE, L"%s%s\\%s", dir, sub[i], exe);
		if (GetFileAttributesW(buf) != INVALID_FILE_ATTRIBUTES) {
			return buf;
		}
	}
	return exe;
}

static DWORD
run_blocking(const wchar_t *exe, const wchar_t *args, DWORD timeout_ms)
{
	exe = resolve_system_tool(exe);

	wchar_t cmd[2048];
	_snwprintf_s(cmd, _countof(cmd), _TRUNCATE, L"\"%s\" %s", exe, args);

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	ZeroMemory(&pi, sizeof(pi));

	if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
		logline("run_blocking: %ls failed (err %lu)", exe, GetLastError());
		return 0xFFFFFFFFu;
	}

	DWORD code = 0xFFFFFFFFu;
	if (WaitForSingleObject(pi.hProcess, timeout_ms) == WAIT_OBJECT_0) {
		GetExitCodeProcess(pi.hProcess, &code);
	} else {
		logline("run_blocking: %ls timed out after %lu ms", exe, (unsigned long)timeout_ms);
		TerminateProcess(pi.hProcess, 0xFFFFFFFFu);
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return code;
}

static int
locate_panel_exe(wchar_t *out, int cap)
{
	wchar_t tmp[600];
	if (swprintf_s(tmp, _countof(tmp), L"%ls\\hwrx-panel.exe", g_self_dir),
	    file_exists(tmp)) { wcscpy_s(out, cap, tmp); return 1; }
	if (swprintf_s(tmp, _countof(tmp), L"%ls\\..\\panel\\hwrx-panel.exe", g_self_dir),
	    file_exists(tmp)) { wcscpy_s(out, cap, tmp); return 1; }
	if (swprintf_s(tmp, _countof(tmp), L"%ls\\panel\\hwrx-panel.exe", g_self_dir),
	    file_exists(tmp)) { wcscpy_s(out, cap, tmp); return 1; }
	if (swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\panel\\hwrx-panel.exe", g_root),
	    file_exists(tmp)) { wcscpy_s(out, cap, tmp); return 1; }
	if (swprintf_s(tmp, _countof(tmp), L"%ls\\tools\\hwrx-panel.exe", g_root),
	    file_exists(tmp)) { wcscpy_s(out, cap, tmp); return 1; }
	out[0] = 0;
	return 0;
}

static int
spawn_boot_panel(void)
{
	wchar_t panel[600];
	if (!locate_panel_exe(panel, _countof(panel))) {
		logline("boot panel: hwrx-panel.exe not found");
		return 0;
	}
	/* A stale panel would hold the single-instance mutex and make the new
	 * --boot process exit at once, so clear it before opening the startup UI. */
	run_blocking(L"taskkill.exe", L"/F /IM hwrx-panel.exe", 3000);
	wchar_t cmd[700];
	swprintf_s(cmd, _countof(cmd), L"\"%ls\" --boot", panel);
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	ZeroMemory(&pi, sizeof(pi));
	if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NEW_PROCESS_GROUP,
	                    NULL, g_self_dir, &si, &pi)) {
		logline("boot panel spawn failed err=%lu", GetLastError());
		return 0;
	}
	logline("boot panel spawned pid=%lu (%ls)", pi.dwProcessId, panel);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return 1;
}

static int
handover_to_runtime(void)
{
	/* The control centre window is now the startup orchestrator: it opens
	 * immediately, closes the assistant/SteamVR while showing "正在启动", then
	 * shows "启动成功", starts run_runtime.ps1 and reports glasses state. */
	logline("to-runtime: opening the control centre first (boot flow)");
	if (spawn_boot_panel()) {
		return 0;
	}
	logline("to-runtime: control centre missing, cannot run the boot flow");
	return 1;
}

/* The two PowerShell helpers we hand work to, always located from our own
 * folder. A missing script is reported instead of silently doing nothing. */
static DWORD
run_runtime_script(DWORD timeout_ms)
{
	if (g_runtime_ps1[0] == 0) {
		logline("no run_runtime.ps1 / start.ps1 found next to us");
		return 1;
	}
	wchar_t cmd[1024];
	swprintf_s(cmd, _countof(cmd),
	           L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%ls\"", g_runtime_ps1);
	return run_blocking(L"powershell.exe", cmd, timeout_ms);
}

static DWORD
reset_display(DWORD timeout_ms)
{
	if (g_reset_ps1[0] == 0) {
		logline("no hwrx-display-reset.ps1 found next to us");
		return 1;
	}
	wchar_t cmd[1024];
	swprintf_s(cmd, _countof(cmd),
	           L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%ls\" -Quiet", g_reset_ps1);
	return run_blocking(L"powershell.exe", cmd, timeout_ms);
}

/* ------------------------------------------------ which runtime is "active" */
/* A mode is not only "who owns the panel": it is also which runtime the Khronos
 * loader hands to the next game. Leaving that pointing at us while the assistant
 * owns the display makes a SteamVR title start vrserver behind our back, and the
 * other way round a title of ours finds SteamVR. HKLM needs elevation, so the
 * value is written by the elevated task HwrxSetOpenXR, which reads the small
 * target file below; the switch itself never raises a prompt. */
#define k_openxr_task L"HwrxSetOpenXR"
#define k_openxr_key L"SOFTWARE\\Khronos\\OpenXR\\1"

static int
proc_alive(const wchar_t *exe)
{
	int alive = 0;
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (snap == INVALID_HANDLE_VALUE) return 0;
	PROCESSENTRY32W pe;
	ZeroMemory(&pe, sizeof(pe));
	pe.dwSize = sizeof(pe);
	if (Process32FirstW(snap, &pe)) {
		do {
			if (_wcsicmp(pe.szExeFile, exe) == 0) { alive = 1; break; }
		} while (Process32NextW(snap, &pe));
	}
	CloseHandle(snap);
	return alive;
}

static void
read_active_runtime_view(DWORD wow64_flag, wchar_t *out, DWORD cap_chars)
{
	out[0] = 0;
	HKEY k = NULL;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, k_openxr_key, 0, KEY_QUERY_VALUE | wow64_flag, &k) != ERROR_SUCCESS ||
	    k == NULL) {
		return;
	}
	DWORD type = 0;
	DWORD bytes = cap_chars * (DWORD)sizeof(wchar_t);
	if (RegQueryValueExW(k, L"ActiveRuntime", NULL, &type, (LPBYTE)out, &bytes) == ERROR_SUCCESS &&
	    (type == REG_SZ || type == REG_EXPAND_SZ)) {
		out[cap_chars - 1] = 0;
	} else {
		out[0] = 0;
	}
	RegCloseKey(k);
}

static void
read_active_runtime(wchar_t *out, DWORD cap_bytes)
{
	read_active_runtime_view(KEY_WOW64_64KEY, out, cap_bytes / (DWORD)sizeof(wchar_t));
}

static void
read_active_runtime32(wchar_t *out, DWORD cap_bytes)
{
	read_active_runtime_view(KEY_WOW64_32KEY, out, cap_bytes / (DWORD)sizeof(wchar_t));
}

static int
is_elevated(void)
{
	HANDLE tok = NULL;
	if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return 0;
	TOKEN_ELEVATION te;
	DWORD n = 0;
	int yes = 0;
	if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &n) && te.TokenIsElevated) yes = 1;
	CloseHandle(tok);
	return yes;
}

/* Small UTF-8/ASCII text file -> wide string (trimmed). */
static int
read_text_w(const wchar_t *path, wchar_t *out, int cap)
{
	out[0] = 0;
	FILE *f = _wfopen(path, L"rb");
	if (f == NULL) return 0;
	char buf[1024];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = 0;
	for (size_t i = 0; i < n; i++) {
		if (buf[i] == '\r' || buf[i] == '\n') { buf[i] = 0; break; }
	}
	n = strlen(buf);
	while (n > 0 && (buf[n - 1] == ' ' || buf[n - 1] == '\t')) buf[--n] = 0;
	int wn = MultiByteToWideChar(CP_UTF8, 0, buf, -1, out, cap);
	if (wn <= 1) { out[0] = 0; return 0; }
	if (out[0] == 0xFEFF) memmove(out, out + 1, (size_t)wn * sizeof(wchar_t));
	return out[0] != 0;
}

/* First line of <root>\assistant_dir.txt (written by the installer). */
static int
read_assistant_file(wchar_t *out, int cap)
{
	wchar_t path[600];
	swprintf_s(path, _countof(path), L"%ls\\assistant_dir.txt", g_root);
	return read_text_w(path, out, cap);
}

static int
openxr_value_is_ours(const wchar_t *v)
{
	return v != NULL && v[0] != 0 &&
	       (wcsstr(v, L"openxr_hwrx") != NULL || wcsstr(v, L"openxr_monado-dev") != NULL);
}

/* Strict: does v name a manifest of THIS copy (not another HWvrglass-Runtime
 * folder on the same machine)? sync_active_runtime("runtime") uses this so a
 * stale value left by an old/removed copy is repaired instead of accepted. */
static int
openxr_value_is_this_copy(const wchar_t *v, int is32)
{
	if (v == NULL || v[0] == 0) return 0;
	wchar_t own[600];
	if (is32) {
		/* 32-bit view must point at the x86 manifest, never the x64 one. */
		swprintf_s(own, _countof(own), L"%ls\\runtime\\openxr_hwrx_x86.json", g_root);
		return _wcsicmp(v, own) == 0;
	}
	swprintf_s(own, _countof(own), L"%ls\\build\\openxr_monado-dev.json", g_root);
	if (_wcsicmp(v, own) == 0) return 1;
	swprintf_s(own, _countof(own), L"%ls\\runtime\\openxr_hwrx.json", g_root);
	if (_wcsicmp(v, own) == 0) return 1;
	return 0;
}

/* The manifest this tree provides: dev build tree keeps build\openxr_monado-dev.json,
 * an installed copy runtime\openxr_hwrx.json (created from the dll when missing). */
static int
runtime_manifest_path(wchar_t *out, size_t cap)
{
	swprintf_s(out, cap, L"%ls\\build\\openxr_monado-dev.json", g_root);
	if (file_exists(out)) return 1;
	swprintf_s(out, cap, L"%ls\\runtime\\openxr_hwrx.json", g_root);
	if (file_exists(out)) return 1;
	wchar_t dll[600];
	swprintf_s(dll, _countof(dll), L"%ls\\runtime\\openxr_monado.dll", g_root);
	if (!file_exists(dll)) { out[0] = 0; return 0; }
	FILE *f = _wfopen(out, L"wb");
	if (f == NULL) { out[0] = 0; return 0; }
	fputs("{\n    \"file_format_version\": \"1.0.0\",\n    \"runtime\": {\n"
	      "        \"name\": \"Huawei XR (Monado)\",\n        \"library_path\": \"", f);
	for (const wchar_t *p = dll; *p; p++) {
		if (*p == L'\\') fputs("\\\\", f);
		else if (*p == L'"') fputs("\\\"", f);
		else {
			char mb[8];
			int n = WideCharToMultiByte(CP_UTF8, 0, p, 1, mb, sizeof(mb), NULL, NULL);
			if (n > 0) fwrite(mb, 1, (size_t)n, f);
		}
	}
	fputs("\"\n    }\n}\n", f);
	fclose(f);
	logline("openxr: wrote manifest %ls", out);
	return 1;
}

/* What "steamvr" means on this machine: the value recorded before we took over
 * (active-runtime-backup.txt), else the steamvr install from env_paths.txt,
 * else empty (the value is removed). */
static void
steamvr_target(wchar_t *out, int cap)
{
	out[0] = 0;
	wchar_t p[600], v[600];
	swprintf_s(p, _countof(p), L"%ls\\active-runtime-backup.txt", g_root);
	if (read_text_w(p, v, _countof(v)) && v[0] && !openxr_value_is_ours(v)) {
		wcscpy_s(out, cap, v);
		return;
	}
	swprintf_s(p, _countof(p), L"%ls\\env_paths.txt", g_root);
	FILE *f = _wfopen(p, L"rb");
	if (f != NULL) {
		char line[1024];
		while (fgets(line, sizeof(line), f)) {
			if (strncmp(line, "steamvr=", 8) == 0) {
				char *s = line + 8;
				size_t e = strlen(s);
				while (e > 0 && (s[e - 1] == '\r' || s[e - 1] == '\n' || s[e - 1] == ' ')) s[--e] = 0;
				wchar_t dir[600], cand[700];
				if (MultiByteToWideChar(CP_UTF8, 0, s, -1, dir, _countof(dir)) > 1) {
					swprintf_s(cand, _countof(cand), L"%ls\\steamxr_win64.json", dir);
					if (file_exists(cand)) wcscpy_s(out, cap, cand);
				}
				break;
			}
		}
		fclose(f);
	}
	if (out[0] == 0) {
		/* dev tree fallback, used only when that file really exists */
		const wchar_t *dev = L"D:\\steam\\steamapps\\common\\SteamVR\\steamxr_win64.json";
		if (file_exists(dev)) wcscpy_s(out, cap, dev);
	}
}

static int
set_active_runtime_direct(const wchar_t *val)
{
	HKEY k;
	if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, k_openxr_key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL)
	    != ERROR_SUCCESS) return 0;
	LONG rc;
	if (val == NULL || val[0] == 0)
		rc = RegDeleteValueW(k, L"ActiveRuntime");
	else
		rc = RegSetValueExW(k, L"ActiveRuntime", 0, REG_SZ, (const BYTE *)val,
		                    (DWORD)((wcslen(val) + 1) * sizeof(wchar_t)));
	RegCloseKey(k);
	return rc == ERROR_SUCCESS;
}

/* The elevated task runs <root>\tools\apply-openxr.ps1 in an installed copy
 * (packaging\apply-openxr.ps1 in a source tree). We only execute it directly as
 * a fallback when this process is already elevated. */
static int
find_apply_script(wchar_t *out, size_t cap)
{
	swprintf_s(out, cap, L"%ls\\tools\\apply-openxr.ps1", g_root);
	if (file_exists(out)) return 1;
	swprintf_s(out, cap, L"%ls\\packaging\\apply-openxr.ps1", g_root);
	if (file_exists(out)) return 1;
	swprintf_s(out, cap, L"%ls\\apply-openxr.ps1", g_self_dir);
	if (file_exists(out)) return 1;
	out[0] = 0;
	return 0;
}

/* Modes:
 *   "runtime" - save the current 64/32 ActiveRuntime once (in the elevated
 *               script), then point both views at this copy's manifest. This
 *               is the "auto-takeover on open" step, modeled on ALVR-OpenXR.
 *   "restore" - put both views back from the session snapshot and delete it.
 *               No snapshot means no-op, so callers never steal a runtime that
 *               was set while we were not active.
 *   "steamvr" - restore the session when present, otherwise legacy SteamVR
 *               fallback (used by old scripts/compat paths).
 * The actual HKLM writes happen in the elevated task HwrxSetOpenXR; this
 * function only writes the small target file, triggers the task and verifies
 * BOTH 64-bit and 32-bit (WOW6432Node) views. */
static int
sync_active_runtime(const wchar_t *mode)
{
	int want_runtime = (wcscmp(mode, L"runtime") == 0);
	int want_restore = (wcscmp(mode, L"restore") == 0);
	int want_legacy = (wcscmp(mode, L"steamvr") == 0);
	if (!want_runtime && !want_restore && !want_legacy) {
		return 0;
	}

	wchar_t session[600];
	swprintf_s(session, _countof(session), L"%ls\\active-runtime-session.txt", g_root);
	if (want_restore && !file_exists(session)) {
		logline("openxr: restore: no active session backup, leaving ActiveRuntime untouched");
		return 1;
	}

	wchar_t target[600];
	target[0] = 0;
	if (want_runtime) {
		if (!runtime_manifest_path(target, _countof(target))) {
			logline("openxr: runtime manifest missing under %ls", g_root);
			return 0;
		}
	}

	wchar_t path[600];
	swprintf_s(path, _countof(path), L"%ls\\openxr.target", g_root);
	FILE *f = _wfopen(path, L"wb");
	if (f == NULL) {
		logline("openxr: cannot write %ls", path);
		return 0;
	}
	fputs(want_runtime ? "runtime" : (want_restore ? "restore" : "steamvr"), f);
	fclose(f);

	DWORD trc = run_blocking(L"schtasks.exe", L"/Run /TN " k_openxr_task, 4000);
	if (trc != 0) logline("openxr: schtasks /Run %s rc=%lu", k_openxr_task, (unsigned long)trc);

	wchar_t v64[600], v32[600];
	v64[0] = 0;
	v32[0] = 0;
	int ok = 0;
	for (int i = 0; i < 20; i++) {
		Sleep(250);
		read_active_runtime(v64, sizeof(v64));
		read_active_runtime32(v32, sizeof(v32));
		if (want_runtime) {
			ok = openxr_value_is_this_copy(v64, 0) && openxr_value_is_this_copy(v32, 1);
		} else if (want_restore) {
			ok = !file_exists(session) && !openxr_value_is_ours(v64) && !openxr_value_is_ours(v32);
		} else {
			ok = !openxr_value_is_ours(v64) && !openxr_value_is_ours(v32);
		}
		if (ok) break;
	}

	if (!ok && is_elevated()) {
		wchar_t apply[600];
		if (find_apply_script(apply, _countof(apply))) {
			wchar_t cmd[1200];
			swprintf_s(cmd, _countof(cmd),
			           L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File \"%ls\"", apply);
			DWORD arc = run_blocking(L"powershell.exe", cmd, 12000);
			logline("openxr: helper task did not apply it, direct apply-openxr.ps1 rc=%lu", (unsigned long)arc);
			for (int i = 0; i < 16; i++) {
				Sleep(200);
				read_active_runtime(v64, sizeof(v64));
				read_active_runtime32(v32, sizeof(v32));
				if (want_runtime) {
					ok = openxr_value_is_this_copy(v64, 0) && openxr_value_is_this_copy(v32, 1);
				} else if (want_restore) {
					ok = !file_exists(session) && !openxr_value_is_ours(v64) && !openxr_value_is_ours(v32);
				} else {
					ok = !openxr_value_is_ours(v64) && !openxr_value_is_ours(v32);
				}
				if (ok) break;
			}
		} else {
			logline("openxr: elevated fallback failed: apply-openxr.ps1 not found under %ls", g_root);
		}
	}
	if (ok) {
		logline("openxr: %ls -> ActiveRuntime 64=%ls 32=%ls", mode, v64[0] ? v64 : L"(none)",
		        v32[0] ? v32 : L"(none)");
		return 1;
	}
	logline("openxr: %ls failed: wanted=%ls, still 64=%ls 32=%ls", mode, target[0] ? target : mode,
	        v64[0] ? v64 : L"(none)", v32[0] ? v32 : L"(none)");
	return 0;
}

/* --------------------------------------------------------------- hand-over */
/* The desktop mirror only quits when we say so; this is how we say so. */
static void
signal_desktop_quit(void)
{
	HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\HuaweiXR_DesktopQuit");
	if (ev != NULL) {
		SetEvent(ev);
		CloseHandle(ev);
		logline("desktop quit signalled");
	} else {
		logline("desktop quit: no event (desktop not running)");
	}
}

/* monado-service's own orderly exit: its compositor window and this event both
 * land in the service main loop, which then asks XR apps to quit and tears the
 * compositor down from one thread. The old crash came from WM_CLOSE tearing the
 * compositor down inside the window thread; the event path does not do that. */
static void
signal_service_close(void)
{
	HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\HwrxServiceCloseRequest");
	if (ev != NULL) {
		SetEvent(ev);
		CloseHandle(ev);
		logline("service close requested");
	} else {
		logline("service close: no event (monado-service not running)");
	}
}

/* Draw the OpenXR line ourselves: a detached copy of this exe in --launch
 * mode. Detached so it outlives the headless switch that started it. */
static void
spawn_overlay(void)
{
	wchar_t self[600];
	if (GetModuleFileNameW(NULL, self, _countof(self)) == 0) {
		logline("overlay: cannot resolve own path");
		return;
	}

	/* Same place, same look as the launcher shortcut: under "Settings" in the
	 * assistant's left rail, in the assistant's own dark palette. */
	wchar_t cmd[900];
	swprintf_s(cmd, _countof(cmd),
	           L"\"%ls\" --launch --target HwPCVRAssistant.exe --anchor sidebar"
	           L" --btn-x 16 --btn-y 397 --btn-w 193 --btn-h 34"
	           L" --bg 090908 --fg E6E7EA --hot 141A2E",
	           self);

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	ZeroMemory(&pi, sizeof(pi));

	if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE,
	                   DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP,
	                   NULL, g_self_dir, &si, &pi)) {
		logline("overlay spawned pid=%lu", pi.dwProcessId);
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	} else {
		logline("overlay spawn failed err=%lu", GetLastError());
	}
}

/* Stop every process of our own runtime, in the order that lets go of the panel
 * politely first. Shared by the switch and by the launcher, because starting the
 * assistant's mode must also shut our mode down - two owners on one DP panel is
 * exactly the black screen we keep chasing. */
static void
stop_our_runtime(void)
{
	int had_runtime = proc_alive(L"monado-service.exe") || proc_alive(L"posehost.exe") ||
	                  proc_alive(L"hwrx-desktop.exe");
	signal_desktop_quit();

	/* posehost goes first: it is the process that holds the assistant guard
	 * mutex, and the hand-over cannot finish while that lock is still owned.
	 *
	 * monado-service is asked to close first through its own event (the same
	 * path the compositor window's close request takes) so the compositor and
	 * the panel output are released in order. It is only terminated if it is
	 * still alive after the bounded wait (its client shutdown itself waits up
	 * to 3 s for XR apps to leave). The display reset below is what gives the
	 * DP output back either way. */
	run_blocking(L"taskkill.exe", L"/im posehost.exe", 5000);
	signal_service_close();
	wait_process_gone(L"monado-service.exe", 5000);
	if (proc_alive(L"monado-service.exe")) {
		logline("monado-service did not exit in time, terminating");
		kill_by_name(L"monado-service.exe");
		wait_process_gone(L"monado-service.exe", 3000);
	}
	run_blocking(L"taskkill.exe", L"/im hwrx-desktop.exe", 6000);
	/* The control centre belongs to the runtime side: leaving it on screen next
	 * to the assistant page is exactly the "two interfaces at once" we promised
	 * never to show. --keep-panel lets the control centre run this cleanup
	 * itself and close its own window afterwards. */
	if (!g_keep_panel) {
		run_blocking(L"taskkill.exe", L"/im hwrx-panel.exe", 4000);
	}
	/* These two outlive the compositor: hwrx-3dof keeps publishing the glasses'
	 * pose and never exits by itself, and the overlay sessions only vanish after
	 * the runtime does. Left alive they keep the install folder locked, so the
	 * runtime cannot be removed or upgraded. */
	run_blocking(L"taskkill.exe", L"/im hwrx-overlay.exe", 4000);
	run_blocking(L"taskkill.exe", L"/im hwrx-3dof.exe", 3000);
	run_blocking(L"taskkill.exe", L"/im hwrx-fusion.exe", 3000);
	/* The watchdog ends by itself once the service is gone; asking it to close
	 * covers the case where it missed the exit and keeps no background stray. */
	run_blocking(L"taskkill.exe", L"/im hwrx-watch.exe", 2000);

	kill_by_name(L"posehost.exe");
	kill_by_name(L"monado-service.exe");
	kill_by_name(L"hwrx-desktop.exe");
	if (!g_keep_panel) kill_by_name(L"hwrx-panel.exe");
	kill_by_name(L"hwrx-overlay.exe");
	kill_by_name(L"hwrx-3dof.exe");
	kill_by_name(L"hwrx-fusion.exe");
	kill_by_name(L"hwrx-watch.exe");

	/* Losing the compositor is exactly when the panel can go phantom; the reset
	 * script is the only thing that both waits and recovers it. If no runtime
	 * process was alive there is nothing to release, so a plain X close stays
	 * instant instead of cycling the display. */
	if (had_runtime) {
		reset_display(150000);
	} else {
		logline("stop_our_runtime: no runtime processes, skipping display reset");
	}
	wait_process_gone(L"posehost.exe", 5000);

	/* The guard mutex is what blocks the official assistant from starting. If it
	 * is still owned while no assistant is running, a posehost slipped back in
	 * between; kill it once more instead of idling out the whole budget. Both
	 * waits are bounded, so the button can never hang. */
	if (assistant_process_count() == 0) {
		if (!wait_mutex_free(L"HwPCVRAssistant.exe", 2000)) {
			kill_by_name(L"posehost.exe");
			wait_process_gone(L"posehost.exe", 2000);
			wait_mutex_free(L"HwPCVRAssistant.exe", 2000);
		}
	}
}

/* A hand-over that is already running owns the panel; the overlay it spawns
 * must not run a second one on top of it. That produced an extra
 * "to-official" round on every switch and a needless double kill. */
static HANDLE
handover_mark(void)
{
	HANDLE h = CreateMutexW(NULL, TRUE, L"Local\\HwrxHandover");
	if (h != NULL && GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(h);
		return NULL;
	}
	return h;
}

static BOOL
handover_in_flight(void)
{
	HANDLE h = CreateMutexW(NULL, FALSE, L"Local\\HwrxHandover");
	BOOL busy = (h != NULL && GetLastError() == ERROR_ALREADY_EXISTS);
	if (h != NULL) {
		CloseHandle(h);
	}
	return busy;
}
/* The mirror image: give the panel back and let the official assistant own it.
 * Used by the control centre's single OpenXR/OpenVR button. */
static int
handover_to_official(void)
{
	HANDLE mark = handover_mark();
	if (mark == NULL) {
		logline("to-official: another hand-over is already running, skipping");
		return 0;
	}
	logline("to-official: stopping our runtime");

	stop_our_runtime();

	/* Put back whatever runtime the user had before our takeover (saved once
	 * when we opened), not a hard-coded SteamVR path: the next app must not be
	 * handed to a dead session, and another runtime such as VDXR/Oculus must
	 * not be replaced with SteamVR either. No session = no-op. */
	sync_active_runtime(L"restore");

	Sleep(800);

	/* The assistant page must carry exactly one way back: our OpenXR line.
	 * Do not raise the assistant here and then bolt a button on afterwards -
	 * that produced a page with no row whenever the assistant was slow or the
	 * window moved while it laid itself out. The overlay in --launch mode is the
	 * same code path the desktop shortcut uses: it starts the assistant itself
	 * and only draws once the page has held still, so the hand-over and the
	 * launcher can never drift apart. */
	logline("to-official: handing the panel back, overlay brings the assistant up");
	spawn_overlay();
	if (mark != NULL) {
		CloseHandle(mark);
	}
	return 0;
}

/* Cleanup half of the hand-over, used by the control centre's X button and
 * OpenVR flow: stop our runtime, point OpenXR back at SteamVR, but do NOT
 * start the assistant (the caller decides whether to open it). */
static int
cleanup_runtime_only(void)
{
	HANDLE mark = handover_mark();
	if (mark == NULL) {
		logline("cleanup-runtime: another hand-over is in flight, continuing");
	}
	logline("cleanup-runtime: stopping our runtime");
	stop_our_runtime();
	sync_active_runtime(L"restore");
	if (mark != NULL) {
		CloseHandle(mark);
	}
	logline("cleanup-runtime: finished");
	return 0;
}

static DWORD WINAPI
handover_thread(void *unused)
{
	(void)unused;
	logline("handover begin (button)");

	if (handover_to_runtime() == 0) {
		set_label(L"已切换");
		Sleep(900);
		if (g_overlay != NULL) PostMessageW(g_overlay, WM_CLOSE, 0, 0);
		return 0;
	}

	set_label(L"切换失败");
	Sleep(1500);
	g_busy = 0;
	set_label(L"OpenXR");
	if (g_overlay != NULL) InvalidateRect(g_overlay, NULL, TRUE);
	return 0;
}

static void
on_click(void)
{
	if (g_busy) return;
	if (g_no_handover) {
		logline("click (no-handover mode)");
		set_label(L"仅测试");
		SetTimer(g_overlay, 2, 1200, NULL);
		return;
	}
	g_busy = 1;
	set_label(L"切换中…");
	InvalidateRect(g_overlay, NULL, TRUE);
	HANDLE t = CreateThread(NULL, 0, handover_thread, NULL, 0, NULL);
	if (t != NULL) CloseHandle(t);
}

/* -------------------------------------------------------------- wnd proc   */

static LRESULT CALLBACK
overlay_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg) {
	case WM_PAINT: paint(h); return 0;
	case WM_ERASEBKGND: return 1;
	case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
	case WM_MOUSEMOVE: {
		if (!g_hover_tracked) {
			TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, h, 0};
			TrackMouseEvent(&tme);
			g_hover_tracked = 1;
		}
		if (!g_hot) {
			g_hot = 1;
			InvalidateRect(h, NULL, TRUE);
		}
		return 0;
	}
	case WM_MOUSELEAVE:
		g_hover_tracked = 0;
		g_hot = 0;
		InvalidateRect(h, NULL, TRUE);
		return 0;
	case WM_SETCURSOR: {
		POINT pt;
		GetCursorPos(&pt);
		RECT rc;
		GetWindowRect(h, &rc);
		if (PtInRect(&rc, pt)) {
			SetCursor(LoadCursorW(NULL, IDC_HAND));
			return TRUE;
		}
		break;
	}
	case WM_LBUTTONUP: on_click(); return 0;
	case WM_TIMER:
		if (wp == 2) {
			KillTimer(h, 2);
			set_label(L"OpenXR");
		}
		return 0;
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

static void CALLBACK
win_event_proc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild,
               DWORD thread, DWORD time)
{
	(void)hook; (void)idChild; (void)thread; (void)time;
	if (hwnd != g_target) return;
	if (idObject != OBJID_WINDOW && idObject != OBJID_CLIENT) return;
	if (event == EVENT_OBJECT_DESTROY) {
		logline("target destroyed (busy=%d)", g_busy);
		g_target = NULL;
		/* While a handover is running the assistant dying is expected: it is
		 * the first step. Hide the row but keep the process (and its worker
		 * thread) alive, otherwise the switch dies before the runtime starts. */
		if (g_busy) {
			if (g_overlay != NULL) ShowWindow(g_overlay, SW_HIDE);
			return;
		}
		DestroyWindow(g_overlay);
		return;
	}
	reposition();
}

/* ---------------------------------------------------------------- gate     */
/*
 * The official assistant draws its page in stages: the frame appears first and
 * the content can still be resizing for a few hundred milliseconds. Showing the
 * button during that window makes it jump around, so in --launch mode we wait
 * until the client rect has held still for g_stable_ms before opening the gate.
 */
static RECT g_last_client = {0, 0, 0, 0};
static ULONGLONG g_stable_since = 0;

static void
gate_tick(void)
{
	if (g_gate_open) return;
	/* A page that came back from a display reset can sit minimized in the
	 * parking spot (-32000,-32000) even though the assistant is alive: the
	 * button then never draws and the page looks like it never opened. Ask for
	 * it once, at launch, and only once - after that the user's own minimise
	 * is respected. */
	static int restore_tried = 0;
	if (!restore_tried && g_launch_mode && g_target != NULL && IsWindow(g_target) && IsIconic(g_target)) {
		restore_tried = 1;
		logline("gate: page was minimized, asking it back");
		ShowWindow(g_target, SW_RESTORE);
		SetForegroundWindow(g_target);
	}
	if (g_target == NULL || !IsWindow(g_target) || IsIconic(g_target) || !IsWindowVisible(g_target)) {
		g_stable_since = 0;
		return;
	}
	RECT r;
	if (!GetClientRect(g_target, &r)) return;
	if (r.right < 400 || r.bottom < 300) {
		/* Still the small startup frame, not the real page yet. */
		g_stable_since = 0;
		return;
	}
	if (r.left != g_last_client.left || r.top != g_last_client.top || r.right != g_last_client.right ||
	    r.bottom != g_last_client.bottom) {
		g_last_client = r;
		g_stable_since = GetTickCount64();
		logline("gate: page %ldx%ld, waiting %d ms of stillness", r.right, r.bottom, g_stable_ms);
		return;
	}
	if (g_stable_since != 0 && GetTickCount64() - g_stable_since >= (ULONGLONG)g_stable_ms) {
		g_gate_open = 1;
		logline("gate: page stable at %ldx%ld, showing button", r.right, r.bottom);
		reposition();
	}
}

/* --------------------------------------------------------------- wnd class */

static ATOM
register_overlay_class(HINSTANCE inst)
{
	WNDCLASSEXW wc;
	ZeroMemory(&wc, sizeof(wc));
	wc.cbSize = sizeof(wc);
	wc.lpfnWndProc = overlay_proc;
	wc.hInstance = inst;
	wc.hCursor = LoadCursorW(NULL, IDC_HAND);
	wc.lpszClassName = L"HwrxSwitchOverlay";
	wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
	return RegisterClassExW(&wc);
}

static void
create_overlay(HINSTANCE inst)
{
	g_br_bg = CreateSolidBrush(g_bg);
	g_br_hot = CreateSolidBrush(RGB(GetRValue(g_bg) + 18, GetGValue(g_bg) + 18, GetBValue(g_bg) + 18));
	g_br_busy = CreateSolidBrush(RGB(0x2E, 0x33, 0x3D));

	g_overlay = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
	                            L"HwrxSwitchOverlay", L"", WS_POPUP,
	                            0, 0, 160, 36, NULL, NULL, inst, NULL);
	if (g_overlay == NULL) {
		logline("CreateWindowEx failed %lu", GetLastError());
		return;
	}
	if (g_debug) {
		SetLayeredWindowAttributes(g_overlay, 0, 220, LWA_ALPHA);
	}
	logline("overlay created %p", (void *)g_overlay);
}

/* ------------------------------------------------------------------- main  */

static int
parse_args(int argc, wchar_t **argv)
{
	for (int i = 1; i < argc; i++) {
		if (wcscmp(argv[i], L"--target") == 0 && i + 1 < argc) {
			wcsncpy_s(g_target_exe, _countof(g_target_exe), argv[++i], _TRUNCATE);
		} else if (wcscmp(argv[i], L"--color") == 0 && i + 1 < argc) {
			unsigned v = wcstoul(argv[++i], NULL, 16);
			g_bg = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
		} else if (wcscmp(argv[i], L"--w-pct") == 0 && i + 1 < argc) {
			g_w_pct = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--h-pct") == 0 && i + 1 < argc) {
			g_h_pct = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--top-inset") == 0 && i + 1 < argc) {
			g_top_inset = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--right-inset") == 0 && i + 1 < argc) {
			g_right_inset = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--no-handover") == 0) {
			g_no_handover = 1;
		} else if (wcscmp(argv[i], L"--anchor") == 0 && i + 1 < argc) {
			const wchar_t *a = argv[++i];
			if (_wcsicmp(a, L"sidebar") == 0) g_sidebar = 1;
			else if (_wcsicmp(a, L"topbar") == 0) g_sidebar = 0;
			else { wprintf(L"unknown anchor %ls\n", a); return -1; }
		} else if (wcscmp(argv[i], L"--btn-x") == 0 && i + 1 < argc) {
			g_bx = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--btn-y") == 0 && i + 1 < argc) {
			g_by = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--btn-w") == 0 && i + 1 < argc) {
			g_bw = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--btn-h") == 0 && i + 1 < argc) {
			g_bh = _wtoi(argv[++i]);
		} else if (wcscmp(argv[i], L"--bg") == 0 && i + 1 < argc) {
			unsigned v = wcstoul(argv[++i], NULL, 16);
			g_bg = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
		} else if (wcscmp(argv[i], L"--fg") == 0 && i + 1 < argc) {
			unsigned v = wcstoul(argv[++i], NULL, 16);
			g_fg = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
		} else if (wcscmp(argv[i], L"--hot") == 0 && i + 1 < argc) {
			unsigned v = wcstoul(argv[++i], NULL, 16);
			g_hot_bg = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
		} else if (wcscmp(argv[i], L"--launch") == 0) {
			g_launch_mode = 1;
		} else if (wcscmp(argv[i], L"--stable-ms") == 0 && i + 1 < argc) {
			g_stable_ms = _wtoi(argv[++i]);
			if (g_stable_ms < 0) g_stable_ms = 0;
		} else if (wcscmp(argv[i], L"--assistant") == 0 && i + 1 < argc) {
			wcsncpy_s(g_assistant_exe, _countof(g_assistant_exe), argv[++i], _TRUNCATE);
			g_assistant_override = 1;
			wcsncpy_s(g_assistant_dir, _countof(g_assistant_dir), g_assistant_exe, _TRUNCATE);
			wchar_t *slash = wcsrchr(g_assistant_dir, L'\\');
			if (slash != NULL) *slash = 0; else g_assistant_dir[0] = 0;
		} else if (wcscmp(argv[i], L"--official") == 0) {
			g_official_only = 1;
		} else if (wcscmp(argv[i], L"--to-runtime") == 0) {
			g_mode_to = 1;
		} else if (wcscmp(argv[i], L"--to-official") == 0) {
			g_mode_to = 2;
		} else if (wcscmp(argv[i], L"--cleanup-runtime") == 0) {
			g_mode_to = 3;
		} else if (wcscmp(argv[i], L"--overlay-only") == 0) {
			g_mode_to = 4;
		} else if (wcscmp(argv[i], L"--keep-panel") == 0) {
			g_keep_panel = 1;
		} else if (wcscmp(argv[i], L"--paths") == 0) {
			g_show_paths = 1;
		} else if (wcscmp(argv[i], L"--sync-openxr") == 0) {
			g_sync_openxr = 1;
		} else if (wcscmp(argv[i], L"--restore-runtime") == 0) {
			g_restore_runtime = 1;
		} else if (wcscmp(argv[i], L"--debug") == 0) {
			g_debug = 1;
		} else {
			wprintf(L"unknown argument %ls\n", argv[i]);
			return -1;
		}
	}

	/* The package carries the assistant itself: <root>\official next to the
	 * tools folder, or the old suite layout two levels up. Look, never assume.
	 * The 11.0.0.105 installer always appends "HwPCVR Assistant" to whatever
	 * folder it is pointed at, so the real exe sits one level deeper.
	 * suite\official\... is what the dev tree needs: <monado>\tools\switch walks
	 * up to <huawei>, where the portable suite keeps its installed copy. */
	if (g_assistant_override == 0) {
		wchar_t probe[600];
		if (pick_upwards(L"official\\HwPCVR Assistant\\HwPCVRAssistant.exe", probe, 600) ||
		    pick_upwards(L"official\\HwPCVRAssistant.exe", probe, 600) ||
		    pick_upwards(L"suite\\official\\HwPCVR Assistant\\HwPCVRAssistant.exe", probe, 600) ||
		    pick_upwards(L"suite\\official\\HwPCVRAssistant.exe", probe, 600) ||
		    pick_upwards(L"tools\\official\\HwPCVR Assistant\\HwPCVRAssistant.exe", probe, 600) ||
		    pick_upwards(L"tools\\official\\HwPCVRAssistant.exe", probe, 600)) {
			wcsncpy_s(g_assistant_exe, _countof(g_assistant_exe), probe, _TRUNCATE);
			wcsncpy_s(g_assistant_dir, _countof(g_assistant_dir), probe, _TRUNCATE);
			wchar_t *slash = wcsrchr(g_assistant_dir, L'\\');
			if (slash != NULL) *slash = 0; else g_assistant_dir[0] = 0;
			logline("assistant: using the copy inside the package (%ls)", g_assistant_exe);
		}
		/* Installed copy: the installer records the official assistant folder
		 * in assistant_dir.txt; use it when no packaged copy or --assistant. */
		if (!file_exists(g_assistant_exe)) {
			wchar_t adir[512];
			if (read_assistant_file(adir, _countof(adir))) {
				wchar_t exe[600];
				swprintf_s(exe, _countof(exe), L"%ls\\HwPCVRAssistant.exe", adir);
				if (file_exists(exe)) {
					wcsncpy_s(g_assistant_exe, _countof(g_assistant_exe), exe, _TRUNCATE);
					wcsncpy_s(g_assistant_dir, _countof(g_assistant_dir), adir, _TRUNCATE);
					logline("assistant: using assistant_dir.txt (%ls)", exe);
				}
			}
		}
	}
	return 0;
}

static int run_main(int argc, wchar_t **argv);

int WINAPI
wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR cmdline, int show)
{
	(void)hInst; (void)hPrev; (void)cmdline; (void)show;

	/* GUI subsystem: no console window ever. Arguments still come from the
	 * command line, split the same way the CRT would have done it. */
	int argc = 0;
	LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
	if (argv == NULL) return 2;
	resolve_layout();
	int rc = run_main(argc, argv);
	LocalFree(argv);
	return rc;
}

static int
run_main(int argc, wchar_t **argv)
{
	if (parse_args(argc, argv) != 0) return 2;

	/* --paths: say out loud what we found next to ourselves, then leave. This is
	 * the quick sanity check after copying the folder to another machine. */
	if (g_show_paths) {
		logline("paths: exe dir   %ls", g_self_dir);
		logline("paths: root      %ls", g_root);
		logline("paths: runtime   %ls", g_runtime_ps1[0] ? g_runtime_ps1 : L"(not found)");
		logline("paths: reset     %ls", g_reset_ps1[0] ? g_reset_ps1 : L"(not found)");
		logline("paths: assistant %ls", g_assistant_exe);
		return 0;
	}

	if (g_restore_runtime) {
		int ok = sync_active_runtime(L"restore");
		int rc = ok ? 0 : 1;
		logline("--restore-runtime finished rc=%d", rc);
		return rc;
	}

	/* --sync-openxr: start-time self-heal helper for run_runtime.ps1 - write
	 * openxr.target=runtime and let the elevated task (or this process when
	 * already elevated) put ActiveRuntime back to this copy. No hand-over. */
	if (g_sync_openxr) {
		int ok = sync_active_runtime(L"runtime");
		int rc = ok ? 0 : 1;
		logline("--sync-openxr finished rc=%d", rc);
		return rc;
	}

	/* Headless modes: the control centre's single OpenXR/OpenVR button runs the
	 * same hand-over as the row in the assistant's nav, just without a window. */
	if (g_mode_to != 0) {
		int rc = 0;
		if (g_mode_to == 1) rc = handover_to_runtime();
		else if (g_mode_to == 2) rc = handover_to_official();
		else if (g_mode_to == 3) rc = cleanup_runtime_only();
		else if (g_mode_to == 4) { spawn_overlay(); rc = 0; }
		logline("headless mode %d finished rc=%d", g_mode_to, rc);
		return rc;
	}

	/* --official: only make sure exactly one assistant is running (start it,
	 * or bring the existing window forward, and drop any twin). Two copies
	 * fight over the panel and one of them ends up black. */
	if (g_official_only) {
		HANDLE once = CreateMutexW(NULL, TRUE, L"Local\\HwrxAssistantLaunch");
		DWORD err = GetLastError();
		logline("--official requested (mutex err=%lu)", err);
		if (once != NULL && err == ERROR_ALREADY_EXISTS) {
			logline("--official: another launch is in flight, exiting");
			return 0;
		}
		ensure_single_assistant();
		return 0;
	}

	/* One overlay only: a second copy would draw a second button on top of the
	 * first one. A holder that no longer draws anything is not protected - it is
	 * a leftover from an earlier session, and it must not block this launch. */
	g_single = CreateMutexW(NULL, TRUE, L"Local\\HwrxSwitchOverlaySingle");
	if (g_single == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
		Sleep(250);
		if (overlay_visible_elsewhere()) {
			logline("overlay alive and drawing, exiting");
			return 0;
		}
		logline("overlay held but nothing is drawn, clearing the stale helper");
		kill_other_switches();
		Sleep(300);
		if (g_single != NULL) {
			CloseHandle(g_single);
			g_single = NULL;
		}
		g_single = CreateMutexW(NULL, TRUE, L"Local\\HwrxSwitchOverlaySingle");
		if (g_single == NULL || GetLastError() == ERROR_ALREADY_EXISTS) {
			logline("overlay still held, exiting");
			return 0;
		}
		logline("took the overlay over");
	}

	/* Per-monitor v2 keeps GetClientRect and SetWindowPos in physical pixels
	 * even when the assistant window is dragged to the other display. */
	typedef BOOL(WINAPI * SetCtx_t)(DPI_AWARENESS_CONTEXT);
	HMODULE u32 = GetModuleHandleW(L"user32.dll");
	SetCtx_t setCtx = (SetCtx_t)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
	if (setCtx != NULL) setCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	logline("start, target=%ls", g_target_exe);

	/* Suite entry point: the assistant comes up first, the button only appears
	 * once its page has finished laying out. */
	if (g_launch_mode) {
		logline("launch mode: bringing up %ls", g_assistant_exe);
		/* Starting a mode shuts the other one down first. The assistant page
		 * cannot exist while our runtime owns the panel, and refusing to launch
		 * (the old behaviour) left the launcher looking broken. */
		int stopped_ours = 0;
		if (!handover_in_flight() && (proc_alive(L"monado-service.exe") || proc_alive(L"posehost.exe"))) {
			logline("launch mode: our runtime is up, handing the panel back first");
			stop_our_runtime();
			stopped_ours = 1;
		}
		/* Launching the assistant after our runtime was up must put back the
		 * runtime that was active before us. If our runtime was not running
		 * there is no session snapshot and this is a no-op, so launching the
		 * assistant never overwrites another vendor's ActiveRuntime. */
		if (!handover_in_flight()) sync_active_runtime(L"restore");
		if (stopped_ours) Sleep(500);
		if (!ensure_single_assistant()) {
			/* Our runtime owns the assistant slot: there is no page to hang a
			 * button on, so leave nothing floating on the desktop either. The
			 * only way across is the control centre's switch button. */
			logline("launch mode: no assistant page, exiting without an overlay");
			return 0;
		}
	} else {
		g_gate_open = 1;
	}

	HINSTANCE inst = GetModuleHandleW(NULL);
	if (register_overlay_class(inst) == 0) {
		logline("RegisterClassEx failed %lu", GetLastError());
		return 3;
	}
	create_overlay(inst);
	if (g_overlay == NULL) return 3;

	g_target = locate_target();
	logline("target=%p", (void *)g_target);

	/* Out-of-context hook: no injection, the assistant keeps its own process. */
	g_hook = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
	                         NULL, win_event_proc, 0, 0, WINEVENT_OUTOFCONTEXT);
	SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, NULL, win_event_proc, 0, 0,
	                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
	SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, NULL, win_event_proc, 0, 0,
	                WINEVENT_OUTOFCONTEXT);

	/* A 150 ms poll covers windows that ignore location events (GPU-rendered
	 * UIs often do) and picks the target up when it starts after us. */
	SetTimer(g_overlay, 1, 150, NULL);
	reposition();

	MSG msg;
	ULONGLONG last_target = (g_target != NULL) ? GetTickCount64() : 0;
	while (GetMessageW(&msg, NULL, 0, 0) > 0) {
		if (msg.message == WM_TIMER && msg.hwnd == g_overlay && msg.wParam == 1) {
			if (g_target == NULL || !IsWindow(g_target)) {
				g_target = locate_target();
				if (g_target != NULL) logline("target appeared %p", (void *)g_target);
			}
			if (g_target != NULL) {
				last_target = GetTickCount64();
			} else if (last_target != 0 && !g_busy &&
			           GetTickCount64() - last_target > 15000) {
				/* The page is gone for good: let go of the single-instance mutex
				 * so the next launcher click can bring a fresh button. */
				logline("page gone for 15 s, closing the helper");
				PostQuitMessage(0);
				break;
			}
			gate_tick();
			reposition();
			continue;
		}
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}

	if (g_hook != NULL) UnhookWinEvent(g_hook);
	return 0;
}

