// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Subset of the runtime-side overlay control API callable from the
 *         multi compositor module (which does not include comp_main headers).
 *         Implemented in compositor/main/hwrx_ctrl.c.
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void
hwrx_ctrl_set_main_app_visible(bool visible);

bool
hwrx_ctrl_main_app_visible(void);

#ifdef __cplusplus
}
#endif