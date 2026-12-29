// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
#include "ov_xr.h"

#include <string.h>

void
ov_xr_stop(OvXr *x)
{
	x->exiting = true;
}

const char *
ov_xr_result_str(XrResult r)
{
	switch (r) {
	case XR_SUCCESS: return "XR_SUCCESS";
	case XR_TIMEOUT_EXPIRED: return "XR_TIMEOUT_EXPIRED";
	case XR_SESSION_LOSS_PENDING: return "XR_SESSION_LOSS_PENDING";
	case XR_ERROR_VALIDATION_FAILURE: return "XR_ERROR_VALIDATION_FAILURE";
	case XR_ERROR_RUNTIME_FAILURE: return "XR_ERROR_RUNTIME_FAILURE";
	case XR_ERROR_HANDLE_INVALID: return "XR_ERROR_HANDLE_INVALID";
	case XR_ERROR_INSTANCE_LOST: return "XR_ERROR_INSTANCE_LOST";
	case XR_ERROR_SESSION_RUNNING: return "XR_ERROR_SESSION_RUNNING";
	case XR_ERROR_SESSION_NOT_RUNNING: return "XR_ERROR_SESSION_NOT_RUNNING";
	case XR_ERROR_SESSION_LOST: return "XR_ERROR_SESSION_LOST";
	case XR_ERROR_SYSTEM_INVALID: return "XR_ERROR_SYSTEM_INVALID";
	case XR_ERROR_FUNCTION_UNSUPPORTED: return "XR_ERROR_FUNCTION_UNSUPPORTED";
	case XR_ERROR_EXTENSION_NOT_PRESENT: return "XR_ERROR_EXTENSION_NOT_PRESENT";
	case XR_ERROR_FORM_FACTOR_UNAVAILABLE: return "XR_ERROR_FORM_FACTOR_UNAVAILABLE";
	case XR_ERROR_GRAPHICS_DEVICE_INVALID: return "XR_ERROR_GRAPHICS_DEVICE_INVALID";
	case XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED: return "XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED";
	default: return "XR_ERROR_OTHER";
	}
}

