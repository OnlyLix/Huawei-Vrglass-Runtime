// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief OpenXR API Layer discovery, compatibility pre-check, toggling and
 *        per-application environment builder.
 *
 * Pure ASCII on purpose (MSVC code page 936).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "hwrx_layer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <string>

/* Must match EXTENSIONS in
 * monado/src/xrt/state_trackers/oxr/extension_support/oxr_extension_support.py.
 * Keep sorted the same way (KHR, EXT, experimental). */
static const char *g_runtime_exts[] = {
    "XR_KHR_binding_modification",
    "XR_KHR_composition_layer_color_scale_bias",
    "XR_KHR_composition_layer_cylinder",
    "XR_KHR_composition_layer_depth",
    "XR_KHR_composition_layer_equirect2",
    "XR_KHR_D3D11_enable",
    "XR_KHR_D3D12_enable",
    "XR_KHR_extended_struct_name_lengths",
    "XR_KHR_generic_controller",
    "XR_KHR_locate_spaces",
    "XR_KHR_maintenance1",
    "XR_KHR_visibility_mask",
    "XR_KHR_vulkan_enable",
    "XR_KHR_vulkan_enable2",
    "XR_KHR_vulkan_swapchain_format_list",
    "XR_KHR_win32_convert_performance_counter_time",
    "XR_EXT_active_action_set_priority",
    "XR_EXT_enumerate_swapchain_formats2",
    "XR_EXT_local_floor",
    "XR_EXT_user_presence",
    "XR_EXT_view_configuration_views_change",
    "XR_EXT_debug_utils", /* advertised by release builds; see README 24 项 */
    "XR_EXTX_overlay",
    "XR_MNDX_system_buttons",
    NULL,
};

static bool
runtime_has_ext(const char *name)
{
	for (int i = 0; g_runtime_exts[i] != NULL; i++) {
		if (_stricmp(g_runtime_exts[i], name) == 0) {
			return true;
		}
	}
	return false;
}

/* ------------------------------------------------------------ string utils */

static std::wstring
utf8_to_wide(const char *s)
{
	if (s == NULL) {
		return std::wstring();
	}
	int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
	if (n <= 0) {
		return std::wstring();
	}
	std::wstring w((size_t)n - 1, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
	return w;
}

static std::string
wide_to_utf8(const wchar_t *s)
{
	if (s == NULL) {
		return std::string();
	}
	int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
	if (n <= 0) {
		return std::string();
	}
	std::string o((size_t)n - 1, '\0');
	WideCharToMultiByte(CP_UTF8, 0, s, -1, &o[0], n, NULL, NULL);
	return o;
}

static void
copy_str(char *dst, size_t cap, const std::string &s)
{
	if (dst == NULL || cap == 0) {
		return;
	}
	size_t n = s.size() < cap - 1 ? s.size() : cap - 1;
	memcpy(dst, s.data(), n);
	dst[n] = '\0';
}

static std::string
lower_ascii(const std::string &s)
{
	std::string o = s;
	for (size_t i = 0; i < o.size(); i++) {
		char c = o[i];
		if (c >= 'A' && c <= 'Z') {
			o[i] = (char)(c - 'A' + 'a');
		}
	}
	return o;
}

static std::string
base_name(const std::string &p)
{
	size_t pos = p.find_last_of("\\/");
	return pos == std::string::npos ? p : p.substr(pos + 1);
}

static std::string
dir_name(const std::string &p)
{
	size_t pos = p.find_last_of("\\/");
	return pos == std::string::npos ? std::string(".") : p.substr(0, pos);
}

static bool
path_exists(const std::string &p)
{
	std::wstring w = utf8_to_wide(p.c_str());
	if (w.empty()) {
		return false;
	}
	DWORD a = GetFileAttributesW(w.c_str());
	return a != INVALID_FILE_ATTRIBUTES;
}

/* Detect 32-bit x86 layer DLLs so the 64-bit runtime does not advertise them
 * as compatible. Unknown/unreadable files are not flagged (keeps minimal test
 * fixtures and %ENV% paths working). */
static bool
dll_is_x86(const std::string &p)
{
	if (p.empty() || p.find('%') != std::string::npos) {
		return false;
	}
	std::wstring w = utf8_to_wide(p.c_str());
	HANDLE h = CreateFileW(w.c_str(), GENERIC_READ,
	                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
	                       FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		return false;
	}
	unsigned char buf[4096];
	DWORD rd = 0;
	BOOL ok = ReadFile(h, buf, sizeof(buf), &rd, NULL);
	CloseHandle(h);
	if (!ok || rd < 0x40 || buf[0] != 'M' || buf[1] != 'Z') {
		return false;
	}
	DWORD pe = 0;
	memcpy(&pe, buf + 0x3C, sizeof(pe));
	if (pe + 6 > rd) {
		return false;
	}
	if (buf[pe] != 'P' || buf[pe + 1] != 'E' || buf[pe + 2] != 0 || buf[pe + 3] != 0) {
		return false;
	}
	WORD machine = 0;
	memcpy(&machine, buf + pe + 4, sizeof(machine));
	return machine == 0x014c; /* IMAGE_FILE_MACHINE_I386 */
}

static std::string
join_path(const std::string &dir, const std::string &leaf)
{
	if (dir.empty()) {
		return leaf;
	}
	char last = dir[dir.size() - 1];
	if (last == '\\' || last == '/') {
		return dir + leaf;
	}
	return dir + "\\" + leaf;
}

/* --------------------------------------------------------------- mini JSON */

struct JVal
{
	enum Type { NUL, BOOL, NUM, STR, ARR, OBJ } type = NUL;
	std::string s;
	double num = 0;
	bool b = false;
	std::vector<JVal> arr;
	std::vector<std::pair<std::string, JVal>> obj;

	const JVal *get(const char *key) const
	{
		if (type != OBJ) {
			return NULL;
		}
		for (size_t i = 0; i < obj.size(); i++) {
			if (obj[i].first == key) {
				return &obj[i].second;
			}
		}
		return NULL;
	}
};

struct JParser
{
	const char *p;
	const char *end;
	bool ok = true;

	void ws()
	{
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
			p++;
		}
	}

	bool lit(const char *s)
	{
		size_t n = strlen(s);
		if ((size_t)(end - p) < n || strncmp(p, s, n) != 0) {
			return false;
		}
		p += n;
		return true;
	}

	static void put_utf8(std::string &o, unsigned cp)
	{
		if (cp < 0x80) {
			o.push_back((char)cp);
		} else if (cp < 0x800) {
			o.push_back((char)(0xC0 | (cp >> 6)));
			o.push_back((char)(0x80 | (cp & 0x3F)));
		} else if (cp < 0x10000) {
			o.push_back((char)(0xE0 | (cp >> 12)));
			o.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
			o.push_back((char)(0x80 | (cp & 0x3F)));
		} else {
			o.push_back((char)(0xF0 | (cp >> 18)));
			o.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
			o.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
			o.push_back((char)(0x80 | (cp & 0x3F)));
		}
	}

	std::string str()
	{
		std::string o;
		if (p >= end || *p != '"') {
			ok = false;
			return o;
		}
		p++;
		while (p < end && *p != '"') {
			unsigned char c = (unsigned char)*p++;
			if (c != '\\') {
				o.push_back((char)c);
				continue;
			}
			if (p >= end) {
				ok = false;
				break;
			}
			char e = *p++;
			switch (e) {
			case '"': o.push_back('"'); break;
			case '\\': o.push_back('\\'); break;
			case '/': o.push_back('/'); break;
			case 'b': o.push_back('\b'); break;
			case 'f': o.push_back('\f'); break;
			case 'n': o.push_back('\n'); break;
			case 'r': o.push_back('\r'); break;
			case 't': o.push_back('\t'); break;
			case 'u': {
				if (end - p < 4) {
					ok = false;
					return o;
				}
				unsigned cp = 0;
				for (int i = 0; i < 4; i++) {
					char h = *p++;
					cp <<= 4;
					if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
					else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
					else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
					else { ok = false; return o; }
				}
				put_utf8(o, cp);
				break;
			}
			default: ok = false; return o;
			}
		}
		if (p >= end || *p != '"') {
			ok = false;
			return o;
		}
		p++;
		return o;
	}

	JVal value(int depth = 0)
	{
		JVal v;
		ws();
		if (p >= end || depth > 40) {
			ok = false;
			return v;
		}
		char c = *p;
		if (c == '{') {
			v.type = JVal::OBJ;
			p++;
			ws();
			if (p < end && *p == '}') {
				p++;
				return v;
			}
			while (ok && p < end) {
				ws();
				std::string k = str();
				ws();
				if (p >= end || *p != ':') {
					ok = false;
					break;
				}
				p++;
				JVal child = value(depth + 1);
				v.obj.push_back(std::make_pair(k, child));
				ws();
				if (p < end && *p == ',') {
					p++;
					continue;
				}
				if (p < end && *p == '}') {
					p++;
					return v;
				}
				ok = false;
			}
			ok = false;
			return v;
		}
		if (c == '[') {
			v.type = JVal::ARR;
			p++;
			ws();
			if (p < end && *p == ']') {
				p++;
				return v;
			}
			while (ok && p < end) {
				v.arr.push_back(value(depth + 1));
				ws();
				if (p < end && *p == ',') {
					p++;
					continue;
				}
				if (p < end && *p == ']') {
					p++;
					return v;
				}
				ok = false;
			}
			ok = false;
			return v;
		}
		if (c == '"') {
			v.type = JVal::STR;
			v.s = str();
			return v;
		}
		if (lit("true")) {
			v.type = JVal::BOOL;
			v.b = true;
			return v;
		}
		if (lit("false")) {
			v.type = JVal::BOOL;
			v.b = false;
			return v;
		}
		if (lit("null")) {
			v.type = JVal::NUL;
			return v;
		}
		if (c == '-' || (c >= '0' && c <= '9')) {
			char *ep = NULL;
			v.type = JVal::NUM;
			v.num = strtod(p, &ep);
			if (ep == p) {
				ok = false;
			} else {
				p = ep;
			}
			return v;
		}
		ok = false;
		return v;
	}
};

