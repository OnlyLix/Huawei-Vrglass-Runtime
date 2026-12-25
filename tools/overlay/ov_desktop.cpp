// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Desktop overlay role: mirrors the primary Windows desktop onto a
 *         quad or cylinder layer in its own OpenXR overlay session.
 *
 * Ported from comp_desktop.c (removed from the runtime). The anchor is frozen
 * in local space (space-fixed) unless the user turns `fixed` off; a recenter
 * command from the runtime glides the anchor to the head and freezes it again.
 * The frozen anchor is published to Local\HuaweiXR_Ctrl so the calibration
 * overlay draws its chart at exactly the same place.
 */
#include "ov_roles.h"

#include <d3d11.h>
#include <dxgi1_4.h>

/* ------------------------------------------------------------- capture */

struct DesktopCapture
{
	uint32_t tex_w = 0, tex_h = 0;

	ID3D11Device *dev = NULL;
	ID3D11DeviceContext *ctx = NULL;
	IDXGIOutputDuplication *dup = NULL;
	ID3D11Texture2D *staging = NULL;
	uint32_t cap_w = 0, cap_h = 0;
	int black_streak = 0;
	int monitor = -1;
	int dup_force = 0; /* 0 auto, 1 force dup, 2 force gdi */
	bool gdi_mode = false;
	bool dup_open_failed = false;

	HDC gdi_dc = NULL;
	HBITMAP gdi_bmp = NULL;
	void *gdi_bits = NULL;
	uint32_t gdi_w = 0, gdi_h = 0;

	void
	close(void)
	{
		if (staging) {
			staging->Release();
			staging = NULL;
		}
		if (dup) {
			dup->Release();
			dup = NULL;
		}
		if (ctx) {
			ctx->Release();
			ctx = NULL;
		}
		if (dev) {
			dev->Release();
			dev = NULL;
		}
		if (gdi_bmp) {
			DeleteObject(gdi_bmp);
			gdi_bmp = NULL;
			gdi_bits = NULL;
		}
		if (gdi_dc) {
			DeleteDC(gdi_dc);
			gdi_dc = NULL;
		}
	}
};

static void
crop_rect(uint32_t tex_w, uint32_t tex_h, int sw, int sh, int *sx, int *sy, int *cw, int *ch)
{
	double ta = (double)tex_w / (double)tex_h;
	double sa = (double)sw / (double)sh;
	int x = 0, y = 0, w = sw, h = sh;
	if (sa > ta) {
		w = (int)((double)sh * ta + 0.5);
		x = (sw - w) / 2;
	} else if (sa < ta) {
		h = (int)((double)sw / ta + 0.5);
		y = (sh - h) / 2;
	}
	*sx = x;
	*sy = y;
	*cw = w;
	*ch = h;
}

static bool
frame_is_black(const uint8_t *px, uint32_t tw, uint32_t th)
{
	size_t n = (size_t)tw * (size_t)th;
	for (size_t i = 0; i < n; i += 97) {
		if ((px[i * 4] | px[i * 4 + 1] | px[i * 4 + 2]) != 0) {
			return false;
		}
	}
	return true;
}

/*! BGRA source (byte0=B byte1=G byte2=R byte3=A) -> target format,
 *  premultiplied by opacity. out_bgra selects B8G8R8A8 vs R8G8B8A8. */
