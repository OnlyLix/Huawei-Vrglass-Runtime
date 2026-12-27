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
#include <algorithm>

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
	char monitor_dev[64] = {0};
	char monitor_id[192] = {0}; /* stable PnP DeviceID of the mirrored monitor */
	RECT src_rect = {0, 0, 0, 0}; /* desktop rect of the monitor being mirrored */
	int src_w = 0, src_h = 0;
	int dup_force = 0; /* 0 auto, 1 force dup, 2 force gdi */
	bool gdi_mode = false;
	bool dup_open_failed = false;
	long long gdi_retry_ms = 0; /* last DXGI retry while in GDI fallback */

	HDC gdi_dc = NULL;
	HBITMAP gdi_bmp = NULL;
	void *gdi_bits = NULL;
	uint32_t gdi_w = 0, gdi_h = 0;

	/* Last pointer position; lets the frame loop refresh through GDI when the
	 * mouse moves but Desktop Duplication has no new desktop image. */
	POINT last_cursor = {0, 0};
	bool have_cursor = false;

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

/* --------------------------------------------------------- cursor overlay */

/* Desktop Duplication and GDI BitBlt both return the desktop without the
 * hardware cursor. Read the current Windows cursor icon, convert its mask /
 * colour bitmap to BGRA, and alpha-composite it into the already converted
 * frame at the cursor's screen hotspot. */

static bool
cursor_bitmap_bgra(HBITMAP hbm, int *out_w, int *out_h, std::vector<uint8_t> &out)
{
	BITMAP bm;
	if (hbm == NULL || GetObjectW(hbm, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
		return false;
	}
	int w = (int)bm.bmWidth;
	int h = (int)bm.bmHeight;
	BITMAPINFO bi;
	memset(&bi, 0, sizeof(bi));
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = w;
	bi.bmiHeader.biHeight = -h; /* top-down */
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	std::vector<uint8_t> tmp((size_t)w * (size_t)h * 4, 0);
	HDC dc = CreateCompatibleDC(NULL);
	if (dc == NULL) {
		return false;
	}
	int got = GetDIBits(dc, hbm, 0, (UINT)h, tmp.data(), &bi, DIB_RGB_COLORS);
	DeleteDC(dc);
	if (got == 0) {
		return false;
	}
	out.swap(tmp);
	*out_w = w;
	*out_h = h;
	return true;
}

static void
overlay_cursor(std::vector<uint8_t> &out,
               uint32_t tex_w,
               uint32_t tex_h,
               bool out_bgra,
               int origin_x,
               int origin_y,
               float opacity)
{
	if (tex_w == 0 || tex_h == 0 || out.size() < (size_t)tex_w * tex_h * 4) {
		return;
	}
	CURSORINFO ci;
	memset(&ci, 0, sizeof(ci));
	ci.cbSize = sizeof(ci);
	if (!GetCursorInfo(&ci) || (ci.flags & CURSOR_SHOWING) == 0 || ci.hCursor == NULL) {
		return;
	}
	ICONINFO ii;
	memset(&ii, 0, sizeof(ii));
	if (!GetIconInfo(ci.hCursor, &ii)) {
		return;
	}
	int hot_x = (int)ii.xHotspot;
	int hot_y = (int)ii.yHotspot;

	std::vector<uint8_t> cpx;
	int cw = 0, ch = 0;
	bool have = false;

	if (ii.hbmColor != NULL) {
		std::vector<uint8_t> col;
		int w = 0, h = 0;
		if (cursor_bitmap_bgra(ii.hbmColor, &w, &h, col)) {
			bool any_alpha = false;
			for (size_t i = 3; i < col.size(); i += 4) {
				if (col[i] != 0) {
					any_alpha = true;
					break;
				}
			}
			if (!any_alpha) {
				/* Legacy cursor colour bitmap without an alpha channel: the
				 * 1-bpp mask marks transparent pixels (bit set = keep screen). */
				std::vector<uint8_t> mask;
				int mw = 0, mh = 0;
				if (ii.hbmMask != NULL && cursor_bitmap_bgra(ii.hbmMask, &mw, &mh, mask) && mw == w && mh == h) {
					for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
						bool transparent = (mask[i * 4 + 0] | mask[i * 4 + 1] | mask[i * 4 + 2]) != 0;
						col[i * 4 + 3] = transparent ? 0 : 255;
					}
				} else {
					for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
						bool any = (col[i * 4 + 0] | col[i * 4 + 1] | col[i * 4 + 2]) != 0;
						col[i * 4 + 3] = any ? 255 : 0;
					}
				}
			}
			cpx.swap(col);
			cw = w;
			ch = h;
			have = true;
		}
	}

	if (!have && ii.hbmMask != NULL) {
		/* Monochrome cursor: hbmMask is two stacked 1-bpp bitmaps (AND + XOR). */
		std::vector<uint8_t> mask;
		int mw = 0, mh = 0;
		if (cursor_bitmap_bgra(ii.hbmMask, &mw, &mh, mask) && mw > 0 && mh >= 2) {
			int w = mw;
			int h = mh / 2;
			cpx.assign((size_t)w * (size_t)h * 4, 0);
			for (int y = 0; y < h; y++) {
				const uint8_t *arow = mask.data() + (size_t)y * (size_t)w * 4;
				const uint8_t *xrow = mask.data() + (size_t)(y + h) * (size_t)w * 4;
				for (int x = 0; x < w; x++) {
					bool and_bit = (arow[x * 4 + 0] | arow[x * 4 + 1] | arow[x * 4 + 2]) != 0;
					bool xor_bit = (xrow[x * 4 + 0] | xrow[x * 4 + 1] | xrow[x * 4 + 2]) != 0;
					uint8_t *d = &cpx[((size_t)y * (size_t)w + (size_t)x) * 4];
					if (and_bit && !xor_bit) {
						d[3] = 0; /* transparent */
					} else if (!and_bit && xor_bit) {
						d[0] = d[1] = d[2] = 255; /* white */
						d[3] = 255;
					} else if (!and_bit && !xor_bit) {
						d[0] = d[1] = d[2] = 0; /* black */
						d[3] = 255;
					} else {
						d[0] = d[1] = d[2] = 128; /* invert: approximate grey */
						d[3] = 255;
					}
				}
			}
			cw = w;
			ch = h;
			have = true;
		}
	}

	if (ii.hbmColor != NULL) {
		DeleteObject(ii.hbmColor);
	}
	if (ii.hbmMask != NULL) {
		DeleteObject(ii.hbmMask);
	}
	if (!have || cw <= 0 || ch <= 0) {
		return;
	}

	int x0 = ci.ptScreenPos.x - hot_x - origin_x;
	int y0 = ci.ptScreenPos.y - hot_y - origin_y;
	float op = opacity;
	if (op < 0.0f) op = 0.0f;
	if (op > 1.0f) op = 1.0f;
	int blue_i = out_bgra ? 0 : 2;
	int red_i = out_bgra ? 2 : 0;

	for (int y = 0; y < ch; y++) {
		int py = y0 + y;
		if (py < 0 || py >= (int)tex_h) {
			continue;
		}
		for (int x = 0; x < cw; x++) {
			int px = x0 + x;
			if (px < 0 || px >= (int)tex_w) {
				continue;
			}
			const uint8_t *s = &cpx[((size_t)y * (size_t)cw + (size_t)x) * 4];
			uint32_t a = s[3];
			if (a == 0) {
				continue;
			}
			uint8_t *d = &out[((size_t)py * (size_t)tex_w + (size_t)px) * 4];
			float af = (float)a / 255.0f;
			float cs = af * op;
			float ds = 1.0f - af;
			d[blue_i] = (uint8_t)((float)s[0] * cs + (float)d[blue_i] * ds + 0.5f);
			d[1] = (uint8_t)((float)s[1] * cs + (float)d[1] * ds + 0.5f);
			d[red_i] = (uint8_t)((float)s[2] * cs + (float)d[red_i] * ds + 0.5f);
		}
	}
}

