// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
#include "fusion_profile.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace winrt::Windows::Data::Json;

namespace {

std::string
hstr(winrt::hstring const &s)
{
	return winrt::to_string(s);
}

uint32_t
role_from_string(const std::string &s)
{
	if (s == "left") return HWREXT_ROLE_LEFT;
	if (s == "right") return HWREXT_ROLE_RIGHT;
	if (s == "head") return HWREXT_ROLE_HEAD;
	if (s == "waist") return HWREXT_ROLE_WAIST;
	return HWREXT_ROLE_UNKNOWN;
}

uint32_t
source_from_string(const std::string &s)
{
	if (s == "cf20_ble") return HWREXT_SOURCE_CF20_BLE;
	if (s == "ble_hid") return HWREXT_SOURCE_BLE_HID;
	if (s == "xinput") return HWREXT_SOURCE_XINPUT;
	if (s == "raw_hid") return HWREXT_SOURCE_RAW_HID;
	if (s == "steamvr_tracker") return HWREXT_SOURCE_STEAMVR_TRACKER;
	return HWREXT_SOURCE_OTHER;
}

void
load_names(JsonObject const &root, device_profile *out)
{
	out->match_names.clear();
	if (!root.HasKey(L"match")) {
		return;
	}
	IJsonValue mv = root.Lookup(L"match");
	if (mv.ValueType() != JsonValueType::Object) {
		return;
	}
	JsonObject match = mv.GetObject();
	if (!match.HasKey(L"names")) {
		return;
	}
	IJsonValue nv = match.Lookup(L"names");
	if (nv.ValueType() != JsonValueType::Array) {
		return;
	}
	for (IJsonValue const &v : nv.GetArray()) {
		if (v.ValueType() == JsonValueType::String) {
			out->match_names.push_back(hstr(v.GetString()));
		}
	}
}

} // namespace

device_profile
profile_default_cf20(void)
{
	device_profile pf;
	pf.name = "cf20-default";
	pf.source_name = "cf20_ble";
	pf.source = HWREXT_SOURCE_CF20_BLE;
	pf.role = HWREXT_ROLE_RIGHT;
	pf.caps = HWREXT_CAP_BUTTONS | HWREXT_CAP_ORIENTATION;
	pf.match_names = {"testmotion", "huawei controller", "huawei cf20", "cf20"};
	pf.offset[0] = HWREXT_DEFAULT_OFF_RIGHT;
	pf.offset[1] = HWREXT_DEFAULT_OFF_UP;
	pf.offset[2] = HWREXT_DEFAULT_OFF_FORWARD;
	pf.deadzone = HWREXT_DEFAULT_DEADZONE;
	pf.button_action[0] = "trigger";
	pf.button_action[1] = "stick_click";
	pf.button_action[2] = "grip";
	pf.button_action[3] = "recenter";
	pf.button_action[4] = "system";
	pf.button_action[5] = "menu";
	return pf;
}

