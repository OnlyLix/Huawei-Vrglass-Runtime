// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
#include "fusion_cache.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

void
ensure_parent_dir(const std::string &path)
{
	size_t pos = path.find_last_of("\\/");
	if (pos == std::string::npos || pos == 0) {
		return;
	}
	std::string dir = path.substr(0, pos);
	// Create the final component (usually ...\HuaweiXR); parent normally exists.
	CreateDirectoryA(dir.c_str(), nullptr);
}

void
trim_eol(std::string &s)
{
	while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) {
		s.pop_back();
	}
}

} // namespace

std::string
fusion_default_cache_path(void)
{
	char buf[512] = {0};
	size_t len = 0;
	if (getenv_s(&len, buf, sizeof(buf), "HWRX_FUSION_CACHE") == 0 && len > 0 && buf[0] != '\0') {
		return std::string(buf);
	}
	char base[512] = {0};
	DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", base, (DWORD)sizeof(base));
	if (n > 0 && n < sizeof(base)) {
		return std::string(base) + "\\HuaweiXR\\fusion_cache.txt";
	}
	return std::string("fusion_cache.txt");
}

bool
fusion_cache_load_ble_list(const std::string &path, std::vector<fusion_ble_entry> *out)
{
	if (out == nullptr) return false;
	out->clear();
	FILE *f = fopen(path.c_str(), "rb");
	if (f == nullptr) return false;
	char line[512];
	uint64_t pending_addr = 0;
	std::string pending_name;
	auto add_entry = [&](uint64_t a, const std::string &nm) {
		if (a == 0) return;
		for (auto &e : *out) {
			if (e.addr == a) {
				if (!nm.empty()) e.name = nm;
				return;
			}
		}
		fusion_ble_entry e;
		e.addr = a;
		e.name = nm;
		out->push_back(e);
	};
	while (fgets(line, sizeof(line), f) != nullptr) {
		std::string s(line);
		trim_eol(s);
		if (s.rfind("dev=", 0) == 0) {
			/* v2: dev=<hex addr>|<name> */
			std::string rest = s.substr(4);
			size_t bar = rest.find('|');
			std::string hex = bar == std::string::npos ? rest : rest.substr(0, bar);
			std::string nm = bar == std::string::npos ? std::string() : rest.substr(bar + 1);
			char *end = nullptr;
			unsigned long long v = strtoull(hex.c_str(), &end, 16);
			if (end != hex.c_str()) add_entry((uint64_t)v, nm);
		} else if (s.rfind("addr=", 0) == 0) {
			/* Legacy single-device format: addr=... / name=... pairs. */
			const char *hex = s.c_str() + 5;
			char *end = nullptr;
			unsigned long long v = strtoull(hex, &end, 16);
			if (end != hex) {
				if (pending_addr != 0) add_entry(pending_addr, pending_name);
				pending_addr = (uint64_t)v;
				pending_name.clear();
			}
		} else if (s.rfind("name=", 0) == 0 && pending_addr != 0) {
			pending_name = s.substr(5);
		}
	}
	if (pending_addr != 0) add_entry(pending_addr, pending_name);
	fclose(f);
	return !out->empty();
}

bool
fusion_cache_save_ble_list(const std::string &path, const std::vector<fusion_ble_entry> &list)
{
	ensure_parent_dir(path);
	FILE *f = fopen(path.c_str(), "wb");
	if (f == nullptr) return false;
	fprintf(f, "version=2\n");
	for (auto const &e : list) {
		if (e.addr == 0) continue;
		fprintf(f, "dev=%012llx|%s\n", (unsigned long long)e.addr, e.name.c_str());
	}
	bool ok = fflush(f) == 0;
	fclose(f);
	return ok;
}

bool
fusion_cache_load_ble(const std::string &path, uint64_t *addr, std::string *name)
{
	if (addr == nullptr) return false;
	*addr = 0;
	if (name) name->clear();
	std::vector<fusion_ble_entry> list;
	if (!fusion_cache_load_ble_list(path, &list) || list.empty()) return false;
	*addr = list.front().addr;
	if (name) *name = list.front().name;
	return true;
}

bool
fusion_cache_save_ble(const std::string &path, uint64_t addr, const std::string &name)
{
	std::vector<fusion_ble_entry> list;
	fusion_ble_entry e;
	e.addr = addr;
	e.name = name;
	if (addr != 0) list.push_back(e);
	return fusion_cache_save_ble_list(path, list);
}