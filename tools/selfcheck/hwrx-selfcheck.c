// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  hwrx-selfcheck: one command, one text file, everything an issue needs.
 *
 * The first question in every "黑屏 / 打不开" report is "what is your machine
 * actually running". This tool answers it without a VR session: operating
 * system, GPU and driver, D3D feature level, which runtime the Khronos loader
 * would pick in both registry views, whether the manifest behind that value
 * still exists, which API layers are configured and whether their files are
 * really there, the live runtime heartbeat from the shared block, the versions
 * and hashes of the binaries in this copy, and the tail of the recent logs.
 *
 * Output: <root>\hwrx_selfcheck.txt (always the latest) - one file the user can
 * attach to an issue as is. Personal paths and the machine name are replaced
 * with %USERPROFILE% / %COMPUTERNAME%.
 *
 * Nothing here opens an XR session, so it is safe to run while a game is up.
 */

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS /* C, not C++: use the plain ID3D11Device_Release style calls */
#define INITGUID   /* one translation unit, so IID_IDXGIDevice lives here */
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <bcrypt.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>
#include <string.h>

#include "../../monado/src/xrt/auxiliary/util/hwrx_ctrl_shm.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "version.lib")

#define OXR_KEY L"SOFTWARE\\Khronos\\OpenXR\\1"

static FILE *g_f;
static int g_console;
static char g_user[MAX_PATH];
static char g_comp[64];
static wchar_t g_root[MAX_PATH];

/* ------------------------------------------------------------------ output */

/* Replace the two things that should not end up in a public issue tracker. */
static void
scrub(char *s)
{
	if (g_user[0] != 0) {
		size_t n = strlen(g_user);
		char *p;
		while ((p = strstr(s, g_user)) != NULL) {
			char tmp[4096];
			snprintf(tmp, sizeof(tmp), "%%USERPROFILE%%%s", p + n);
			snprintf(p, sizeof(s) - (size_t)(p - s), "%s", tmp);
		}
	}
	if (g_comp[0] != 0) {
		size_t n = strlen(g_comp);
		char *p;
		while ((p = strstr(s, g_comp)) != NULL) {
			char tmp[4096];
			snprintf(tmp, sizeof(tmp), "%%COMPUTERNAME%%%s", p + n);
			snprintf(p, sizeof(s) - (size_t)(p - s), "%s", tmp);
		}
	}
}

static void
out(const char *fmt, ...)
{
	char line[8192];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	scrub(line);
	if (g_f != NULL) {
		fputs(line, g_f);
		fputs("\r\n", g_f);
	}
	if (g_console) printf("%s\n", line);
}

static void
outw(const wchar_t *w)
{
	char u8[8192];
	int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, u8, sizeof(u8), NULL, NULL);
	out("%s", n > 1 ? u8 : "(?)");
}

static void
out_kv(const char *key, const wchar_t *val)
{
	char u8[4096];
	int n = WideCharToMultiByte(CP_UTF8, 0, (val != NULL && val[0]) ? val : L"(none)", -1, u8,
	                            sizeof(u8), NULL, NULL);
	out("%-22s %s", key, n > 1 ? u8 : "(?)");
}

static void
banner(const char *title)
{
	out("");
	out("--------------------------------------------------------------------------");
	out("%s", title);
	out("--------------------------------------------------------------------------");
}

/* ------------------------------------------------------------------ helpers */

