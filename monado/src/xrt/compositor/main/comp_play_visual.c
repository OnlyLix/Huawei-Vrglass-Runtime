// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Play area (chaperone) visuals, drawn by the runtime itself.
 *
 * Two small textures are generated on the CPU and uploaded once:
 *
 * - a floor ring, submitted as a horizontal quad layer;
 * - a light curtain, submitted as a full 360 degree cylinder layer.
 *
 * Both reuse the existing quad / cylinder layer pipelines, so no extra
 * graphics pipeline or shader is needed. The layers are only added to the
 * frame when the head is inside the warning band, which keeps the whole
 * feature at a few hundred kilobytes and two extra draw calls.
 *
 * Everything here is plain ASCII on purpose (MSVC code page 936).
 */

#include "xrt/xrt_compositor.h"
#include "xrt/xrt_results.h"

#include "util/u_logging.h"
#include "util/comp_layer_accum.h"
#include "util/comp_swapchain.h"

#include "vk/vk_helpers.h"

#include "main/comp_compositor.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>


#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define PV_RING_SIZE 256
#define PV_CURTAIN_W 256
#define PV_CURTAIN_H 64

struct play_visual
{
	bool inited;
	bool wanted;
	bool ready;

	//! Light blue tint, straight (non premultiplied) alpha.
	float color[3];
	float curtain_alpha;
	float ring_alpha;

	//! Curtain height above the play area floor, meters.
	float height;

	struct xrt_swapchain *ring_xsc;
	struct xrt_swapchain *curtain_xsc;
};

static struct play_visual g_pv;


static float
pv_env(const char *name, float fallback)
{
	const char *v = getenv(name);
	if (v == NULL || v[0] == '\0') {
		return fallback;
	}
	return (float)atof(v);
}

/*
 *
 * Texture generation.
 *
 */

//! Floor ring: transparent everywhere but a soft ring at the outer edge.
static void
pv_fill_ring(uint8_t *px, uint32_t w, uint32_t h, float alpha)
{
	float cx = (float)w * 0.5f;
	float cy = (float)h * 0.5f;
	float outer = (float)(w < h ? w : h) * 0.5f - 2.0f;
	float band = 6.0f;

	for (uint32_t y = 0; y < h; y++) {
		for (uint32_t x = 0; x < w; x++) {
			float dx = (float)x + 0.5f - cx;
			float dy = (float)y + 0.5f - cy;
			float d = sqrtf(dx * dx + dy * dy);
			float a = 0.0f;

			float inside = outer - d; // distance inside the outer edge
			if (inside >= 0.0f && inside < band) {
				a = 1.0f - inside / band;
			} else if (inside < 0.0f && inside > -2.0f) {
				a = 0.5f; // one pixel of bleed outside, keeps the edge crisp
			}

			// Two thin guide rings slightly inside, for depth perception.
			float d2 = d - (outer - band * 4.0f);
			if (d2 > -1.0f && d2 < 1.0f) {
				float a2 = 0.35f * (1.0f - fabsf(d2));
				if (a2 > a) {
					a = a2;
				}
			}

			a *= alpha;

			/*
			 * The layer pipeline blends with premultiplied alpha, so the
			 * colour has to be scaled by alpha too. Where alpha is zero the
			 * pixel is fully black and adds nothing: no global blue tint.
			 */
			float ac = a < 0.0f ? 0.0f : (a > 1.0f ? 1.0f : a);

			uint8_t *p = px + ((size_t)y * w + x) * 4;
			p[0] = (uint8_t)(255.0f * 0.55f * ac);
			p[1] = (uint8_t)(255.0f * 0.80f * ac);
			p[2] = (uint8_t)(255.0f * 1.00f * ac);
			p[3] = (uint8_t)(255.0f * ac);
		}
	}
}

