// Copyright 2019-2024, Collabora, Ltd.
// Copyright 2025-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Main compositor written using Vulkan implementation.
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @author Lubosz Sarnecki <lubosz.sarnecki@collabora.com>
 * @author Rylie Pavlik <rylie.pavlik@collabora.com>
 * @author Moshi Turner <moshiturner@protonmail.com>
 * @ingroup comp_main
 *
 *
 * begin_frame and end_frame delimit the application's work on graphics for a
 * single frame. end_frame updates our estimate of the current estimated app
 * graphics duration, as well as the "swap interval" for scheduling the
 * application.
 *
 * We have some known overhead work required to composite a frame: eventually
 * this may be measured as well. Overhead plus the estimated app render duration
 * is compared to the frame duration: if it's longer, then we go to a "swap
 * interval" of 2.
 *
 * wait_frame must be the one to produce the next predicted display time,
 * because we cannot distinguish two sequential wait_frame calls (an app
 * skipping a frame) from an OS scheduling blip causing the second wait_frame to
 * happen before the first begin_frame actually gets executed. It cannot use the
 * last display time in this computation for this reason. (Except perhaps to
 * align the period at a sub-frame level? e.g. should be a multiple of the frame
 * duration after the last displayed time).
 *
 * wait_frame should not actually produce the predicted display time until it's
 * done waiting: it should wake up once a frame and see what the current swap
 * interval suggests: this handles the case where end_frame changes the swap
 * interval from 2 to 1 during a wait_frame call. (That is, we should wait until
 * whichever is closer of the next vsync or the time we currently predict we
 * should release the app.)
 *
 * Sleeping can be a bit hairy: in general right now we'll use a combination of
 * operating system sleeps and busy-waits (for fine-grained waiting). Some
 * platforms provide vsync-related sync primitives that may get us closer to our
 * desired time. This is also convenient for the "wait until next frame"
 * behavior.
 */

#include "xrt/xrt_compiler.h"
#include "xrt/xrt_compositor.h"
#include "xrt/xrt_config_have.h"
#include "xrt/xrt_results.h"

#include "math/m_api.h"

#include "os/os_time.h"

#include "util/u_var.h"
#include "util/u_misc.h"
#include "util/u_time.h"
#include "util/u_debug.h"
#include "util/u_pacing.h"
#include "util/u_handles.h"
#include "util/u_trace_marker.h"
#include "util/u_pretty_print.h"
#include "util/u_distortion_mesh.h"
#include "util/u_verify.h"

#include "util/comp_vulkan.h"
#include "util/hwrx_sysui.h"
#include "main/hwrx_ctrl.h"
#include "main/comp_compositor.h"
#include "main/comp_frame.h"

#ifdef XRT_FEATURE_WINDOW_PEEK
#include "main/comp_window_peek.h"
#endif
#include "main/comp_desktop_preview.h"
#include "main/comp_gamewin.h"

#include "multi/comp_multi_interface.h"

#include <math.h>
#include <stdio.h>
#include <assert.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#ifdef XRT_GRAPHICS_SYNC_HANDLE_IS_FD
#include <unistd.h>

#ifdef XRT_OS_WINDOWS
#include <windows.h>
#endif
#endif

#ifdef XRT_OS_ANDROID
#include "android/android_custom_surface.h"
#include "android/android_globals.h"
#include <dlfcn.h>
#endif

#define WINDOW_TITLE "Monado"

DEBUG_GET_ONCE_BOOL_OPTION(disable_deferred, "XRT_COMPOSITOR_DISABLE_DEFERRED", false)


/*
 *
 * Helper functions.
 *
 */

static double
ns_to_ms(int64_t ns)
{
	double ms = ((double)ns) * 1. / 1000. * 1. / 1000.;
	return ms;
}

static double
ts_ms(void)
{
	int64_t monotonic = os_monotonic_get_ns();
	return ns_to_ms(monotonic);
}

static int64_t g_dbg_last_predict_ns;
static int64_t g_dbg_commit_start_ns;
static int64_t g_dbg_after_submit_ns;

static struct vk_bundle *
get_vk(struct comp_compositor *c)
{
	return &c->base.vk;
}


/*
 *
 * Compositor functions.
 *
 */

static bool
compositor_init_window_post_vulkan(struct comp_compositor *c);
static bool
compositor_init_swapchain(struct comp_compositor *c);
static bool
compositor_init_renderer(struct comp_compositor *c);

static void
compositor_session_cleanup(struct comp_compositor *c);

static xrt_result_t
compositor_begin_session(struct xrt_compositor *xc, const struct xrt_begin_session_info *info)
{
	struct comp_compositor *c = comp_compositor(xc);
	COMP_DEBUG(c, "BEGIN_SESSION");

	// clang-format off
	if (c->deferred_surface) {
		if (c->target != NULL && c->r != NULL) {
			// Window and renderer survived from an earlier session on this
			// compositor; nothing else to re-init.
			return XRT_SUCCESS;
		}
		if (!compositor_init_window_post_vulkan(c) ||
		    !compositor_init_swapchain(c) ||
		    !compositor_init_renderer(c)) {
			COMP_ERROR(c, "Failed to init compositor %p", (void *)c);
			compositor_session_cleanup(c);
			return XRT_ERROR_VULKAN;
		}
		comp_target_set_title(c->target, WINDOW_TITLE);
		comp_renderer_add_debug_vars(c->r);
	}
	// clang-format on

	return XRT_SUCCESS;
}

static xrt_result_t
compositor_end_session(struct xrt_compositor *xc)
{
	struct comp_compositor *c = comp_compositor(xc);
	COMP_DEBUG(c, "END_SESSION");

	compositor_session_cleanup(c);

	return XRT_SUCCESS;
}

static void
compositor_session_cleanup(struct comp_compositor *c)
{
	if (c->deferred_surface) {
		// Make sure we don't have anything to destroy.
		COMP_INFO(c, "TEARDOWN end_session: garbage collect start");
		comp_swapchain_shared_garbage_collect(&c->base.cscs);
		COMP_INFO(c, "TEARDOWN end_session: renderer destroy start");
		comp_renderer_destroy(&c->r);
		COMP_INFO(c, "TEARDOWN end_session: renderer gone");
		comp_gamewin_destroy(&c->gamewin);
		comp_desktop_preview_destroy(&c->preview);
#ifdef XRT_FEATURE_WINDOW_PEEK
		comp_window_peek_destroy(&c->peek);
#endif
		COMP_INFO(c, "TEARDOWN end_session: target destroy start");
		comp_target_destroy(&c->target);
		COMP_INFO(c, "TEARDOWN end_session: target gone");
	}
}

static xrt_result_t
compositor_predict_frame(struct xrt_compositor *xc,
                         int64_t *out_frame_id,
                         int64_t *out_wake_time_ns,
                         int64_t *out_predicted_gpu_time_ns,
                         int64_t *out_predicted_display_time_ns,
                         int64_t *out_predicted_display_period_ns)
{
	COMP_TRACE_MARKER();

	struct comp_compositor *c = comp_compositor(xc);

	COMP_SPEW(c, "PREDICT_FRAME");

	comp_target_update_timings(c->target);

	assert(comp_frame_is_invalid_locked(&c->frame.waited));

	int64_t frame_id = -1;
	comp_target_allocate_frame(c->target, &frame_id);

	if (c->xdev != NULL && c->xdev->supported.compositor_info) {
		struct xrt_device_compositor_mode xdev_mode = {.frame_interval_ns = c->frame_interval_ns};
		struct xrt_device_compositor_info xdev_comp_info = {0};
		xrt_result_t xret = xrt_device_get_compositor_info(c->xdev, &xdev_mode, &xdev_comp_info);
		if (xret == XRT_SUCCESS && xdev_comp_info.has_first_pixel_out_to_photons &&
		    xdev_comp_info.first_pixel_out_to_photons_ns) {
			comp_target_update_present_offset(c->target, frame_id,
			                                  xdev_comp_info.first_pixel_out_to_photons_ns);
		}
	}

	int64_t wake_up_time_ns = 0;
	int64_t present_slop_ns = 0;
	int64_t desired_present_time_ns = 0;
	int64_t predicted_display_time_ns = 0;
	comp_target_calc_frame_pacing(   //
	    c->target,                   //
	    frame_id,                    //
	    &wake_up_time_ns,            //
	    &desired_present_time_ns,    //
	    &present_slop_ns,            //
	    &predicted_display_time_ns); //

	c->frame.waited.id = frame_id;
	c->frame.waited.desired_present_time_ns = desired_present_time_ns;
	c->frame.waited.present_slop_ns = present_slop_ns;
	c->frame.waited.predicted_display_time_ns = predicted_display_time_ns;

	*out_frame_id = frame_id;
	*out_wake_time_ns = wake_up_time_ns;
	*out_predicted_gpu_time_ns = desired_present_time_ns; // Not quite right but close enough.
	*out_predicted_display_time_ns = predicted_display_time_ns;
	*out_predicted_display_period_ns = c->frame_interval_ns;

	{
		// Frame cadence probe: once a second report how many frames were
		// predicted, the mean interval, and how far ahead the display time is.
		static int64_t window_start_ns;
		static int64_t frames;
		static int64_t sum_interval_ns;
		static int64_t last_ns;
		static int64_t sum_lead_ns;

		int64_t now_ns = os_monotonic_get_ns();
		if (window_start_ns == 0) {
			window_start_ns = now_ns;
			last_ns = now_ns;
		}
		if (last_ns > window_start_ns) {
			sum_interval_ns += now_ns - last_ns;
		}
		last_ns = now_ns;
		sum_lead_ns += predicted_display_time_ns - now_ns;
		frames++;

		if (now_ns - window_start_ns >= 1000000000LL) {
			double secs = (double)(now_ns - window_start_ns) / 1e9;
			COMP_INFO(c, "cadence: %.1f fps, mean interval %.2fms, lead %.2fms",
			          (double)frames / secs,
			          (frames > 1 ? (double)sum_interval_ns / (double)(frames - 1) / 1e6 : 0.0),
			          (double)sum_lead_ns / (double)frames / 1e6);
			window_start_ns = now_ns;
			frames = 0;
			sum_interval_ns = 0;
			sum_lead_ns = 0;
		}
	}

	g_dbg_last_predict_ns = os_monotonic_get_ns();
	return XRT_SUCCESS;
}

