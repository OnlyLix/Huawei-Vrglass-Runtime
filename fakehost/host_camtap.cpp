// host_camtap.cpp - camera frame tap of posehost (passthrough source).
//
// The vendor's VR6DOF.dll opens the 6DoF kit camera through DirectShow
// (CCameraDS / SampleGrabber) and receives every frame in
// SampleGrabberCallback::BufferCB(double t, BYTE *pBuffer, long len). The
// device only streams inside the vendor graph, so we do not open it ourselves:
// we place a 5-byte relative jump on BufferCB (VR6DOF.dll+0x64DB0, checked
// prologue) to a stub that copies the buffer into a named shared memory ring
// and then runs the overwritten instruction and jumps back.
//
// Measured on 2026-12-22 with the glasses worn (session live):
//  - two BufferCB instances ("this" pointers) feed frames interleaved,
//    15 fps + 30 fps = 45 fps total, 615680 bytes each;
//  - the payload is 640 x 481 16-bit little-endian luminance (values ~0..1500),
//    NOT 8-bit YUY2 (all four YUY2 bytes were tiny; U/V were not ~128).
//
// Shared memory "Local\\HuaweiXR_Camera" (version 2):
//   header 256 bytes (see CamTapHeader / host_camtap.h consumers in
//   src/xrt/compositor/main/comp_passthrough.c)
//   payload: 2 streams x 2 slots x 655360 bytes
//            (slot index = stream * 2 + (written & 1))
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "host_cam.h"
#include "host_camtap.h"

#define CAM_TAP_NAME "Local\\HuaweiXR_Camera"
#define CAM_TAP_MAGIC 0x43415848u /* 'HXAC' */
#define CAM_TAP_VERSION 2u
#define CAM_TAP_HEADER 256u
#define CAM_TAP_STREAMS 2u
#define CAM_TAP_SLOT (640u * 512u * 2u) /* 655360 */
#define CAM_TAP_MAP_SIZE (CAM_TAP_HEADER + CAM_TAP_STREAMS * 2u * CAM_TAP_SLOT)

#define VR6DOF_BUFFERCB_RVA 0x64DB0u
static const unsigned char kExpectedPrologue[5] = {0x44, 0x89, 0x4C, 0x24, 0x20};

struct CamTapStream
{
	volatile LONG seq; /* odd while being written */
	uint32_t written;
	uint32_t slot; /* 0 or 1 inside this stream */
	uint32_t frame_bytes;
	uint32_t width;
	uint32_t height;
	uint32_t stride; /* bytes per row */
	uint32_t format; /* 1 = YUY2 packed, 2 = 16-bit LE luminance */
	uint32_t fps_x100;
	uint32_t src_id; /* low 32 bits of the callback object pointer */
	uint32_t reserved1;
	uint32_t reserved2;
	uint64_t qpc_ts;
	uint64_t unix_ms;
};
static_assert(sizeof(CamTapStream) == 64, "CamTapStream must be 64 bytes");

struct CamTapHeader
{
	uint32_t magic;
	uint32_t version;
	uint32_t stream_count;
	uint32_t slot_bytes;
	uint32_t header_bytes;
	uint32_t reserved0;
	CamTapStream st[CAM_TAP_STREAMS];
	uint8_t pad[CAM_TAP_HEADER - 24 - 64 * CAM_TAP_STREAMS];
};
static_assert(sizeof(CamTapHeader) == CAM_TAP_HEADER, "CamTapHeader must be 256 bytes");

static HANDLE g_map;
static uint8_t *g_view;
static int g_dump_left;
static int g_log_left = 8;
static LARGE_INTEGER g_freq;
static const void *g_inst[CAM_TAP_STREAMS];
static LARGE_INTEGER g_last_qpc[CAM_TAP_STREAMS];
static double g_fps[CAM_TAP_STREAMS];
static uint32_t g_stream;

static uint32_t
stream_for(const void *inst)
{
	if (inst == NULL) {
		return 0;
	}
	for (uint32_t i = 0; i < g_stream; i++) {
		if (g_inst[i] == inst) {
			return i;
		}
	}
	if (g_stream < CAM_TAP_STREAMS) {
		g_inst[g_stream] = inst;
		return g_stream++;
	}
	return 0;
}

