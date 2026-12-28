// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  hwrx-watch: keep the session honest when the *application* misbehaves.
 *
 * The failure this exists for: a game hangs (shader compile storm, driver
 * hiccup, a modal dialog nobody can see in the headset) or dies. The user is
 * left staring at a frozen frame with no way back, and the runtime looks
 * broken even though it is fine.
 *
 * What it watches, using only things that already exist:
 *   - the runtime heartbeat in the shared control block (runtime_tick_ms):
 *     if it stops advancing, the runtime's own poll loop is stuck;
 *   - every process that has openxr_loader.dll loaded: it is the XR app. A
 *     process whose top-level window stops answering is "hung";
 *   - main_app_visible with no app process at all: the app exited without
 *     ending the session.
 *
 * What it does about it: writes it down, always. Kills the hung app only when
 * asked (-KillHungApp). It never restarts the runtime and never takes the
 * default runtime back - those are user decisions, and a watchdog that fights
 * the user is worse than no watchdog.
 */

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <tlhelp32.h>
#include <psapi.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

#include "../../monado/src/xrt/auxiliary/util/hwrx_ctrl_shm.h"

#pragma comment(lib, "psapi.lib")

static wchar_t g_log[MAX_PATH * 2];
static FILE *g_f;
static int g_kill_hung;
static DWORD g_stall_ms = 3000;
static DWORD g_hang_ms = 5000;
/* Normally the XR app is recognised by openxr_loader.dll being mapped into it.
 * --app-name exists for two real cases: apps that link the loader statically,
 * and testing this tool without a runtime. */
static wchar_t g_app_name[128];

/* Logs are written as plain UTF-8 bytes: a stream opened with ccs=UTF-8 makes
 * the UCRT reject narrow writes (fast fail), and process names are not all
 * ASCII. */
static const char *
u8(const wchar_t *w)
{
	static char buf[512];
	if (w == NULL) return "(?)";
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, buf, sizeof(buf), NULL, NULL);
	return n > 1 ? buf : "(?)";
}

static void
logline(const char *fmt, ...)
{
	SYSTEMTIME st;
	GetLocalTime(&st);
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (g_f != NULL) {
		fprintf(g_f, "%04u-%02u-%02u %02u:%02u:%02u.%03u %s\r\n", st.wYear, st.wMonth, st.wDay,
		        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, msg);
		fflush(g_f);
	}
}

/* --------------------------------------------------------------- processes */

/* A pid is an XR app when the loader is mapped into it. This is the only
 * reliable way to tell "the game" from every other process the user has open. */
static bool
has_openxr_loader(DWORD pid)
{
	if (g_app_name[0] != 0) return true; /* name filter decides instead */
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
	if (snap == INVALID_HANDLE_VALUE) return false;
	MODULEENTRY32W me;
	me.dwSize = sizeof(me);
	bool found = false;
	if (Module32FirstW(snap, &me)) {
		do {
			if (_wcsicmp(me.szModule, L"openxr_loader.dll") == 0) {
				found = true;
				break;
			}
		} while (Module32NextW(snap, &me));
	}
	CloseHandle(snap);
	return found;
}

/* Module enumeration (CreateToolhelp32Snapshot(SNAPMODULE)) is expensive:
 * doing it for every process every 500 ms cost ~15% of a core.  Cache the
 * result per pid: new pids are checked immediately, negative results are
 * rechecked every 5 s, positives every 15 s, and a fresh session
 * (main_app_visible false -> true) forces one immediate rescan of all pids.
 * The watchdog still spots a newly launched app on its first tick. */
#define MOD_CACHE_MAX 512
struct mod_cache_entry
{
	DWORD pid;
	DWORD checked_ms;
	DWORD gen;
	bool is_app;
	wchar_t exe[64];
};
static struct mod_cache_entry g_mod_cache[MOD_CACHE_MAX];
static DWORD g_mod_cache_gen = 1;