static bool
parse_json(const std::string &text, JVal &out)
{
	JParser jp;
	jp.p = text.c_str();
	jp.end = text.c_str() + text.size();
	if (text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
	    (unsigned char)text[2] == 0xBF) {
		jp.p += 3;
	}
	out = jp.value(0);
	return jp.ok;
}

static std::string
read_text_file(const std::string &path)
{
	std::wstring w = utf8_to_wide(path.c_str());
	FILE *f = NULL;
	if (_wfopen_s(&f, w.c_str(), L"rb") != 0 || f == NULL) {
		return std::string();
	}
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (n <= 0 || n > 4 * 1024 * 1024) {
		fclose(f);
		return std::string();
	}
	std::string o((size_t)n, '\0');
	size_t rd = fread(&o[0], 1, (size_t)n, f);
	fclose(f);
	o.resize(rd);
	return o;
}

/* --------------------------------------------------------------- registry */

static std::string
reg_root()
{
	char buf[512];
	DWORD n = GetEnvironmentVariableA("HWRX_LAYER_REG_ROOT", buf, sizeof(buf));
	if (n > 0 && n < sizeof(buf)) {
		return std::string(buf, n);
	}
	return std::string("SOFTWARE\\Khronos\\OpenXR\\1\\ApiLayers");
}

static HKEY
hive_handle(int hive)
{
	return hive == 1 ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
}

static const char *
hive_name(int hive)
{
	return hive == 1 ? "HKCU" : "HKLM";
}

static std::vector<std::string>
collect_ext_names(const JVal *v)
{
	std::vector<std::string> out;
	if (v == NULL || v->type != JVal::ARR) {
		return out;
	}
	for (size_t i = 0; i < v->arr.size(); i++) {
		const JVal &e = v->arr[i];
		if (e.type == JVal::STR) {
			out.push_back(e.s);
		} else if (e.type == JVal::OBJ) {
			const JVal *n = e.get("name");
			if (n != NULL && n->type == JVal::STR) {
				out.push_back(n->s);
			}
		}
	}
	return out;
}

static void
append_exts(std::string &dst, const std::vector<std::string> &src)
{
	for (size_t i = 0; i < src.size(); i++) {
		if (src[i].empty()) {
			continue;
		}
		if (!dst.empty()) {
			dst += ", ";
		}
		dst += src[i];
	}
}

