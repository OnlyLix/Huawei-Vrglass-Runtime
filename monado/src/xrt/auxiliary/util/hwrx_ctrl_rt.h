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

/*! 发布主应用（游戏）1 秒窗口内的实际渲染提交帧率，供性能监控 HUD 使用。 */
void
hwrx_ctrl_publish_perf_app(double rate);

#ifdef __cplusplus
}
#endif