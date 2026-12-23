// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Test HUD overlay role: a small head-following status panel for the
 *         hands-on (wearing the glasses) verification runs. The compositor
 *         output is black while no application is running, so this panel is
 *         what tells the tester "the runtime is alive and data is flowing".
 *
 *         Content comes from a UTF-8 text file (HWRX_HUD_FILE, default
 *         runtime root\tools\verif\hud.txt): the first line is the title,
 *         the following lines are body text, up to 4. The footer is drawn by
 *         the HUD itself: wall clock (ticks every 200 ms -> visibly alive), the
 *         pose input rate measured from Local\HuaweiXR_Input source_seq, and a
 *         green LED that blinks.
 *
 *         D3D11 + Direct2D/DirectWrite into a private 1024x384 texture, copied
 *         into the swapchain every frame. Not part of run_runtime: started on
 *         demand (hwrx-overlay.exe hud) only while tests are running.
 */
#include "ov_roles.h"

#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>

#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

#define HUD_W 1024
#define HUD_H 384

struct HudGfx
{
	ComPtr<ID2D1Factory> factory;
	ComPtr<IDWriteFactory> dwrite;
	ComPtr<IDWriteTextFormat> f_title, f_body, f_foot, f_tag;
	bool ready = false;

	bool
	mk(const wchar_t *fam, float size, DWRITE_FONT_WEIGHT w, ComPtr<IDWriteTextFormat> &out)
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
		out->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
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
			ov_log("hud: D2D1CreateFactory failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
		                         (IUnknown **)dwrite.GetAddressOf());
		if (FAILED(hr)) {
			ov_log("hud: DWriteCreateFactory failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		if (!mk(L"Microsoft YaHei UI", 44.0f, DWRITE_FONT_WEIGHT_BOLD, f_title) ||
		    !mk(L"Microsoft YaHei UI", 31.0f, DWRITE_FONT_WEIGHT_NORMAL, f_body) ||
		    !mk(L"Microsoft YaHei UI", 23.0f, DWRITE_FONT_WEIGHT_NORMAL, f_foot) ||
		    !mk(L"Microsoft YaHei UI", 22.0f, DWRITE_FONT_WEIGHT_BOLD, f_tag)) {
			ov_log("hud: CreateTextFormat failed");
			return false;
		}
		ready = true;
		return true;
	}
};

/*! Read the HUD text file (UTF-8, one entry per line, blank lines skipped). */
static std::vector<std::wstring>
hud_read_lines(const wchar_t *path)
{
	std::vector<std::wstring> out;
	FILE *f = _wfopen(path, L"rb");
	if (f == NULL) {
		return out;
	}
	char buf[4096];
	size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[n] = '\0';
	if (n == 0) {
		return out;
	}
	/* Strip a UTF-8 BOM if present. */
	if (n >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) {
		memmove(buf, buf + 3, n - 2);
		n -= 3;
	}
	int wn = MultiByteToWideChar(CP_UTF8, 0, buf, (int)n, NULL, 0);
	if (wn <= 0) {
		return out;
	}
	std::wstring w((size_t)wn, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, buf, (int)n, &w[0], wn);
	size_t p = 0;
	while (p <= w.size()) {
		size_t e = w.find(L'\n', p);
		if (e == std::wstring::npos) {
			e = w.size();
		}
		std::wstring line = w.substr(p, e - p);
		while (!line.empty() && (line.back() == L'\r' || line.back() == L' ' || line.back() == L'\t')) {
			line.pop_back();
		}
		size_t s = 0;
		while (s < line.size() && (line[s] == L' ' || line[s] == L'\t')) {
			s++;
		}
		line = line.substr(s);
		if (!line.empty()) {
			out.push_back(line);
		}
		if (e == w.size()) {
			break;
		}
		p = e + 1;
	}
	return out;
}