static bool
file_exists(const wchar_t *p)
{
	return p != NULL && p[0] != 0 && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static void
dirname_w(wchar_t *p)
{
	wchar_t *s = wcsrchr(p, L'\\');
	if (s != NULL && s > p + 2) *s = 0;
}

/* Same root rule the panel uses: the folder that owns this tools tree.
 * Shipping layout: marker = hwrx.config.json / runtime\monado-service.exe.
 * Dev layout: build_env.cmd marks the repo root, so a developer run keeps the
 * report inside the repo instead of climbing to some parent folder. */
static void
resolve_root(void)
{
	wchar_t self[MAX_PATH];
	GetModuleFileNameW(NULL, self, _countof(self));
	dirname_w(self);
	wcscpy_s(g_root, _countof(g_root), self);
	for (int i = 0; i < 5; i++) {
		wchar_t probe[MAX_PATH * 2];
		swprintf_s(probe, _countof(probe), L"%ls\\hwrx.config.json", g_root);
		if (file_exists(probe)) return;
		swprintf_s(probe, _countof(probe), L"%ls\\runtime\\monado-service.exe", g_root);
		if (file_exists(probe)) return;
		swprintf_s(probe, _countof(probe), L"%ls\\build_env.cmd", g_root);
		if (file_exists(probe)) return;
		wchar_t before[MAX_PATH];
		wcscpy_s(before, _countof(before), g_root);
		dirname_w(g_root);
		if (wcscmp(before, g_root) == 0) return;
	}
}

static void
file_version(const wchar_t *path, wchar_t *outbuf, size_t cap)
{
	outbuf[0] = 0;
	DWORD dummy = 0;
	DWORD sz = GetFileVersionInfoSizeW(path, &dummy);
	if (sz == 0) return;
	void *data = malloc(sz);
	if (data == NULL) return;
	if (GetFileVersionInfoW(path, 0, sz, data)) {
		VS_FIXEDFILEINFO *fi = NULL;
		UINT len = 0;
		if (VerQueryValueW(data, L"\\", (void **)&fi, &len) && fi != NULL) {
			swprintf_s(outbuf, cap, L"%u.%u.%u.%u", HIWORD(fi->dwFileVersionMS),
			           LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS),
			           LOWORD(fi->dwFileVersionLS));
		}
	}
	free(data);
}

static void
sha256_of(const wchar_t *path, wchar_t *outbuf, size_t cap)
{
	outbuf[0] = 0;
	BCRYPT_ALG_HANDLE alg = NULL;
	BCRYPT_HASH_HANDLE hash = NULL;
	DWORD objlen = 0, cb = 0;
	UCHAR *obj = NULL;
	UCHAR digest[32];
	if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) != 0) return;
	if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (UCHAR *)&objlen, sizeof(objlen), &cb, 0) != 0)
		goto done;
	obj = malloc(objlen);
	if (obj == NULL) goto done;
	if (BCryptCreateHash(alg, &hash, obj, objlen, NULL, 0, 0) != 0) goto done;
	{
		HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
		                       FILE_ATTRIBUTE_NORMAL, NULL);
		if (f == INVALID_HANDLE_VALUE) goto done;
		static UCHAR buf[65536];
		DWORD got = 0;
		while (ReadFile(f, buf, sizeof(buf), &got, NULL) && got > 0) BCryptHashData(hash, buf, got, 0);
		CloseHandle(f);
	}
	if (BCryptFinishHash(hash, digest, sizeof(digest), 0) != 0) goto done;
	for (int i = 0; i < 32; i++) swprintf_s(outbuf + i * 2, cap - i * 2, L"%02x", digest[i]);
done:
	if (hash != NULL) BCryptDestroyHash(hash);
	free(obj);
	if (alg != NULL) BCryptCloseAlgorithmProvider(alg, 0);
}

static void
report_file(const wchar_t *path, const char *label)
{
	if (!file_exists(path)) {
		out("%-22s (missing)", label);
		return;
	}
	wchar_t ver[64];
	file_version(path, ver, _countof(ver));
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	LARGE_INTEGER sz = {0};
	if (f != INVALID_HANDLE_VALUE) {
		GetFileSizeEx(f, &sz);
		CloseHandle(f);
	}
	wchar_t sum[80];
	sha256_of(path, sum, _countof(sum));
	wchar_t line[1200];
	swprintf_s(line, _countof(line), L"%ls %ls  %lld bytes", ver[0] ? ver : L"-",
	           sum[0] ? sum : L"(no hash)", (long long)sz.QuadPart);
	out("%-22s %ls", label, line);
}