static xrt_result_t
compositor_mark_frame(struct xrt_compositor *xc,
                      int64_t frame_id,
                      enum xrt_compositor_frame_point point,
                      int64_t when_ns)
{
	COMP_TRACE_MARKER();

	struct comp_compositor *c = comp_compositor(xc);

	COMP_SPEW(c, "MARK_FRAME %i", point);

	switch (point) {
	case XRT_COMPOSITOR_FRAME_POINT_WOKE:
		comp_target_mark_wake_up(c->target, frame_id, when_ns);
		return XRT_SUCCESS;
	default: assert(false);
	}
	return XRT_ERROR_VULKAN;
}

static xrt_result_t
compositor_begin_frame(struct xrt_compositor *xc, int64_t frame_id)
{
	struct comp_compositor *c = comp_compositor(xc);
	COMP_SPEW(c, "BEGIN_FRAME");
	c->app_profiling.last_begin = os_monotonic_get_ns();
	return XRT_SUCCESS;
}

static xrt_result_t
compositor_discard_frame(struct xrt_compositor *xc, int64_t frame_id)
{
	struct comp_compositor *c = comp_compositor(xc);
	COMP_SPEW(c, "DISCARD_FRAME at %8.3fms", ts_ms());
	return XRT_SUCCESS;
}

/*!
 * We have a fast path for single projection layer that goes directly
 * to the distortion shader, so no need to use the layer renderer.
 */
static bool
can_do_one_projection_layer_fast_path(struct comp_compositor *c)
{
	if (c->base.layer_accum.layer_count != 1) {
		return false;
	}
	// The passthrough background adds a second layer; no fast path then.
	if (comp_passthrough_active(c)) {
		return false;
	}

	struct comp_layer *layer = &c->base.layer_accum.layers[0];
	if (layer->data.flags & XRT_LAYER_COMPOSITION_COLOR_BIAS_SCALE) {
		return false;
	}

	enum xrt_layer_type type = layer->data.type;

	// Check if chroma key is active for projection layers
	if (type == XRT_LAYER_PROJECTION) {
		if (layer->data.proj.chroma_key.curve > 0.0f) {
			return false;
		}
	} else if (type == XRT_LAYER_PROJECTION_DEPTH) {
		if (layer->data.depth.chroma_key.curve > 0.0f) {
			return false;
		}
	}

	// Handled by the distortion shader.
	return type == XRT_LAYER_PROJECTION || //
	       type == XRT_LAYER_PROJECTION_DEPTH;
}

static XRT_CHECK_RESULT xrt_result_t
compositor_layer_commit(struct xrt_compositor *xc, xrt_graphics_sync_handle_t sync_handle)
{
	COMP_TRACE_MARKER();

	{
		static int32_t canary = 0;
		if (canary < 3) {
			canary++;
			U_LOG_I("HWRX-CANARY compose called xc=%p", (void *)xc);
		}
	}

	struct comp_compositor *c = comp_compositor(xc);

	COMP_SPEW(c, "LAYER_COMMIT at %8.3fms", ts_ms());
	g_dbg_commit_start_ns = os_monotonic_get_ns();

	/*
	 * Play area visuals stay in the runtime; desktop / runtime menu /
	 * calibration space are standalone overlay applications now. This call
	 * publishes the controller snapshot to the overlays and consumes their
	 * commands (recenter, live IPD, calibration open/close).
	 */
	comp_play_visual_submit(c);
	// Upload a new camera frame (if any) for the passthrough background layer.
	comp_passthrough_submit(c);
	hwrx_ctrl_runtime_poll();
	g_dbg_after_submit_ns = os_monotonic_get_ns();

	/*
	 * We have a fast path for single projection layer that goes directly
	 * to the distortion shader, so no need to use the layer renderer.
	 */
	bool fast_path =                              //
	    !c->peek &&                               //
	    !c->mirroring_to_debug_gui &&             //
	    !c->debug.disable_fast_path &&            //
	    can_do_one_projection_layer_fast_path(c); //
	c->base.frame_params.one_projection_layer_fast_path = fast_path;


	u_graphics_sync_unref(&sync_handle);

	// Do the drawing
	int64_t t_draw_start = os_monotonic_get_ns();
	xrt_result_t xret = comp_renderer_draw(c->r);
	int64_t t_draw_end = os_monotonic_get_ns();
	if (xret != XRT_SUCCESS) {
		return xret;
	}

	{
		// Compose cost probe: how long one composed frame takes on the CPU side,
		// which is what decides whether the next vblank can still be caught.
		// 每帧耗时除均值/最大值外同时记录 P50/P95/P99：偶发长帧比均值更影响主观流畅度，
		// 固定 1 秒窗口最多 512 个样本，秒末排序一次，开销可忽略。
		enum
		{
			COMPOSE_SAMPLE_CAP = 512,
		};
		static int64_t window_start_ns;
		static int64_t frames;
		static int64_t sum_ns;
		static int64_t max_ns;
		static int64_t samples_ns[COMPOSE_SAMPLE_CAP];
		static int sample_count;
		if (window_start_ns == 0) {
			window_start_ns = t_draw_start;
		}
		int64_t cost = t_draw_end - t_draw_start;
		sum_ns += cost;
		if (cost > max_ns) {
			max_ns = cost;
		}
		if (sample_count < COMPOSE_SAMPLE_CAP) {
			samples_ns[sample_count++] = cost;
		}
		frames++;
		if (t_draw_end - window_start_ns >= 1000000000LL) {
			double secs = (double)(t_draw_end - window_start_ns) / 1e9;
			int64_t sorted[COMPOSE_SAMPLE_CAP];
			int n = sample_count;
			for (int i = 0; i < n; i++) {
				sorted[i] = samples_ns[i];
			}
			for (int i = 1; i < n; i++) {
				int64_t key = sorted[i];
				int j = i - 1;
				while (j >= 0 && sorted[j] > key) {
					sorted[j + 1] = sorted[j];
					j--;
				}
				sorted[j + 1] = key;
			}
			double p50 = n > 0 ? (double)sorted[(n - 1) * 50 / 100] / 1e6 : 0.0;
			double p95 = n > 0 ? (double)sorted[(n - 1) * 95 / 100] / 1e6 : 0.0;
			double p99 = n > 0 ? (double)sorted[(n - 1) * 99 / 100] / 1e6 : 0.0;
			COMP_INFO(c,"compose: %.1f/s cost mean %.2fms max %.2fms p50 %.2fms p95 %.2fms p99 %.2fms",
			          (double)frames / secs,
			          (double)sum_ns / (double)(frames > 0 ? frames : 1) / 1e6,
			          (double)max_ns / 1e6, p50, p95, p99);
			/* 发布给呼出菜单里的性能监控 HUD（共享内存，1 秒一次，开销可忽略）。 */
			hwrx_ctrl_publish_perf_compose((double)frames / secs,
			                               (double)sum_ns / (double)(frames > 0 ? frames : 1) / 1e6, p95, p99);
			window_start_ns = t_draw_end;
			frames = 0;
			sum_ns = 0;
			max_ns = 0;
			sample_count = 0;
		}
	}

	u_frame_times_widget_push_sample(&c->compositor_frame_times, os_monotonic_get_ns());

	// Record the time of this frame.
	c->last_frame_time_ns = os_monotonic_get_ns();
	c->app_profiling.last_end = c->last_frame_time_ns;


	COMP_SPEW(c, "LAYER_COMMIT finished drawing at %8.3fms", ns_to_ms(c->last_frame_time_ns));

	// Now is a good point to garbage collect.
	comp_swapchain_shared_garbage_collect(&c->base.cscs);

	{
		static int64_t s_win, s_cnt, s_iv, s_gap, s_wait, s_dur, s_last_pred, s_last_end;
		static int64_t s_pre, s_draw, s_tail;
		int64_t t_end = os_monotonic_get_ns();
		int64_t pred = g_dbg_last_predict_ns;
		if (s_win == 0) {
			s_win = t_end;
			s_last_pred = pred;
			s_last_end = t_end;
		}
		if (pred > s_last_pred) {
			s_iv += pred - s_last_pred;
			s_gap += pred - s_last_end;
			s_last_pred = pred;
		}
		int64_t wait = g_dbg_commit_start_ns - pred;
		int64_t dur = t_end - g_dbg_commit_start_ns;
		if (wait > 0 && wait < 1000000000LL) {
			s_wait += wait;
		}
		s_pre += g_dbg_after_submit_ns - g_dbg_commit_start_ns;
		s_draw += t_draw_end - t_draw_start;
		s_tail += t_end - t_draw_end;
		s_dur += dur;
		s_last_end = t_end;
		s_cnt++;
		if (t_end - s_win >= 1000000000LL) {
			double secs = (double)(t_end - s_win) / 1e9;
			COMP_INFO(c, "loop2: %.1f/s iv %.1fms gap %.1fms wait %.1fms dur %.1fms pre %.1fms draw %.1fms tail %.1fms",
			          (double)s_cnt / secs,
			          s_cnt > 1 ? (double)s_iv / (double)(s_cnt - 1) / 1e6 : 0.0,
			          s_cnt > 1 ? (double)s_gap / (double)(s_cnt - 1) / 1e6 : 0.0,
			          (double)s_wait / (double)s_cnt / 1e6,
			          (double)s_dur / (double)s_cnt / 1e6,
			          (double)s_pre / (double)s_cnt / 1e6,
			          (double)s_draw / (double)s_cnt / 1e6,
			          (double)s_tail / (double)s_cnt / 1e6);
			s_win = t_end;
			s_cnt = s_iv = s_gap = s_wait = s_dur = s_pre = s_draw = s_tail = 0;
		}
	}

	return XRT_SUCCESS;
}