bool
profile_load_file(const std::string &path, device_profile *out, std::string *err)
{
	if (out == nullptr) {
		return false;
	}
	FILE *f = fopen(path.c_str(), "rb");
	if (f == nullptr) {
		if (err) *err = "cannot open profile file";
		return false;
	}
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (sz <= 0 || sz > 1024 * 1024) {
		fclose(f);
		if (err) *err = "profile file is empty or too large";
		return false;
	}
	std::string text((size_t)sz, '\0');
	size_t got = fread(&text[0], 1, (size_t)sz, f);
	fclose(f);
	text.resize(got);
	if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
	    (unsigned char)text[2] == 0xBF) {
		text.erase(0, 3);
	}

	device_profile pf;
	for (auto &a : pf.button_action) {
		a = "none";
	}
	try {
		JsonObject root = JsonObject::Parse(winrt::to_hstring(text));
		if (root.HasKey(L"name")) {
			pf.name = hstr(root.GetNamedString(L"name", winrt::to_hstring(pf.name.c_str())).c_str());
		}
		if (root.HasKey(L"role")) {
			pf.role = role_from_string(hstr(root.GetNamedString(L"role")));
		}
		if (root.HasKey(L"capabilities")) {
			pf.caps = 0;
			IJsonValue cv = root.Lookup(L"capabilities");
			if (cv.ValueType() == JsonValueType::Array) {
				for (IJsonValue const &v : cv.GetArray()) {
					if (v.ValueType() != JsonValueType::String) continue;
					std::string c = hstr(v.GetString());
					if (c == "buttons") pf.caps |= HWREXT_CAP_BUTTONS;
					else if (c == "orientation") pf.caps |= HWREXT_CAP_ORIENTATION;
					else if (c == "position") pf.caps |= HWREXT_CAP_POSITION;
				}
			}
		}
		if (root.HasKey(L"match")) {
			IJsonValue mv = root.Lookup(L"match");
			if (mv.ValueType() == JsonValueType::Object) {
				JsonObject match = mv.GetObject();
				if (match.HasKey(L"source")) {
					pf.source_name = hstr(match.GetNamedString(L"source"));
					pf.source = source_from_string(pf.source_name);
				}
			}
			load_names(root, &pf);
		}
		if (root.HasKey(L"fixed_offset_m")) {
			IJsonValue ov = root.Lookup(L"fixed_offset_m");
			if (ov.ValueType() == JsonValueType::Object) {
				JsonObject off = ov.GetObject();
				if (off.HasKey(L"right")) pf.offset[0] = (float)off.GetNamedNumber(L"right", pf.offset[0]);
				if (off.HasKey(L"up")) pf.offset[1] = (float)off.GetNamedNumber(L"up", pf.offset[1]);
				if (off.HasKey(L"forward")) pf.offset[2] = (float)off.GetNamedNumber(L"forward", pf.offset[2]);
			}
		}
		if (root.HasKey(L"deadzone")) {
			pf.deadzone = (float)root.GetNamedNumber(L"deadzone", pf.deadzone);
			if (pf.deadzone < 0.0f || pf.deadzone > 0.9f) pf.deadzone = HWREXT_DEFAULT_DEADZONE;
		}
		if (root.HasKey(L"buttons")) {
			IJsonValue bv = root.Lookup(L"buttons");
			if (bv.ValueType() == JsonValueType::Object) {
				JsonObject btns = bv.GetObject();
				for (auto const &kv : btns) {
					std::string key = hstr(kv.Key());
					char *end = nullptr;
					long idx = strtol(key.c_str(), &end, 10);
					if (end == key.c_str() || idx < 0 || idx >= 32) continue;
					IJsonValue v = kv.Value();
					if (v.ValueType() != JsonValueType::String) continue;
					pf.button_action[idx] = hstr(v.GetString());
				}
			}
		}
		if (root.HasKey(L"axes")) {
			IJsonValue av = root.Lookup(L"axes");
			if (av.ValueType() == JsonValueType::Object) {
				JsonObject axes = av.GetObject();
				if (axes.HasKey(L"invert_x")) pf.invert_x = axes.GetNamedBoolean(L"invert_x");
				if (axes.HasKey(L"invert_y")) pf.invert_y = axes.GetNamedBoolean(L"invert_y");
				if (axes.HasKey(L"swap_xy")) pf.swap_xy = axes.GetNamedBoolean(L"swap_xy");
			}
		}
		if (root.HasKey(L"imu")) {
			IJsonValue iv = root.Lookup(L"imu");
			if (iv.ValueType() == JsonValueType::Object) {
				JsonObject imu = iv.GetObject();
				if (imu.HasKey(L"order")) {
					IJsonValue v = imu.Lookup(L"order");
					if (v.ValueType() == JsonValueType::Array) {
						auto arr = v.GetArray();
						for (int i = 0; i < 4 && i < (int)arr.Size(); i++) {
							IJsonValue e = arr.GetAt((uint32_t)i);
							if (e.ValueType() == JsonValueType::Number) {
								int o = (int)e.GetNumber();
								if (o >= 0 && o < 4) pf.imu_order[i] = o;
							}
						}
					}
				}
				if (imu.HasKey(L"sign")) {
					IJsonValue v = imu.Lookup(L"sign");
					if (v.ValueType() == JsonValueType::Array) {
						auto arr = v.GetArray();
						for (int i = 0; i < 4 && i < (int)arr.Size(); i++) {
							IJsonValue e = arr.GetAt((uint32_t)i);
							if (e.ValueType() == JsonValueType::Number) {
								pf.imu_sign[i] = (float)e.GetNumber();
							}
						}
					}
				}
			}
		}
	} catch (winrt::hresult_error const &e) {
		if (err) *err = "JSON parse error: " + hstr(e.message());
		return false;
	} catch (std::exception const &e) {
		if (err) *err = std::string("profile error: ") + e.what();
		return false;
	}
	if (pf.name.empty()) {
		pf.name = "unnamed";
	}
	*out = pf;
	return true;
}

