// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Shared helpers for hwrx-overlay.exe (desktop | menu | calib).
 */
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <math.h>
#include <string>
#include <vector>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "../../monado/src/xrt/auxiliary/util/hwrx_ctrl_shm.h"
#include "../../monado/src/xrt/compositor/main/hwrx_settings.h"

/*! Route used in log lines and the single-instance mutex. */
extern const char *g_ov_role;

void
ov_log_open(const char *role);

void
ov_log(const char *fmt, ...);

long long
ov_now_ns(void);

std::wstring
ov_module_path(void);

/*! Poll interval helper: returns true when ms milliseconds elapsed since last mark. */
bool
ov_due(long long *last_ms, int ms);

/* --------------------------------------------------------- desktop geometry
 * Kept in one place because both the desktop overlay (which owns the anchor)
 * and the calibration overlay (which replaces the desktop capture at the same
 * place) have to agree on the frame math.
 */
struct ov_pose
{
	float px, py, pz;
	float qx, qy, qz, qw;
};

float
ov_yaw_of(float qx, float qy, float qz, float qw);

float
ov_pitch_of(float qx, float qy, float qz, float qw);

void
ov_quat_yaw_pitch(float yaw, float pitch, float *qx, float *qy, float *qz, float *qw);

void
ov_quat_rotate(float qx, float qy, float qz, float qw, float vx, float vy, float vz, float *ox, float *oy, float *oz);

float
ov_wrap_pi(float a);

float
ov_dot3(float ax, float ay, float az, float bx, float by, float bz);

/*! Shared desktop / calibration geometry settings read from hwrx.desktop.state. */
struct ov_desktop_cfg
{
	int on;
	int auto_show;
	float distance;
	float width;
	float curvature;
	float opacity;
	int follow;
	int fixed;
	int follow_center;
	float height_pct;
	int dup_force;
	char monitor[64]; /* selected desktop monitor device name, empty = auto */
	char monitor_id[192]; /* stable PnP monitor DeviceID, survives DISPLAYn renumbering */
};

void
ov_desktop_cfg_defaults(ov_desktop_cfg *c);

/*! One desktop monitor that can be mirrored (the headset panel is excluded). */
struct ov_monitor_info
{
	char device[64]; /*!< e.g. "\\\\.\\DISPLAY1" */
	char id[192];    /*!< stable PnP DeviceID, e.g. MONITOR\SKG2428\{...}\0013 */
	int width;
	int height;
	int left;
	int top;
	int primary;
	int area;
};

/*! Enumerate attached non-headset desktop monitors in stable order. Returns count. */
int
ov_monitors_enumerate(ov_monitor_info *out, int max);

/*! Index of the default monitor: the primary non-headset one, else the largest. */
int
ov_monitors_default_index(const ov_monitor_info *list, int count);

/*! Read hwrx.desktop.state into cfg (keeps current value for missing keys,
 *  applies the same clamps as the old comp_desktop.c). */
void
ov_desktop_cfg_load(ov_desktop_cfg *c);

/*! Compute the desktop quad / cylinder pose for a frozen anchor frame.
 *  All values are in the session local space (metres / radians). */
struct ov_layer_geom
{
	bool cylinder;
	/* quad: centre pose + size; cylinder: origin pose */
	float px, py, pz;
	float qx, qy, qz, qw;
	float size_w, size_h; /* quad size */
	float radius, central_angle, aspect;
};

void
ov_desktop_geom(const float anchor[3], float yaw, float pitch, const ov_desktop_cfg *c, float tex_aspect_h_over_w,
                ov_layer_geom *out);

/*! Same shape as ov_desktop_geom, but for a screen whose centre stays fixed
 *  at `center` while its orientation turns to face the wearer (follow_center
 *  billboard).  For a curved/cylinder screen the arc midpoint is kept at
 *  `center` and the cylinder axis is placed behind it along the facing yaw. */
void
ov_desktop_geom_at_center(const float center[3], float yaw, float pitch, const ov_desktop_cfg *c,
                          float tex_aspect_h_over_w, ov_layer_geom *out);