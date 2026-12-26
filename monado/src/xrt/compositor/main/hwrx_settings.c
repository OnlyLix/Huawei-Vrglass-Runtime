// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Line-oriented key=value settings for the runtime menu.
 *
 * The file is shared by the compositor, desktop overlay (hwrx-overlay) and the
 * control centre.  Readers in this file share DELETE access and writers use a
 * per-session mutex plus a short rename retry loop, so a concurrent reader
 * (control centre fopens the file every 0.5 s) cannot make an atomic replace
 * fail intermittently.  Both keys of a multi-key update are written in a
 * single rename, keeping paired fields such as monitor/monitor_id consistent.
 */

#include "hwrx_settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define SETTINGS_DEFAULT_PATH "D:\\huawei\\monado\\hwrx.desktop.state"
#define SETTINGS_MAX_BYTES (16 * 1024)

const char *
hwrx_settings_path(void)
{
	const char *env = getenv("HWRX_STATE_FILE");
	if (env != NULL && env[0] != '\0') {
		return env;
	}
	return SETTINGS_DEFAULT_PATH;
}

static char *
settings_read_all(size_t *out_len)
{
	const char *path = hwrx_settings_path();
	char *buf = NULL;
	size_t n = 0;
#ifdef _WIN32
	HANDLE h = INVALID_HANDLE_VALUE;
	for (int attempt = 0; attempt < 30; attempt++) {
		/* Allow delete-sharing so our own reads never block a writer's rename. */
		h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h != INVALID_HANDLE_VALUE) {
			break;
		}
		if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) {
			break;
		}
		Sleep(2);
	}
	if (h == INVALID_HANDLE_VALUE) {
		*out_len = 0;
		return NULL;
	}
	buf = (char *)malloc(SETTINGS_MAX_BYTES + 1);
	if (buf == NULL) {
		CloseHandle(h);
		*out_len = 0;
		return NULL;
	}
	DWORD got = 0;
	while (n < SETTINGS_MAX_BYTES && ReadFile(h, buf + n, (DWORD)(SETTINGS_MAX_BYTES - n), &got, NULL) &&
	       got != 0) {
		n += got;
	}
	CloseHandle(h);
	buf[n] = '\0';
	*out_len = n;
	return buf;
#else
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		*out_len = 0;
		return NULL;
	}
	buf = (char *)malloc(SETTINGS_MAX_BYTES + 1);
	if (buf == NULL) {
		fclose(f);
		*out_len = 0;
		return NULL;
	}
	n = fread(buf, 1, SETTINGS_MAX_BYTES, f);
	fclose(f);
	buf[n] = '\0';
	*out_len = n;
	return buf;
#endif
}

bool
hwrx_settings_get(const char *key, float *out)
{
	if (key == NULL || key[0] == '\0') {
		return false;
	}
	size_t n = 0;
	char *buf = settings_read_all(&n);
	if (buf == NULL) {
		return false;
	}
	size_t klen = strlen(key);
	bool found = false;
	char *p = buf;
	while (*p != '\0') {
		char *eol = strchr(p, '\n');
		if (eol != NULL) {
			*eol = '\0';
		}
		size_t len = strlen(p);
		if (len > 0 && p[len - 1] == '\r') {
			p[len - 1] = '\0';
		}
		if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
			if (out != NULL) {
				*out = (float)atof(p + klen + 1);
			}
			found = true;
			break;
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	free(buf);
	return found;
}

static void
settings_format_value(float value, char *out, size_t n)
{
	if (fabsf(value - roundf(value)) < 1e-4f && fabsf(value) < 1e6f) {
		snprintf(out, n, "%.0f", (double)value);
	} else {
		snprintf(out, n, "%.2f", (double)value);
	}
}

bool
hwrx_settings_get_str(const char *key, char *out, size_t n)
{
	if (key == NULL || key[0] == '\0' || out == NULL || n == 0) {
		return false;
	}
	out[0] = '\0';
	size_t len = 0;
	char *buf = settings_read_all(&len);
	if (buf == NULL) {
		return false;
	}
	size_t klen = strlen(key);
	bool found = false;
	char *p = buf;
	while (*p != '\0') {
		char *eol = strchr(p, '\n');
		if (eol != NULL) {
			*eol = '\0';
		}
		size_t l = strlen(p);
		if (l > 0 && p[l - 1] == '\r') {
			p[l - 1] = '\0';
		}
		if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
			snprintf(out, n, "%s", p + klen + 1);
			found = true;
			break;
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	free(buf);
	return found;
}

#ifdef _WIN32
static HANDLE
settings_lock_win(void)
{
	HANDLE h = CreateMutexA(NULL, FALSE, "Local\\HwrxDesktopStateWriteLock");
	if (h == NULL) {
		return NULL;
	}
	DWORD r = WaitForSingleObject(h, 5000);
	if (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED) {
		return h;
	}
	CloseHandle(h);
	return NULL;
}

static void
settings_unlock_win(HANDLE h)
{
	if (h != NULL) {
		ReleaseMutex(h);
		CloseHandle(h);
	}
}

static bool
settings_commit_win(const char *path, const char *data, size_t len)
{
	char tmp[640];
	snprintf(tmp, sizeof(tmp), "%s.%lu.%lu.tmp", path, (unsigned long)GetCurrentProcessId(),
	         (unsigned long)GetCurrentThreadId());
	FILE *f = fopen(tmp, "wb");
	if (f == NULL) {
		return false;
	}
	size_t written = fwrite(data, 1, len, f);
	int flush_ok = fflush(f);
	fclose(f);
	if (written != len || flush_ok != 0) {
		DeleteFileA(tmp);
		return false;
	}
	/* Readers such as the control centre may hold the target open for a few ms. */
	for (int attempt = 0; attempt < 200; attempt++) {
		if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
			return true;
		}
		DWORD err = GetLastError();
		if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED && err != ERROR_LOCK_VIOLATION) {
			break;
		}
		Sleep(5);
	}
	DeleteFileA(tmp);
	return false;
}
#else
static bool
settings_commit_posix(const char *path, const char *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return false;
	}
	size_t written = fwrite(data, 1, len, f);
	fclose(f);
	return written == len;
}
#endif

