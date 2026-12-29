// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  头顶注视点左下方的精简性能监控条（呼出菜单「性能监控」开关）。
 *
 * 菜单进程只负责每秒采样 FPS/GPU/CPU 并把一行 ASCII 文本写进运行时性能共享内存；
 * 真正的绘制在运行时畸变计算着色器里直接完成，不创建交换链、不提交额外 OpenXR
 * 图层，因此不会把合成器推到多层 squasher 慢路径。关闭后立即释放 PDH 查询与共享
 * 内存映射，不残留后台采样。
 */
#pragma once

#include <windows.h>
#include <pdh.h>
#include <stdbool.h>
#include <stddef.h>

struct OvXr;
struct hwrx_shm_perf;

struct OvPerfHud
{
	bool active = false;
	bool failed = false;

	struct hwrx_shm_perf *perf_shm = NULL;
	PDH_HQUERY pdh_query = NULL;
	PDH_HCOUNTER pdh_eng = NULL;
	bool pdh_ok = false;
	bool have_cpu = false;
	ULONGLONG prev_idle = 0, prev_kern = 0, prev_user = 0;

	float fps = 0.0f;
	float gpu_pct = -1.0f;
	float cpu_pct = -1.0f;
	long long last_sample_ms = 0;
	int log_budget = 8;
	int sample_count = 0;

	/*! 打开性能共享内存并开始采样；失败记录日志并返回 false（不反复重建）。 */
	bool
	start(OvXr *x);

	/*! 停止显示并释放 PDH 查询/共享内存映射。 */
	void
	stop(void);

	/*! 每秒采样一次并发布 HUD 文本。 */
	bool
	sample(long long now_ms);

	/*! 直接发布开关与文本（供 start/stop 使用）。 */
	void
	publish(bool on, const char *text);
};