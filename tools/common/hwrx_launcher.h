// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Shared launcher helpers for the control centre and the VR main menu.
 *
 * Shortcuts live in <runtime root>\hwrx.desktop.state.launcher (one UTF-8 path
 * per line) so the installer's "hwrx.desktop.state*" personal-settings backup
 * keeps them across upgrades.  The active GPU ICD is written by
 * run_runtime.ps1 to hwrx.active_gpu.txt and read here at launch time; only
 * the launched child receives the matching Vulkan environment block, neither
 * the parent process nor the user/system environment is modified.
 */
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <commdlg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define HWRX_LAUNCHER_MAX 64
#define HWRX_LAUNCHER_PATH_MAX 1024

struct hwrx_launcher_entry
{
	wchar_t path[HWRX_LAUNCHER_PATH_MAX];
	wchar_t name[260];
};

static bool
hwrx_launcher_wide_from_acp(const char *s, wchar_t *out, int cap)
{
	if (s == NULL || out == NULL || cap <= 0) {
		return false;
	}
	out[0] = 0;
	int n = MultiByteToWideChar(CP_ACP, 0, s, -1, out, cap);
	if (n <= 0) {
		out[0] = 0;
		return false;
	}
	return true;
}

static bool
hwrx_launcher_state_w(const char *state_path, wchar_t *out, int cap)
{
	return hwrx_launcher_wide_from_acp(state_path, out, cap);
}

static bool
hwrx_launcher_leaf_file(const wchar_t *state_path, const wchar_t *leaf, wchar_t *out, int cap)
{
	if (state_path == NULL || leaf == NULL || out == NULL || cap <= 0) {
		return false;
	}
	out[0] = 0;
	wchar_t tmp[1200];
	wcsncpy_s(tmp, _countof(tmp), state_path, _TRUNCATE);
	wchar_t *slash = wcsrchr(tmp, L'\\');
	wchar_t *fwd = wcsrchr(tmp, L'/');
	if (fwd != NULL && (slash == NULL || fwd > slash)) {
		slash = fwd;
	}
	if (slash == NULL) {
		wcsncpy_s(out, cap, leaf, _TRUNCATE);
		return true;
	}
	slash[1] = 0;
	if (wcslen(tmp) + wcslen(leaf) >= (size_t)cap) {
		out[0] = 0;
		return false;
	}
	wcscat_s(out, cap, tmp);
	wcscat_s(out, cap, leaf);
	return true;
}

static bool
hwrx_launcher_state_to_launcher_file(const wchar_t *state_path, wchar_t *out, int cap)
{
	return hwrx_launcher_leaf_file(state_path, L"hwrx.desktop.state.launcher", out, cap);
}

static bool
hwrx_launcher_state_to_active_file(const wchar_t *state_path, wchar_t *out, int cap)
{
	return hwrx_launcher_leaf_file(state_path, L"hwrx.active_gpu.txt", out, cap);
}

static bool
hwrx_launcher_state_to_config_file(const wchar_t *state_path, wchar_t *out, int cap)
{
	return hwrx_launcher_leaf_file(state_path, L"hwrx.config.json", out, cap);
}

static bool
hwrx_launcher_read_bytes(const wchar_t *file, char **out, size_t *out_len)
{
	*out = NULL;
	*out_len = 0;
	HANDLE h = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
	                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	LARGE_INTEGER sz;
	if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 1024 * 1024) {
		CloseHandle(h);
		return false;
	}
	size_t n = (size_t)sz.QuadPart;
	char *buf = (char *)malloc(n + 1);
	if (buf == NULL) {
		CloseHandle(h);
		return false;
	}
	size_t got = 0;
	while (got < n) {
		DWORD chunk = 0;
		if (!ReadFile(h, buf + got, (DWORD)(n - got), &chunk, NULL) || chunk == 0) {
			break;
		}
		got += chunk;
	}
	CloseHandle(h);
	buf[got] = 0;
	if (got >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
	    (unsigned char)buf[2] == 0xBF) {
		memmove(buf, buf + 3, got - 2);
		got -= 3;
	}
	*out = buf;
	*out_len = got;
	return true;
}