static void
reg_str(HKEY hive, const wchar_t *key, const wchar_t *name, wchar_t *outbuf, DWORD cap,
        DWORD view)
{
	DWORD n = cap;
	outbuf[0] = 0;
	HKEY k;
	if (RegOpenKeyExW(hive, key, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS) return;
	if (RegQueryValueExW(k, name, NULL, NULL, (BYTE *)outbuf, &n) != ERROR_SUCCESS) outbuf[0] = 0;
	RegCloseKey(k);
}

static DWORD
reg_dword(HKEY hive, const wchar_t *key, const wchar_t *name, DWORD view)
{
	DWORD val = 0, sz = sizeof(val), type = 0;
	HKEY k;
	if (RegOpenKeyExW(hive, key, 0, KEY_QUERY_VALUE | view, &k) != ERROR_SUCCESS) return 0;
	if (RegQueryValueExW(k, name, NULL, &type, (BYTE *)&val, &sz) != ERROR_SUCCESS ||
	    type != REG_DWORD)
		val = 0;
	RegCloseKey(k);
	return val;
}

static const wchar_t *
classify(const wchar_t *v)
{
	if (v == NULL || v[0] == 0) return L"unset";
	if (wcsstr(v, L"openxr_hwrx") != NULL || wcsstr(v, L"openxr_monado-dev") != NULL) return L"ours";
	return file_exists(v) ? L"other" : L"MISSING (file gone)";
}

/* --------------------------------------------------------------- sections */

static void
sec_system(void)
{
	banner("1. 系统");

	wchar_t buf[1024];
	DWORD cap = sizeof(buf);
	buf[0] = 0;

	typedef LONG(WINAPI * RtlGetVersion_t)(PRTL_OSVERSIONINFOW);
	HMODULE nt = GetModuleHandleW(L"ntdll.dll");
	RtlGetVersion_t rgv = (RtlGetVersion_t)(void *)GetProcAddress(nt, "RtlGetVersion");
	if (rgv != NULL) {
		RTL_OSVERSIONINFOW vi;
		ZeroMemory(&vi, sizeof(vi));
		vi.dwOSVersionInfoSize = sizeof(vi);
		if (rgv(&vi) == 0) {
			wchar_t disp[128] = L"";
			reg_str(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
			        L"DisplayVersion", disp, sizeof(disp), KEY_WOW64_64KEY);
			DWORD ubr = reg_dword(HKEY_LOCAL_MACHINE,
			                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"UBR",
			                      KEY_WOW64_64KEY);
			swprintf_s(buf, _countof(buf), L"%lu.%lu.%lu  (build %lu, %ls, UBR %lu)",
			           vi.dwMajorVersion, vi.dwMinorVersion, vi.dwBuildNumber, vi.dwBuildNumber,
			           disp, ubr);
			out_kv("Windows", buf);
		}
	}

	wchar_t cpu[256] = L"";
	reg_str(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
	        L"ProcessorNameString", cpu, sizeof(cpu), KEY_WOW64_64KEY);
	out_kv("CPU", cpu);

	MEMORYSTATUSEX ms;
	ms.dwLength = sizeof(ms);
	if (GlobalMemoryStatusEx(&ms)) {
		swprintf_s(buf, _countof(buf), L"%.1f GB (%.0f%% in use)", ms.ullTotalPhys / 1073741824.0,
		           (double)ms.dwMemoryLoad);
		out_kv("RAM", buf);
	}

	/* Every display adapter the driver class key knows about; the DXGI name is
	 * added below where it belongs to the device we actually create. */
	HKEY k;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
	                  L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}",
	                  0, KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS, &k) == ERROR_SUCCESS) {
		/* Two GPU instances already look identical here; a machine with virtual
		 * display adapters can carry hundreds of stale driver-store entries.
		 * Print each distinct adapter/driver once and cap the list. */
		wchar_t seen[16][600];
		int nseen = 0;
		wchar_t sub[64];
		for (DWORD i = 0; RegEnumKeyW(k, i, sub, _countof(sub)) == ERROR_SUCCESS; i++) {
			HKEY a;
			if (RegOpenKeyExW(k, sub, 0, KEY_QUERY_VALUE, &a) != ERROR_SUCCESS) continue;
			wchar_t desc[256] = L"", drv[64] = L"", date[64] = L"";
			DWORD n = sizeof(desc);
			RegQueryValueExW(a, L"DriverDesc", NULL, NULL, (BYTE *)desc, &n);
			n = sizeof(drv);
			RegQueryValueExW(a, L"DriverVersion", NULL, NULL, (BYTE *)drv, &n);
			n = sizeof(date);
			RegQueryValueExW(a, L"DriverDate", NULL, NULL, (BYTE *)date, &n);
			RegCloseKey(a);
			if (desc[0] == 0) continue;
			swprintf_s(buf, _countof(buf), L"%ls  driver %ls  (%ls)", desc, drv, date);
			int dup = 0;
			for (int s = 0; s < nseen; s++) {
				if (_wcsicmp(seen[s], buf) == 0) {
					dup = 1;
					break;
				}
			}
			if (dup) continue;
			if (nseen >= 16) continue;
			wcscpy_s(seen[nseen], _countof(seen[nseen]), buf);
			nseen++;
			out_kv("GPU (driver store)", buf);
		}
		RegCloseKey(k);
	}
}

