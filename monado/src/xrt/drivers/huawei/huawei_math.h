// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Small quaternion helpers shared by the Huawei driver modules.
 * @ingroup drv_huawei
 */
#pragma once

#include "xrt/xrt_defines.h"

#ifdef __cplusplus
extern "C" {
#endif

void
hw_quat_mul(const struct xrt_quat *a, const struct xrt_quat *b, struct xrt_quat *o);

void
hw_quat_conj(const struct xrt_quat *a, struct xrt_quat *o);

void
hw_quat_rotate(const struct xrt_quat *q, const struct xrt_vec3 *v, struct xrt_vec3 *o);

void
huawei_euler_to_quat(float yaw, float pitch, float roll, struct xrt_quat *out_q);

void
hw_yaw_only(const struct xrt_quat *q, struct xrt_quat *out);

#ifdef __cplusplus
}
#endif