static void
convert_row(const uint8_t *src, uint8_t *dst, uint32_t w, float opacity, bool out_bgra)
{
	if (opacity >= 0.999f) {
		for (uint32_t i = 0; i < w; i++) {
			uint8_t b = src[i * 4 + 0], g = src[i * 4 + 1], r = src[i * 4 + 2];
			if (out_bgra) {
				dst[i * 4 + 0] = b;
				dst[i * 4 + 1] = g;
				dst[i * 4 + 2] = r;
			} else {
				dst[i * 4 + 0] = r;
				dst[i * 4 + 1] = g;
				dst[i * 4 + 2] = b;
			}
			dst[i * 4 + 3] = 255;
		}
		return;
	}
	uint32_t ai = (uint32_t)(opacity * 255.0f + 0.5f);
	for (uint32_t i = 0; i < w; i++) {
		uint32_t b = src[i * 4 + 0], g = src[i * 4 + 1], r = src[i * 4 + 2];
		b = ((b * ai + 128u) * 257u) >> 16;
		g = ((g * ai + 128u) * 257u) >> 16;
		r = ((r * ai + 128u) * 257u) >> 16;
		if (out_bgra) {
			dst[i * 4 + 0] = (uint8_t)b;
			dst[i * 4 + 1] = (uint8_t)g;
			dst[i * 4 + 2] = (uint8_t)r;
		} else {
			dst[i * 4 + 0] = (uint8_t)r;
			dst[i * 4 + 1] = (uint8_t)g;
			dst[i * 4 + 2] = (uint8_t)b;
		}
		dst[i * 4 + 3] = (uint8_t)ai;
	}
}

static bool
dup_open(DesktopCapture *c)
{
	if (c->dup != NULL) {
		return true;
	}
	UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
	HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, NULL, 0, D3D11_SDK_VERSION, &c->dev,
	                               NULL, &c->ctx);
	if (FAILED(hr) || c->dev == NULL) {
		ov_log("desktop: D3D11CreateDevice failed 0x%08lx", (unsigned long)hr);
		return false;
	}
	IDXGIDevice *dxgi_dev = NULL;
	hr = c->dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgi_dev);
	if (FAILED(hr) || dxgi_dev == NULL) {
		ov_log("desktop: no IDXGIDevice");
		return false;
	}
	IDXGIAdapter *adapter = NULL;
	IDXGIFactory1 *factory = NULL;
	bool ok = false;

	if (FAILED(dxgi_dev->GetAdapter(&adapter)) || adapter == NULL) {
		ov_log("desktop: GetAdapter failed");
		goto out;
	}
	if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory1), (void **)&factory)) || factory == NULL) {
		ov_log("desktop: GetParent factory failed");
		goto out;
	}

	IDXGIOutput *pick = NULL;
	int wanted = c->monitor;
	int seen = 0;
	for (UINT a = 0;; a++) {
		IDXGIAdapter1 *ad = NULL;
		if (factory->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND || ad == NULL) {
			break;
		}
		for (UINT o = 0;; o++) {
			IDXGIOutput *op = NULL;
			if (ad->EnumOutputs(o, &op) == DXGI_ERROR_NOT_FOUND || op == NULL) {
				break;
			}
			DXGI_OUTPUT_DESC desc;
			if (SUCCEEDED(op->GetDesc(&desc)) && desc.AttachedToDesktop) {
				UINT w = (UINT)(desc.DesktopCoordinates.right - desc.DesktopCoordinates.left);
				UINT h = (UINT)(desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top);
				/* Skip the headset panel itself: never mirror our own output. */
				bool is_panel = (w == 3200 && h == 1600);
				bool want_this = !is_panel &&
				                 (wanted < 0 ? (desc.DesktopCoordinates.left == 0 &&
				                                desc.DesktopCoordinates.top == 0)
				                             : (seen == wanted));
				if (want_this && pick == NULL) {
					pick = op;
					pick->AddRef();
					c->cap_w = w;
					c->cap_h = h;
				}
				if (!is_panel) {
					seen++;
				}
			}
			op->Release();
			if (pick != NULL) {
				break;
			}
		}
		ad->Release();
		if (pick != NULL) {
			break;
		}
	}
	if (pick == NULL) {
		ov_log("desktop: no usable output to mirror");
		goto out;
	}
	hr = ((IDXGIOutput1 *)pick)->DuplicateOutput((IUnknown *)c->dev, &c->dup);
	pick->Release();
	if (FAILED(hr) || c->dup == NULL) {
		ov_log("desktop: DuplicateOutput failed 0x%08lx", (unsigned long)hr);
		goto out;
	}
	ov_log("desktop: duplication capturing %ux%u", c->cap_w, c->cap_h);
	ok = true;

out:
	if (factory) {
		factory->Release();
	}
	if (adapter) {
		adapter->Release();
	}
	dxgi_dev->Release();
	return ok;
}

