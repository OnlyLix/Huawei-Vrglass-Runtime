// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Camera passthrough (see-through), see comp_passthrough.h.
 *
 * Source: Local\HuaweiXR_Camera (version 2) written by fakehost/host_camtap.cpp.
 * Measured with the glasses worn: two BufferCB instances feed 640 x 481
 * 16-bit little-endian luminance frames, 15 fps + 30 fps interleaved. Each
 * stream becomes one eye image; payload slots are 655360 bytes, four in total
 * (2 streams x double buffer).
 *
 * Pure ASCII on purpose (MSVC code page 936).
 */

#include "xrt/xrt_compositor.h"
#include "xrt/xrt_results.h"

#include "os/os_time.h"
#include "util/u_logging.h"
#include "util/u_misc.h"
#include "util/comp_layer_accum.h"
#include "util/comp_swapchain.h"

#include "vk/vk_helpers.h"

#include "main/comp_compositor.h"
#include "main/comp_passthrough.h"
#include "main/hwrx_settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define PT_MAP_NAME "Local\\HuaweiXR_Camera"
#define PT_MAGIC 0x43415848u /* 'HXAC' */
#define PT_VERSION 2u
#define PT_HEADER_BYTES 256u
#define PT_STREAMS 2u
#define PT_SLOT_BYTES (640u * 512u * 2u) /* 655360 */

/* A camera frame holds TWO 320 x 481 views side by side: measured on the
 * live buffer, column 319 -> 320 is a hard seam (mean 96 -> 43) and each half
 * is its own fisheye image. Left half = left eye, right half = right eye. */
#define PT_CAM_W 640u
#define PT_CAM_H 481u
#define PT_W 320u /* per-eye image = one half of the camera frame */
#define PT_H PT_CAM_H

/*! Mirror of host_camtap.cpp's CamTapStream (64 bytes). */
struct pt_stream
{
	volatile LONG seq;
	uint32_t written;
	uint32_t slot;
	uint32_t frame_bytes;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format; /* 1 = YUY2 packed, 2 = 16-bit LE luminance */
	uint32_t fps_x100;
	uint32_t src_id;
	uint32_t reserved1;
	uint32_t reserved2;
	uint64_t qpc_ts;
	uint64_t unix_ms;
};

/*! Mirror of host_camtap.cpp's CamTapHeader (256 bytes). */
struct pt_header
{
	uint32_t magic;
	uint32_t version;
	uint32_t stream_count;
	uint32_t slot_bytes;
	uint32_t header_bytes;
	uint32_t reserved0;
	struct pt_stream st[PT_STREAMS];
};

struct passthrough
{
	bool inited;
	bool ready;
	bool enabled;
	bool have_frame;
	bool two_streams; /* a second live stream is present; else stream 0 feeds both eyes */

	HANDLE map;
	const uint8_t *view;

	uint32_t last_written[PT_STREAMS];
	uint32_t eye_src[2]; /* which stream feeds eye 0 / eye 1 */
	int64_t last_map_try_ns;

	struct xrt_swapchain *eye_xsc[2];
	uint8_t *rgba[PT_STREAMS]; /* two eye halves per stream, PT_W * PT_H * 4 each */
	uint8_t *raw;              /* copy of the camera frame being converted */

	/* Persistent upload resources. */
	VkBuffer stage_buf;
	VkDeviceMemory stage_mem;
	void *stage_mapped;
	VkDeviceSize stage_size;
	VkCommandPool pool;
	VkCommandBuffer cmd;

	uint32_t uploads;
	uint32_t frames_lost;
	uint32_t fmt_warn;

	/* Auto-level: EMA of the low/high luminance percentile of the 8-bit image, per eye half. */
	float level_lo[2];
	float level_hi[2];
	bool levels_valid[2];
	uint32_t cam_sel;   /* 0 = long-exposure 15 fps camera, 1 = short-exposure 30 fps camera */
	uint32_t frames_dropped; /* frames of the other camera that were skipped */
};

static uint8_t g_gray[PT_W * 481u];
static uint8_t g_blur[PT_W * 481u];
static uint8_t g_lut[256];