static void
ensure_map(void)
{
	if (g_view != NULL) {
		return;
	}
	g_map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, CAM_TAP_MAP_SIZE, CAM_TAP_NAME);
	if (g_map == NULL) {
		return;
	}
	g_view = (uint8_t *)MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, CAM_TAP_MAP_SIZE);
	if (g_view == NULL) {
		CloseHandle(g_map);
		g_map = NULL;
		return;
	}
	CamTapHeader *h = (CamTapHeader *)g_view;
	memset(h, 0, CAM_TAP_HEADER);
	h->magic = CAM_TAP_MAGIC;
	h->version = CAM_TAP_VERSION;
	h->slot_bytes = CAM_TAP_SLOT;
	h->header_bytes = CAM_TAP_HEADER;
	QueryPerformanceFrequency(&g_freq);
	if (const char *d = getenv("HUAWEI_CAM_DUMP")) {
		g_dump_left = atoi(d);
	}
}

extern "C" void
host_cam_tap_frame_i(const void *buf, unsigned len, double t, const void *inst)
{
	(void)t;
	if (buf == NULL || len == 0) {
		return;
	}
	ensure_map();
	if (g_view == NULL) {
		return;
	}
	CamTapHeader *h = (CamTapHeader *)g_view;
	uint32_t s = stream_for(inst);
	CamTapStream *st = &h->st[s];

	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	if (g_last_qpc[s].QuadPart != 0 && g_freq.QuadPart > 0) {
		double dt = (double)(now.QuadPart - g_last_qpc[s].QuadPart) / (double)g_freq.QuadPart;
		if (dt > 0.0005 && dt < 2.0) {
			double inst_fps = 1.0 / dt;
			g_fps[s] = g_fps[s] <= 0.0 ? inst_fps : (g_fps[s] * 0.9 + inst_fps * 0.1);
		}
	}
	g_last_qpc[s] = now;

	uint32_t w = 0, hgt = 0, stride = 0, fmt = 0;
	if (len % (2u * 640u) == 0) {
		/* 16-bit per pixel, the format measured from the 6DoF kit camera. */
		uint32_t rows = len / (2u * 640u);
		if (rows >= 200 && rows <= 512) {
			w = 640;
			hgt = rows;
			stride = 1280;
			fmt = 2;
		}
	}
	if (len > CAM_TAP_SLOT) {
		len = CAM_TAP_SLOT;
	}

	LONG sq = InterlockedIncrement(&st->seq); /* odd: writing */
	uint32_t written = st->written;
	uint32_t slot = written & 1u;
	memcpy(g_view + CAM_TAP_HEADER + (size_t)(s * 2u + slot) * CAM_TAP_SLOT, buf, len);
	FILETIME ft;
	GetSystemTimeAsFileTime(&ft);
	uint64_t unix_ms = ((uint64_t)ft.dwHighDateTime << 32 | ft.dwLowDateTime) / 10000ULL - 11644473600000ULL;
	st->slot = slot;
	st->frame_bytes = len;
	st->width = w;
	st->height = hgt;
	st->stride = stride;
	st->format = fmt;
	st->fps_x100 = (uint32_t)(g_fps[s] * 100.0 + 0.5);
	st->src_id = (uint32_t)(uintptr_t)inst;
	st->qpc_ts = (uint64_t)now.QuadPart;
	st->unix_ms = unix_ms;
	st->written = written + 1;
	h->stream_count = g_stream;
	InterlockedIncrement(&h->st[s].seq); /* even: stable */
	(void)sq;

	if (g_log_left > 0) {
		g_log_left--;
		char msg[200];
		snprintf(msg, sizeof(msg), "CAMTAP s%u frame %u inst=%p buf=%p tid=%lu t=%.6f len=%u fmt=%u %ux%u", s,
		         written + 1, inst, buf, (unsigned long)GetCurrentThreadId(), t, len, fmt, w, hgt);
		host_cam_note(msg);
	}

	if (g_dump_left > 0) {
		g_dump_left--;
		char path[64];
		snprintf(path, sizeof(path), "cam_dump_s%u_%04u.raw", s, written + 1);
		FILE *f = fopen(path, "wb");
		if (f) {
			fwrite(buf, 1, len, f);
			fclose(f);
		}
	}
}

extern "C" void
host_cam_tap_frame(const void *buf, unsigned len, double t)
{
	host_cam_tap_frame_i(buf, len, t, NULL);
}

