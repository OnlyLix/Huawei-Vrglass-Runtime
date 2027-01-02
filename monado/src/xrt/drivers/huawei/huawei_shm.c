// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared memory readers: legacy 3DoF pose, 6DoF pose and vendor tail.
 * @ingroup drv_huawei
 */

#include "huawei_shm.h"
#include "huawei_internal.h"
#include "huawei_floor.h"
#include "huawei_math.h"

#include "math/m_api.h"
#include "os/os_time.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Master switch for the temporary driver probes.
 *
 * Several probes (raw shared-memory values, controller pose, slot scan) used to
 * print unconditionally, one line every 0.5-2 s. That is harmless for a short
 * debug run but it keeps panel_runtime.log growing during long sessions and the
 * fflush per line is pure overhead in something we ship. Gated here instead:
 *   HWRX_DIAG_RAW=1   enable the probes (diagnostics only, never in the
 *                     default launch path)
 */
int
hwrx_diag_raw(void)
{
	static int on = -1;
	if (on < 0) {
		const char *v = getenv("HWRX_DIAG_RAW");
		on = (v != NULL && v[0] == '1') ? 1 : 0;
	}
	return on;
}

/*!
 * Read the head orientation from the pose shared memory.
 *
 * Layout, 16 bytes total, angles in degrees:
 *   offset 0  : float yaw
 *   offset 4  : float pitch
 *   offset 8  : float roll
 *   offset 12 : int32 seq, <= 0 means not ready yet
 *
 * The writer is imu_pub.py which owns Hmd.dll and the SLAM stack in a
 * separate process. We only read, and treat seq <= 0 as no pose.
 */
bool
huawei_read_shm(struct huawei_hmd *hx, float *yaw, float *pitch, float *roll)
{
#ifdef _WIN32
	/*
	 * The pose publisher is a separate process and may start after us, so an
	 * attach attempt is retried once per second instead of being given up on
	 * the first try. Without this the device stays at the identity pose for
	 * the whole session and the application sees a frozen view.
	 */
	bool retry = false;
	if (!hx->shm_tried) {
		retry = true;
	} else if (hx->shm_view == NULL && GetTickCount64() - hx->shm_last_try_ms >= 1000) {
		retry = true;
	}
	if (retry) {
		hx->shm_tried = true;
		hx->shm_last_try_ms = GetTickCount64();
		if (hx->shm_map == NULL) {
			hx->shm_map = OpenFileMappingA(HW_SHM_READ, FALSE, HW_SHM_NAME);
		}
		if (hx->shm_map != NULL && hx->shm_view == NULL) {
			hx->shm_view = (volatile char *)MapViewOfFile(hx->shm_map, HW_SHM_READ, 0, 0, HW_SHM_SIZE);
		}
		if (hx->shm_view != NULL) {
			HMD_INFO(hx, "attached to pose shared memory (%s)", HW_SHM_NAME);
		} else {
			HMD_DEBUG(hx, "pose shared memory not available yet, using identity pose");
		}
	}
	if (hx->shm_view == NULL) {
		return false;
	}

	int seq = *(volatile int *)(hx->shm_view + 12);
	if (seq <= 0) {
		return false;
	}

	*yaw = *(volatile float *)(hx->shm_view + 0);
	*pitch = *(volatile float *)(hx->shm_view + 4);
	*roll = *(volatile float *)(hx->shm_view + 8);
	return true;
#else
	(void)hx;
	(void)yaw;
	(void)pitch;
	(void)roll;
	return false;
#endif
}

#ifdef _WIN32

#include <tlhelp32.h>

/*!
 * Attach to the 6DoF pose shared memory, retried once per second while absent.
 */
bool
huawei_attach_shm6(struct huawei_hmd *hx)
{
	if (hx->shm6_view != NULL) {
		return true;
	}
	uint64_t now = GetTickCount64();
	if (hx->shm6_last_try_ms != 0 && now - hx->shm6_last_try_ms < 1000) {
		return false;
	}
	hx->shm6_last_try_ms = now;
	if (hx->shm6_map == NULL) {
		hx->shm6_map = OpenFileMappingA(HW_SHM_READ, FALSE, HW_SHM6_NAME);
		if (hx->shm6_map == NULL) {
			// No pose service: ask the elevated agent to come up (option gated).
			huawei_ensure_agent(hx);
			return false;
		}
	}
	hx->shm6_view = (volatile char *)MapViewOfFile(hx->shm6_map, HW_SHM_READ, 0, 0, HW_SHM6_SIZE);
	if (hx->shm6_view == NULL) {
		return false;
	}
	HMD_INFO(hx, "attached to 6DoF pose shared memory (%s)", HW_SHM6_NAME);
	// Do not clear the restart budget here: a posehost that maps the block and
	// immediately dies must still count against the watchdog. The budget is
	// reset in huawei_posehost_watchdog_note_live() after 10 s of live samples.
	return true;
}

