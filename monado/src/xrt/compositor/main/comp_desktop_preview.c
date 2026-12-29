// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  In-compositor flat desktop preview window (right eye projection image).
 */
#include "main/comp_desktop_preview.h"
#include "main/comp_compositor.h"
#include "main/comp_gamewin.h"
#include "main/comp_target_swapchain.h"
#include "main/hwrx_settings.h"

#include "util/u_debug.h"
#include "util/u_logging.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PREVIEW_IMAGE_USAGE (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)
#define PREVIEW_CLASS L"HwrxDesktopPreview"
#define PREVIEW_CROP_MAX_LAYERS 16

struct comp_desktop_preview
{
	struct comp_compositor *c;

	bool enabled;
	bool window_created;
	bool closed;
	bool vr_was_active;
	int aspect; //!< 0 = 16:9, 1 = 4:3, 2 = 1:1
	int width;
	int height;
	int fps;

	int req_aspect;
	int req_width;
	int req_height;
	int req_fps;
	bool req_enabled;
	float req_reset;
	float last_reset;
	bool settings_loaded;

	int64_t last_poll_ns;
	int64_t last_blit_ns;

	HWND hwnd;
	struct comp_target_swapchain base;
	struct vk_cmd_pool pool;
	VkCommandBuffer cmd;
	bool vk_pool_ready;
};

static const int k_aspect_w[3] = {16, 4, 1};
static const int k_aspect_h[3] = {9, 3, 1};
static const int k_preset_count[3] = {4, 4, 3};
static const int k_presets[3][4][2] = {
    {{640, 360}, {960, 540}, {1280, 720}, {1600, 900}},
    {{640, 480}, {800, 600}, {1024, 768}, {1600, 1200}},
    {{800, 800}, {1200, 1200}, {1600, 1600}, {0, 0}},
};

static inline struct vk_bundle *
get_vk(struct comp_desktop_preview *p)
{
	return &p->c->base.vk;
}

static bool
env_bool(const char *name, bool def)
{
	const char *s = getenv(name);
	if (s == NULL || s[0] == '\0') {
		return def;
	}
	return !(s[0] == '0' || s[0] == 'f' || s[0] == 'F' || s[0] == 'n' || s[0] == 'N');
}

static int
env_int(const char *name, int def)
{
	const char *s = getenv(name);
	if (s == NULL || s[0] == '\0') {
		return def;
	}
	int v = atoi(s);
	return v > 0 ? v : def;
}

static int
aspect_from_string(const char *s)
{
	if (s == NULL) {
		return 0;
	}
	if (strcmp(s, "4:3") == 0 || strcmp(s, "1") == 0) {
		return 1;
	}
	if (strcmp(s, "1:1") == 0 || strcmp(s, "2") == 0) {
		return 2;
	}
	return 0;
}

static void
preview_snap_resolution(struct comp_desktop_preview *p)
{
	if (p->aspect < 0 || p->aspect > 2) {
		p->aspect = 0;
	}
	int req = p->req_width > 0 ? p->req_width : p->req_height;
	int best = 0;
	for (int i = 0; i < k_preset_count[p->aspect]; i++) {
		if (k_presets[p->aspect][i][0] <= req) {
			best = i;
		}
	}
	if (req <= 0) {
		best = 1;
		if (best >= k_preset_count[p->aspect]) {
			best = k_preset_count[p->aspect] - 1;
		}
	}
	p->width = k_presets[p->aspect][best][0];
	p->height = k_presets[p->aspect][best][1];
}

