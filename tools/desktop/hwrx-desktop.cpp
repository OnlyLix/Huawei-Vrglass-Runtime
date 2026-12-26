// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*
 * hwrx-desktop - desktop mode for the Huawei VR Glass, modelled on the vendor
 * desktop mode (HwVRGlassLite / HwVRDesktop): the glasses panel is used as a
 * plain extended monitor, we open one fullscreen window on it, mirror the main
 * monitor into a curved screen floating 1.5 m in front of the wearer, and let
 * the screen follow the head with a dead zone so it does not drag the stomach.
 *
 * Why not inside the runtime: our compositor only creates its surface when a
 * client session starts, so with no application there is nothing to draw with.
 * A standalone window is the only way to have "plug the glasses, see the
 * desktop" without starting SteamVR.
 *
 * Layout per frame: panel 3200x1600 -> two 1600x1600 eye viewports, each drawn
 * with its own eye offset (IPD). Desktop is captured with DXGI output
 * duplication, the same API the vendor tool uses.
 *
 * Config: runtime root\hwrx.desktop.state (written by the control center,
 * reloaded every 0.5 s):
 *
 *   on=1 auto=1 distance=1.5 width=2.0 curvature=20 opacity=1.0 follow=1
 *   deadzone=6 hold=2 tau=1.0 maxspeed=100 pitch=0.6  (vendor defaults)
 *
 * Hotkeys: Ctrl+Alt+Home recenter, Ctrl+Alt+= / - size, Ctrl+Alt+PgUp/PgDn
 * curvature, Ctrl+Alt+] / [ distance, Ctrl+Alt+O opacity, Ctrl+Alt+F follow,
 * Ctrl+Alt+D show/hide the screen, Ctrl+Alt+Q quit.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <timeapi.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>

#include <cmath>
#include <cstdarg>
#include <share.h>
#include <cstdio>
#include <cstdint>
#include <cstring>

#include "../../monado/src/xrt/drivers/huawei/hwrx_shm.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

#define DK_STATE_DEV "D:\\huawei\\monado\\hwrx.desktop.state"

/* Portable: the state file and the log live next to this exe when they can, so
 * a copied build works on another machine. The dev tree path is the fallback. */
static char g_state[MAX_PATH];
static char g_log_path[MAX_PATH];

static void
paths_init(void)
{
	char exe[MAX_PATH] = {0};
	GetModuleFileNameA(NULL, exe, sizeof(exe));
	char *slash = strrchr(exe, '\\');
	if (slash != NULL) {
		slash[1] = '\0';
	}
	snprintf(g_state, sizeof(g_state), "%shwrx.desktop.state", exe);
	if (GetFileAttributesA(g_state) == INVALID_FILE_ATTRIBUTES &&
	    GetFileAttributesA(DK_STATE_DEV) != INVALID_FILE_ATTRIBUTES) {
		snprintf(g_state, sizeof(g_state), "%s", DK_STATE_DEV);
	}
	snprintf(g_log_path, sizeof(g_log_path), "%sdesktop_mode.log", exe);
}

static FILE *g_log;
static void
logf(const char *fmt, ...)
{
	if (g_log == NULL) {
		if (g_log_path[0] == '\0') {
			paths_init();
		}
		g_log = _fsopen(g_log_path, "a", _SH_DENYNO);
		if (g_log == NULL) {
			return;
		}
	}
	va_list ap;
	va_start(ap, fmt);
	vfprintf(g_log, fmt, ap);
	va_end(ap);
	fputc('\n', g_log);
	fflush(g_log);
}

/* ------------------------------------------------------------------ config */

struct cfg
{
	int on = 1;
	int auto_show = 1;
	float distance = 1.5f;
	float width = 2.0f;
	float curvature = 20.0f;
	/* Lens pre-distortion. The panel is rendered through an inverse barrel
	 * curve so the optics cancel it and the desktop reads as a flat, straight
	 * rectangle. 0 = raw panel output (old behaviour). */
	int distort = 1;
	/* How much wider than the eye frustum the intermediate eye image is, i.e.
	 * the supersample margin the distortion pass can pull from. 1.0 is enough
	 * at the vendor curve, kept tunable for experiments. */
	float enlarge = 1.0f;
	/* Intermediate eye image resolution, in panel-half heights. The inverse
	 * barrel magnifies the centre ~1.4x, so 1.0 would resample upward and look
	 * soft; 2.0 is the sweet spot on this panel. */
	float ss = 2.0f;
	float opacity = 1.0f;
	int follow = 1;
	float deadzone = 6.0f;
	float hold = 2.0f;
	float tau = 1.0f;
	float max_speed = 100.0f;
	float pitch_follow = 0.6f;
	float ipd_mm = 64.0f;
	float fov_tan = 1.0f;
	/* The seven knobs the official assistant's 「电脑投屏设置」 page exposes,
	 * same order and same defaults so the two look alike:
	 * brightness 50, distance 50, height 50, curvature 0, render opt on,
	 * view lock off, multi-screen off. */
	float brightness = 50.0f;   /* 0..100, 50 = unchanged */
	float distance_pct = 50.0f; /* 0..100, 50 = 1.5 m */
	float height_pct = 50.0f;   /* 0..100, 50 = eye level */
	int render_opt = 1;         /* copy the desktop on the GPU, no CPU round trip */
	int lock_view = 0;          /* pin the screen to the head */
	/* 自由模式: the screen keeps its place in the world and turns so its centre
	 * always looks back at the wearer. Walk around it - it stays put. */
	int free_mode = 0;
	int multiscreen = 0;        /* stitch every monitor into one wide screen */
	uint64_t recenter_stamp = 0;
	/* Per-eye rotation, clockwise degrees, 90° steps. The panel halves are
	 * mounted rotated in the optics, so each one is compensated on its own:
	 * left 90° counter-clockwise (270) and right 90° clockwise are the values
	 * that are on screen right now, so they are the factory default. */
	int rot_l = 270;
	int rot_r = 90;
	/* Map the desktop's long axis onto exactly one eye width in pixels. */
	int pixel_1to1 = 1;
	uint64_t mtime = 0;
	int64_t last_check = 0;
};

/* Snap an angle to the nearest 90° and normalise it into 0..270, because the
 * panel halves are mounted in 90° steps. */
static int
snap90(float deg)
{
	int q = (int)((deg < 0 ? deg - 45.0f : deg + 45.0f) / 90.0f);
	int d = q * 90;
	d %= 360;
	if (d < 0) {
		d += 360;
	}
	return d;
}

static bool
kv(const char *text, const char *key, float *out)
{
	size_t klen = strlen(key);
	const char *p = text;
	while (*p) {
		const char *eol = p;
		while (*eol && *eol != '\n') {
			eol++;
		}
		if ((size_t)(eol - p) > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
			*out = (float)atof(p + klen + 1);
			return true;
		}
		p = (*eol == '\0') ? eol : eol + 1;
	}
	return false;
}

static void
cfg_reload(cfg &c, bool force)
{
	int64_t now = GetTickCount64();
	if (!force && now - c.last_check < 500) {
		return;
	}
	c.last_check = now;

	WIN32_FILE_ATTRIBUTE_DATA fad;
	if (g_state[0] == '\0') {
		paths_init();
	}
	if (!GetFileAttributesExA(g_state, GetFileExInfoStandard, &fad)) {
		return;
	}
	uint64_t mt = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
	if (!force && mt == c.mtime) {
		return;
	}
	c.mtime = mt;

	char buf[2048];
	DWORD nread = 0;
	size_t n = 0;
	HANDLE h = INVALID_HANDLE_VALUE;
	for (int attempt = 0; attempt < 20; attempt++) {
		h = CreateFileA(g_state, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h != INVALID_HANDLE_VALUE) {
			break;
		}
		DWORD err = GetLastError();
		if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
			return;
		}
		Sleep(2);
	}
	if (h == INVALID_HANDLE_VALUE) {
		return;
	}
	while (n + 1 < sizeof(buf) && ReadFile(h, buf + n, (DWORD)(sizeof(buf) - 1 - n), &nread, NULL) && nread != 0) {
		n += nread;
	}
	CloseHandle(h);
	buf[n] = '\0';

	float v;
	if (kv(buf, "on", &v)) {
		c.on = (int)v;
	}
	if (kv(buf, "auto", &v)) {
		c.auto_show = (int)v;
	}
	if (kv(buf, "distance", &v)) {
		c.distance = v;
	}
	if (kv(buf, "width", &v)) {
		c.width = v;
	}
	if (kv(buf, "curvature", &v)) {
		c.curvature = v;
	}
	if (kv(buf, "distort", &v)) {
		c.distort = (int)v;
	}
	if (kv(buf, "enlarge", &v)) {
		c.enlarge = v;
	}
	if (kv(buf, "ss", &v)) {
		c.ss = v;
	}
	if (kv(buf, "opacity", &v)) {
		c.opacity = v;
	}
	if (kv(buf, "follow", &v)) {
		c.follow = (int)v;
	}
	if (kv(buf, "deadzone", &v)) {
		c.deadzone = v;
	}
	if (kv(buf, "hold", &v)) {
		c.hold = v;
	}
	if (kv(buf, "tau", &v)) {
		c.tau = v;
	}
	if (kv(buf, "maxspeed", &v)) {
		c.max_speed = v;
	}
	if (kv(buf, "pitch", &v)) {
		c.pitch_follow = v;
	}
	if (kv(buf, "ipd", &v)) {
		c.ipd_mm = v;
	}
	if (kv(buf, "fov", &v)) {
		c.fov_tan = v;
	}
	/* New form: rot_left / rot_right in clockwise degrees, snapped to 90°.
	 * Old states only have rotate=0/1/2; that still loads. */
	int old_rotate = -1;
	if (kv(buf, "rot_left", &v)) {
		c.rot_l = snap90(v);
	}
	if (kv(buf, "rot_right", &v)) {
		c.rot_r = snap90(v);
	}
	if (kv(buf, "rotate", &v)) {
		old_rotate = (int)v;
	}
	if (old_rotate == 0) {
		c.rot_l = 0;
		c.rot_r = 0;
	} else if (old_rotate == 2) {
		c.rot_l = 270;
		c.rot_r = 90;
	}
	if (kv(buf, "pixel1to1", &v)) {
		c.pixel_1to1 = (int)v;
	}
	/* The official page's slider values, all 0..100 with 50 in the middle. */
	if (kv(buf, "brightness", &v)) {
		c.brightness = v;
	}
	if (kv(buf, "distance_pct", &v)) {
		c.distance_pct = v;
		/* 50 = 1.5 m, 0 = 0.6 m, 100 = 2.4 m, linear either way. */
		c.distance = 0.6f + c.distance_pct * 0.018f;
	}
	if (kv(buf, "height_pct", &v)) {
		c.height_pct = v;
	}
	if (kv(buf, "render_opt", &v)) {
		c.render_opt = (int)v;
	}
	if (kv(buf, "lock_view", &v)) {
		c.lock_view = (int)v;
	}
	if (kv(buf, "free", &v)) {
		c.free_mode = (int)v;
	}
	if (kv(buf, "multiscreen", &v)) {
		c.multiscreen = (int)v;
	}
	if (kv(buf, "recenter", &v)) {
		c.recenter_stamp = (uint64_t)v;
	}

	if (c.brightness < 0.0f) c.brightness = 0.0f;
	if (c.brightness > 100.0f) c.brightness = 100.0f;
	if (c.distance_pct < 0.0f) c.distance_pct = 0.0f;
	if (c.distance_pct > 100.0f) c.distance_pct = 100.0f;
	if (c.height_pct < 0.0f) c.height_pct = 0.0f;
	if (c.height_pct > 100.0f) c.height_pct = 100.0f;

	if (c.distance < 0.4f) c.distance = 0.4f;
	if (c.distance > 6.0f) c.distance = 6.0f;
	if (c.width < 0.3f) c.width = 0.3f;
	if (c.width > 8.0f) c.width = 8.0f;
	if (c.curvature < 0.0f) c.curvature = 0.0f;
	if (c.curvature > 160.0f) c.curvature = 160.0f;
	if (c.opacity < 0.05f) c.opacity = 0.05f;
	if (c.opacity > 1.0f) c.opacity = 1.0f;
	if (c.tau < 0.05f) c.tau = 0.05f;
	logf("[desktop] cfg rot_l=%d rot_r=%d px1to1=%d bright=%.0f dist=%.2fm h=%.0f curv=%.0f opt=%d lock=%d multi=%d free=%d",
	     c.rot_l, c.rot_r, c.pixel_1to1, (double)c.brightness, (double)c.distance, (double)c.height_pct,
	     (double)c.curvature, c.render_opt, c.lock_view, c.multiscreen, c.free_mode);
}