static struct passthrough g_pt;

static uint32_t
pt_find_memory_type(struct vk_bundle *vk, uint32_t bits, VkMemoryPropertyFlags want)
{
	VkPhysicalDeviceMemoryProperties props;
	vk->vkGetPhysicalDeviceMemoryProperties(vk->physical_device, &props);

	for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
		if ((bits & (1u << i)) == 0) {
			continue;
		}
		if ((props.memoryTypes[i].propertyFlags & want) == want) {
			return i;
		}
	}
	return UINT32_MAX;
}

static struct xrt_swapchain *
pt_create_swapchain(struct comp_compositor *c, uint32_t w, uint32_t h)
{
	struct xrt_swapchain_create_info info = {0};
	info.create = XRT_SWAPCHAIN_CREATE_STATIC_IMAGE;
	info.bits = (enum xrt_swapchain_usage_bits)(XRT_SWAPCHAIN_USAGE_SAMPLED | XRT_SWAPCHAIN_USAGE_TRANSFER_DST);
	info.format = VK_FORMAT_R8G8B8A8_UNORM;
	info.sample_count = 1;
	info.width = w;
	info.height = h;
	info.face_count = 1;
	info.array_size = 1;
	info.mip_count = 1;

	struct xrt_swapchain_create_properties xsccp = {0};
	xsccp.image_count = 1;

	struct xrt_swapchain *xsc = NULL;
	xrt_result_t xret = comp_swapchain_create(&c->base.vk, &c->base.cscs, &info, &xsccp, &xsc);
	if (xret != XRT_SUCCESS || xsc == NULL) {
		U_LOG_W("Passthrough: swapchain create failed (%d)", (int)xret);
		return NULL;
	}
	return xsc;
}

/* ------------------------------------------------------------ conversion */

/*!
 * 640 x 481 16-bit LE luminance -> RGBA8888 with auto-levels.
 *
 * Measured layout of the 6DoF kit camera buffer:
 *  - every 16-bit sample is an 8-bit value duplicated into both bytes
 *    (v = b * 257 +- 1), so the usable image is 8-bit;
 *  - row 0 has a hardware artifact (right half is zero), row 480 is a
 *    metadata block (two timestamps and a frame counter), NOT pixels.
 *  - in a dark room the 8-bit values sit in 1..5, so a plain linear map
 *    turns the black floor into a bright grey that flickers with the noise.
 *
 * Processing: 8-bit extract -> 3x3 box blur (kills salt noise) -> 2%/99%
 * histogram percentiles (temporally smoothed with an EMA) -> gain capped so a
 * nearly black scene stays dark instead of being blown up into grey-white
 * noise -> gamma LUT -> RGBA.
 */
#define PT_AUTO_CAP 32.0f
#define PT_AUTO_GAMMA 0.85f
#define PT_AUTO_ALPHA 0.25f