#define XR_CHK(x, call)                                                                                                \
	do {                                                                                                           \
		XrResult _r = (call);                                                                                  \
		if (_r != XR_SUCCESS) {                                                                                \
			ov_log("%s failed: %d (%s)", #call, (int)_r, ov_xr_result_str(_r));                            \
			return false;                                                                                  \
		}                                                                                                      \
	} while (0)

bool
ov_xr_init(OvXr *x, const char *role, uint32_t z_order)
{
	memset(x, 0, sizeof(*x));
	x->role = role;

	/* Instance extensions we depend on. */
	uint32_t ext_count = 0;
	xrEnumerateInstanceExtensionProperties(NULL, 0, &ext_count, NULL);
	std::vector<XrExtensionProperties> exts(ext_count);
	for (uint32_t i = 0; i < ext_count; i++) {
		exts[i].type = XR_TYPE_EXTENSION_PROPERTIES;
		exts[i].next = NULL;
	}
	if (ext_count > 0) {
		xrEnumerateInstanceExtensionProperties(NULL, ext_count, &ext_count, exts.data());
	}
	auto has_ext = [&](const char *name) {
		for (uint32_t i = 0; i < ext_count; i++) {
			if (strcmp(exts[i].extensionName, name) == 0) {
				return true;
			}
		}
		return false;
	};

	std::vector<const char *> wanted;
	wanted.push_back(XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
	if (!has_ext(XR_KHR_D3D11_ENABLE_EXTENSION_NAME)) {
		ov_log("runtime does not advertise %s", XR_KHR_D3D11_ENABLE_EXTENSION_NAME);
		return false;
	}
	if (!has_ext(XR_EXTX_OVERLAY_EXTENSION_NAME)) {
		ov_log("runtime does not advertise %s (XRT_FEATURE_OPENXR_OVERLAY?)", XR_EXTX_OVERLAY_EXTENSION_NAME);
		return false;
	}
	wanted.push_back(XR_EXTX_OVERLAY_EXTENSION_NAME);
	if (has_ext(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME)) {
		wanted.push_back(XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
		x->enabled_cylinder = true;
	} else {
		ov_log("warning: %s missing, curved desktop unavailable", XR_KHR_COMPOSITION_LAYER_CYLINDER_EXTENSION_NAME);
	}

	XrInstanceCreateInfo ici = {XR_TYPE_INSTANCE_CREATE_INFO};
	char appname[64];
	snprintf(appname, sizeof(appname), "HuaweiXR-Overlay-%s", role);
	snprintf(ici.applicationInfo.applicationName, sizeof(ici.applicationInfo.applicationName), "%s", appname);
	ici.applicationInfo.applicationVersion = 1;
	snprintf(ici.applicationInfo.engineName, sizeof(ici.applicationInfo.engineName), "hwrx-overlay");
	ici.applicationInfo.engineVersion = 1;
	ici.applicationInfo.apiVersion = XR_CURRENT_API_VERSION;
	ici.enabledExtensionCount = (uint32_t)wanted.size();
	ici.enabledExtensionNames = wanted.data();

	XR_CHK(instance, xrCreateInstance(&ici, &x->instance));

	XrSystemGetInfo sgi = {XR_TYPE_SYSTEM_GET_INFO};
	sgi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	XR_CHK(system, xrGetSystem(x->instance, &sgi, &x->system));

	/* D3D11 device on the adapter the runtime expects. */
	PFN_xrGetD3D11GraphicsRequirementsKHR get_req = NULL;
	XR_CHK(proc, xrGetInstanceProcAddr(x->instance, "xrGetD3D11GraphicsRequirementsKHR",
	                                   (PFN_xrVoidFunction *)&get_req));
	if (get_req == NULL) {
		ov_log("xrGetD3D11GraphicsRequirementsKHR missing");
		return false;
	}
	XrGraphicsRequirementsD3D11KHR req = {XR_TYPE_GRAPHICS_REQUIREMENTS_D3D11_KHR};
	XR_CHK(req, get_req(x->instance, x->system, &req));

	IDXGIFactory1 *factory = NULL;
	if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory)) || factory == NULL) {
		ov_log("CreateDXGIFactory1 failed");
		return false;
	}
	IDXGIAdapter1 *pick = NULL;
	for (UINT i = 0;; i++) {
		IDXGIAdapter1 *ad = NULL;
		if (factory->EnumAdapters1(i, &ad) == DXGI_ERROR_NOT_FOUND || ad == NULL) {
			break;
		}
		DXGI_ADAPTER_DESC1 desc;
		if (SUCCEEDED(ad->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == req.adapterLuid.LowPart &&
		    desc.AdapterLuid.HighPart == req.adapterLuid.HighPart) {
			pick = ad;
			break;
		}
		ad->Release();
	}
	if (pick == NULL) {
		ov_log("no DXGI adapter matches runtime LUID %08lx:%08lx, using default hardware adapter",
		       (unsigned long)req.adapterLuid.HighPart, (unsigned long)req.adapterLuid.LowPart);
	}

	D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
	D3D_FEATURE_LEVEL got_level;
	HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)(pick ? pick : NULL),
	                               pick ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL,
	                               D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION, &x->dev,
	                               &got_level, &x->ctx);
	if (pick != NULL) {
		DXGI_ADAPTER_DESC1 desc;
		if (SUCCEEDED(pick->GetDesc1(&desc))) {
			ov_log("D3D11 device on adapter %ls (luid %08lx:%08lx)", desc.Description,
			       (unsigned long)desc.AdapterLuid.HighPart, (unsigned long)desc.AdapterLuid.LowPart);
		}
		pick->Release();
	}
	factory->Release();
	if (FAILED(hr) || x->dev == NULL) {
		ov_log("D3D11CreateDevice failed 0x%08lx", (unsigned long)hr);
		return false;
	}

	XrGraphicsBindingD3D11KHR binding = {XR_TYPE_GRAPHICS_BINDING_D3D11_KHR};
	binding.device = x->dev;

	XrSessionCreateInfoOverlayEXTX ovl = {XR_TYPE_SESSION_CREATE_INFO_OVERLAY_EXTX};
	ovl.createFlags = 0;
	ovl.sessionLayersPlacement = z_order;

	XrSessionCreateInfo sci = {XR_TYPE_SESSION_CREATE_INFO};
	sci.next = &binding;
	sci.createFlags = 0;
	sci.systemId = x->system;
	binding.next = &ovl;

	XR_CHK(session, xrCreateSession(x->instance, &sci, &x->session));

	XrReferenceSpaceCreateInfo rsci = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	rsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
	rsci.poseInReferenceSpace.orientation.w = 1.0f;
	XR_CHK(space, xrCreateReferenceSpace(x->session, &rsci, &x->stage_space));

	XrReferenceSpaceCreateInfo vsci = {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	vsci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
	vsci.poseInReferenceSpace.orientation.w = 1.0f;
	XR_CHK(space, xrCreateReferenceSpace(x->session, &vsci, &x->view_space));

	ov_log("overlay session ready (role=%s z=%u cylinder=%d)", role, z_order, (int)x->enabled_cylinder);
	return true;
}