/* ------------------------------------------------------------------- pose */

struct pose_shm
{
	HANDLE mapping = NULL;
	hwrx_shm_block *blk = nullptr;
};

static bool
pose_open(pose_shm &p)
{
	p.mapping = OpenFileMappingA(FILE_MAP_READ, FALSE, HWRX_SHM_NAME);
	if (p.mapping == NULL) {
		return false;
	}
	p.blk = (hwrx_shm_block *)MapViewOfFile(p.mapping, FILE_MAP_READ, 0, 0, HWRX_SHM_SIZE);
	if (p.blk == nullptr) {
		CloseHandle(p.mapping);
		p.mapping = NULL;
		return false;
	}
	return true;
}

static bool
pose_head(const pose_shm &p, float out_q[4], float out_pos[3], bool *connected)
{
	if (p.blk == nullptr || p.blk->magic != HWRX_SHM_MAGIC) {
		return false;
	}
	if ((p.blk->hmd.flags & HWRX_F_POSE_VALID) == 0) {
		return false;
	}
	// Sanity: the pose can be stale if posehost died.
	uint32_t age = GetTickCount() - p.blk->hmd.tick_ms;
	if (age > 3000) {
		return false;
	}
	memcpy(out_q, p.blk->hmd.quat, sizeof(float) * 4);
	memcpy(out_pos, p.blk->hmd.pos, sizeof(float) * 3);
	*connected = (p.blk->hmd.flags & HWRX_F_CONNECTED) != 0;
	return true;
}

/* ------------------------------------------------------------------- math */

struct q4
{
	float x, y, z, w;
};

static q4
quat_from_yaw_pitch(float yaw, float pitch)
{
	float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
	float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
	q4 q;
	q.w = cy * cp;
	q.x = cy * sp;
	q.y = sy * cp;
	q.z = -sy * sp;
	return q;
}

static q4
quat_mul(const q4 &a, const q4 &b)
{
	q4 r;
	r.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
	r.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
	r.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
	r.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
	return r;
}

static q4
quat_axis_angle(const float axis[3], float angle)
{
	float s = sinf(angle * 0.5f);
	q4 q;
	q.x = axis[0] * s;
	q.y = axis[1] * s;
	q.z = axis[2] * s;
	q.w = cosf(angle * 0.5f);
	return q;
}

static float
wrap_pi(float a)
{
	while (a > 3.14159265358979f) a -= 6.28318530717958f;
	while (a < -3.14159265358979f) a += 6.28318530717958f;
	return a;
}

struct mat4
{
	float m[16];
};

static mat4
mat_identity()
{
	mat4 r = {};
	r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
	return r;
}

static mat4
mat_mul(const mat4 &a, const mat4 &b)
{
	mat4 r;
	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 4; j++) {
			float s = 0.0f;
			for (int k = 0; k < 4; k++) {
				s += a.m[i * 4 + k] * b.m[k * 4 + j];
			}
			r.m[i * 4 + j] = s;
		}
	}
	return r;
}

static void
quat_rot_vec(const float q[4], const float v[3], float out[3])
{
	float x = q[0], y = q[1], z = q[2], w = q[3];
	float tx = 2.0f * (y * v[2] - z * v[1]);
	float ty = 2.0f * (z * v[0] - x * v[2]);
	float tz = 2.0f * (x * v[1] - y * v[0]);
	out[0] = v[0] + w * tx + (y * tz - z * ty);
	out[1] = v[1] + w * ty + (z * tx - x * tz);
	out[2] = v[2] + w * tz + (x * ty - y * tx);
}

// Row-major, D3D style (row vectors): v' = v * M.
static mat4
mat_view_from_quat_pos(const q4 &q, const float pos[3])
{
	// Inverse rotation, then translate by -pos.
	q4 qi = {-q.x, -q.y, -q.z, q.w};
	float x = qi.x, y = qi.y, z = qi.z, w = qi.w;

	mat4 r;
	r.m[0] = 1 - 2 * (y * y + z * z);
	r.m[1] = 2 * (x * y + w * z);
	r.m[2] = 2 * (x * z - w * y);
	r.m[3] = 0;
	r.m[4] = 2 * (x * y - w * z);
	r.m[5] = 1 - 2 * (x * x + z * z);
	r.m[6] = 2 * (y * z + w * x);
	r.m[7] = 0;
	r.m[8] = 2 * (x * z + w * y);
	r.m[9] = 2 * (y * z - w * x);
	r.m[10] = 1 - 2 * (x * x + y * y);
	r.m[11] = 0;

	// Translation in view space = -(pos rotated by qi)
	float tx = -(r.m[0] * pos[0] + r.m[4] * pos[1] + r.m[8] * pos[2]);
	float ty = -(r.m[1] * pos[0] + r.m[5] * pos[1] + r.m[9] * pos[2]);
	float tz = -(r.m[2] * pos[0] + r.m[6] * pos[1] + r.m[10] * pos[2]);
	r.m[12] = tx;
	r.m[13] = ty;
	r.m[14] = tz;
	r.m[15] = 1.0f;
	return r;
}

static mat4
mat_perspective(float tan_x, float tan_y, float zn, float zf){
	mat4 r = {};
	r.m[0] = 1.0f / tan_x;
	r.m[5] = 1.0f / tan_y;
	r.m[10] = zf / (zf - zn);
	r.m[11] = 1.0f;
	r.m[14] = -zn * zf / (zf - zn);
	return r;
}

// Rotation about the view axis, applied in clip space after the projection.
// Square eye viewports, so this is exactly a 2D image rotation.
static mat4
mat_rot_z(float deg)
{
	float a = deg * 3.14159265f / 180.0f;
	float c = cosf(a), s = sinf(a);
	mat4 r = mat_identity();
	r.m[0] = c;
	r.m[1] = s;
	r.m[4] = -s;
	r.m[5] = c;
	return r;
}

/* ----------------------------------------------------------------- capture */

#define CAP_MAX 4

struct cap_output
{
	IDXGIOutputDuplication *dup = nullptr;
	RECT rect = {};
};

struct capture
{
	ID3D11Device *dev = nullptr;
	ID3D11DeviceContext *ctx = nullptr;
	ID3D11Texture2D *staging = nullptr;
	ID3D11Texture2D *tex = nullptr;
	ID3D11ShaderResourceView *srv = nullptr;
	UINT w = 0, h = 0;
	int nsrc = 0;
	cap_output src[CAP_MAX];
	LONG ox = 0, oy = 0; /* atlas origin in virtual desktop coordinates */
	bool gpu = false;     /* 渲染优化: keep the copy on the GPU */
	bool atlas = false;   /* 多屏模式: several monitors stitched into one screen */
};

