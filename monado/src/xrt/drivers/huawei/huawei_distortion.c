// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Lens pre-distortion model for the Huawei VR Glass panel.
 * @ingroup drv_huawei
 */

#include "huawei_distortion.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/*
 *
 * Distortion
 *
 * The four coefficients below were read straight out of the original vendor
 * driver (driver_HuaweiVR.dll, .rdata RVA 0x47640) by static extraction, see
 * docs/记录-畸变参数-20261219.md. Nothing here is invented.
 *
 *   scale(rn) = k0 + k1*rn^2 + k2*rn^4 + k3*rn^6
 *
 * rn is the radius normalised so that rn == 1 in the corner of the view. The
 * output coordinate is p * scale, i.e. the image is pulled out towards the
 * edges, which is the pre-distortion a barrel lens needs to look straight.
 *
 * Everything can be retuned without a rebuild:
 *   HUAWEI_DIST_K="0.9876,0.205,-0.165,0.315"  replace the four coefficients
 *   HUAWEI_DIST_GAIN=1.0                      extra global strength
 *   HUAWEI_DIST_OFF=1                         disable, straight passthrough
 */
static float hw_dist_k[4] = {0.9876f, 0.205f, -0.165f, 0.315f};

// ---------------------------------------------------------------------------
// Factory mesh model.
//
// Reverse engineered from HWVR::HallidayDistortMesh::CalcuDistortMesh in
// hwvr_api.dll (image base 0x180000000): the constructor at RVA 0x4980 writes
// three identical sets of six radial coefficients (R/G/B), a per channel
// normalisation (0x18.., 0x17..) and a half extent of 0.0384. The per vertex
// code at RVA 0x4CA0 then does, with t = (2u-1, 2v-1):
//
//   sc  = (0.0384 * 0.5) / d_ch
//   r   = sc * |t|
//   k   = poly(r) / poly(1)                 poly = c0 + c1 r^2 + ... + c5 r^10
//   out = 0.5 + 0.5 * k * sc * t
//
// poly(1) is what the constructor stores at +0x110 / +0x114 / +0x118 and what
// the code divides by, so the mapping is normalised at r == 1.
// ---------------------------------------------------------------------------
static float hw_dist_c[6] = {0.99896f, 0.36990f, -0.48527f, 2.30600f, -3.27699f, 1.60400f};
static const float hw_dist_den[3] = {0.0180864f, 0.0179955f, 0.0178780f};
static const float hw_dist_half = 0.0192f; // 0.5 * 0.0384, half of the vendor extent
static float hw_dist_sum = 0.0f;           // poly(1), computed once

static float hw_dist_gain_l = 1.0f;
static float hw_dist_gain_r = 1.0f;
static float hw_dist_edge = 0.0f;

// Dispersion, straight from the vendor .rdata as well.
static float hw_ca_k[4] = {-0.003f, -0.0079f, 0.0056f, 0.0078f};
static float hw_ca_sign = 1.0f;
static bool hw_ca_l = false;
static bool hw_ca_r = false;

static bool hw_dist_on = true;
static bool hw_dist_env_done = false;

void
hw_dist_read_env(void)
{
	char buf[128];
	size_t len = 0;
	const char *p = NULL;

	if (hw_dist_env_done) {
		return;
	}
	hw_dist_env_done = true;

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_DIST_K") == 0 && len > 0) {
		p = buf;
		for (int i = 0; i < 6; i++) {
			char *end = NULL;
			float val = strtof(p, &end);
			if (end == p) {
				break;
			}
			hw_dist_c[i] = val;
			hw_dist_sum = 0.0f;
			p = end;
			if (*p == ',' || *p == ';' || *p == ' ') {
				p++;
			}
		}
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_DIST_GAIN") == 0 && len > 0) {
		// Single value first, per eye values can override it below.
		hw_dist_gain_l = strtof(buf, NULL);
		hw_dist_gain_r = hw_dist_gain_l;
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_DIST_GAIN_L") == 0 && len > 0) {
		hw_dist_gain_l = strtof(buf, NULL);
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_DIST_GAIN_R") == 0 && len > 0) {
		hw_dist_gain_r = strtof(buf, NULL);
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_DIST_EDGE") == 0 && len > 0) {
		hw_dist_edge = strtof(buf, NULL);
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_DIST_OFF") == 0 && len > 0) {
		hw_dist_on = atoi(buf) == 0;
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_CA_L") == 0 && len > 0) {
		hw_ca_l = atoi(buf) != 0;
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_CA_R") == 0 && len > 0) {
		hw_ca_r = atoi(buf) != 0;
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_CA_SIGN") == 0 && len > 0) {
		hw_ca_sign = strtof(buf, NULL);
	}

	if (getenv_s(&len, buf, sizeof(buf), "HUAWEI_CA_K") == 0 && len > 0) {
		p = buf;
		for (int i = 0; i < 4; i++) {
			char *end = NULL;
			float val = strtof(p, &end);
			if (end == p) {
				break;
			}
			hw_ca_k[i] = val;
			p = end;
			if (*p == ',' || *p == ';' || *p == ' ') {
				p++;
			}
		}
	}
}