static void
monitor_pnp_id(const WCHAR *adapter_dev, char out[192])
{
	if (out == NULL) {
		return;
	}
	out[0] = '\0';
	if (adapter_dev == NULL) {
		return;
	}
	WCHAR chosen[128] = {0};
	for (DWORD j = 0;; j++) {
		DISPLAY_DEVICEW mon;
		memset(&mon, 0, sizeof(mon));
		mon.cb = sizeof(mon);
		if (!EnumDisplayDevicesW(adapter_dev, j, &mon, 0)) {
			break;
		}
		if (mon.DeviceID[0] == '\0') {
			continue;
		}
		if ((mon.StateFlags & 0x1) != 0) { /* DISPLAY_DEVICE_ACTIVE */
			wcsncpy_s(chosen, _countof(chosen), mon.DeviceID, _TRUNCATE);
			break;
		}
		if (chosen[0] == '\0') {
			wcsncpy_s(chosen, _countof(chosen), mon.DeviceID, _TRUNCATE);
		}
	}
	if (chosen[0] != '\0') {
		WideCharToMultiByte(CP_UTF8, 0, chosen, -1, out, 192, NULL, NULL);
	}
}

static bool
display_is_huawei_panel(const WCHAR *dev)
{
	if (dev == NULL) {
		return false;
	}
	for (DWORD j = 0;; j++) {
		DISPLAY_DEVICEW mon;
		memset(&mon, 0, sizeof(mon));
		mon.cb = sizeof(mon);
		if (!EnumDisplayDevicesW(dev, j, &mon, 0)) {
			break;
		}
		if (wcsstr(mon.DeviceID, L"HWV0003") != NULL || wcsstr(mon.DeviceID, L"HUAWEIAV03") != NULL) {
			return true;
		}
	}
	return false;
}

struct MonEnumCtx
{
	ov_monitor_info *out;
	int count;
	int max;
};

static int
display_number_of(const char *dev)
{
	if (dev == NULL) {
		return 0;
	}
	const char *p = dev;
	while (*p != '\0' && (*p < '0' || *p > '9')) {
		p++;
	}
	return (*p != '\0') ? atoi(p) : 0;
}