/*
 * Restart posehost.exe once, in the background.
 *
 * The vendor's SLAM driver inside posehost freezes after the 6DoF kit is
 * unplugged and plugged back in: the runtime drops to glasses-only 3DoF while
 * the kit is gone and comes back to 6DoF when it reappears, but the pose stays
 * frozen until posehost does a fresh Init. So on the 3DoF -> 6DoF edge we stop
 * the old host and start a new one. Nothing else is restarted: monado-service,
 * the OpenXR session, the compositor and the application all stay up.
 *
 * The pose shared memory object is kept alive by our own mapping, so the new
 * posehost re-opens the same object, zeroes it and starts publishing again.
 * huawei_read_shm6 notices the producer restart by its sequence number going
 * backwards (hw_shm6_producer_reset) and re-pins the reference to the first
 * sample of the new vendor session, announcing it through the usual recenter
 * event.
 */
static volatile LONG g_posehost_restart_busy = 0;

static bool
hw_file_exists_w(const wchar_t *path)
{
	DWORD a = GetFileAttributesW(path);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static BOOL CALLBACK
hw_posehost_close_window(HWND h, LPARAM lp)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(h, &pid);
	if (pid == (DWORD)lp) {
		PostMessageW(h, WM_CLOSE, 0, 0);
	}
	return TRUE;
}

static DWORD WINAPI
hw_posehost_restart_thread(LPVOID param)
{
	(void)param;
	uint64_t t0 = GetTickCount64();
	fprintf(stderr, "HWPOSEHOST restart: stopping old posehost\n");
	fflush(stderr);

	// 0. Resolve the replacement executable BEFORE stopping the old host. If it
	//    cannot be found the old host must stay alive: killing it and giving up
	//    left the head pose frozen on a dead producer (dev tree, 2026-12-23
	//    07:24, after a 6DoF kit hot-plug). Candidates, in order:
	//      HWRX_POSEHOST_EXE (set by run_runtime.ps1),
	//      <dir of monado-service.exe>\posehost.exe (portable package layout),
	//      <root>\fakehost\posehost.exe (dev tree; root from HWRX_CONFIG_JSON /
	//      HWRX_STATE_FILE, or five levels above the service dir).
	wchar_t exePath[MAX_PATH] = L"";
	{
		wchar_t cand[MAX_PATH];
		wchar_t envbuf[MAX_PATH];
		DWORD el;

		el = GetEnvironmentVariableW(L"HWRX_POSEHOST_EXE", envbuf, MAX_PATH);
		if (el > 0 && el < MAX_PATH && hw_file_exists_w(envbuf)) {
			wcscpy(exePath, envbuf);
		}
		if (exePath[0] == 0) {
			wchar_t dir0[MAX_PATH];
			DWORD n0 = GetModuleFileNameW(NULL, dir0, MAX_PATH);
			if (n0 > 0 && n0 < MAX_PATH) {
				wchar_t *s0 = wcsrchr(dir0, L'\\');
				if (s0 != NULL) {
					s0[1] = L'\0';
				}
				swprintf(cand, MAX_PATH, L"%sposehost.exe", dir0);
				if (hw_file_exists_w(cand)) {
					wcscpy(exePath, cand);
				}
			}
		}
		if (exePath[0] == 0) {
			const wchar_t *names[2] = {L"HWRX_CONFIG_JSON", L"HWRX_STATE_FILE"};
			for (int r = 0; r < 2 && exePath[0] == 0; r++) {
				el = GetEnvironmentVariableW(names[r], envbuf, MAX_PATH);
				if (el > 0 && el < MAX_PATH) {
					wchar_t *s = wcsrchr(envbuf, L'\\');
					if (s != NULL) {
						s[1] = L'\0';
						swprintf(cand, MAX_PATH, L"%sfakehost\\posehost.exe", envbuf);
						if (hw_file_exists_w(cand)) {
							wcscpy(exePath, cand);
						}
					}
				}
			}
		}
		if (exePath[0] == 0) {
			wchar_t dir0[MAX_PATH], full[MAX_PATH];
			DWORD n0 = GetModuleFileNameW(NULL, dir0, MAX_PATH);
			if (n0 > 0 && n0 < MAX_PATH) {
				wchar_t *s0 = wcsrchr(dir0, L'\\');
				if (s0 != NULL) {
					s0[1] = L'\0';
					swprintf(cand, MAX_PATH, L"%s..\\..\\..\\..\\..\\fakehost\\posehost.exe", dir0);
					if (GetFullPathNameW(cand, MAX_PATH, full, NULL) > 0 &&
					    hw_file_exists_w(full)) {
						wcscpy(exePath, full);
					}
				}
			}
		}
	}
	if (exePath[0] == 0) {
		fprintf(stderr, "HWPOSEHOST restart: posehost.exe not found, keeping the old host\n");
		fflush(stderr);
		InterlockedExchange(&g_posehost_restart_busy, 0);
		return 1;
	}

	// 1. Ask every posehost.exe to close, wait briefly, terminate what is left.
	//    The old host holds the "HwPCVRAssistant.exe" mutex; the new one bows
	//    out (exit 5) while that mutex still exists, so the old one must be
	//    fully gone before we start the replacement.
	DWORD pids[8];
	int npids = 0;
	{
		HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
		if (snap != INVALID_HANDLE_VALUE) {
			PROCESSENTRY32W pe;
			pe.dwSize = sizeof(pe);
			if (Process32FirstW(snap, &pe)) {
				do {
					if (_wcsicmp(pe.szExeFile, L"posehost.exe") == 0 && npids < 8) {
						pids[npids++] = pe.th32ProcessID;
					}
				} while (Process32NextW(snap, &pe));
			}
			CloseHandle(snap);
		}
	}
	for (int i = 0; i < npids; i++) {
		EnumWindows(hw_posehost_close_window, (LPARAM)pids[i]);
	}
	if (npids > 0) {
		uint64_t deadline = GetTickCount64() + 600;
		bool any = true;
		while (any && GetTickCount64() < deadline) {
			any = false;
			for (int i = 0; i < npids; i++) {
				if (pids[i] == 0) {
					continue;
				}
				HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pids[i]);
				if (h == NULL) {
					pids[i] = 0;
					continue;
				}
				if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
					any = true;
				} else {
					pids[i] = 0;
				}
				CloseHandle(h);
			}
			if (any) {
				Sleep(50);
			}
		}
		for (int i = 0; i < npids; i++) {
			if (pids[i] == 0) {
				continue;
			}
			HANDLE h = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pids[i]);
			if (h == NULL) {
				continue;
			}
			if (WaitForSingleObject(h, 0) == WAIT_TIMEOUT) {
				TerminateProcess(h, 0);
				WaitForSingleObject(h, 2000);
			}
			CloseHandle(h);
		}
	}
	fprintf(stderr, "HWPOSEHOST restart: %d old process(es) handled in %llu ms\n", npids,
	        (unsigned long long)(GetTickCount64() - t0));
	fflush(stderr);

	// 2. Start the replacement, in the directory it lives in (the portable
	//    package has posehost next to monado-service; the dev tree has it in
	//    fakehost\). The log goes next to it as well.
	wchar_t posedir[MAX_PATH];
	wcscpy(posedir, exePath);
	{
		wchar_t *s = wcsrchr(posedir, L'\\');
		if (s != NULL) {
			s[1] = L'\0';
		}
	}

	wchar_t logPath[MAX_PATH];
	swprintf(logPath, MAX_PATH, L"%spanel_pose.log", posedir);
	SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
	HANDLE logh = CreateFileW(logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
	                          OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

	STARTUPINFOW si;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = NULL;
	if (logh != INVALID_HANDLE_VALUE) {
		si.hStdOutput = logh;
		si.hStdError = logh;
	}
	PROCESS_INFORMATION pi;
	ZeroMemory(&pi, sizeof(pi));
	wchar_t cmd[MAX_PATH + 4];
	swprintf(cmd, MAX_PATH + 4, L"\"%s\"", exePath);
	BOOL ok = CreateProcessW(exePath, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, posedir, &si, &pi);
	DWORD err = ok ? 0 : GetLastError();
	if (logh != INVALID_HANDLE_VALUE) {
		CloseHandle(logh);
	}
	if (ok) {
		fprintf(stderr, "HWPOSEHOST restart: new posehost pid=%lu started (%llu ms total)\n",
		        (unsigned long)pi.dwProcessId, (unsigned long long)(GetTickCount64() - t0));
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	} else {
		fprintf(stderr, "HWPOSEHOST restart: CreateProcess failed err=%lu\n", (unsigned long)err);
	}
	fflush(stderr);
	InterlockedExchange(&g_posehost_restart_busy, 0);
	return ok ? 0 : 1;
}