//! Curtain: Pico style vertical bars made of small dots, sparse, see-through.
//!
//! The texture wraps once around the full 360 degrees, so a bar period of
//! 32 px gives about eight bars around the play area; the dots inside a bar
//! are small and separated, so what you see is dots and not a wall.
static void
pv_fill_curtain(uint8_t *px, uint32_t w, uint32_t h, float alpha)
{
	const float bar_period = 32.0f;
	const float bar_half = 1.6f; // half width of a bar in pixels
	const float dot_period = 9.0f;
	const float dot_half = 2.6f; // half height of a dot in pixels

	for (uint32_t y = 0; y < h; y++) {
		float fy = (float)y + 0.5f;
		// y == 0 is the bottom of the curtain.
		float v = (float)y / (float)(h > 1 ? h - 1 : 1);

		// Distance to the nearest dot centre along the vertical axis.
		float dy = fmodf(fy, dot_period);
		dy = fabsf(dy - dot_period * 0.5f);
		float a_v = 1.0f - (dy - dot_half) / 1.2f; // soft vertical edge
		if (a_v < 0.0f) {
			a_v = 0.0f;
		} else if (a_v > 1.0f) {
			a_v = 1.0f;
		}

		// Slightly weaker near the top so the bars fade away upwards.
		a_v *= 1.0f - 0.55f * v * v;

		for (uint32_t x = 0; x < w; x++) {
			float fx = (float)x + 0.5f;
			float dx = fmodf(fx, bar_period);
			dx = fabsf(dx - bar_period * 0.5f);
			float a_h = 1.0f - (dx - bar_half) / 0.9f;
			if (a_h < 0.0f) {
				a_h = 0.0f;
			} else if (a_h > 1.0f) {
				a_h = 1.0f;
			}

			float a = alpha * a_h * a_v;

			// Premultiplied, see pv_fill_ring: no tint where alpha is zero.
			float ac = a < 0.0f ? 0.0f : (a > 1.0f ? 1.0f : a);

			uint8_t *p = px + ((size_t)y * w + x) * 4;
			p[0] = (uint8_t)(255.0f * 0.55f * ac);
			p[1] = (uint8_t)(255.0f * 0.80f * ac);
			p[2] = (uint8_t)(255.0f * 1.00f * ac);
			p[3] = (uint8_t)(255.0f * ac);
		}
	}
}

/*
 *
 * Vulkan upload.
 *
 */

static uint32_t
pv_find_memory_type(struct vk_bundle *vk, uint32_t bits, VkMemoryPropertyFlags want)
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

static bool
pv_upload(struct comp_compositor *c, struct xrt_swapchain *xsc, const uint8_t *pixels, uint32_t w, uint32_t h)
{
	struct vk_bundle *vk = &c->base.vk;
	struct comp_swapchain *sc = comp_swapchain(xsc);
	VkImage image = sc->images[0].image;
	VkDeviceSize bytes = (VkDeviceSize)w * h * 4;
	bool ok = false;

	VkBuffer buffer = VK_NULL_HANDLE;
	VkDeviceMemory buffer_mem = VK_NULL_HANDLE;
	VkCommandPool pool = VK_NULL_HANDLE;
	VkCommandBuffer cmd = VK_NULL_HANDLE;
	VkFence fence = VK_NULL_HANDLE;

	VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
	bci.size = bytes;
	bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	if (vk->vkCreateBuffer(vk->device, &bci, NULL, &buffer) != VK_SUCCESS) {
		goto out;
	}

	VkMemoryRequirements req;
	vk->vkGetBufferMemoryRequirements(vk->device, buffer, &req);

	uint32_t type = pv_find_memory_type(vk, req.memoryTypeBits,
	                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	if (type == UINT32_MAX) {
		goto out;
	}

	VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = type;
	if (vk->vkAllocateMemory(vk->device, &mai, NULL, &buffer_mem) != VK_SUCCESS) {
		goto out;
	}
	if (vk->vkBindBufferMemory(vk->device, buffer, buffer_mem, 0) != VK_SUCCESS) {
		goto out;
	}

	void *mapped = NULL;
	if (vk->vkMapMemory(vk->device, buffer_mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) {
		goto out;
	}
	memcpy(mapped, pixels, (size_t)bytes);
	vk->vkUnmapMemory(vk->device, buffer_mem);

	// Command pool and buffer, transient.
	VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
	pci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
	pci.queueFamilyIndex = vk->main_queue->family_index;
	if (vk->vkCreateCommandPool(vk->device, &pci, NULL, &pool) != VK_SUCCESS) {
		goto out;
	}

	VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
	cai.commandPool = pool;
	cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cai.commandBufferCount = 1;
	if (vk->vkAllocateCommandBuffers(vk->device, &cai, &cmd) != VK_SUCCESS) {
		goto out;
	}

	VkCommandBufferBeginInfo cbbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
	cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	vk->vkBeginCommandBuffer(cmd, &cbbi);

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

	vk->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
	                         NULL, 1, &to_dst);

	VkBufferImageCopy region = {0};
	region.imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	region.imageExtent = (VkExtent3D){w, h, 1};

	vk->vkCmdCopyBufferToImage(cmd, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

	VkImageMemoryBarrier to_read = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	to_read.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	to_read.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	to_read.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_read.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	to_read.image = image;
	to_read.subresourceRange = range;
	to_read.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	to_read.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

	vk->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0,
	                         NULL, 1, &to_read);

	if (vk->vkEndCommandBuffer(cmd) != VK_SUCCESS) {
		goto out;
	}

	VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
	if (vk->vkCreateFence(vk->device, &fci, NULL, &fence) != VK_SUCCESS) {
		goto out;
	}

	VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
	si.commandBufferCount = 1;
	si.pCommandBuffers = &cmd;

	vk_queue_lock(vk->main_queue);
	VkResult submit_res = vk->vkQueueSubmit(vk->main_queue->queue, 1, &si, fence);
	vk_queue_unlock(vk->main_queue);
	if (submit_res != VK_SUCCESS) {
		goto out;
	}

	if (vk->vkWaitForFences(vk->device, 1, &fence, VK_TRUE, 5 * 1000 * 1000 * 1000ULL) != VK_SUCCESS) {
		goto out;
	}

	ok = true;

out:
	if (fence != VK_NULL_HANDLE) {
		vk->vkDestroyFence(vk->device, fence, NULL);
	}
	if (pool != VK_NULL_HANDLE) {
		vk->vkDestroyCommandPool(vk->device, pool, NULL);
	}
	if (buffer != VK_NULL_HANDLE) {
		vk->vkDestroyBuffer(vk->device, buffer, NULL);
	}
	if (buffer_mem != VK_NULL_HANDLE) {
		vk->vkFreeMemory(vk->device, buffer_mem, NULL);
	}

	return ok;
}

static struct xrt_swapchain *
pv_create_swapchain(struct comp_compositor *c, uint32_t w, uint32_t h)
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
		U_LOG_W("Play area visuals: swapchain create failed (%d)", (int)xret);
		return NULL;
	}

	return xsc;
}