static void *
alloc_near(void *target, size_t size)
{
	uintptr_t base = (uintptr_t)target;
	SYSTEM_INFO si;
	GetSystemInfo(&si);
	uintptr_t gran = si.dwAllocationGranularity ? si.dwAllocationGranularity : 0x10000;
	uintptr_t p = (base & ~(gran - 1)) + gran;
	uintptr_t lim = base + 0x70000000ULL;
	while (p < lim) {
		MEMORY_BASIC_INFORMATION mbi;
		if (VirtualQuery((void *)p, &mbi, sizeof(mbi)) == 0) {
			break;
		}
		if (mbi.State == MEM_FREE && mbi.RegionSize >= size) {
			void *r = VirtualAlloc((void *)p, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
			if (r != NULL) {
				return r;
			}
		}
		uintptr_t next = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
		next = (next + gran - 1) & ~(gran - 1);
		if (next <= p) {
			next = p + gran;
		}
		p = next;
	}
	return NULL;
}

static bool
install_for(HMODULE mod)
{
	uintptr_t base = (uintptr_t)mod;
	uint8_t *fn = (uint8_t *)(base + VR6DOF_BUFFERCB_RVA);
	if (memcmp(fn, kExpectedPrologue, sizeof(kExpectedPrologue)) != 0) {
		host_cam_note("CAMTAP: prologue mismatch at VR6DOF+0x64DB0, hook skipped");
		return false;
	}
	uint8_t *stub = (uint8_t *)alloc_near(fn, 4096);
	if (stub == NULL) {
		host_cam_note("CAMTAP: no executable memory near VR6DOF, hook skipped");
		return false;
	}

	uint8_t *p = stub;
	auto emit = [&](std::initializer_list<uint8_t> bs) {
		for (uint8_t b : bs) {
			*p++ = b;
		}
	};
	auto emit64 = [&](uint64_t v) {
		memcpy(p, &v, 8);
		p += 8;
	};
	uint64_t tap = (uint64_t)(uintptr_t)&host_cam_tap_frame_i;
	uint64_t back = (uint64_t)(uintptr_t)(fn + 5);
	/* push r9; push r8; push rcx; push rdx; sub rsp,0x28 */
	emit({0x41, 0x51, 0x41, 0x50, 0x51, 0x52, 0x48, 0x83, 0xEC, 0x28});
	/* movsd [rsp+0x20], xmm1 */
	emit({0xF2, 0x0F, 0x11, 0x4C, 0x24, 0x20});
	/* mov edx, r9d          ; len */
	emit({0x44, 0x89, 0xCA});
	/* mov r9, [rsp+0x30]    ; saved original rcx = callback instance */
	emit({0x4C, 0x8B, 0x4C, 0x24, 0x30});
	/* mov rcx, r8           ; pBuffer */
	emit({0x4C, 0x89, 0xC1});
	/* movsd xmm2, xmm1      ; SampleTime */
	emit({0xF2, 0x0F, 0x10, 0xD1});
	/* mov rax, tap ; call rax */
	emit({0x48, 0xB8});
	emit64(tap);
	emit({0xFF, 0xD0});
	/* movsd xmm1, [rsp+0x20] */
	emit({0xF2, 0x0F, 0x10, 0x4C, 0x24, 0x20});
	/* add rsp,0x28 ; pop rdx ; pop rcx ; pop r8 ; pop r9 */
	emit({0x48, 0x83, 0xC4, 0x28, 0x5A, 0x59, 0x41, 0x58, 0x41, 0x59});
	/* original 5 bytes: mov dword ptr [rsp+0x20], r9d */
	emit({0x44, 0x89, 0x4C, 0x24, 0x20});
	/* mov rax, back ; jmp rax */
	emit({0x48, 0xB8});
	emit64(back);
	emit({0xFF, 0xE0});

	DWORD old = 0;
	if (!VirtualProtect(fn, 5, PAGE_EXECUTE_READWRITE, &old)) {
		host_cam_note("CAMTAP: VirtualProtect failed, hook skipped");
		return false;
	}
	int32_t rel = (int32_t)(stub - (fn + 5));
	uint8_t patch[5];
	patch[0] = 0xE9;
	memcpy(patch + 1, &rel, 4);
	memcpy(fn, patch, 5);
	VirtualProtect(fn, 5, old, &old);
	FlushInstructionCache(GetCurrentProcess(), fn, 5);
	host_cam_note("CAMTAP: hook v2 installed at VR6DOF+0x64DB0");
	return true;
}

static DWORD WINAPI
tap_thread(LPVOID)
{
	for (int i = 0; i < 600; i++) {
		HMODULE m = GetModuleHandleA("VR6DOF.dll");
		if (m != NULL) {
			install_for(m);
			return 0;
		}
		Sleep(100);
	}
	host_cam_note("CAMTAP: VR6DOF.dll never loaded, tap not installed");
	return 0;
}

void
host_cam_tap_install(void)
{
	const char *off = getenv("HUAWEI_CAM_TAP");
	if (off != NULL && off[0] == '0') {
		host_cam_note("CAMTAP: disabled by HUAWEI_CAM_TAP=0");
		return;
	}
	CreateThread(NULL, 0, tap_thread, NULL, 0, NULL);
}