/*
 * Play area (chaperone) bounds.
 *
 * OpenXR asks the compositor for the STAGE bounds rectangle. Huawei XR Project
 * keeps the rectangle in the usual config file and exports it as two env vars:
 *
 *   HUAWEI_PLAY_W / HUAWEI_PLAY_H   play area size in meters (X and Z)
 *
 * A missing, zero or negative value means "no play area": we answer with
 * XRT_SPACE_BOUNDS_UNAVAILABLE, which the OpenXR layer turns into
 * XR_SPACE_BOUNDS_UNAVAILABLE with a 0x0 extent, as the spec requires.
 */
static xrt_result_t
compositor_get_reference_bounds_rect(struct xrt_compositor *xc,
                                     enum xrt_reference_space_type reference_space_type,
                                     struct xrt_vec2 *bounds)
{
	if (bounds == NULL) {
		return XRT_ERROR_IPC_FAILURE;
	}

	/* Bounds only exist for the stage space; everything else is unavailable. */
	if (reference_space_type != XRT_SPACE_REFERENCE_TYPE_STAGE) {
		*bounds = (struct xrt_vec2){0.0f, 0.0f};
		return XRT_SPACE_BOUNDS_UNAVAILABLE;
	}

	float w = 0.0f;
	float h = 0.0f;

	/*
	 * A cylinder is only a visual fence: XrExtent2Df can describe a rectangle
	 * and nothing else. Never answer with the bounding square of the circle --
	 * an app would then believe the four corners are walkable. Answer with the
	 * inscribed square instead (side = radius * sqrt(2)), which is always
	 * inside the fence.
	 */
	const char *env_r = getenv("HUAWEI_PLAY_RADIUS");
	if (env_r != NULL) {
		float radius = (float)atof(env_r);
		if (radius > 0.0f) {
			w = radius * 1.41421356f;
			h = w;

			bounds->x = w;
			bounds->y = h;
			U_LOG_I("Play area bounds: %.2f x %.2f m (stage, inscribed in a %.2f m circle)",
			        (double)w, (double)h, (double)radius);
			return XRT_SUCCESS;
		}
	}

	const char *env_w = getenv("HUAWEI_PLAY_W");
	const char *env_h = getenv("HUAWEI_PLAY_H");
	if (env_w != NULL) {
		w = (float)atof(env_w);
	}
	if (env_h != NULL) {
		h = (float)atof(env_h);
	}

	if (!(w > 0.0f) || !(h > 0.0f)) {
		*bounds = (struct xrt_vec2){0.0f, 0.0f};
		return XRT_SPACE_BOUNDS_UNAVAILABLE;
	}

	bounds->x = w;
	bounds->y = h;

	U_LOG_I("Play area bounds: %.2f x %.2f m (stage)", (double)w, (double)h);

	return XRT_SUCCESS;
}

static xrt_result_t
compositor_get_display_refresh_rate(struct xrt_compositor *xc, float *out_display_refresh_rate_hz)
{
#ifdef XRT_OS_ANDROID
	*out_display_refresh_rate_hz =
	    android_custom_surface_get_display_refresh_rate(android_globals_get_vm(), android_globals_get_context());
#else
	struct comp_compositor *c = comp_compositor(xc);

	if (c->target && c->target->get_current_refresh_rate) {
		return comp_target_get_current_refresh_rate(c->target, out_display_refresh_rate_hz);
	} else {
		*out_display_refresh_rate_hz = (float)(1. / time_ns_to_s(c->frame_interval_ns));
	}
#endif

	return XRT_SUCCESS;
}

static xrt_result_t
compositor_request_display_refresh_rate(struct xrt_compositor *xc, float display_refresh_rate_hz)
{
#ifdef XRT_OS_ANDROID
	// @todo Remove when clang-format is updated in CI
	// clang-format off
	typedef int32_t (*PF_SETFRAMERATE)(ANativeWindow * window, float frameRate, int8_t compatibility);
	// clang-format on

	// Note that this will just increment the reference count, rather than actually load it again,
	// since we are linked for other symbols too.
	void *android_handle = dlopen("libandroid.so", RTLD_NOW);
	if (android_handle == NULL) {
		U_LOG_E("failed to open libandroid.so");
		return XRT_SUCCESS;
	}

	PF_SETFRAMERATE set_frame_rate = (PF_SETFRAMERATE)dlsym(android_handle, "ANativeWindow_setFrameRate");
	if (!set_frame_rate) {
		U_LOG_E("ANativeWindow_setFrameRate not found");
		dlclose(android_handle);
		return XRT_SUCCESS;
	}
	struct ANativeWindow *window = (struct ANativeWindow *)android_globals_get_window();
	if (window == NULL || (set_frame_rate(window, display_refresh_rate_hz, 1) != 0)) {
		U_LOG_E("set_frame_rate error");
	}
	dlclose(android_handle);
#else
	struct comp_compositor *c = comp_compositor(xc);
	if (c->target && c->target->request_refresh_rate) {
		xrt_result_t result = comp_target_request_refresh_rate(c->target, display_refresh_rate_hz);
		// Assume refresh rate change is immediate
		if (result == XRT_SUCCESS) {
			c->frame_interval_ns = U_TIME_1S_IN_NS / display_refresh_rate_hz;
			compositor_update_refresh_rate_info(c);
		}
		return result;
	}

	// No target callback: only the current rate is actually supported.
	float current_hz = (float)(U_TIME_1S_IN_NS / (double)c->frame_interval_ns);
	float diff_hz = display_refresh_rate_hz - current_hz;
	if (diff_hz < 0.0f) {
		diff_hz = -diff_hz;
	}
	if (diff_hz > 0.5f) {
		U_LOG_W("Refresh rate request %.2f Hz rejected: only current %.2f Hz is supported", display_refresh_rate_hz,
		        current_hz);
		return XRT_ERROR_FEATURE_NOT_SUPPORTED;
	}
#endif
	return XRT_SUCCESS;
}

void
compositor_update_refresh_rate_info(struct comp_compositor *c)
{
	if (c == NULL || c->xsysc == NULL || c->frame_interval_ns <= 0) {
		return;
	}
	struct xrt_system_compositor_info *info = &c->xsysc->info;
	info->refresh_rate_count = 1;
	info->refresh_rates_hz[0] = (float)(1. / time_ns_to_s(c->frame_interval_ns));
}

