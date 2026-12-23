// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Live runtime overrides shared between the compositor menu and the
 *         code that consumes them. See hwrx_tune.h.
 */

#include "hwrx_tune.h"

static volatile float g_ipd_m = 0.0f;

float
hwrx_tune_ipd_m(void)
{
	return g_ipd_m;
}

void
hwrx_tune_set_ipd_m(float ipd_m)
{
	g_ipd_m = (ipd_m > 0.0f) ? ipd_m : 0.0f;
}