static bool
grab_gdi(DesktopCapture *c, std::vector<uint8_t> &out, float opacity, bool out_bgra)
{
	int sw = GetSystemMetrics(SM_CXSCREEN);
	int sh = GetSystemMetrics(SM_CYSCREEN);
	if (sw <= 0 || sh <= 0) {
		return false;
	}
	int sx, sy, cw, ch;
	crop_rect(c->tex_w, c->tex_h, sw, sh, &sx, &sy, &cw, &ch);
	if (cw != (int)c->tex_w || ch != (int)c->tex_h) {
		return false;
	}
	if (c->gdi_dc == NULL || c->gdi_w != (uint32_t)cw || c->gdi_h != (uint32_t)ch) {
		if (c->gdi_bmp) {
			DeleteObject(c->gdi_bmp);
			c->gdi_bmp = NULL;
			c->gdi_bits = NULL;
		}
		if (c->gdi_dc) {
			DeleteDC(c->gdi_dc);
			c->gdi_dc = NULL;
		}
		BITMAPINFO bi;
		memset(&bi, 0, sizeof(bi));
		bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
		bi.bmiHeader.biWidth = (LONG)cw;
		bi.bmiHeader.biHeight = -(LONG)ch; /* top-down */
		bi.bmiHeader.biPlanes = 1;
		bi.bmiHeader.biBitCount = 32;
		bi.bmiHeader.biCompression = BI_RGB;
		c->gdi_dc = CreateCompatibleDC(NULL);
		if (c->gdi_dc) {
			c->gdi_bmp = CreateDIBSection(c->gdi_dc, &bi, DIB_RGB_COLORS, &c->gdi_bits, NULL, 0);
		}
		if (c->gdi_bmp == NULL || c->gdi_bits == NULL) {
			if (c->gdi_bmp) {
				DeleteObject(c->gdi_bmp);
			}
			if (c->gdi_dc) {
				DeleteDC(c->gdi_dc);
			}
			c->gdi_dc = NULL;
			c->gdi_bmp = NULL;
			c->gdi_bits = NULL;
			ov_log("desktop: GDI capture init failed");
			return false;
		}
		SelectObject(c->gdi_dc, c->gdi_bmp);
		c->gdi_w = (uint32_t)cw;
		c->gdi_h = (uint32_t)ch;
	}
	HDC screen = GetDC(NULL);
	BOOL ok = FALSE;
	if (screen != NULL) {
		ok = BitBlt(c->gdi_dc, 0, 0, cw, ch, screen, sx, sy, SRCCOPY);
		ReleaseDC(NULL, screen);
	}
	if (!ok) {
		return false;
	}
	const uint8_t *src = (const uint8_t *)c->gdi_bits;
	for (uint32_t y = 0; y < c->tex_h; y++) {
		convert_row(src + (size_t)y * c->tex_w * 4, out.data() + (size_t)y * c->tex_w * 4, c->tex_w, opacity, out_bgra);
	}
	return true;
}