static void
compositor_destroy(struct xrt_compositor *xc)
{
	struct comp_compositor *c = comp_compositor(xc);
	struct vk_bundle *vk = get_vk(c);

	COMP_DEBUG(c, "COMP_DESTROY");
	COMP_INFO(c, "TEARDOWN destroy: begin");

	// Need to do this as early as possible.
	u_var_remove_root(c);

	// Desktop, runtime menu and calibration space moved to hwrx-overlay; the
	// runtime only owns the control channel they talk to.
	COMP_INFO(c, "TEARDOWN destroy: begin (overlay control channel persists)");

	// Destroy any Vulkan resources, even if not used.
	chl_scratch_free_resources(&c->scratch, &c->nr);

	// Destroy the scratch images fully, we initialized all of them.
	chl_scratch_fini(&c->scratch);

	// Make sure we don't have anything to destroy.
	comp_swapchain_shared_garbage_collect(&c->base.cscs);

	// Must be destroyed before Vulkan.
	COMP_INFO(c, "TEARDOWN destroy: cscs destroy start");
	comp_swapchain_shared_destroy(&c->base.cscs, vk);
	COMP_INFO(c, "TEARDOWN destroy: cscs destroy done");

	COMP_INFO(c, "TEARDOWN destroy: renderer destroy start");
	comp_renderer_destroy(&c->r);
	COMP_INFO(c, "TEARDOWN destroy: renderer done");
	comp_gamewin_destroy(&c->gamewin);
	comp_desktop_preview_destroy(&c->preview);

#ifdef XRT_FEATURE_WINDOW_PEEK
	comp_window_peek_destroy(&c->peek);
#endif

	// Does NULL checking.
	COMP_INFO(c, "TEARDOWN destroy: target destroy start");
	comp_target_destroy(&c->target);
	COMP_INFO(c, "TEARDOWN destroy: target done");

	// Only depends on vk_bundle and shaders.
	render_resources_fini(&c->nr);

	// As long as vk_bundle is valid it's safe to call this function.
	render_shaders_fini(&c->shaders, vk);

	if (vk->device != VK_NULL_HANDLE) {
		vk->vkDestroyDevice(vk->device, NULL);
		vk->device = VK_NULL_HANDLE;
	}

	vk_deinit_mutex(vk);

	if (vk->instance != VK_NULL_HANDLE) {
		vk->vkDestroyInstance(vk->instance, NULL);
		vk->instance = VK_NULL_HANDLE;
	}

	// Can do this now.
	u_frame_times_widget_teardown(&c->compositor_frame_times);

	comp_base_fini(&c->base);

	free(c);
}


/*
 *
 * xdev functions.
 *
 */

static bool
compositor_check_and_prepare_xdev(struct comp_compositor *c, struct xrt_device *xdev)
{
	COMP_TRACE_MARKER();

	// clang-format off
	bool has_none = (xdev->hmd->distortion.models & XRT_DISTORTION_MODEL_NONE) != 0;
	bool has_meshuv = (xdev->hmd->distortion.models & XRT_DISTORTION_MODEL_MESHUV) != 0;
	bool has_compute = (xdev->hmd->distortion.models & XRT_DISTORTION_MODEL_COMPUTE) != 0;
	// clang-format on

	// Everything is okay! :D
	if (has_meshuv) {
		return true;
	}

	if (!has_none && !has_compute) {
		COMP_ERROR(c, "The xdev '%s' didn't have none nor compute distortion.", xdev->str);
		return false;
	}

	COMP_WARN(c,
	          "Had to fill in meshuv on xdev '%s', "
	          "this should be done in the driver.",
	          xdev->str);

	u_distortion_mesh_fill_in_compute(xdev);

	// clang-format off
	has_meshuv = (xdev->hmd->distortion.models & XRT_DISTORTION_MODEL_MESHUV) != 0;
	// clang-format on

	if (has_meshuv) {
		return true;
	}

	COMP_ERROR(c, "Failed to fill in meshuv on the xdev '%s'.", xdev->str);

	return false;
}


/*
 *
 * Vulkan functions.
 *
 */

// If any of these lists are updated, please also update the appropriate column
// in `vulkan-extensions.md`

static const char *instance_extensions_common[] = {
    COMP_INSTANCE_EXTENSIONS_COMMON,
};

static const char *optional_instance_extensions[] = {
#ifdef VK_KHR_get_surface_capabilities2
    VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
#endif
#ifdef VK_EXT_swapchain_colorspace
    VK_EXT_SWAPCHAIN_COLORSPACE_EXTENSION_NAME,
#endif
#ifdef VK_KHR_get_surface_capabilities2
    VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
#endif
#ifdef VK_EXT_display_surface_counter
    VK_EXT_DISPLAY_SURFACE_COUNTER_EXTENSION_NAME,
#endif
#if defined VK_EXT_debug_utils && !defined NDEBUG
    VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
#endif
};

// Note: Keep synchronized with comp_vk_glue - we should have everything they
// do, plus VK_KHR_SWAPCHAIN_EXTENSION_NAME
static const char *required_device_extensions[] = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME,                 //
    VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME,      //
    VK_KHR_EXTERNAL_FENCE_EXTENSION_NAME,            //
    VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,           //
    VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,        //
    VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME, //

// Platform version of "external_memory"
#if defined(XRT_GRAPHICS_BUFFER_HANDLE_IS_FD)
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,

#elif defined(XRT_GRAPHICS_BUFFER_HANDLE_IS_AHARDWAREBUFFER)
    VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME,
    VK_KHR_SAMPLER_YCBCR_CONVERSION_EXTENSION_NAME,
    VK_KHR_MAINTENANCE_1_EXTENSION_NAME,
    VK_KHR_BIND_MEMORY_2_EXTENSION_NAME,
    VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,

#elif defined(XRT_GRAPHICS_BUFFER_HANDLE_IS_WIN32_HANDLE)
    VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME,

#else
#error "Need port!"
#endif

// Platform version of "external_fence" and "external_semaphore"
#if defined(XRT_GRAPHICS_SYNC_HANDLE_IS_FD) // Optional

#elif defined(XRT_GRAPHICS_SYNC_HANDLE_IS_WIN32_HANDLE)
    VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME,
    VK_KHR_EXTERNAL_FENCE_WIN32_EXTENSION_NAME,

#else
#error "Need port!"
#endif
};

static const char *optional_device_extensions[] = {
    VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME, //
    VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME,   //

// Platform version of "external_fence" and "external_semaphore"
#if defined(XRT_GRAPHICS_SYNC_HANDLE_IS_FD)
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, //
    VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME,     //

#elif defined(XRT_GRAPHICS_SYNC_HANDLE_IS_WIN32_HANDLE) // Not optional
#elif defined(XRT_GRAPHICS_BUFFER_HANDLE_IS_AHARDWAREBUFFER)
#if defined(VK_ANDROID_external_format_resolve)
    // Requires Vulkan 1.3.268.1
    VK_ANDROID_EXTERNAL_FORMAT_RESOLVE_EXTENSION_NAME //
#endif
#else
#error "Need port!"
#endif

#ifdef VK_KHR_present_id
    VK_KHR_PRESENT_ID_EXTENSION_NAME,
#endif
#ifdef VK_KHR_present_id2
    VK_KHR_PRESENT_ID_2_EXTENSION_NAME,
#endif
#ifdef VK_KHR_present_wait
    VK_KHR_PRESENT_WAIT_EXTENSION_NAME,
#endif
#ifdef VK_KHR_present_wait2
    VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME,
#endif
#ifdef VK_KHR_format_feature_flags2
    VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME,
#endif
#ifdef VK_KHR_global_priority
    VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME,
#endif
#ifdef VK_KHR_image_format_list
    VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME,
#endif
#ifdef VK_KHR_maintenance1
    VK_KHR_MAINTENANCE_1_EXTENSION_NAME,
#endif
#ifdef VK_KHR_maintenance2
    VK_KHR_MAINTENANCE_2_EXTENSION_NAME,
#endif
#ifdef VK_KHR_timeline_semaphore
    VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
#endif
#ifdef VK_EXT_calibrated_timestamps
    VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,
#endif
#ifdef VK_KHR_calibrated_timestamps
    VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME,
#endif
#ifdef VK_EXT_robustness2
    VK_EXT_ROBUSTNESS_2_EXTENSION_NAME,
#endif
#ifdef VK_EXT_full_screen_exclusive
    VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME,
#endif
#ifdef VK_EXT_display_control
    VK_EXT_DISPLAY_CONTROL_EXTENSION_NAME,
#endif
#ifdef VK_KHR_synchronization2
    VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
#endif
#ifdef VK_KHR_shared_presentable_image
    VK_KHR_SHARED_PRESENTABLE_IMAGE_EXTENSION_NAME,
#endif
#ifdef VK_EXT_image_tiling_control
    VK_EXT_IMAGE_TILING_CONTROL_EXTENSION_NAME,
#endif
};

static bool
select_instances_extensions(struct comp_compositor *c,
                            struct u_extension_list_builder *required_builder,
                            struct u_extension_list_builder *optional_builder)
{
#ifdef XRT_FEATURE_WINDOW_PEEK
	if (!comp_window_peek_get_vk_instance_exts(required_builder)) {
		COMP_WARN(c, "Failed to get vulkan instance extensions for peek window.");
	}
#endif
	return true;
}