static void
hwrx_launcher_trim_w(wchar_t *s)
{
	if (s == NULL) {
		return;
	}
	wchar_t *p = s;
	while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') {
		p++;
	}
	if (p != s) {
		memmove(s, p, (wcslen(p) + 1) * sizeof(wchar_t));
	}
	size_t n = wcslen(s);
	while (n > 0 && (s[n - 1] == L' ' || s[n - 1] == L'\t' || s[n - 1] == L'\r' || s[n - 1] == L'\n')) {
		s[--n] = 0;
	}
}

static void
hwrx_launcher_trim_a(char *s)
{
	if (s == NULL) {
		return;
	}
	char *p = s;
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
		p++;
	}
	if (p != s) {
		memmove(s, p, strlen(p) + 1);
	}
	size_t n = strlen(s);
	while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
		s[--n] = 0;
	}
}

/* Read compositor.compat_mode from the hwrx.config.json next to the state file.
 * Only this single boolean is needed by the launcher so it can pass the
 * compatibility switch to the child process immediately, without requiring a
 * runtime restart first. Missing/malformed config keeps the strict default. */
static bool
hwrx_launcher_config_compat_mode(const wchar_t *state_path)
{
	wchar_t cfg[1200];
	if (!hwrx_launcher_state_to_config_file(state_path, cfg, _countof(cfg))) {
		return false;
	}
	char *buf = NULL;
	size_t len = 0;
	if (!hwrx_launcher_read_bytes(cfg, &buf, &len) || buf == NULL) {
		return false;
	}
	bool on = false;
	char *sec = strstr(buf, "\"compositor\"");
	if (sec != NULL) {
		char *key = strstr(sec, "\"compat_mode\"");
		if (key != NULL) {
			char *colon = strchr(key, ':');
			if (colon != NULL) {
				char *v = colon + 1;
				while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') {
					v++;
				}
				if (strncmp(v, "true", 4) == 0 || *v == '1') {
					on = true;
				}
			}
		}
	}
	free(buf);
	return on;
}

static void
hwrx_launcher_make_name(const wchar_t *path, wchar_t *name, int cap)
{
	if (name == NULL || cap <= 0) {
		return;
	}
	name[0] = 0;
	if (path == NULL) {
		return;
	}
	const wchar_t *base = path;
	const wchar_t *s = wcsrchr(path, L'\\');
	if (s != NULL) {
		base = s + 1;
	}
	const wchar_t *f = wcsrchr(path, L'/');
	if (f != NULL && f + 1 > base) {
		base = f + 1;
	}
	wcsncpy_s(name, cap, base, _TRUNCATE);
	wchar_t *dot = wcsrchr(name, L'.');
	if (dot != NULL && dot != name) {
		*dot = 0;
	}
	if (name[0] == 0) {
		wcsncpy_s(name, cap, path, _TRUNCATE);
	}
}

static bool
hwrx_launcher_supported_path(const wchar_t *path)
{
	if (path == NULL || path[0] == 0) {
		return false;
	}
	const wchar_t *ext = wcsrchr(path, L'.');
	if (ext == NULL) {
		return false;
	}
	return _wcsicmp(ext, L".exe") == 0 || _wcsicmp(ext, L".lnk") == 0;
}