/*! Grab one frame. Returns true when `out` was refreshed. */
static bool
desktop_grab(DesktopCapture *c, std::vector<uint8_t> &out, float opacity, bool out_bgra)
{
	if (c->dup_force == 1) {
		c->gdi_mode = false;
	} else if (c->dup_force == 2) {
		c->gdi_mode = true;
	}
	if (c->gdi_mode) {
		return grab_gdi(c, out, opacity, out_bgra);
	}
	if (c->dup == NULL) {
		if (c->dup_open_failed || !dup_open(c)) {
			c->dup_open_failed = true;
			ov_log("desktop: duplication unavailable, falling back to GDI capture");
			c->gdi_mode = true;
			return grab_gdi(c, out, opacity, out_bgra);
		}
	}

	DXGI_OUTDUPL_FRAME_INFO info;
	IDXGIResource *res = NULL;
	HRESULT hr = c->dup->AcquireNextFrame(0, &info, &res);
	if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
		return false;
	}
	if (FAILED(hr)) {
		ov_log("desktop: AcquireNextFrame 0x%08lx, reopening", (unsigned long)hr);
		if (c->staging) {
			c->staging->Release();
			c->staging = NULL;
		}
		c->dup->Release();
		c->dup = NULL;
		return false;
	}
	ID3D11Texture2D *tex = NULL;
	if (res != NULL) {
		res->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&tex);
		res->Release();
	}
	if (tex == NULL) {
		c->dup->ReleaseFrame();
		return false;
	}
	D3D11_TEXTURE2D_DESC desc;
	tex->GetDesc(&desc);
	int cx, cy, cw, ch;
	crop_rect(c->tex_w, c->tex_h, (int)desc.Width, (int)desc.Height, &cx, &cy, &cw, &ch);
	if (cw <= 0 || ch <= 0 || (uint32_t)cw != c->tex_w || (uint32_t)ch != c->tex_h) {
		tex->Release();
		c->dup->ReleaseFrame();
		return false;
	}
	if (c->staging == NULL || desc.Width != c->cap_w || desc.Height != c->cap_h) {
		if (c->staging) {
			c->staging->Release();
			c->staging = NULL;
		}
		D3D11_TEXTURE2D_DESC sd = desc;
		sd.Width = (UINT)cw;
		sd.Height = (UINT)ch;
		sd.Usage = D3D11_USAGE_STAGING;
		sd.BindFlags = 0;
		sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		sd.MiscFlags = 0;
		sd.ArraySize = 1;
		sd.MipLevels = 1;
		hr = c->dev->CreateTexture2D(&sd, NULL, &c->staging);
		if (FAILED(hr)) {
			tex->Release();
			c->dup->ReleaseFrame();
			ov_log("desktop: staging texture failed 0x%08lx", (unsigned long)hr);
			return false;
		}
		c->cap_w = desc.Width;
		c->cap_h = desc.Height;
	}

	D3D11_BOX box;
	box.left = (UINT)cx;
	box.top = (UINT)cy;
	box.front = 0;
	box.right = (UINT)(cx + cw);
	box.bottom = (UINT)(cy + ch);
	box.back = 1;
	c->ctx->CopySubresourceRegion(c->staging, 0, 0, 0, 0, tex, 0, &box);
	tex->Release();
	c->dup->ReleaseFrame();

	D3D11_MAPPED_SUBRESOURCE map;
	hr = c->ctx->Map(c->staging, 0, D3D11_MAP_READ, 0, &map);
	if (FAILED(hr)) {
		ov_log("desktop: staging map failed 0x%08lx", (unsigned long)hr);
		return false;
	}
	for (uint32_t y = 0; y < c->tex_h; y++) {
		const uint8_t *row = (const uint8_t *)map.pData + (size_t)y * map.RowPitch;
		convert_row(row, out.data() + (size_t)y * c->tex_w * 4, c->tex_w, opacity, out_bgra);
	}
	c->ctx->Unmap(c->staging, 0);

	/* Ten black frames in a row while the desktop is clearly not black means
	 * the duplication path answers with nothing useful: use GDI for good. */
	c->black_streak = frame_is_black(out.data(), c->tex_w, c->tex_h) ? c->black_streak + 1 : 0;
	if (c->black_streak >= 10) {
		ov_log("desktop: duplication frames are black, switching to GDI capture");
		c->gdi_mode = true;
		c->black_streak = 0;
	}
	return true;
}

/* ------------------------------------------------------------ anchor math */

/*! Glide time constant and hard duration cap for a recenter. */
#define GLIDE_TAU 0.09f
#define GLIDE_MAX_NS (700LL * 1000LL * 1000LL)

/* Fixed desktop: anchor the screen centre on the current gaze direction
 * (head position, exact yaw + pitch) with no extra vertical lift, so a
 * recenter (reset gaze) drops the screen exactly where the wearer is looking
 * instead of forcing it straight-ahead-and-up. 高度 (height_pct) remains the
 * manual vertical trim. */
#define DESK_LIFT_Y 0.0f

struct DesktopRun
{
	ov_desktop_cfg cfg;
	bool have_cfg = false;
	bool have_input = false;
	hwrx_shm_input last_in;