/*
 *
 * Public functions.
 *
 */

void
comp_play_visual_init(struct comp_compositor *c)
{
	if (g_pv.inited) {
		return;
	}
	g_pv.inited = true;

	g_pv.wanted = pv_env("HUAWEI_PLAY_VISUAL", 1.0f) > 0.0f;
	g_pv.color[0] = 0.55f;
	g_pv.color[1] = 0.80f;
	g_pv.color[2] = 1.00f;
	g_pv.curtain_alpha = pv_env("HUAWEI_PLAY_CURTAIN_A", 0.85f);
	g_pv.ring_alpha = pv_env("HUAWEI_PLAY_RING_A", 0.75f);
	g_pv.height = pv_env("HUAWEI_PLAY_CURTAIN_H", 1.4f);

	if (!g_pv.wanted) {
		COMP_INFO(c, "play area visuals: disabled by config");
		return;
	}

	g_pv.ring_xsc = pv_create_swapchain(c, PV_RING_SIZE, PV_RING_SIZE);
	g_pv.curtain_xsc = pv_create_swapchain(c, PV_CURTAIN_W, PV_CURTAIN_H);
	if (g_pv.ring_xsc == NULL || g_pv.curtain_xsc == NULL) {
		return;
	}

	uint8_t *ring = (uint8_t *)malloc((size_t)PV_RING_SIZE * PV_RING_SIZE * 4);
	uint8_t *curtain = (uint8_t *)malloc((size_t)PV_CURTAIN_W * PV_CURTAIN_H * 4);
	if (ring == NULL || curtain == NULL) {
		free(ring);
		free(curtain);
		return;
	}

	pv_fill_ring(ring, PV_RING_SIZE, PV_RING_SIZE, g_pv.ring_alpha);
	pv_fill_curtain(curtain, PV_CURTAIN_W, PV_CURTAIN_H, g_pv.curtain_alpha);

	bool ok_ring = pv_upload(c, g_pv.ring_xsc, ring, PV_RING_SIZE, PV_RING_SIZE);
	bool ok_curtain = pv_upload(c, g_pv.curtain_xsc, curtain, PV_CURTAIN_W, PV_CURTAIN_H);

	free(ring);
	free(curtain);

	if (!ok_ring || !ok_curtain) {
		U_LOG_W("Play area visuals: texture upload failed (ring %d, curtain %d)", (int)ok_ring, (int)ok_curtain);
		return;
	}

	g_pv.ready = true;
	COMP_INFO(c, "play area visuals: ready (ring %dx%d, curtain %dx%d, height %.2f m)", PV_RING_SIZE, PV_RING_SIZE,
	        PV_CURTAIN_W, PV_CURTAIN_H, (double)g_pv.height);
}

