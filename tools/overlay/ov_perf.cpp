// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
#include "ov_perf.h"

#include "ov_xr.h"
#include "../../monado/src/xrt/auxiliary/util/hwrx_ctrl_shm.h"

#include <pdhmsg.h>

#include <stdio.h>
#include <string.h>
#include <vector>

static void
perf_log(OvPerfHud *h, const char *fmt, ...)
{
	if (h->log_budget <= 0) {
		return;
	}
	char buf[384];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	ov_log("perf: %s", buf);
	h->log_budget--;
}

void
OvPerfHud::publish(bool on, const char *text)
{
	if (perf_shm == NULL) {
		return;
	}
	size_t n = (text != NULL) ? strlen(text) : 0;
	if (n > 63) {
		n = 63;
	}
	InterlockedIncrement((volatile LONG *)&perf_shm->hud_seq); /* odd: writing */
	MemoryBarrier();
	perf_shm->hud_on = on ? 1u : 0u;
	for (size_t i = 0; i < 64; i++) {
		perf_shm->hud_text[i] = (i < n) ? text[i] : '\0';
	}
	perf_shm->hud_tick_ms = (uint32_t)GetTickCount();
	MemoryBarrier();
	InterlockedIncrement((volatile LONG *)&perf_shm->hud_seq); /* even: stable */
}

bool
OvPerfHud::start(OvXr *x)
{
	(void)x;
	if (active) {
		return true;
	}
	if (failed) {
		return false;
	}
	perf_shm = (struct hwrx_shm_perf *)hwrx_shm_open_existing(HWRX_PERF_SHM_NAME, sizeof(struct hwrx_shm_perf));
	if (perf_shm != NULL &&
	    (perf_shm->magic != HWRX_PERF_SHM_MAGIC || perf_shm->version != HWRX_PERF_SHM_VERSION)) {
		UnmapViewOfFile(perf_shm);
		perf_shm = NULL;
	}
	if (perf_shm == NULL) {
		perf_log(this, "shared perf block unavailable");
		failed = true;
		return false;
	}

	/* 只在这里打开 PDH；关闭后 stop() 会 PdhCloseQuery，不残留任何轮询。 */
	if (PdhOpenQueryW(NULL, 0, &pdh_query) == ERROR_SUCCESS && pdh_query != NULL) {
		if (PdhAddEnglishCounterW(pdh_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &pdh_eng) ==
		        ERROR_SUCCESS &&
		    PdhCollectQueryData(pdh_query) == ERROR_SUCCESS) {
			pdh_ok = true;
		} else {
			perf_log(this, "PDH GPU counter unavailable, GPU will show --");
		}
	}

	FILETIME fi, fk, fu;
	GetSystemTimes(&fi, &fk, &fu);
	prev_idle = ((ULONGLONG)fi.dwHighDateTime << 32) | fi.dwLowDateTime;
	prev_kern = ((ULONGLONG)fk.dwHighDateTime << 32) | fk.dwLowDateTime;
	prev_user = ((ULONGLONG)fu.dwHighDateTime << 32) | fu.dwLowDateTime;
	have_cpu = true;

	active = true;
	failed = false;
	last_sample_ms = 0;
	sample_count = 0;
	fps = 0.0f;
	gpu_pct = -1.0f;
	cpu_pct = -1.0f;
	publish(true, "FPS -- | GPU -- | CPU -- | --");
	ov_log("perf: hud on (pdh=%d shm=%d)", pdh_ok ? 1 : 0, perf_shm != NULL ? 1 : 0);
	return true;
}

void
OvPerfHud::stop(void)
{
	if (perf_shm != NULL) {
		publish(false, "");
	}
	if (pdh_query != NULL) {
		PdhCloseQuery(pdh_query);
		pdh_query = NULL;
	}
	pdh_eng = NULL;
	pdh_ok = false;
	if (perf_shm != NULL) {
		UnmapViewOfFile(perf_shm);
		perf_shm = NULL;
	}
	if (active) {
		ov_log("perf: hud off, resources released");
	}
	active = false;
	last_sample_ms = 0;
	sample_count = 0;
	fps = 0.0f;
	gpu_pct = -1.0f;
	cpu_pct = -1.0f;
}

