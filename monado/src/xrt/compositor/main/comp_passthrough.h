// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Camera passthrough (see-through) in the main compositor.
 *
 * The 6DoF kit's two SLAM cameras are opened by the vendor's VR6DOF.dll inside
 * posehost. posehost taps the vendor's DirectShow callback and publishes every
 * raw frame to Local\HuaweiXR_Camera (see fakehost/host_camtap.cpp).
 *
 * This file consumes that block, splits the stacked stereo YUY2 frame into one
 * image per eye, converts to RGBA, uploads both eye images into runtime owned
 * swapchains and injects one projection layer at the bottom of the layer stack.
 * The app (or overlay) layers are drawn on top as usual, so the camera shows
 * wherever nothing opaque covers it.
 *
 * Pure ASCII on purpose (MSVC code page 936).
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct comp_compositor;
struct xrt_fov;
struct xrt_pose;

/*! Open the camera block (if present), create textures and upload resources. */
void
comp_passthrough_init(struct comp_compositor *c);

/*! Read a new camera frame (if any) and upload it to the eye textures. Called
 *  once per frame before comp_renderer_draw, like comp_play_visual_submit. */
void
comp_passthrough_submit(struct comp_compositor *c);

/*! Insert the passthrough projection layer at the bottom of the layer stack.
 *  Called from the renderer right after the view fovs / world poses are known. */
void
comp_passthrough_add_layer(struct comp_compositor *c,
                           const struct xrt_fov *fovs,
                           const struct xrt_pose *world_poses,
                           unsigned int view_count);

/*! True when passthrough will draw a background layer this frame. */
bool
comp_passthrough_active(struct comp_compositor *c);

/*! Enable / disable and remember the choice. */
void
comp_passthrough_set_enabled(bool on);

bool
comp_passthrough_is_enabled(void);

/*! Release textures and upload resources. */
void
comp_passthrough_fini(struct comp_compositor *c);

#ifdef __cplusplus
}
#endif