static void
sec_d3d(void)
{
	banner("2. D3D11（应用最常用的图形路径）");

	ID3D11Device *dev = NULL;
	D3D_FEATURE_LEVEL got = (D3D_FEATURE_LEVEL)0;
	const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
	                                  D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
	HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want,
	                               _countof(want), D3D11_SDK_VERSION, &dev, &got, NULL);
	if (FAILED(hr)) {
		out_kv("D3D11 device", L"FAILED to create (no GPU / driver problem)");
		return;
	}
	wchar_t fl[32];
	switch (got) {
	case D3D_FEATURE_LEVEL_11_1: wcscpy_s(fl, _countof(fl), L"11_1"); break;
	case D3D_FEATURE_LEVEL_11_0: wcscpy_s(fl, _countof(fl), L"11_0"); break;
	case D3D_FEATURE_LEVEL_10_1: wcscpy_s(fl, _countof(fl), L"10_1"); break;
	case D3D_FEATURE_LEVEL_10_0: wcscpy_s(fl, _countof(fl), L"10_0"); break;
	default: wcscpy_s(fl, _countof(fl), L"<10_0"); break;
	}
	IDXGIDevice *dxdev = NULL;
	wchar_t line[512];
	wcscpy_s(line, _countof(line), fl);
	if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxdev)) &&
	    dxdev != NULL) {
		IDXGIAdapter *ad = NULL;
		if (SUCCEEDED(IDXGIDevice_GetAdapter(dxdev, &ad)) && ad != NULL) {
			DXGI_ADAPTER_DESC d;
			if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &d))) {
				swprintf_s(line, _countof(line), L"%ls  (%ls, VRAM %.1f GB)", fl, d.Description,
				           d.DedicatedVideoMemory / 1073741824.0);
			}
			IDXGIAdapter_Release(ad);
		}
		IDXGIDevice_Release(dxdev);
	}
	out_kv("D3D11 device", line);
	ID3D11Device_Release(dev);
}

static void
sec_openxr(void)
{
	banner("3. OpenXR 默认运行时（谁会被 Steam 直接启动的游戏当成运行时）");

	wchar_t v64[600], v32[600];
	reg_str(HKEY_LOCAL_MACHINE, OXR_KEY, L"ActiveRuntime", v64, sizeof(v64), KEY_WOW64_64KEY);
	reg_str(HKEY_LOCAL_MACHINE, OXR_KEY, L"ActiveRuntime", v32, sizeof(v32), KEY_WOW64_32KEY);

	wchar_t line[1400];
	swprintf_s(line, _countof(line), L"%ls  [%ls]", v64[0] ? v64 : L"(unset)", classify(v64));
	out("%-22s %ls", "64-bit view", line);
	swprintf_s(line, _countof(line), L"%ls  [%ls]", v32[0] ? v32 : L"(unset)", classify(v32));
	out("%-22s %ls", "32-bit view (WOW64)", line);

	wchar_t hkcu[600];
	reg_str(HKEY_CURRENT_USER, OXR_KEY, L"ActiveRuntime", hkcu, sizeof(hkcu), KEY_WOW64_64KEY);
	if (hkcu[0] != 0)
		out("%-22s %ls  [set, but the loader only reads HKLM - ignored]", "HKCU (ignored)", hkcu);

	if (wcscmp(v64, v32) != 0) out("%-22s YES - a 32-bit game and a 64-bit game differ", "views disagree");
	else out("%-22s no", "views disagree");

	wchar_t envbuf[600];
	DWORD n = GetEnvironmentVariableW(L"XR_RUNTIME_JSON", envbuf, _countof(envbuf));
	out("%-22s %ls", "XR_RUNTIME_JSON",
	    (n > 0 && n < _countof(envbuf)) ? envbuf : L"(not set)");
	if (n > 0) out("%-22s it wins over the registry, and an elevated process drops it",
	               "note");
}