static void
fill_from_manifest(struct HwrxLayerInfo *li, const std::string &manifest, std::string &json_text)
{
	copy_str(li->manifest, sizeof(li->manifest), manifest);
	std::string mdir = dir_name(manifest);
	JVal root;
	if (!parse_json(json_text, root) || root.type != JVal::OBJ) {
		li->compatible = 0;
		copy_str(li->status, sizeof(li->status), "manifest JSON parse failed");
		return;
	}
	const JVal *layer = root.get("api_layer");
	if (layer == NULL || layer->type != JVal::OBJ) {
		li->compatible = 0;
		copy_str(li->status, sizeof(li->status), "missing api_layer object");
		return;
	}
	const JVal *name = layer->get("name");
	const JVal *desc = layer->get("description");
	const JVal *lib = layer->get("library_path");
	if (name != NULL && name->type == JVal::STR) {
		copy_str(li->name, sizeof(li->name), name->s);
	}
	if (desc != NULL && desc->type == JVal::STR) {
		copy_str(li->desc, sizeof(li->desc), desc->s);
	}
	std::string lib_full;
	if (lib != NULL && lib->type == JVal::STR) {
		lib_full = lib->s;
		/* Some manifests use forward slashes or a relative path. */
		for (size_t i = 0; i < lib_full.size(); i++) {
			if (lib_full[i] == '/') {
				lib_full[i] = '\\';
			}
		}
		if (lib_full.find('%') == std::string::npos && !path_exists(lib_full)) {
			/* Relative to the manifest directory. */
			std::string rel = join_path(mdir, lib_full);
			if (path_exists(rel)) {
				lib_full = rel;
			}
		}
	}
	copy_str(li->lib_path, sizeof(li->lib_path), lib_full);

	std::vector<std::string> provided;
	std::vector<std::string> ip = collect_ext_names(layer->get("instance_extensions"));
	std::vector<std::string> dp = collect_ext_names(layer->get("device_extensions"));
	provided.insert(provided.end(), ip.begin(), ip.end());
	provided.insert(provided.end(), dp.begin(), dp.end());
	std::string exts;
	append_exts(exts, provided);
	copy_str(li->exts, sizeof(li->exts), exts);

	std::vector<std::string> req;
	const char *req_keys[] = {"required_extensions", "requires", "runtime_extensions", NULL};
	for (int k = 0; req_keys[k] != NULL; k++) {
		std::vector<std::string> r = collect_ext_names(layer->get(req_keys[k]));
		req.insert(req.end(), r.begin(), r.end());
	}
	std::string missing;
	for (size_t i = 0; i < req.size(); i++) {
		if (!runtime_has_ext(req[i].c_str())) {
			if (!missing.empty()) {
				missing += ", ";
			}
			missing += req[i];
		}
	}

	bool lib_ok = true;
	if (lib_full.empty()) {
		lib_ok = false;
	} else if (lib_full.find('%') == std::string::npos && !path_exists(lib_full)) {
		lib_ok = false;
	}
	/* The OpenXR loader silently skips an implicit layer whose manifest has
	 * no disable_environment string, so flag it before the user enables it. */
	const JVal *dis = layer->get("disable_environment");
	bool has_disable_env = dis != NULL && dis->type == JVal::STR && !dis->s.empty();
	li->has_disable_env = has_disable_env ? 1 : 0;
	if (has_disable_env) {
		copy_str(li->disable_env, sizeof(li->disable_env), dis->s);
	}
	if (!lib_ok) {
		li->compatible = 0;
		copy_str(li->status, sizeof(li->status), "incompatible: layer DLL not found");
	} else if (dll_is_x86(lib_full)) {
		li->is_x86 = 1;
		li->compatible = 0;
		copy_str(li->status, sizeof(li->status),
		         "incompatible: 32-bit (x86) layer DLL, 64-bit runtime cannot load it");
	} else if (li->implicit && !has_disable_env) {
		li->compatible = 0;
		copy_str(li->status, sizeof(li->status),
		         "incompatible: implicit manifest missing disable_environment");
	} else if (!missing.empty()) {
		li->compatible = 0;
		std::string st = "incompatible: runtime lacks " + missing;
		copy_str(li->status, sizeof(li->status), st);
	} else {
		li->compatible = 1;
		if (req.empty()) {
			copy_str(li->status, sizeof(li->status), "compatible (no extra runtime dependency)");
		} else {
			copy_str(li->status, sizeof(li->status), "compatible");
		}
	}
}

static bool
list_has_manifest(const struct HwrxLayerList *list, const std::string &manifest)
{
	std::string lm = lower_ascii(manifest);
	for (int i = 0; i < list->count; i++) {
		if (lower_ascii(list->items[i].manifest) == lm) {
			return true;
		}
	}
	return false;
}

static bool
list_has_name(const struct HwrxLayerList *list, const std::string &name)
{
	if (name.empty()) {
		return false;
	}
	std::string ln = lower_ascii(name);
	for (int i = 0; i < list->count; i++) {
		if (lower_ascii(list->items[i].name) == ln) {
			return true;
		}
	}
	return false;
}

static void
add_manifest(struct HwrxLayerList *out, const std::string &manifest, int implicit, int hive, int registered, int enabled)
{
	if (out->count >= HL_MAX_LAYERS) {
		return;
	}
	std::string text = read_text_file(manifest);
	struct HwrxLayerInfo *li = &out->items[out->count];
	memset(li, 0, sizeof(*li));
	li->implicit = implicit;
	li->hive = hive;
	li->registered = registered;
	li->enabled = enabled;
	if (text.empty()) {
		copy_str(li->manifest, sizeof(li->manifest), manifest);
		copy_str(li->name, sizeof(li->name), base_name(manifest));
		li->compatible = 0;
		copy_str(li->status, sizeof(li->status), "manifest file missing/unreadable");
		out->count++;
		return;
	}
	fill_from_manifest(li, manifest, text);
	if (li->name[0] == '\0') {
		copy_str(li->name, sizeof(li->name), base_name(manifest));
	}
	/* Found via XR_API_LAYER_PATH only: not registered yet. */
	if (registered == 0 && hive == -1) {
		li->enabled = 0;
	}
	out->count++;
}

static void
scan_registry_key(struct HwrxLayerList *out, int hive, int implicit)
{
	std::string sub = reg_root() + (implicit ? "\\Implicit" : "\\Explicit");
	HKEY h = NULL;
	LSTATUS st = RegOpenKeyExA(
	    hive_handle(hive), sub.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &h);
	if (st != ERROR_SUCCESS || h == NULL) {
		return;
	}
	for (DWORD idx = 0; idx < 128; idx++) {
		char name[HL_PATH_LEN * 2];
		DWORD nlen = sizeof(name);
		DWORD type = 0;
		DWORD data = 0;
		DWORD dlen = sizeof(data);
		/* Value name is the manifest path, data is 0 enabled / 1 disabled. */
		st = RegEnumValueA(h, idx, name, &nlen, NULL, &type, (LPBYTE)&data, &dlen);
		if (st == ERROR_NO_MORE_ITEMS) {
			break;
		}
		if (st != ERROR_SUCCESS) {
			continue;
		}
		std::string manifest(name, nlen);
		if (manifest.empty()) {
			continue;
		}
		int enabled = (type == REG_DWORD && data == 0) ? 1 : 0;
		if (list_has_manifest(out, manifest)) {
			continue;
		}
		add_manifest(out, manifest, implicit, hive, 1, enabled);
	}
	RegCloseKey(h);
}