void
ov_xr_fini(OvXr *x)
{
	if (x->session != XR_NULL_HANDLE) {
		if (x->sessionBegun) {
			xrEndSession(x->session);
			x->sessionBegun = false;
		}
		xrDestroySession(x->session);
		x->session = XR_NULL_HANDLE;
	}
	if (x->stage_space != XR_NULL_HANDLE) {
		xrDestroySpace(x->stage_space);
		x->stage_space = XR_NULL_HANDLE;
	}
	if (x->view_space != XR_NULL_HANDLE) {
		xrDestroySpace(x->view_space);
		x->view_space = XR_NULL_HANDLE;
	}
	if (x->instance != XR_NULL_HANDLE) {
		xrDestroyInstance(x->instance);
		x->instance = XR_NULL_HANDLE;
	}
	if (x->ctx != NULL) {
		x->ctx->Release();
		x->ctx = NULL;
	}
	if (x->dev != NULL) {
		x->dev->Release();
		x->dev = NULL;
	}
}

bool
ov_xr_poll(OvXr *x)
{
	XrEventDataBuffer ev;
	for (;;) {
		memset(&ev, 0, sizeof(ev));
		ev.type = XR_TYPE_EVENT_DATA_BUFFER;
		XrResult r = xrPollEvent(x->instance, &ev);
		if (r == XR_EVENT_UNAVAILABLE) {
			break;
		}
		if (r != XR_SUCCESS) {
			ov_log("xrPollEvent: %d (%s)", (int)r, ov_xr_result_str(r));
			x->exiting = true;
			break;
		}
		switch (ev.type) {
		case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
			auto *sc = (const XrEventDataSessionStateChanged *)&ev;
			ov_log("session state -> %d", (int)sc->state);
			if (sc->state == XR_SESSION_STATE_READY) {
				XrSessionBeginInfo sbi = {XR_TYPE_SESSION_BEGIN_INFO};
				sbi.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				XrResult br = xrBeginSession(x->session, &sbi);
				if (br != XR_SUCCESS) {
					ov_log("xrBeginSession failed %d (%s)", (int)br, ov_xr_result_str(br));
				} else {
					x->sessionBegun = true;
					ov_log("session begun");
				}
			} else if (sc->state == XR_SESSION_STATE_STOPPING) {
				xrEndSession(x->session);
				x->sessionBegun = false;
				x->exiting = true;
			} else if (sc->state == XR_SESSION_STATE_EXITING || sc->state == XR_SESSION_STATE_LOSS_PENDING) {
				x->exiting = true;
			}
			break;
		}
		case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING: x->exiting = true; break;
		default: break;
		}
	}
	return !x->exiting;
}