xrt_result_t
hw_compute_distortion(struct xrt_device *xdev, uint32_t view, float u, float v, struct xrt_uv_triplet *out_result)
{
	(void)xdev;

	struct xrt_vec2 tc;

	if (!hw_dist_on) {
		tc.x = u;
		tc.y = v;
		out_result->r = tc;
		out_result->g = tc;
		out_result->b = tc;
		return XRT_SUCCESS;
	}

	// Normalised image plane position, -1..1 on both axes.
	float x = u * 2.0f - 1.0f;
	float y = v * 2.0f - 1.0f;
	float rr = sqrtf(x * x + y * y);

	// Per eye, so two strengths can be compared side by side in the headset.
	float gain = (view == 0) ? hw_dist_gain_l : hw_dist_gain_r;

	if (hw_dist_sum <= 0.0f) {
		float s = hw_dist_c[0];
		for (int i = 1; i < 6; i++) {
			s += hw_dist_c[i];
		}
		hw_dist_sum = (s != 0.0f) ? s : 1.0f;
	}

	struct xrt_vec2 ch[3];
	for (int c = 0; c < 3; c++) {
		// Same three steps as the vendor loop: scale the screen position by
		// half extent / channel normalisation, evaluate the radial polynomial,
		// then normalise by poly(1).
		float sc = hw_dist_half / hw_dist_den[c];
		float r2 = (sc * rr) * (sc * rr);
		if (r2 > 9.0f) {
			r2 = 9.0f; // keep the r^10 term finite far outside the panel
		}
		float poly = hw_dist_c[5];
		poly = poly * r2 + hw_dist_c[4];
		poly = poly * r2 + hw_dist_c[3];
		poly = poly * r2 + hw_dist_c[2];
		poly = poly * r2 + hw_dist_c[1];
		poly = poly * r2 + hw_dist_c[0];

		float k = poly / hw_dist_sum;
		k = 1.0f + gain * (k - 1.0f); // gain 1.0 == factory curve

		ch[c].x = (x * sc * k) * 0.5f + 0.5f;
		ch[c].y = (y * sc * k) * 0.5f + 0.5f;
	}

	tc = ch[1];

	if (hw_ca_l || hw_ca_r) {
		// Legacy extra dispersion, off by default.
		bool ca = (view == 0) ? hw_ca_l : hw_ca_r;
		if (ca) {
			float rn2 = (x * x + y * y) * 0.5f;
			float mr = 1.0f + hw_ca_sign * (hw_ca_k[0] * rn2 + hw_ca_k[1] * rn2 * rn2);
			float mb = 1.0f + hw_ca_sign * (hw_ca_k[2] * rn2 + hw_ca_k[3] * rn2 * rn2);
			ch[0].x = (x * mr) * 0.5f + 0.5f;
			ch[0].y = (y * mr) * 0.5f + 0.5f;
			ch[2].x = (x * mb) * 0.5f + 0.5f;
			ch[2].y = (y * mb) * 0.5f + 0.5f;
		}
	}

	out_result->r = ch[0];
	out_result->g = tc;
	out_result->b = ch[2];

	return XRT_SUCCESS;
}


void
hw_dist_get_info(struct hw_dist_info *out)
{
	out->enabled = hw_dist_on;
	for (int i = 0; i < 6; i++) {
		out->c[i] = hw_dist_c[i];
	}
	out->gain_l = hw_dist_gain_l;
	out->gain_r = hw_dist_gain_r;
}