static void
pt_half_to_rgba(const uint8_t *src, uint32_t stride, uint32_t x0, uint32_t eye, uint8_t *dst)
{
	const uint32_t rows = 480u; /* image rows 1..479, row 0 = copy of row 1 */

	for (uint32_t y = 0; y < rows - 1u; y++) {
		const uint8_t *s = src + (size_t)(y + 1u) * stride + (size_t)x0 * 2u;
		uint8_t *d = g_gray + (size_t)(y + 1u) * PT_W;
		for (uint32_t x = 0; x < PT_W; x++) {
			uint32_t v = (uint32_t)s[x * 2] | ((uint32_t)s[x * 2 + 1] << 8);
			uint32_t b = (v + 128u) / 257u;
			d[x] = (uint8_t)(b > 255u ? 255u : b);
		}
	}
	memcpy(g_gray, g_gray + PT_W, PT_W);

	/* 3x3 box blur. */
	for (uint32_t y = 0; y < rows; y++) {
		const uint8_t *r0 = g_gray + (size_t)(y > 0 ? y - 1u : 0u) * PT_W;
		const uint8_t *r1 = g_gray + (size_t)y * PT_W;
		const uint8_t *r2 = g_gray + (size_t)(y < rows - 1u ? y + 1u : y) * PT_W;
		uint8_t *d = g_blur + (size_t)y * PT_W;
		for (uint32_t x = 0; x < PT_W; x++) {
			uint32_t xm = x > 0 ? x - 1u : 0u;
			uint32_t xp = x < PT_W - 1u ? x + 1u : PT_W - 1u;
			d[x] = (uint8_t)((r0[xm] + r0[x] + r0[xp] + r1[xm] + r1[x] + r1[xp] + r2[xm] + r2[x] +
			                  r2[xp]) /
			                 9u);
		}
	}

	/* Histogram over the image rows only (skip row 0 copy). */
	uint32_t hist[256] = {0};
	uint32_t total = (rows - 1u) * PT_W;
	for (uint32_t i = PT_W; i < total + PT_W; i++) {
		hist[g_blur[i]]++;
	}
	uint32_t t_lo = (uint32_t)((float)total * 0.02f);
	uint32_t t_hi = (uint32_t)((float)total * 0.99f);
	uint32_t lo = 0, hi = 255, acc = 0;
	for (uint32_t i = 0; i < 256; i++) {
		acc += hist[i];
		if (acc >= t_lo) {
			lo = i;
			break;
		}
	}
	acc = 0;
	for (uint32_t i = 0; i < 256; i++) {
		acc += hist[i];
		if (acc >= t_hi) {
			hi = i;
			break;
		}
	}
	if (hi <= lo) {
		hi = lo + 1u;
	}
	float flo = (float)lo;
	float fhi = (float)hi;
	if (g_pt.levels_valid[eye]) {
		flo = g_pt.level_lo[eye] + (flo - g_pt.level_lo[eye]) * PT_AUTO_ALPHA;
		fhi = g_pt.level_hi[eye] + (fhi - g_pt.level_hi[eye]) * PT_AUTO_ALPHA;
	}
	g_pt.level_lo[eye] = flo;
	g_pt.level_hi[eye] = fhi;
	g_pt.levels_valid[eye] = true;
	if (fhi - flo < 1.0f) {
		fhi = flo + 1.0f;
	}
	float gain = 255.0f / (fhi - flo);
	if (gain > PT_AUTO_CAP) {
		gain = PT_AUTO_CAP;
	}

	for (uint32_t i = 0; i < 256; i++) {
		float u = ((float)i - flo) * gain / 255.0f;
		if (u < 0.0f) {
			u = 0.0f;
		} else if (u > 1.0f) {
			u = 1.0f;
		}
		g_lut[i] = (uint8_t)(255.0f * powf(u, PT_AUTO_GAMMA) + 0.5f);
	}

	for (uint32_t y = 0; y < rows; y++) {
		const uint8_t *s = g_blur + (size_t)y * PT_W;
		uint8_t *d = dst + (size_t)y * PT_W * 4u;
		for (uint32_t x = 0; x < PT_W; x++) {
			uint8_t g = g_lut[s[x]];
			d[x * 4 + 0] = g;
			d[x * 4 + 1] = g;
			d[x * 4 + 2] = g;
			d[x * 4 + 3] = 255;
		}
	}
	/* Output row 480 copies row 479 instead of the metadata block. */
	memcpy(dst + (size_t)rows * PT_W * 4u, dst + (size_t)(rows - 1u) * PT_W * 4u, PT_W * 4u);
}

/*! 640 x 481 16-bit luminance (two 320-wide views) -> two RGBA8888 eye images. */
static void
pt_gray16_to_rgba(const uint8_t *src, uint32_t stride, uint32_t w, uint32_t h, uint8_t *dst)
{
	(void)w;
	(void)h;
	size_t half_bytes = (size_t)PT_W * PT_H * 4u;
	pt_half_to_rgba(src, stride, 0u, 0u, dst);              /* left half -> eye 0 */
	pt_half_to_rgba(src, stride, PT_W, 1u, dst + half_bytes); /* right half -> eye 1 */
}

