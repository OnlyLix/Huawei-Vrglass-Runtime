/* hwrx-pcmode - put the glasses panel back on the desktop by calling the vendor
 * API the official assistant itself uses.
 *
 * What went wrong before: we killed HwPCVR Assistant to hand the panel over to
 * our compositor, and the panel went dark. Its own log shows why - on the way
 * out it runs DeviceUI::SetPCSleepStatus -> DisableDirectMode(), i.e. it hands
 * the panel back to DIRECT mode (no Windows output, backlight off). Nothing we
 * had could undo that, because the old helper went looking for a 4 byte HID
 * feature report that this unit never exposes.
 *
 * Hmd.dll (pcCastScreen folder of the assistant) exports ?setPCMode@@YAXXZ,
 * which is the counterpart call: it takes the panel out of direct mode, so
 * DISPLAY2 becomes a normal monitor again and the panel lights up. That is all
 * this tool does - load the vendor DLL by full path and call it.
 *
 * Usage: hwrx-pcmode.exe [--hmd <path to Hmd.dll>] [--quiet]
 * Exit: 0 called ok, 2 DLL not found, 3 symbol missing, 4 load failed.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../3dof/hwrx_hmd_hid_fix.h"

static char g_log[1024];

static void say(const char *fmt, ...)
{
	va_list ap;
	char line[1024];
	va_start(ap, fmt);
	_vsnprintf_s(line, sizeof(line), _TRUNCATE, fmt, ap);
	va_end(ap);
	printf("%s\n", line);
	fflush(stdout);
	/* also append to a log next to the exe so the launch script keeps a trace */
	strncat_s(g_log, sizeof(g_log), line, _TRUNCATE);
	strncat_s(g_log, sizeof(g_log), "\r\n", _TRUNCATE);
}

static void flush_log(void)
{
	char path[MAX_PATH], *slash;
	DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
	if (!n) return;
	slash = strrchr(path, '\\');
	if (!slash) return;
	strcpy_s(slash + 1, MAX_PATH - (slash + 1 - path), "hwrx-pcmode.log");
	FILE *f = NULL;
	if (fopen_s(&f, path, "a") == 0 && f) {
		SYSTEMTIME st;
		GetLocalTime(&st);
		fprintf(f, "=== %04d-%02d-%02d %02d:%02d:%02d ===\r\n",
			st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
		fputs(g_log, f);
		fclose(f);
	}
}

/* Walk up from the exe folder looking for the assistant's pcCastScreen\Hmd.dll.
 * Two layouts exist: the package copy (official\HwPCVR Assistant\pcCastScreen)
 * and the older one (official\pcCastScreen). */
static int find_hmd(char *out, size_t outsz)
{
	static const char *rel[] = {
		"official\\HwPCVR Assistant\\pcCastScreen\\Hmd.dll",
		"official\\pcCastScreen\\Hmd.dll",
		"HwPCVR Assistant\\pcCastScreen\\Hmd.dll",
		"pcCastScreen\\Hmd.dll",
		"..\\pcCastScreen\\Hmd.dll"
	};
	char dir[MAX_PATH];
	DWORD n = GetModuleFileNameA(NULL, dir, MAX_PATH);
	if (!n) return 0;
	char *slash = strrchr(dir, '\\');
	if (!slash) return 0;
	*slash = 0;

	for (int up = 0; up < 6; up++) {
		for (size_t i = 0; i < sizeof(rel) / sizeof(rel[0]); i++) {
			snprintf(out, outsz, "%s\\%s", dir, rel[i]);
			if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) return 1;
		}
		char *s = strrchr(dir, '\\');
		if (!s) break;
		*s = 0;
	}
	return 0;
}

int main(int argc, char **argv)
{
	const char *hmd = NULL;
	int quiet = 0;

	for (int i = 1; i < argc; i++) {
		if (!_stricmp(argv[i], "--hmd") && i + 1 < argc) hmd = argv[++i];
		else if (!_stricmp(argv[i], "--quiet")) quiet = 1;
		else if (!_stricmp(argv[i], "--help")) {
			printf("usage: hwrx-pcmode [--hmd <Hmd.dll>] [--quiet]\n");
			return 0;
		}
	}

	char path[MAX_PATH] = { 0 };
	const char *env = getenv("HWRX_HMD");
	if (hmd) {
		snprintf(path, sizeof(path), "%s", hmd);
	} else if (env && *env && GetFileAttributesA(env) != INVALID_FILE_ATTRIBUTES) {
		snprintf(path, sizeof(path), "%s", env);
	} else if (!find_hmd(path, sizeof(path))) {
		say("[pcmode] Hmd.dll not found (pass --hmd or set HWRX_HMD)");
		flush_log();
		return 2;
	}

	/* A caller may hand the path over already quoted (Start-Process -ArgumentList
	 * does not strip them). Drop the pair or LoadLibrary sees a path that starts
	 * with a quote and fails with 126. */
	size_t plen = strlen(path);
	if (plen >= 2 && path[0] == '"' && path[plen - 1] == '"') {
		memmove(path, path + 1, plen - 2);
		path[plen - 2] = 0;
	}

	if (!quiet) say("[pcmode] Hmd.dll = %s", path);

	HMODULE h = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (!h) {
		say("[pcmode] LoadLibrary failed, GetLastError=%lu", GetLastError());
		flush_log();
		return 4;
	}
	int hidfix = hwrx_hmd_patch_createfilea(h);
	if (!quiet) say("[pcmode] hid selector patch=%d", hidfix);

	/* MSVC x64 mangling of "void __cdecl setPCMode(void)". */
	typedef void (__cdecl *SETPCMODE)(void);
	SETPCMODE fn = (SETPCMODE)(void *)GetProcAddress(h, "?setPCMode@@YAXXZ");
	if (!fn) fn = (SETPCMODE)(void *)GetProcAddress(h, "setPCMode");
	if (!fn) {
		say("[pcmode] setPCMode not exported by this Hmd.dll");
		flush_log();
		return 3;
	}

	DWORD t0 = GetTickCount();
	fn();
	DWORD dt = GetTickCount() - t0;
	say("[pcmode] setPCMode() returned after %lu ms", (unsigned long)dt);
	if (!quiet) say("[pcmode] hid collections skipped=%d", g_hwrx_hmd_hid_skipped);

	/* The call only flips the panel out of direct mode; give the display stack a
	 * moment so callers that read the monitor list right after see it. */
	Sleep(600);
	say("[pcmode] ok");
	flush_log();
	return 0;
}