static bool
settings_line_matches(const char *line, const char *key)
{
	size_t klen = strlen(key);
	return strncmp(line, key, klen) == 0 && line[klen] == '=';
}

/* Update one or two keys as a single atomic file replacement. */
static bool
settings_update(const char *key1, const char *value1, const char *key2, const char *value2)
{
	if (key1 == NULL || key1[0] == '\0' || value1 == NULL) {
		return false;
	}
	const bool has2 = key2 != NULL && key2[0] != '\0' && value2 != NULL;
	char line1[512];
	char line2[512];
	snprintf(line1, sizeof(line1), "%s=%s\n", key1, value1);
	line2[0] = '\0';
	if (has2) {
		snprintf(line2, sizeof(line2), "%s=%s\n", key2, value2);
	}

	const char *path = hwrx_settings_path();
#ifdef _WIN32
	HANDLE lock = settings_lock_win();
#endif

	size_t n = 0;
	char *buf = settings_read_all(&n);
	if (buf == NULL) {
		buf = (char *)malloc(SETTINGS_MAX_BYTES + 1);
		if (buf == NULL) {
#ifdef _WIN32
			settings_unlock_win(lock);
#endif
			return false;
		}
		buf[0] = '\0';
		n = 0;
	}

	char *out = (char *)malloc(SETTINGS_MAX_BYTES + 1024);
	if (out == NULL) {
		free(buf);
#ifdef _WIN32
		settings_unlock_win(lock);
#endif
		return false;
	}
	size_t olen = 0;
	bool replaced1 = false;
	bool replaced2 = false;
	char *p = buf;
	while (*p != '\0' && olen < SETTINGS_MAX_BYTES) {
		char *eol = strchr(p, '\n');
		size_t len = (eol != NULL) ? (size_t)(eol - p + 1) : strlen(p);
		if (settings_line_matches(p, key1)) {
			if (!replaced1) {
				memcpy(out + olen, line1, strlen(line1));
				olen += strlen(line1);
				replaced1 = true;
			}
		} else if (has2 && settings_line_matches(p, key2)) {
			if (!replaced2) {
				memcpy(out + olen, line2, strlen(line2));
				olen += strlen(line2);
				replaced2 = true;
			}
		} else if (olen + len + 1 < SETTINGS_MAX_BYTES + 1024) {
			memcpy(out + olen, p, len);
			olen += len;
			if (eol == NULL) {
				out[olen++] = '\n';
			}
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	if (!replaced1 && olen + strlen(line1) < SETTINGS_MAX_BYTES + 1023) {
		memcpy(out + olen, line1, strlen(line1));
		olen += strlen(line1);
	}
	if (has2 && !replaced2 && olen + strlen(line2) < SETTINGS_MAX_BYTES + 1023) {
		memcpy(out + olen, line2, strlen(line2));
		olen += strlen(line2);
	}
	out[olen] = '\0';
	free(buf);

	bool ok;
#ifdef _WIN32
	ok = settings_commit_win(path, out, olen);
	settings_unlock_win(lock);
#else
	ok = settings_commit_posix(path, out, olen);
#endif
	free(out);
	return ok;
}

bool
hwrx_settings_set_str(const char *key, const char *value)
{
	if (key == NULL || key[0] == '\0' || value == NULL) {
		return false;
	}
	return settings_update(key, value, NULL, NULL);
}

bool
hwrx_settings_set_str2(const char *key1, const char *value1, const char *key2, const char *value2)
{
	if (key1 == NULL || key1[0] == '\0' || value1 == NULL || key2 == NULL || key2[0] == '\0' ||
	    value2 == NULL) {
		return false;
	}
	return settings_update(key1, value1, key2, value2);
}

bool
hwrx_settings_set(const char *key, float value)
{
	if (key == NULL || key[0] == '\0') {
		return false;
	}
	char newval[64];
	settings_format_value(value, newval, sizeof(newval));
	return settings_update(key, newval, NULL, NULL);
}