static void
scan_env_path(struct HwrxLayerList *out)
{
	char buf[4096];
	DWORD n = GetEnvironmentVariableA("XR_API_LAYER_PATH", buf, sizeof(buf));
	if (n == 0 || n >= sizeof(buf)) {
		return;
	}
	std::string all(buf, n);
	size_t pos = 0;
	while (pos <= all.size()) {
		size_t semi = all.find(';', pos);
		std::string dir = semi == std::string::npos ? all.substr(pos) : all.substr(pos, semi - pos);
		while (!dir.empty() && (dir[0] == ' ' || dir[0] == '\t')) {
			dir.erase(dir.begin());
		}
		while (!dir.empty() && (dir[dir.size() - 1] == ' ' || dir[dir.size() - 1] == '\t')) {
			dir.pop_back();
		}
		if (dir.size() >= 2 && dir.front() == '"' && dir.back() == '"') {
			dir = dir.substr(1, dir.size() - 2);
		}
		if (!dir.empty()) {
			std::string pat = join_path(dir, "*.json");
			WIN32_FIND_DATAW fd;
			HANDLE hf = FindFirstFileW(utf8_to_wide(pat.c_str()).c_str(), &fd);
			if (hf != INVALID_HANDLE_VALUE) {
				do {
					if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
						continue;
					}
					std::string manifest = join_path(dir, wide_to_utf8(fd.cFileName));
					if (list_has_manifest(out, manifest)) {
						continue;
					}
					add_manifest(out, manifest, 0, -1, 0, 0);
				} while (FindNextFileW(hf, &fd));
				FindClose(hf);
			}
		}
		if (semi == std::string::npos) {
			break;
		}
		pos = semi + 1;
	}
}

int
hwrx_layers_scan(struct HwrxLayerList *out)
{
	if (out == NULL) {
		return -1;
	}
	memset(out, 0, sizeof(*out));
	/* Explicit first, then implicit, then extra paths from the environment. */
	scan_registry_key(out, 0, 0);
	scan_registry_key(out, 1, 0);
	scan_registry_key(out, 0, 1);
	scan_registry_key(out, 1, 1);
	scan_env_path(out);
	return out->count;
}

static void
set_msg(char *msg, size_t msg_len, const char *text)
{
	if (msg != NULL && msg_len > 0) {
		snprintf(msg, msg_len, "%s", text != NULL ? text : "");
	}
}