static int
hwrx_launcher_load(const wchar_t *file, struct hwrx_launcher_entry *out, int max)
{
	if (file == NULL || out == NULL || max <= 0) {
		return 0;
	}
	char *buf = NULL;
	size_t len = 0;
	if (!hwrx_launcher_read_bytes(file, &buf, &len)) {
		return 0;
	}
	int n = 0;
	char *p = buf;
	while (*p != 0 && n < max) {
		char *eol = strchr(p, '\n');
		if (eol != NULL) {
			*eol = 0;
		}
		hwrx_launcher_trim_a(p);
		if (p[0] != 0 && p[0] != '#') {
			wchar_t wpath[HWRX_LAUNCHER_PATH_MAX];
			int wn = MultiByteToWideChar(CP_UTF8, 0, p, -1, wpath, HWRX_LAUNCHER_PATH_MAX);
			if (wn > 0) {
				bool dup = false;
				for (int i = 0; i < n; i++) {
					if (_wcsicmp(out[i].path, wpath) == 0) {
						dup = true;
						break;
					}
				}
				if (!dup) {
					wcsncpy_s(out[n].path, HWRX_LAUNCHER_PATH_MAX, wpath, _TRUNCATE);
					hwrx_launcher_make_name(out[n].path, out[n].name, 260);
					n++;
				}
			}
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	free(buf);
	return n;
}

static bool
hwrx_launcher_save(const wchar_t *file, const struct hwrx_launcher_entry *items, int n)
{
	if (file == NULL || items == NULL || n < 0) {
		return false;
	}
	wchar_t tmp[1200];
	swprintf_s(tmp, _countof(tmp), L"%ls.%lu.tmp", file, (unsigned long)GetCurrentProcessId());
	HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool ok = true;
	for (int i = 0; i < n && ok; i++) {
		char utf8[HWRX_LAUNCHER_PATH_MAX * 3];
		int m = WideCharToMultiByte(CP_UTF8, 0, items[i].path, -1, utf8, sizeof(utf8), NULL, NULL);
		if (m <= 0) {
			ok = false;
			break;
		}
		DWORD written = 0;
		if (!WriteFile(h, utf8, (DWORD)(m - 1), &written, NULL) || written != (DWORD)(m - 1) ||
		    !WriteFile(h, "\r\n", 2, &written, NULL) || written != 2) {
			ok = false;
		}
	}
	CloseHandle(h);
	if (!ok) {
		DeleteFileW(tmp);
		return false;
	}
	for (int attempt = 0; attempt < 50; attempt++) {
		if (MoveFileExW(tmp, file, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
			return true;
		}
		DWORD e = GetLastError();
		if (e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED && e != ERROR_LOCK_VIOLATION) {
			break;
		}
		Sleep(5);
	}
	DeleteFileW(tmp);
	return false;
}

static bool
hwrx_launcher_add_path_w(const wchar_t *state_path, const wchar_t *path, wchar_t *err, int errcap)
{
	if (err != NULL && errcap > 0) {
		err[0] = 0;
	}
	wchar_t file[1200];
	if (!hwrx_launcher_state_to_launcher_file(state_path, file, _countof(file))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法确定启动器配置目录", _TRUNCATE);
		}
		return false;
	}
	if (!hwrx_launcher_supported_path(path)) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"只支持 .exe 或 .lnk 程序", _TRUNCATE);
		}
		return false;
	}
	wchar_t full[HWRX_LAUNCHER_PATH_MAX];
	DWORD got = GetFullPathNameW(path, _countof(full), full, NULL);
	if (got == 0 || got >= _countof(full)) {
		wcsncpy_s(full, _countof(full), path, _TRUNCATE);
	}
	DWORD attr = GetFileAttributesW(full);
	if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"文件不存在或不可访问", _TRUNCATE);
		}
		return false;
	}
	struct hwrx_launcher_entry items[HWRX_LAUNCHER_MAX];
	int n = hwrx_launcher_load(file, items, HWRX_LAUNCHER_MAX);
	for (int i = 0; i < n; i++) {
		if (_wcsicmp(items[i].path, full) == 0) {
			return true; /* already present */
		}
	}
	if (n >= HWRX_LAUNCHER_MAX) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"启动器条目已满（最多 64 个）", _TRUNCATE);
		}
		return false;
	}
	wcsncpy_s(items[n].path, HWRX_LAUNCHER_PATH_MAX, full, _TRUNCATE);
	hwrx_launcher_make_name(items[n].path, items[n].name, 260);
	n++;
	if (!hwrx_launcher_save(file, items, n)) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"保存启动器配置失败", _TRUNCATE);
		}
		return false;
	}
	return true;
}

