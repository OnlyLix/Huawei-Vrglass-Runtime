// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Live runtime overrides shared between the compositor menu and the
 *         code that actually consumes them.
 *
 * The runtime menu (comp_sysui.c) runs in the compositor while the consumers
 * live elsewhere: the OpenXR session builds the view poses handed to the
 * application (oxr_session.c) and the compositor renderer builds its own eye
 * poses (comp_renderer.c). Both used to have their own static IPD (the session
 * cached the env var once, the renderer hard-coded 63 mm), so an in-headset
 * adjustment could not take effect until a restart. They now read the value
 * below on every use.
 *
 * Plain volatile float on purpose: one writer (menu), polled readers, no
 * locks needed for a single aligned 32-bit load/store.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/*!
 * Live IPD override in metres. Returns <= 0 when no override is in force and
 * the caller should use its own default.
 */
float
hwrx_tune_ipd_m(void);

/*!
 * Set the live IPD override in metres. A value <= 0 clears the override.
 */
void
hwrx_tune_set_ipd_m(float ipd_m);

#ifdef __cplusplus
}
#endif