std::vector<std::string>
profile_list(const std::string &dir)
{
	std::vector<std::string> out;
	std::string mask = dir + "\\*.json";
	WIN32_FIND_DATAA fd;
	HANDLE h = FindFirstFileA(mask.c_str(), &fd);
	if (h == INVALID_HANDLE_VALUE) {
		return out;
	}
	do {
		if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
			out.push_back(dir + "\\" + fd.cFileName);
		}
	} while (FindNextFileA(h, &fd));
	FindClose(h);
	std::sort(out.begin(), out.end(), [](const std::string &a, const std::string &b) {
		std::string na = a.substr(a.find_last_of("\\/") + 1);
		std::string nb = b.substr(b.find_last_of("\\/") + 1);
		std::transform(na.begin(), na.end(), na.begin(), [](unsigned char c) { return (char)tolower(c); });
		std::transform(nb.begin(), nb.end(), nb.begin(), [](unsigned char c) { return (char)tolower(c); });
		return na < nb;
	});
	return out;
}

uint32_t
profile_map_buttons(const device_profile &pf, uint32_t phys_buttons, uint32_t *prev_phys, bool *want_recenter)
{
	uint32_t logical = 0;
	uint32_t prev = prev_phys ? *prev_phys : 0;
	for (int i = 0; i < 32; i++) {
		uint32_t bit = 1u << i;
		if ((phys_buttons & bit) == 0) {
			continue;
		}
		const std::string &a = pf.button_action[i];
		if (a == "trigger") logical |= HWREXT_LBTN_TRIGGER;
		else if (a == "grip") logical |= HWREXT_LBTN_GRIP;
		else if (a == "primary") logical |= HWREXT_LBTN_PRIMARY;
		else if (a == "secondary") logical |= HWREXT_LBTN_SECONDARY;
		else if (a == "stick_click") logical |= HWREXT_LBTN_STICK_CLICK;
		else if (a == "menu") logical |= HWREXT_LBTN_MENU;
		else if (a == "system") logical |= HWREXT_LBTN_SYSTEM;
		else if (a == "recenter") {
			if ((prev & bit) == 0 && want_recenter) {
				*want_recenter = true;
			}
		}
	}
	if (prev_phys) {
		*prev_phys = phys_buttons;
	}
	return logical;
}

void
profile_map_axes(const device_profile &pf, float dz, bool touching, const float in[2], float out[2])
{
	out[0] = out[1] = 0.0f;
	if (!touching) {
		return;
	}
	float x = in[0], y = in[1];
	if (pf.swap_xy) {
		float t = x;
		x = y;
		y = t;
	}
	if (pf.invert_x) x = -x;
	if (pf.invert_y) y = -y;
	float r = std::sqrt(x * x + y * y);
	if (dz < 0.0f) dz = 0.0f;
	if (dz > 0.9f) dz = 0.9f;
	if (r <= dz || r <= 1e-6f) {
		return;
	}
	float k = (r - dz) / (r * (1.0f - dz));
	out[0] = std::max(-1.0f, std::min(1.0f, x * k));
	out[1] = std::max(-1.0f, std::min(1.0f, y * k));
}

void
profile_map_quat(const device_profile &pf, const float in[4], float out[4])
{
	float q[4];
	for (int i = 0; i < 4; i++) {
		int src = pf.imu_order[i];
		if (src < 0 || src > 3) src = i;
		q[i] = pf.imu_sign[i] * in[src];
	}
	float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
	if (n > 1e-6f) {
		for (int i = 0; i < 4; i++) out[i] = q[i] / n;
	} else {
		out[0] = out[1] = out[2] = 0.0f;
		out[3] = 1.0f;
	}
}