static bool
hwrx_launcher_add_path(const char *state_path, const wchar_t *path, wchar_t *err, int errcap)
{
	wchar_t state_w[1200];
	if (!hwrx_launcher_state_w(state_path, state_w, _countof(state_w))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法确定启动器配置路径", _TRUNCATE);
		}
		return false;
	}
	return hwrx_launcher_add_path_w(state_w, path, err, errcap);
}

static bool
hwrx_launcher_remove_index_w(const wchar_t *state_path, int idx, wchar_t *err, int errcap)
{
	if (err != NULL && errcap > 0) {
		err[0] = 0;
	}
	wchar_t file[1200];
	if (!hwrx_launcher_state_to_launcher_file(state_path, file, _countof(file))) {
		return false;
	}
	struct hwrx_launcher_entry items[HWRX_LAUNCHER_MAX];
	int n = hwrx_launcher_load(file, items, HWRX_LAUNCHER_MAX);
	if (idx < 0 || idx >= n) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"条目不存在", _TRUNCATE);
		}
		return false;
	}
	for (int i = idx; i + 1 < n; i++) {
		items[i] = items[i + 1];
	}
	n--;
	if (!hwrx_launcher_save(file, items, n)) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"保存启动器配置失败", _TRUNCATE);
		}
		return false;
	}
	return true;
}

static bool
hwrx_launcher_remove_index(const char *state_path, int idx, wchar_t *err, int errcap)
{
	wchar_t state_w[1200];
	if (!hwrx_launcher_state_w(state_path, state_w, _countof(state_w))) {
		return false;
	}
	return hwrx_launcher_remove_index_w(state_w, idx, err, errcap);
}

static bool
hwrx_launcher_read_active_icd_pair_from(const wchar_t *file,
                                        wchar_t *icd64,
                                        int cap64,
                                        wchar_t *icd32,
                                        int cap32)
{
	if (icd64 != NULL && cap64 > 0) {
		icd64[0] = 0;
	}
	if (icd32 != NULL && cap32 > 0) {
		icd32[0] = 0;
	}
	char *buf = NULL;
	size_t len = 0;
	if (!hwrx_launcher_read_bytes(file, &buf, &len)) {
		return false;
	}
	char *p = buf;
	while (*p != 0) {
		char *eol = strchr(p, '\n');
		if (eol != NULL) {
			*eol = 0;
		}
		hwrx_launcher_trim_a(p);
		bool is64 = strncmp(p, "icd=", 4) == 0;
		bool is32 = strncmp(p, "icd32=", 6) == 0;
		if (is64 || is32) {
			wchar_t w[HWRX_LAUNCHER_PATH_MAX];
			if (MultiByteToWideChar(CP_UTF8, 0, p + (is64 ? 4 : 6), -1, w, _countof(w)) > 0) {
				hwrx_launcher_trim_w(w);
				DWORD attr = w[0] ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
				if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
					if (is64 && icd64 != NULL && cap64 > 0) {
						wcsncpy_s(icd64, cap64, w, _TRUNCATE);
					} else if (is32 && icd32 != NULL && cap32 > 0) {
						wcsncpy_s(icd32, cap32, w, _TRUNCATE);
					}
				}
			}
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	free(buf);
	return (icd64 != NULL && cap64 > 0 && icd64[0] != 0) ||
	       (icd32 != NULL && cap32 > 0 && icd32[0] != 0);
}

static bool
hwrx_launcher_read_active_icd_pair(const wchar_t *state_path,
                                   wchar_t *icd64,
                                   int cap64,
                                   wchar_t *icd32,
                                   int cap32)
{
	if (icd64 != NULL && cap64 > 0) {
		icd64[0] = 0;
	}
	if (icd32 != NULL && cap32 > 0) {
		icd32[0] = 0;
	}
	wchar_t file[1200];
	if (hwrx_launcher_state_to_active_file(state_path, file, _countof(file)) &&
	    hwrx_launcher_read_active_icd_pair_from(file, icd64, cap64, icd32, cap32)) {
		return true;
	}
	if (hwrx_launcher_leaf_file(state_path, L"runtime\\hwrx.active_gpu.txt", file, _countof(file)) &&
	    hwrx_launcher_read_active_icd_pair_from(file, icd64, cap64, icd32, cap32)) {
		return true;
	}
	/* Fallback for a runtime started outside run_runtime.ps1: the tools inherit
	 * the runtime's process environment, take its single ICD if it is set. */
	const wchar_t *envs[2] = {L"VK_DRIVER_FILES", L"VK_ICD_FILENAMES"};
	for (int i = 0; i < 2; i++) {
		wchar_t val[2400];
		DWORD n = GetEnvironmentVariableW(envs[i], val, _countof(val));
		if (n == 0 || n >= _countof(val)) {
			continue;
		}
		wchar_t *semi = wcschr(val, L';');
		if (semi != NULL) {
			*semi = 0;
		}
		hwrx_launcher_trim_w(val);
		DWORD attr = val[0] ? GetFileAttributesW(val) : INVALID_FILE_ATTRIBUTES;
		if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
			if (icd64 != NULL && cap64 > 0) {
				wcsncpy_s(icd64, cap64, val, _TRUNCATE);
			}
			return true;
		}
	}
	return false;
}

