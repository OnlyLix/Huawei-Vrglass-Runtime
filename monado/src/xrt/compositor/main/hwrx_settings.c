// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Line-oriented key=value settings for the runtime menu.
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
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		*out_len = 0;
		return NULL;
	}
	char *buf = (char *)malloc(SETTINGS_MAX_BYTES + 1);
	if (buf == NULL) {
		fclose(f);
		*out_len = 0;
		return NULL;
	}
	size_t n = fread(buf, 1, SETTINGS_MAX_BYTES, f);
	fclose(f);
	buf[n] = '\0';
	*out_len = n;
	return buf;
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
hwrx_settings_set(const char *key, float value)
{
	if (key == NULL || key[0] == '\0') {
		return false;
	}
	const char *path = hwrx_settings_path();
	size_t klen = strlen(key);

	char newval[64];
	settings_format_value(value, newval, sizeof(newval));
	char newline[128];
	snprintf(newline, sizeof(newline), "%s=%s\n", key, newval);

	size_t n = 0;
	char *buf = settings_read_all(&n);
	if (buf == NULL) {
		buf = (char *)malloc(SETTINGS_MAX_BYTES + 1);
		if (buf == NULL) {
			return false;
		}
		buf[0] = '\0';
		n = 0;
	}

	char *out = (char *)malloc(SETTINGS_MAX_BYTES + 256);
	if (out == NULL) {
		free(buf);
		return false;
	}
	size_t olen = 0;
	bool replaced = false;
	char *p = buf;
	while (*p != '\0' && olen < SETTINGS_MAX_BYTES) {
		char *eol = strchr(p, '\n');
		size_t len = (eol != NULL) ? (size_t)(eol - p + 1) : strlen(p);
		if (!replaced && strncmp(p, key, klen) == 0 && p[klen] == '=') {
			memcpy(out + olen, newline, strlen(newline));
			olen += strlen(newline);
			replaced = true;
		} else {
			if (olen + len + 1 < SETTINGS_MAX_BYTES + 256) {
				memcpy(out + olen, p, len);
				olen += len;
				if (eol == NULL) {
					out[olen++] = '\n';
				}
			}
		}
		if (eol == NULL) {
			break;
		}
		p = eol + 1;
	}
	if (!replaced) {
		memcpy(out + olen, newline, strlen(newline));
		olen += strlen(newline);
	}
	out[olen] = '\0';
	free(buf);

#ifdef _WIN32
	char tmp[600];
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	if (f == NULL) {
		free(out);
		return false;
	}
	size_t written = fwrite(out, 1, olen, f);
	fclose(f);
	free(out);
	if (written != olen) {
		DeleteFileA(tmp);
		return false;
	}
	if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileA(tmp);
		return false;
	}
	return true;
#else
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		free(out);
		return false;
	}
	size_t written = fwrite(out, 1, olen, f);
	fclose(f);
	free(out);
	return written == olen;
#endif
}