static void
preview_load_settings(struct comp_desktop_preview *p)
{
	bool en = env_bool("HWRX_PREVIEW_ENABLE", true);
	const char *env_asp = getenv("HWRX_PREVIEW_ASPECT");
	int aspect = aspect_from_string(env_asp);
	int w = env_int("HWRX_PREVIEW_W", 960);
	int h = env_int("HWRX_PREVIEW_H", 540);
	int fps = env_int("HWRX_PREVIEW_FPS", 30);

	float f = 0.0f;
	if (hwrx_settings_get("preview_enabled", &f)) {
		en = f > 0.5f;
	}
	if (hwrx_settings_get("preview_aspect", &f)) {
		aspect = (int)lroundf(f);
	}
	if (hwrx_settings_get("preview_width", &f)) {
		w = (int)lroundf(f);
	}
	if (hwrx_settings_get("preview_height", &f)) {
		h = (int)lroundf(f);
	}
	if (hwrx_settings_get("preview_fps", &f)) {
		fps = (int)lroundf(f);
	}
	// Monotonic reset token set by the in-headset "重置预览窗" button. If a
	// control-centre save drops the key, keep the last seen value instead of
	// treating the missing key as a reset request.
	if (hwrx_settings_get("preview_reset", &f)) {
		p->req_reset = f;
	}
	if (aspect < 0 || aspect > 2) {
		aspect = 0;
	}
	if (fps != 15 && fps != 30 && fps != 60) {
		fps = 30;
	}
	p->req_enabled = en;
	p->req_aspect = aspect;
	p->req_width = w;
	p->req_height = h;
	p->req_fps = fps;
	p->settings_loaded = true;
}