bool
ov_xr_run_frames(OvXr *x,
                 const std::function<void(const XrFrameState &fs,
                                          std::vector<const XrCompositionLayerBaseHeader *> &layers)> &fn,
                 const std::function<void()> &pre_frame)
{
	while (!x->exiting) {
		if (!ov_xr_poll(x)) {
			break;
		}
		/* 在帧外创建/销毁交换链：OpenXR 不允许在 begin/end frame 之间做这些操作。 */
		if (x->sessionBegun && pre_frame) {
			pre_frame();
		}
		XrFrameWaitInfo fwi = {XR_TYPE_FRAME_WAIT_INFO};
		XrFrameState fs = {XR_TYPE_FRAME_STATE};
		XrResult r = xrWaitFrame(x->session, &fwi, &fs);
		if (r != XR_SUCCESS) {
			ov_log("xrWaitFrame failed %d (%s)", (int)r, ov_xr_result_str(r));
			if (r == XR_ERROR_SESSION_LOST || r == XR_ERROR_SESSION_NOT_RUNNING) {
				break;
			}
			Sleep(5);
			continue;
		}
		XrFrameBeginInfo fbi = {XR_TYPE_FRAME_BEGIN_INFO};
		r = xrBeginFrame(x->session, &fbi);
		if (r != XR_SUCCESS) {
			ov_log("xrBeginFrame failed %d (%s)", (int)r, ov_xr_result_str(r));
			continue;
		}

		std::vector<const XrCompositionLayerBaseHeader *> layers;
		fn(fs, layers);

		XrFrameEndInfo fei = {XR_TYPE_FRAME_END_INFO};
		fei.displayTime = fs.predictedDisplayTime;
		fei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		fei.layerCount = (uint32_t)layers.size();
		fei.layers = layers.empty() ? NULL : layers.data();
		r = xrEndFrame(x->session, &fei);
		if (r != XR_SUCCESS) {
			static int log_budget = 30;
			if (log_budget > 0) {
				log_budget--;
				ov_log("xrEndFrame failed %d (%s) layers=%u", (int)r, ov_xr_result_str(r),
				       (unsigned)layers.size());
			}
		}
		/* 隐藏的 overlay（桌面层被游戏盖住、菜单未打开）不提交任何图层时，本轮帧没有
		 * 有效内容；不要以 90 Hz 空转 xrWaitFrame/xrEndFrame 和共享内存轮询。主动让出
		 * 一点时间，降低空闲 overlay 对运行时 IPC 与 CPU 的占用；需要显示时下一帧立即恢复。 */
		if (layers.empty()) {
			Sleep(40);
		}
	}
	return true;
}