static void
sec_layers(void)
{
	banner("4. OpenXR API 层（顺序 / 白名单 / 真的加载了吗）");

	wchar_t envbuf[2048];
	DWORD n = GetEnvironmentVariableW(L"XR_API_LAYER_PATH", envbuf, _countof(envbuf));
	out("%-22s %ls", "XR_API_LAYER_PATH", (n > 0 && n < _countof(envbuf)) ? envbuf : L"(not set)");
	n = GetEnvironmentVariableW(L"XR_ENABLE_API_LAYERS", envbuf, _countof(envbuf));
	out("%-22s %ls", "XR_ENABLE_API_LAYERS", (n > 0 && n < _countof(envbuf)) ? envbuf : L"(not set)");
	n = GetEnvironmentVariableW(L"XR_DISABLE_API_LAYERS", envbuf, _countof(envbuf));
	out("%-22s %ls", "XR_DISABLE_API_LAYERS", (n > 0 && n < _countof(envbuf)) ? envbuf : L"(not set)");

	struct
	{
		HKEY hive;
		const wchar_t *label;
	} hives[] = {{HKEY_LOCAL_MACHINE, L"HKLM"}, {HKEY_CURRENT_USER, L"HKCU"}};
	int found = 0;
	for (int h = 0; h < 2; h++) {
		HKEY k;
		wchar_t sub[300];
		swprintf_s(sub, _countof(sub), L"%ls\\ApiLayers\\Implicit", OXR_KEY);
		if (RegOpenKeyExW(hives[h].hive, sub, 0, KEY_QUERY_VALUE | KEY_ENUMERATE_SUB_KEYS, &k)
		    != ERROR_SUCCESS) continue;
		wchar_t name[1024];
		DWORD idx = 0;
		for (;; idx++) {
			DWORD nlen = _countof(name);
			DWORD type = 0, data = 0, dlen = sizeof(data);
			LONG rc = RegEnumValueW(k, idx, name, &nlen, NULL, &type, (BYTE *)&data, &dlen);
			if (rc != ERROR_SUCCESS) break;
			found++;
			out("%-22s %ls  enabled=%lu  file=%ls", hives[h].label, name, data,
			    file_exists(name) ? L"present" : L"MISSING");
		}
		RegCloseKey(k);
	}
	if (found == 0) out("%-22s none registered (nothing between the app and us)", "implicit layers");

	wchar_t ours[600];
	swprintf_s(ours, _countof(ours), L"%ls\\hwrx-layer.json", g_root);
	out("%-22s %ls", "hwrx-layer.json in this copy", file_exists(ours) ? L"present" : L"absent");
	out("%-22s implicit layers have no defined order; if two conflict, disable one",
	    "ordering note");
}

