// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Calibration space overlay role: a dedicated screen-filling test
 *         chart (sharpness / IPD / geometry) laid out exactly like the desktop
 *         quad so it can be opened on demand, adjusted through the runtime
 *         menu, and closed by the "calibration done" action. Ported from
 *         comp_calib.c, drawn once with Direct2D/DirectWrite into a private
 *         2560x1440 texture and copied into the swapchain every frame.
 */
#include "ov_roles.h"

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

#define CB_W 2560
#define CB_H 1440

struct CalibGfx
{
	ComPtr<ID2D1Factory> factory;
	ComPtr<IDWriteFactory> dwrite;
	ComPtr<IDWriteTextFormat> f_h1, f_sub, f_t1, f_t2, f_t3, f_t4, f_alpha, f_corner, f_small, f_bottom, f_card, f_cardb;
	bool ready = false;

	bool
	mk(const wchar_t *fam, float size, DWRITE_FONT_WEIGHT w, DWRITE_TEXT_ALIGNMENT h, ComPtr<IDWriteTextFormat> &out)
	{
		HRESULT r = dwrite->CreateTextFormat(fam, NULL, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
		                                     L"zh-CN", &out);
		if (FAILED(r)) {
			r = dwrite->CreateTextFormat(L"Microsoft YaHei UI", NULL, w, DWRITE_FONT_STYLE_NORMAL,
			                             DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &out);
		}
		if (FAILED(r)) {
			return false;
		}
		out->SetTextAlignment(h);
		out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
		return true;
	}