static bool
hwrx_launcher_read_active_icd(const wchar_t *state_path, wchar_t *icd, int cap)
{
	if (icd == NULL || cap <= 0) {
		return false;
	}
	icd[0] = 0;
	wchar_t icd32[HWRX_LAUNCHER_PATH_MAX];
	return hwrx_launcher_read_active_icd_pair(state_path, icd, cap, icd32, _countof(icd32)) && icd[0] != 0;
}

static bool
hwrx_launcher_is_overridden_env_entry(const wchar_t *entry)
{
	static const wchar_t *names[] = {
	    L"VK_DRIVER_FILES",
	    L"VK_ICD_FILENAMES",
	    L"VK_LOADER_DRIVERS_SELECT",
	    L"VK_ADD_DRIVER_FILES",
	    L"HWRX_COMPAT_MODE",
	};
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		size_t n = wcslen(names[i]);
		if (_wcsnicmp(entry, names[i], n) == 0 && entry[n] == L'=') {
			return true;
		}
	}
	return false;
}

static wchar_t *
hwrx_launcher_build_env_block(const wchar_t *icd, bool compat_mode)
{
	LPWCH env = GetEnvironmentStringsW();
	if (env == NULL) {
		return NULL;
	}
	size_t keep = 0;
	const wchar_t *p = env;
	while (*p != 0) {
		size_t len = wcslen(p);
		if (!hwrx_launcher_is_overridden_env_entry(p)) {
			keep += len + 1;
		}
		p += len + 1;
	}
	size_t icd_len = wcslen(icd);
	const wchar_t *pre3 = L"HWRX_COMPAT_MODE=";
	size_t l3 = wcslen(pre3);
	size_t add = (wcslen(L"VK_DRIVER_FILES=") + icd_len + 1) +
	             (wcslen(L"VK_ICD_FILENAMES=") + icd_len + 1) + (l3 + 2) + 1;
	wchar_t *block = (wchar_t *)malloc((keep + add + 2) * sizeof(wchar_t));
	if (block == NULL) {
		FreeEnvironmentStringsW(env);
		return NULL;
	}
	wchar_t *q = block;
	p = env;
	while (*p != 0) {
		size_t len = wcslen(p);
		if (!hwrx_launcher_is_overridden_env_entry(p)) {
			memcpy(q, p, (len + 1) * sizeof(wchar_t));
			q += len + 1;
		}
		p += len + 1;
	}
	const wchar_t *pre1 = L"VK_DRIVER_FILES=";
		size_t l1 = wcslen(pre1);
	memcpy(q, pre1, l1 * sizeof(wchar_t));
	q += l1;
	memcpy(q, icd, icd_len * sizeof(wchar_t));
	q += icd_len;
	*q++ = 0;
	const wchar_t *pre2 = L"VK_ICD_FILENAMES=";
	size_t l2 = wcslen(pre2);
	memcpy(q, pre2, l2 * sizeof(wchar_t));
	q += l2;
	memcpy(q, icd, icd_len * sizeof(wchar_t));
	q += icd_len;
	*q++ = 0;
	memcpy(q, pre3, l3 * sizeof(wchar_t));
	q += l3;
	*q++ = compat_mode ? L'1' : L'0';
	*q++ = 0;
	*q++ = 0;
	FreeEnvironmentStringsW(env);
	return block;
}

