// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Line-oriented key=value settings for the runtime menu.
 *
 * The file is shared with the desktop overlay (hwrx-desktop) and the control
 * centre: runtime root\hwrx.desktop.state, one "key=value" per line.
 * Writes replace only the touched key and keep every other line intact, then
 * atomically rename a temp file over the original so that the mtime watchers
 * in comp_desktop.c (0.4 s) and hwrx-desktop.cpp (0.5 s) see the change.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*! Read a value; returns false when the key is missing or the file unreadable. */
bool
hwrx_settings_get(const char *key, float *out);

/*! Set a value (replace in place or append). Returns false on I/O failure. */
bool
hwrx_settings_set(const char *key, float value);

/*! Read a string value (for monitor device names etc). */
bool
hwrx_settings_get_str(const char *key, char *out, size_t n);

/*! Set a string value (replace in place or append). */
bool
hwrx_settings_set_str(const char *key, const char *value);

/*! Set two string keys in a single atomic file replacement. */
bool
hwrx_settings_set_str2(const char *key1, const char *value1, const char *key2, const char *value2);

/*! Path currently used (HWRX_STATE_FILE override or the default). */
const char *
hwrx_settings_path(void);

#ifdef __cplusplus
}
#endif