	bool
	init(void)
	{
		if (ready) {
			return true;
		}
		HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), NULL,
		                               (void **)factory.GetAddressOf());
		if (FAILED(hr)) {
			ov_log("calib: D2D1CreateFactory failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown **)dwrite.GetAddressOf());
		if (FAILED(hr)) {
			ov_log("calib: DWriteCreateFactory failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		if (!mk(L"Microsoft YaHei UI", 72.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, f_h1) ||
		    !mk(L"Microsoft YaHei UI", 34.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING, f_sub) ||
		    !mk(L"Microsoft YaHei UI", 64.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, f_t1) ||
		    !mk(L"Microsoft YaHei UI", 48.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, f_t2) ||
		    !mk(L"Microsoft YaHei UI", 32.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, f_t3) ||
		    !mk(L"Microsoft YaHei UI", 24.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, f_t4) ||
		    !mk(L"Segoe UI", 20.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, f_alpha) ||
		    !mk(L"Microsoft YaHei UI", 28.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER, f_corner) ||
		    !mk(L"Segoe UI", 16.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, f_small) ||
		    !mk(L"Microsoft YaHei UI", 22.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, f_bottom) ||
		    !mk(L"Microsoft YaHei UI", 30.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING, f_card) ||
		    !mk(L"Microsoft YaHei UI", 26.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING, f_cardb)) {
			ov_log("calib: CreateTextFormat failed");
			return false;
		}
		ready = true;
		return true;
	}
};

struct CalibBr
{
	ID2D1SolidColorBrush *bg = NULL, *white = NULL, *dark = NULL, *bar = NULL, *accent = NULL, *gray = NULL;
	ID2D1SolidColorBrush *red = NULL, *green = NULL, *blue = NULL, *cyan = NULL, *magenta = NULL, *yellow = NULL,
	                     *black = NULL;
	ID2D1SolidColorBrush *gray16[16] = {NULL};
	explicit CalibBr(ID2D1RenderTarget *rt)
	{
		auto c = [&](float r, float g, float b, float a, ID2D1SolidColorBrush **out) {
			rt->CreateSolidColorBrush(D2D1::ColorF(r, g, b, a), out);
		};
		for (int i = 0; i < 16; i++) {
			float v = i / 15.0f;
			c(v, v, v, 1.0f, &gray16[i]);
		}
		c(14 / 255.f, 18 / 255.f, 24 / 255.f, 1.0f, &bg);
		c(1, 1, 1, 1, &white);
		c(14 / 255.f, 18 / 255.f, 24 / 255.f, 1.0f, &dark);
		c(51 / 255.f, 140 / 255.f, 255 / 255.f, 1.0f, &bar);
		c(0.45f, 0.90f, 1.0f, 1.0f, &accent);
		c(0.5f, 0.5f, 0.5f, 1.0f, &gray);
		c(1, 0.15f, 0.15f, 1, &red);
		c(0.15f, 0.9f, 0.2f, 1, &green);
		c(0.2f, 0.35f, 1, 1, &blue);
		c(0.1f, 0.9f, 0.95f, 1, &cyan);
		c(0.95f, 0.15f, 0.9f, 1, &magenta);
		c(0.98f, 0.9f, 0.15f, 1, &yellow);
		c(0, 0, 0, 1, &black);
	}
};

static void
corner(CalibBr &b, ID2D1RenderTarget *rt, float x, float y, float dx, float dy)
{
	/* L bracket of arm length 70, thickness 7, from corner (x,y) extending by (dx,dy) signs. */
	const float L = 70.0f;
	float x2 = x + dx * L, y2 = y + dy * L;
	rt->FillRectangle(D2D1::RectF(x < x2 ? x : x2, y - 3.5f, x < x2 ? x2 : x, y + 3.5f), b.white);
	rt->FillRectangle(D2D1::RectF(x - 3.5f, y < y2 ? y : y2, x + 3.5f, y < y2 ? y2 : y), b.white);
}

static void
draw_chart(CalibGfx &g, ID2D1RenderTarget *rt)
{
	CalibBr b(rt);
	rt->BeginDraw();
	rt->SetTransform(D2D1::Matrix3x2F::Identity());
	rt->Clear(D2D1::ColorF(14 / 255.f, 18 / 255.f, 24 / 255.f, 1.0f));

	auto text = [&](const wchar_t *t, IDWriteTextFormat *f, float x, float y, float w, float h,
	                ID2D1SolidColorBrush *br) {
		rt->DrawText(t, (UINT32)wcslen(t), f, D2D1::RectF(x, y, x + w, y + h), br, D2D1_DRAW_TEXT_OPTIONS_CLIP);
	};

	/* top accent bar */
	rt->FillRectangle(D2D1::RectF(0, 0, (float)CB_W, 6.0f), b.bar);
	text(L"清晰度校准", g.f_h1.Get(), 60, 26, 1200, 110, b.white);
	text(L"调整设置 直到最清晰", g.f_sub.Get(), (float)CB_W - 860, 50, 800, 60, b.accent);

	/* corner brackets + labels */
	corner(b, rt, 40, 40, 1, 1);
	corner(b, rt, (float)CB_W - 40, 40, -1, 1);
	corner(b, rt, 40, (float)CB_H - 40, 1, -1);
	corner(b, rt, (float)CB_W - 40, (float)CB_H - 40, -1, -1);
	text(L"左上", g.f_corner.Get(), 60, 62, 160, 46, b.white);
	text(L"右上", g.f_corner.Get(), (float)CB_W - 220, 62, 160, 46, b.white);
	text(L"左下", g.f_corner.Get(), 60, (float)CB_H - 112, 160, 46, b.white);
	text(L"右下", g.f_corner.Get(), (float)CB_W - 220, (float)CB_H - 112, 160, 46, b.white);

	/* readability text block */
	text(L"校准空间 清晰度测试", g.f_t1.Get(), 120, 170, 1500, 96, b.white);
	text(L"调整瞳距 距离 大小 曲率 高度", g.f_t2.Get(), 120, 268, 1500, 72, b.white);
	text(L"按菜单键设置 点校准完成退出", g.f_t3.Get(), 120, 344, 1200, 50, b.accent);
	text(L"文字清晰度测试 0123456789", g.f_t4.Get(), 120, 398, 900, 40, b.white);
	text(L"ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz", g.f_alpha.Get(), 120, 440, 1300, 32, b.gray);

	/* vertical line pairs: 6 sharpness steps */
	{
		float x0 = 120.0f, y0 = 540.0f, h = 260.0f;
		const int widths[6] = {8, 6, 4, 3, 2, 1};
		for (int i = 0; i < 6; i++) {
			int lw = widths[i];
			float x = x0 + i * 170.0f;
			float gap = (float)(lw * 2);
			rt->FillRectangle(D2D1::RectF(x, y0, x + lw, y0 + h), b.white);
			rt->FillRectangle(D2D1::RectF(x + lw + gap, y0, x + lw + gap + lw, y0 + h), b.white);
			wchar_t lbl[24];
			swprintf(lbl, 24, L"%d px", lw);
			text(lbl, g.f_small.Get(), x - 20, y0 - 30, 160, 24, b.gray);
		}
	}

	/* horizontal line pairs: 4 sharpness steps */
	{
		float x0 = 120.0f, y0 = 850.0f, w = 380.0f;
		const int heights[4] = {4, 3, 2, 1};
		for (int i = 0; i < 4; i++) {
			int lh = heights[i];
			float y = y0 + i * 52.0f;
			float gap = (float)(lh * 3);
			rt->FillRectangle(D2D1::RectF(x0, y, x0 + w, y + lh), b.white);
			rt->FillRectangle(D2D1::RectF(x0, y + lh + gap, x0 + w, y + lh + gap + lh), b.white);
			wchar_t lbl[24];
			swprintf(lbl, 24, L"%d px", lh);
			text(lbl, g.f_small.Get(), x0 + w + 16, y - 4, 120, 24, b.gray);
		}
	}

	/* 1px vertical stripe patch */
	{
		float x = 660.0f, y = 850.0f, w = 300.0f, h = 90.0f;
		for (int i = 0; i < (int)(w / 2); i++) {
			rt->FillRectangle(D2D1::RectF(x + i * 2, y, x + i * 2 + 1, y + h), b.white);
		}
		text(L"1 px", g.f_small.Get(), x, y + h + 6, 100, 24, b.gray);
	}

	/* grid */
	{
		float x = 1080.0f, y = 540.0f, w = 360.0f, h = 360.0f;
		for (int i = 0; i <= 18; i++) {
			float gx = x + i * 20.0f;
			rt->FillRectangle(D2D1::RectF(gx, y, gx + 1, y + h), b.gray);
			float gy = y + i * 20.0f;
			rt->FillRectangle(D2D1::RectF(x, gy, x + w, gy + 1), b.gray);
		}
	}

	/* checkerboard */
	{
		float x = 1500.0f, y = 540.0f;
		const float sq = 24.0f;
		for (int j = 0; j < 10; j++) {
			for (int i = 0; i < 10; i++) {
				if (((i + j) & 1) == 0) {
					rt->FillRectangle(D2D1::RectF(x + i * sq, y + j * sq, x + (i + 1) * sq, y + (j + 1) * sq),
					                  b.white);
				}
			}
		}
	}

	/* concentric circles + crosshair */
	{
		float cx = 2080.0f, cy = 720.0f;
		for (int r = 40; r <= 280; r += 30) {
			rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), (float)r, (float)r), b.white, 2.0f);
		}
		rt->FillRectangle(D2D1::RectF(cx - 20, cy - 1, cx + 20, cy + 1), b.accent);
		rt->FillRectangle(D2D1::RectF(cx - 1, cy - 20, cx + 1, cy + 20), b.accent);
	}

	/* grayscale ramp: 16 levels */
	{
		float x = 1680.0f, y = 960.0f, h = 120.0f;
		for (int i = 0; i < 16; i++) {
			rt->FillRectangle(D2D1::RectF(x + i * 44.0f, y, x + (i + 1) * 44.0f - 2, y + h), b.gray16[i]);
		}
	}

	/* 8 color bars */
	{
		float x = 1680.0f, y = 1110.0f;
		ID2D1SolidColorBrush *cols[8] = {b.red,   b.green, b.blue,  b.cyan,
		                                 b.magenta, b.yellow, b.white, b.black};
		for (int i = 0; i < 8; i++) {
			rt->FillRectangle(D2D1::RectF(x + i * 56.0f, y, x + (i + 1) * 56.0f - 6, y + 70.0f), cols[i]);
			rt->DrawRectangle(D2D1::RectF(x + i * 56.0f, y, x + (i + 1) * 56.0f - 6, y + 70.0f), b.gray, 1.0f);
		}
	}

	/* white card with dark text */
	{
		D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(120, 1070, 760, 1290), 16.0f, 16.0f);
		rt->FillRoundedRectangle(rr, b.white);
		text(L"校准完成 0123456789", g.f_card.Get(), 160, 1100, 560, 50, b.dark);
		text(L"文字清晰度测试", g.f_cardb.Get(), 160, 1170, 560, 46, b.dark);
	}

	/* bottom strip */
	text(L"瞳距 55-71 毫米  /  距离 大小 曲率 高度  /  按菜单键 设置  点校准完成 退出", g.f_bottom.Get(), 0,
	     (float)CB_H - 70, (float)CB_W, 40, b.accent);

	HRESULT hr = rt->EndDraw();
	if (FAILED(hr)) {
		ov_log("calib: chart EndDraw failed 0x%08lx", (unsigned long)hr);
	}
}