	bool have_anchor = false;
	float anchor[3] = {0, 0, 0};
	float cur_yaw = 0;
	float cur_pitch = 0;
	bool glide = false;
	long long glide_t0 = 0;
	bool gen_valid = false;
	uint32_t gen_seen = 0;
	long long last_ns = 0;

	void
	follow(const hwrx_shm_pose &head, float dt)
	{
		float ty = ov_yaw_of(head.qx, head.qy, head.qz, head.qw);
		float tp = ov_pitch_of(head.qx, head.qy, head.qz, head.qw) * cfg.pitch_follow;
		if (!have_anchor || !cfg.follow) {
			cur_yaw = ty;
			cur_pitch = tp;
			have_anchor = true;
			return;
		}
		float dz = cfg.deadzone * (float)M_PI / 180.0f;
		float hold = cfg.hold * (float)M_PI / 180.0f;
		float maxs = cfg.max_speed * (float)M_PI / 180.0f;
		float ey = ov_wrap_pi(ty - cur_yaw);
		float ep = tp - cur_pitch;
		if (fabsf(ey) < hold && fabsf(ep) < hold) {
			return;
		}
		if (fabsf(ey) < dz && fabsf(ep) < dz) {
			return;
		}
		float k = dt / (cfg.tau > 0.05f ? cfg.tau : 0.05f);
		if (k > 1.0f) {
			k = 1.0f;
		}
		float sy = ey * k;
		float sp = ep * k;
		float lim = maxs * dt;
		if (lim > 0.0f) {
			if (sy > lim) sy = lim;
			if (sy < -lim) sy = -lim;
			if (sp > lim) sp = lim;
			if (sp < -lim) sp = -lim;
		}
		cur_yaw = ov_wrap_pi(cur_yaw + sy);
		cur_pitch += sp;
	}

	void
	update_anchor(const hwrx_shm_pose &head, bool head_valid, float dt, long long now, uint32_t gen)
	{
		/* Never anchor or glide from an invalid head pose: at session start the
		 * glasses streamer may not have published yet (head would be 0,0,0 =
		 * floor), which left the screen far out of view. */
		if (!head_valid) {
			return;
		}
		float ty = ov_yaw_of(head.qx, head.qy, head.qz, head.qw);
		/* Fixed desktop: stay level straight ahead at eye height (pitch 0).
		 * Recenter only re-pins the yaw; the head's pitch at that moment must
		 * not tilt the screen up/down out of view ("screen in front of eyes"). */
		float tp_anchor = 0.0f;
		if (!cfg.fixed) {
			anchor[0] = head.px;
			anchor[1] = head.py;
			anchor[2] = head.pz;
			follow(head, dt);
			return;
		}
		if (!gen_valid) {
			gen_valid = true;
			gen_seen = gen;
		} else if (gen != gen_seen) {
			gen_seen = gen;
			glide = true;
			glide_t0 = now;
			ov_log("desktop: recenter -> desktop back to level front");
		}
		if (!have_anchor) {
			anchor[0] = head.px;
			anchor[1] = head.py + DESK_LIFT_Y;
			anchor[2] = head.pz;
			cur_yaw = ty;
			cur_pitch = tp_anchor;
			have_anchor = true;
			ov_log("desktop: anchor fixed at (%.2f %.2f %.2f) yaw %.1f pitch %.1f", (double)anchor[0],
			       (double)anchor[1], (double)anchor[2], (double)(ty * 57.2957795f),
			       (double)(tp_anchor * 57.2957795f));
			return;
		}
		if (!glide || !head_valid) {
			return;
		}
		float k = 1.0f - expf(-dt / GLIDE_TAU);
		if (k > 1.0f) {
			k = 1.0f;
		}
		float ey = ov_wrap_pi(ty - cur_yaw);
		cur_yaw = ov_wrap_pi(cur_yaw + ey * k);
		cur_pitch += (tp_anchor - cur_pitch) * k;
		anchor[0] += (head.px - anchor[0]) * k;
		anchor[1] += (head.py + DESK_LIFT_Y - anchor[1]) * k;
		anchor[2] += (head.pz - anchor[2]) * k;
		float dx = head.px - anchor[0];
		float dy = head.py + DESK_LIFT_Y - anchor[1];
		float dz = head.pz - anchor[2];
		float dpos = sqrtf(dx * dx + dy * dy + dz * dz);
		float dyaw = fabsf(ov_wrap_pi(ty - cur_yaw));
		float dpitch = fabsf(tp_anchor - cur_pitch);
		bool settled = dpos < 0.004f && dyaw < 0.3f * (float)M_PI / 180.0f &&
		               dpitch < 0.3f * (float)M_PI / 180.0f;
		if (settled || now - glide_t0 > GLIDE_MAX_NS) {
			anchor[0] = head.px;
			anchor[1] = head.py + DESK_LIFT_Y;
			anchor[2] = head.pz;
			cur_yaw = ty;
			cur_pitch = tp_anchor;
			glide = false;
			ov_log("desktop: recentered and fixed at (%.2f %.2f %.2f) yaw %.1f pitch %.1f", (double)anchor[0],
			       (double)anchor[1], (double)anchor[2], (double)(ty * 57.2957795f),
			       (double)(tp_anchor * 57.2957795f));
		}
	}
};