static BOOL CALLBACK
enum_monitors_cb(HMONITOR hm, HDC hdc, LPRECT rc, LPARAM lp)
{
	(void)hdc;
	(void)rc;
	MonEnumCtx *ctx = (MonEnumCtx *)lp;
	MONITORINFOEXW mi;
	memset(&mi, 0, sizeof(mi));
	mi.cbSize = sizeof(mi);
	if (!GetMonitorInfoW(hm, &mi)) {
		return TRUE;
	}
	if (display_is_huawei_panel(mi.szDevice)) {
		return TRUE;
	}
	int w = (int)(mi.rcMonitor.right - mi.rcMonitor.left);
	int h = (int)(mi.rcMonitor.bottom - mi.rcMonitor.top);
	DEVMODEW dm;
	memset(&dm, 0, sizeof(dm));
	dm.dmSize = sizeof(dm);
	if (EnumDisplaySettingsExW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm, 0) && dm.dmPelsWidth > 0 && dm.dmPelsHeight > 0) {
		w = (int)dm.dmPelsWidth;
		h = (int)dm.dmPelsHeight;
	}
	if (w == 3200 && h == 1600) {
		return TRUE;
	}
	if (ctx->count < ctx->max && ctx->out != NULL) {
		ov_monitor_info &m = ctx->out[ctx->count];
		memset(&m, 0, sizeof(m));
		WideCharToMultiByte(CP_UTF8, 0, mi.szDevice, -1, m.device, (int)sizeof(m.device), NULL, NULL);
		monitor_pnp_id(mi.szDevice, m.id);
		m.width = w;
		m.height = h;
		m.left = (int)mi.rcMonitor.left;
		m.top = (int)mi.rcMonitor.top;
		m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) ? 1 : 0;
		m.area = w * h;
	}
	ctx->count++;
	return TRUE;
}

int
ov_monitors_enumerate(ov_monitor_info *out, int max)
{
	MonEnumCtx ctx;
	ctx.out = out;
	ctx.count = 0;
	ctx.max = max;
	if (out != NULL && max > 0) {
		memset(out, 0, sizeof(*out) * (size_t)max);
	}
	EnumDisplayMonitors(NULL, NULL, enum_monitors_cb, (LPARAM)&ctx);
	int n = ctx.count > max ? max : ctx.count;
	if (out != NULL && n > 1) {
		std::sort(out, out + n, [](const ov_monitor_info &a, const ov_monitor_info &b) {
			int na = display_number_of(a.device), nb = display_number_of(b.device);
			if (na > 0 && nb > 0 && na != nb) {
				return na < nb;
			}
			return strcmp(a.device, b.device) < 0;
		});
	}
	return n;
}

int
ov_monitors_default_index(const ov_monitor_info *list, int count)
{
	if (list == NULL || count <= 0) {
		return -1;
	}
	int best_primary = -1, best_large = -1;
	for (int i = 0; i < count; i++) {
		if (list[i].primary && best_primary < 0) {
			best_primary = i;
		}
		if (best_large < 0 || list[i].area > list[best_large].area) {
			best_large = i;
		}
	}
	return best_primary >= 0 ? best_primary : best_large;
}

static bool
monitor_wanted_device(const char *wanted, const char *wanted_id, char out_dev[64], char out_id[192],
                      ov_monitor_info *out_info)
{
	ov_monitor_info list[16];
	int n = ov_monitors_enumerate(list, 16);
	int idx = -1;
	/* Stable PnP id wins over legacy \\.\DISPLAYn: numbering drifts on hotplug. */
	if (wanted_id != NULL && wanted_id[0] != '\0') {
		for (int i = 0; i < n; i++) {
			if (_stricmp(list[i].id, wanted_id) == 0) {
				idx = i;
				break;
			}
		}
	}
	if (idx < 0 && wanted != NULL && wanted[0] != '\0') {
		for (int i = 0; i < n; i++) {
			if (_stricmp(list[i].device, wanted) == 0) {
				idx = i;
				break;
			}
		}
	}
	if (idx < 0) {
		idx = ov_monitors_default_index(list, n);
	}
	if (out_dev != NULL) {
		out_dev[0] = '\0';
	}
	if (out_id != NULL) {
		out_id[0] = '\0';
	}
	if (out_info != NULL) {
		memset(out_info, 0, sizeof(*out_info));
	}
	if (idx < 0 || idx >= n) {
		return false;
	}
	if (out_dev != NULL) {
		snprintf(out_dev, 64, "%s", list[idx].device);
	}
	if (out_id != NULL) {
		snprintf(out_id, 192, "%s", list[idx].id);
	}
	if (out_info != NULL) {
		*out_info = list[idx];
	}
	return true;
}