static bool
compositor_init_vulkan(struct comp_compositor *c)
{
	COMP_TRACE_MARKER();

	assert(c->target_factory != NULL);

	struct vk_bundle *vk = get_vk(c);


	/*
	 * Instance extensions.
	 */

	struct u_extension_list_builder *required_instance_ext_builder = u_extension_list_builder_create();
	struct u_extension_list_builder *optional_instance_ext_builder = u_extension_list_builder_create();

	// Every backend needs at least the common extensions.
	u_extension_list_builder_append_array(       //
	    required_instance_ext_builder,           //
	    instance_extensions_common,              //
	    ARRAY_SIZE(instance_extensions_common)); //

	// Add per target required extensions.
	u_extension_list_builder_append_array(                     //
	    required_instance_ext_builder,                         //
	    c->target_factory->required_instance_extensions,       //
	    c->target_factory->required_instance_extension_count); //

	// Optional instance extensions.
	u_extension_list_builder_append_array(         //
	    optional_instance_ext_builder,             //
	    optional_instance_extensions,              //
	    ARRAY_SIZE(optional_instance_extensions)); //

	if (!select_instances_extensions(c, required_instance_ext_builder, optional_instance_ext_builder)) {
		COMP_ERROR(c, "Failed to select additional instance extensions.");
		u_extension_list_builder_destroy(&required_instance_ext_builder);
		u_extension_list_builder_destroy(&optional_instance_ext_builder);
		return false;
	}

	// Consumes the builder and returns a new list.
	struct u_extension_list *required_instance_ext_list =
	    u_extension_list_builder_build(&required_instance_ext_builder);
	struct u_extension_list *optional_instance_ext_list =
	    u_extension_list_builder_build(&optional_instance_ext_builder);


	/*
	 * Device extensions.
	 */

	struct u_extension_list_builder *required_device_ext_builder = u_extension_list_builder_create();
	struct u_extension_list_builder *optional_device_ext_builder = u_extension_list_builder_create();

	// Required device extensions.
	u_extension_list_builder_append_array(       //
	    required_device_ext_builder,             //
	    required_device_extensions,              //
	    ARRAY_SIZE(required_device_extensions)); //

	// Optional device extensions.
	u_extension_list_builder_append_array(       //
	    optional_device_ext_builder,             //
	    optional_device_extensions,              //
	    ARRAY_SIZE(optional_device_extensions)); //

	// Add per target optional device extensions.
	u_extension_list_builder_append_array(                   //
	    optional_device_ext_builder,                         //
	    c->target_factory->optional_device_extensions,       //
	    c->target_factory->optional_device_extension_count); //

	// Consumes the builder and returns a new list.
	struct u_extension_list *required_device_ext_list =
	    u_extension_list_builder_build(&required_device_ext_builder);
	struct u_extension_list *optional_device_ext_list =
	    u_extension_list_builder_build(&optional_device_ext_builder);

	// Select required Vulkan version, suitable for both compositor and target
	uint32_t required_instance_version = MAX(c->target_factory->required_instance_version, VK_API_VERSION_1_0);


	/*
	 * Create the device.
	 */

	bool lookup_with_luid = false;
	xrt_luid_t selected_gpu_luid = {0};
	uint32_t selected_gpu_vendor_id = 0;
	uint32_t selected_gpu_device_id = 0;
#ifdef XRT_OS_WINDOWS
	const char *selected_output_env = getenv("XRT_COMPOSITOR_MONITOR");
	if (selected_output_env != NULL && strncmp(selected_output_env, "HWRX_OUTPUT|1|", 14) == 0) {
		wchar_t resolved_device[64] = {0};
		if (!comp_window_mswin_resolve_selected_adapter_luid(&selected_gpu_luid, resolved_device,
		                                                     ARRAY_SIZE(resolved_device))) {
			COMP_ERROR(c,
			           "display output validation failed: saved output is not present or active in "
			           "QueryDisplayConfig (%s); refusing to start on another GPU/display",
			           selected_output_env);
			return false;
		}
		const char *pci = strstr(selected_output_env, "PCI/VEN_");
		if (pci != NULL) {
			unsigned int ven = 0, dev = 0;
			if (sscanf(pci, "PCI/VEN_%4X&DEV_%4X", &ven, &dev) == 2) {
				selected_gpu_vendor_id = (uint32_t)ven;
				selected_gpu_device_id = (uint32_t)dev;
			}
		}
		LUID win_luid = {0};
		memcpy(&win_luid, &selected_gpu_luid, sizeof(win_luid));
		COMP_INFO(c,
		          "display output resolved: view=%ls source adapter LUID=0x%08lX:%08lX "
		          "PCI=0x%04X:0x%04X; will select the matching Vulkan physical device",
		          resolved_device, (unsigned long)win_luid.HighPart, (unsigned long)win_luid.LowPart,
		          selected_gpu_vendor_id, selected_gpu_device_id);
		lookup_with_luid = true;
	}
#endif

	struct comp_vulkan_arguments vk_args = {
	    .get_instance_proc_address = vkGetInstanceProcAddr,
	    .required_instance_version = required_instance_version,
	    .required_instance_extensions = required_instance_ext_list,
	    .optional_instance_extensions = optional_instance_ext_list,
	    .required_device_extensions = required_device_ext_list,
	    .optional_device_extensions = optional_device_ext_list,
	    .log_level = c->settings.log_level,
	    .only_compute_queue = c->settings.use_compute,
	    .selected_gpu_index = c->settings.selected_gpu_index,
	    .lookup_with_luid = lookup_with_luid,
	    .selected_gpu_luid = selected_gpu_luid,
	    .selected_gpu_vendor_id = selected_gpu_vendor_id,
	    .selected_gpu_device_id = selected_gpu_device_id,
	    .client_gpu_index = c->settings.client_gpu_index,
	    .timeline_semaphore = true, // Flag is optional, not a hard requirement.
	};

	struct comp_vulkan_results vk_res = {0};
	bool bundle_ret = comp_vulkan_init_bundle(vk, &vk_args, &vk_res);

	u_extension_list_destroy(&required_instance_ext_list);
	u_extension_list_destroy(&optional_instance_ext_list);
	u_extension_list_destroy(&required_device_ext_list);
	u_extension_list_destroy(&optional_device_ext_list);

	if (!bundle_ret) {
		return false;
	}

	// clang-format off
	static_assert(ARRAY_SIZE(vk_res.client_gpu_deviceUUID.data) == XRT_UUID_SIZE, "array size mismatch");
	static_assert(ARRAY_SIZE(vk_res.selected_gpu_deviceUUID.data) == XRT_UUID_SIZE, "array size mismatch");
	static_assert(ARRAY_SIZE(vk_res.client_gpu_deviceUUID.data) == ARRAY_SIZE(c->settings.client_gpu_deviceUUID.data), "array size mismatch");
	static_assert(ARRAY_SIZE(vk_res.selected_gpu_deviceUUID.data) == ARRAY_SIZE(c->settings.selected_gpu_deviceUUID.data), "array size mismatch");
	static_assert(ARRAY_SIZE(vk_res.client_gpu_deviceLUID.data) == XRT_LUID_SIZE, "array size mismatch");
	static_assert(ARRAY_SIZE(vk_res.client_gpu_deviceLUID.data) == ARRAY_SIZE(c->settings.client_gpu_deviceLUID.data), "array size mismatch");
	// clang-format on

	c->settings.client_gpu_deviceUUID = vk_res.client_gpu_deviceUUID;
	c->settings.selected_gpu_deviceUUID = vk_res.selected_gpu_deviceUUID;
	c->settings.client_gpu_index = vk_res.client_gpu_index;
	c->settings.selected_gpu_index = vk_res.selected_gpu_index;
	c->settings.client_gpu_deviceLUID = vk_res.client_gpu_deviceLUID;
	c->settings.client_gpu_deviceLUID_valid = vk_res.client_gpu_deviceLUID_valid;

	// Tie the lifetimes of swapchains to Vulkan.
	xrt_result_t xret = comp_swapchain_shared_init(&c->base.cscs, vk);
	if (xret != XRT_SUCCESS) {
		return false;
	}

	return true;
}


/*
 *
 * Other functions.
 *
 */

const struct comp_target_factory *ctfs[] = {
#if defined VK_USE_PLATFORM_WAYLAND_KHR && defined XRT_HAVE_WAYLAND_DIRECT
    &comp_target_factory_direct_wayland,
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
    &comp_target_factory_wayland,
#endif
#ifdef VK_USE_PLATFORM_XLIB_XRANDR_EXT
    &comp_target_factory_direct_randr,
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
    &comp_target_factory_xcb,
#endif
#ifdef XRT_OS_ANDROID
    &comp_target_factory_android,
#endif
#ifdef XRT_OS_WINDOWS
    &comp_target_factory_mswin,
#endif
#ifdef VK_USE_PLATFORM_XLIB_XRANDR_EXT
    &comp_target_factory_direct_nvidia,
#endif
#ifdef VK_USE_PLATFORM_DISPLAY_KHR
    &comp_target_factory_vk_display,
#endif
    &comp_target_factory_debug_image,
};

static void
error_msg_with_list(struct comp_compositor *c, const char *msg)
{
	struct u_pp_sink_stack_only sink;
	u_pp_delegate_t dg = u_pp_sink_stack_only_init(&sink);
	u_pp(dg, "%s, available targets:", msg);
	for (size_t i = 0; i < ARRAY_SIZE(ctfs); i++) {
		u_pp(dg, "\n\t%s: %s", ctfs[i]->identifier, ctfs[i]->name);
	}

	COMP_ERROR(c, "%s", sink.buffer);
}