static void
sec_live(void)
{
	banner("5. 现场状态（进程 / 运行时心跳 / 共享内存）");

	struct
	{
		const wchar_t *exe;
		const char *label;
	} procs[] = {
	    {L"monado-service.exe", "monado-service"},
	    {L"posehost.exe", "posehost"},
	    {L"hwrx-desktop.exe", "hwrx-desktop"},
	    {L"hwrx-overlay.exe", "hwrx-overlay"},
	    {L"hwrx-panel.exe", "hwrx-panel"},
	    {L"hwrx-switch.exe", "hwrx-switch"},
	    {L"hwrx-3dof.exe", "hwrx-3dof"},
	    {L"HwPCVRAssistant.exe", "official assistant"},
	};
	HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	for (size_t i = 0; i < _countof(procs); i++) {
		DWORD pid = 0;
		if (snap != INVALID_HANDLE_VALUE) {
			PROCESSENTRY32W pe;
			ZeroMemory(&pe, sizeof(pe));
			pe.dwSize = sizeof(pe);
			if (Process32FirstW(snap, &pe)) {
				do {
					if (_wcsicmp(pe.szExeFile, procs[i].exe) == 0) {
						pid = pe.th32ProcessID;
						break;
					}
				} while (Process32NextW(snap, &pe));
			}
		}
		if (pid != 0) out("%-22s running, pid %lu", procs[i].label, (unsigned long)pid);
		else out("%-22s not running", procs[i].label);
	}
	if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);

	struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
	if (ctrl == NULL) {
		out("%-22s not present (runtime not started, or already gone)", "control block");
	} else {
		struct hwrx_shm_state st;
		if (hwrx_shm_state_read(ctrl, &st)) {
			DWORD now = GetTickCount();
			long age = (long)(now - st.runtime_tick_ms);
			out("%-22s %lu ms ago%s", "runtime heartbeat", (unsigned long)(age < 0 ? 0 : age),
			    (age < 0 || age > 3000) ? "  <-- STALE (runtime poll stalled)" : "");
			out("%-22s %s", "main app visible", st.main_app_visible ? "yes" : "no");
			out("%-22s %.1f mm", "IPD (live)", (double)st.ipd_mm);
			out("%-22s %s", "controller profile",
			    st.ctrl_profile == 0 ? "0 Touch (oculus/touch_controller)"
			                         : "1 Generic (khr/generic_controller)");
			out("%-22s calib=%d passthrough=%d recenter_gen=%lu", "state",
			    st.calib_active, st.passthrough, (unsigned long)st.recenter_gen);
		} else {
			out("%-22s header ok but fields unreadable (seqlock busy)", "control block");
		}
	}
}

static void
sec_files(void)
{
	banner("6. 本副本的二进制（版本 + SHA256，核对安装是否完整）");

	wchar_t p[MAX_PATH * 2];
	struct
	{
		const wchar_t *rel;
		const wchar_t *alt; /* package layout (tools\x.exe) or runtime\posehost.exe */
		const char *label;
		int optional;       /* dev-tree only: do not print a missing line in a package */
	} items[] = {
	    {L"runtime\\openxr_monado.dll", NULL, "openxr_monado.dll", 0},
	    {L"runtime\\monado-service.exe", NULL, "monado-service.exe", 0},
	    {L"build\\src\\xrt\\targets\\service\\monado-service.exe", NULL,
	     "monado-service (dev build)", 1},
	    {L"build\\src\\xrt\\targets\\openxr\\openxr_monado.dll", NULL, "openxr_monado.dll (dev)", 1},
	    {L"runtime\\openxr_hwrx.json", NULL, "openxr_hwrx.json", 0},
	    {L"tools\\panel\\hwrx-panel.exe", L"tools\\hwrx-panel.exe", "hwrx-panel.exe", 0},
	    {L"tools\\switch\\hwrx-switch.exe", L"tools\\hwrx-switch.exe", "hwrx-switch.exe", 0},
	    {L"tools\\overlay\\hwrx-overlay.exe", L"tools\\hwrx-overlay.exe", "hwrx-overlay.exe", 0},
	    {L"tools\\desktop\\hwrx-desktop.exe", L"tools\\hwrx-desktop.exe", "hwrx-desktop.exe", 0},
	    {L"tools\\3dof\\hwrx-3dof.exe", NULL, "hwrx-3dof.exe", 0},
	    {L"tools\\watch\\hwrx-watch.exe", L"tools\\hwrx-watch.exe", "hwrx-watch.exe", 0},
	    {L"tools\\fusion\\hwrx-fusion.exe", L"tools\\hwrx-fusion.exe", "hwrx-fusion.exe", 0},
	    {L"fakehost\\posehost.exe", L"runtime\\posehost.exe", "posehost.exe", 0},
	    {L"tools\\selfcheck\\hwrx-selfcheck.exe", L"tools\\hwrx-selfcheck.exe", "hwrx-selfcheck.exe",
	     0},
	    {L"uninstall.exe", NULL, "uninstall.exe", 0},
	    {L"hwrx.config.json", NULL, "hwrx.config.json", 0},
	};
	for (size_t i = 0; i < _countof(items); i++) {
		swprintf_s(p, _countof(p), L"%ls\\%ls", g_root, items[i].rel);
		if (!file_exists(p) && items[i].alt != NULL) {
			swprintf_s(p, _countof(p), L"%ls\\%ls", g_root, items[i].alt);
		}
		if (!file_exists(p) && items[i].optional) continue;
		report_file(p, items[i].label);
	}

	/* The vendor side: the assistant and the HMD DLL this runtime borrows. */
	wchar_t adir[600];
	adir[0] = 0;
	swprintf_s(p, _countof(p), L"%ls\\assistant_dir.txt", g_root);
	if (file_exists(p)) {
		FILE *f = _wfopen(p, L"rb");
		if (f != NULL) {
			char buf[512];
			size_t got = fread(buf, 1, sizeof(buf) - 1, f);
			fclose(f);
			buf[got] = 0;
			for (size_t i = 0; i < got; i++)
				if (buf[i] == '\r' || buf[i] == '\n') { buf[i] = 0; break; }
			MultiByteToWideChar(CP_UTF8, 0, buf, -1, adir, _countof(adir));
		}
	}
	if (adir[0] != 0) {
		swprintf_s(p, _countof(p), L"%ls\\HwPCVRAssistant.exe", adir);
		report_file(p, "official assistant");
		swprintf_s(p, _countof(p), L"%ls\\Hmd.dll", adir);
		report_file(p, "Hmd.dll (vendor)");
	} else {
		out("%-22s (assistant_dir.txt missing)", "official assistant");
	}
}