/*! 640 x 481 YUY2 -> two RGBA8888 eye images (kept for a possible YUY2 device mode). */
static void
pt_yuy2_to_rgba(const uint8_t *src, uint32_t stride, uint32_t w, uint32_t h, uint8_t *dst)
{
	(void)w;
	(void)h;
	size_t half_bytes = (size_t)PT_W * PT_H * 4u;
	const uint32_t rows = h > PT_H ? PT_H : h;
	for (uint32_t half = 0; half < 2u; half++) {
		uint8_t *hd = dst + (size_t)half * half_bytes;
		for (uint32_t y = 0; y < rows; y++) {
			const uint8_t *s = src + (size_t)y * stride + (size_t)half * PT_W * 2u;
			uint8_t *d = hd + (size_t)y * PT_W * 4;
			for (uint32_t x = 0; x + 1 < PT_W; x += 2) {
				int y0 = s[x * 2 + 0];
				int u = s[x * 2 + 1];
				int y1 = s[x * 2 + 2];
				int v = s[x * 2 + 3];
				int c0 = 298 * (y0 - 16) + 128;
				int c1 = 298 * (y1 - 16) + 128;
				int du = u - 128;
				int dv = v - 128;
				int vals[2][3] = {
				    {(c0 + 409 * dv) >> 8, (c0 - 100 * du - 208 * dv) >> 8, (c0 + 516 * du) >> 8},
				    {(c1 + 409 * dv) >> 8, (c1 - 100 * du - 208 * dv) >> 8, (c1 + 516 * du) >> 8},
				};
				for (int k = 0; k < 2; k++) {
					for (int j = 0; j < 3; j++) {
						int cv = vals[k][j];
						d[(x + k) * 4 + j] = (uint8_t)(cv < 0 ? 0 : (cv > 255 ? 255 : cv));
					}
					d[(x + k) * 4 + 3] = 255;
				}
			}
		}
	}
}

/* ----------------------------------------------------------------- upload */

static bool
pt_upload_eyes(struct comp_compositor *c)
{
	struct vk_bundle *vk = &c->base.vk;
	if (vk == NULL || g_pt.stage_buf == VK_NULL_HANDLE || g_pt.cmd == VK_NULL_HANDLE) {
		return false;
	}

	VkDeviceSize eye_bytes = (VkDeviceSize)PT_W * PT_H * 4;
	const uint8_t *eye0;
	const uint8_t *eye1;
	if (g_pt.two_streams) {
		/* Legacy layout: one stream per eye, first half of each. */
		eye0 = g_pt.rgba[g_pt.eye_src[0]];
		eye1 = g_pt.rgba[g_pt.eye_src[1]];
	} else {
		/* One stream carries both views: x 0..319 = left camera, x 320..639 = right camera.
		 * The two cameras are physically offset and angled, with no rectification available, so
		 * feeding them as a stereo pair makes the eyes diverge/vie (眼花). Show the SAME view to
		 * both eyes by default; HWRX_PT_STEREO=1 restores the left/right split. */
		const char *st = getenv("HWRX_PT_STEREO");
		bool stereo = (st != NULL && st[0] && st[0] != '0');
		eye0 = g_pt.rgba[0];
		eye1 = stereo ? (g_pt.rgba[0] + eye_bytes) : g_pt.rgba[0];
	}
	memcpy(g_pt.stage_mapped, eye0, (size_t)eye_bytes);
	memcpy((uint8_t *)g_pt.stage_mapped + eye_bytes, eye1, (size_t)eye_bytes);

	/* A pool without RESET_COMMAND_BUFFER_BIT lets vkBeginCommandBuffer
	 * implicitly reset the single buffer after its one-time submission. */
	VkCommandBufferBeginInfo cbbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	if (vk->vkBeginCommandBuffer(g_pt.cmd, &cbbi) != VK_SUCCESS) {
		return false;
	}

	for (int eye = 0; eye < 2; eye++) {
		struct comp_swapchain *sc = comp_swapchain(g_pt.eye_xsc[eye]);
		VkImage image = sc->images[0].image;
		VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

		VkImageMemoryBarrier to_dst = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		to_dst.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		to_dst.image = image;
		to_dst.subresourceRange = range;
		to_dst.srcAccessMask = 0;
		to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		vk->vkCmdPipelineBarrier(g_pt.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
		                         0, NULL, 0, NULL, 1, &to_dst);

		VkBufferImageCopy region = {0};
		region.bufferOffset = (VkDeviceSize)eye * eye_bytes;
		region.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
		region.imageExtent = (VkExtent3D){PT_W, PT_H, 1};
		vk->vkCmdCopyBufferToImage(g_pt.cmd, g_pt.stage_buf, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
		                           &region);

		VkImageMemoryBarrier to_read = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
		to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		to_read.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		to_read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		to_read.image = image;
		to_read.subresourceRange = range;
		to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
		vk->vkCmdPipelineBarrier(g_pt.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0,
		                         0, NULL, 0, NULL, 1, &to_read);
	}

	if (vk->vkEndCommandBuffer(g_pt.cmd) != VK_SUCCESS) {
		return false;
	}

	VkFence fence = VK_NULL_HANDLE;
	VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	if (vk->vkCreateFence(vk->device, &fci, NULL, &fence) != VK_SUCCESS) {
		return false;
	}
	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &g_pt.cmd;
	vk_queue_lock(vk->main_queue);
	VkResult ret = vk->vkQueueSubmit(vk->main_queue->queue, 1, &si, fence);
	vk_queue_unlock(vk->main_queue);
	bool ok = false;
	if (ret == VK_SUCCESS) {
		if (vk->vkWaitForFences(vk->device, 1, &fence, VK_TRUE, 1000ULL * 1000 * 1000) == VK_SUCCESS) {
			ok = true;
		} else {
			U_LOG_W("Passthrough: upload fence timed out");
		}
	}
	vk->vkDestroyFence(vk->device, fence, NULL);
	return ok;
}