static bool
has_openxr_loader_cached(DWORD pid, const wchar_t *exe, DWORD now, bool force)
{
	if (g_app_name[0] != 0) return true;
	int slot = -1;
	int free_slot = -1;
	for (int i = 0; i < MOD_CACHE_MAX; i++) {
		if (g_mod_cache[i].pid == pid) {
			slot = i;
			break;
		}
		if (free_slot < 0 && g_mod_cache[i].pid == 0) free_slot = i;
	}
	if (slot < 0) {
		if (free_slot < 0) {
			/* Table full (should not happen with 512 entries): reuse slot 0. */
			slot = 0;
		} else {
			slot = free_slot;
		}
		memset(&g_mod_cache[slot], 0, sizeof(g_mod_cache[slot]));
		g_mod_cache[slot].pid = pid;
		wcsncpy_s(g_mod_cache[slot].exe, _countof(g_mod_cache[slot].exe), exe, _TRUNCATE);
	}
	if (_wcsicmp(g_mod_cache[slot].exe, exe) != 0) {
		/* pid reused by a different executable */
		wcsncpy_s(g_mod_cache[slot].exe, _countof(g_mod_cache[slot].exe), exe, _TRUNCATE);
		g_mod_cache[slot].checked_ms = 0;
		g_mod_cache[slot].is_app = false;
	}
	DWORD ttl = g_mod_cache[slot].is_app ? 15000u : 5000u;
	if (force || g_mod_cache[slot].checked_ms == 0 ||
	    (DWORD)(now - g_mod_cache[slot].checked_ms) >= ttl) {
		g_mod_cache[slot].is_app = has_openxr_loader(pid);
		g_mod_cache[slot].checked_ms = now == 0 ? 1u : now;
	}
	g_mod_cache[slot].gen = g_mod_cache_gen;
	return g_mod_cache[slot].is_app;
}

static void
mod_cache_prune(void)
{
	for (int i = 0; i < MOD_CACHE_MAX; i++) {
		if (g_mod_cache[i].pid != 0 && g_mod_cache[i].gen != g_mod_cache_gen) {
			g_mod_cache[i].pid = 0;
		}
	}
}

struct app_scan
{
	DWORD pid;
	bool hung;
	int windows;
};

static BOOL CALLBACK
enum_wnd(HWND hwnd, LPARAM lp)
{
	struct app_scan *s = (struct app_scan *)lp;
	DWORD pid = 0;
	GetWindowThreadProcessId(hwnd, &pid);
	if (pid != s->pid) return TRUE;
	if (GetWindow(hwnd, GW_OWNER) != NULL) return TRUE; /* tool windows lie */
	if (!IsWindowVisible(hwnd)) return TRUE;
	if (GetWindowTextLengthW(hwnd) == 0) return TRUE; /* borderless XR windows */
	s->windows++;
	if (IsHungAppWindow(hwnd)) s->hung = true;
	return TRUE;
}

/* ------------------------------------------------------------------- state */

static bool
read_state(struct hwrx_shm_state *st)
{
	struct hwrx_shm_ctrl *c = hwrx_shm_get_ctrl();
	if (c == NULL) return false;
	return hwrx_shm_state_read(c, st);
}

static void
usage(void)
{
	wprintf(L"hwrx-watch: 会话异常看门狗\n");
	wprintf(L"  --log <path>         日志文件（默认 <root>\\watch.log）\n");
	wprintf(L"  --stall-ms <n>       运行时心跳停滞多久算卡住（默认 3000）\n");
	wprintf(L"  --hang-ms <n>        应用窗口无响应多久算挂死（默认 5000）\n");
	wprintf(L"  --kill-hung-app      挂死时结束该应用（默认只记录）\n");
	wprintf(L"  --app-name <exe>     只把该进程名当 XR 应用（默认按 openxr_loader.dll 识别）\n");
	wprintf(L"  --service-pid <n>    该 pid 退出后本进程也退出\n");
	wprintf(L"  --timeout <s>        最长时间，0=不限（默认 0）\n");
}