void
comp_play_visual_submit(struct comp_compositor *c)
{
	if (!g_pv.ready || !c->play.enabled) {
		return;
	}

	// Only appear when the head is inside the warning band or already outside.
	if (c->play.state < 1) {
		return;
	}

	float radius = c->play.cylinder ? c->play.radius : (c->play.half_w < c->play.half_h ? c->play.half_w : c->play.half_h);
	if (!(radius > 0.05f)) {
		return;
	}

	float floor_y = c->play.floor_y;

	// Floor ring, a horizontal quad slightly above the floor plane.
	struct xrt_layer_data qd = {0};
	qd.type = XRT_LAYER_QUAD;
	qd.name = XRT_INPUT_GENERIC_HEAD_POSE;
	qd.flags = XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
	qd.flip_y = false;
	qd.quad.visibility = XRT_LAYER_EYE_VISIBILITY_BOTH;
	qd.quad.sub.image_index = 0;
	qd.quad.sub.array_index = 0;
	qd.quad.sub.norm_rect = (struct xrt_normalized_rect){0.0f, 0.0f, 1.0f, 1.0f};
	qd.quad.pose.position = (struct xrt_vec3){c->play.cx, floor_y + 0.01f, c->play.cz};
	// -90 degrees around X, so the quad lies flat and faces up.
	qd.quad.pose.orientation = (struct xrt_quat){-0.70710678f, 0.0f, 0.0f, 0.70710678f};
	qd.quad.size = (struct xrt_vec2){radius * 2.0f, radius * 2.0f};

	comp_layer_accum_quad(&c->base.layer_accum, g_pv.ring_xsc, &qd);

	// Light curtain, a full 360 degree cylinder.
	struct xrt_layer_data cd = {0};
	cd.type = XRT_LAYER_CYLINDER;
	cd.name = XRT_INPUT_GENERIC_HEAD_POSE;
	cd.flags = XRT_LAYER_COMPOSITION_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
	cd.flip_y = false;
	cd.cylinder.visibility = XRT_LAYER_EYE_VISIBILITY_BOTH;
	cd.cylinder.sub.image_index = 0;
	cd.cylinder.sub.array_index = 0;
	cd.cylinder.sub.norm_rect = (struct xrt_normalized_rect){0.0f, 0.0f, 1.0f, 1.0f};
	/*
	 * A cylinder layer is centred vertically on its pose, so lift it by half
	 * the height: the bottom row of dots then sits exactly on the floor
	 * plane instead of half the curtain being buried below the ground.
	 */
	cd.cylinder.pose.position = (struct xrt_vec3){c->play.cx, floor_y + g_pv.height * 0.5f, c->play.cz};
	cd.cylinder.pose.orientation = (struct xrt_quat){0.0f, 0.0f, 0.0f, 1.0f};
	cd.cylinder.radius = radius;
	cd.cylinder.central_angle = 2.0f * (float)M_PI;
	cd.cylinder.aspect_ratio = g_pv.height / (2.0f * (float)M_PI * radius);

	comp_layer_accum_cylinder(&c->base.layer_accum, g_pv.curtain_xsc, &cd);

	static bool logged_once;
	if (!logged_once) {
		logged_once = true;
		COMP_INFO(c, "play area visuals: active, radius %.2f m, floor %.2f m, layers %u", (double)radius,
		        (double)floor_y, (unsigned)c->base.layer_accum.layer_count);
	}
}

void
comp_play_visual_fini(struct comp_compositor *c)
{
	(void)c;

	if (g_pv.ring_xsc != NULL) {
		xrt_swapchain_reference(&g_pv.ring_xsc, NULL);
	}
	if (g_pv.curtain_xsc != NULL) {
		xrt_swapchain_reference(&g_pv.curtain_xsc, NULL);
	}

	g_pv.ready = false;
	g_pv.inited = false;
}