/* --------------------------------------------------------------- frame in */

static bool
pt_open_shared_block(void)
{
#ifdef _WIN32
	if (g_pt.view != NULL) {
		return true;
	}
	if (g_pt.map == NULL) {
		g_pt.map = OpenFileMappingA(FILE_MAP_READ, FALSE, PT_MAP_NAME);
		if (g_pt.map == NULL) {
			return false;
		}
	}
	g_pt.view = (const uint8_t *)MapViewOfFile(g_pt.map, FILE_MAP_READ, 0, 0, 0);
	if (g_pt.view == NULL) {
		CloseHandle(g_pt.map);
		g_pt.map = NULL;
		return false;
	}
	return true;
#else
	return false;
#endif
}

static void
pt_close_map(void)
{
#ifdef _WIN32
	if (g_pt.view != NULL) {
		UnmapViewOfFile((LPCVOID)g_pt.view);
		g_pt.view = NULL;
	}
	if (g_pt.map != NULL) {
		CloseHandle(g_pt.map);
		g_pt.map = NULL;
	}
#endif
}

/*! Read a new frame of stream `s` into rgba[s] if one arrived.
 *  Returns 1 when rgba[s] was updated, 0 when nothing new, -1 on torn read. */
static int
pt_read_stream(uint32_t s)
{
	const struct pt_header *h = (const struct pt_header *)g_pt.view;
	if (h->magic != PT_MAGIC || h->version != PT_VERSION) {
		return 0;
	}
	const struct pt_stream *st = &h->st[s];
	uint32_t q0 = (uint32_t)st->seq;
	if ((q0 & 1u) != 0) {
		return 0;
	}
	uint32_t written = st->written;
	if (written == g_pt.last_written[s]) {
		return 0;
	}
	uint32_t slot = st->slot;
	uint32_t bytes = st->frame_bytes;
	uint32_t w = st->width;
	uint32_t hh = st->height;
	uint32_t stride = st->stride;
	uint32_t fmt = st->format;
	MemoryBarrier();
	uint32_t q1 = (uint32_t)st->seq;
	if (q0 != q1) {
		return 0;
	}
	if (slot > 1 || bytes > PT_SLOT_BYTES) {
		g_pt.last_written[s] = written;
		return 0;
	}

	const uint8_t *src = g_pt.view + PT_HEADER_BYTES + (size_t)(s * 2u + slot) * PT_SLOT_BYTES;
	memcpy(g_pt.raw, src, bytes);
	MemoryBarrier();
	uint32_t q2 = (uint32_t)st->seq;
	if (q0 != q2) {
		return -1; /* overwritten while copying; try again next frame */
	}
	g_pt.last_written[s] = written;

	if (w != PT_CAM_W || hh != PT_CAM_H || bytes < (size_t)stride * hh || stride < PT_CAM_W * 2) {
		if (g_pt.fmt_warn < 4) {
			g_pt.fmt_warn++;
			U_LOG_W("Passthrough: s%u unexpected frame fmt=%u %ux%u stride=%u bytes=%u", s, fmt, w, hh,
			        stride, bytes);
		}
		return 0;
	}
	if (fmt == 2) {
		/* Camera select from the metadata row (last row): ts2 - ts1 is the
		 * exposure span; ~41 ms = 15 fps long-exposure camera, ~20 ms =
		 * 30 fps short-exposure camera. */
		const uint8_t *meta = g_pt.raw + (size_t)(PT_H - 1u) * stride;
		uint64_t ts1 = 0, ts2 = 0;
		memcpy(&ts1, meta, 8);
		memcpy(&ts2, meta + 8, 8);
		bool long_cam = (int64_t)(ts2 - ts1) > 30000000LL;
		if ((g_pt.cam_sel == 0u) != long_cam) {
			g_pt.frames_dropped++;
			return 0; /* the other camera: keep showing the last frame */
		}
		pt_gray16_to_rgba(g_pt.raw, stride, w, hh, g_pt.rgba[s]);
	} else if (fmt == 1) {
		pt_yuy2_to_rgba(g_pt.raw, stride, w, hh, g_pt.rgba[s]);
	} else {
		return 0;
	}
	return 1;
}