static void
publish_anchor(struct hwrx_shm_ctrl *ctrl, const DesktopRun &d, float tex_aspect)
{
	if (ctrl == NULL) {
		return;
	}
	InterlockedIncrement((volatile LONG *)&ctrl->anchor_seq);
	MemoryBarrier();
	ctrl->anchor_valid = d.have_anchor ? 1u : 0u;
	ctrl->anchor_px = d.anchor[0];
	ctrl->anchor_py = d.anchor[1];
	ctrl->anchor_pz = d.anchor[2];
	ctrl->anchor_yaw = d.cur_yaw;
	ctrl->anchor_pitch = d.cur_pitch;
	ctrl->anchor_glide = d.glide ? 1.0f : 0.0f;
	ctrl->anchor_tex_aspect = tex_aspect;
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&ctrl->anchor_seq);
}

static void
poll_cfg(DesktopRun *d, long long *last_poll_ms)
{
	if (!ov_due(last_poll_ms, 400)) {
		return;
	}
	ov_desktop_cfg next = d->cfg;
	ov_desktop_cfg_load(&next);
	if (!d->have_cfg || memcmp(&next, &d->cfg, sizeof(next)) != 0) {
		d->cfg = next;
		d->have_cfg = true;
		ov_log("desktop: cfg on=%d auto=%d d=%.2f w=%.2f curv=%.0f op=%.2f follow=%d fixed=%d height=%.0f",
		       d->cfg.on, d->cfg.auto_show, (double)d->cfg.distance, (double)d->cfg.width,
		       (double)d->cfg.curvature, (double)d->cfg.opacity, d->cfg.follow, d->cfg.fixed,
		       (double)d->cfg.height_pct);
	}
}