static bool
compositor_check_deferred(struct comp_compositor *c, const struct comp_target_factory *ctf)
{
	if (debug_get_bool_option_disable_deferred()) {
		COMP_DEBUG(c, "Deferred window initialization globally disabled!");
		return false;
	}

	if (!ctf->is_deferred) {
		return false; // It is not deferred but that's okay.
	}

	COMP_DEBUG(c, "Deferred target backend %s selected!", ctf->name);

	c->target_factory = ctf;
	c->deferred_surface = true;

	return true;
}

static bool
compositor_try_window(struct comp_compositor *c, const struct comp_target_factory *ctf)
{
	COMP_TRACE_MARKER();

	struct comp_target *ct = NULL;

	if (!ctf->create_target(ctf, c, &ct)) {
		return false;
	}

	if (!comp_target_init_pre_vulkan(ct)) {
		ct->destroy(ct);
		return false;
	}

	COMP_DEBUG(c, "Target backend %s initialized!", ct->name);

	c->target_factory = ctf;
	c->target = ct;

	return true;
}

static bool
select_target_factory_from_settings(struct comp_compositor *c, const struct comp_target_factory **out_ctf)
{
	const char *identifier = c->settings.target_identifier;

	if (identifier == NULL) {
		return true; // Didn't ask for a target, all ok.
	}

	for (size_t i = 0; i < ARRAY_SIZE(ctfs); i++) {
		const struct comp_target_factory *ctf = ctfs[i];

		if (strcmp(ctf->identifier, identifier) == 0) {
			*out_ctf = ctf;
			return true;
		}
	}

	char buffer[256];
	snprintf(buffer, ARRAY_SIZE(buffer), "Could not find target factory with identifier '%s'", identifier);
	error_msg_with_list(c, buffer);

	return false; // User asked for a target that we couldn't find, error.
}

static bool
select_target_factory_by_detecting(struct comp_compositor *c, const struct comp_target_factory **out_ctf)
{
	for (size_t i = 0; i < ARRAY_SIZE(ctfs); i++) {
		const struct comp_target_factory *ctf = ctfs[i];

		if (comp_target_factory_detect(ctf, c)) {
			*out_ctf = ctf;
			return true;
		}
	}

	return true; // Didn't detect a target, but that's ok.
}

static bool
compositor_init_window_pre_vulkan(struct comp_compositor *c, const struct comp_target_factory *selected_ctf)
{
	COMP_TRACE_MARKER();

	if (selected_ctf == NULL && !select_target_factory_from_settings(c, &selected_ctf)) {
		return false; // Error!
	}

	if (selected_ctf == NULL && !select_target_factory_by_detecting(c, &selected_ctf)) {
		return false; // Error!
	}

	if (selected_ctf != NULL) {
		// We have selected a target factory, but it needs Vulkan.
		if (selected_ctf->requires_vulkan_for_create) {
			COMP_INFO(c, "Selected %s backend!", selected_ctf->name);
			c->target_factory = selected_ctf;
			return true;
		}

		if (compositor_check_deferred(c, selected_ctf)) {
			return true;
		}

		if (!compositor_try_window(c, selected_ctf)) {
			COMP_ERROR(c, "Failed to init %s backend!", selected_ctf->name);
			return false;
		}

		return true;
	}

	for (size_t i = 0; i < ARRAY_SIZE(ctfs); i++) {
		const struct comp_target_factory *ctf = ctfs[i];

		// Skip targets that requires Vulkan.
		if (ctf->requires_vulkan_for_create) {
			continue;
		}

		if (compositor_check_deferred(c, ctf)) {
			return true;
		}

		if (compositor_try_window(c, ctf)) {
			return true;
		}
	}

	// Nothing worked, giving up.
	error_msg_with_list(c, "Failed to create any target");

	return false;
}

static bool
compositor_init_window_post_vulkan(struct comp_compositor *c)
{
	COMP_TRACE_MARKER();

	assert(c->target_factory != NULL);

	if (c->target != NULL) {
		return true;
	}

	return compositor_try_window(c, c->target_factory);
}

static bool
compositor_init_swapchain(struct comp_compositor *c)
{
	COMP_TRACE_MARKER();

	assert(c->target != NULL);
	assert(c->target_factory != NULL);

	if (comp_target_init_post_vulkan(c->target,                   //
	                                 c->settings.preferred.width, //
	                                 c->settings.preferred.height)) {
		return true;
	}

	COMP_ERROR(c, "Window init_swapchain failed!");

	comp_target_destroy(&c->target);

	return false;
}

static bool
compositor_init_render_resources(struct comp_compositor *c)
{
	COMP_TRACE_MARKER();

	struct vk_bundle *vk = get_vk(c);

	if (!render_shaders_load(&c->shaders, vk)) {
		return false;
	}

	if (!render_resources_init(&c->nr, &c->shaders, get_vk(c), c->xdev)) {
		return false;
	}

	return true;
}

/*! Floor / eye / hand offsets saved by the old calibration menu stay in force.
 *  (Moved here from the removed in-compositor menu.) */
static void
compositor_load_cal_file(struct comp_compositor *c)
{
	char path[512];
	const char *env = getenv("HWRX_CAL_FILE");
	if (env != NULL && env[0] != '\0') {
		snprintf(path, sizeof(path), "%s", env);
	} else {
		snprintf(path, sizeof(path), "%s", "D:\\huawei\\monado\\hwrx.cal.txt");
	}

	FILE *f = fopen(path, "r");
	if (f == NULL) {
		return;
	}

	char line[256];
	while (fgets(line, sizeof(line), f) != NULL) {
		float a = 0.0f, b = 0.0f, d = 0.0f;
		if (sscanf(line, "floor=%f", &a) == 1) {
			c->play.floor_y = a;
			c->play.floor_auto = 0;
		} else if (sscanf(line, "eye=%f", &a) == 1) {
			c->play.eye = a;
		} else if (sscanf(line, "handL=%f,%f,%f", &a, &b, &d) == 3) {
			hwrx_sysui_set_hand_offset(0, (struct xrt_vec3){a, b, d});
		} else if (sscanf(line, "handR=%f,%f,%f", &a, &b, &d) == 3) {
			hwrx_sysui_set_hand_offset(1, (struct xrt_vec3){a, b, d});
		}
	}
	fclose(f);

	COMP_INFO(c, "Calibration: loaded floor %.3f eye %.3f from %s", (double)c->play.floor_y, (double)c->play.eye, path);
}

static bool
compositor_init_renderer(struct comp_compositor *c)
{
	COMP_TRACE_MARKER();

	c->r = comp_renderer_create(c, c->view_extents);

	// Control channel to the standalone overlays (desktop / menu / calib) and
	// the input snapshot they read. Does not need Vulkan, safe to init early.
	hwrx_ctrl_runtime_init();
	compositor_load_cal_file(c);

	// Textures for the play area visuals, needs the Vulkan bundle to exist.
	comp_play_visual_init(c);
	// Camera passthrough background layer (needs Vulkan, like play visuals).
	comp_passthrough_init(c);

#ifdef XRT_FEATURE_WINDOW_PEEK
	c->peek = comp_window_peek_create(c);
#else
	c->peek = NULL;
#endif

	// In-compositor desktop preview window (right eye projection texture) and
	// foreground game window shrinker. Both default off unless configured.
	c->preview = comp_desktop_preview_create(c);
	c->gamewin = comp_gamewin_create(c);

	return c->r != NULL;
}

static xrt_result_t
compositor_get_view_config(struct xrt_compositor_native *xcn,
                           enum xrt_view_type view_type,
                           struct xrt_view_config *out_view_config)
{
	struct comp_compositor *c = container_of(xcn, struct comp_compositor, base.base);

	for (uint32_t i = 0; i < c->view_config_count; i++) {
		if (c->view_configs[i].view_type == view_type) {
			*out_view_config = c->view_configs[i];
			return XRT_SUCCESS;
		}
	}

	return XRT_ERROR_UNSUPPORTED_VIEW_TYPE;
}

/*
 * Play area (chaperone) runtime state.
 *
 * Geometry comes from the play_area section of hwrx.config.json and reaches
 * this file as environment variables:
 *
 *   HUAWEI_PLAY_W / HUAWEI_PLAY_H   rectangle size, meters
 *   HUAWEI_PLAY_RADIUS              cylinder radius, meters (wins over W/H)
 *   HUAWEI_PLAY_WARN                width of the warning band, meters
 *   HUAWEI_PLAY_CX / HUAWEI_PLAY_CZ centre in tracking space, meters
 *
 * The state is also published to the named shared memory block
 * Local\HuaweiXR_PlayArea so that tools and the test client can show it.
 */

#define PLAY_AREA_SHM_MAGIC 0x50415931u // "PAY1"

struct play_area_shm
{
	uint32_t magic;
	int32_t state; //!< 0 inside, 1 warning band, 2 outside
	float dist;    //!< Signed distance to the boundary, meters, negative inside
	float half_w;
	float half_h;
	float radius;
};

static struct
{
	void *ptr;
} g_play_area_shm;

static float
play_area_env(const char *name, float fallback)
{
	const char *v = getenv(name);
	if (v == NULL || v[0] == '\0') {
		return fallback;
	}
	float f = (float)atof(v);
	return f;
}

