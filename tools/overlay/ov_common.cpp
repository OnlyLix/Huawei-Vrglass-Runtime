// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
#include "ov_common.h"

#include <share.h>

const char *g_ov_role = "overlay";

static FILE *g_log_file = NULL;
static CRITICAL_SECTION g_log_lock;

static void
log_lock_init(void)
{
	static bool done = false;
	if (!done) {
		done = true;
		InitializeCriticalSection(&g_log_lock);
	}
}

static std::wstring
char_to_wide(const char *s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	if (n <= 0) {
		n = MultiByteToWideChar(CP_ACP, 0, s, -1, NULL, 0);
		if (n <= 0) {
			return std::wstring();
		}
		return std::wstring(); /* handled below */
	}
	std::wstring w(n - 1, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
	return w;
}

std::wstring
ov_module_path(void)
{
	wchar_t buf[2048];
	DWORD n = GetModuleFileNameW(NULL, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
	if (n == 0 || n >= sizeof(buf) / sizeof(buf[0])) {
		return std::wstring();
	}
	return std::wstring(buf, n);
}

void
ov_log_open(const char *role)
{
	log_lock_init();
	g_ov_role = role;
	const char *env = getenv("HWRX_OVERLAY_LOG_DIR");
	std::wstring dir;
	if (env != NULL && env[0] != '\0') {
		int n = MultiByteToWideChar(CP_UTF8, 0, env, -1, NULL, 0);
		if (n > 0) {
			dir.assign((size_t)n, L'\0');
			MultiByteToWideChar(CP_UTF8, 0, env, -1, &dir[0], n);
			dir.resize((size_t)n - 1);
		}
	} else {
		/* Log next to the exe: logs work from the dev tree and portable copies. */
		std::wstring exe = ov_module_path();
		size_t pos = exe.find_last_of(L"\\/");
		dir = (pos == std::wstring::npos) ? L"." : exe.substr(0, pos);
	}
	wchar_t path[2400];
	_snwprintf(path, sizeof(path) / sizeof(path[0]) - 1, L"%ls\\hwrx-overlay-%hs.log", dir.c_str(), role);
	path[sizeof(path) / sizeof(path[0]) - 1] = L'\0';
	/* Plain binary stream: ov_log writes narrow (UTF-8) bytes with fputs; the
	 * "ccs=UTF-8" text mode only accepts wide writes and would abort.
	 * _SH_DENYWR lets diagnostics tools read the log while we are running. */
	g_log_file = _wfsopen(path, L"wb", _SH_DENYWR);
}

void
ov_log(const char *fmt, ...)
{
	log_lock_init();
	static bool first = false;
	SYSTEMTIME st;
	GetLocalTime(&st);
	char buf[1024];
	int n = snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u [%s] ", (unsigned)st.wHour, (unsigned)st.wMinute,
	                 (unsigned)st.wSecond, (unsigned)st.wMilliseconds, g_ov_role);
	if (n < 0) {
		n = 0;
	}
	va_list ap;
	va_start(ap, fmt);
	int m = vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
	va_end(ap);
	if (m < 0) {
		m = 0;
	}
	size_t len = (size_t)n + (size_t)m;
	if (len >= sizeof(buf) - 2) {
		len = sizeof(buf) - 2;
	}
	buf[len++] = '\n';
	buf[len] = '\0';

	EnterCriticalSection(&g_log_lock);
	if (g_log_file != NULL) {
		fputs(buf, g_log_file);
		fflush(g_log_file);
	} else if (!first) {
		first = true;
		fputs(buf, stderr);
	}
	LeaveCriticalSection(&g_log_lock);
	OutputDebugStringA(buf);
}

long long
ov_now_ns(void)
{
	static LARGE_INTEGER freq = {0};
	if (freq.QuadPart == 0) {
		QueryPerformanceFrequency(&freq);
	}
	LARGE_INTEGER c;
	QueryPerformanceCounter(&c);
	return (long long)((double)c.QuadPart * 1e9 / (double)freq.QuadPart);
}

bool
ov_due(long long *last_ms, int ms)
{
	long long now = (long long)(GetTickCount64() & 0x7fffffff);
	if (*last_ms != 0 && now - *last_ms < ms && now >= *last_ms) {
		return false;
	}
	*last_ms = now;
	return true;
}

/* --------------------------------------------------------------- geometry */

float
ov_yaw_of(float qx, float qy, float qz, float qw)
{
	return atan2f(2.0f * (qw * qy + qx * qz), 1.0f - 2.0f * (qx * qx + qy * qy));
}

float
ov_pitch_of(float qx, float qy, float qz, float qw)
{
	float s = 2.0f * (qw * qx - qy * qz);
	if (s > 1.0f) {
		s = 1.0f;
	}
	if (s < -1.0f) {
		s = -1.0f;
	}
	return asinf(s);
}

void
ov_quat_yaw_pitch(float yaw, float pitch, float *qx, float *qy, float *qz, float *qw)
{
	float cy = cosf(yaw * 0.5f), sy = sinf(yaw * 0.5f);
	float cp = cosf(pitch * 0.5f), sp = sinf(pitch * 0.5f);
	*qw = cy * cp;
	*qx = cy * sp;
	*qy = sy * cp;
	*qz = -sy * sp;
}

void
ov_quat_rotate(float qx, float qy, float qz, float qw, float vx, float vy, float vz, float *ox, float *oy, float *oz)
{
	/* v' = v + 2*qw*(q x v) + 2*q x (q x v).  (An earlier version summed
	 * q . (q x v) - identically zero - so the second term vanished and the
	 * "rotation" was v + 2*qw*(q x v): a valid direction only for tiny angles.
	 * At yaw 90 deg that put the HUD and the menu 45 deg off the gaze.) */
	float uvx = qy * vz - qz * vy;
	float uvy = qz * vx - qx * vz;
	float uvz = qx * vy - qy * vx;
	float uuvx = qy * uvz - qz * uvy;
	float uuvy = qz * uvx - qx * uvz;
	float uuvz = qx * uvy - qy * uvx;
	*ox = vx + 2.0f * (qw * uvx + uuvx);
	*oy = vy + 2.0f * (qw * uvy + uuvy);
	*oz = vz + 2.0f * (qw * uvz + uuvz);
}

float
ov_wrap_pi(float a)
{
	while (a > (float)M_PI) {
		a -= 2.0f * (float)M_PI;
	}
	while (a < -(float)M_PI) {
		a += 2.0f * (float)M_PI;
	}
	return a;
}

float
ov_dot3(float ax, float ay, float az, float bx, float by, float bz)
{
	return ax * bx + ay * by + az * bz;
}

void
ov_desktop_cfg_defaults(ov_desktop_cfg *c)
{
	memset(c, 0, sizeof(*c));
	c->on = 0;
	c->auto_show = 1;
	c->distance = 1.5f;
	c->width = 2.0f;
	c->curvature = 40.0f;
	c->opacity = 1.0f;
	c->follow = 1;
	c->fixed = 1;
	c->follow_center = 0;
	c->height_pct = 50.0f;
	c->dup_force = 0;
	c->monitor[0] = '\0';
	c->monitor_id[0] = '\0';
}

/* State file: one "key=value" per line; line based so "tau" never matches "curvature". */
static bool
cfg_kv(const char *text, const char *key, char *out, size_t n)
{
	size_t klen = strlen(key);
	const char *p = text;
	while (*p != '\0') {
		const char *eol = p;
		while (*eol != '\0' && *eol != '\n') {
			eol++;
		}
		if ((size_t)(eol - p) > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
			const char *v = p + klen + 1;
			size_t i = 0;
			while (v + i < eol && v[i] != '\r' && i + 1 < n) {
				out[i] = v[i];
				i++;
			}
			out[i] = '\0';
			return true;
		}
		p = (*eol == '\0') ? eol : eol + 1;
	}
	return false;
}

void
ov_desktop_cfg_load(ov_desktop_cfg *c)
{
	const char *path = getenv("HWRX_STATE_FILE");
	if (path == NULL || path[0] == '\0') {
		path = "D:\\huawei\\monado\\hwrx.desktop.state";
	}
	char buf[2048];
	size_t got = 0;
#ifdef _WIN32
	/* Share DELETE so the runtime's atomic settings rename is never blocked. */
	HANDLE h = INVALID_HANDLE_VALUE;
	for (int attempt = 0; attempt < 20; attempt++) {
		h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
		if (h != INVALID_HANDLE_VALUE) {
			break;
		}
		if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) {
			break;
		}
		Sleep(2);
	}
	if (h == INVALID_HANDLE_VALUE) {
		return;
	}
	DWORD nread = 0;
	while (got + 1 < sizeof(buf) && ReadFile(h, buf + got, (DWORD)(sizeof(buf) - 1 - got), &nread, NULL) &&
	       nread != 0) {
		got += nread;
	}
	CloseHandle(h);
	buf[got] = '\0';
#else
	FILE *f = fopen(path, "rb");
	if (f == NULL) {
		return;
	}
	got = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	buf[got] = '\0';
#endif

	char v[64];
	if (cfg_kv(buf, "on", v, sizeof(v))) c->on = atoi(v);
	if (cfg_kv(buf, "auto", v, sizeof(v))) c->auto_show = atoi(v);
	if (cfg_kv(buf, "distance", v, sizeof(v))) c->distance = (float)atof(v);
	if (cfg_kv(buf, "width", v, sizeof(v))) c->width = (float)atof(v);
	if (cfg_kv(buf, "curvature", v, sizeof(v))) c->curvature = (float)atof(v);
	if (cfg_kv(buf, "opacity", v, sizeof(v))) c->opacity = (float)atof(v);
	bool has_follow = false;
	bool has_fixed = false;
	if (cfg_kv(buf, "follow", v, sizeof(v))) {
		c->follow = atoi(v) ? 1 : 0;
		has_follow = true;
	}
	if (cfg_kv(buf, "fixed", v, sizeof(v))) {
		c->fixed = atoi(v) ? 1 : 0;
		has_fixed = true;
	}
	/* Older control centres only wrote follow/free (no fixed): follow=1 was
	 * "放在眼前" (head-locked) and follow=0 was "固定在空间". */
	if (!has_fixed && has_follow) {
		c->fixed = c->follow ? 0 : 1;
	}
	if (cfg_kv(buf, "follow_center", v, sizeof(v))) c->follow_center = atoi(v) ? 1 : 0;
	if (cfg_kv(buf, "height_pct", v, sizeof(v))) c->height_pct = (float)atof(v);
	if (cfg_kv(buf, "dup", v, sizeof(v))) c->dup_force = atoi(v) ? 1 : 2;
	char mon[64];
	if (cfg_kv(buf, "monitor", mon, sizeof(mon))) {
		snprintf(c->monitor, sizeof(c->monitor), "%s", mon);
	}
	char mon_id[192];
	if (cfg_kv(buf, "monitor_id", mon_id, sizeof(mon_id))) {
		snprintf(c->monitor_id, sizeof(c->monitor_id), "%s", mon_id);
	}

	if (c->distance < 0.4f) c->distance = 0.4f;
	if (c->distance > 6.0f) c->distance = 6.0f;
	if (c->width < 0.3f) c->width = 0.3f;
	if (c->width > 8.0f) c->width = 8.0f;
	if (c->curvature < 0.0f) c->curvature = 0.0f;
	if (c->curvature > 160.0f) c->curvature = 160.0f;
	if (c->opacity < 0.05f) c->opacity = 0.05f;
	if (c->opacity > 1.0f) c->opacity = 1.0f;
	if (c->height_pct < 0.0f) c->height_pct = 0.0f;
	if (c->height_pct > 100.0f) c->height_pct = 100.0f;
}