static bool
capture_open(capture &cap, ID3D11Device *dev, ID3D11DeviceContext *ctx, UINT skip_w, UINT skip_h, bool multi,
             bool gpu)
{
	logf("[desktop] capture: using render device (multi=%d gpu=%d)", (int)multi, (int)gpu);
	cap.dev = dev;
	cap.ctx = ctx;
	cap.gpu = gpu;
	cap.nsrc = 0;
	cap.atlas = false;
	HRESULT hr = S_OK;

	IDXGIDevice *dxgi_dev = nullptr;
	cap.dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgi_dev);
	if (dxgi_dev == nullptr) {
		return false;
	}
	IDXGIAdapter *adapter = nullptr;
	dxgi_dev->GetAdapter(&adapter);
	dxgi_dev->Release();

	IDXGIOutput *outs[CAP_MAX] = {};
	RECT rects[CAP_MAX] = {};
	int n = 0;

	UINT best_area = 0;

	for (UINT a = 0; adapter != nullptr; a++) {
		for (UINT o = 0;; o++) {
			IDXGIOutput *out = nullptr;
			if (adapter->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) {
				break;
			}
			DXGI_OUTPUT_DESC d;
			out->GetDesc(&d);
			UINT w = d.DesktopCoordinates.right - d.DesktopCoordinates.left;
			UINT h = d.DesktopCoordinates.bottom - d.DesktopCoordinates.top;
			bool usable = d.AttachedToDesktop && !(w == skip_w && h == skip_h) && w > 0 && h > 0;
			if (usable && multi && n < CAP_MAX) {
				outs[n] = out;
				rects[n] = d.DesktopCoordinates;
				n++;
				continue;
			}
			if (usable && !multi && w * h > best_area) {
				if (n > 0) {
					outs[0]->Release();
				}
				outs[0] = out;
				rects[0] = d.DesktopCoordinates;
				best_area = w * h;
				n = 1;
				continue;
			}
			out->Release();
		}
		adapter->Release();
		adapter = nullptr;
		break; /* first adapter is enough for the desktop mirror */
	}

	logf("[desktop] capture: %d source monitor(s)", n);
	if (n == 0) {
		logf("[desktop] no source monitor");
		return false;
	}

	LONG minx = rects[0].left, miny = rects[0].top;
	LONG maxx = rects[0].right, maxy = rects[0].bottom;
	for (int i = 0; i < n; i++) {
		if (rects[i].left < minx) minx = rects[i].left;
		if (rects[i].top < miny) miny = rects[i].top;
		if (rects[i].right > maxx) maxx = rects[i].right;
		if (rects[i].bottom > maxy) maxy = rects[i].bottom;
	}
	cap.ox = minx;
	cap.oy = miny;
	cap.w = (UINT)(maxx - minx);
	cap.h = (UINT)(maxy - miny);

	/* The stitched path needs the GPU copy; without it, fall back to the
	 * biggest single monitor so the CPU path stays simple. */
	if (n > 1 && !gpu) {
		logf("[desktop] multiscreen needs render_opt, staying single");
		for (int i = 1; i < n; i++) {
			outs[i]->Release();
			outs[i] = nullptr;
		}
		n = 1;
		cap.w = (UINT)(rects[0].right - rects[0].left);
		cap.h = (UINT)(rects[0].bottom - rects[0].top);
		cap.ox = rects[0].left;
		cap.oy = rects[0].top;
	}

	for (int i = 0; i < n; i++) {
		IDXGIOutput1 *out1 = nullptr;
		outs[i]->QueryInterface(__uuidof(IDXGIOutput1), (void **)&out1);
		if (out1 == nullptr) {
			continue;
		}
		hr = out1->DuplicateOutput(cap.dev, &cap.src[cap.nsrc].dup);
		out1->Release();
		if (FAILED(hr) || cap.src[cap.nsrc].dup == nullptr) {
			logf("[desktop] DuplicateOutput[%d] 0x%08lx", i, (unsigned long)hr);
			continue;
		}
		cap.src[cap.nsrc].rect = rects[i];
		cap.nsrc++;
		outs[i]->Release();
	}
	for (int i = n; i < CAP_MAX; i++) {
		if (outs[i] != nullptr) {
			outs[i]->Release();
		}
	}

	if (cap.nsrc == 0) {
		return false;
	}
	cap.atlas = cap.nsrc > 1;
	logf("[desktop] capturing %ux%u (%d output(s), atlas=%d)", cap.w, cap.h, cap.nsrc, (int)cap.atlas);
	return true;
}

/* A plain GPU texture plus its SRV, used by both the 渲染优化 single path and
 * the multi-screen atlas. No CPU access at all. */
static bool
capture_make_gpu_tex(capture &cap, UINT w, UINT h, DXGI_FORMAT fmt)
{
	if (cap.tex != nullptr && cap.w == w && cap.h == h) {
		return true;
	}
	if (cap.tex) cap.tex->Release();
	if (cap.srv) cap.srv->Release();
	cap.tex = nullptr;
	cap.srv = nullptr;
	cap.w = w;
	cap.h = h;

	D3D11_TEXTURE2D_DESC td = {};
	td.Width = w;
	td.Height = h;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = fmt;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(cap.dev->CreateTexture2D(&td, nullptr, &cap.tex))) {
		logf("[desktop] gpu tex %ux%u failed", w, h);
		return false;
	}
	D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
	sv.Format = fmt;
	sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	sv.Texture2D.MipLevels = 1;
	if (FAILED(cap.dev->CreateShaderResourceView(cap.tex, &sv, &cap.srv))) {
		return false;
	}
	logf("[desktop] gpu texture %ux%u fmt=%d", w, h, (int)fmt);
	return true;
}

// Returns true when a new frame landed in cap.tex.
static bool
capture_frame(capture &cap)
{
	if (cap.nsrc == 0) {
		return false;
	}

	/* 多屏模式: every monitor goes into one wide texture at its virtual desktop
	 * position. Purely GPU, the CPU never sees these pixels. */
	if (cap.atlas) {
		if (!capture_make_gpu_tex(cap, cap.w, cap.h, DXGI_FORMAT_B8G8R8A8_UNORM)) {
			return false;
		}
		bool got = false;
		for (int i = 0; i < cap.nsrc; i++) {
			DXGI_OUTDUPL_FRAME_INFO info;
			IDXGIResource *res = nullptr;
			HRESULT hr = cap.src[i].dup->AcquireNextFrame(0, &info, &res);
			if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
				continue;
			}
			if (FAILED(hr)) {
				logf("[desktop] AcquireNextFrame[%d] 0x%08lx", i, (unsigned long)hr);
				continue;
			}
			ID3D11Texture2D *acquired = nullptr;
			res->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&acquired);
			res->Release();
			if (acquired != nullptr) {
				LONG dx = cap.src[i].rect.left - cap.ox;
				LONG dy = cap.src[i].rect.top - cap.oy;
				D3D11_BOX box = {};
				D3D11_TEXTURE2D_DESC dc;
				acquired->GetDesc(&dc);
				box.left = 0;
				box.top = 0;
				box.front = 0;
				box.right = dc.Width;
				box.bottom = dc.Height;
				box.back = 1;
				cap.ctx->CopySubresourceRegion(cap.tex, 0, (UINT)dx, (UINT)dy, 0, acquired, 0, &box);
				acquired->Release();
				got = true;
			}
			cap.src[i].dup->ReleaseFrame();
		}
		return got;
	}

	DXGI_OUTDUPL_FRAME_INFO info;
	IDXGIResource *res = nullptr;
	HRESULT hr = cap.src[0].dup->AcquireNextFrame(0, &info, &res);
	if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
		return false;
	}
	if (FAILED(hr)) {
		logf("[desktop] AcquireNextFrame 0x%08lx", (unsigned long)hr);
		return false;
	}

	ID3D11Texture2D *acquired = nullptr;
	res->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&acquired);
	res->Release();
	if (acquired == nullptr) {
		cap.src[0].dup->ReleaseFrame();
		return false;
	}

	D3D11_TEXTURE2D_DESC dc;
	acquired->GetDesc(&dc);

	/* 渲染优化: one GPU copy, no staging, no 14 MB per frame through the CPU. */
	if (cap.gpu) {
		bool ok = capture_make_gpu_tex(cap, dc.Width, dc.Height, dc.Format);
		if (ok) {
			cap.ctx->CopyResource(cap.tex, acquired);
		}
		acquired->Release();
		cap.src[0].dup->ReleaseFrame();
		return ok;
	}

	if (cap.staging == nullptr || dc.Width != cap.w || dc.Height != cap.h) {
		if (cap.staging) cap.staging->Release();
		if (cap.tex) cap.tex->Release();
		if (cap.srv) cap.srv->Release();
		cap.staging = nullptr;
		cap.tex = nullptr;
		cap.srv = nullptr;
		cap.w = dc.Width;
		cap.h = dc.Height;

		D3D11_TEXTURE2D_DESC sd = dc;
		sd.Usage = D3D11_USAGE_STAGING;
		sd.BindFlags = 0;
		sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		sd.MiscFlags = 0;
		sd.ArraySize = 1;
		sd.MipLevels = 1;
		if (FAILED(cap.dev->CreateTexture2D(&sd, nullptr, &cap.staging))) {
			acquired->Release();
			cap.src[0].dup->ReleaseFrame();
			return false;
		}

		D3D11_TEXTURE2D_DESC td = dc;
		td.Usage = D3D11_USAGE_DYNAMIC;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		td.MiscFlags = 0;
		td.ArraySize = 1;
		td.MipLevels = 1;
		if (FAILED(cap.dev->CreateTexture2D(&td, nullptr, &cap.tex))) {
			acquired->Release();
			cap.src[0].dup->ReleaseFrame();
			return false;
		}
		D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
		sv.Format = td.Format;
		sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sv.Texture2D.MipLevels = 1;
		if (FAILED(cap.dev->CreateShaderResourceView(cap.tex, &sv, &cap.srv))) {
			acquired->Release();
			cap.src[0].dup->ReleaseFrame();
			return false;
		}
		logf("[desktop] capture texture %ux%u fmt=%d", cap.w, cap.h, (int)td.Format);
	}

	cap.ctx->CopyResource(cap.staging, acquired);
	acquired->Release();
	cap.src[0].dup->ReleaseFrame();

	D3D11_MAPPED_SUBRESOURCE src;
	if (FAILED(cap.ctx->Map(cap.staging, 0, D3D11_MAP_READ, 0, &src))) {
		return false;
	}
	D3D11_MAPPED_SUBRESOURCE dst;
	if (SUCCEEDED(cap.ctx->Map(cap.tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &dst))) {
		const uint8_t *s = (const uint8_t *)src.pData;
		uint8_t *d = (uint8_t *)dst.pData;
		for (UINT y = 0; y < cap.h; y++) {
			memcpy(d + (size_t)y * dst.RowPitch, s + (size_t)y * src.RowPitch, cap.w * 4);
		}
		cap.ctx->Unmap(cap.tex, 0);
	}
	cap.ctx->Unmap(cap.staging, 0);
	return true;
}

/* ------------------------------------------------------------------- d3d11 */

