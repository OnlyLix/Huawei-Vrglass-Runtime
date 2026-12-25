// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  In-compositor flat desktop preview window (right eye projection image).
 *
 * Separate from Monado's debug comp_window_peek (XRT_WINDOW_PEEK). This window
 * is controlled by preview.* settings, is created inside monado-service, uses
 * WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW + SW_SHOWNOACTIVATE and blits the right
 * eye projection layer's colour texture (center-cropped to the selected aspect
 * ratio) directly to a plain flat rectangle.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct comp_compositor;
struct comp_layer_accum;
struct comp_desktop_preview;

struct comp_desktop_preview *
comp_desktop_preview_create(struct comp_compositor *c);

void
comp_desktop_preview_destroy(struct comp_desktop_preview **ptr);

/*! Poll preview.* state (and env defaults), creating/hiding the window as needed. */
void
comp_desktop_preview_poll(struct comp_desktop_preview *p, int64_t now_ns);

/*! Blit the newest projection layer's right eye image, throttled to preview fps. */
void
comp_desktop_preview_blit(struct comp_desktop_preview *p,
                          const struct comp_layer_accum *cla,
                          int64_t now_ns);

/*! Current preview window HWND (or NULL); used to skip it when shrinking game windows. */
void *
comp_desktop_preview_hwnd(struct comp_desktop_preview *p);

#ifdef __cplusplus
}
#endif