static void
sec_config(void)
{
	banner("7. hwrx.config.json（当前生效的配置原文）");
	wchar_t p[MAX_PATH * 2];
	swprintf_s(p, _countof(p), L"%ls\\hwrx.config.json", g_root);
	if (!file_exists(p)) {
		out("(no hwrx.config.json next to this copy)");
		return;
	}
	FILE *f = _wfopen(p, L"rb");
	if (f == NULL) {
		out("(cannot read)");
		return;
	}
	char buf[8192];
	size_t got = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[got] = 0;
	char *line = buf;
	int shown = 0;
	while (line != NULL && *line != 0 && shown < 120) {
		char *nl = strchr(line, '\n');
		if (nl != NULL) *nl = 0;
		size_t len = strlen(line);
		if (len > 0 && line[len - 1] == '\r') line[len - 1] = 0;
		out("  %s", line);
		shown++;
		line = (nl != NULL) ? nl + 1 : NULL;
	}
}

static void
sec_logs(void)
{
	banner("8. 最近的日志（各取尾部 15 行）");
	const wchar_t *logs[] = {L"panel_guard.log", L"openxr_target.log", L"hwrx_switch.log",
	                         L"hwrx-switch.log", L"watch.log"};
	int any = 0;
	for (size_t i = 0; i < _countof(logs); i++) {
		wchar_t p[MAX_PATH * 2];
		swprintf_s(p, _countof(p), L"%ls\\%ls", g_root, logs[i]);
		if (!file_exists(p)) continue;
		any++;
		out("");
		out("--- %ls ---", logs[i]);
		FILE *f = _wfopen(p, L"rb");
		if (f == NULL) continue;
		fseek(f, 0, SEEK_END);
		long sz = ftell(f);
		long start = sz > 65536 ? sz - 65536 : 0;
		fseek(f, start, SEEK_SET);
		static char buf[65536 + 1];
		size_t got = fread(buf, 1, 65536, f);
		fclose(f);
		buf[got] = 0;
		/* Keep only the last 15 lines. */
		char *lines[4096];
		int nlines = 0;
		char *p2 = buf;
		while (p2 != NULL && *p2 != 0 && nlines < 4096) {
			lines[nlines++] = p2;
			char *nl = strchr(p2, '\n');
			if (nl == NULL) break;
			*nl = 0;
			size_t len = strlen(p2);
			if (len > 0 && p2[len - 1] == '\r') p2[len - 1] = 0;
			p2 = nl + 1;
		}
		int from = nlines > 15 ? nlines - 15 : 0;
		for (int k = from; k < nlines; k++) out("  %s", lines[k]);
	}
	if (any == 0) out("(no log files next to this copy)");
}