struct eye_cb
{
	float viewproj[16];
	float alpha;
	float bright; /* 亮度调节, 1.0 at slider 50 */
	float pad[2];
};

struct app
{
	HWND hwnd = nullptr;
	HMONITOR panel = nullptr;
	RECT panel_rect = {};

	ID3D11Device *dev = nullptr;
	ID3D11DeviceContext *ctx = nullptr;
	IDXGISwapChain *swap = nullptr;
	ID3D11RenderTargetView *rtv = nullptr;

	ID3D11VertexShader *vs = nullptr;
	ID3D11PixelShader *ps = nullptr;
	ID3D11InputLayout *layout = nullptr;
	ID3D11Buffer *vb = nullptr;
	ID3D11Buffer *ib = nullptr;
	UINT index_count = 0;
	ID3D11Buffer *cb = nullptr;

	/* Lens pre-distortion: render the eye view into eye_tex, then blit it to
	 * the panel through the inverse lens curve. */
	ID3D11Texture2D *eye_tex = nullptr;
	ID3D11RenderTargetView *eye_rtv = nullptr;
	ID3D11ShaderResourceView *eye_srv = nullptr;
	ID3D11VertexShader *vs2 = nullptr;
	ID3D11PixelShader *ps2 = nullptr;
	ID3D11Buffer *dvb = nullptr;
	ID3D11Buffer *dib = nullptr;
	UINT dcount = 0;
	float grid_sig[2] = {-1.0f, -1.0f};
	float eye_ss = 0.0f;
	UINT eye_w = 0, eye_h = 0;

	capture cap;
	pose_shm pose;
	cfg c;

	bool have_anchor = false;
	/* 自由模式: screen centre pinned in the world, rotated to face the wearer. */
	bool free_ok = false;
	float free_p[3] = {0.0f, 0.0f, 0.0f};
	int free_seen = -1;
	float cur_yaw = 0.0f;
	float cur_pitch = 0.0f;
	bool screen_visible = true; /* set from cfg at startup */
	bool paused = false;
	uint64_t last_recenter = 0;
	int64_t last_tick = 0;
	/* diagnostics: frame rate and how old the pose is, once a second */
	uint32_t frame_count = 0;
	int64_t stat_tick = 0;
};

static const char *g_hlsl = R"(
cbuffer EyeCB : register(b0)
{
    row_major float4x4 viewproj;
    float alpha;
    float bright;
    float2 pad;
};

struct VSIn { float3 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

VSOut VSMain(VSIn i)
{
    VSOut o;
    o.pos = mul(float4(i.pos, 1.0f), viewproj);
    o.uv = i.uv;
    return o;
}

Texture2D desktopTex : register(t0);
SamplerState desktopSampler : register(s0);

float4 PSMain(VSOut i) : SV_TARGET
{
    float3 c = desktopTex.Sample(desktopSampler, i.uv).rgb;
    // The panel expects straight values, the blend state applies alpha.
    return float4(c * alpha * bright, alpha);
}
)";

/* Second pass: blit an already rendered eye image onto the panel through the
 * inverse lens curve. Vertex uv already carries the distorted sampling
 * coordinate, so this shader is a straight copy. */
static const char *g_hlsl_blit = R"(
struct VSIn { float3 pos : POSITION; float2 uv : TEXCOORD0; };
struct VSOut { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };

VSOut VSBlit(VSIn i)
{
    VSOut o;
    o.pos = float4(i.pos.xy, 0.0f, 1.0f);
    o.uv = i.uv;
    return o;
}

Texture2D eyeTex : register(t0);
SamplerState eyeSampler : register(s0);

float4 PSBlit(VSOut i) : SV_TARGET
{
    return float4(eyeTex.Sample(eyeSampler, i.uv).rgb, 1.0f);
}
)";

static bool
build_mesh(app &a)
{
	// Cylinder strip around the eye, or a flat quad when curvature is zero.
	// Rebuilt every frame in the simplest possible way: a fixed 64 segment
	// grid, positions recomputed in the vertex buffer on curvature change.
	const int seg = 64;
	const int rows = 2;

	struct vtx
	{
		float p[3];
		float uv[2];
	};
	static vtx verts[(seg + 1) * rows];
	static uint16_t idx[seg * 6];

	for (int r = 0; r < rows; r++) {
		for (int s = 0; s <= seg; s++) {
			float u = (float)s / (float)seg;
			verts[r * (seg + 1) + s].uv[0] = u;
			verts[r * (seg + 1) + s].uv[1] = (float)r;
			verts[r * (seg + 1) + s].p[0] = 0.0f;
			verts[r * (seg + 1) + s].p[1] = 0.0f;
			verts[r * (seg + 1) + s].p[2] = 0.0f;
		}
	}
	for (int s = 0; s < seg; s++) {
		for (int r = 0; r < rows - 1; r++) {
			uint16_t i0 = (uint16_t)(r * (seg + 1) + s);
			uint16_t i1 = (uint16_t)(i0 + 1);
			uint16_t i2 = (uint16_t)(i0 + (seg + 1));
			uint16_t i3 = (uint16_t)(i2 + 1);
			int k = s * 6;
			idx[k + 0] = i0;
			idx[k + 1] = i1;
			idx[k + 2] = i2;
			idx[k + 3] = i1;
			idx[k + 4] = i3;
			idx[k + 5] = i2;
		}
	}
	a.index_count = (UINT)(seg * 6);

	D3D11_BUFFER_DESC bd = {};
	D3D11_SUBRESOURCE_DATA sd = {};
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	bd.ByteWidth = sizeof(verts);
	sd.pSysMem = verts;
	HRESULT hrv = a.dev->CreateBuffer(&bd, &sd, &a.vb);
	logf("[desktop] vb hr=0x%08lx bytes=%d", (unsigned long)hrv, (int)bd.ByteWidth);
	if (FAILED(hrv)) {
		return false;
	}

	bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	bd.Usage = D3D11_USAGE_IMMUTABLE;
	bd.CPUAccessFlags = 0;
	bd.ByteWidth = sizeof(idx);
	sd.pSysMem = idx;
	HRESULT hri = a.dev->CreateBuffer(&bd, &sd, &a.ib);
	logf("[desktop] ib hr=0x%08lx bytes=%d", (unsigned long)hri, (int)bd.ByteWidth);
	if (FAILED(hri)) {
		return false;
	}

	D3D11_BUFFER_DESC cbd = {};
	cbd.Usage = D3D11_USAGE_DYNAMIC;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	cbd.ByteWidth = sizeof(eye_cb);
	HRESULT hrc = a.dev->CreateBuffer(&cbd, nullptr, &a.cb);
	logf("[desktop] cb hr=0x%08lx bytes=%d", (unsigned long)hrc, (int)cbd.ByteWidth);
	return SUCCEEDED(hrc);
}