static void
del_reg_value(int hive, const std::string &sub, const char *name)
{
	HKEY h = NULL;
	if (RegOpenKeyExA(hive_handle(hive), sub.c_str(), 0, KEY_SET_VALUE | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS &&
	    h != NULL) {
		RegDeleteValueA(h, name);
		RegCloseKey(h);
	}
}

static int
set_one_enabled_ex(struct HwrxLayerInfo *li, int enable, int allow_x86_reg, char *msg, size_t msg_len)
{
	bool compat_ok = li->compatible || (allow_x86_reg && li->is_x86);
	if (enable && !compat_ok) {
		char b[320];
		snprintf(b, sizeof(b), "refuse to enable %s: %s", li->name, li->status);
		set_msg(msg, msg_len, b);
		return -3;
	}
	if (!enable && !li->registered && li->hive < 0) {
		set_msg(msg, msg_len, "already disabled (layer was not registered)");
		return 0;
	}
	/* Explicit layers are only loaded when an app enables them. The OpenXR
	 * loader does load implicit layers automatically for every app, and a
	 * manifest may live under Implicit if it declares disable_environment.
	 * So when such a layer (e.g. OpenXR Toolkit) is enabled globally, register
	 * it under HKCU\...\ApiLayers\Implicit instead of Explicit; no launcher
	 * (hwrx-layer --run) or startup item is then needed. */
	bool use_implicit = li->implicit != 0;
	if (enable && !li->implicit && li->has_disable_env && li->compatible) {
		if (!(li->registered && li->hive == 0)) {
			use_implicit = true;
		}
	}
	std::string sub = reg_root() + (use_implicit ? "\\Implicit" : "\\Explicit");
	DWORD data = enable ? 0u : 1u;
	int hive = li->hive;
	if (!li->registered || hive < 0) {
		/* Layer discovered through XR_API_LAYER_PATH: register it under HKCU
		 * so the loader sees it globally. */
		hive = 1;
	}
	HKEY h = NULL;
	LSTATUS st = RegCreateKeyExA(hive_handle(hive), sub.c_str(), 0, NULL, 0,
	                             KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
	if (st != ERROR_SUCCESS || h == NULL) {
		char b[160];
		snprintf(b, sizeof(b), "cannot open %s\\%s (error %ld%s)", hive_name(hive), sub.c_str(), (long)st,
		         st == ERROR_ACCESS_DENIED ? ", run as administrator" : "");
		set_msg(msg, msg_len, b);
		return -1;
	}
	st = RegSetValueExA(h, li->manifest, 0, REG_DWORD, (const BYTE *)&data, sizeof(data));
	RegCloseKey(h);
	if (st != ERROR_SUCCESS) {
		char b[160];
		snprintf(b, sizeof(b), "cannot write %s\\%s (error %ld%s)", hive_name(hive), sub.c_str(), (long)st,
		         st == ERROR_ACCESS_DENIED ? ", run as administrator" : "");
		set_msg(msg, msg_len, b);
		return -1;
	}
	if (enable && use_implicit) {
		/* Drop any stale HKCU Explicit entry (created by older versions or a
		 * previous explicit enable) so the layer is not registered twice. */
		del_reg_value(1, reg_root() + "\\Explicit", li->manifest);
	}
	char b[256];
	if (enable && use_implicit) {
		snprintf(b, sizeof(b), "%s: enabled globally (%s Implicit, applies to every new app)", li->name,
		         hive_name(hive));
	} else {
		snprintf(b, sizeof(b), "%s: %s", li->name, enable ? "enabled (takes effect on next app start)" : "disabled");
	}
	set_msg(msg, msg_len, b);
	return 0;
}

static int
set_one_enabled(struct HwrxLayerInfo *li, int enable, char *msg, size_t msg_len)
{
	return set_one_enabled_ex(li, enable, 0, msg, msg_len);
}

int
hwrx_layer_set_enabled(const char *name_or_manifest, int enable, char *msg, size_t msg_len)
{
	if (name_or_manifest == NULL || name_or_manifest[0] == '\0') {
		set_msg(msg, msg_len, "layer not found");
		return -2;
	}
	struct HwrxLayerList list;
	hwrx_layers_scan(&list);
	std::string lk = lower_ascii(name_or_manifest);
	/* Exact manifest path targets one specific manifest (useful for
	 * architecture-specific duplicates). */
	for (int i = 0; i < list.count; i++) {
		if (lower_ascii(list.items[i].manifest) == lk) {
			return set_one_enabled(&list.items[i], enable, msg, msg_len);
		}
	}
	/* A layer name may own several manifests (e.g. OFXR Bridge registers the
	 * same name for x64 and x86). Toggle every manifest with that name so the
	 * registrations stay consistent. An x86 duplicate is written along with
	 * the compatible x64 sibling when enabling a name group, because tools
	 * such as OFXR Bridge disarm everything if one of their registrations is
	 * left disabled; the x86 manifest is still reported incompatible in the
	 * UI and ignored by the 64-bit loader. */
	int matched = 0;
	int group_compat = 0;
	for (int i = 0; i < list.count; i++) {
		if (lower_ascii(list.items[i].name) == lk) {
			matched++;
			if (list.items[i].compatible) {
				group_compat++;
			}
		}
	}
	if (matched == 0) {
		set_msg(msg, msg_len, "layer not found");
		return -2;
	}
	if (enable && group_compat == 0) {
		char b[320];
		for (int i = 0; i < list.count; i++) {
			if (lower_ascii(list.items[i].name) == lk) {
				snprintf(b, sizeof(b), "refuse to enable %s: %s", list.items[i].name, list.items[i].status);
				break;
			}
		}
		set_msg(msg, msg_len, b);
		return -3;
	}
	int ok = 0;
	int fail = 0;
	std::string last_msg;
	for (int i = 0; i < list.count; i++) {
		struct HwrxLayerInfo *li = &list.items[i];
		if (lower_ascii(li->name) != lk) {
			continue;
		}
		if (enable && !li->compatible && !li->is_x86) {
			if (li->registered && li->enabled) {
				char tmp[256];
				if (set_one_enabled(li, 0, tmp, sizeof(tmp)) != 0) {
					fail++;
					if (last_msg.empty()) {
						last_msg = tmp;
					}
				}
			}
			continue;
		}
		int allow_x86 = (enable && li->is_x86 && group_compat > 0) ? 1 : 0;
		char tmp[256] = {0};
		int rc = set_one_enabled_ex(li, enable, allow_x86, tmp, sizeof(tmp));
		if (rc == 0) {
			ok++;
			if (tmp[0] != '\0') {
				last_msg = tmp;
			}
		} else {
			fail++;
			if (last_msg.empty()) {
				last_msg = tmp;
			}
		}
	}
	if (fail > 0) {
		char b[420];
		if (ok > 0) {
			snprintf(b, sizeof(b), "%s (partial: %d ok, %d failed)", last_msg.c_str(), ok, fail);
		} else {
			snprintf(b, sizeof(b), "%s", last_msg.empty() ? "layer update failed" : last_msg.c_str());
		}
		set_msg(msg, msg_len, b);
		return -1;
	}
	set_msg(msg, msg_len, last_msg.empty() ? "layer updated" : last_msg.c_str());
	return 0;
}

int
hwrx_layer_disable_all(char *msg, size_t msg_len)
{
	struct HwrxLayerList list;
	hwrx_layers_scan(&list);
	int changed = 0;
	int failed = 0;
	for (int i = 0; i < list.count; i++) {
		struct HwrxLayerInfo *li = &list.items[i];
		if (!li->registered || li->hive < 0) {
			continue;
		}
		if (!li->enabled) {
			continue;
		}
		char tmp[256];
		if (set_one_enabled(li, 0, tmp, sizeof(tmp)) == 0) {
			changed++;
		} else {
			failed++;
			if (msg != NULL && msg_len > 0 && strstr(tmp, "administrator") != NULL) {
				set_msg(msg, msg_len, tmp);
			}
		}
	}
	hwrx_layer_clear_app_rules();
	char b[160];
	if (failed > 0) {
		snprintf(b, sizeof(b), "disabled %d, failed %d (some layers need administrator)", changed, failed);
		if (msg != NULL && msg_len > 0 && strstr(msg, "administrator") == NULL) {
			set_msg(msg, msg_len, b);
		}
	} else {
		snprintf(b, sizeof(b), "all layers disabled (%d changed), per-app rules cleared", changed);
		set_msg(msg, msg_len, b);
	}
	return failed > 0 ? -1 : 0;
}

/* --------------------------------------------------------- per-app rules */

struct LayerRule
{
	std::string exe;
	std::string layer;
	int enable;
};

static std::string
state_path()
{
	char buf[1024];
	DWORD n = GetEnvironmentVariableA("HWRX_LAYERS_STATE", buf, sizeof(buf));
	if (n > 0 && n < sizeof(buf)) {
		return std::string(buf, n);
	}
	n = GetEnvironmentVariableA("HWRX_STATE_FILE", buf, sizeof(buf));
	if (n > 0 && n < sizeof(buf)) {
		std::string sf(buf, n);
		return join_path(dir_name(sf), "hwrx.layers.txt");
	}
	n = GetEnvironmentVariableA("LOCALAPPDATA", buf, sizeof(buf));
	if (n > 0 && n < sizeof(buf)) {
		std::string dir = std::string(buf, n) + "\\HuaweiXR";
		CreateDirectoryW(utf8_to_wide(dir.c_str()).c_str(), NULL);
		return dir + "\\layers.txt";
	}
	return std::string("hwrx.layers.txt");
}

static std::vector<LayerRule>
load_rules()
{
	std::vector<LayerRule> rules;
	std::string text = read_text_file(state_path());
	size_t pos = 0;
	while (pos < text.size()) {
		size_t nl = text.find('\n', pos);
		std::string line = nl == std::string::npos ? text.substr(pos) : text.substr(pos, nl - pos);
		pos = nl == std::string::npos ? text.size() : nl + 1;
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		if (line.empty() || line[0] == '#') {
			continue;
		}
		std::vector<std::string> cols;
		size_t p = 0;
		while (p <= line.size()) {
			size_t t = line.find('\t', p);
			cols.push_back(t == std::string::npos ? line.substr(p) : line.substr(p, t - p));
			if (t == std::string::npos) {
				break;
			}
			p = t + 1;
		}
		if (cols.size() >= 4 && cols[0] == "app") {
			LayerRule r;
			r.exe = lower_ascii(cols[1]);
			r.layer = cols[2];
			r.enable = atoi(cols[3].c_str()) != 0;
			rules.push_back(r);
		}
	}
	return rules;
}

static int
save_rules(const std::vector<LayerRule> &rules)
{
	std::string path = state_path();
	std::string text = "# hwrx layer rules v1\nexe\tlayer\tenable\n";
	for (size_t i = 0; i < rules.size(); i++) {
		char e[16];
		snprintf(e, sizeof(e), "%d", rules[i].enable ? 1 : 0);
		text += "app\t" + rules[i].exe + "\t" + rules[i].layer + "\t" + e + "\n";
	}
	std::wstring wp = utf8_to_wide(path.c_str());
	FILE *f = NULL;
	if (_wfopen_s(&f, wp.c_str(), L"wb") != 0 || f == NULL) {
		return -1;
	}
	fwrite(text.data(), 1, text.size(), f);
	fclose(f);
	return 0;
}

int
hwrx_layer_set_app_rule(const char *exe, const char *layer, int enable)
{
	if (exe == NULL || layer == NULL || exe[0] == '\0' || layer[0] == '\0') {
		return -2;
	}
	std::string exe_l = lower_ascii(base_name(exe));
	std::vector<LayerRule> rules = load_rules();
	bool found = false;
	for (size_t i = 0; i < rules.size(); i++) {
		if (rules[i].exe == exe_l && _stricmp(rules[i].layer.c_str(), layer) == 0) {
			rules[i].enable = enable ? 1 : 0;
			found = true;
		}
	}
	if (!found) {
		LayerRule r;
		r.exe = exe_l;
		r.layer = layer;
		r.enable = enable ? 1 : 0;
		rules.push_back(r);
	}
	return save_rules(rules);
}

int
hwrx_layer_list_app_rules(struct HwrxAppRule *out, int max_count)
{
	if (out == NULL || max_count <= 0) {
		return 0;
	}
	std::vector<LayerRule> rules = load_rules();
	int n = 0;
	for (size_t i = 0; i < rules.size() && n < max_count; i++) {
		memset(&out[n], 0, sizeof(out[n]));
		copy_str(out[n].exe, sizeof(out[n].exe), rules[i].exe.c_str());
		copy_str(out[n].layer, sizeof(out[n].layer), rules[i].layer.c_str());
		out[n].enable = rules[i].enable;
		n++;
	}
	return n;
}

int
hwrx_layer_delete_app_rule(const char *exe, const char *layer)
{
	if (exe == NULL || layer == NULL || exe[0] == '\0' || layer[0] == '\0') {
		return -2;
	}
	std::string exe_l = lower_ascii(base_name(exe));
	std::vector<LayerRule> rules = load_rules();
	std::vector<LayerRule> kept;
	for (size_t i = 0; i < rules.size(); i++) {
		if (rules[i].exe == exe_l && _stricmp(rules[i].layer.c_str(), layer) == 0) {
			continue;
		}
		kept.push_back(rules[i]);
	}
	return save_rules(kept);
}

int
hwrx_layer_clear_app_rules(void)
{
	std::vector<LayerRule> empty;
	return save_rules(empty);
}

int
hwrx_layer_elevated_action(const char *action, const char *arg, char *msg, size_t msg_len)
{
	if (action == NULL || action[0] == '\0') {
		set_msg(msg, msg_len, "no elevated action");
		return -2;
	}
	/* hwrx-layer.exe sits next to hwrx-panel.exe in an installed tree and
	 * under ..\layer\ inside the source tree. */
	wchar_t self[MAX_PATH * 4];
	DWORD n = GetModuleFileNameW(NULL, self, (DWORD)(sizeof(self) / sizeof(self[0])));
	if (n == 0 || n >= sizeof(self) / sizeof(self[0])) {
		set_msg(msg, msg_len, "cannot resolve current executable path");
		return -1;
	}
	std::wstring self_dir = utf8_to_wide(dir_name(wide_to_utf8(self)).c_str());
	const wchar_t *cands[] = {
	    L"\\hwrx-layer.exe",
	    L"\\..\\layer\\hwrx-layer.exe",
	    L"\\tools\\layer\\hwrx-layer.exe",
	    L"\\..\\..\\tools\\layer\\hwrx-layer.exe",
	    NULL,
	};
	std::wstring cli;
	for (int i = 0; cands[i] != NULL; i++) {
		std::wstring c = self_dir + cands[i];
		wchar_t full[MAX_PATH * 4];
		DWORD got = GetFullPathNameW(c.c_str(), (DWORD)(sizeof(full) / sizeof(full[0])), full, NULL);
		if (got > 0 && got < sizeof(full) / sizeof(full[0])) {
			DWORD attr = GetFileAttributesW(full);
			if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
				cli = full;
				break;
			}
		}
	}
	if (cli.empty()) {
		set_msg(msg, msg_len, "hwrx-layer.exe not found next to the control centre");
		return -1;
	}
	std::wstring params = L"--elevated ";
	params += utf8_to_wide(action);
	if (arg != NULL && arg[0] != '\0') {
		params += L" \"";
		std::wstring wa = utf8_to_wide(arg);
		for (size_t i = 0; i < wa.size(); i++) {
			params += wa[i];
		}
		params += L"\"";
	}
	SHELLEXECUTEINFOW sei;
	memset(&sei, 0, sizeof(sei));
	sei.cbSize = sizeof(sei);
	sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NO_CONSOLE | SEE_MASK_FLAG_NO_UI;
	sei.lpVerb = L"runas";
	sei.lpFile = cli.c_str();
	sei.lpParameters = params.c_str();
	sei.nShow = SW_HIDE;
	if (!ShellExecuteExW(&sei)) {
		DWORD e = GetLastError();
		if (e == ERROR_CANCELLED) {
			set_msg(msg, msg_len, "administrator permission cancelled");
		} else {
			char b[160];
			snprintf(b, sizeof(b), "cannot start elevated hwrx-layer.exe (error %lu)", (unsigned long)e);
			set_msg(msg, msg_len, b);
		}
		return -1;
	}
	WaitForSingleObject(sei.hProcess, 60000);
	DWORD code = 1;
	GetExitCodeProcess(sei.hProcess, &code);
	CloseHandle(sei.hProcess);
	if (code == 0) {
		set_msg(msg, msg_len, "administrator action completed");
		return 0;
	}
	set_msg(msg, msg_len, "administrator action failed");
	return -1;
}

static void
csv_add(char *dst, size_t cap, const std::string &val)
{
	if (val.empty() || dst == NULL || cap == 0) {
		return;
	}
	size_t cur = strlen(dst);
	size_t need = val.size() + (cur ? 1 : 0);
	if (cur + need + 1 > cap) {
		return;
	}
	if (cur) {
		dst[cur++] = ';';
	}
	memcpy(dst + cur, val.data(), val.size());
	dst[cur + val.size()] = '\0';
}

static bool
csv_has(const char *csv, const std::string &val)
{
	if (csv == NULL || val.empty()) {
		return false;
	}
	std::string all = lower_ascii(csv);
	std::string lv = lower_ascii(val);
	size_t pos = 0;
	while (pos <= all.size()) {
		size_t semi = all.find(';', pos);
		std::string item = semi == std::string::npos ? all.substr(pos) : all.substr(pos, semi - pos);
		if (item == lv) {
			return true;
		}
		if (semi == std::string::npos) {
			break;
		}
		pos = semi + 1;
	}
	return false;
}

static void
env_add_disable_env(struct HwrxLayerEnv *out, const std::string &var)
{
	if (out == NULL || var.empty()) {
		return;
	}
	for (int i = 0; i < out->disable_env_count; i++) {
		if (_stricmp(out->disable_envs[i], var.c_str()) == 0) {
			return;
		}
	}
	if (out->disable_env_count >= HL_MAX_ENV) {
		return;
	}
	copy_str(out->disable_envs[out->disable_env_count], HL_NAME_LEN, var);
	out->disable_env_count++;
}

static bool
layer_key_matches(const struct HwrxLayerInfo *li, const std::string &key_lower)
{
	return lower_ascii(li->name) == key_lower || lower_ascii(li->manifest) == key_lower;
}

int
hwrx_layer_build_env(const char *exe, struct HwrxLayerEnv *out)
{
	if (out == NULL) {
		return -1;
	}
	memset(out, 0, sizeof(*out));
	struct HwrxLayerList list;
	hwrx_layers_scan(&list);

	/* Globally enabled explicit layers still go through the env so the
	 * loader sees them even when an app was started with a clean env. */
	for (int i = 0; i < list.count; i++) {
		struct HwrxLayerInfo *li = &list.items[i];
		if (li->registered && li->enabled && !li->implicit) {
			std::string dir = dir_name(li->manifest);
			if (!csv_has(out->path, dir)) {
				csv_add(out->path, sizeof(out->path), dir);
			}
			if (!li->compatible) {
				continue; /* never enable a layer that failed precheck */
			}
			if (!csv_has(out->enable, li->name)) {
				csv_add(out->enable, sizeof(out->enable), li->name);
			}
		}
	}

	std::string exe_l = exe != NULL ? lower_ascii(base_name(exe)) : std::string();
	std::vector<LayerRule> rules = load_rules();
	for (size_t i = 0; i < rules.size(); i++) {
		const LayerRule &r = rules[i];
		if (exe_l.empty() || r.exe != exe_l) {
			continue;
		}
		std::string key_l = lower_ascii(r.layer);
		bool any = false;
		for (int j = 0; j < list.count; j++) {
			struct HwrxLayerInfo *li = &list.items[j];
			if (!layer_key_matches(li, key_l)) {
				continue;
			}
			any = true;
			if (r.enable) {
				if (!li->compatible) {
					continue;
				}
				std::string dir = dir_name(li->manifest);
				if (!csv_has(out->path, dir)) {
					csv_add(out->path, sizeof(out->path), dir);
				}
				if (!csv_has(out->enable, li->name)) {
					csv_add(out->enable, sizeof(out->enable), li->name);
				}
			} else if (li->implicit) {
				/* OpenXR loader ignores XR_DISABLE_API_LAYERS for implicit
				 * layers; they must be turned off through the manifest's
				 * disable_environment variable (e.g. VectorXR, OFXR Bridge). */
				if (li->disable_env[0] != '\0') {
					env_add_disable_env(out, li->disable_env);
				} else if (!csv_has(out->disable, li->name)) {
					csv_add(out->disable, sizeof(out->disable), li->name);
				}
			} else if (!csv_has(out->disable, li->name)) {
				csv_add(out->disable, sizeof(out->disable), li->name);
			}
		}
		if (!any && !r.enable) {
			/* Keep a disable rule for a currently absent explicit layer so it
			 * still applies if the layer is installed later. */
			if (!csv_has(out->disable, r.layer)) {
				csv_add(out->disable, sizeof(out->disable), r.layer);
			}
		}
	}
	return 0;
}

/* --------------------------------------------------------------- CLI main */

static void
out_line(const std::string &s)
{
	HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
	DWORD wrote = 0;
	WriteFile(h, s.data(), (DWORD)s.size(), &wrote, NULL);
}

static void
print_usage()
{
	out_line(
	    "hwrx-layer - OpenXR API Layer manager\n"
	    "  hwrx-layer.exe --list\n"
	    "  hwrx-layer.exe --enable <layer-name-or-manifest>\n"
	    "  hwrx-layer.exe --disable <layer-name-or-manifest>\n"
	    "  hwrx-layer.exe --disable-all\n"
	    "  hwrx-layer.exe --app <exe> --layer <name> --enable|--disable|--delete\n"
	    "  hwrx-layer.exe --rules\n"
	    "  hwrx-layer.exe --show-env <exe>\n"
	    "  hwrx-layer.exe --run <exe> [args...]\n"
	    "All actions save to the layer state file; changes take effect the next\n"
	    "time an OpenXR application starts.\n");
}

static std::wstring
quote_arg(const std::wstring &a)
{
	if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) {
		return a;
	}
	std::wstring o = L"\"";
	for (size_t i = 0; i < a.size(); i++) {
		if (a[i] == L'"') {
			o += L"\\\"";
		} else {
			o += a[i];
		}
	}
	o += L"\"";
	return o;
}