void
huawei_posehost_restart_async(void)
{
	if (InterlockedCompareExchange(&g_posehost_restart_busy, 1, 0) != 0) {
		return;
	}
	HANDLE th = CreateThread(NULL, 0, hw_posehost_restart_thread, NULL, 0, NULL);
	if (th != NULL) {
		CloseHandle(th);
	} else {
		InterlockedExchange(&g_posehost_restart_busy, 0);
	}
}

/*
 * Runaway guard state. Shared by every caller of huawei_read_shm6 (the pose
 * query and the presence poll arrive on different threads; with thread-local
 * state each thread latched its own copy and the carries diverged).
 * g_hw_runaway_episode is set when the guard latches and cleared when the
 * reference has been re-pinned to a sane sample again.
 */
static struct xrt_vec3 g_hw_gv_prev;
static int64_t g_hw_gv_prev_ns;
static struct xrt_vec3 g_hw_gv_carry;
static float g_hw_gv_win_t;
static float g_hw_gv_win_d;
static int g_hw_gv_fast_n;
static float g_hw_gv_calm_s;
static bool g_hw_gv_active;
static bool g_hw_gv_have_prev;
static int64_t g_hw_gv_log_ns;
static volatile LONG g_hw_runaway_episode = 0;

/*
 * huawei_read_shm6 runs the tracking state machine (runaway guard, SLAM jump
 * hold, recenter, floor reference) and is called from several threads: the
 * application pose query (an OpenXR client thread), the controller/head
 * presence poll every 10 ms (huawei_hmd_poll_head) and the startup warm-up.
 * The state machine must see every vendor sample exactly once and in order:
 * with the calls interleaving, thread A froze raw_p for the jump hold while
 * thread B advanced it, so the "carry the reference along" transform was
 * computed from two unrelated samples. Measured on 2026-12-22 (dark room):
 * the app pose jumped 5-18 m away from the play area right after a SLAM
 * re-anchor, HWJUMP then flipped the floor reference by +-1.03 m every frame,
 * the recenter request was handled twice, and the runaway guard never latched
 * because the interleaved zero-delta calls kept resetting its speed window.
 *
 * So the whole body runs under an exclusive lock and only for a vendor seq
 * the state machine has not processed yet; every other caller gets the cached
 * result of that sample.
 */
