// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Live runtime overrides shared between the compositor menu and the
 *         code that consumes them. See hwrx_tune.h.
 */

#include "hwrx_tune.h"

static volatile float g_ipd_m = 0.0f;
static volatile int g_seated_app = 0;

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

bool
hwrx_tune_seated_app(void)
{
	return g_seated_app != 0;
}

void
hwrx_tune_set_seated_app(bool active)
{
	g_seated_app = active ? 1 : 0;
}