static bool
capture_bind_monitor(DesktopCapture *c, const ov_desktop_cfg *cfg)
{
	ov_monitor_info m;
	char dev[64] = {0};
	char id[192] = {0};
	if (!monitor_wanted_device(cfg->monitor, cfg->monitor_id, dev, id, &m)) {
		c->monitor_dev[0] = '\0';
		c->monitor_id[0] = '\0';
		c->src_w = c->src_h = 0;
		SetRectEmpty(&c->src_rect);
		ov_log("desktop: no usable non-headset monitor found");
		return false;
	}
	snprintf(c->monitor_dev, sizeof(c->monitor_dev), "%s", dev);
	snprintf(c->monitor_id, sizeof(c->monitor_id), "%s", id);
	c->src_rect.left = m.left;
	c->src_rect.top = m.top;
	c->src_rect.right = m.left + m.width;
	c->src_rect.bottom = m.top + m.height;
	c->src_w = m.width;
	c->src_h = m.height;
	ov_log("desktop: target monitor %s [%s] %dx%d at (%d,%d)%s", c->monitor_dev,
	       c->monitor_id[0] ? c->monitor_id : "-", c->src_w, c->src_h, m.left, m.top,
	       m.primary ? " primary" : "");
	return true;
}

static void
compute_desktop_tex_dims(const DesktopCapture *c, uint32_t base_w, uint32_t base_h, uint32_t *out_w, uint32_t *out_h)
{
	uint32_t w = base_w != 0 ? base_w : 1600;
	uint32_t h = base_h != 0 ? base_h : 1000;
	int sw = c->src_w > 0 ? c->src_w : GetSystemMetrics(SM_CXSCREEN);
	int sh = c->src_h > 0 ? c->src_h : GetSystemMetrics(SM_CYSCREEN);
	/* Default: show the whole selected monitor at its native resolution/aspect.
	 * The old 16:10 centred crop dropped the left/right edges of 16:9 screens.
	 * Explicit HUAWEI_DESKTOP_TEX_W/H debug overrides keep the legacy crop. */
	if (base_w == 0 || base_h == 0) {
		if (sw >= 640 && sh >= 400) {
			w = (uint32_t)sw;
			h = (uint32_t)sh;
		}
	} else if (sw >= 640 && sh >= 400) {
		int sx, sy, cw, ch;
		crop_rect(w, h, sw, sh, &sx, &sy, &cw, &ch);
		if (cw >= 640 && ch >= 400) {
			w = (uint32_t)cw;
			h = (uint32_t)ch;
		}
	}
	*out_w = w;
	*out_h = h;
}

struct DupCand
{
	IDXGIOutput *p = NULL;
	UINT w = 0, h = 0;
	RECT rect = {0, 0, 0, 0};
	WCHAR dev[64] = {0};
	UINT area = 0;
	bool primary = false;
};

static void
cand_release(DupCand *c)
{
	if (c->p != NULL) {
		c->p->Release();
		c->p = NULL;
	}
}

static void
dup_drop(DesktopCapture *c)
{
	if (c->staging) {
		c->staging->Release();
		c->staging = NULL;
	}
	if (c->dup) {
		c->dup->Release();
		c->dup = NULL;
	}
	c->cap_w = c->cap_h = 0;
}