static SRWLOCK g_shm6_lock = SRWLOCK_INIT;
static int32_t g_shm6_last_seq;
static int32_t g_shm6_done_seq;
/* Wall-clock time (GetTickCount64) when the producer's seq last changed. If it
 * stays frozen for over a second the producer is gone (posehost died/hung) and
 * the block must not be handed out as a "tracked" pose. */
static uint64_t g_shm6_seq_ms;
static bool g_shm6_done_valid;
static struct xrt_pose g_shm6_done_pose;
static uint32_t g_shm6_done_result;
static bool g_shm6_done_pose_valid;
static struct xrt_vec3 g_shm6_done_vel;
static struct xrt_vec3 g_shm6_done_angvel;
static uint32_t g_shm6_done_flags;
static int64_t g_shm6_done_ts_ns;

static void
hw_runaway_reset(void)
{
	InterlockedExchange(&g_hw_runaway_episode, 0);
	g_hw_gv_active = false;
	g_hw_gv_win_t = 0.0f;
	g_hw_gv_win_d = 0.0f;
	g_hw_gv_fast_n = 0;
	g_hw_gv_calm_s = 0.0f;
	/* The carry is deliberately kept. pv is handed out in the carried frame and
	 * the reference (base_p / floor_y) is pinned in that same frame, so the
	 * offset must survive a reset. Zeroing it here made the next sample jump by
	 * the whole absorbed slide: pressing recenter after a runaway put the play
	 * area 21-35 m away (2026-12-22 evening). */
}

/*!
 * A new producer (posehost restarted) has zeroed the shared block and restarted
 * its sequence from 1: drop everything that belonged to the previous vendor
 * session. The runaway carry is cleared too: it is an offset within the old
 * vendor world and would land the next session's poses metres away.
 * Called with g_shm6_lock held.
 */
static void
hw_shm6_producer_reset(void)
{
	g_shm6_done_valid = false;
	g_shm6_done_seq = 0;
	g_hw_gv_have_prev = false;
	g_hw_gv_prev_ns = 0;
	g_hw_gv_win_t = 0.0f;
	g_hw_gv_win_d = 0.0f;
	g_hw_gv_fast_n = 0;
	g_hw_gv_calm_s = 0.0f;
	g_hw_gv_active = false;
	g_hw_gv_carry.x = 0.0f;
	g_hw_gv_carry.y = 0.0f;
	g_hw_gv_carry.z = 0.0f;
	InterlockedExchange(&g_hw_runaway_episode, 0);
}

/*!
 * Read one 6DoF sample. Returns false when the service is not up yet or the
 * sample was being rewritten while we copied it, in which case the caller
 * keeps the previous pose.
 */