static void
fill_mesh(app &a, float radius, float theta, float width, float height, float dist, float y_off)
{
	// Rewrite the vertex positions for the current curvature.
	const int seg = 64;
	struct vtx
	{
		float p[3];
		float uv[2];
	};
	static vtx verts[(seg + 1) * 2];

	for (int r = 0; r < 2; r++) {
		for (int s = 0; s <= seg; s++) {
			float u = (float)s / (float)seg;
			vtx &v = verts[r * (seg + 1) + s];
			v.uv[0] = u;
			v.uv[1] = (float)r;
			float y = (r == 0 ? 1.0f : -1.0f) * height * 0.5f + y_off;
			float zoff = (theta > 0.02f) ? (dist - radius) : 0.0f;
			if (theta > 0.02f) {
				float ang = (u - 0.5f) * theta;
				v.p[0] = radius * sinf(ang);
				v.p[1] = y;
				v.p[2] = radius * cosf(ang) + zoff;
			} else {
				v.p[0] = (u - 0.5f) * width;
				v.p[1] = y;
				v.p[2] = dist;
			}
		}
	}

	D3D11_MAPPED_SUBRESOURCE ms;
	if (SUCCEEDED(a.ctx->Map(a.vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
		memcpy(ms.pData, verts, sizeof(verts));
		a.ctx->Unmap(a.vb, 0);
	}
}

/* ------------------------------------------------------------------ lens */

/* Vendor lens curve, the same six radial coefficients the runtime driver uses
 * (huawei_hmd.c hw_dist_c / the assistant's c0..c5). Input is the panel
 * coordinate 0..1 per eye, output is where that pixel must be sampled from in
 * the undistorted eye image. This is the inverse barrel the optics needs, i.e.
 * the same curve that makes the VR view look straight in games. */
static void
lens_sample(float u, float v, float enlarge, float *ou, float *ov)
{
	static const float c[6] = {0.99896f, 0.36990f, -0.48527f, 2.30600f, -3.27699f, 1.60400f};
	const float den = 0.0180864f;
	const float half_ext = 0.0192f;
	float x = u * 2.0f - 1.0f;
	float y = v * 2.0f - 1.0f;
	float rr = sqrtf(x * x + y * y);
	float sc = half_ext / den;
	float r2 = (sc * rr) * (sc * rr);
	if (r2 > 9.0f) {
		r2 = 9.0f; /* keep the r^10 term finite far outside the panel */
	}
	float poly = c[5];
	poly = poly * r2 + c[4];
	poly = poly * r2 + c[3];
	poly = poly * r2 + c[2];
	poly = poly * r2 + c[1];
	poly = poly * r2 + c[0];
	float sum = c[0] + c[1] + c[2] + c[3] + c[4] + c[5]; /* poly(1) */
	float k = poly / sum;
	if (enlarge < 1.0f) {
		enlarge = 1.0f;
	}
	*ou = 0.5f + 0.5f * (x * sc * k) / enlarge;
	*ov = 0.5f + 0.5f * (y * sc * k) / enlarge;
}

#define DIST_SEG 48

static bool
build_dist_grid(app &a)
{
	struct vtx
	{
		float p[3];
		float uv[2];
	};
	static vtx verts[(DIST_SEG + 1) * (DIST_SEG + 1)];
	static uint16_t idx[DIST_SEG * DIST_SEG * 6];

	for (int j = 0; j <= DIST_SEG; j++) {
		float v = (float)j / (float)DIST_SEG;
		for (int i = 0; i <= DIST_SEG; i++) {
			float u = (float)i / (float)DIST_SEG;
			vtx &vx = verts[j * (DIST_SEG + 1) + i];
			vx.p[0] = u * 2.0f - 1.0f;
			vx.p[1] = 1.0f - v * 2.0f;
			vx.p[2] = 0.0f;
			lens_sample(u, v, a.c.enlarge, &vx.uv[0], &vx.uv[1]);
		}
	}
	for (int j = 0; j < DIST_SEG; j++) {
		for (int i = 0; i < DIST_SEG; i++) {
			uint16_t i0 = (uint16_t)(j * (DIST_SEG + 1) + i);
			uint16_t i1 = (uint16_t)(i0 + 1);
			uint16_t i2 = (uint16_t)(i0 + DIST_SEG + 1);
			uint16_t i3 = (uint16_t)(i2 + 1);
			int k = (j * DIST_SEG + i) * 6;
			idx[k + 0] = i0;
			idx[k + 1] = i1;
			idx[k + 2] = i2;
			idx[k + 3] = i1;
			idx[k + 4] = i3;
			idx[k + 5] = i2;
		}
	}

	D3D11_BUFFER_DESC bd = {};
	D3D11_SUBRESOURCE_DATA sd = {};
	bd.Usage = D3D11_USAGE_DYNAMIC;
	bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	bd.ByteWidth = sizeof(verts);
	sd.pSysMem = verts;
	if (FAILED(a.dev->CreateBuffer(&bd, &sd, &a.dvb))) {
		return false;
	}

	bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	bd.Usage = D3D11_USAGE_IMMUTABLE;
	bd.CPUAccessFlags = 0;
	bd.ByteWidth = sizeof(idx);
	sd.pSysMem = idx;
	if (FAILED(a.dev->CreateBuffer(&bd, &sd, &a.dib))) {
		return false;
	}
	a.dcount = (UINT)(DIST_SEG * DIST_SEG * 6);
	a.grid_sig[0] = -1.0f;
	return true;
}

static void
refresh_dist_grid(app &a)
{
	struct vtx
	{
		float p[3];
		float uv[2];
	};
	static vtx verts[(DIST_SEG + 1) * (DIST_SEG + 1)];
	for (int j = 0; j <= DIST_SEG; j++) {
		float v = (float)j / (float)DIST_SEG;
		for (int i = 0; i <= DIST_SEG; i++) {
			float u = (float)i / (float)DIST_SEG;
			vtx &vx = verts[j * (DIST_SEG + 1) + i];
			vx.p[0] = u * 2.0f - 1.0f;
			vx.p[1] = 1.0f - v * 2.0f;
			vx.p[2] = 0.0f;
			lens_sample(u, v, a.c.enlarge, &vx.uv[0], &vx.uv[1]);
		}
	}
	D3D11_MAPPED_SUBRESOURCE ms;
	if (SUCCEEDED(a.ctx->Map(a.dvb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
		memcpy(ms.pData, verts, sizeof(verts));
		a.ctx->Unmap(a.dvb, 0);
	}
	a.grid_sig[0] = a.c.enlarge;
}

/* Recreate the intermediate eye image when the supersample factor changes. */
static bool
ensure_eye_target(app &a)
{
	float ss = a.c.ss;
	if (ss < 1.0f) ss = 1.0f;
	if (ss > 2.5f) ss = 2.5f;
	if (a.eye_tex != nullptr && a.eye_ss == ss) {
		return true;
	}
	if (a.eye_srv != nullptr) {
		a.eye_srv->Release();
		a.eye_srv = nullptr;
	}
	if (a.eye_rtv != nullptr) {
		a.eye_rtv->Release();
		a.eye_rtv = nullptr;
	}
	if (a.eye_tex != nullptr) {
		a.eye_tex->Release();
		a.eye_tex = nullptr;
	}

	float base = (float)(a.panel_rect.bottom - a.panel_rect.top);
	if (base < 1024.0f) {
		base = 1024.0f;
	}
	UINT side = (UINT)(base * ss + 0.5f);
	if (side > 4096u) {
		side = 4096u;
	}

	D3D11_TEXTURE2D_DESC etd = {};
	etd.Width = side;
	etd.Height = side;
	etd.MipLevels = 1;
	etd.ArraySize = 1;
	etd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	etd.SampleDesc.Count = 1;
	etd.Usage = D3D11_USAGE_DEFAULT;
	etd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	HRESULT her = a.dev->CreateTexture2D(&etd, nullptr, &a.eye_tex);
	if (FAILED(her)) {
		logf("[desktop] eye texture %ux%u 0x%08lx", side, side, (unsigned long)her);
		return false;
	}
	a.dev->CreateRenderTargetView(a.eye_tex, nullptr, &a.eye_rtv);
	a.dev->CreateShaderResourceView(a.eye_tex, nullptr, &a.eye_srv);
	a.eye_w = side;
	a.eye_h = side;
	a.eye_ss = ss;
	logf("[desktop] eye image %ux%u ss=%.2f", side, side, (double)ss);
	return true;
}

static bool
d3d_init(app &a)
{	DXGI_SWAP_CHAIN_DESC sd = {};
	sd.BufferCount = 2;
	sd.BufferDesc.Width = a.panel_rect.right - a.panel_rect.left;
	sd.BufferDesc.Height = a.panel_rect.bottom - a.panel_rect.top;
	sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.BufferDesc.RefreshRate.Numerator = 90;
	sd.BufferDesc.RefreshRate.Denominator = 1;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = a.hwnd;
	sd.SampleDesc.Count = 1;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

	UINT flags = 0;
	const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
	D3D_FEATURE_LEVEL got;
	logf("[desktop] create swapchain %dx%d", (int)sd.BufferDesc.Width, (int)sd.BufferDesc.Height);
	HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2,
	                                           D3D11_SDK_VERSION, &sd, &a.swap, &a.dev, &got, &a.ctx);
	if (FAILED(hr)) {
		logf("[desktop] D3D11CreateDeviceAndSwapChain 0x%08lx", (unsigned long)hr);
		return false;
	}

	logf("[desktop] device+swapchain ok");
	ID3D11Texture2D *back = nullptr;
	a.swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back);
	if (back == nullptr) {
		return false;
	}
	a.dev->CreateRenderTargetView(back, nullptr, &a.rtv);
	back->Release();

	logf("[desktop] rtv ok, compiling shaders");
	ID3DBlob *vsb = nullptr, *psb = nullptr, *err = nullptr;
	if (FAILED(D3DCompile(g_hlsl, strlen(g_hlsl), "desktop.hlsl", nullptr, nullptr, "VSMain", "vs_5_0", 0, 0, &vsb,
	                      &err))) {
		logf("[desktop] VS compile failed: %s", err ? (const char *)err->GetBufferPointer() : "?");
		return false;
	}
	if (FAILED(D3DCompile(g_hlsl, strlen(g_hlsl), "desktop.hlsl", nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &psb,
	                      &err))) {
		logf("[desktop] PS compile failed: %s", err ? (const char *)err->GetBufferPointer() : "?");
		return false;
	}
	a.dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &a.vs);
	a.dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &a.ps);

	logf("[desktop] shaders ok");
	D3D11_INPUT_ELEMENT_DESC elems[] = {
	    {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
	    {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
	};
	a.dev->CreateInputLayout(elems, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &a.layout);
	vsb->Release();
	psb->Release();

	logf("[desktop] layout ok, building mesh");
	bool ok = build_mesh(a);
	logf("[desktop] mesh %d", (int)ok);
	if (!ok) {
		return false;
	}

	/* Undistorted eye image. Sized from the panel half height times the
	 * supersample factor: the inverse barrel magnifies the centre, so a 1:1
	 * target would be resampled upwards and look soft. */
	if (!ensure_eye_target(a)) {
		return false;
	}

	ID3DBlob *vs2b = nullptr, *ps2b = nullptr, *err2 = nullptr;
	if (FAILED(D3DCompile(g_hlsl_blit, strlen(g_hlsl_blit), "blit.hlsl", nullptr, nullptr, "VSBlit", "vs_5_0", 0, 0,
	                      &vs2b, &err2))) {
		logf("[desktop] blit VS failed: %s", err2 ? (const char *)err2->GetBufferPointer() : "?");
		return false;
	}
	if (FAILED(D3DCompile(g_hlsl_blit, strlen(g_hlsl_blit), "blit.hlsl", nullptr, nullptr, "PSBlit", "ps_5_0", 0, 0,
	                      &ps2b, &err2))) {
		logf("[desktop] blit PS failed: %s", err2 ? (const char *)err2->GetBufferPointer() : "?");
		return false;
	}
	a.dev->CreateVertexShader(vs2b->GetBufferPointer(), vs2b->GetBufferSize(), nullptr, &a.vs2);
	a.dev->CreatePixelShader(ps2b->GetBufferPointer(), ps2b->GetBufferSize(), nullptr, &a.ps2);
	vs2b->Release();
	ps2b->Release();

	if (!build_dist_grid(a)) {
		logf("[desktop] dist grid failed");
		return false;
	}
	logf("[desktop] distortion pass ready %ux%u", a.eye_w, a.eye_h);
	return true;
}

/* ------------------------------------------------------------------- frame */

static void
update_follow(app &a, const float q[4], float dt)
{
	// yaw/pitch from the head quaternion, roll ignored on purpose.
	float x = q[0], y = q[1], z = q[2], w = q[3];
	float yaw = atan2f(2.0f * (w * y + x * z), 1.0f - 2.0f * (y * y + z * z));
	float s = 2.0f * (w * x - y * z);
	if (s > 1.0f) s = 1.0f;
	if (s < -1.0f) s = -1.0f;
	float pitch = asinf(s) * a.c.pitch_follow;

	if (!a.have_anchor || !a.c.follow) {
		a.cur_yaw = yaw;
		a.cur_pitch = pitch;
		a.have_anchor = true;
		return;
	}

	float dz = a.c.deadzone * 3.14159265f / 180.0f;
	float hold = a.c.hold * 3.14159265f / 180.0f;
	float maxs = a.c.max_speed * 3.14159265f / 180.0f;

	float ey = wrap_pi(yaw - a.cur_yaw);
	float ep = pitch - a.cur_pitch;
	if (fabsf(ey) < hold && fabsf(ep) < hold) return;
	if (fabsf(ey) < dz && fabsf(ep) < dz) return;

	float k = dt / a.c.tau;
	if (k > 1.0f) k = 1.0f;
	float sy = ey * k, sp = ep * k;
	float lim = maxs * dt;
	if (sy > lim) sy = lim;
	if (sy < -lim) sy = -lim;
	if (sp > lim) sp = lim;
	if (sp < -lim) sp = -lim;
	a.cur_yaw = wrap_pi(a.cur_yaw + sy);
	a.cur_pitch += sp;
}

static void
render(app &a, float q[4], const float hpos[3])
{
	bool freemode = (a.c.free_mode != 0);
	/* Cold start: posehost publishes a zero pose until the headset reports.
	 * Anchoring on that would park the screen 1.5 m from the world origin, so
	 * wait for a real position before latching. */
	if (freemode && !a.free_ok &&
	    (fabsf(hpos[0]) + fabsf(hpos[1]) + fabsf(hpos[2])) < 0.05f) {
		freemode = false;
	}
	int64_t now = GetTickCount64();
	float dt = a.last_tick == 0 ? 0.016f : (float)(now - a.last_tick) / 1000.0f;
	a.last_tick = now;
	if (dt > 0.1f) dt = 0.1f;
	a.frame_count++;
	if (a.stat_tick == 0) a.stat_tick = now;
	if (now - a.stat_tick >= 2000) {
		float fps = a.frame_count * 1000.0f / (float)(now - a.stat_tick);
		uint32_t age = a.pose.blk ? (GetTickCount() - a.pose.blk->hmd.tick_ms) : 9999u;
		logf(" [desktop] fps %.1f poseage %ums free=%d", fps, age, a.c.free_mode);
		a.frame_count = 0;
		a.stat_tick = now;
	}

	/* 跟随头部 = 官方行为：屏幕不再参与世界定位，每帧直接画在眼前，
	 * 转头它就一直在正前方；关掉才是世界锁定（转头会看丢屏幕）。 */
	if (freemode) {
		/* Nothing to smooth: the screen turns rigidly to face the wearer. */
		a.cur_yaw = 0.0f;
		a.cur_pitch = 0.0f;
	} else if (a.c.follow) {
		a.cur_yaw = 0.0f;
		a.cur_pitch = 0.0f;
	} else {
		update_follow(a, q, dt);
	}

	ID3D11RenderTargetView *rtv = a.rtv;
	a.ctx->OMSetRenderTargets(1, &rtv, nullptr);

	/* Pure black surround: anything brighter than 0 leaks into the periphery
	 * through the lens and washes out the desktop panel. */
	float clear[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	a.ctx->ClearRenderTargetView(a.rtv, clear);

	if (!a.screen_visible || a.c.on <= 0) {
		HRESULT hpr = a.swap->Present(1, 0);
		static int pr_fail_logged = 0;
		if (FAILED(hpr) && pr_fail_logged < 3) {
			logf("[desktop] present hr=0x%08lx", (unsigned long)hpr);
			pr_fail_logged++;
		}
		return;
	}

	// Screen geometry.
	float theta = a.c.curvature * 3.14159265f / 180.0f;
	float scr_w = a.c.width;
	if (a.c.pixel_1to1) {
		// Long axis exactly spans one eye viewport: 1600 px of panel per 1600 px
		// of desktop, i.e. no resampling. tan(fov/2) of the eye is fov_tan.
		scr_w = 2.0f * a.c.distance * a.c.fov_tan;
	}
	float height = scr_w * (float)(a.cap.h ? a.cap.h : 1080) / (float)(a.cap.w ? a.cap.w : 1920);
	float radius = theta > 0.02f ? (scr_w / theta) : a.c.distance;
	/* 屏幕高度: slider 50 = eye level, full travel is +-0.5 m. */
	float y_off = (a.c.height_pct - 50.0f) / 50.0f * 0.5f;

	/* 自由模式: the screen centre is anchored in the world once, then stays
	 * put. Every frame it is turned so that its centre looks straight back at
	 * the wearer - walk around it, it tracks you like a billboard. */
	mat4 model = {};
	model.m[0] = model.m[5] = model.m[10] = model.m[15] = 1.0f;
	bool use_model = false;
	if (freemode) {
		if (a.free_seen != a.c.free_mode) {
			a.free_seen = a.c.free_mode;
			a.free_ok = false;
		}
		if (!a.free_ok) {
			float fwd[3] = {0.0f, 0.0f, 1.0f};
			quat_rot_vec(q, fwd, fwd);

			a.free_p[0] = hpos[0] + fwd[0] * a.c.distance;
			a.free_p[1] = hpos[1] + fwd[1] * a.c.distance + y_off;
			a.free_p[2] = hpos[2] + fwd[2] * a.c.distance;
			a.free_ok = true;
			logf("[desktop] free anchor %.2f %.2f %.2f head %.2f %.2f %.2f q %.3f %.3f %.3f %.3f", a.free_p[0], a.free_p[1], a.free_p[2], hpos[0], hpos[1], hpos[2], q[0], q[1], q[2], q[3]);
		}
		/* Screen normal runs from the centre back to the wearer; world up fixes
		 * the right vector so the horizon stays level. */
		float d[3] = {a.free_p[0] - hpos[0], a.free_p[1] - hpos[1], a.free_p[2] - hpos[2]};
		float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (len < 0.05f) {
			quat_rot_vec(q, d, d);
			len = 1.0f;
		}
		float zp[3] = {d[0] / len, d[1] / len, d[2] / len};
		float xp[3] = {zp[2], 0.0f, -zp[0]};
		float xl = sqrtf(xp[0] * xp[0] + xp[2] * xp[2]);
		if (xl < 1e-4f) {
			xp[0] = 1.0f;
			xp[1] = 0.0f;
			xp[2] = 0.0f;
			xl = 1.0f;
		}
		xp[0] /= xl;
		xp[1] /= xl;
		xp[2] /= xl;
		float yp[3] = {zp[1] * xp[2] - zp[2] * xp[1], zp[2] * xp[0] - zp[0] * xp[2],
			zp[0] * xp[1] - zp[1] * xp[0]};
		model.m[0] = xp[0]; model.m[1] = xp[1]; model.m[2] = xp[2]; model.m[3] = 0.0f;
		model.m[4] = yp[0]; model.m[5] = yp[1]; model.m[6] = yp[2]; model.m[7] = 0.0f;
		model.m[8] = zp[0]; model.m[9] = zp[1]; model.m[10] = zp[2]; model.m[11] = 0.0f;
		model.m[12] = a.free_p[0]; model.m[13] = a.free_p[1]; model.m[14] = a.free_p[2];
		model.m[15] = 1.0f;		use_model = true;
		/* Flat is a degenerate arc: keep the arc path with a vanishing angle so
		 * the mesh is planar to a few microns, and stays in the same vertex
		 * convention as the curved case. */
		float th = theta > 0.02f ? theta : 0.004f;
		float rad = scr_w / th;
		fill_mesh(a, rad, th, scr_w, height, 0.0f, 0.0f);
	} else {
		fill_mesh(a, radius, theta, scr_w, height, a.c.distance, y_off);
	}

	float srgb_alpha = a.c.opacity;

	D3D11_VIEWPORT vp[2];
	UINT panel_w = a.panel_rect.right - a.panel_rect.left;
	UINT panel_h = a.panel_rect.bottom - a.panel_rect.top;
	for (int e = 0; e < 2; e++) {
		vp[e].TopLeftX = (float)(e * (panel_w / 2));
		vp[e].TopLeftY = 0.0f;
		vp[e].Width = (float)(panel_w / 2);
		vp[e].Height = (float)panel_h;
		vp[e].MinDepth = 0.0f;
		vp[e].MaxDepth = 1.0f;
	}

	q4 cam = quat_from_yaw_pitch(a.cur_yaw, a.cur_pitch);
	float ipd = a.c.ipd_mm / 1000.0f;
	/* 视角锁定: the screen is pinned to the head, so the camera has no rotation
	 * and the eyes sit on the same optical axis. */
	if (freemode) {
		/* The world is fixed, so the camera must follow the head exactly. */
		cam.x = q[0];
		cam.y = q[1];
		cam.z = q[2];
		cam.w = q[3];
	} else if (a.c.lock_view) {
		cam.x = 0.0f;
		cam.y = 0.0f;
		cam.z = 0.0f;
		cam.w = 1.0f;
		ipd = 0.0f;
	}
	const float axis_x[3] = {1.0f, 0.0f, 0.0f};

	a.ctx->IASetInputLayout(a.layout);
	a.ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	UINT stride = sizeof(float) * 5, offset = 0;
	a.ctx->IASetVertexBuffers(0, 1, &a.vb, &stride, &offset);
	a.ctx->IASetIndexBuffer(a.ib, DXGI_FORMAT_R16_UINT, 0);
	a.ctx->VSSetShader(a.vs, nullptr, 0);
	a.ctx->PSSetShader(a.ps, nullptr, 0);
	a.ctx->PSSetShaderResources(0, 1, &a.cap.srv);

	D3D11_SAMPLER_DESC samp = {};
	samp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	samp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	samp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	samp.MaxLOD = D3D11_FLOAT32_MAX;
	ID3D11SamplerState *ss = nullptr;
	a.dev->CreateSamplerState(&samp, &ss);
	a.ctx->PSSetSamplers(0, 1, &ss);

	D3D11_BLEND_DESC bd = {};
	bd.RenderTarget[0].BlendEnable = TRUE;
	bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
	bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
	bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	ID3D11BlendState *bs = nullptr;
	a.dev->CreateBlendState(&bd, &bs);
	float bf[4] = {1, 1, 1, 1};
	a.ctx->OMSetBlendState(bs, bf, 0xffffffff);

	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	ID3D11RasterizerState *rs = nullptr;
	a.dev->CreateRasterizerState(&rd, &rs);
	if (rs) a.ctx->RSSetState(rs);

	// Per eye: view from the eye position, same screen in the world.
	bool dist = (a.c.distort != 0) && (a.eye_rtv != nullptr) && (a.dvb != nullptr);
	if (dist && a.eye_ss != a.c.ss) {
		if (!ensure_eye_target(a)) {
			dist = false;
		}
	}
	float aspect = dist ? 1.0f : (float)(panel_w / 2) / (float)panel_h;
	/* The distortion pass samples further out than one eye frustum at the
	 * panel edges (the vendor curve needs ~1.5x at the corners), so the eye
	 * image is rendered with a matching margin. */
	float enlarge = dist ? (a.c.enlarge > 1.0f ? a.c.enlarge : 1.0f) : 1.0f;
	float tan_x = a.c.fov_tan * enlarge;
	float tan_y = a.c.fov_tan / aspect * enlarge;
	mat4 proj = mat_perspective(tan_x, tan_y, 0.05f, 50.0f);

	D3D11_VIEWPORT evp = {0.0f, 0.0f, (float)a.eye_w, (float)a.eye_h, 0.0f, 1.0f};

	for (int e = 0; e < 2; e++) {
		float sign = (e == 0) ? -1.0f : 1.0f; // left eye is on -X
		q4 off = quat_axis_angle(axis_x, 0.0f); // keep compiler quiet
		(void)off;
		float local[3] = {sign * ipd * 0.5f, 0.0f, 0.0f};
		// Rotate the eye offset into world space by the camera rotation.
		q4 qc = cam;
		float ix = 2 * (qc.x * qc.x + qc.w * qc.w) - 1;
		(void)ix;
		float rx = 1 - 2 * (qc.y * qc.y + qc.z * qc.z);
		float ry = 2 * (qc.x * qc.y + qc.w * qc.z);
		float rz = 2 * (qc.x * qc.z - qc.w * qc.y);
		float pos[3] = {rx * local[0], ry * local[0], rz * local[0]};
		if (freemode) {
			pos[0] += hpos[0];
			pos[1] += hpos[1];
			pos[2] += hpos[2];
		}

		mat4 view = mat_view_from_quat_pos(cam, pos);
		mat4 vpm = use_model ? mat_mul(mat_mul(model, view), proj)
				     : mat_mul(view, proj);


		/* Per-eye compensation, clockwise degrees normalised to 0..270, with a
		 * negative argument to mat_rot_z being clockwise in image space. */
		int cw = (e == 0) ? a.c.rot_l : a.c.rot_r;
		if (cw != 0) {
			vpm = mat_mul(vpm, mat_rot_z(-(float)cw));
		}

		eye_cb cb = {};
		memcpy(cb.viewproj, vpm.m, sizeof(cb.viewproj));
		cb.alpha = srgb_alpha;
		cb.bright = a.c.brightness / 50.0f;
		D3D11_MAPPED_SUBRESOURCE ms;
		if (SUCCEEDED(a.ctx->Map(a.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
			memcpy(ms.pData, &cb, sizeof(cb));
			a.ctx->Unmap(a.cb, 0);
		}
		a.ctx->VSSetConstantBuffers(0, 1, &a.cb);
		a.ctx->PSSetConstantBuffers(0, 1, &a.cb);

		if (!dist) {
			a.ctx->RSSetViewports(1, &vp[e]);
			a.ctx->DrawIndexed(a.index_count, 0, 0);
			continue;
		}

		/* Pass 1: the eye image, straight, into the intermediate texture. The
		 * per-eye 90° panel rotation is baked in here - the lens curve is
		 * radial, so rotating before it is the same as rotating after. */
		ID3D11RenderTargetView *ertv = a.eye_rtv;
		a.ctx->OMSetRenderTargets(1, &ertv, nullptr);
		a.ctx->ClearRenderTargetView(a.eye_rtv, clear);
		a.ctx->RSSetViewports(1, &evp);
		a.ctx->DrawIndexed(a.index_count, 0, 0);

		/* Pass 2: pre-distort it onto the panel half. */
		if (a.grid_sig[0] != a.c.enlarge) {
			refresh_dist_grid(a);
		}
		ID3D11ShaderResourceView *null_srv = nullptr;
		a.ctx->OMSetRenderTargets(1, &rtv, nullptr);
		a.ctx->PSSetShaderResources(0, 1, &null_srv);
		a.ctx->RSSetViewports(1, &vp[e]);
		a.ctx->IASetVertexBuffers(0, 1, &a.dvb, &stride, &offset);
		a.ctx->IASetIndexBuffer(a.dib, DXGI_FORMAT_R16_UINT, 0);
		a.ctx->VSSetShader(a.vs2, nullptr, 0);
		a.ctx->PSSetShader(a.ps2, nullptr, 0);
		a.ctx->PSSetShaderResources(0, 1, &a.eye_srv);
		a.ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
		a.ctx->DrawIndexed(a.dcount, 0, 0);

		/* Back to the scene state for the next eye. */
		a.ctx->IASetVertexBuffers(0, 1, &a.vb, &stride, &offset);
		a.ctx->IASetIndexBuffer(a.ib, DXGI_FORMAT_R16_UINT, 0);
		a.ctx->VSSetShader(a.vs, nullptr, 0);
		a.ctx->PSSetShader(a.ps, nullptr, 0);
		a.ctx->PSSetShaderResources(0, 1, &a.cap.srv);
		a.ctx->OMSetBlendState(bs, bf, 0xffffffff);
	}
	if (dist) {
		ID3D11ShaderResourceView *null_srv2 = nullptr;
		a.ctx->PSSetShaderResources(0, 1, &null_srv2);
	}

	if (ss) ss->Release();
	if (bs) bs->Release();
	if (rs) rs->Release();
	/* Pace to the headset: the panel runs at 90 Hz. Free-running at 160+ just
	 * throws frames away and makes motion look uneven, which reads as stutter. */
	if (!a.paused) {
		static int64_t next_ms = 0;
		int64_t t = (int64_t)GetTickCount64();
		if (next_ms == 0 || next_ms < t - 200) {
			next_ms = t;
		}
		next_ms += 11; /* 90 Hz */
		if (next_ms > t) {
			Sleep((DWORD)(next_ms - t));
		} else {
			next_ms = t;
		}
	}
	HRESULT hpr = a.swap->Present(1, 0);
	static int pr_fail_logged = 0;
	if (FAILED(hpr) && pr_fail_logged < 3) {
		logf("[desktop] present hr=0x%08lx", (unsigned long)hpr);
		pr_fail_logged++;
	}
}

/* --------------------------------------------------------------- VR window */

// True when a window is big enough to be the runtime's output surface. The
// compositor parks the swapchain in a child window more often than not, and its
// client rect can be smaller than the panel, so the outer rect is what decides.
static bool
is_runtime_output(HWND h)
{
	if (!IsWindowVisible(h)) {
		return false;
	}
	RECT r;
	if (!GetWindowRect(h, &r)) {
		return false;
	}
	return (r.right - r.left) >= 1600;
}

static BOOL CALLBACK
enum_child_proc(HWND h, LPARAM lp)
{
	if (is_runtime_output(h)) {
		*(bool *)lp = true;
		return FALSE;
	}
	return TRUE;
}

// True when the runtime owns a visible window, i.e. an application is running
// on the headset and desktop mode must step aside.
static BOOL CALLBACK
enum_proc(HWND h, LPARAM lp)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(h, &pid);
	HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if (ph == nullptr) {
		return TRUE;
	}
	char name[MAX_PATH] = {};
	DWORD sz = sizeof(name);
	QueryFullProcessImageNameA(ph, 0, name, &sz);
	CloseHandle(ph);

	if (strstr(name, "monado-service") == nullptr) {
		return TRUE;
	}
	if (is_runtime_output(h)) {
		*(bool *)lp = true;
		return FALSE;
	}
	EnumChildWindows(h, enum_child_proc, lp);
	if (*(bool *)lp) {
		return FALSE;
	}
	return TRUE;
}

static bool
vr_window_present()
{
	bool found = false;
	EnumWindows(enum_proc, (LPARAM)&found);
	return found;
}

/* -------------------------------------------------------------------- win */

static BOOL CALLBACK
monitor_proc(HMONITOR m, HDC, LPRECT, LPARAM lp)
{
	MONITORINFO mi = {sizeof(mi)};
	GetMonitorInfo(m, &mi);
	int w = mi.rcMonitor.right - mi.rcMonitor.left;
	int h = mi.rcMonitor.bottom - mi.rcMonitor.top;
	if (w == 3200 && h == 1600) {
		*(HMONITOR *)lp = m;
		return FALSE;
	}
	return TRUE;
}

/* Only a deliberate stop may end this program: the runtime pokes this event
 * before it asks the process to close. Anything else that merely sends
 * WM_CLOSE (a stray taskkill, a shell tidy-up) is logged and ignored, because
 * losing this window is exactly what turns the glasses black. */
static HANDLE g_quit_ev;

static LRESULT CALLBACK
wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
	app *a = (app *)GetWindowLongPtr(h, GWLP_USERDATA);

	switch (msg) {
	case WM_ERASEBKGND: return 1;
	case WM_PAINT: {
		PAINTSTRUCT ps;
		BeginPaint(h, &ps);
		EndPaint(h, &ps);
		return 0;
	}
	case WM_HOTKEY: {
		if (a == nullptr) return 0;
		switch ((int)wp) {
		case 1:
			a->have_anchor = false;
			a->free_ok = false;
			logf("[desktop] recenter");
			break;
		case 2: a->c.curvature += 5.0f; if (a->c.curvature > 160.0f) a->c.curvature = 160.0f; break;
		case 3: a->c.curvature -= 5.0f; if (a->c.curvature < 0.0f) a->c.curvature = 0.0f; break;
		case 4: a->c.width *= 1.08f; if (a->c.width > 8.0f) a->c.width = 8.0f; break;
		case 5: a->c.width /= 1.08f; if (a->c.width < 0.3f) a->c.width = 0.3f; break;
		case 6: a->c.distance += 0.15f; if (a->c.distance > 6.0f) a->c.distance = 6.0f; break;
		case 7: a->c.distance -= 0.15f; if (a->c.distance < 0.4f) a->c.distance = 0.4f; break;
		case 8: a->c.opacity += 0.1f; if (a->c.opacity > 1.0f) a->c.opacity = 1.0f; break;
		case 9: a->c.opacity -= 0.1f; if (a->c.opacity < 0.1f) a->c.opacity = 0.1f; break;
		case 10: a->c.follow = a->c.follow ? 0 : 1; break;
		case 11: a->screen_visible = !a->screen_visible; break;
		case 12: a->c.rot_l = (a->c.rot_l + 90) % 360; logf("[desktop] rot_left=%d", a->c.rot_l); break;
		case 14: a->c.rot_r = (a->c.rot_r + 90) % 360; logf("[desktop] rot_right=%d", a->c.rot_r); break;
		case 13: a->c.pixel_1to1 = a->c.pixel_1to1 ? 0 : 1; logf("[desktop] pixel1to1=%d", a->c.pixel_1to1); break;
		case 99:
			PostQuitMessage(0);
			break;
		default: break;
		}
		return 0;
	}
	case WM_CLOSE:
		if (g_quit_ev != NULL && WaitForSingleObject(g_quit_ev, 0) == WAIT_OBJECT_0) {
			logf("[desktop] WM_CLOSE after a stop request, closing");
			break; /* fall through to DefWindowProc: destroy + quit */
		}
		logf("[desktop] WM_CLOSE ignored (no stop request)");
		return 0;
	case WM_DESTROY:
		logf("[desktop] WM_DESTROY received");
		PostQuitMessage(0);
		return 0;
	default: break;
	}
	return DefWindowProc(h, msg, wp, lp);
}

int APIENTRY
wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

	HANDLE once = CreateMutexW(nullptr, TRUE, L"Local\\HuaweiXR_DesktopMode");
	if (once != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
		logf("[desktop] another instance already running, exit");
		return 0;
	}
	logf("=== desktop mode start ===");

	// 1225-opt3 C1 (same treatment as posehost / hwrx-3dof / hwrx-fusion): the
	// 90 Hz pacer below calls Sleep(11), which Windows otherwise rounds up to
	// the 15.6 ms tick (about 64 Hz). Requesting 1 ms lets Sleep(11) land near
	// 11.5 ms so the desktop window keeps pace with the 90 Hz panel.
	// Released by the OS at process exit.
	timeBeginPeriod(1);

	/* Namespaced stop signal. Created here so the handle dies with us; a stale
	 * left-over from an earlier run cannot exist, and it starts unset. */
	g_quit_ev = CreateEventW(nullptr, TRUE, FALSE, L"Local\\HuaweiXR_DesktopQuit");

	app *a = new app();
	cfg_reload(a->c, true);

	for (;;) {
		HMONITOR m = nullptr;
		EnumDisplayMonitors(nullptr, nullptr, monitor_proc, (LPARAM)&m);
		if (m != nullptr) {
			a->panel = m;
			break;
		}
		logf("[desktop] waiting for the glasses panel (3200x1600 as an extended monitor)");
		Sleep(3000);
	}
	MONITORINFO mi = {sizeof(mi)};
	GetMonitorInfo(a->panel, &mi);
	a->panel_rect = mi.rcMonitor;

	WNDCLASSEXW wc = {sizeof(wc)};
	wc.lpfnWndProc = wnd_proc;
	wc.hInstance = inst;
	wc.hCursor = nullptr;
	wc.lpszClassName = L"HwrxDesktopWindow";
	RegisterClassExW(&wc);

	a->hwnd = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"Huawei XR Desktop", WS_POPUP, a->panel_rect.left,
	                          a->panel_rect.top, a->panel_rect.right - a->panel_rect.left,
	                          a->panel_rect.bottom - a->panel_rect.top, nullptr, nullptr, inst, nullptr);
	logf("[desktop] window created %p", (void *)a->hwnd);
	if (a->hwnd == nullptr) {
		return 1;
	}
	SetWindowLongPtr(a->hwnd, GWLP_USERDATA, (LONG_PTR)a);
	ShowWindow(a->hwnd, SW_SHOW);

	logf("[desktop] d3d init start");
	if (!d3d_init(*a)) {
		logf("[desktop] d3d init failed");
		return 1;
	}
	logf("[desktop] d3d init ok");

	UINT pw = a->panel_rect.right - a->panel_rect.left;
	UINT ph = a->panel_rect.bottom - a->panel_rect.top;
	if (!capture_open(a->cap, a->dev, a->ctx, pw, ph, a->c.multiscreen != 0, a->c.render_opt != 0)) {
		logf("[desktop] capture open failed");
		return 1;
	}
	logf("[desktop] capture ok, pose open=%d", (int)pose_open(a->pose));

	RegisterHotKey(a->hwnd, 1, MOD_CONTROL | MOD_ALT, VK_HOME);
	RegisterHotKey(a->hwnd, 2, MOD_CONTROL | MOD_ALT, VK_PRIOR);
	RegisterHotKey(a->hwnd, 3, MOD_CONTROL | MOD_ALT, VK_NEXT);
	RegisterHotKey(a->hwnd, 4, MOD_CONTROL | MOD_ALT, VK_OEM_PLUS);
	RegisterHotKey(a->hwnd, 5, MOD_CONTROL | MOD_ALT, VK_OEM_MINUS);
	RegisterHotKey(a->hwnd, 6, MOD_CONTROL | MOD_ALT, VK_OEM_6);
	RegisterHotKey(a->hwnd, 7, MOD_CONTROL | MOD_ALT, VK_OEM_4);
	RegisterHotKey(a->hwnd, 8, MOD_CONTROL | MOD_ALT, 'O');
	RegisterHotKey(a->hwnd, 9, MOD_CONTROL | MOD_ALT | MOD_SHIFT, 'O');
	RegisterHotKey(a->hwnd, 10, MOD_CONTROL | MOD_ALT, 'F');
	RegisterHotKey(a->hwnd, 11, MOD_CONTROL | MOD_ALT, 'D');
	RegisterHotKey(a->hwnd, 12, MOD_CONTROL | MOD_ALT, 'R');
	RegisterHotKey(a->hwnd, 14, MOD_CONTROL | MOD_ALT, 'T');
	RegisterHotKey(a->hwnd, 13, MOD_CONTROL | MOD_ALT, 'P');
	RegisterHotKey(a->hwnd, 99, MOD_CONTROL | MOD_ALT, 'Q');

	logf("[desktop] panel %dx%d at %d,%d", (int)pw, (int)ph, (int)a->panel_rect.left, (int)a->panel_rect.top);

	/* "auto" is what the control centre calls 连入自动打开: with it off the
	 * window is on the panel but stays blank until Ctrl+Alt+D. */
	a->screen_visible = (a->c.on > 0 && a->c.auto_show > 0);

	float identity[4] = {0, 0, 0, 1};
	float q[4] = {0, 0, 0, 1};
	float hqpos[3] = {0.0f, 0.0f, 0.0f};
	bool connected = false;
	capture_frame(a->cap);

	int64_t last_vr_check = 0;
	int64_t vr_absent_since = 0;
	bool hidden_for_vr = false;
	bool panel_gone_logged = false;

	for (;;) {
		MSG msg;
		while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE)) {
			if (msg.message == WM_QUIT) {
				goto done;
			}
			TranslateMessage(&msg);
			DispatchMessage(&msg);
		}

		cfg_reload(a->c, false);

		/* A stop request can arrive while the window is hidden behind an app. */
		if (g_quit_ev != nullptr && WaitForSingleObject(g_quit_ev, 0) == WAIT_OBJECT_0) {
			logf("[desktop] stop request seen in the loop");
			goto done;
		}

		/* 视角重置: the control centre bumps this stamp; re-anchor to where the
		 * head points right now. */
		if (a->c.recenter_stamp != a->last_recenter) {
			a->last_recenter = a->c.recenter_stamp;
			a->have_anchor = false;
			a->free_ok = false;
			logf("[desktop] recenter requested (stamp=%llu)", (unsigned long long)a->c.recenter_stamp);
		}

		// Step aside while the runtime is drawing an application.
		int64_t now = GetTickCount64();
		if (now - last_vr_check > 1000) {
			last_vr_check = now;
			/* Is the panel still on the desktop? When the compositor takes the
			 * display over the monitor can drop for a beat; say it out loud
			 * instead of guessing from a black screen later. */
			HMONITOR pm = nullptr;
			EnumDisplayMonitors(nullptr, nullptr, monitor_proc, (LPARAM)&pm);
			if (pm == nullptr && !panel_gone_logged) {
				logf("[desktop] panel left the desktop (monitor gone), keeping the window");
				panel_gone_logged = true;
			} else if (pm != nullptr && panel_gone_logged) {
				logf("[desktop] panel is back on the desktop");
				panel_gone_logged = false;
			}
			/* A panel that has left the desktop means the compositor took the
			 * display over directly: there is nothing to mirror onto it, and we
			 * must not come back on top when it reappears. */
			bool vr = (pm == nullptr) || vr_window_present();
			/* The compositor tears its window down and rebuilds it while a
			 * session runs, so one "gone" sample means nothing. Stay out of the
			 * way until it has been absent for a while, otherwise we come back
			 * on top of the game and cover it. */
			if (vr) {
				vr_absent_since = 0;
			} else if (vr_absent_since == 0) {
				vr_absent_since = now;
			}
			if (vr && !hidden_for_vr) {
				ShowWindow(a->hwnd, SW_HIDE);
				hidden_for_vr = true;
				logf("[desktop] runtime window found, hiding");
			} else if (!vr && hidden_for_vr && vr_absent_since != 0 && now - vr_absent_since > 3000) {
				ShowWindow(a->hwnd, SW_SHOW);
				SetWindowPos(a->hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
				hidden_for_vr = false;
				logf("[desktop] runtime window gone for 3 s, showing");
			}
		}
		if (hidden_for_vr) {
			Sleep(150);
			continue;
		}

		capture_frame(a->cap);

		if (pose_head(a->pose, q, hqpos, &connected)) {
			memcpy(identity, q, sizeof(identity));
		}
		(void)connected;

		render(*a, q, hqpos);

		if (!a->c.on) {
			Sleep(50);
		}
	}

done:
	logf("=== desktop mode exit ===");
	return 0;
}