/* -------------------------------------------------------------- interface */

void
comp_passthrough_init(struct comp_compositor *c)
{
	if (g_pt.inited) {
		return;
	}
	g_pt.inited = true;

	const char *env = getenv("HUAWEI_PASSTHROUGH");
	if (env != NULL && env[0] != '\0') {
		g_pt.enabled = atoi(env) != 0;
	} else {
		float v = 0.0f;
		if (hwrx_settings_get("passthrough", &v)) {
			g_pt.enabled = v > 0.5f;
		}
	}
	g_pt.eye_src[0] = 0;
	g_pt.eye_src[1] = 1;
	{
		const char *sw = getenv("HWRX_PT_SWAP_EYES");
		if (sw != NULL && atoi(sw) != 0) {
			g_pt.eye_src[0] = 1;
			g_pt.eye_src[1] = 0;
		}
	}
	/* Both cameras arrive through one callback: the frame metadata row tells
	 * them apart (long-exposure 15 fps camera: ts2-ts1 ~41 ms; short-exposure
	 * 30 fps camera: ~20 ms). HWRX_PT_CAM=1 picks the 30 fps camera. */
	{
		const char *cs = getenv("HWRX_PT_CAM");
		g_pt.cam_sel = (cs != NULL && (cs[0] == '1' || cs[0] == 'b' || cs[0] == 'B')) ? 1u : 0u;
	}

	g_pt.eye_xsc[0] = pt_create_swapchain(c, PT_W, PT_H);
	g_pt.eye_xsc[1] = pt_create_swapchain(c, PT_W, PT_H);
	if (g_pt.eye_xsc[0] == NULL || g_pt.eye_xsc[1] == NULL) {
		U_LOG_W("Passthrough: eye swapchain creation failed");
		return;
	}

	/* Two eye halves per stream (left eye + right eye). */
	size_t rgba_bytes = (size_t)PT_W * PT_H * 4u * 2u;
	g_pt.rgba[0] = (uint8_t *)malloc(rgba_bytes);
	g_pt.rgba[1] = (uint8_t *)malloc(rgba_bytes);
	g_pt.raw = (uint8_t *)malloc(PT_SLOT_BYTES);
	if (g_pt.rgba[0] == NULL || g_pt.rgba[1] == NULL || g_pt.raw == NULL) {
		U_LOG_W("Passthrough: out of memory");
		return;
	}
	memset(g_pt.rgba[0], 0, rgba_bytes);
	memset(g_pt.rgba[1], 0, rgba_bytes);

	struct vk_bundle *vk = &c->base.vk;
	g_pt.stage_size = (VkDeviceSize)PT_W * PT_H * 4u * 2u; /* eye 0 + eye 1 */
	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	bci.size = g_pt.stage_size;
	bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	if (vk->vkCreateBuffer(vk->device, &bci, NULL, &g_pt.stage_buf) != VK_SUCCESS) {
		U_LOG_W("Passthrough: staging buffer create failed");
		return;
	}
	VkMemoryRequirements req;
	vk->vkGetBufferMemoryRequirements(vk->device, g_pt.stage_buf, &req);
	uint32_t type = pt_find_memory_type(
	    vk, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (type == UINT32_MAX) {
		U_LOG_W("Passthrough: no host visible memory");
		return;
	}
	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = type;
	if (vk->vkAllocateMemory(vk->device, &mai, NULL, &g_pt.stage_mem) != VK_SUCCESS) {
		U_LOG_W("Passthrough: staging memory alloc failed");
		return;
	}
	vk->vkBindBufferMemory(vk->device, g_pt.stage_buf, g_pt.stage_mem, 0);
	if (vk->vkMapMemory(vk->device, g_pt.stage_mem, 0, VK_WHOLE_SIZE, 0, &g_pt.stage_mapped) != VK_SUCCESS) {
		U_LOG_W("Passthrough: staging map failed");
		return;
	}

	VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pci.flags = 0;
	pci.queueFamilyIndex = vk->main_queue->family_index;
	if (vk->vkCreateCommandPool(vk->device, &pci, NULL, &g_pt.pool) != VK_SUCCESS) {
		U_LOG_W("Passthrough: command pool failed");
		return;
	}
	VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cai.commandPool = g_pt.pool;
	cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cai.commandBufferCount = 1;
	if (vk->vkAllocateCommandBuffers(vk->device, &cai, &g_pt.cmd) != VK_SUCCESS) {
		U_LOG_W("Passthrough: cmd alloc failed");
		return;
	}

	bool ok = pt_upload_eyes(c);
	pt_open_shared_block();

	g_pt.ready = true;
	{
		const char *st = getenv("HWRX_PT_STEREO");
		bool stereo = (st != NULL && st[0] && st[0] != '0');
		COMP_INFO(c, "passthrough: ready (textures %ux%u per eye, initial upload %d, enabled %d, camera block %s, view %s)",
		          PT_W, PT_H, (int)ok, (int)g_pt.enabled, g_pt.view != NULL ? "open" : "not there yet",
		          stereo ? "stereo" : "mono");
	}
}

bool
comp_passthrough_is_enabled(void)
{
	return g_pt.enabled;
}

void
comp_passthrough_set_enabled(bool on)
{
	if (g_pt.enabled == on) {
		return;
	}
	g_pt.enabled = on;
	hwrx_settings_set("passthrough", on ? 1.0f : 0.0f);
	U_LOG_I("Passthrough: %s", on ? "on" : "off");
}

bool
comp_passthrough_active(struct comp_compositor *c)
{
	(void)c;
	return g_pt.ready && g_pt.enabled && g_pt.have_frame;
}

void
comp_passthrough_submit(struct comp_compositor *c)
{
	if (!g_pt.ready || !g_pt.enabled) {
		return;
	}
	if (g_pt.view == NULL) {
		int64_t now = os_monotonic_get_ns();
		if (g_pt.last_map_try_ns == 0 || now - g_pt.last_map_try_ns > 1000 * 1000 * 1000LL) {
			g_pt.last_map_try_ns = now;
			if (pt_open_shared_block()) {
				COMP_INFO(c, "passthrough: camera block opened");
			}
		}
		if (g_pt.view == NULL) {
			return;
		}
	}

	const struct pt_header *hdr = (const struct pt_header *)g_pt.view;
	if (hdr->magic != PT_MAGIC || hdr->version != PT_VERSION) {
		return;
	}
	g_pt.two_streams = (hdr->stream_count >= 2 && hdr->st[1].written != 0 && hdr->st[1].width == PT_CAM_W);
	int r0 = pt_read_stream(0);
	int r1 = g_pt.two_streams ? pt_read_stream(1) : 0;
	if (r0 < 0 || r1 < 0) {
		/* Torn read: skip this upload, both streams will be picked up next frame. */
		return;
	}
	if (r0 <= 0 && r1 <= 0) {
		return;
	}
	if (g_pt.last_written[0] == 0 || (g_pt.two_streams && g_pt.last_written[1] == 0)) {
		return;
	}
	if (!pt_upload_eyes(c)) {
		g_pt.frames_lost++;
		return;
	}
	g_pt.have_frame = true;
	g_pt.uploads++;
	if (g_pt.uploads == 1 || g_pt.uploads % 300 == 0) {
		const struct pt_header *h = (const struct pt_header *)g_pt.view;
		COMP_INFO(c,
		          "passthrough: uploaded frame %u (streams %d, s0 %ux%u fmt %u %.1ffps, s1 %ux%u fmt %u %.1ffps, lost %u, cam %s, lv0 %.1f..%.1f lv1 %.1f..%.1f, dropped %u)",
		          g_pt.uploads, (int)h->stream_count, h->st[0].width, h->st[0].height, h->st[0].format,
		          h->st[0].fps_x100 / 100.0, h->st[1].width, h->st[1].height, h->st[1].format,
		          h->st[1].fps_x100 / 100.0, g_pt.frames_lost, g_pt.cam_sel == 0u ? "15fps" : "30fps",
		          (double)g_pt.level_lo[0], (double)g_pt.level_hi[0], (double)g_pt.level_lo[1],
		          (double)g_pt.level_hi[1], g_pt.frames_dropped);
	}
}

void
comp_passthrough_add_layer(struct comp_compositor *c,
                           const struct xrt_fov *fovs,
                           const struct xrt_pose *world_poses,
                           unsigned int view_count)
{
	if (!g_pt.ready || !g_pt.enabled || !g_pt.have_frame) {
		return;
	}
	struct comp_layer_accum *cla = &c->base.layer_accum;
	if (cla->layer_count + 1 > XRT_MAX_LAYERS) {
		return;
	}
	/* Insert as the bottom layer so every app / overlay layer draws over it. */
	memmove(&cla->layers[1], &cla->layers[0], cla->layer_count * sizeof(struct comp_layer));
	U_ZERO(&cla->layers[0]);

	struct comp_layer *layer = &cla->layers[0];
	struct xrt_layer_data *d = &layer->data;
	d->type = XRT_LAYER_PROJECTION;
	d->name = XRT_INPUT_GENERIC_HEAD_POSE;
	d->flip_y = false;
	d->flags = 0;
	d->view_count = view_count > 2 ? 2 : view_count;
	for (unsigned int i = 0; i < d->view_count; i++) {
		d->proj.v[i].sub.image_index = 0;
		d->proj.v[i].sub.array_index = 0;
		d->proj.v[i].sub.rect = (struct xrt_rect){{0, 0}, {(int)PT_W, (int)PT_H}};
		d->proj.v[i].sub.norm_rect = (struct xrt_normalized_rect){0.0f, 0.0f, 1.0f, 1.0f};
		d->proj.v[i].fov = fovs[i];
		d->proj.v[i].pose = world_poses[i];
	}
	layer->sc_array[0] = g_pt.eye_xsc[0];
	layer->sc_array[1] = g_pt.eye_xsc[1];
	cla->layer_count++;

	static bool logged;
	if (!logged) {
		logged = true;
		COMP_INFO(c, "passthrough: background layer active, layers now %u", (unsigned)cla->layer_count);
	}
}

void
comp_passthrough_fini(struct comp_compositor *c)
{
	(void)c;
	pt_close_map();
	g_pt.ready = false;
	g_pt.have_frame = false;
	g_pt.inited = false;
}