bool
huawei_read_shm6(struct huawei_hmd *hx,
                 struct xrt_pose *out_pose,
                 uint32_t *out_result,
                 bool *out_valid,
                 int64_t *out_ts_ns,
                 uint32_t *out_seq,
                 struct xrt_vec3 *out_vel,
                 struct xrt_vec3 *out_angvel,
                 uint32_t *out_flags)
{
	/* Glasses-only 3DoF must be driven solely by huawei_dof3_read(): once the
	 * 6DoF kit is unplugged its pose block can still hold, or briefly receive,
	 * samples in the old 6DoF frame. Letting this reader run in 3DoF mode
	 * overwrote the shared head pose g_last_head (read by the compositor /
	 * overlay input snapshot) with those stale 6DoF values, so the view
	 * alternated between the glasses pose (y 1.620) and the old 6DoF pose
	 * (y 1.667, different yaw); it also consumed recenter requests before the
	 * 3DoF reader could re-pin its base. Absent kit -> no 6DoF sample. */
	if (!huawei_kit_connected()) {
		return false;
	}
	if (!huawei_attach_shm6(hx)) {
		return false;
	}

	const volatile char *v = hx->shm6_view;
	int32_t s1 = *(volatile int32_t *)(v + 4);
	if (s1 <= 0) {
		return false;
	}

	struct hwrx_shm_block snap;
	memcpy(&snap, (const void *)v, sizeof(snap));

	int32_t s2 = *(volatile int32_t *)(v + 4);
	if (s1 != s2) {
		// Torn read, drop this sample and keep the previous pose.
		return false;
	}
	if (snap.magic != HW_SHM6_MAGIC) {
		return false;
	}

	// The producer fills the block before publishing seq, but a block that is
	// still zeroed (or half written by an older producer) must never become the
	// recenter reference: a zero quaternion makes every later pose nonsense.
	float qn2 = snap.hmd.quat[0] * snap.hmd.quat[0] + snap.hmd.quat[1] * snap.hmd.quat[1] +
	            snap.hmd.quat[2] * snap.hmd.quat[2] + snap.hmd.quat[3] * snap.hmd.quat[3];
	if (qn2 < 0.25f) {
		return false;
	}

	AcquireSRWLockExclusive(&g_shm6_lock);
	if (g_shm6_last_seq != 0 && s1 < g_shm6_last_seq) {
		/* The producer restarted (posehost was replaced, see
		 * huawei_posehost_restart_async): its sequence starts over from 1.
		 * Whatever the old session left behind must not leak into the new
		 * one, and the new vendor origin has nothing to do with the old
		 * reference, so re-pin the reference to this first sample. The
		 * recenter event pushed by the 'want' branch below tells the app. */
		HMD_INFO(hx, "pose producer restarted (seq %d -> %d): reference re-pinned", (int)g_shm6_last_seq,
		         (int)s1);
		hw_shm6_producer_reset();
		InterlockedExchange((volatile LONG *)&g_recenter_req, 1);
	}
	{
		uint64_t now_stale_ms = GetTickCount64();
		if (g_shm6_last_seq != s1) {
			g_shm6_last_seq = s1;
			g_shm6_seq_ms = now_stale_ms;
		} else if (g_shm6_seq_ms != 0 && now_stale_ms - g_shm6_seq_ms > 1000) {
			/* No new sample for over a second: the producer stopped (posehost
			 * died or hung). Hand out "no sample" so the HMD drops to untracked
			 * instead of holding a frozen pose that still says tracked. */
			ReleaseSRWLockExclusive(&g_shm6_lock);
			// Let the missing-pose watchdog recover a crashed posehost too (the
			// mapping stays valid, so attach alone would never notice it).
			huawei_ensure_agent(hx);
			return false;
		}
		huawei_posehost_watchdog_note_live();
	}
	if (g_shm6_done_valid && g_shm6_done_seq == s1) {
		/* This vendor sample already went through the state machine (another
		 * thread got there first). Hand out the cached result, do not run the
		 * guard / jump / recenter logic a second time on the same sample. */
		*out_pose = g_shm6_done_pose;
		*out_result = g_shm6_done_result;
		*out_valid = g_shm6_done_pose_valid;
		if (out_ts_ns != NULL) {
			*out_ts_ns = g_shm6_done_ts_ns;
		}
		if (out_seq != NULL) {
			*out_seq = (uint32_t)s1;
		}
		if (out_vel != NULL) {
			*out_vel = g_shm6_done_vel;
		}
		if (out_angvel != NULL) {
			*out_angvel = g_shm6_done_angvel;
		}
		if (out_flags != NULL) {
			*out_flags = g_shm6_done_flags;
		}
		ReleaseSRWLockExclusive(&g_shm6_lock);
		return true;
	}

	// Shared memory stores the quaternion as x, y, z, w.
	struct xrt_quat qv = {snap.hmd.quat[0], snap.hmd.quat[1], snap.hmd.quat[2], snap.hmd.quat[3]};
	math_quat_normalize(&qv);

	{
		// Temporary layer probe: what the driver actually reads out of the block.
		// Default off: a shipping run must not print one line per second to
		// stderr. Enable with HWRX_DIAG_RAW=1 when debugging (OPT-006).
		static uint64_t probe_ms;
		uint64_t nowp = GetTickCount64();
		if (hwrx_diag_raw() && nowp - probe_ms > 1000) {
			probe_ms = nowp;
			fprintf(stderr, "HWSHM raw=(%.3f %.3f %.3f) seq=%d ctrlL=(%.3f %.3f %.3f) flL=0x%02x\n",
			        (double)snap.hmd.pos[0], (double)snap.hmd.pos[1], (double)snap.hmd.pos[2], (int)s1,
			        (double)snap.ctrl[0].pos[0], (double)snap.ctrl[0].pos[1],
			        (double)snap.ctrl[0].pos[2], (unsigned)snap.ctrl[0].flags);
			fflush(stderr);
		}
	}

	struct xrt_vec3 pv = {snap.hmd.pos[0] - hx->pos_offset[0],
	                      snap.hmd.pos[1] - hx->pos_offset[1],
	                      snap.hmd.pos[2] - hx->pos_offset[2]};

	// Vendor velocities arrive in the same frame as the vendor position, so they
	// get the same frame change. Only meaningful when the vendor filled them.
	struct xrt_vec3 vv = {snap.hmd.vel[0], snap.hmd.vel[1], snap.hmd.vel[2]};
	struct xrt_vec3 wv = {snap.hmd.angvel[0], snap.hmd.angvel[1], snap.hmd.angvel[2]};

	// The vendor frame is X=forward, Y=up, Z=right (right handed, measured on
	// real hardware). OpenXR wants X=right, Y=up, -Z=forward, so rotate both the
	// position and the orientation 90 degrees about Y before anything else.
	if (hx->vendor_frame) {
		struct xrt_vec3 p_openxr = {pv.z, pv.y, -pv.x};
		pv = p_openxr;
		struct xrt_vec3 v_openxr = {vv.z, vv.y, -vv.x};
		vv = v_openxr;
		struct xrt_vec3 w_openxr = {wv.z, wv.y, -wv.x};
		wv = w_openxr;
		struct xrt_quat q_rot = {0.0f, 0.70710678f, 0.0f, 0.70710678f};
		struct xrt_quat qv_rot;
		hw_quat_mul(&q_rot, &qv, &qv_rot);
		qv = qv_rot;
	}

	pv.x *= hx->axis[0];
	pv.y *= hx->axis[1];
	pv.z *= hx->axis[2];
	vv.x *= hx->axis[0];
	vv.y *= hx->axis[1];
	vv.z *= hx->axis[2];

	// Runaway guard: when SLAM loses the room it does not always jump, it can
	// slide - measured 7-8 m/s for two minutes until the eye sat 313 m away from
	// the desktop layer and the glasses showed nothing but black.
	//
	// 2026-12-22 evening (dark room): the vendor only moves the pose every
	// ~10 ms while seq ticks ~590/s, so consecutive processed samples alternate
	// between "same pose" (0 m/s) and "one step" (2-6 m/s). A per-delta speed
	// test saw 0 m/s every second sample and its 0.15 s window never filled: the
	// tracker slid 35 m (play area left behind at the origin) with no latch.
	// Measure the PATH over a fixed wall-clock window instead (0.20 s) so bursty
	// updates average out to the real speed. Latch only after three consecutive
	// windows above 1.8 m/s (>= 0.6 s sustained, ~1.1 m of path): measured on
	// 2026-12-25, a rapid head shake makes the vendor SLAM position jitter at
	// 2-3 m/s for one window and settle again with ~0.5 m of carry, which is not
	// a runaway. Absorb every step into the carry while latched so the pose
	// handed out stays put. When the tracker is calm again (0.5 s below 0.35 m/s)
	// only release the hold and keep the carry: do NOT re-pin the reference or
	// push a recenter event (re-pinning to a drifted pose used to flash the view
	// to the front / leave it metres away). A manual recenter ends the episode.
	{
		int64_t gv_now = os_monotonic_get_ns();
		struct xrt_vec3 raw_pv = pv;
		float dt = 0.0f;
		float ddx = 0.0f, ddy = 0.0f, ddz = 0.0f;
		if (g_hw_gv_have_prev) {
			dt = (float)(gv_now - g_hw_gv_prev_ns) / 1e9f;
			if (dt > 1e-4f && dt < 0.5f) {
				ddx = raw_pv.x - g_hw_gv_prev.x;
				ddy = raw_pv.y - g_hw_gv_prev.y;
				ddz = raw_pv.z - g_hw_gv_prev.z;
			} else {
				dt = 0.0f;
			}
		}
		if (g_hw_gv_active) {
			if (dt > 0.0f) {
				g_hw_gv_carry.x += ddx;
				g_hw_gv_carry.y += ddy;
				g_hw_gv_carry.z += ddz;
			}
			pv.x -= g_hw_gv_carry.x;
			pv.y -= g_hw_gv_carry.y;
			pv.z -= g_hw_gv_carry.z;
		}
		if (dt > 0.0f) {
			float step = sqrtf(ddx * ddx + ddy * ddy + ddz * ddz);
			g_hw_gv_win_d += step;
			g_hw_gv_win_t += dt;
			if (g_hw_gv_win_t >= 0.20f) {
				float spd = g_hw_gv_win_d / g_hw_gv_win_t;
				g_hw_gv_win_d = 0.0f;
				g_hw_gv_win_t = 0.0f;
				if (!g_hw_gv_active) {
					if (spd > 1.8f) {
						g_hw_gv_fast_n++;
					} else {
						g_hw_gv_fast_n = 0;
					}
					if (g_hw_gv_fast_n >= 3) {
						g_hw_gv_active = true;
						g_hw_gv_fast_n = 0;
						g_hw_gv_calm_s = 0.0f;
						InterlockedExchange(&g_hw_runaway_episode, 1);
						fprintf(stderr,
						        "HWRUNAWAY start: tracker sliding at %.2f m/s, holding the view\n",
						        (double)spd);
						fflush(stderr);
					}
				} else {
					if (spd < 0.35f) {
						g_hw_gv_calm_s += 0.20f;
					} else {
						g_hw_gv_calm_s = 0.0f;
					}
					if (g_hw_gv_calm_s >= 0.5f) {
						/* Settled: release the hold, keep the carry and leave the reference
						 * alone. No auto re-pin and no recenter event: the view simply stays
						 * where it was held until the user recenters manually. */
						g_hw_gv_active = false;
						g_hw_gv_calm_s = 0.0f;
						g_hw_gv_fast_n = 0;
						InterlockedExchange(&g_hw_runaway_episode, 0);
						fprintf(stderr,
						        "HWRUNAWAY end: tracker settled; hold released, reference unchanged "
						        "(no auto re-pin)\n");
						fflush(stderr);
					} else if (gv_now - g_hw_gv_log_ns > 1000000000ll) {
						g_hw_gv_log_ns = gv_now;
						fprintf(stderr,
						        "HWRUNAWAY holding: slide %.1f m/s, carry %.2f %.2f %.2f m\n",
						        (double)spd, (double)g_hw_gv_carry.x, (double)g_hw_gv_carry.y,
						        (double)g_hw_gv_carry.z);
						fflush(stderr);
					}
				}
			}
		}
		g_hw_gv_prev = raw_pv;
		g_hw_gv_prev_ns = gv_now;
		g_hw_gv_have_prev = true;
	}

	// Recenter on request, or on the very first sample when asked to. Peek only:
	// the request is consumed by this path when the sample is valid; otherwise it
	// is left pending for huawei_dof3 (P0-1) at the end of this function.
	bool want = ((volatile LONG)g_recenter_req) != 0;

	// Set when the vendor sample just jumped and the jump is not yet trusted, in
	// which case the pose handed out is frozen on the last good sample.
	if (want) {
		// A manual recenter ends any runaway episode: the reference is being
		// pinned to the current sample by the recenter branch below.
		hw_runaway_reset();
	}

	// Pure passthrough: only keep the raw vendor position for the controller sanity check.
	hx->raw_p = pv;
	hx->raw_valid = true;

	/* No automatic recenter: the first valid sample after warm-up pins the
	 * initial reference, and every later correction is manual (menu long-press,
	 * Ctrl+Alt+R, hwrx.recal). */
	if (!want && !hx->base_valid && !hx->warmup &&
	    (snap.hmd.flags & HWRX_F_POSE_VALID) != 0) {
		want = true;
	}

	if (want) {
		hw_yaw_only(&qv, &hx->base_q);
		hx->base_p = pv;
		hx->base_valid = true;
		hx->last_q_valid = false;
		if (hx->origin_from_vendor && hx->eye_height_m > 0.0f) {
			// The vendor's y is a raw SLAM height: it is re-anchored whenever
			// the kit rebuilds its map (measured 1.68 -> 2.50 -> 3.94 m in one
			// evening), so it must never reach the application as an eye
			// height. Pin the reference to the sample the recenter happened on:
			// reference = current vendor y - known eye height, which makes the
			// pose we hand out start at exactly the eye height and keeps the
			// floor at y = 0 in the space the app sees.
			hx->floor_y = pv.y - hx->eye_height_m + hx->floor_offset_m;
			hx->floor_ready = true;
			HMD_INFO(hx, "floor ref: vendor y %.3f - eye %.3f -> ref %.3f m (offset %.3f m)",
			         (double)pv.y, (double)hx->eye_height_m, (double)hx->floor_y,
			         (double)hx->floor_offset_m);
			// Local space: the reference sits at the eye height, so the floor
			// is at 0. Handing the vendor-frame number over here is what used
			// to lift every game's ground to chest height.
			hw_write_floor_state(0.0f, hx->eye_height_m);
		} else {
			hx->floor_ready = false;
		}
		HMD_INFO(hx, "recentered, base q=(%.3f %.3f %.3f %.3f) p=(%.3f %.3f %.3f)", qv.x,
		         qv.y, qv.z, qv.w, pv.x, pv.y, pv.z);
		InterlockedIncrement(&g_recenter_gen);
	}


	struct xrt_quat q;
	if (hx->base_valid) {
		struct xrt_quat bq, rel;
		hw_quat_conj(&hx->base_q, &bq);
		hw_quat_mul(&bq, &qv, &rel);
		hw_quat_mul(&hx->qfix, &rel, &q);
		struct xrt_vec3 ref_p;
		hw_ref_p(hx, &ref_p);
		struct xrt_vec3 d = {pv.x - ref_p.x, pv.y - ref_p.y, pv.z - ref_p.z};
		hw_quat_rotate(&bq, &d, &out_pose->position);

		// The vendor velocities live in the vendor world frame; the pose we hand
		// out is relative to the recenter reference, so rotate them the same way.
		struct xrt_vec3 v_rel, w_rel;
		hw_quat_rotate(&bq, &vv, &v_rel);
		hw_quat_rotate(&bq, &wv, &w_rel);
		vv = v_rel;
		wv = w_rel;
	} else {
		hw_quat_mul(&hx->qfix, &qv, &q);
		out_pose->position = pv;
	}
	math_quat_normalize(&q);

	// Keep the double cover sign continuous, otherwise every w sign change
	// looks like a 360 degree jump to the prediction code.
	if (hx->last_q_valid) {
		float dot = q.w * hx->last_q.w + q.x * hx->last_q.x +
		            q.y * hx->last_q.y + q.z * hx->last_q.z;
		if (dot < 0.0f) {
			q.w = -q.w;
			q.x = -q.x;
			q.y = -q.y;
			q.z = -q.z;
		}
	}
	hx->last_q = q;
	hx->last_q_valid = true;

	out_pose->orientation = q;

	/* Apply the heading calibration last, then remember the result: the menu
	 * needs the exact pose the application will see. */
	{
		struct xrt_vec3 rp;
		struct xrt_quat rq;
		hw_quat_rotate(&g_yaw_fix, &out_pose->position, &rp);
		hw_quat_mul(&g_yaw_fix, &out_pose->orientation, &rq);
		math_quat_normalize(&rq);
		out_pose->position = rp;
		out_pose->orientation = rq;
		g_last_head = *out_pose;
		g_last_head_valid = true;

	}

	*out_result = snap.hmd.result;
	*out_valid = (snap.hmd.flags & HWRX_F_POSE_VALID) != 0;
	if (*out_valid) {
		// This path handled the recenter (see "want" above).
		InterlockedExchange((volatile LONG *)&g_recenter_req, 0);
	} // else: leave the request pending for the 3DoF reader (huawei_dof3_read).
	if (out_vel != NULL) {
		*out_vel = vv;
	}
	if (out_angvel != NULL) {
		*out_angvel = wv;
	}
	if (out_flags != NULL) {
		*out_flags = snap.hmd.flags;
	}
	if (out_seq != NULL) {
		*out_seq = (uint32_t)s1;
	}

	// The producer stamps the sample with QueryPerformanceCounter, which is
	// the same machine wide counter os_monotonic_get_ns() reads.
	int64_t ts_ns = (int64_t)(snap.ts_qpc * (uint64_t)os_ns_per_qpc_tick_get());
	// P1-3: honour the vendor's poseTimeOffset. A positive value means the
	// pose is predicted for a moment in the future (OpenVR semantics), so
	// shift the sample timestamp: the predictor then measures its lead from
	// the time the pose actually applies to.
	if ((snap.hmd.flags & HWRX_F_HAS_PTO) != 0 && snap.hmd.pto > -0.5f && snap.hmd.pto < 0.5f) {
		ts_ns += (int64_t)(snap.hmd.pto * 1e9f);
	}
	if (out_ts_ns != NULL) {
		*out_ts_ns = ts_ns;
	}

	/* Cache this sample's result for the other caller threads (see g_shm6_lock). */
	g_shm6_done_seq = s1;
	g_shm6_done_valid = true;
	g_shm6_done_pose = *out_pose;
	g_shm6_done_result = *out_result;
	g_shm6_done_pose_valid = *out_valid;
	g_shm6_done_vel = vv;
	g_shm6_done_angvel = wv;
	g_shm6_done_flags = snap.hmd.flags;
	g_shm6_done_ts_ns = ts_ns;

	ReleaseSRWLockExclusive(&g_shm6_lock);
	return true;
}