static bool
hwrx_launcher_resolve_lnk(const wchar_t *lnk,
                          wchar_t *exe,
                          int exe_cap,
                          wchar_t *args,
                          int args_cap,
                          wchar_t *workdir,
                          int wd_cap)
{
	exe[0] = 0;
	if (args != NULL && args_cap > 0) {
		args[0] = 0;
	}
	if (workdir != NULL && wd_cap > 0) {
		workdir[0] = 0;
	}
	HRESULT hr_co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	IShellLinkW *sl = NULL;
	HRESULT hr = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&sl);
	if (FAILED(hr) || sl == NULL) {
		if (SUCCEEDED(hr_co)) {
			CoUninitialize();
		}
		return false;
	}
	IPersistFile *pf = NULL;
	hr = sl->QueryInterface(IID_IPersistFile, (void **)&pf);
	if (SUCCEEDED(hr) && pf != NULL) {
		hr = pf->Load(lnk, STGM_READ);
		if (SUCCEEDED(hr)) {
			sl->GetPath(exe, exe_cap, NULL, 0);
			if (args != NULL && args_cap > 0) {
				sl->GetArguments(args, args_cap);
			}
			if (workdir != NULL && wd_cap > 0) {
				sl->GetWorkingDirectory(workdir, wd_cap);
			}
		}
		pf->Release();
	}
	sl->Release();
	if (SUCCEEDED(hr_co)) {
		CoUninitialize();
	}
	if (exe[0] == 0) {
		return false;
	}
	wchar_t expanded[HWRX_LAUNCHER_PATH_MAX];
	DWORD en = ExpandEnvironmentStringsW(exe, expanded, _countof(expanded));
	if (en > 0 && en < _countof(expanded)) {
		wcsncpy_s(exe, exe_cap, expanded, _TRUNCATE);
	}
	return true;
}