bool
ov_xr_pick_format(OvXr *x, bool prefer_srgb, bool need_bgra_unorm, int64_t *out_format, bool *out_bgra, bool *out_srgb)
{
	uint32_t count = 0;
	XrResult r = xrEnumerateSwapchainFormats(x->session, 0, &count, NULL);
	if (r != XR_SUCCESS || count == 0) {
		ov_log("xrEnumerateSwapchainFormats failed %d count=%u", (int)r, (unsigned)count);
		return false;
	}
	std::vector<int64_t> formats(count);
	r = xrEnumerateSwapchainFormats(x->session, count, &count, formats.data());
	if (r != XR_SUCCESS) {
		ov_log("xrEnumerateSwapchainFormats(list) failed %d", (int)r);
		return false;
	}
	{
		std::string s;
		char b[32];
		for (uint32_t i = 0; i < count; i++) {
			snprintf(b, sizeof(b), "%lld ", (long long)formats[i]);
			s += b;
		}
		ov_log("swapchain formats: %s", s.c_str());
	}
	auto has = [&](int64_t f) {
		for (uint32_t i = 0; i < count; i++) {
			if (formats[i] == f) {
				return true;
			}
		}
		return false;
	};
	const int64_t BGRA_SRGB = (int64_t)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	const int64_t RGBA_SRGB = (int64_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	const int64_t BGRA = (int64_t)DXGI_FORMAT_B8G8R8A8_UNORM;
	const int64_t RGBA = (int64_t)DXGI_FORMAT_R8G8B8A8_UNORM;

	if (need_bgra_unorm) {
		if (has(BGRA)) {
			*out_format = BGRA;
			*out_bgra = true;
			*out_srgb = false;
			return true;
		}
		ov_log("B8G8R8A8_UNORM not advertised, Direct2D surface target unavailable");
		return false;
	}
	if (prefer_srgb) {
		if (has(BGRA_SRGB)) {
			*out_format = BGRA_SRGB;
			*out_bgra = true;
			*out_srgb = true;
			return true;
		}
		if (has(RGBA_SRGB)) {
			*out_format = RGBA_SRGB;
			*out_bgra = false;
			*out_srgb = true;
			return true;
		}
	}
	if (has(BGRA)) {
		*out_format = BGRA;
		*out_bgra = true;
		*out_srgb = false;
		return true;
	}
	if (has(RGBA)) {
		*out_format = RGBA;
		*out_bgra = false;
		*out_srgb = false;
		return true;
	}
	ov_log("no usable swapchain format (want BGRA8/RGBA8)");
	return false;
}

bool
ov_xr_create_swapchain(OvXr *x,
                       uint32_t w,
                       uint32_t h,
                       int64_t format,
                       XrSwapchain *out_sc,
                       std::vector<XrSwapchainImageD3D11KHR> *out_images)
{
	XrSwapchainCreateInfo sci = {XR_TYPE_SWAPCHAIN_CREATE_INFO};
	sci.createFlags = 0;
	sci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT |
	                 XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
	sci.format = format;
	sci.sampleCount = 1;
	sci.width = w;
	sci.height = h;
	sci.faceCount = 1;
	sci.arraySize = 1;
	sci.mipCount = 1;
	XR_CHK(sc, xrCreateSwapchain(x->session, &sci, out_sc));

	uint32_t count = 0;
	XR_CHK(cnt, xrEnumerateSwapchainImages(*out_sc, 0, &count, NULL));
	out_images->assign(count, XrSwapchainImageD3D11KHR{XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
	/* The runtime fills a contiguous array of structures (type/next/...), not an
	 * array of pointers: pass the image array itself. */
	XR_CHK(imgs, xrEnumerateSwapchainImages(*out_sc, count, &count,
	                                        (XrSwapchainImageBaseHeader *)out_images->data()));
	out_images->resize(count);
	ov_log("swapchain created %ux%u fmt=%lld images=%u", w, h, (long long)format, (unsigned)count);
	return true;
}

bool
ov_xr_view_in_stage(OvXr *x,
                    XrTime display_time,
                    float *px,
                    float *py,
                    float *pz,
                    float *qx,
                    float *qy,
                    float *qz,
                    float *qw)
{
	if (x == NULL || x->view_space == XR_NULL_HANDLE || x->stage_space == XR_NULL_HANDLE) {
		return false;
	}
	XrSpaceLocation loc = {XR_TYPE_SPACE_LOCATION};
	XrResult r = xrLocateSpace(x->view_space, x->stage_space, display_time, &loc);
	const XrSpaceLocationFlags need = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
	if (r != XR_SUCCESS || (loc.locationFlags & need) != need) {
		return false;
	}
	*px = loc.pose.position.x;
	*py = loc.pose.position.y;
	*pz = loc.pose.position.z;
	*qx = loc.pose.orientation.x;
	*qy = loc.pose.orientation.y;
	*qz = loc.pose.orientation.z;
	*qw = loc.pose.orientation.w;
	return true;
}

void
ov_stage_fix_compute(OvXr *x, XrTime display_time, const hwrx_shm_pose *shm_head, struct OvStageFix *out)
{
	if (out == NULL) {
		return;
	}
	memset(out, 0, sizeof(*out));
	if (shm_head != NULL) {
		out->head = *shm_head;
	}
	out->have = false;
	out->dx = out->dy = out->dz = 0.0f;
	if (shm_head == NULL) {
		return;
	}
	float px, py, pz, qx, qy, qz, qw;
	if (!ov_xr_view_in_stage(x, display_time, &px, &py, &pz, &qx, &qy, &qz, &qw)) {
		return;
	}
	/* Same orientation, different origin: the stage-space VIEW pose is where
	 * the compositor actually puts the eyes, the shm pose is what the driver
	 * reports. Keep the shm orientation (it carries roll/yaw the menu uses). */
	out->head.px = px;
	out->head.py = py;
	out->head.pz = pz;
	out->dx = px - shm_head->px;
	out->dy = py - shm_head->py;
	out->dz = pz - shm_head->pz;
	out->have = true;

	static uint64_t last_ms = 0;
	uint64_t now_ms = GetTickCount64();
	if (now_ms - last_ms > 5000) {
		last_ms = now_ms;
		/* delta stays 0 when the compositor eye frame and the shm/driver frame
		 * agree; only speak up when they actually diverge. */
		if (fabsf(out->dx) + fabsf(out->dy) + fabsf(out->dz) > 0.02f) {
			ov_log("stage frame: shm head=(%.3f %.3f %.3f) stage view=(%.3f %.3f %.3f) delta=(%.3f %.3f %.3f)",
			       (double)shm_head->px, (double)shm_head->py, (double)shm_head->pz, (double)px, (double)py,
			       (double)pz, (double)out->dx, (double)out->dy, (double)out->dz);
		}
	}
}
