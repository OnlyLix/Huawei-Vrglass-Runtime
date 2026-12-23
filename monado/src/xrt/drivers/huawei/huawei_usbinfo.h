// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  OS-level USB identification for the Huawei VR Glass (CV10) and the
 *         6DoF kit. Used by the runtime as the fallback source for the device
 *         serial and the USB device release, because the vendor OpenVR
 *         property stream never writes those two (P1-2 / P5-3).
 * @ingroup drv_huawei
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

struct hw_usb_ids
{
	//! HID serial number string of the HUAWEI GLASS CV10 interface.
	char serial[64];
	//! USB bcdDevice release (REV_xxxx from the composite hardware id), e.g. "0200".
	char fw_rev[16];
	//! HID serial number string of the 6DoF Gaming Kit camera.
	char kit_serial[64];
	bool has_serial;
	bool has_fw;
	bool has_kit;
};

/*!
 * Query the USB HID and USB device tree for the headset identity.
 * Returns true when at least one of the fields was filled.
 */
bool
hw_usb_query_ids(struct hw_usb_ids *out);

#ifdef __cplusplus
}
#endif