int wmain(int argc, wchar_t **argv)
{
	DWORD service_pid = 0;
	DWORD max_s = 0;
	const wchar_t *logpath = NULL;

	for (int i = 1; i < argc; i++) {
		if (wcscmp(argv[i], L"--log") == 0 && i + 1 < argc) logpath = argv[++i];
		else if (wcscmp(argv[i], L"--stall-ms") == 0 && i + 1 < argc) g_stall_ms = (DWORD)_wtoi(argv[++i]);
		else if (wcscmp(argv[i], L"--hang-ms") == 0 && i + 1 < argc) g_hang_ms = (DWORD)_wtoi(argv[++i]);
		else if (wcscmp(argv[i], L"--service-pid") == 0 && i + 1 < argc) service_pid = (DWORD)_wtoi(argv[++i]);
		else if (wcscmp(argv[i], L"--timeout") == 0 && i + 1 < argc) max_s = (DWORD)_wtoi(argv[++i]);
		else if (wcscmp(argv[i], L"--kill-hung-app") == 0) g_kill_hung = 1;
		else if (wcscmp(argv[i], L"--app-name") == 0 && i + 1 < argc) {
			wcscpy_s(g_app_name, _countof(g_app_name), argv[++i]);
		}
		else if (wcscmp(argv[i], L"--help") == 0 || wcscmp(argv[i], L"-h") == 0) {
			usage();
			return 0;
		}
	}

	if (logpath != NULL) {
		wcscpy_s(g_log, _countof(g_log), logpath);
	} else {
		wchar_t self[MAX_PATH];
		GetModuleFileNameW(NULL, self, _countof(self));
		wchar_t *slash = wcsrchr(self, L'\\');
		if (slash != NULL) *slash = 0;
		swprintf_s(g_log, _countof(g_log), L"%ls\\watch.log", self);
	}
	g_f = _wfopen(g_log, L"ab");
	if (g_f == NULL) return 1;
	logline("watch: start (stall=%lums hang=%lums kill_hung=%d service_pid=%lu)", g_stall_ms,
	        g_hang_ms, g_kill_hung, service_pid);

	DWORD t0 = GetTickCount();
	DWORD last_tick = 0;
	DWORD stall_since = 0;
	bool stalled = false;
	bool state_seen = false;
	bool last_app_visible = false;
	bool force_module_rescan = false;
	/* Per-pid bookkeeping: when did this app first look hung. */
	struct
	{
		DWORD pid;
		DWORD hung_since;
		bool reported;
	} seen[16];
	memset(seen, 0, sizeof(seen));

	for (;;) {
		Sleep(500);

		if (service_pid != 0) {
			HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, service_pid);
			if (h == NULL) {
				logline("watch: service %lu is gone, nothing left to watch", service_pid);
				break;
			}
			DWORD w = WaitForSingleObject(h, 0);
			CloseHandle(h);
			if (w == WAIT_OBJECT_0) {
				logline("watch: service %lu exited, session over", service_pid);
				break;
			}
		}
		if (max_s != 0 && (GetTickCount() - t0) / 1000 > max_s) {
			logline("watch: timeout reached, stop");
			break;
		}

		struct hwrx_shm_state st;
		DWORD now = GetTickCount();
		if (read_state(&st)) {
			if (!state_seen) {
				state_seen = true;
				logline("watch: control block found (heartbeat %lu ms)", st.runtime_tick_ms);
			}
			if (st.main_app_visible && !last_app_visible) force_module_rescan = true;
			last_app_visible = st.main_app_visible;
			if (st.runtime_tick_ms != last_tick) {
				last_tick = st.runtime_tick_ms;
				if (stalled) {
					stalled = false;
					logline("watch: runtime heartbeat recovered (%lu ms)", now - stall_since);
				}
			} else if (!stalled) {
				if (stall_since == 0) stall_since = now;
				else if (now - stall_since > g_stall_ms) {
					stalled = true;
					logline("watch: runtime heartbeat STALLED for %lu ms - the runtime's poll loop "
					        "is stuck, this is not the app's fault",
					        now - stall_since);
				}
			}
		} else if (state_seen) {
			logline("watch: control block gone - runtime stopped while this watcher ran");
			state_seen = false;
			last_app_visible = false;
		}

		/* Walk the process table once per tick; module lookups are cached per pid. */
		g_mod_cache_gen++;
		if (g_mod_cache_gen == 0) g_mod_cache_gen = 1;
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		int apps = 0;
		if (snap != INVALID_HANDLE_VALUE) {
			PROCESSENTRY32W pe;
			pe.dwSize = sizeof(pe);
			if (Process32FirstW(snap, &pe)) {
				do {
					if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4) continue;
					if (_wcsicmp(pe.szExeFile, L"hwrx-watch.exe") == 0) continue;
					if (g_app_name[0] != 0 && _wcsicmp(pe.szExeFile, g_app_name) != 0) continue;
					if (!has_openxr_loader_cached(pe.th32ProcessID, pe.szExeFile, now,
					                              force_module_rescan)) {
						continue;
					}
					if (apps < 16) {
						int slot = -1;
						for (int k = 0; k < 16; k++) {
							if (seen[k].pid == pe.th32ProcessID) {
								slot = k;
								break;
							}
							if (slot < 0 && seen[k].pid == 0) slot = k;
						}
						if (slot >= 0) {
							struct app_scan sc;
							sc.pid = pe.th32ProcessID;
							sc.hung = false;
							sc.windows = 0;
							EnumWindows(enum_wnd, (LPARAM)&sc);
							if (sc.hung) {
								if (seen[slot].hung_since == 0) {
									seen[slot].hung_since = now;
									logline("watch: app %s (pid %lu) stopped answering, waiting %lu ms",
									        u8(pe.szExeFile), (unsigned long)pe.th32ProcessID,
									        (unsigned long)g_hang_ms);
								} else if (!seen[slot].reported &&
								           now - seen[slot].hung_since > g_hang_ms) {
									seen[slot].reported = true;
									logline("watch: app %s (pid %lu) HUNG for %lu ms", u8(pe.szExeFile),
									        (unsigned long)pe.th32ProcessID,
									        (unsigned long)(now - seen[slot].hung_since));
									if (g_kill_hung) {
										HANDLE hp = OpenProcess(PROCESS_TERMINATE, FALSE,
										                        pe.th32ProcessID);
										if (hp != NULL) {
											TerminateProcess(hp, 0xE0000001);
											CloseHandle(hp);
											logline("watch: killed hung app pid %lu (session should "
											        "return to the idle view)",
											        (unsigned long)pe.th32ProcessID);
										} else {
											logline("watch: could not open pid %lu to kill it",
											        (unsigned long)pe.th32ProcessID);
										}
									}
								}
							} else {
								if (seen[slot].hung_since != 0)
									logline("watch: app %s (pid %lu) answering again", u8(pe.szExeFile),
									        (unsigned long)pe.th32ProcessID);
								seen[slot].hung_since = 0;
								seen[slot].reported = false;
							}
							seen[slot].pid = pe.th32ProcessID;
						}
						apps++;
					}
				} while (Process32NextW(snap, &pe));
			}
			CloseHandle(snap);
			mod_cache_prune();
		}
		force_module_rescan = false;
		if (apps == 0) {
			for (int k = 0; k < 16; k++) seen[k].pid = 0;
		}

		/* Session open but the app is gone: the runtime survived, which is the
		 * behaviour we want; say so once so the log explains the frozen image. */
		if (state_seen && apps == 0) {
			static bool said;
			struct hwrx_shm_state st2;
			if (read_state(&st2) && st2.main_app_visible) {
				if (!said) {
					said = true;
					logline("watch: session still open but no XR app process - the app exited "
					        "without tearing the session down");
				}
			} else {
				said = false;
			}
		}
	}

	logline("watch: stop");
	if (g_f != NULL) fclose(g_f);
	return 0;
}