bool
OvPerfHud::sample(long long now_ms)
{
	if (last_sample_ms != 0 && now_ms - last_sample_ms < 1000) {
		return false;
	}
	last_sample_ms = now_ms;

	if (perf_shm != NULL) {
		struct hwrx_shm_perf p;
		if (hwrx_shm_perf_read(perf_shm, &p) && p.valid && p.app_rate > 0.5f &&
		    (uint32_t)(GetTickCount() - p.app_tick_ms) <= 1500u) {
			/* 主应用（游戏）实际渲染提交帧率；不是合成器输出/显示刷新率。 */
			fps = p.app_rate;
		} else {
			/* 没有主应用或主应用长时间未提交帧时显示 --，不保留旧值。 */
			fps = 0.0f;
		}
	} else {
		fps = 0.0f;
	}

	if (have_cpu) {
		FILETIME fi, fk, fu;
		if (GetSystemTimes(&fi, &fk, &fu)) {
			ULONGLONG idle = ((ULONGLONG)fi.dwHighDateTime << 32) | fi.dwLowDateTime;
			ULONGLONG kern = ((ULONGLONG)fk.dwHighDateTime << 32) | fk.dwLowDateTime;
			ULONGLONG user = ((ULONGLONG)fu.dwHighDateTime << 32) | fu.dwLowDateTime;
			ULONGLONG didle = idle - prev_idle, dkern = kern - prev_kern, duser = user - prev_user;
			prev_idle = idle;
			prev_kern = kern;
			prev_user = user;
			ULONGLONG total = dkern + duser;
			if (total > 0 && didle <= total) {
				double busy = (double)(total - didle) * 100.0 / (double)total;
				if (busy < 0.0) busy = 0.0;
				if (busy > 100.0) busy = 100.0;
				cpu_pct = (float)busy;
			}
		}
	}

	if (pdh_ok && pdh_query != NULL) {
		if (PdhCollectQueryData(pdh_query) == ERROR_SUCCESS) {
			DWORD size = 0, count = 0;
			PDH_STATUS ps = PdhGetFormattedCounterArrayW(pdh_eng, PDH_FMT_DOUBLE, &size, &count, NULL);
			if (ps == PDH_MORE_DATA && size > 0 && count > 0) {
				std::vector<unsigned char> buf(size);
				ps = PdhGetFormattedCounterArrayW(pdh_eng, PDH_FMT_DOUBLE, &size, &count,
				                                  (PPDH_FMT_COUNTERVALUE_ITEM_W)buf.data());
				if (ps == ERROR_SUCCESS) {
					double sum = 0.0;
					PDH_FMT_COUNTERVALUE_ITEM_W *items = (PDH_FMT_COUNTERVALUE_ITEM_W *)buf.data();
					for (DWORD i = 0; i < count; i++) {
						if (items[i].szName == NULL || items[i].FmtValue.CStatus != 0) {
							continue;
						}
						/* 只累加 3D 引擎实例，跨进程合计近似整卡 3D 负载；与 perf_monitor.ps1 口径一致。 */
						if (wcsstr(items[i].szName, L"engtype_3D") != NULL) {
							double v = items[i].FmtValue.doubleValue;
							if (v > 0.0) {
								sum += v;
							}
						}
					}
					if (sum > 100.0) sum = 100.0;
					gpu_pct = (float)sum;
				} else if (ps != PDH_NO_MORE_DATA) {
					perf_log(this, "PDH read failed 0x%08lx", (unsigned long)ps);
				}
			} else if (ps != PDH_NO_MORE_DATA) {
				perf_log(this, "PDH size failed 0x%08lx", (unsigned long)ps);
			}
		} else {
			perf_log(this, "PDH collect failed");
		}
	}

	char fps_s[16] = "--", gpu_s[16] = "--", cpu_s[16] = "--", ms_s[16] = "--";
	if (fps > 0.5f) {
		snprintf(fps_s, sizeof(fps_s), "%.0f", (double)fps);
		snprintf(ms_s, sizeof(ms_s), "%.1fMS", (double)(1000.0f / fps));
	}
	if (gpu_pct >= 0.0f) {
		snprintf(gpu_s, sizeof(gpu_s), "%.0f%%", (double)gpu_pct);
	}
	if (cpu_pct >= 0.0f) {
		snprintf(cpu_s, sizeof(cpu_s), "%.0f%%", (double)cpu_pct);
	}
	char text[64];
	snprintf(text, sizeof(text), "FPS %s | GPU %s | CPU %s | %s", fps_s, gpu_s, cpu_s, ms_s);
	publish(true, text);

	sample_count++;
	if (sample_count == 1 || sample_count % 5 == 0) {
		ov_log("perf: %s", text);
	}
	return true;
}