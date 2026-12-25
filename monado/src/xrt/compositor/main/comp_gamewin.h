// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shrink the foreground game desktop window to 320x180 at the top-left
 *         while an OpenXR session is running, then restore it afterwards.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct comp_compositor;
struct comp_gamewin;

struct comp_gamewin *
comp_gamewin_create(struct comp_compositor *c);

void
comp_gamewin_destroy(struct comp_gamewin **ptr);

/*! Poll foreground window / restore when inactive. Call once per composed frame. */
void
comp_gamewin_tick(struct comp_gamewin *g, bool session_active, int64_t now_ns);

/*! Restore any shrunk window immediately. */
void
comp_gamewin_restore(struct comp_gamewin *g);

/*! True while a game window is currently shrunk by us. */
bool
comp_gamewin_is_shrunk(struct comp_gamewin *g);

/*!
 * Tell the shrinker which process owns the active non-overlay OpenXR session.
 * Only a foreground window belonging to this PID may be shrunk; 0 disables
 * shrinking entirely (idle/overlay-only sessions must never touch desktop
 * windows such as Start, Search or chat apps).
 */
void
comp_gamewin_set_active_app_pid(int32_t pid);

/*! True while a real (non-overlay) OpenXR application session is active. */
bool
comp_gamewin_has_active_app(void);

#ifdef __cplusplus
}
#endif