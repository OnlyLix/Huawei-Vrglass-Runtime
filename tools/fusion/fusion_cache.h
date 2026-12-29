// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Small persistent cache for backend reconnect hints (BLE address etc.).
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

//! Default cache path: %LOCALAPPDATA%\HuaweiXR\fusion_cache.txt, overridable
//! with HWRX_FUSION_CACHE (used by tests to redirect cache files to a temporary directory).
std::string
fusion_default_cache_path(void);

struct fusion_ble_entry
{
	uint64_t addr = 0;
	std::string name;
};

//! Load the archived BLE device list (old single-device files are accepted).
bool
fusion_cache_load_ble_list(const std::string &path, std::vector<fusion_ble_entry> *out);

//! Save the archived BLE device list (version=2, one "dev=addr|name" per line).
bool
fusion_cache_save_ble_list(const std::string &path, const std::vector<fusion_ble_entry> &list);

//! Legacy single-device helpers (first archived/only entry).
bool
fusion_cache_load_ble(const std::string &path, uint64_t *addr, std::string *name);

//! Legacy single-device save (replaces the archive with one entry).
bool
fusion_cache_save_ble(const std::string &path, uint64_t addr, const std::string &name);