// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Diagnostic log written from the OpenXR runtime DLL to a file.
 *
 * The DLL runs inside the application process. Its stderr is not captured
 * anywhere when a game is started from Steam, so the space diagnostics go to
 * hwrx_space.log next to the runtime state file instead. HWRX_STATE_FILE is
 * only present in processes we start ourselves (overlays), so games fall back
 * to the dev path; HWRX_SPACE_LOG overrides both.
 */
#pragma once

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static inline void
oxr_hw_space_log(const char *text)
{
	const char *path = getenv("HWRX_SPACE_LOG");
	char buf[512];
	time_t now = time(NULL);
	struct tm tmv;
	char stamp[16] = "";

	if (localtime_s(&tmv, &now) == 0) {
		strftime(stamp, sizeof(stamp), "%H:%M:%S ", &tmv);
	}

	if (path == NULL || path[0] == '\0') {
		const char *st = getenv("HWRX_STATE_FILE");
		const char *slash = NULL;
		if (st != NULL && st[0] != '\0') {
			const char *a = strrchr(st, '\\');
			const char *b = strrchr(st, '/');
			slash = (b != NULL && (a == NULL || b > a)) ? b : a;
		}
		if (slash != NULL) {
			snprintf(buf, sizeof(buf), "%.*s/hwrx_space.log", (int)(slash - st), st);
		} else {
			snprintf(buf, sizeof(buf), "D:/huawei/monado/hwrx_space.log");
		}
		path = buf;
	}

	FILE *f = fopen(path, "a");
	if (f == NULL) {
		return;
	}
	fprintf(f, "%s%s", stamp, text);
	fclose(f);
}