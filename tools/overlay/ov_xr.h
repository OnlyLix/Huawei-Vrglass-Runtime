// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Minimal OpenXR overlay session on D3D11 shared by the three
 *         hwrx-overlay roles. No input actions: head / controller state comes
 *         from Local\HuaweiXR_Input, the same snapshot the old in-compositor
 *         menu consumed.
 */
#pragma once

#include "ov_common.h"

#define XR_USE_GRAPHICS_API_D3D11
#define XR_USE_PLATFORM_WIN32
#include <d3d11.h>
#include <dxgi1_4.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <functional>

struct OvXr
{
	XrInstance instance = XR_NULL_HANDLE;
	XrSystemId system = XR_NULL_SYSTEM_ID;
	XrSession session = XR_NULL_HANDLE;
	XrSpace stage_space = XR_NULL_HANDLE;
	ID3D11Device *dev = NULL;
	ID3D11DeviceContext *ctx = NULL;
	bool sessionBegun = false;
	bool exiting = false;
	bool enabled_cylinder = false;
	const char *role = "";
};

/*! Create instance, D3D11 device on the runtime's adapter and an overlay
 *  session with the given z placement (desktop 10 / calib 20 / menu 30). */
bool
ov_xr_init(OvXr *x, const char *role, uint32_t z_order);

void
ov_xr_fini(OvXr *x);

/*! Drain events; starts the session when READY. Returns false when the process
 *  should exit (session lost / stopping). */
bool
ov_xr_poll(OvXr *x);

/*! One frame: wait -> begin -> callback builds layers -> end. Stops when
 *  ov_xr_poll reports exit. */
bool
ov_xr_run_frames(OvXr *x,
                 const std::function<void(const XrFrameState &fs,
                                          std::vector<const XrCompositionLayerBaseHeader *> &layers)> &fn);

/*! Pick a swapchain color format. prefer_srgb selects an _SRGB format first
 *  (desktop / calibration chart uploaded as sRGB bytes). Menu and calib drawing
 *  need B8G8R8A8_UNORM for Direct2D. Returns false when nothing suitable is
 *  advertised. */
bool
ov_xr_pick_format(OvXr *x, bool prefer_srgb, bool need_bgra_unorm, int64_t *out_format, bool *out_bgra, bool *out_srgb);

bool
ov_xr_create_swapchain(OvXr *x,
                       uint32_t w,
                       uint32_t h,
                       int64_t format,
                       XrSwapchain *out_sc,
                       std::vector<XrSwapchainImageD3D11KHR> *out_images);

/*! Ask the frame loop to leave after the current frame. */
void
ov_xr_stop(OvXr *x);

const char *
ov_xr_result_str(XrResult r);