bool
ov_run_calib(OvXr *x)
{
	CalibGfx *g = new CalibGfx();
	if (!g->init()) {
		delete g;
		ov_xr_fini(x);
		return false;
	}

	int64_t fmt = 0;
	bool is_bgra = true, is_srgb = false;
	if (!ov_xr_pick_format(x, false, true, &fmt, &is_bgra, &is_srgb)) {
		delete g;
		ov_xr_fini(x);
		return false;
	}
	XrSwapchain sc = XR_NULL_HANDLE;
	std::vector<XrSwapchainImageD3D11KHR> images;
	if (!ov_xr_create_swapchain(x, CB_W, CB_H, fmt, &sc, &images)) {
		delete g;
		ov_xr_fini(x);
		return false;
	}

	/* Private chart texture, drawn once. */
	ComPtr<ID3D11Texture2D> chart;
	D3D11_TEXTURE2D_DESC td;
	memset(&td, 0, sizeof(td));
	td.Width = CB_W;
	td.Height = CB_H;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	HRESULT hr = x->dev->CreateTexture2D(&td, NULL, &chart);
	if (FAILED(hr) || chart.Get() == NULL) {
		ov_log("calib: chart texture failed 0x%08lx", (unsigned long)hr);
		xrDestroySwapchain(sc);
		delete g;
		ov_xr_fini(x);
		return false;
	}
	{
		IDXGISurface *surf = NULL;
		hr = chart->QueryInterface(__uuidof(IDXGISurface), (void **)&surf);
		if (SUCCEEDED(hr) && surf != NULL) {
			ComPtr<ID2D1RenderTarget> rt;
			D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
			    D2D1_RENDER_TARGET_TYPE_DEFAULT,
			    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
			hr = g->factory->CreateDxgiSurfaceRenderTarget(surf, &props, &rt);
			surf->Release();
			if (SUCCEEDED(hr) && rt.Get() != NULL) {
				draw_chart(*g, rt.Get());
				rt.Reset();
			} else {
				ov_log("calib: chart RT failed 0x%08lx", (unsigned long)hr);
			}
		} else {
			ov_log("calib: chart surface failed 0x%08lx", (unsigned long)hr);
		}
	}
	x->ctx->Flush();

	XrCompositionLayerQuad q_layer;
	XrCompositionLayerCylinderKHR c_layer;
	struct hwrx_shm_ctrl *ctrl = NULL;
	hwrx_shm_state st;
	bool saw_active = false;
	long long start_ns = ov_now_ns();
	long long last_log_ns = 0;
	bool warned_cyl = false;
	ov_desktop_cfg dcfg;
	ov_desktop_cfg_defaults(&dcfg);

	ov_xr_run_frames(x, [&](const XrFrameState &fs, std::vector<const XrCompositionLayerBaseHeader *> &layers) {
		(void)fs;
		ctrl = hwrx_shm_get_ctrl();
		memset(&st, 0, sizeof(st));
		if (ctrl != NULL && hwrx_shm_state_read(ctrl, &st)) {
			if (st.calib_active != 0) {
				saw_active = true;
			}
		}
		long long now = ov_now_ns();
		if (!saw_active) {
			/* Give the runtime a moment to see CALIB_OPEN; then leave. */
			if ((now - start_ns) > 1500LL * 1000LL * 1000LL) {
				ov_log("calib: calibration space not active, exiting");
				if (ctrl != NULL && st.calib_active == 0) {
					hwrx_shm_send_cmd(ctrl, HWRX_ROLE_CALIB, HWRX_CMD_CALIB_DONE, 0, 0, 0, 0);
				}
				ov_xr_stop(x);
			}
			return;
		}
		if (st.calib_active == 0) {
			ov_log("calib: calibration space closed by runtime/menu, exiting");
			hwrx_shm_send_cmd(ctrl, HWRX_ROLE_CALIB, HWRX_CMD_CALIB_DONE, 0, 0, 0, 0);
			ov_xr_stop(x);
			return;
		}

		/* Geometry: follow the same anchor / settings as the desktop quad. */
		float ax = 0, ay = 0, az = 0, ayaw = 0, apitch = 0, glide = 0, tex_aspect = (float)CB_H / (float)CB_W;
		int valid_u = 0;
		uint32_t valid = 0;
		if (ctrl != NULL) {
			hwrx_shm_anchor_read(ctrl, &valid, &ax, &ay, &az, &ayaw, &apitch, &glide, &tex_aspect);
			valid_u = valid != 0;
		}
		if (!valid_u) {
			/* Fall back to the head pose from the input snapshot. */
			const struct hwrx_shm_input_block *ib = hwrx_shm_get_input();
			hwrx_shm_input in;
			if (ib != NULL && hwrx_shm_input_read(ib, &in) && in.head_valid) {
				ax = in.head.px;
				ay = in.head.py;
				az = in.head.pz;
				ayaw = ov_yaw_of(in.head.qx, in.head.qy, in.head.qz, in.head.qw);
				apitch = 0.0f; /* level straight ahead, same as the desktop anchor */
			}
		}
		/* Live desktop settings (distance/width/curvature/height_pct are read
		 * through hwrx_settings each frame so the chart moves while adjusting). */
		hwrx_settings_get("distance", &dcfg.distance);
		hwrx_settings_get("width", &dcfg.width);
		hwrx_settings_get("curvature", &dcfg.curvature);
		hwrx_settings_get("height_pct", &dcfg.height_pct);

		/* aspect of the chart texture for width/height ratio */
		float apos[3] = {ax, ay, az};
		ov_layer_geom g;
		ov_desktop_geom(apos, ayaw, apitch, &dcfg, (float)CB_H / (float)CB_W, &g);
		struct OvStageFix fix;
		{
			const struct hwrx_shm_input_block *ib2 = hwrx_shm_get_input();
			hwrx_shm_input in2;
			if (ib2 != NULL && hwrx_shm_input_read(ib2, &in2) && in2.head_valid) {
				ov_stage_fix_compute(x, fs.predictedDisplayTime, &in2.head, &fix);
			}
		}
		if (fix.have) {
			g.px += fix.dx;
			g.py += fix.dy;
			g.pz += fix.dz;
		}

		uint32_t idx = 0;
		XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
		XrResult r = xrAcquireSwapchainImage(sc, &ai, &idx);
		if (r != XR_SUCCESS) {
			return;
		}
		XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
		wi.timeout = XR_INFINITE_DURATION;
		r = xrWaitSwapchainImage(sc, &wi);
		if (r != XR_SUCCESS) {
			XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			xrReleaseSwapchainImage(sc, &ri);
			return;
		}
		if (idx < images.size()) {
			x->ctx->CopyResource(images[idx].texture, chart.Get());
		}
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(sc, &ri);

		XrSwapchainSubImage sub;
		sub.swapchain = sc;
		sub.imageRect.offset.x = 0;
		sub.imageRect.offset.y = 0;
		sub.imageRect.extent.width = CB_W;
		sub.imageRect.extent.height = CB_H;
		sub.imageArrayIndex = 0;

		if (!g.cylinder) {
			memset(&q_layer, 0, sizeof(q_layer));
			q_layer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
			q_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			q_layer.space = x->stage_space;
			q_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
			q_layer.subImage = sub;
			q_layer.pose.orientation = {g.qx, g.qy, g.qz, g.qw};
			q_layer.pose.position = {g.px, g.py, g.pz};
			q_layer.size = {g.size_w, g.size_h};
			layers.push_back((const XrCompositionLayerBaseHeader *)&q_layer);
		} else if (x->enabled_cylinder) {
			memset(&c_layer, 0, sizeof(c_layer));
			c_layer.type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
			c_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			c_layer.space = x->stage_space;
			c_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
			c_layer.subImage = sub;
			c_layer.pose.orientation = {g.qx, g.qy, g.qz, g.qw};
			c_layer.pose.position = {g.px, g.py, g.pz};
			c_layer.radius = g.radius;
			c_layer.centralAngle = g.central_angle;
			c_layer.aspectRatio = g.aspect;
			layers.push_back((const XrCompositionLayerBaseHeader *)&c_layer);
		} else {
			if (!warned_cyl) {
				warned_cyl = true;
				ov_log("calib: cylinder layer unavailable, showing flat");
				ov_desktop_cfg flat = dcfg;
				flat.curvature = 0;
				ov_desktop_geom(apos, ayaw, apitch, &flat, (float)CB_H / (float)CB_W, &g);
				memset(&q_layer, 0, sizeof(q_layer));
				q_layer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
				q_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
				q_layer.space = x->stage_space;
				q_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
				q_layer.subImage = sub;
				q_layer.pose.orientation = {g.qx, g.qy, g.qz, g.qw};
				q_layer.pose.position = {g.px, g.py, g.pz};
				q_layer.size = {g.size_w, g.size_h};
				layers.push_back((const XrCompositionLayerBaseHeader *)&q_layer);
			}
		}
		if (now - last_log_ns > 5000LL * 1000LL * 1000LL) {
			last_log_ns = now;
			ov_log("calib: active, anchor_valid=%d pos=(%.2f %.2f %.2f) yaw=%.0f curv=%.0f", valid_u, (double)ax,
			       (double)ay, (double)az, (double)(ayaw * 57.2957795f), (double)dcfg.curvature);
		}
	});

	xrDestroySwapchain(sc);
	delete g;
	return true;
}