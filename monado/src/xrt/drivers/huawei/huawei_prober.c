// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Huawei VR Glass prober code.
 * @ingroup drv_huawei
 */

#include <stdio.h>
#include <stdlib.h>

#include "xrt/xrt_prober.h"

#include "util/u_debug.h"
#include "util/u_misc.h"

#include "huawei_interface.h"


/*
 *
 * When do we create the Huawei HMD.
 *
 * HUAWEI_DISABLE=1 turns this driver off and falls back to the simulated
 * headset. Default is on because this machine is meant to drive the Huawei
 * hardware.
 *
 */

DEBUG_GET_ONCE_BOOL_OPTION(huawei_disable, "HUAWEI_DISABLE", false)

/*!
 * @implements xrt_auto_prober
 */
struct huawei_prober
{
	struct xrt_auto_prober base;
};

//! @private @memberof huawei_prober
static inline struct huawei_prober *
huawei_prober(struct xrt_auto_prober *p)
{
	return (struct huawei_prober *)p;
}

//! @public @memberof huawei_prober
static void
huawei_prober_destroy(struct xrt_auto_prober *p)
{
	struct huawei_prober *hp = huawei_prober(p);

	free(hp);
}

//! @public @memberof huawei_prober
static int
huawei_prober_autoprobe(struct xrt_auto_prober *xap,
                        cJSON *attached_data,
                        bool no_hmds,
                        struct xrt_prober *xp,
                        struct xrt_device **out_xdevs)
{
	(void)xap;
	(void)attached_data;
	(void)xp;

	// Nothing to do when the caller is not looking for HMDs.
	if (no_hmds) {
		return 0;
	}

	if (debug_get_bool_option_huawei_disable()) {
		return 0;
	}

	out_xdevs[0] = huawei_hmd_create();
	int num = out_xdevs[0] != NULL ? 1 : 0;
	// Controllers exist when the 6DoF kit is plugged in, or when the optional
	// external 3DoF handheld helper (CF20) is enabled for this session. The
	// kit still wins at pose/input time when both are available.
	bool cf20 = huawei_cf20_enabled();
	fprintf(stderr, "HWRXPROBE: autoprobe called, hmd=%p num=%d kit=%d cf20=%d\n",
	        (void *)out_xdevs[0], num, (int)huawei_ctrl_kit_present(), (int)cf20);
	if (num > 0 && (huawei_ctrl_kit_present() || cf20)) {
		out_xdevs[num++] = huawei_ctrl_create(true);
		out_xdevs[num++] = huawei_ctrl_create(false);
	}

	return num;
}

struct xrt_auto_prober *
huawei_create_auto_prober(void)
{
	struct huawei_prober *hp = U_TYPED_CALLOC(struct huawei_prober);
	hp->base.name = "Huawei";
	hp->base.destroy = huawei_prober_destroy;
	hp->base.lelo_dallas_autoprobe = huawei_prober_autoprobe;

	return &hp->base;
}