void
ov_desktop_geom(const float anchor[3],
                float yaw,
                float pitch,
                const ov_desktop_cfg *c,
                float tex_aspect_h_over_w,
                ov_layer_geom *out)
{
	memset(out, 0, sizeof(*out));
	float height = c->width * tex_aspect_h_over_w;
	float theta = c->curvature * (float)M_PI / 180.0f;
	/* Height slider: 50 = eye level, full travel +-0.5 m. */
	float y_off = (c->height_pct - 50.0f) / 50.0f * 0.5f;

	if (theta < 0.02f) {
		out->cylinder = false;
		ov_quat_yaw_pitch(yaw, pitch, &out->qx, &out->qy, &out->qz, &out->qw);
		float fx, fy, fz;
		ov_quat_rotate(out->qx, out->qy, out->qz, out->qw, 0.0f, 0.0f, -1.0f, &fx, &fy, &fz);
		out->px = anchor[0] + fx * c->distance;
		out->py = anchor[1] + fy * c->distance + y_off;
		out->pz = anchor[2] + fz * c->distance;
		out->size_w = c->width;
		out->size_h = height;
	} else {
		/* Keep the arc midpoint at anchor + forward * distance regardless of
		 * curvature: radius = width / theta only changes the bend behind it,
		 * so adjusting curvature never pushes the screen nearer or farther. */
		out->cylinder = true;
		ov_quat_yaw_pitch(yaw, pitch, &out->qx, &out->qy, &out->qz, &out->qw);
		float fx, fy, fz;
		ov_quat_rotate(out->qx, out->qy, out->qz, out->qw, 0.0f, 0.0f, -1.0f, &fx, &fy, &fz);
		float cx = anchor[0] + fx * c->distance;
		float cy = anchor[1] + fy * c->distance + y_off;
		float cz = anchor[2] + fz * c->distance;
		out->radius = c->width / theta;
		out->px = cx - fx * out->radius;
		out->py = cy - fy * out->radius;
		out->pz = cz - fz * out->radius;
		out->central_angle = theta;
		out->aspect = c->width / height;
	}
}