static bool
dup_open(DesktopCapture *c)
{
	if (c->dup != NULL) {
		return true;
	}
	DupCand pick, primary_cand, large_cand;
	HRESULT hr = S_OK;
	if (c->dev == NULL) {
		UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
		hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, NULL, 0, D3D11_SDK_VERSION, &c->dev,
		                       NULL, &c->ctx);
		if (FAILED(hr) || c->dev == NULL) {
			ov_log("desktop: D3D11CreateDevice failed 0x%08lx", (unsigned long)hr);
			return false;
		}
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

	WCHAR want[64] = {0};
	if (c->monitor_dev[0] != '\0') {
		MultiByteToWideChar(CP_UTF8, 0, c->monitor_dev, -1, want, (int)(sizeof(want) / sizeof(want[0])));
	}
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
				bool is_panel = (w == 3200 && h == 1600) || display_is_huawei_panel(desc.DeviceName);
				if (!is_panel) {
					DupCand cur;
					cur.p = op;
					op->AddRef();
					cur.w = w;
					cur.h = h;
					cur.rect = desc.DesktopCoordinates;
					wcscpy_s(cur.dev, _countof(cur.dev), desc.DeviceName);
					cur.area = w * h;
					cur.primary = (desc.DesktopCoordinates.left == 0 && desc.DesktopCoordinates.top == 0);
					if (want[0] != 0 && _wcsicmp(desc.DeviceName, want) == 0 && pick.p == NULL) {
						pick = cur;
						cur.p = NULL; /* ownership moved to pick */
						op->Release();
						op = NULL;
					} else if (cur.p != NULL) {
						if (cur.primary && primary_cand.p == NULL) {
							primary_cand = cur;
							cur.p = NULL;
						} else if (large_cand.p == NULL || cur.area > large_cand.area) {
							cand_release(&large_cand);
							large_cand = cur;
							cur.p = NULL;
						}
					}
					cand_release(&cur);
				}
			}
			if (op != NULL) {
				op->Release();
			}
			if (pick.p != NULL) {
				break;
			}
		}
		ad->Release();
		if (pick.p != NULL) {
			break;
		}
	}
	if (pick.p == NULL) {
		if (primary_cand.p != NULL) {
			pick = primary_cand;
			primary_cand.p = NULL;
		} else if (large_cand.p != NULL) {
			pick = large_cand;
			large_cand.p = NULL;
			ov_log("desktop: requested monitor %s not found, using largest non-primary output", c->monitor_dev);
		}
	}
	cand_release(&primary_cand);
	cand_release(&large_cand);
	if (pick.p == NULL) {
		ov_log("desktop: no usable output to mirror");
		goto out;
	}
	/* The picked DXGI output is authoritative for coordinates and size. */
	WideCharToMultiByte(CP_UTF8, 0, pick.dev, -1, c->monitor_dev, (int)sizeof(c->monitor_dev), NULL, NULL);
	c->src_rect = pick.rect;
	c->src_w = (int)pick.w;
	c->src_h = (int)pick.h;
	hr = ((IDXGIOutput1 *)pick.p)->DuplicateOutput((IUnknown *)c->dev, &c->dup);
	pick.p->Release();
	if (FAILED(hr) || c->dup == NULL) {
		ov_log("desktop: DuplicateOutput failed 0x%08lx", (unsigned long)hr);
		goto out;
	}
	ov_log("desktop: duplication capturing %s %ux%u", c->monitor_dev, c->src_w, c->src_h);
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
	int sw = c->src_w > 0 ? c->src_w : GetSystemMetrics(SM_CXSCREEN);
	int sh = c->src_h > 0 ? c->src_h : GetSystemMetrics(SM_CYSCREEN);
	if (sw <= 0 || sh <= 0) {
		return false;
	}
	int sx, sy, cw, ch;
	crop_rect(c->tex_w, c->tex_h, sw, sh, &sx, &sy, &cw, &ch);
	if (cw != (int)c->tex_w || ch != (int)c->tex_h) {
		return false;
	}
	int src_x = c->src_rect.left + sx;
	int src_y = c->src_rect.top + sy;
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
		ok = BitBlt(c->gdi_dc, 0, 0, cw, ch, screen, src_x, src_y, SRCCOPY);
		ReleaseDC(NULL, screen);
	}
	if (!ok) {
		return false;
	}
	const uint8_t *src = (const uint8_t *)c->gdi_bits;
	for (uint32_t y = 0; y < c->tex_h; y++) {
		convert_row(src + (size_t)y * c->tex_w * 4, out.data() + (size_t)y * c->tex_w * 4, c->tex_w, opacity, out_bgra);
	}
	overlay_cursor(out, c->tex_w, c->tex_h, out_bgra, src_x, src_y, opacity);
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
		/* GDI fallback is only a safety net: retry DXGI Desktop Duplication every
		 * 3 seconds so a transient topology change / black-frame fallback does
		 * not stay stuck in slow GDI mode forever. */
		if (c->dup_force == 2) {
			return grab_gdi(c, out, opacity, out_bgra);
		}
		long long now_ms = (long long)GetTickCount64();
		if (c->gdi_retry_ms == 0) {
			c->gdi_retry_ms = now_ms;
		}
		if (now_ms - c->gdi_retry_ms < 3000) {
			return grab_gdi(c, out, opacity, out_bgra);
		}
		c->gdi_retry_ms = now_ms;
		ov_log("desktop: retrying DXGI duplication on %s", c->monitor_dev);
		dup_drop(c);
		c->dup_open_failed = false;
		c->gdi_mode = false;
		c->black_streak = 0;
		if (!dup_open(c)) {
			c->dup_open_failed = true;
			c->gdi_mode = true;
			ov_log("desktop: duplication retry failed, staying on GDI capture");
			return grab_gdi(c, out, opacity, out_bgra);
		}
	}
	if (c->dup == NULL) {
		if (c->dup_open_failed || !dup_open(c)) {
			c->dup_open_failed = true;
			c->gdi_retry_ms = (long long)GetTickCount64();
			ov_log("desktop: duplication unavailable, falling back to GDI capture");
			c->gdi_mode = true;
			return grab_gdi(c, out, opacity, out_bgra);
		}
	}

	DXGI_OUTDUPL_FRAME_INFO info;
	IDXGIResource *res = NULL;
	HRESULT hr = c->dup->AcquireNextFrame(0, &info, &res);
	if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
		POINT cp;
		if (GetCursorPos(&cp) && (!c->have_cursor || cp.x != c->last_cursor.x || cp.y != c->last_cursor.y)) {
			c->last_cursor = cp;
			c->have_cursor = true;
			/* Pointer-only change: grab the current desktop through GDI and
			 * composite the new cursor position rather than leaving it stale. */
			return grab_gdi(c, out, opacity, out_bgra);
		}
		return false;
	}
	if (FAILED(hr)) {
		ov_log("desktop: AcquireNextFrame 0x%08lx, reopening", (unsigned long)hr);
		dup_drop(c);
		return false;
	}
	ID3D11Texture2D *tex = NULL;
	if (res != NULL) {
		res->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&tex);
		res->Release();
	}
	if (tex == NULL) {
		c->dup->ReleaseFrame();
		/* Pointer-only frame or no image: GDI still gives us a fresh cursor. */
		return grab_gdi(c, out, opacity, out_bgra);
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
	bool black = frame_is_black(out.data(), c->tex_w, c->tex_h);
	c->black_streak = black ? c->black_streak + 1 : 0;
	if (c->black_streak >= 10) {
		ov_log("desktop: duplication frames are black, switching to GDI capture");
		c->gdi_mode = true;
		c->black_streak = 0;
		c->gdi_retry_ms = (long long)GetTickCount64();
	}
	overlay_cursor(out, c->tex_w, c->tex_h, out_bgra, c->src_rect.left + cx, c->src_rect.top + cy, opacity);
	POINT cp;
	if (GetCursorPos(&cp)) {
		c->last_cursor = cp;
		c->have_cursor = true;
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

	/* Spatial-fixed + follow_center: the desktop centre stays in the room while
	 * the screen turns to face the headset (billboard, no roll). */
	bool center_ok = false;
	float center[3] = {0, 0, 0};
	bool eff_billboard = false;
	float eff_yaw = 0;
	float eff_pitch = 0;
	float eff_anchor[3] = {0, 0, 0};

	void
	reset_anchor_state(void)
	{
		have_anchor = false;
		glide = false;
		center_ok = false;
		eff_billboard = false;
	}

	/* 观影模式 (放在眼前): a plain head-locked 2D screen at cfg.distance,
	 * adjustable in distance, size (cfg.width) and curvature.  It always
	 * follows both head yaw and pitch; there is no separate view-lock switch. */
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
		float tp = ov_pitch_of(head.qx, head.qy, head.qz, head.qw);
		if (!cfg.fixed) {
			anchor[0] = head.px;
			anchor[1] = head.py + DESK_LIFT_Y;
			anchor[2] = head.pz;
			cur_yaw = ty;
			cur_pitch = tp;
			have_anchor = true;
			glide = false;
			return;
		}
		/* Fixed desktop: stay level straight ahead at eye height (pitch 0).
		 * Recenter only re-pins the yaw; the head's pitch at that moment must
		 * not tilt the screen up/down out of view ("screen in front of eyes"). */
		float tp_anchor = 0.0f;
		if (!gen_valid) {
			gen_valid = true;
			gen_seen = gen;
		} else if (gen != gen_seen) {
			gen_seen = gen;
			glide = true;
			glide_t0 = now;
			center_ok = false;
			ov_log("desktop: recenter -> desktop back to level front");
		}
		if (!have_anchor) {
			anchor[0] = head.px;
			anchor[1] = head.py + DESK_LIFT_Y;
			anchor[2] = head.pz;
			cur_yaw = ty;
			cur_pitch = tp_anchor;
			have_anchor = true;
			center_ok = false;
			glide = false;
			ov_log("desktop: anchor fixed at (%.2f %.2f %.2f) yaw %.1f pitch %.1f", (double)anchor[0],
			       (double)anchor[1], (double)anchor[2], (double)(ty * 57.2957795f),
			       (double)(tp_anchor * 57.2957795f));
			return;
		}
		if (!glide) {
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
			center_ok = false;
			ov_log("desktop: recentered and fixed at (%.2f %.2f %.2f) yaw %.1f pitch %.1f", (double)anchor[0],
			       (double)anchor[1], (double)anchor[2], (double)(ty * 57.2957795f),
			       (double)(tp_anchor * 57.2957795f));
		}
	}

	void
	compute_geometry(const hwrx_shm_pose &head,
	                 bool head_valid,
	                 bool pose_6dof,
	                 float aspect,
	                 ov_layer_geom *g)
	{
		ov_desktop_cfg gc = cfg;
		/* 固定在空间 (including follow-center) is always a flat screen:
		 * curvature is only available in 放在眼前 mode. */
		if (gc.fixed) {
			gc.curvature = 0.0f;
		}
		bool center_mode = gc.fixed && gc.follow_center && pose_6dof && head_valid && have_anchor && !glide;
		eff_billboard = center_mode;
		if (center_mode) {
			if (!center_ok) {
				ov_layer_geom base;
				ov_desktop_geom(anchor, cur_yaw, cur_pitch, &gc, aspect, &base);
				if (!base.cylinder) {
					center[0] = base.px;
					center[1] = base.py;
					center[2] = base.pz;
				} else {
					float fx, fy, fz;
					ov_quat_rotate(base.qx, base.qy, base.qz, base.qw, 0.0f, 0.0f, -1.0f, &fx, &fy, &fz);
					center[0] = base.px + fx * base.radius;
					center[1] = base.py;
					center[2] = base.pz + fz * base.radius;
				}
				center_ok = true;
				ov_log("desktop: follow_center latched at centre (%.2f %.2f %.2f)", (double)center[0],
				       (double)center[1], (double)center[2]);
			}
			/* Screen centre stays at `center`; its facing turns toward the head
			 * position.  Ground-up basis (yaw+pitch, no roll) so walking a circle
			 * around the screen always shows a complete, upright desktop. */
			float dx = center[0] - head.px;
			float dy = center[1] - head.py;
			float dz = center[2] - head.pz;
			float len = sqrtf(dx * dx + dy * dy + dz * dz);
			float hy = sqrtf(dx * dx + dz * dz);
			float yaw_look = cur_yaw;
			float pitch_look = 0.0f;
			if (len > 0.05f) {
				if (hy > 0.01f) {
					yaw_look = atan2f(-dx, -dz);
				}
				pitch_look = asinf(dy / len);
			}
			float theta = gc.curvature * (float)M_PI / 180.0f;
			if (theta < 0.02f) {
				ov_desktop_geom_at_center(center, yaw_look, pitch_look, &gc, aspect, g);
				eff_yaw = yaw_look;
				eff_pitch = pitch_look;
			} else {
				/* Cylinder is always upright: only its yaw turns toward the head. */
				ov_desktop_geom_at_center(center, yaw_look, 0.0f, &gc, aspect, g);
				eff_yaw = yaw_look;
				eff_pitch = 0.0f;
			}
			float fwd[3];
			ov_quat_rotate(g->qx, g->qy, g->qz, g->qw, 0.0f, 0.0f, -1.0f, &fwd[0], &fwd[1], &fwd[2]);
			float y_off = (gc.height_pct - 50.0f) / 50.0f * 0.5f;
			if (!g->cylinder) {
				eff_anchor[0] = center[0] - fwd[0] * gc.distance;
				eff_anchor[1] = center[1] - fwd[1] * gc.distance - y_off;
				eff_anchor[2] = center[2] - fwd[2] * gc.distance;
			} else {
				eff_anchor[0] = g->px;
				eff_anchor[1] = g->py - y_off;
				eff_anchor[2] = g->pz;
			}
			return;
		}
		ov_desktop_geom(anchor, cur_yaw, cur_pitch, &gc, aspect, g);
		eff_anchor[0] = anchor[0];
		eff_anchor[1] = anchor[1];
		eff_anchor[2] = anchor[2];
		eff_yaw = cur_yaw;
		eff_pitch = cur_pitch;
	}

	void
	compute_flat_fallback(float aspect, ov_layer_geom *out)
	{
		ov_desktop_cfg flat = cfg;
		flat.curvature = 0.0f;
		if (flat.fixed) {
			flat.follow_center = 0;
		}
		if (eff_billboard) {
			ov_desktop_geom_at_center(center, eff_yaw, eff_pitch, &flat, aspect, out);
		} else {
			ov_desktop_geom(eff_anchor, eff_yaw, eff_pitch, &flat, aspect, out);
		}
		out->cylinder = false;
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
	ctrl->anchor_px = d.eff_anchor[0];
	ctrl->anchor_py = d.eff_anchor[1];
	ctrl->anchor_pz = d.eff_anchor[2];
	ctrl->anchor_yaw = d.eff_yaw;
	ctrl->anchor_pitch = d.eff_pitch;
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
		bool had_cfg = d->have_cfg;
		bool fixed_changed = had_cfg && next.fixed != d->cfg.fixed;
		bool fc_changed = had_cfg && next.follow_center != d->cfg.follow_center;
		d->cfg = next;
		d->have_cfg = true;
		if (fixed_changed) {
			d->reset_anchor_state();
		} else if (fc_changed) {
			d->center_ok = false;
		}
		ov_log("desktop: cfg on=%d auto=%d d=%.2f w=%.2f curv=%.0f op=%.2f follow=%d fixed=%d follow_center=%d height=%.0f monitor='%s' monitor_id='%s'",
		       d->cfg.on, d->cfg.auto_show, (double)d->cfg.distance, (double)d->cfg.width,
		       (double)(d->cfg.fixed ? 0.0f : d->cfg.curvature), (double)d->cfg.opacity,
		       d->cfg.follow, d->cfg.fixed, d->cfg.follow_center, (double)d->cfg.height_pct, d->cfg.monitor,
		       d->cfg.monitor_id);
	}
}