static void
play_area_shm_publish(struct comp_compositor *c, float dist)
{
#ifdef XRT_OS_WINDOWS
	if (g_play_area_shm.ptr == NULL) {
		HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0,
		                              (DWORD)sizeof(struct play_area_shm), "Local\\HuaweiXR_PlayArea");
		if (h == NULL) {
			return;
		}
		g_play_area_shm.ptr = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(struct play_area_shm));
	}
	if (g_play_area_shm.ptr == NULL) {
		return;
	}

	struct play_area_shm *s = (struct play_area_shm *)g_play_area_shm.ptr;
	s->magic = PLAY_AREA_SHM_MAGIC;
	s->state = c->play.state;
	s->dist = dist;
	s->half_w = c->play.half_w;
	s->half_h = c->play.half_h;
	s->radius = c->play.radius;
#else
	(void)c;
	(void)dist;
#endif
}

/*!
 * The driver owns the floor: it knows where the reference pose was taken. It
 * writes floor=<m> eye=<m> to hwrx.floor.state whenever it re-references, so
 * read that instead of guessing from the first frames. The stat is cheap and
 * the file is only parsed when its timestamp moves.
 */
static void
play_area_floor_poll(struct comp_compositor *c)
{
	static uint64_t stamp;
	static bool seen;

	/* Driver state files live next to HWRX_STATE_FILE (package root), with the
	 * dev path as fallback. */
	const char *st_env = getenv("HWRX_STATE_FILE");
	char state_path[512];
	if (st_env != NULL && st_env[0] != '\0') {
		const char *a = strrchr(st_env, '\\');
		const char *b = strrchr(st_env, '/');
		const char *slash = (b != NULL && (a == NULL || b > a)) ? b : a;
		if (slash != NULL) {
			snprintf(state_path, sizeof(state_path), "%.*s/hwrx.floor.state", (int)(slash - st_env),
			         st_env);
		} else {
			snprintf(state_path, sizeof(state_path), "D:/huawei/monado/hwrx.floor.state");
		}
	} else {
		snprintf(state_path, sizeof(state_path), "D:/huawei/monado/hwrx.floor.state");
	}

	static bool diag;
	WIN32_FILE_ATTRIBUTE_DATA fad;
	if (!GetFileAttributesExA(state_path, GetFileExInfoStandard, &fad)) {
		if (!diag) {
			diag = true;
			U_LOG_W("Play area floor: cannot stat %s (%lu)", state_path, (unsigned long)GetLastError());
		}
		return;
	}

	uint64_t now = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
	if (seen && now == stamp) {
		return;
	}

	FILE *f = fopen(state_path, "r");
	if (f == NULL) {
		return;
	}
	float floor_y = 0.0f;
	float eye = 0.0f;
	if (fscanf(f, "floor=%f eye=%f", &floor_y, &eye) == 2) {
		stamp = now;
		seen = true;
		c->play.floor_y = floor_y;
		c->play.floor_auto = 0;
		COMP_INFO(c, "play area floor %.3f m from the driver (eye %.3f m)", (double)floor_y,
		          (double)eye);
	}
	fclose(f);
}

static void
compositor_play_area_init(struct comp_compositor *c)
{
	float w = play_area_env("HUAWEI_PLAY_W", 0.0f);
	float h = play_area_env("HUAWEI_PLAY_H", 0.0f);
	float radius = play_area_env("HUAWEI_PLAY_RADIUS", 0.0f);

	c->play.enabled = false;
	c->play.cylinder = false;
	c->play.half_w = 0.0f;
	c->play.half_h = 0.0f;
	c->play.radius = 0.0f;
	c->play.warn = play_area_env("HUAWEI_PLAY_WARN", 0.3f);
	c->play.cx = play_area_env("HUAWEI_PLAY_CX", 0.0f);
	c->play.cz = play_area_env("HUAWEI_PLAY_CZ", 0.0f);
	c->play.floor_y = play_area_env("HUAWEI_PLAY_FLOOR", -1.5f);
	// An explicit floor wins: the estimate below only knows an assumed eye
	// height, so a measured value must never be overwritten by it.
	const char *floor_env = getenv("HUAWEI_PLAY_FLOOR");
	c->play.floor_auto = (floor_env == NULL || floor_env[0] == '\0') ? 1 : 0;
	c->play.eye = play_area_env("HUAWEI_PLAY_EYE", 1.55f);
	c->play.floor_sum = 0.0f;
	c->play.floor_n = 0;
	c->play.state = 0;
	c->play.first_update = true;
	c->play.last_log_ns = 0;

	if (radius > 0.0f) {
		c->play.enabled = true;
		c->play.cylinder = true;
		c->play.radius = radius;
		c->play.half_w = radius;
		c->play.half_h = radius;
	} else if (w > 0.0f && h > 0.0f) {
		c->play.enabled = true;
		c->play.half_w = w * 0.5f;
		c->play.half_h = h * 0.5f;
	}

	if (c->play.enabled) {
		COMP_INFO(c, "play area: %s inside %.2f m, warn band %.2f m, centre (%.2f, %.2f)",
		        c->play.cylinder ? "cylinder" : "rectangle",
		        (double)(c->play.cylinder ? c->play.radius : c->play.half_w), (double)c->play.warn,
		        (double)c->play.cx, (double)c->play.cz);
		COMP_INFO(c, "play area floor: %s floor_y=%.3f eye=%.3f m", c->play.floor_auto ? "auto" : "fixed",
		        (double)c->play.floor_y, (double)c->play.eye);
	} else {
		COMP_INFO(c, "play area: disabled (no usable geometry)");
	}
}

void
compositor_play_area_update(struct comp_compositor *c)
{
	if (!c->play.enabled) {
		return;
	}

	struct xrt_pose p = c->base.frame_params.poses[0];
	float dx = p.position.x - c->play.cx;
	float dz = p.position.z - c->play.cz;
	float dist;

	/*
	 * Floor estimate. The 6DoF tracker reports head height relative to where
	 * tracking started, so the floor is not known up front. Average the first
	 * head poses and assume an eye height above the floor; the visuals then
	 * sit on the real ground instead of floating or sinking below it.
	 */
	play_area_floor_poll(c);
	if (c->play.floor_auto) {
		if (c->play.floor_n < 60) {
			c->play.floor_sum += p.position.y;
			c->play.floor_n++;
			c->play.floor_y = c->play.floor_sum / (float)c->play.floor_n - c->play.eye;
		}
	}

	if (c->play.cylinder) {
		dist = sqrtf(dx * dx + dz * dz) - c->play.radius;
	} else {
		float ox = fabsf(dx) - c->play.half_w;
		float oz = fabsf(dz) - c->play.half_h;
		dist = ox > oz ? ox : oz;
	}

	int state = dist > 0.0f ? 2 : (dist > -c->play.warn ? 1 : 0);

	if (state != c->play.state || c->play.first_update) {
		int64_t now = os_monotonic_get_ns();
		if (now - c->play.last_log_ns > 200 * 1000 * 1000) {
			const char *names[3] = {"inside", "near edge", "OUTSIDE"};
			enum u_logging_level lvl = state == 2 ? U_LOGGING_WARN : U_LOGGING_INFO;
			U_LOG(lvl, "Play area: %s, %+.3f m from boundary, head (%.2f, %.2f)", names[state],
			      (double)dist, (double)p.position.x, (double)p.position.z);
			c->play.last_log_ns = now;
		}
		c->play.first_update = false;
		c->play.state = state;
	}

	play_area_shm_publish(c, dist);
}

xrt_result_t
comp_main_create_system_compositor(struct xrt_system_context *xsctx,
                                   struct xrt_device *xdev,
                                   const struct comp_target_factory *ctf,
                                   struct u_pacing_app_factory *upaf,
                                   struct xrt_system_compositor **out_xsysc)
{
	COMP_TRACE_MARKER();

	struct comp_compositor *c = U_TYPED_CALLOC(struct comp_compositor);

	struct xrt_compositor *iface = &c->base.base.base;
	iface->begin_session = compositor_begin_session;
	iface->end_session = compositor_end_session;
	iface->predict_frame = compositor_predict_frame;
	iface->mark_frame = compositor_mark_frame;
	iface->begin_frame = compositor_begin_frame;
	iface->discard_frame = compositor_discard_frame;
	iface->layer_commit = compositor_layer_commit;
	iface->get_display_refresh_rate = compositor_get_display_refresh_rate;
	iface->get_reference_bounds_rect = compositor_get_reference_bounds_rect;
	iface->request_display_refresh_rate = compositor_request_display_refresh_rate;
	iface->destroy = compositor_destroy;
	c->frame.waited.id = -1;
	c->frame.rendering.id = -1;
	c->xdev = xdev;

	xrt_result_t xret = XRT_SUCCESS;

	COMP_DEBUG(c, "Doing init %p", (void *)c);

	/*
	 * Play area (chaperone) geometry from the play_area section of the
	 * config file, which reaches us as environment variables.
	 */
	compositor_play_area_init(c);

	uint32_t view_count = xdev->hmd->view_count;
	enum xrt_view_type view_type = 0; // Invalid