/*!
 * Read the vendor status/properties tail of the shared block (P5-2/P5-3).
 * Only the two small structures are copied, so this stays cheap enough to call
 * per frame.
 */
bool
huawei_read_shm_vendor(struct huawei_hmd *hx,
                       struct hwrx_vendor_status *out_status,
                       struct hwrx_vendor_props *out_props)
{
	if (!huawei_attach_shm6(hx)) {
		return false;
	}
	const volatile char *v = hx->shm6_view;
	for (int attempt = 0; attempt < 3; attempt++) {
		int32_t s1 = *(volatile int32_t *)(v + 4);
		if (s1 <= 0) {
			return false;
		}
		uint32_t magic = 0;
		memcpy(&magic, (const void *)v, sizeof(magic));
		struct hwrx_vendor_status st;
		struct hwrx_vendor_props pr;
		memcpy(&st, (const void *)(v + offsetof(struct hwrx_shm_block, status)), sizeof(st));
		memcpy(&pr, (const void *)(v + offsetof(struct hwrx_shm_block, props)), sizeof(pr));
		int32_t s2 = *(volatile int32_t *)(v + 4);
		if (s1 != s2) {
			continue;
		}
		if (magic != HWRX_SHM_MAGIC) {
			return false;
		}
		*out_status = st;
		if (out_props != NULL) {
			*out_props = pr;
		}
		return true;
	}
	return false;
}

