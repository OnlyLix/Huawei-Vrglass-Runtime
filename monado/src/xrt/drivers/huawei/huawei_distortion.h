// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Lens pre-distortion model for the Huawei VR Glass panel.
 * @ingroup drv_huawei
 */
#pragma once

#include "xrt/xrt_defines.h"
#include "xrt/xrt_device.h"

#ifdef __cplusplus
extern "C" {
#endif

struct hw_dist_info
{
	bool enabled;
	float c[6];
	float gain_l;
	float gain_r;
};

void
hw_dist_read_env(void);

void
hw_dist_get_info(struct hw_dist_info *out);

xrt_result_t
hw_compute_distortion(struct xrt_device *xdev,
                      uint32_t view,
                      float u,
                      float v,
                      struct xrt_uv_triplet *out_result);

#ifdef __cplusplus
}
#endif