static bool
hwrx_launcher_exe_is_32bit(const wchar_t *exe)
{
	HANDLE h = CreateFileW(exe, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
	                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	bool is32 = false;
	IMAGE_DOS_HEADER dos;
	DWORD got = 0;
	if (ReadFile(h, &dos, sizeof(dos), &got, NULL) && got == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE) {
		LONG off = dos.e_lfanew;
		if (off > 0 && SetFilePointer(h, off, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
			DWORD sig = 0;
			IMAGE_FILE_HEADER fh;
			if (ReadFile(h, &sig, sizeof(sig), &got, NULL) && got == sizeof(sig) &&
			    sig == IMAGE_NT_SIGNATURE &&
			    ReadFile(h, &fh, sizeof(fh), &got, NULL) && got == sizeof(fh)) {
				is32 = (fh.Machine == IMAGE_FILE_MACHINE_I386 ||
				        fh.Machine == IMAGE_FILE_MACHINE_ARMNT);
			}
		}
	}
	CloseHandle(h);
	return is32;
}

static bool
hwrx_launcher_launch_path_w(const wchar_t *state_path, const wchar_t *path, wchar_t *err, int errcap)
{
	if (err != NULL && errcap > 0) {
		err[0] = 0;
	}
	wchar_t exe[HWRX_LAUNCHER_PATH_MAX] = {0};
	wchar_t args[2048] = {0};
	wchar_t workdir[HWRX_LAUNCHER_PATH_MAX] = {0};
	const wchar_t *ext = wcsrchr(path, L'.');
	if (ext != NULL && _wcsicmp(ext, L".lnk") == 0) {
		if (!hwrx_launcher_resolve_lnk(path, exe, _countof(exe), args, _countof(args), workdir, _countof(workdir))) {
			if (err != NULL && errcap > 0) {
				wcsncpy_s(err, errcap, L"无法解析快捷方式的目标程序", _TRUNCATE);
			}
			return false;
		}
	} else {
		wcsncpy_s(exe, _countof(exe), path, _TRUNCATE);
	}
	DWORD attr = GetFileAttributesW(exe);
	if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"目标程序不存在或不可访问", _TRUNCATE);
		}
		return false;
	}
	wchar_t icd64[HWRX_LAUNCHER_PATH_MAX];
	wchar_t icd32[HWRX_LAUNCHER_PATH_MAX];
	if (!hwrx_launcher_read_active_icd_pair(state_path, icd64, _countof(icd64), icd32, _countof(icd32))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"未找到当前运行时的显卡 ICD，请先启动运行时并选择显示输出", _TRUNCATE);
		}
		return false;
	}
	const wchar_t *icd = NULL;
	if (hwrx_launcher_exe_is_32bit(exe) && icd32[0] != 0) {
		icd = icd32;
	} else if (icd64[0] != 0) {
		icd = icd64;
	} else {
		icd = icd32;
	}
	if (workdir[0] == 0) {
		wcsncpy_s(workdir, _countof(workdir), exe, _TRUNCATE);
		wchar_t *slash = wcsrchr(workdir, L'\\');
		if (slash != NULL) {
			*slash = 0;
		}
	}
	wchar_t cmd[4096];
	if (args[0] != 0) {
		swprintf_s(cmd, _countof(cmd), L"\"%ls\" %ls", exe, args);
	} else {
		swprintf_s(cmd, _countof(cmd), L"\"%ls\"", exe);
	}
	wchar_t *env = hwrx_launcher_build_env_block(icd, hwrx_launcher_config_compat_mode(state_path));
	if (env == NULL) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法构造子进程环境", _TRUNCATE);
		}
		return false;
	}
	STARTUPINFOW si;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi;
	ZeroMemory(&pi, sizeof(pi));
	SetLastError(0);
	BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_UNICODE_ENVIRONMENT, env, workdir, &si, &pi);
	DWORD e = ok ? 0 : GetLastError();
	free(env);
	if (!ok) {
		if (err != NULL && errcap > 0) {
			if (e == ERROR_ELEVATION_REQUIRED) {
				wcsncpy_s(err, errcap,
				          L"该程序要求管理员权限，无法只对其进程绑定显卡环境；请关闭“以管理员身份运行”后重试",
				          _TRUNCATE);
			} else {
				swprintf_s(err, errcap, L"启动失败（错误 %lu）：%ls", (unsigned long)e, exe);
			}
		}
		return false;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return true;
}

static bool
hwrx_launcher_launch_path(const char *state_path, const wchar_t *path, wchar_t *err, int errcap)
{
	wchar_t state_w[1200];
	if (!hwrx_launcher_state_w(state_path, state_w, _countof(state_w))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法确定运行时配置目录", _TRUNCATE);
		}
		return false;
	}
	return hwrx_launcher_launch_path_w(state_w, path, err, errcap);
}