bool
ov_run_desktop(OvXr *x)
{
	DesktopRun *d = new DesktopRun();
	ov_desktop_cfg_defaults(&d->cfg);
	long long init_poll = 0;
	poll_cfg(d, &init_poll);

	DesktopCapture *cap = new DesktopCapture();
	cap->dup_force = d->cfg.dup_force;
	capture_bind_monitor(cap, &d->cfg);

	/* Texture size = native pixels of the selected monitor (full desktop, no
	 * 16:10 side crop); HUAWEI_DESKTOP_TEX_W/H remains as a debug override. */
	uint32_t base_w = 0, base_h = 0;
	const char *tw = getenv("HUAWEI_DESKTOP_TEX_W");
	const char *th = getenv("HUAWEI_DESKTOP_TEX_H");
	if (tw != NULL && th != NULL && atoi(tw) >= 640 && atoi(th) >= 400) {
		base_w = (uint32_t)atoi(tw);
		base_h = (uint32_t)atoi(th);
	}
	uint32_t tex_w = base_w != 0 ? base_w : 1600;
	uint32_t tex_h = base_h != 0 ? base_h : 1000;
	compute_desktop_tex_dims(cap, base_w, base_h, &tex_w, &tex_h);
	cap->tex_w = tex_w;
	cap->tex_h = tex_h;
	ov_log("desktop: texture %ux%u (monitor %s %dx%d)", tex_w, tex_h, cap->monitor_dev, cap->src_w, cap->src_h);

	int64_t fmt = 0;
	bool is_bgra = true, is_srgb = false;
	if (!ov_xr_pick_format(x, true, false, &fmt, &is_bgra, &is_srgb)) {
		delete cap;
		ov_xr_fini(x);
		return false;
	}
	if (!is_srgb) {
		ov_log("desktop: warning: no _SRGB swapchain format advertised, colors may look washed out");
	}
	XrSwapchain sc = XR_NULL_HANDLE;
	std::vector<XrSwapchainImageD3D11KHR> images;
	if (!ov_xr_create_swapchain(x, tex_w, tex_h, fmt, &sc, &images)) {
		cap->close();
		delete cap;
		ov_xr_fini(x);
		return false;
	}
	uint32_t img_count = (uint32_t)images.size();
	std::vector<uint64_t> uploaded(img_count, 0);
	std::vector<uint8_t> pixels((size_t)tex_w * tex_h * 4, 0);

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
	long long last_monitor_poll = 0;
	struct hwrx_shm_ctrl *ctrl = hwrx_shm_get_ctrl();
	const struct hwrx_shm_input_block *inp_blk = hwrx_shm_get_input();
	bool warned_cyl = false;

	ov_xr_run_frames(x, [&](const XrFrameState &fs, std::vector<const XrCompositionLayerBaseHeader *> &layers) {
		(void)fs;
		poll_cfg(d, &last_cfg_poll);
		cap->dup_force = d->cfg.dup_force;

		/* Screen switch from the in-headset menu or display topology/renumbering
		 * change: the stored stable PnP monitor id is resolved to the current
		 * \\.\DISPLAYn every 500 ms. If the physical monitor is now exposed under
		 * a different display number, rebind capture accordingly. */
		if (ov_due(&last_monitor_poll, 500)) {
			char want_dev[64] = {0};
			char want_id[192] = {0};
			if (monitor_wanted_device(d->cfg.monitor, d->cfg.monitor_id, want_dev, want_id, NULL) &&
			    want_dev[0] != '\0' &&
			    (strcmp(want_dev, cap->monitor_dev) != 0 || strcmp(want_id, cap->monitor_id) != 0)) {
				ov_desktop_cfg old_cfg = d->cfg;
				snprintf(old_cfg.monitor, sizeof(old_cfg.monitor), "%s", cap->monitor_dev);
				snprintf(old_cfg.monitor_id, sizeof(old_cfg.monitor_id), "%s", cap->monitor_id);
				ov_log("desktop: switching monitor %s [%s] -> %s [%s]", cap->monitor_dev,
				       cap->monitor_id[0] ? cap->monitor_id : "-", want_dev, want_id[0] ? want_id : "-");
				cap->close();
				cap->cap_w = cap->cap_h = 0;
				cap->gdi_w = cap->gdi_h = 0;
				cap->gdi_mode = false;
				cap->dup_open_failed = false;
				cap->black_streak = 0;
				cap->gdi_retry_ms = 0;
				capture_bind_monitor(cap, &d->cfg);
				uint32_t nw = tex_w, nh = tex_h;
				compute_desktop_tex_dims(cap, base_w, base_h, &nw, &nh);
				bool ok_resize = true;
				if (nw != tex_w || nh != tex_h) {
					XrSwapchain nsc = XR_NULL_HANDLE;
					std::vector<XrSwapchainImageD3D11KHR> nimages;
					if (ov_xr_create_swapchain(x, nw, nh, fmt, &nsc, &nimages)) {
						xrDestroySwapchain(sc);
						sc = nsc;
						images.swap(nimages);
						img_count = (uint32_t)images.size();
						tex_w = nw;
						tex_h = nh;
					} else {
						ok_resize = false;
						ov_log("desktop: switch swapchain recreate failed (%ux%u), keeping previous monitor", nw, nh);
						capture_bind_monitor(cap, &old_cfg);
					}
				}
				if (ok_resize) {
					cap->tex_w = tex_w;
					cap->tex_h = tex_h;
					pixels.assign((size_t)tex_w * tex_h * 4, 0);
					uploaded.assign(img_count, 0);
					frame_ver = 1;
					if (desktop_grab(cap, pixels, d->cfg.opacity, is_bgra)) {
						frame_ver++;
					}
				} else {
					cap->tex_w = tex_w;
					cap->tex_h = tex_h;
					frame_ver++;
				}
			}
		}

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
		ov_layer_geom g;
		bool pose_6dof = st_ok && st.pose_6dof != 0;
		d->compute_geometry(head, head_valid, pose_6dof, (float)tex_h / (float)tex_w, &g);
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
			d->compute_flat_fallback((float)tex_h / (float)tex_w, &g);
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