	switch (view_count) {
	case 0:
		U_LOG_E("Bug detected: HMD \"%s\" xdev->hmd.view_count must be > 0!", xdev->str);
		assert(xdev->hmd->view_count > 0);
		break;
	case 1: view_type = XRT_VIEW_TYPE_MONO; break;
	case 2: view_type = XRT_VIEW_TYPE_STEREO; break;
	default:
		U_LOG_E("Bug detected: HMD \"%s\" xdev->hmd.view_count must be 1 or 2, not %u!", xdev->str, view_count);
		assert(view_count == 1 && view_count == 2);
		break;
	}

	// Do this as early as possible.
	comp_base_init(&c->base);

	// Init the settings to default.
	comp_settings_init(&c->settings, xdev);

	// Init these before the renderer, not all might be used.
	chl_scratch_init(&c->scratch);

	c->frame_interval_ns = c->settings.nominal_frame_interval_ns;

	c->last_frame_time_ns = os_monotonic_get_ns();

	double scale = c->settings.viewport_scale;

	if (scale > 2.0) {
		scale = 2.0;
		COMP_DEBUG(c, "Clamped scale to 200%%\n");
	}

	uint32_t w0 = (uint32_t)(xdev->hmd->views[0].display.w_pixels * scale);
	uint32_t h0 = (uint32_t)(xdev->hmd->views[0].display.h_pixels * scale);

	c->view_extents.width = w0;
	c->view_extents.height = h0;

	// Need to select window backend before creating Vulkan, then
	// swapchain will initialize the window fully and the swapchain,
	// and finally the renderer is created which renders to
	// window/swapchain.

	// clang-format off
	if (!compositor_check_and_prepare_xdev(c, xdev) ||
	    !compositor_init_window_pre_vulkan(c, ctf) ||
	    !compositor_init_vulkan(c) ||
	    !compositor_init_render_resources(c)) {
		COMP_ERROR(c, "Failed to init compositor %p", (void *)c);

		xret = XRT_ERROR_VULKAN;
		goto error;
	}

	if (!c->deferred_surface) {
		if (!compositor_init_window_post_vulkan(c) ||
		    !compositor_init_swapchain(c) ||
		    !compositor_init_renderer(c)) {
			COMP_ERROR(c, "Failed to init compositor %p", (void*)c);

			xret = XRT_ERROR_VULKAN;
			goto error;
		}
		comp_target_set_title(c->target, WINDOW_TITLE);
	}
	// clang-format on

	COMP_DEBUG(c, "Done %p", (void *)c);

	/*!
	 * @todo Support more like, depth/float formats etc,
	 * remember to update the GL client as well.
	 */

	struct xrt_compositor_info *info = &c->base.base.base.info;


	/*
	 * Formats.
	 */

	struct comp_vulkan_formats formats = {0};
	comp_vulkan_formats_check(get_vk(c), &formats);
	comp_vulkan_formats_copy_to_info(&formats, info);
	comp_vulkan_formats_log(c->settings.log_level, &formats);


	/*
	 * Rest of info.
	 */

	struct xrt_system_compositor_info sys_info_storage = {0};
	struct xrt_system_compositor_info *sys_info = &sys_info_storage;

	// Required by OpenXR spec (minimum 16).
	sys_info->max_layers = render_max_layers_capable( //
	    get_vk(c),                                    //
	    c->settings.use_compute,                      //
	    XRT_MAX_LAYERS);                              //
	sys_info->compositor_vk_deviceUUID = c->settings.selected_gpu_deviceUUID;
	sys_info->client_vk_deviceUUID = c->settings.client_gpu_deviceUUID;
	sys_info->client_d3d_deviceLUID = c->settings.client_gpu_deviceLUID;
	sys_info->client_d3d_deviceLUID_valid = c->settings.client_gpu_deviceLUID_valid;
	// @note If timewarp is disabled this is not supported.
	sys_info->supports_fov_mutable = true;

	// clang-format off
	for (uint32_t i = 0; i < view_count; ++i) {
		uint32_t w = (uint32_t)(xdev->hmd->views[i].display.w_pixels * scale);
		uint32_t h = (uint32_t)(xdev->hmd->views[i].display.h_pixels * scale);
		uint32_t w_2 = xdev->hmd->views[i].display.w_pixels * 2;
		uint32_t h_2 = xdev->hmd->views[i].display.h_pixels * 2;

		c->view_configs[0].views[i].recommended.width_pixels  = w;
		c->view_configs[0].views[i].recommended.height_pixels = h;
		c->view_configs[0].views[i].recommended.sample_count  = 1;
		c->view_configs[0].views[i].max.width_pixels          = w_2;
		c->view_configs[0].views[i].max.height_pixels         = h_2;
		c->view_configs[0].views[i].max.sample_count          = 1;
	}
	// clang-format on
	c->view_configs[0].view_type = view_type;
	c->view_configs[0].view_count = view_count;
	sys_info->view_types[0] = c->view_configs[0].view_type;
	c->view_config_count = sys_info->view_type_count = 1; // Only one view config for now.

	if (c->settings.use_compute && // Only compute for now.
	    view_type == XRT_VIEW_TYPE_STEREO) {
		sys_info->supports_emulated_quad_views_with_inset = true;
	}

	// If we can add e.g. video pass-through capabilities, we may need to change (augment) this list.
	// Just copying it directly right now.
	assert(xdev->hmd->blend_mode_count <= XRT_MAX_DEVICE_BLEND_MODES);
	assert(xdev->hmd->blend_mode_count != 0);
	assert(xdev->hmd->blend_mode_count <= ARRAY_SIZE(sys_info->supported_blend_modes));
	for (size_t i = 0; i < xdev->hmd->blend_mode_count; ++i) {
		assert(u_verify_blend_mode_valid(xdev->hmd->blend_modes[i]));
		sys_info->supported_blend_modes[i] = xdev->hmd->blend_modes[i];
	}
	sys_info->supported_blend_mode_count = (uint8_t)xdev->hmd->blend_mode_count;

	u_var_add_root(c, "Compositor", true);

	float target_frame_time_ms = (float)ns_to_ms(c->frame_interval_ns);
	u_frame_times_widget_init(&c->compositor_frame_times, target_frame_time_ms, 10.f);

	u_var_add_ro_f32(c, &c->compositor_frame_times.fps, "FPS (Compositor)");
	u_var_add_bool(c, &c->debug.atw_off, "Debug: ATW OFF");
	u_var_add_bool(c, &c->debug.disable_fast_path, "Debug: Disable fast path");
	u_var_add_f32_timing(c, c->compositor_frame_times.debug_var, "Frame Times (Compositor)");

	// Only add active views.
	for (uint32_t i = 0; i < view_count; i++) {
		char tmp[64] = {0};
		snprintf(tmp, sizeof(tmp), "View[%u]", i);
		u_var_add_native_images_debug(c, &c->scratch.views[i].cssi.unid, tmp);
	}

#ifdef XRT_OS_ANDROID
	// Get info about display.
	struct xrt_android_display_metrics metrics;
	if (!android_custom_surface_get_display_metrics(android_globals_get_vm(), android_globals_get_context(),
	                                                &metrics)) {
		U_LOG_E("Could not get Android display metrics.");
		/* Fallback to default values */
		metrics.refresh_rates[0] = 60.0f;
		metrics.refresh_rate_count = 1;
		metrics.refresh_rate = metrics.refresh_rates[0];
	}

	// Copy data to info.
	sys_info->refresh_rate_count = metrics.refresh_rate_count;
	for (size_t i = 0; i < sys_info->refresh_rate_count; ++i) {
		sys_info->refresh_rates_hz[i] = metrics.refresh_rates[i];
	}
#else
	if (c->target && c->target->get_refresh_rates) {
		comp_target_get_refresh_rates(c->target, &sys_info->refresh_rate_count, sys_info->refresh_rates_hz);
	} else {
		//! @todo: Query all supported refresh rates of the current mode
		sys_info->refresh_rate_count = 1;
		sys_info->refresh_rates_hz[0] = (float)(1. / time_ns_to_s(c->frame_interval_ns));
	}
#endif // XRT_OS_ANDROID

	// Needs to be delayed until after compositor's u_var has been setup.
	if (!c->deferred_surface) {
		comp_renderer_add_debug_vars(c->r);
	}

	// Standard app pacer.
	if (upaf == NULL) {
		xret = u_pa_factory_create(&upaf);
		if (xret != XRT_SUCCESS || upaf == NULL) {
			COMP_ERROR(c, "Failed to create app pacing factory");
			goto error;
		}
	}

	xret = comp_multi_create_system_compositor( //
	    xsctx,                                  //
	    &c->base.base,                          //
	    upaf,                                   //
	    compositor_get_view_config,             //
	    sys_info,                               //
	    !c->deferred_surface,                   //
	    out_xsysc);                             //
	if (xret == XRT_SUCCESS) {
		c->xsysc = out_xsysc != NULL ? *out_xsysc : NULL;
		compositor_update_refresh_rate_info(c);
		return xret;
	}

error:
	if (c != NULL) {
		c->base.base.base.destroy(&c->base.base.base);
	}
	u_paf_destroy(&upaf);
	return xret;
}