static bool
hwrx_launcher_launch_index_w(const wchar_t *state_w, int idx, wchar_t *err, int errcap)
{
	wchar_t file[1200];
	if (!hwrx_launcher_state_to_launcher_file(state_w, file, _countof(file))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法确定启动器配置目录", _TRUNCATE);
		}
		return false;
	}
	struct hwrx_launcher_entry items[HWRX_LAUNCHER_MAX];
	int n = hwrx_launcher_load(file, items, HWRX_LAUNCHER_MAX);
	if (idx < 0 || idx >= n) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"启动器条目不存在", _TRUNCATE);
		}
		return false;
	}
	return hwrx_launcher_launch_path_w(state_w, items[idx].path, err, errcap);
}

static bool
hwrx_launcher_launch_index(const char *state_path, int idx, wchar_t *err, int errcap)
{
	wchar_t state_w[1200];
	if (!hwrx_launcher_state_w(state_path, state_w, _countof(state_w))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法确定运行时配置目录", _TRUNCATE);
		}
		return false;
	}
	return hwrx_launcher_launch_index_w(state_w, idx, err, errcap);
}

static bool
hwrx_launcher_pick_and_add_w(const wchar_t *state_path, wchar_t *err, int errcap)
{
	if (err != NULL && errcap > 0) {
		err[0] = 0;
	}
	HRESULT hr_init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	wchar_t buf[32768];
	buf[0] = 0;
	OPENFILENAMEW ofn;
	ZeroMemory(&ofn, sizeof(ofn));
	ofn.lStructSize = sizeof(ofn);
	ofn.hwndOwner = GetActiveWindow();
	ofn.lpstrFilter = L"程序或快捷方式 (*.exe;*.lnk)\0*.exe;*.lnk\0所有文件 (*.*)\0*.*\0\0";
	ofn.lpstrFile = buf;
	ofn.nMaxFile = _countof(buf);
	ofn.lpstrTitle = L"添加启动器程序";
	ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
	BOOL ok = GetOpenFileNameW(&ofn);
	DWORD dlg_err = ok ? 0 : CommDlgExtendedError();
	if (SUCCEEDED(hr_init)) {
		CoUninitialize();
	}
	if (!ok) {
		if (dlg_err != 0 && err != NULL && errcap > 0) {
			swprintf_s(err, errcap, L"打开文件选择窗口失败（错误 %lu）", (unsigned long)dlg_err);
			return false;
		}
		return true; /* user cancelled */
	}
	wchar_t *p = buf;
	size_t first = wcslen(p);
	p += first + 1;
	bool any = false;
	wchar_t last_err[256] = {0};
	if (*p == 0) {
		any = hwrx_launcher_add_path_w(state_path, buf, last_err, _countof(last_err));
	} else {
		const wchar_t *dir = buf;
		while (*p != 0) {
			wchar_t full[HWRX_LAUNCHER_PATH_MAX];
			swprintf_s(full, _countof(full), L"%ls\\%ls", dir, p);
			wchar_t one_err[256];
			if (hwrx_launcher_add_path_w(state_path, full, one_err, _countof(one_err))) {
				any = true;
			} else {
				wcsncpy_s(last_err, _countof(last_err), one_err, _TRUNCATE);
			}
			p += wcslen(p) + 1;
		}
	}
	if (!any && err != NULL && errcap > 0) {
		wcsncpy_s(err, errcap, last_err[0] ? last_err : L"没有可添加的 .exe 或 .lnk", _TRUNCATE);
		return false;
	}
	return true;
}

static bool
hwrx_launcher_pick_and_add(const char *state_path, wchar_t *err, int errcap)
{
	wchar_t state_w[1200];
	if (!hwrx_launcher_state_w(state_path, state_w, _countof(state_w))) {
		if (err != NULL && errcap > 0) {
			wcsncpy_s(err, errcap, L"无法确定启动器配置目录", _TRUNCATE);
		}
		return false;
	}
	return hwrx_launcher_pick_and_add_w(state_w, err, errcap);
}