static void
sec_frametime(void)
{
	banner("9. 帧时间 / 延迟基线");
	out("本报告不采集帧时间：它需要真实会话（眼镜 + 应用）。采集方法（README 4.4）：");
	out("  1) 固定内容：hello_xr 或同一款 pace 类应用，同一场景同一时长；");
	out("  2) 四组组合各跑一遍：3DoF / 6DoF x 超采样 1.0 / 2.0，另加一档 1.5；");
	out("  3) 每组记录：合成 FPS 均值与 1% low、GPU 合成耗时、CPU 提交耗时、掉帧数；");
	out("  4) 同一台机器同一驱动才可比，换驱动要重测。");
	out("CTS 只能证明“对”，这张表才能证明“快”，发版前请补一版。");
}

static void
sec_footer(void)
{
	banner("10. 怎么用这份报告");
	out("发 issue 时整个文件贴上去即可：路径已替换为 %%USERPROFILE%%，机器名替换为");
	out("%%COMPUTERNAME%%，不含序列号、不含 IP、不含账号。");
	out("");
	out("判读顺序：");
	out("  1) 第 3 节 64/32 视图是否都是 ours；不是或 MISSING -> 控制中心点“恢复为 VRGlass”");
	out("  2) 两视图不一致 -> 32 位应用与 64 位应用在用不同的运行时");
	out("  3) 第 5 节 heartbeat STALE -> 运行时轮询卡住，先看第 8 节日志");
	out("  4) 第 4 节出现 MISSING 的层 -> 那个层被卸载但注册项还在，禁用或删掉它");
	out("  5) 第 2 节 feature level < 11_0 -> 该机器跑不动多数 OpenXR 内容");
}

int WINAPI
wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show)
{
	(void)inst;
	(void)prev;
	(void)cmdline;
	(void)show;

	/* A GUI-subsystem exe so the control centre can start it without a console
	 * flashing up; when a human runs it from a shell, borrow that console. */
	if (AttachConsole(ATTACH_PARENT_PROCESS)) {
		g_console = 1;
		FILE *f = NULL;
		freopen_s(&f, "CONOUT$", "w", stdout);
	}

	DWORD n = GetEnvironmentVariableA("USERPROFILE", g_user, (DWORD)sizeof(g_user));
	if (n == 0 || n >= sizeof(g_user)) g_user[0] = 0;
	n = GetEnvironmentVariableA("COMPUTERNAME", g_comp, (DWORD)sizeof(g_comp));
	if (n == 0 || n >= sizeof(g_comp)) g_comp[0] = 0;

	resolve_root();

	wchar_t path[MAX_PATH * 2];
	swprintf_s(path, _countof(path), L"%ls\\hwrx_selfcheck.txt", g_root);
	g_f = _wfopen(path, L"wb");
	if (g_f != NULL) {
		/* UTF-8 BOM so Notepad and every issue tracker agree on the encoding. */
		fputs("\xEF\xBB\xBF", g_f);
	}

	SYSTEMTIME st;
	GetLocalTime(&st);
	out("HUAWEI XR (HWvrglass Runtime) 自检报告");
	out("生成时间 %04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
	    st.wMinute, st.wSecond);
	out("安装根目录 %ls", g_root);

	sec_system();
	sec_d3d();
	sec_openxr();
	sec_layers();
	sec_live();
	sec_files();
	sec_config();
	sec_logs();
	sec_frametime();
	sec_footer();

	if (g_f != NULL) fclose(g_f);
	if (g_console) {
		FreeConsole();
	} else {
		/* Started from the panel or a shortcut: open the report, that is the
		 * whole point of the button. */
		ShellExecuteW(NULL, L"open", L"notepad.exe", path, NULL, SW_SHOWNORMAL);
	}
	return 0;
}