static void
hud_draw(HudGfx &g, ID2D1RenderTarget *rt, const std::vector<std::wstring> &lines, bool led_on, const wchar_t *foot)
{
	rt->BeginDraw();
	rt->SetTransform(D2D1::Matrix3x2F::Identity());
	rt->Clear(D2D1::ColorF(0, 0, 0, 0));

	ComPtr<ID2D1SolidColorBrush> bg, border, white, dim, acc, led, led_dim;
	rt->CreateSolidColorBrush(D2D1::ColorF(0.04f, 0.06f, 0.10f, 0.86f), bg.GetAddressOf());
	rt->CreateSolidColorBrush(D2D1::ColorF(0.35f, 0.75f, 1.0f, 0.90f), border.GetAddressOf());
	rt->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), white.GetAddressOf());
	rt->CreateSolidColorBrush(D2D1::ColorF(0.70f, 0.78f, 0.88f, 1.0f), dim.GetAddressOf());
	rt->CreateSolidColorBrush(D2D1::ColorF(0.65f, 0.92f, 1.0f, 1.0f), acc.GetAddressOf());
	rt->CreateSolidColorBrush(D2D1::ColorF(0.25f, 1.0f, 0.45f, 1.0f), led.GetAddressOf());
	rt->CreateSolidColorBrush(D2D1::ColorF(0.10f, 0.30f, 0.16f, 1.0f), led_dim.GetAddressOf());

	D2D1_ROUNDED_RECT panel = D2D1::RoundedRect(D2D1::RectF(8, 8, HUD_W - 8, HUD_H - 8), 26.0f, 26.0f);
	rt->FillRoundedRectangle(panel, bg.Get());
	rt->DrawRoundedRectangle(panel, border.Get(), 3.0f);

	rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(48.0f, 50.0f), 13.0f, 13.0f), led_on ? led.Get() : led_dim.Get());

	auto text = [&](const std::wstring &t, IDWriteTextFormat *f, float x, float y, float w, float h,
	                ID2D1SolidColorBrush *br) {
		if (t.empty()) {
			return;
		}
		rt->DrawText(t.c_str(), (UINT32)t.size(), f, D2D1::RectF(x, y, x + w, y + h), br,
		             D2D1_DRAW_TEXT_OPTIONS_CLIP);
	};

	text(L"测试进行中 · LIVE", g.f_tag.Get(), 72, 35, 600, 34, acc.Get());
	if (!lines.empty()) {
		text(lines[0], g.f_title.Get(), 40, 86, HUD_W - 80, 62, white.Get());
	} else {
		text(L"等待测试指令", g.f_title.Get(), 40, 86, HUD_W - 80, 62, dim.Get());
	}
	for (size_t i = 1; i < lines.size() && i <= 4; i++) {
		text(lines[i], g.f_body.Get(), 40, 150 + (float)(i - 1) * 45.0f, HUD_W - 80, 44, white.Get());
	}
	text(std::wstring(foot), g.f_foot.Get(), 40, HUD_H - 44, HUD_W - 80, 30, dim.Get());

	HRESULT hr = rt->EndDraw();
	if (FAILED(hr)) {
		ov_log("hud: EndDraw failed 0x%08lx", (unsigned long)hr);
	}
}

