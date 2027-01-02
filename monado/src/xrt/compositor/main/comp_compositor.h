// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Main compositor written using Vulkan header.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @ingroup comp_main
 */

#pragma once

#include "xrt/xrt_gfx_vk.h"
#include "xrt/xrt_config_build.h"

#include "util/u_threading.h"
#include "util/u_index_fifo.h"
#include "util/u_logging.h"
#include "util/u_frame_times_widget.h"
#include "util/comp_base.h"
#include "util/comp_sync.h"
#include "util/comp_scratch.h"
#include "util/comp_swapchain.h"
#include "util/comp_high_level_scratch.h"

#include "render/render_interface.h"

#include "main/comp_target.h"
#include "main/comp_window.h"
#include "main/comp_settings.h"
#include "main/comp_renderer.h"

struct comp_window_peek;
struct comp_desktop_preview;
struct comp_gamewin;
struct comp_target_factory;

#ifdef __cplusplus
extern "C" {
#endif


/*
 *
 * Defines
 *
 */

// clang-format off
#define COMP_INSTANCE_EXTENSIONS_COMMON                         \
	VK_EXT_DEBUG_REPORT_EXTENSION_NAME,                     \
	VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME,      \
	VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME,     \
	VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME,  \
	VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, \
	VK_KHR_SURFACE_EXTENSION_NAME
// clang-format on


/*
 *
 * Structs
 *
 */

/*!
 * Tracking frame state.
 */
struct comp_frame
{
	int64_t id;
	uint64_t predicted_display_time_ns;
	uint64_t desired_present_time_ns;
	uint64_t present_slop_ns;
};

/*!
 * Main compositor struct tying everything in the compositor together.
 *
 *
 * This ultimately implements @ref xrt_compositor_native but does so by
 * extending @ref comp_base. Yes, it looks like a little bit of "code reuse
 * through inheritance," but it is useful here to avoid lots of boilerplate
 * due to the use of C.
 *
 * @ingroup comp_main
 * @extends comp_base
 */
struct comp_compositor
{
	struct comp_base base;

	//! The active view configurations
	struct xrt_view_config view_configs[XRT_MAX_COMPOSITOR_VIEW_CONFIGS_COUNT];
	//! The amount of view configs
	uint32_t view_config_count;

	//! The settings.
	struct comp_settings settings;

	//! The device we are displaying to.
	struct xrt_device *xdev;

	//! Vulkan shaders that the compositor (renderer) uses.
	struct render_shaders shaders;

	//! Vulkan resources that the compositor (renderer) uses.
	struct render_resources nr;

	//! The selected target factory that we create our target from.
	const struct comp_target_factory *target_factory;

	//! The target we are displaying to.
	struct comp_target *target;

	//! System compositor that owns the externally visible refresh-rate info.
	struct xrt_system_compositor *xsysc;

	//! Renderer helper.
	struct comp_renderer *r;

	//! Duration of a frame at current refresh rate.
	int64_t frame_interval_ns;

	//! Timestamp of last-rendered (immersive) frame.
	int64_t last_frame_time_ns;

	// Extents of one view, in pixels.
	VkExtent2D view_extents;

	//! Are we mirroring any of the views to the debug gui? If so, turn off the fast path.
	bool mirroring_to_debug_gui;

	//! On screen window to display the content of the HMD.
	struct comp_window_peek *peek;

	//! In-compositor flat right-eye desktop preview window (preview.* settings).
	struct comp_desktop_preview *preview;

	//! Foreground game window shrink/restore helper (window.shrink_game).
	struct comp_gamewin *gamewin;

	/*!
	 * @brief Data exclusive to the begin_frame/end_frame for computing an
	 * estimate of the app's needs.
	 */
	struct
	{
		int64_t last_begin;
		int64_t last_end;
	} app_profiling;

	struct u_frame_times_widget compositor_frame_times;

	struct
	{
		struct comp_frame waited;
		struct comp_frame rendering;
	} frame;

	// Scratch images for the renderer.
	struct chl_scratch scratch;

	struct
	{
		//! Temporarily disable ATW
		bool atw_off;

		//! Should the fast path be disabled.
		bool disable_fast_path;
	} debug;

	//! If true, part of the compositor startup will be delayed until a session is started
	bool deferred_surface;

	/*!
	 * Play area (chaperone) state. Configured from the play_area section of
	 * hwrx.config.json, updated once per rendered frame from the head pose.
	 */
	struct
	{
		//! Any usable geometry at all.
		bool enabled;

		//! Cylinder instead of a rectangle.
		bool cylinder;

		//! Half extents of the rectangle, meters.
		float half_w;
		float half_h;

		//! Radius of the cylinder, meters.
		float radius;

		//! Width of the warning band inside the boundary, meters.
		float warn;

		//! Centre of the play area in tracking space, meters.
		float cx;
		float cz;

		//! Floor height in tracking space, meters.
		float floor_y;

		//! 1 = derive the floor from the first head poses, 0 = use floor_y as is.
		int floor_auto;

		//! Assumed eye height above the floor, meters, used by floor_auto.
		float eye;

		//! Accumulator for the initial floor estimate.
		float floor_sum;
		int floor_n;

		//! 0 = inside, 1 = in the warning band, 2 = outside.
		int state;

		//! Log the very first state we see, even if it is "inside".
		bool first_update;

		//! Last time we logged a state change, to rate limit the log.
		int64_t last_log_ns;
	} play;
};

/*!
 * Update the play area state from the last head pose, logging on change.
 */
void
compositor_play_area_update(struct comp_compositor *c);

/*!
 * Keep the externally enumerated refresh-rate list in sync with the
 * compositor's current frame interval.
 */
void
compositor_update_refresh_rate_info(struct comp_compositor *c);

/*!
 * Create the textures used by the play area visuals and upload them once.
 */
void
comp_play_visual_init(struct comp_compositor *c);

/*!
 * Add the floor ring and light curtain layers when the head is near the edge.
 */
void
comp_play_visual_submit(struct comp_compositor *c);

/*!
 * Release the play area textures.
 */
void
comp_play_visual_fini(struct comp_compositor *c);

/*
 * Camera passthrough (comp_passthrough.c): a runtime owned background
 * projection layer holding the two SLAM camera images, from the shared block
 * posehost publishes (Local\HuaweiXR_Camera).
 */
#include "main/comp_passthrough.h"

/*
 * Desktop mode / runtime menu / calibration space are standalone overlay
 * applications (tools/overlay/hwrx-overlay.exe) talking to the runtime through
 * the shared control channel in main/hwrx_ctrl.h. Nothing in the compositor
 * draws them any more.
 */


/*
 *
 * Functions and helpers.
 *
 */

/*!
 * Convenience function to convert an xrt_compositor to a comp_compositor.
 *
 * @private @memberof comp_compositor
 */
static inline struct comp_compositor *
comp_compositor(struct xrt_compositor *xc)
{
	return (struct comp_compositor *)xc;
}

/*!
 * Helper define for printing Vulkan errors.
 *
 * @relates comp_compositor
 */
#define CVK_ERROR(C, FUNC, MSG, RET) COMP_ERROR(C, FUNC ": %s\n\t" MSG, vk_str_result(RET));

/*!
 * Spew level logging.
 *
 * @relates comp_compositor
 */
#define COMP_SPEW(c, ...) U_LOG_IFL_T(c->settings.log_level, __VA_ARGS__);

/*!
 * Debug level logging.
 *
 * @relates comp_compositor
 */
#define COMP_DEBUG(c, ...) U_LOG_IFL_D(c->settings.log_level, __VA_ARGS__);

/*!
 * Info level logging.
 *
 * @relates comp_compositor
 */
#define COMP_INFO(c, ...) U_LOG_IFL_I(c->settings.log_level, __VA_ARGS__);

/*!
 * Warn level logging.
 *
 * @relates comp_compositor
 */
#define COMP_WARN(c, ...) U_LOG_IFL_W(c->settings.log_level, __VA_ARGS__);

/*!
 * Error level logging.
 *
 * @relates comp_compositor
 */
#define COMP_ERROR(c, ...) U_LOG_IFL_E(c->settings.log_level, __VA_ARGS__);

/*!
 * Mode printing.
 *
 * @relates comp_compositor
 */
#define COMP_PRINT_MODE(c, ...)                                                                                        \
	if (c->settings.print_modes) {                                                                                 \
		U_LOG_I(__VA_ARGS__);                                                                                  \
	}


#ifdef __cplusplus
}
#endif

