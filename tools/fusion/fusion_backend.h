// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Backend interface: transport-specific code produces a normalized raw
 *        report; the dispatcher owns shm, profiles, mapping and recenter.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "fusion_profile.h"

struct ext_raw_report
{
	bool connected = false;
	uint32_t source = HWREXT_SOURCE_NONE;
	std::string id;   //!< Stable backend device id, e.g. "cf20".
	std::string name; //!< Advertised name.

	//! Physical button bitmask (bit i = physical button i; profile maps it).
	uint32_t buttons = 0;
	uint32_t packet_count = 0;
	//! Raw trigger value 0..1 (digital buttons: 0 or 1).
	float trigger = 0.0f;
	bool touching = false;
	//! Normalized axes -1..1 before deadzone / profile shaping.
	float pad[2] = {0.0f, 0.0f};

	//! Absolute orientation in OpenXR axes (x,y,z,w), before profile IMU remap.
	bool quat_valid = false;
	float quat_xyzw[4] = {0.0f, 0.0f, 0.0f, 1.0f};

	//! Standard GATT battery percentage, -1 = unsupported/not yet read.
	int32_t battery_percent = -1;
};

class fusion_backend
{
public:
	virtual ~fusion_backend() = default;
	virtual const char *name() const = 0;
	virtual uint32_t source() const = 0;
	//! Dispatch a new active profile (used for scan matching etc.).
	virtual void set_profile(const device_profile &pf) { (void)pf; }
	//! Run until stop is set, calling publish() at the device sample rate.
	virtual void
	run(const std::atomic<bool> &stop, const std::function<void(const ext_raw_report &)> &publish) = 0;
};

//! Dispatcher shared memory (implemented in hwrx-fusion.cpp). Backends use
//! connect_req/forget_req from the control centre; may be null in unit tests.
hwrx_ext_shm *
fusion_shm(void);

//! Backend registry: add new transports by adding a factory here.
std::unique_ptr<fusion_backend>
make_cf20_backend(void);

std::unique_ptr<fusion_backend>
make_xinput_backend(void);