bool
ov_run_hud(OvXr *x)
{
	HudGfx *g = new HudGfx();
	if (!g->init()) {
		delete g;
		return false;
	}
	int64_t fmt = 0;
	bool is_bgra = true, is_srgb = false;
	if (!ov_xr_pick_format(x, false, true, &fmt, &is_bgra, &is_srgb)) {
		delete g;
		return false;
	}
	XrSwapchain sc = XR_NULL_HANDLE;
	std::vector<XrSwapchainImageD3D11KHR> images;
	if (!ov_xr_create_swapchain(x, HUD_W, HUD_H, fmt, &sc, &images)) {
		delete g;
		return false;
	}

	/* Private panel texture, redrawn in place every 200 ms. */
	ComPtr<ID3D11Texture2D> tex;
	D3D11_TEXTURE2D_DESC td;
	memset(&td, 0, sizeof(td));
	td.Width = HUD_W;
	td.Height = HUD_H;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	HRESULT hr = x->dev->CreateTexture2D(&td, NULL, tex.GetAddressOf());
	if (FAILED(hr) || tex.Get() == NULL) {
		ov_log("hud: panel texture failed 0x%08lx", (unsigned long)hr);
		xrDestroySwapchain(sc);
		delete g;
		return false;
	}
	ComPtr<ID2D1RenderTarget> rt;
	{
		IDXGISurface *surf = NULL;
		hr = tex->QueryInterface(__uuidof(IDXGISurface), (void **)&surf);
		if (SUCCEEDED(hr) && surf != NULL) {
			D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
			    D2D1_RENDER_TARGET_TYPE_DEFAULT,
			    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
			hr = g->factory->CreateDxgiSurfaceRenderTarget(surf, &props, rt.GetAddressOf());
			surf->Release();
		}
		if (rt.Get() == NULL) {
			ov_log("hud: panel RT failed 0x%08lx", (unsigned long)hr);
			xrDestroySwapchain(sc);
			delete g;
			return false;
		}
	}

	const wchar_t *file = _wgetenv(L"HWRX_HUD_FILE");
	if (file == NULL || file[0] == L'\0') {
		file = L"D:\\huawei\\monado\\tools\\verif\\hud.txt";
	}

	std::vector<std::wstring> lines;
	wchar_t foot[200] = L"";
	long long last_draw_ns = 0;
	long long last_dbg_ns = 0;
	long long rate_t0_ns = 0;
	uint64_t last_seq = 0;
	int rate = -1;
	bool have_seq = false;

	XrCompositionLayerQuad q_layer;
	memset(&q_layer, 0, sizeof(q_layer));

	ov_xr_run_frames(x, [&](const XrFrameState &fs, std::vector<const XrCompositionLayerBaseHeader *> &layers) {
		(void)fs;
		hwrx_shm_input in;
		memset(&in, 0, sizeof(in));
		bool have = false;
		const struct hwrx_shm_input_block *ib = hwrx_shm_get_input();
		if (ib != NULL && hwrx_shm_input_read(ib, &in) && in.head_valid) {
			have = true;
		}

		long long now = ov_now_ns();
		if (have) {
			if (!have_seq) {
				have_seq = true;
				last_seq = in.source_seq;
				rate_t0_ns = now;
			} else if (now - rate_t0_ns >= 1000000000LL) {
				double dt = (double)(now - rate_t0_ns) / 1e9;
				double d = (double)(in.source_seq - last_seq);
				rate = (int)(d / dt + 0.5);
				last_seq = in.source_seq;
				rate_t0_ns = now;
			}
		} else {
			rate = -1;
			have_seq = false;
		}

		if (now - last_draw_ns >= 200LL * 1000 * 1000) {
			last_draw_ns = now;
			lines = hud_read_lines(file);
			SYSTEMTIME st;
			GetLocalTime(&st);
			wchar_t rate_s[24];
			if (rate >= 0) {
				swprintf(rate_s, 24, L"%d 次/秒", rate);
			} else {
				swprintf(rate_s, 24, L"无输入");
			}
			swprintf(foot, 200, L"%02u:%02u:%02u.%03u  ·  位姿输入 %ls  ·  seq %llu", (unsigned)st.wHour,
			         (unsigned)st.wMinute, (unsigned)st.wSecond, (unsigned)st.wMilliseconds, rate_s,
			         (unsigned long long)(have ? in.source_seq : 0));
			bool led_on = ((now / 400000000LL) & 1) == 0;
			hud_draw(*g, rt.Get(), lines, led_on, foot);
			x->ctx->Flush();
		}

		/* Head-locked placement: 1.35 m along the true view axis, 0.10 m below.
		 * Use the full head orientation (roll included). The earlier version
		 * rebuilt q from yaw/pitch only and rotated it with a half-angle
		 * formula (see ov_quat_rotate), which left the panel up to 45 deg off
		 * to the side when the head was yawed - observed 2026-12-22 evening. */
		float qx = 0, qy = 0, qz = 0, qw = 1, px = 0, py = 1.2f, pz = -1.35f;
		if (have) {
			qx = in.head.qx;
			qy = in.head.qy;
			qz = in.head.qz;
			qw = in.head.qw;
			float fx, fy, fz, ux, uy, uz;
			ov_quat_rotate(qx, qy, qz, qw, 0.0f, 0.0f, -1.0f, &fx, &fy, &fz);
			ov_quat_rotate(qx, qy, qz, qw, 0.0f, 1.0f, 0.0f, &ux, &uy, &uz);
			const float dist = 1.35f, down = 0.10f;
			px = in.head.px + fx * dist - ux * down;
			py = in.head.py + fy * dist - uy * down;
			pz = in.head.pz + fz * dist - uz * down;
		}
		/* Once a second: the head pose this frame was placed from and where the
		 * quad went. Lets the log answer "why is the panel not in front of me"
		 * (no input, stale pose, quad meters away) without wearing the headset. */
		if (now - last_dbg_ns >= 1000000000LL) {
			last_dbg_ns = now;
			ov_log("hud: have=%d head=(%.2f %.2f %.2f) quad=(%.2f %.2f %.2f) q=(%.3f %.3f %.3f %.3f)",
			       have ? 1 : 0, (double)in.head.px, (double)in.head.py, (double)in.head.pz, (double)px,
			       (double)py, (double)pz, (double)qx, (double)qy, (double)qz, (double)qw);
		}

		uint32_t idx = 0;
		XrSwapchainImageAcquireInfo ai = {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
		if (xrAcquireSwapchainImage(sc, &ai, &idx) != XR_SUCCESS) {
			return;
		}
		XrSwapchainImageWaitInfo wi = {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
		wi.timeout = XR_INFINITE_DURATION;
		if (xrWaitSwapchainImage(sc, &wi) != XR_SUCCESS) {
			XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			xrReleaseSwapchainImage(sc, &ri);
			return;
		}
		if (idx < images.size()) {
			x->ctx->CopyResource(images[idx].texture, tex.Get());
		}
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(sc, &ri);

		memset(&q_layer, 0, sizeof(q_layer));
		q_layer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
		q_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
		q_layer.space = x->stage_space;
		q_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
		q_layer.subImage.swapchain = sc;
		q_layer.subImage.imageRect.offset.x = 0;
		q_layer.subImage.imageRect.offset.y = 0;
		q_layer.subImage.imageRect.extent.width = HUD_W;
		q_layer.subImage.imageRect.extent.height = HUD_H;
		q_layer.subImage.imageArrayIndex = 0;
		q_layer.pose.orientation = {qx, qy, qz, qw};
		q_layer.pose.position = {px, py, pz};
		q_layer.size.width = 1.35f;
		q_layer.size.height = 1.35f * (float)HUD_H / (float)HUD_W;
		layers.push_back((const XrCompositionLayerBaseHeader *)&q_layer);
	});

	xrDestroySwapchain(sc);
	delete g;
	return true;
}