/*!
 * Vendor-reported wearer presence from the user-interaction events. Returns
 * false while the vendor has not reported any such event, so the caller can
 * fall back to the legacy connected flags.
 */
bool
huawei_vendor_presence(struct huawei_hmd *hx, bool *out_present)
{
	struct hwrx_vendor_status st;
	if (!huawei_read_shm_vendor(hx, &st, NULL)) {
		return false;
	}
	if ((st.flags & HWRX_VS_PRESENT) == 0) {
		return false;
	}
	*out_present = (st.flags & HWRX_VS_PRESENT_WORN) != 0;
	return true;
}

/*!
 * P5-3: publish the vendor's own device properties on the xrt_device once they
 * arrive through the shared block.
 */
void
huawei_apply_vendor_props(struct huawei_hmd *hx)
{
	if (hx->vendor_props_applied) {
		return;
	}
	struct hwrx_vendor_status st;
	struct hwrx_vendor_props pr;
	if (!huawei_read_shm_vendor(hx, &st, &pr)) {
		return;
	}
	if (pr.flags == 0) {
		return;
	}
	if ((pr.flags & HWRX_VP_SERIAL) != 0 && pr.serial[0] != '\0') {
		snprintf(hx->base.serial, XRT_DEVICE_NAME_LEN, "%s", pr.serial);
	}
	if ((pr.flags & HWRX_VP_MODEL) != 0 && pr.model[0] != '\0') {
		snprintf(hx->base.str, XRT_DEVICE_NAME_LEN, "%s", pr.model);
	}
	HMD_INFO(hx,
	         "vendor props: flags=0x%x serial='%s' model='%s' manufacturer='%s' hwrev='%s' "
	         "fw=%llu tracking='%s' ipd=%.4f hz=%.2f eye_depth=%.4f eye_height=%.4f",
	         pr.flags, pr.serial, pr.model, pr.manufacturer, pr.hwrev,
	         (unsigned long long)pr.firmware_version, pr.tracking_system, (double)pr.ipd_m,
	         (double)pr.refresh_hz, (double)pr.eye_depth_m, (double)pr.eye_height_m);
	hx->vendor_props_applied = true;
}

#else // !_WIN32

void
huawei_posehost_restart_async(void)
{}

#endif // _WIN32