void
ov_desktop_geom_at_center(const float center[3],
                          float yaw,
                          float pitch,
                          const ov_desktop_cfg *c,
                          float tex_aspect_h_over_w,
                          ov_layer_geom *out)
{
	memset(out, 0, sizeof(*out));
	float height = c->width * tex_aspect_h_over_w;
	float theta = c->curvature * (float)M_PI / 180.0f;
	if (theta < 0.02f) {
		out->cylinder = false;
		ov_quat_yaw_pitch(yaw, pitch, &out->qx, &out->qy, &out->qz, &out->qw);
		out->px = center[0];
		out->py = center[1];
		out->pz = center[2];
		out->size_w = c->width;
		out->size_h = height;
	} else {
		out->cylinder = true;
		ov_quat_yaw_pitch(yaw, pitch, &out->qx, &out->qy, &out->qz, &out->qw);
		float fx, fy, fz;
		ov_quat_rotate(out->qx, out->qy, out->qz, out->qw, 0.0f, 0.0f, -1.0f, &fx, &fy, &fz);
		out->radius = c->width / theta;
		out->px = center[0] - fx * out->radius;
		out->py = center[1] - fy * out->radius;
		out->pz = center[2] - fz * out->radius;
		out->central_angle = theta;
		out->aspect = c->width / height;
	}
}