static LRESULT CALLBACK
preview_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	struct comp_desktop_preview *p = NULL;
	if (msg == WM_NCCREATE) {
		CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
		p = (struct comp_desktop_preview *)cs->lpCreateParams;
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
		return TRUE;
	}
	p = (struct comp_desktop_preview *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
	if (msg == WM_CLOSE) {
		if (p != NULL) {
			p->closed = true;
			ShowWindow(hwnd, SW_HIDE);
		}
		return 0;
	}
	if (msg == WM_ERASEBKGND) {
		return 1;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool
preview_register_class(void)
{
	static bool registered = false;
	if (registered) {
		return true;
	}
	WNDCLASSW wc;
	memset(&wc, 0, sizeof(wc));
	wc.lpfnWndProc = preview_wndproc;
	wc.hInstance = GetModuleHandleW(NULL);
	wc.lpszClassName = PREVIEW_CLASS;
	wc.hCursor = LoadCursor(NULL, IDC_ARROW);
	if (RegisterClassW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
		return false;
	}
	registered = true;
	return true;
}

static void
preview_destroy_swapchain(struct comp_desktop_preview *p)
{
	if (p->hwnd == NULL) {
		return;
	}
	struct vk_bundle *vk = get_vk(p);
	if (vk->device != VK_NULL_HANDLE) {
		vk->vkDeviceWaitIdle(vk->device);
	}
	comp_target_swapchain_cleanup(&p->base);
	if (p->hwnd != NULL) {
		DestroyWindow(p->hwnd);
		p->hwnd = NULL;
	}
	p->window_created = false;
}

static bool
preview_create_window(struct comp_desktop_preview *p)
{
	struct comp_compositor *c = p->c;
	struct vk_bundle *vk = get_vk(p);

	if (!preview_register_class()) {
		COMP_ERROR(c, "preview: RegisterClassW failed (%lu)", (unsigned long)GetLastError());
		return false;
	}
	int w = p->width > 0 ? p->width : 960;
	int h = p->height > 0 ? p->height : 540;
	DWORD exstyle = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_APPWINDOW;
	exstyle &= ~WS_EX_APPWINDOW;
	DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
	RECT rc = {0, 0, w, h};
	AdjustWindowRectEx(&rc, style, FALSE, exstyle);
	int ow = rc.right - rc.left;
	int oh = rc.bottom - rc.top;
	// Preview stays docked to the left edge of the primary work area; the
	// shrunk game window lives on the right edge so the two never share a corner.
	int px = 0;
	int py = 0;
	RECT wa;
	if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
		px = wa.left;
		py = wa.top;
	}
	HWND hwnd = CreateWindowExW(exstyle, PREVIEW_CLASS, L"HuaweiXR 桌面预览", style, px, py, ow, oh, NULL, NULL,
	                            GetModuleHandleW(NULL), p);
	if (hwnd == NULL) {
		COMP_ERROR(c, "preview: CreateWindowExW failed (%lu)", (unsigned long)GetLastError());
		return false;
	}
	p->hwnd = hwnd;
	p->closed = false;

	if (!p->vk_pool_ready) {
		VkResult ret = vk_cmd_pool_init(vk, &p->pool, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
		if (ret != VK_SUCCESS) {
			COMP_ERROR(c, "preview: vk_cmd_pool_init failed: %s", vk_str_result(ret));
			DestroyWindow(hwnd);
			p->hwnd = NULL;
			return false;
		}
		ret = vk_cmd_pool_create_cmd_buffer(vk, &p->pool, &p->cmd);
		if (ret != VK_SUCCESS) {
			COMP_ERROR(c, "preview: vk_cmd_pool_create_cmd_buffer failed: %s", vk_str_result(ret));
			DestroyWindow(hwnd);
			p->hwnd = NULL;
			return false;
		}
		p->vk_pool_ready = true;
	}

	VkWin32SurfaceCreateInfoKHR sci = {
	    .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
	    .hinstance = GetModuleHandleW(NULL),
	    .hwnd = hwnd,
	};
	VkResult ret = vk->vkCreateWin32SurfaceKHR(vk->instance, &sci, NULL, &p->base.surface.handle);
	if (ret != VK_SUCCESS) {
		COMP_ERROR(c, "preview: vkCreateWin32SurfaceKHR failed: %s", vk_str_result(ret));
		DestroyWindow(hwnd);
		p->hwnd = NULL;
		return false;
	}

	comp_target_swapchain_init_and_set_fnptrs(&p->base, COMP_TARGET_FORCE_FAKE_DISPLAY_TIMING);
	p->base.base.name = "desktop_preview";
	p->base.base.c = c;
	p->base.display = VK_NULL_HANDLE;

	struct comp_target_create_images_info info = {
	    .extent = {(uint32_t)w, (uint32_t)h},
	    .color_space = c->settings.color_space,
	    .image_usage = PREVIEW_IMAGE_USAGE,
	    .present_mode = VK_PRESENT_MODE_MAILBOX_KHR,
	};
	for (uint32_t i = 0; i < c->settings.format_count; i++) {
		info.formats[info.format_count++] = c->settings.formats[i];
	}
	comp_target_create_images(&p->base.base, &info, vk->main_queue);

	ShowWindow(hwnd, SW_SHOWNOACTIVATE);
	SetWindowPos(hwnd, HWND_TOP, px, py, ow, oh, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
	p->window_created = true;
	p->last_blit_ns = 0;
	COMP_INFO(c, "preview: window created %dx%d aspect=%d fps=%d at left edge (%d,%d) (no-activate)", w, h,
	          p->aspect, p->fps, px, py);
	return true;
}

static void
preview_apply_settings(struct comp_desktop_preview *p)
{
	if (!p->settings_loaded) {
		preview_load_settings(p);
	}
	bool was_enabled = p->enabled;
	if (!p->enabled && p->req_enabled) {
		p->aspect = p->req_aspect;
		p->fps = p->req_fps;
		p->enabled = true;
		p->closed = false;
	} else if (p->enabled && !p->req_enabled) {
		p->enabled = false;
	}
	if (p->enabled) {
		p->aspect = p->req_aspect;
		p->fps = p->req_fps;
		preview_snap_resolution(p);
	}

	if (p->req_reset != p->last_reset) {
		p->last_reset = p->req_reset;
		p->closed = false;
		if (p->hwnd != NULL) {
			preview_destroy_swapchain(p);
		}
		COMP_INFO(p->c, "preview: reset requested, recreating window at left edge");
	}

	// The preview is only meaningful while a real OpenXR application is
	// rendering; desktop idle / overlay-only sessions have no projection layer
	// and would just show a black window. Hide it outside VR sessions and let
	// the settings toggle open/close it live in the middle of a session.
	bool vr_active = comp_gamewin_has_active_app();
	if (vr_active && !p->vr_was_active) {
		p->closed = false;
	}
	p->vr_was_active = vr_active;
	bool want_open = p->enabled && vr_active && !p->closed;
	/* 真独占全屏（output_mode=exclusive）下禁止创建/显示桌面预览窗：
	 * 实机验证表明，游戏进入 VR 会话后预览窗一创建（即使预览 swapchain 已经不申请 FSE），
	 * NVIDIA 驱动也会在同一时刻让主输出 swapchain 丢失独占模式；因此这里强制隐藏且不建窗。 */
	const char *fse_app = getenv("HWRX_FSE_APP_CONTROLLED");
	const bool true_fse = fse_app != NULL && fse_app[0] == '1';
	if (true_fse) {
		want_open = false;
		static bool noted = false;
		if (!noted && p->enabled && vr_active) {
			noted = true;
			COMP_INFO(p->c, "preview: suppressed while true exclusive fullscreen is active");
		}
	}

	if (p->hwnd != NULL && !want_open) {
		if (IsWindowVisible(p->hwnd)) {
			ShowWindow(p->hwnd, SW_HIDE);
			COMP_INFO(p->c, "preview: hidden (%s)",
			          true_fse ? "true exclusive fullscreen" : (!p->enabled ? "disabled" : (!vr_active ? "no active VR session" : "closed by user")));
		}
	}
	if (!want_open) {
		return;
	}
	if (p->hwnd != NULL && p->window_created &&
	    (p->width != (int)p->base.base.width || p->height != (int)p->base.base.height)) {
		preview_destroy_swapchain(p);
	}
	if (p->hwnd == NULL) {
		preview_create_window(p);
	} else if (!IsWindowVisible(p->hwnd)) {
		ShowWindow(p->hwnd, SW_SHOWNOACTIVATE);
		COMP_INFO(p->c, "preview: shown (%dx%d, VR session active)", p->width, p->height);
	}
}

struct comp_desktop_preview *
comp_desktop_preview_create(struct comp_compositor *c)
{
	struct comp_desktop_preview *p = U_TYPED_CALLOC(struct comp_desktop_preview);
	p->c = c;
	p->aspect = 0;
	p->width = 960;
	p->height = 540;
	p->fps = 30;
	preview_load_settings(p);
	p->last_reset = p->req_reset;
	preview_apply_settings(p);
	return p;
}

void
comp_desktop_preview_destroy(struct comp_desktop_preview **ptr)
{
	if (ptr == NULL || *ptr == NULL) {
		return;
	}
	struct comp_desktop_preview *p = *ptr;
	if (p->hwnd != NULL) {
		preview_destroy_swapchain(p);
	}
	if (p->vk_pool_ready) {
		struct vk_bundle *vk = get_vk(p);
		if (vk->device != VK_NULL_HANDLE) {
			vk_cmd_pool_lock(&p->pool);
			vk->vkFreeCommandBuffers(vk->device, p->pool.pool, 1, &p->cmd);
			vk_cmd_pool_unlock(&p->pool);
		}
		vk_cmd_pool_destroy(vk, &p->pool);
	}
	free(p);
	*ptr = NULL;
}

void
comp_desktop_preview_poll(struct comp_desktop_preview *p, int64_t now_ns)
{
	if (p == NULL) {
		return;
	}
	if (now_ns - p->last_poll_ns < 250 * 1000 * 1000LL) {
		return;
	}
	p->last_poll_ns = now_ns;
	p->settings_loaded = false;
	preview_apply_settings(p);
	if (p->hwnd != NULL && p->window_created) {
		MSG msg;
		while (PeekMessageW(&msg, p->hwnd, 0, 0, PM_REMOVE)) {
			TranslateMessage(&msg);
			DispatchMessageW(&msg);
		}
	}
}

void *
comp_desktop_preview_hwnd(struct comp_desktop_preview *p)
{
	return p != NULL ? (void *)p->hwnd : NULL;
}

void
comp_desktop_preview_blit(struct comp_desktop_preview *p, const struct comp_layer_accum *cla, int64_t now_ns)
{
	if (p == NULL || !p->enabled || p->closed || p->hwnd == NULL || !p->window_created || cla == NULL) {
		return;
	}
	if (now_ns - p->last_blit_ns < 1000000000LL / (p->fps > 0 ? p->fps : 30)) {
		return;
	}

	// Find the newest projection layer (app's own submitted right-eye image).
	const struct comp_layer *layer = NULL;
	for (uint32_t i = 0; i < cla->layer_count && i < PREVIEW_CROP_MAX_LAYERS; i++) {
		const struct comp_layer *L = &cla->layers[i];
		if (L->data.type == XRT_LAYER_PROJECTION || L->data.type == XRT_LAYER_PROJECTION_DEPTH) {
			layer = L;
		}
	}
	if (layer == NULL) {
		return;
	}
	const struct xrt_layer_projection_view_data *vd = NULL;
	if (layer->data.type == XRT_LAYER_PROJECTION) {
		vd = &layer->data.proj.v[1];
	} else {
		vd = &layer->data.depth.v[1];
	}
	struct xrt_swapchain *xsc = comp_layer_get_swapchain(layer, 1);
	if (xsc == NULL) {
		return;
	}
	struct comp_swapchain *sc = (struct comp_swapchain *)xsc;
	if (sc->width == 0 || sc->height == 0 || vd->sub.image_index >= sc->base.base.image_count) {
		return;
	}
	VkImage src = sc->images[vd->sub.image_index].image;
	if (src == VK_NULL_HANDLE) {
		return;
	}
	uint32_t sw = sc->width;
	uint32_t sh = sc->height;
	uint32_t src_layer = vd->sub.array_index;
	static int g_logged_src_layer = -1;
	if ((int)src_layer != g_logged_src_layer) {
		g_logged_src_layer = (int)src_layer;
		COMP_INFO(p->c, "preview: right-eye source %ux%u image=%u array_layer=%u", sw, sh,
		          vd->sub.image_index, src_layer);
	}

	// Respect the app's normalized sub-rect, then center-crop to preview aspect.
	float nx = vd->sub.norm_rect.x;
	float ny = vd->sub.norm_rect.y;
	float nw = vd->sub.norm_rect.w;
	float nh = vd->sub.norm_rect.h;
	if (nw <= 0.001f || nh <= 0.001f) {
		nx = 0;
		ny = 0;
		nw = 1;
		nh = 1;
	}
	float rx0 = nx * (float)sw;
	float ry0 = ny * (float)sh;
	float rw = nw * (float)sw;
	float rh = nh * (float)sh;
	float target_aspect = (float)k_aspect_w[p->aspect] / (float)k_aspect_h[p->aspect];
	float crop_w = rw, crop_h = rh;
	if (rw / rh > target_aspect) {
		crop_w = rh * target_aspect;
	} else {
		crop_h = rw / target_aspect;
	}
	float cx = rx0 + rw * 0.5f;
	float cy = ry0 + rh * 0.5f;
	int32_t x0 = (int32_t)lroundf(cx - crop_w * 0.5f);
	int32_t y0 = (int32_t)lroundf(cy - crop_h * 0.5f);
	int32_t x1 = (int32_t)lroundf(cx + crop_w * 0.5f);
	int32_t y1 = (int32_t)lroundf(cy + crop_h * 0.5f);
	if (x0 < 0) x0 = 0;
	if (y0 < 0) y0 = 0;
	if (x1 > (int32_t)sw) x1 = (int32_t)sw;
	if (y1 > (int32_t)sh) y1 = (int32_t)sh;
	if (x1 <= x0 || y1 <= y0) {
		return;
	}

	if (!comp_target_check_ready(&p->base.base)) {
		return;
	}
	uint32_t current = 0;
	VkResult ret = comp_target_acquire(&p->base.base, &current);
	if (ret != VK_SUCCESS) {
		return;
	}
	VkImage dst = p->base.base.images[current].handle;
	struct vk_bundle *vk = get_vk(p);

	VkCommandBufferBeginInfo begin_info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	vk_cmd_pool_lock(&p->pool);
	ret = vk->vkBeginCommandBuffer(p->cmd, &begin_info);
	if (ret != VK_SUCCESS) {
		vk_cmd_pool_unlock(&p->pool);
		return;
	}
	VkImageSubresourceRange src_range = {
	    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
	    .baseMipLevel = 0,
	    .levelCount = 1,
	    .baseArrayLayer = src_layer,
	    .layerCount = 1,
	};
	VkImageSubresourceRange dst_range = {
	    .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
	    .baseMipLevel = 0,
	    .levelCount = 1,
	    .baseArrayLayer = 0,
	    .layerCount = 1,
	};
	vk_cmd_image_barrier_locked(vk, p->cmd, src, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT,
	                            VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, src_range);
	vk_cmd_image_barrier_locked(vk, p->cmd, dst, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
	                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, dst_range);

	VkImageBlit blit = {
	    .srcSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseArrayLayer = src_layer, .layerCount = 1},
	    .dstSubresource = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseArrayLayer = 0, .layerCount = 1},
	};
	blit.srcOffsets[0].x = x0;
	blit.srcOffsets[0].y = y0;
	blit.srcOffsets[0].z = 0;
	blit.srcOffsets[1].x = x1;
	blit.srcOffsets[1].y = y1;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[1].x = p->width;
	blit.dstOffsets[1].y = p->height;
	blit.dstOffsets[1].z = 1;
	vk->vkCmdBlitImage(p->cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
	                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

	vk_cmd_image_barrier_locked(vk, p->cmd, dst, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
	                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, p->base.base.final_layout,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, dst_range);
	vk_cmd_image_barrier_locked(vk, p->cmd, src, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
	                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
	                            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, src_range);
	ret = vk->vkEndCommandBuffer(p->cmd);
	if (ret != VK_SUCCESS) {
		vk_cmd_pool_unlock(&p->pool);
		return;
	}
	VkPipelineStageFlags submit_flags = VK_PIPELINE_STAGE_TRANSFER_BIT;
	VkSubmitInfo submit = {
	    .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
	    .waitSemaphoreCount = 1,
	    .pWaitSemaphores = &p->base.base.semaphores.present_complete,
	    .pWaitDstStageMask = &submit_flags,
	    .commandBufferCount = 1,
	    .pCommandBuffers = &p->cmd,
	    .signalSemaphoreCount = 1,
	    .pSignalSemaphores = &p->base.base.semaphores.render_complete,
	};
	ret = vk_cmd_submit_locked(vk, vk->main_queue, 1, &submit, VK_NULL_HANDLE);
	vk_cmd_pool_unlock(&p->pool);
	if (ret != VK_SUCCESS) {
		return;
	}
	VkPresentInfoKHR present = {
	    .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
	    .waitSemaphoreCount = 1,
	    .pWaitSemaphores = &p->base.base.semaphores.render_complete,
	    .swapchainCount = 1,
	    .pSwapchains = &p->base.swapchain.handle,
	    .pImageIndices = &current,
	};
	vk_queue_lock(vk->main_queue);
	ret = vk->vkQueuePresentKHR(vk->main_queue->queue, &present);
	vk_queue_unlock(vk->main_queue);
	if (ret == VK_SUCCESS) {
		p->last_blit_ns = now_ns;
	}
}