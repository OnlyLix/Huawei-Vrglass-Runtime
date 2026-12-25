// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
// Offline test for the fusion reconnect cache (no BLE needed).
#include <cstdio>
#include <string>

#include "fusion_cache.h"

int
main(void)
{
	int fail = 0;
	std::string path = "obj\\test\\fusion_cache_test.txt";
	std::remove(path.c_str());

	uint64_t addr = 0;
	std::string name = "old";
	if (fusion_cache_load_ble(path, &addr, &name)) {
		fprintf(stderr, "FAIL: missing cache should not load\n");
		fail++;
	}

	if (!fusion_cache_save_ble(path, 0x0011223344ABULL, "HUAWEI CF20")) {
		fprintf(stderr, "FAIL: save cache\n");
		fail++;
	}
	addr = 0;
	name.clear();
	if (!fusion_cache_load_ble(path, &addr, &name) || addr != 0x0011223344ABULL ||
	    name != "HUAWEI CF20") {
		fprintf(stderr, "FAIL: cache roundtrip addr=%llx name='%s'\n",
		        (unsigned long long)addr, name.c_str());
		fail++;
	}
	if (!fusion_cache_save_ble(path, 0x0000000000FFULL, "rebound name")) {
		fprintf(stderr, "FAIL: overwrite cache\n");
		fail++;
	}
	if (!fusion_cache_load_ble(path, &addr, &name) || addr != 0xFFULL || name != "rebound name") {
		fprintf(stderr, "FAIL: overwrite roundtrip\n");
		fail++;
	}
	std::remove(path.c_str());
	printf(fail == 0 ? "fusion cache tests: ALL PASS\n" : "fusion cache tests: %d FAIL\n", fail);
	return fail == 0 ? 0 : 1;
}