static int
run_app(int argc, wchar_t **argv, int start)
{
	if (start >= argc) {
		return 2;
	}
	std::string exe = wide_to_utf8(argv[start]);
	struct HwrxLayerEnv env;
	hwrx_layer_build_env(exe.c_str(), &env);
	if (env.path[0]) {
		SetEnvironmentVariableW(L"XR_API_LAYER_PATH", utf8_to_wide(env.path).c_str());
	}
	if (env.enable[0]) {
		SetEnvironmentVariableW(L"XR_ENABLE_API_LAYERS", utf8_to_wide(env.enable).c_str());
	}
	if (env.disable[0]) {
		SetEnvironmentVariableW(L"XR_DISABLE_API_LAYERS", utf8_to_wide(env.disable).c_str());
	}
	for (int i = 0; i < env.disable_env_count; i++) {
		SetEnvironmentVariableW(utf8_to_wide(env.disable_envs[i]).c_str(), L"1");
	}
	std::wstring cmd = quote_arg(argv[start]);
	for (int i = start + 1; i < argc; i++) {
		cmd += L" ";
		cmd += quote_arg(argv[i]);
	}
	std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
	cmdline.push_back(L'\0');
	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	memset(&si, 0, sizeof(si));
	memset(&pi, 0, sizeof(pi));
	si.cb = sizeof(si);
	std::wstring appw = utf8_to_wide(exe.c_str());
	BOOL ok = CreateProcessW(NULL, &cmdline[0], NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
	if (!ok) {
		char b[256];
		snprintf(b, sizeof(b), "CreateProcess failed for %s (error %lu)\n", exe.c_str(),
		         (unsigned long)GetLastError());
		out_line(b);
		return 1;
	}
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 0;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return (int)code;
}

int
hwrx_layer_main(int argc, wchar_t **argv)
{
	SetConsoleOutputCP(CP_UTF8);
	int elevated = 0;
	if (argc >= 2 && wcscmp(argv[1], L"--elevated") == 0) {
		elevated = 1;
		argv++;
		argc--;
	}
	if (argc < 2 || wcscmp(argv[1], L"--list") == 0) {
		struct HwrxLayerList list;
		hwrx_layers_scan(&list);
		char b[512];
		snprintf(b, sizeof(b), "layers: %d\n", list.count);
		out_line(b);
		for (int i = 0; i < list.count; i++) {
			struct HwrxLayerInfo *li = &list.items[i];
			snprintf(b, sizeof(b), "[%s] %s (%s) %s%s\n", li->enabled ? "x" : " ", li->name,
			         li->implicit ? "implicit" : "explicit", li->status,
			         li->registered ? "" : " [env]");
			out_line(b);
			snprintf(b, sizeof(b), "    manifest: %s\n    extensions: %s\n", li->manifest,
			         li->exts[0] ? li->exts : "(none)");
			out_line(b);
		}
		return 0;
	}
	if (wcscmp(argv[1], L"--help") == 0 || wcscmp(argv[1], L"-h") == 0) {
		print_usage();
		return 0;
	}
	if (wcscmp(argv[1], L"--enable") == 0 || wcscmp(argv[1], L"--disable") == 0) {
		if (argc < 3) {
			print_usage();
			return 2;
		}
		char msg[256];
		int en = wcscmp(argv[1], L"--enable") == 0;
		std::string key = wide_to_utf8(argv[2]);
		int rc = hwrx_layer_set_enabled(key.c_str(), en, msg, sizeof(msg));
		if (rc != 0 && !elevated && strstr(msg, "administrator") != NULL) {
			rc = hwrx_layer_elevated_action(en ? "--enable" : "--disable", key.c_str(), msg, sizeof(msg));
		}
		out_line(std::string(msg) + "\n");
		return rc == 0 ? 0 : 1;
	}
	if (wcscmp(argv[1], L"--disable-all") == 0) {
		char msg[256];
		int rc = hwrx_layer_disable_all(msg, sizeof(msg));
		if (rc != 0 && !elevated && strstr(msg, "administrator") != NULL) {
			rc = hwrx_layer_elevated_action("--disable-all", "", msg, sizeof(msg));
		}
		out_line(std::string(msg) + "\n");
		return rc == 0 ? 0 : 1;
	}
	if (wcscmp(argv[1], L"--rules") == 0) {
		struct HwrxAppRule rules[HL_MAX_RULES];
		int n = hwrx_layer_list_app_rules(rules, HL_MAX_RULES);
		char b[512];
		snprintf(b, sizeof(b), "app rules: %d\n", n);
		out_line(b);
		for (int i = 0; i < n; i++) {
			snprintf(b, sizeof(b), "  %s -> %s (%s)\n", rules[i].exe, rules[i].layer,
			         rules[i].enable ? "enable" : "disable");
			out_line(b);
		}
		return 0;
	}
	if (wcscmp(argv[1], L"--app") == 0) {
		std::string exe, layer;
		int en = -1;
		int del = 0;
		for (int i = 2; i < argc; i++) {
			if (wcscmp(argv[i], L"--layer") == 0 && i + 1 < argc) {
				layer = wide_to_utf8(argv[++i]);
			} else if (wcscmp(argv[i], L"--enable") == 0) {
				en = 1;
			} else if (wcscmp(argv[i], L"--disable") == 0) {
				en = 0;
			} else if (wcscmp(argv[i], L"--delete") == 0) {
				del = 1;
			} else if (exe.empty()) {
				exe = wide_to_utf8(argv[i]);
			}
		}
		if (exe.empty() || layer.empty() || (!del && en < 0)) {
			print_usage();
			return 2;
		}
		int rc = del ? hwrx_layer_delete_app_rule(exe.c_str(), layer.c_str())
		             : hwrx_layer_set_app_rule(exe.c_str(), layer.c_str(), en);
		out_line(rc == 0 ? (del ? "app rule deleted\n" : "app rule saved\n") : "failed to update app rule\n");
		return rc == 0 ? 0 : 1;
	}
	if (wcscmp(argv[1], L"--show-env") == 0) {
		if (argc < 3) {
			print_usage();
			return 2;
		}
		struct HwrxLayerEnv env;
		hwrx_layer_build_env(wide_to_utf8(argv[2]).c_str(), &env);
		out_line(std::string("XR_API_LAYER_PATH=") + env.path + "\n");
		out_line(std::string("XR_ENABLE_API_LAYERS=") + env.enable + "\n");
		out_line(std::string("XR_DISABLE_API_LAYERS=") + env.disable + "\n");
		for (int i = 0; i < env.disable_env_count; i++) {
			out_line(std::string(env.disable_envs[i]) + "=1\n");
		}
		return 0;
	}
	if (wcscmp(argv[1], L"--run") == 0) {
		return run_app(argc, argv, 2);
	}
	print_usage();
	return 2;
}