bool
ov_run_desktop(OvXr *x)
{
	DesktopRun *d = new DesktopRun();
	ov_desktop_cfg_defaults(&d->cfg);
	long long init_poll = 0;
	poll_cfg(d, &init_poll);

	/* Texture size = native pixels of the cropped primary desktop, same rule as
	 * the old comp_desktop: the 1600x1000 default / env values only seed the
	 * aspect ratio. */
	uint32_t tex_w = 1600, tex_h = 1000;
	const char *tw = getenv("HUAWEI_DESKTOP_TEX_W");
	const char *th = getenv("HUAWEI_DESKTOP_TEX_H");
	if (tw != NULL && atoi(tw) >= 640) tex_w = (uint32_t)atoi(tw);
	if (th != NULL && atoi(th) >= 400) tex_h = (uint32_t)atoi(th);
	{
		int sw = GetSystemMetrics(SM_CXSCREEN);
		int sh = GetSystemMetrics(SM_CYSCREEN);
		if (sw >= 640 && sh >= 400) {
			int sx, sy, cw, ch;
			crop_rect(tex_w, tex_h, sw, sh, &sx, &sy, &cw, &ch);
			if (cw >= 640 && ch >= 400) {
				tex_w = (uint32_t)cw;
				tex_h = (uint32_t)ch;
			}
		}
	}
	ov_log("desktop: texture %ux%u (screen %dx%d)", tex_w, tex_h, GetSystemMetrics(SM_CXSCREEN),
	       GetSystemMetrics(SM_CYSCREEN));

	int64_t fmt = 0;
	bool is_bgra = true, is_srgb = false;
	if (!ov_xr_pick_format(x, true, false, &fmt, &is_bgra, &is_srgb)) {
		ov_xr_fini(x);
		return false;
	}
	if (!is_srgb) {
		ov_log("desktop: warning: no _SRGB swapchain format advertised, colors may look washed out");
	}
	XrSwapchain sc = XR_NULL_HANDLE;
	std::vector<XrSwapchainImageD3D11KHR> images;
	if (!ov_xr_create_swapchain(x, tex_w, tex_h, fmt, &sc, &images)) {
		ov_xr_fini(x);
		return false;
	}
	const uint32_t img_count = (uint32_t)images.size();
	std::vector<uint64_t> uploaded(img_count, 0);

	std::vector<uint8_t> pixels((size_t)tex_w * tex_h * 4, 0);
	DesktopCapture *cap = new DesktopCapture();
	cap->tex_w = tex_w;
	cap->tex_h = tex_h;
	cap->monitor = -1;
	cap->dup_force = d->cfg.dup_force;

	uint64_t frame_ver = 0;
	/* First fill so the screen is not black while waiting for a desktop change. */
	{
		const bool g0 = cap->gdi_mode;
		(void)g0;
		if (desktop_grab(cap, pixels, d->cfg.opacity, is_bgra)) {
			frame_ver = 1;
		}
	}

	XrCompositionLayerQuad q_layer;
	XrCompositionLayerCylinderKHR c_layer;
	long long last_cfg_poll = 0;
	struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
	const struct hwrx_shm_input_block *inp_blk = hwrx_shm_get_input();
	bool warned_cyl = false;

	ov_xr_run_frames(x, [&](const XrFrameState &fs, std::vector<const XrCompositionLayerBaseHeader *> &layers) {
		(void)fs;
		poll_cfg(d, &last_cfg_poll);
		cap->dup_force = d->cfg.dup_force;

		if (inp_blk != NULL) {
			hwrx_shm_input tmp;
			if (hwrx_shm_input_read(inp_blk, &tmp)) {
				d->last_in = tmp;
				d->have_input = true;
			}
		}
		hwrx_shm_pose head;
		bool head_valid = false;
		if (d->have_input && d->last_in.head_valid) {
			head.px = d->last_in.head.px;
			head.py = d->last_in.head.py;
			head.pz = d->last_in.head.pz;
			head.qx = d->last_in.head.qx;
			head.qy = d->last_in.head.qy;
			head.qz = d->last_in.head.qz;
			head.qw = d->last_in.head.qw;
			head_valid = true;
		} else {
			/* Driver's fallback rest pose: origin + identity. */
			head = {0, 0, 0, 0, 0, 0, 1};
		}

		long long now = ov_now_ns();
		float dt = d->last_ns == 0 ? 0.016f : (float)((double)(now - d->last_ns) / 1e9);
		d->last_ns = now;
		if (dt > 0.1f) {
			dt = 0.1f;
		}

		hwrx_shm_state st;
		memset(&st, 0, sizeof(st));
		bool st_ok = false;
		ctrl = hwrx_shm_get_ctrl();
		if (ctrl != NULL) {
			st_ok = hwrx_shm_state_read(ctrl, &st) != 0;
		}

		d->update_anchor(head, head_valid, dt, now, st.recenter_gen);
		publish_anchor(ctrl, *d, (float)tex_h / (float)tex_w);

		bool calib_on = st_ok && st.calib_active != 0;
		bool app_vis = st_ok && st.main_app_visible != 0;
		bool show = d->cfg.on > 0 && !calib_on && (!d->cfg.auto_show || !app_vis);
		if (!show) {
			return;
		}

		if (desktop_grab(cap, pixels, d->cfg.opacity, is_bgra)) {
			frame_ver++;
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
			/* Must still release; treat as unavailable this frame. */
			XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
			xrReleaseSwapchainImage(sc, &ri);
			return;
		}
		if (idx < img_count && uploaded[idx] != frame_ver) {
			x->ctx->UpdateSubresource(images[idx].texture, 0, NULL, pixels.data(), tex_w * 4, 0);
			uploaded[idx] = frame_ver;
		}
		XrSwapchainImageReleaseInfo ri = {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
		xrReleaseSwapchainImage(sc, &ri);

		ov_layer_geom g;
		ov_desktop_geom(d->anchor, d->cur_yaw, d->cur_pitch, &d->cfg, (float)tex_h / (float)tex_w, &g);
		/* The anchor lives in shm (compositor) coordinates; quad layers are
		 * STAGE-space. Move the placed screen by the measured origin delta. */
		struct OvStageFix fix;
		ov_stage_fix_compute(x, fs.predictedDisplayTime, &head, &fix);
		XrSwapchainSubImage sub;
		sub.swapchain = sc;
		sub.imageRect.offset.x = 0;
		sub.imageRect.offset.y = 0;
		sub.imageRect.extent.width = tex_w;
		sub.imageRect.extent.height = tex_h;
		sub.imageArrayIndex = 0;

		if (!g.cylinder) {
			memset(&q_layer, 0, sizeof(q_layer));
			q_layer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
			q_layer.next = NULL;
			q_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			q_layer.space = x->stage_space;
			q_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
			q_layer.subImage = sub;
			q_layer.pose.orientation = {g.qx, g.qy, g.qz, g.qw};
			q_layer.pose.position = {g.px + fix.dx, g.py + fix.dy, g.pz + fix.dz};
			q_layer.size = {g.size_w, g.size_h};
			layers.push_back((const XrCompositionLayerBaseHeader *)&q_layer);
		} else if (x->enabled_cylinder) {
			memset(&c_layer, 0, sizeof(c_layer));
			c_layer.type = XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR;
			c_layer.next = NULL;
			c_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			c_layer.space = x->stage_space;
			c_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
			c_layer.subImage = sub;
			c_layer.pose.orientation = {g.qx, g.qy, g.qz, g.qw};
			c_layer.pose.position = {g.px + fix.dx, g.py + fix.dy, g.pz + fix.dz};
			c_layer.radius = g.radius;
			c_layer.centralAngle = g.central_angle;
			c_layer.aspectRatio = g.aspect;
			layers.push_back((const XrCompositionLayerBaseHeader *)&c_layer);
		} else if (!warned_cyl) {
			warned_cyl = true;
			ov_log("desktop: curvature=%.0f but cylinder layer extension is unavailable, showing flat", (double)d->cfg.curvature);
			g.cylinder = false;
			ov_desktop_geom(d->anchor, d->cur_yaw, d->cur_pitch, &d->cfg, (float)tex_h / (float)tex_w, &g);
			/* Force flat geometry regardless of curvature. */
			ov_desktop_cfg flat = d->cfg;
			flat.curvature = 0;
			ov_desktop_geom(d->anchor, d->cur_yaw, d->cur_pitch, &flat, (float)tex_h / (float)tex_w, &g);
			memset(&q_layer, 0, sizeof(q_layer));
			q_layer.type = XR_TYPE_COMPOSITION_LAYER_QUAD;
			q_layer.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
			q_layer.space = x->stage_space;
			q_layer.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
			q_layer.subImage = sub;
			q_layer.pose.orientation = {g.qx, g.qy, g.qz, g.qw};
			q_layer.pose.position = {g.px + fix.dx, g.py + fix.dy, g.pz + fix.dz};
			q_layer.size = {g.size_w, g.size_h};
			layers.push_back((const XrCompositionLayerBaseHeader *)&q_layer);
		}
	});

	cap->close();
	xrDestroySwapchain(sc);
	delete cap;
	delete d;
	return true;
}