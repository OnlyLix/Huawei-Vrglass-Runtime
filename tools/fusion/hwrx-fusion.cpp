// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief hwrx-fusion.exe: external-input dispatcher (layer 2).
 *
 * Owns Local\HuaweiXR_ExtInput (v3, multi-device), loads the active JSON
 * device profile (layer 3) and runs pluggable transport backends (layer 1:
 * backend_cf20.cpp today, BLE HID / XInput / Raw HID / trackers can be added
 * behind the same fusion_backend interface).
 *
 * The dispatcher is the sole writer of the shared-memory block:
 *   backend raw report -> profile mapping (buttons/axes/IMU/role) ->
 *   recenter-relative orientation -> device slot.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mmsystem.h> /* 1225-opt3 C1: timeBeginPeriod for the 8 ms backend poll loops */
#include <winrt/base.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "fusion_backend.h"
#include "../../monado/src/xrt/auxiliary/util/hwrx_ext_shm.h"

namespace {

std::atomic<bool> g_stop{false};
hwrx_ext_shm *g_shm = nullptr;
std::mutex g_state_mutex;

device_profile g_profile;
std::vector<std::string> g_profile_files;      // all JSON files in profiles directory
std::vector<std::string> g_selectable_files;   // CF20-source files (panel index)
std::vector<std::string> g_profile_names;      // display names for selectable files
std::map<uint32_t, device_profile> g_source_profiles; // auto profile per non-CF20 source
uint32_t g_profile_index = 0;
uint32_t g_last_req = 0;
uint32_t g_last_profile_gen = 0;
uint32_t g_total_packets = 0;
fusion_backend *g_backend = nullptr;

struct slot_state
{
	std::string id;
	uint32_t prev_phys = 0;
	bool origin_valid = false;
	float origin[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	uint32_t gen = 0;
	uint64_t last_log_ms = 0;
};
slot_state g_slots[HWREXT_MAX_DEVICES];

// Independent fixed-position offsets for the two CF20 hand roles. They are
// mirrored on first use and persisted so switching hands restores each hand's
// own last edited offset, including after a runtime restart.
float g_hand_offsets[2][3] = {{0}};
bool g_hand_offsets_ready = false;

std::string
offsets_file_path()
{
	char base[MAX_PATH] = {0};
	size_t len = 0;
	if (getenv_s(&len, base, sizeof(base), "LOCALAPPDATA") != 0 || len == 0) {
		return "fusion_offsets.txt";
	}
	std::string dir = std::string(base) + "\\HuaweiXR";
	CreateDirectoryA(dir.c_str(), nullptr);
	return dir + "\\fusion_offsets.txt";
}

void
save_hand_offsets()
{
	if (!g_hand_offsets_ready) return;
	FILE *f = fopen(offsets_file_path().c_str(), "wb");
	if (!f) return;
	fprintf(f, "version=1\nleft=%.6f,%.6f,%.6f\nright=%.6f,%.6f,%.6f\n",
	        g_hand_offsets[0][0], g_hand_offsets[0][1], g_hand_offsets[0][2],
	        g_hand_offsets[1][0], g_hand_offsets[1][1], g_hand_offsets[1][2]);
	fclose(f);
}

void
load_hand_offsets()
{
	FILE *f = fopen(offsets_file_path().c_str(), "rb");
	if (!f) return;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		float *dst = nullptr;
		if (strncmp(line, "left=", 5) == 0) dst = g_hand_offsets[0];
		if (strncmp(line, "right=", 6) == 0) dst = g_hand_offsets[1];
		if (dst) (void)sscanf(strchr(line, '=') + 1, "%f,%f,%f", &dst[0], &dst[1], &dst[2]);
	}
	fclose(f);
}

float
env_float(const char *name, float def, bool *present = nullptr)
{
	char buf[64] = {0};
	size_t len = 0;
	if (getenv_s(&len, buf, sizeof(buf), name) == 0 && len > 0 && buf[0] != '\0') {
		char *end = nullptr;
		float v = strtof(buf, &end);
		if (end != buf) {
			if (present) *present = true;
			return v;
		}
	}
	if (present) *present = false;
	return def;
}

//! Map CF20 raw bits + touchpad press location onto the 6DoF controller's
//! physical button mask; the driver then applies the user's 6DoF remap table.
static uint32_t
cf20_phys_buttons(const device_profile &pf, const ext_raw_report &raw)
{
	if (raw.source != HWREXT_SOURCE_CF20_BLE) {
		return 0;
	}
	const bool left_role = (pf.role == HWREXT_ROLE_LEFT);
	uint32_t phys = 0;
	if ((raw.buttons & HWREXT_BTN_TRIGGER) != 0) {
		phys |= left_role ? HWREXT_PBTN_L_TRIGGER : HWREXT_PBTN_R_TRIGGER;
	}
	if ((raw.buttons & HWREXT_BTN_PAD) != 0) {
		const float x = raw.pad[0];
		const float y = raw.pad[1];
		const float ax = fabsf(x);
		const float ay = fabsf(y);
		if (ay >= 0.55f && ay > ax) {
			// Up -> left Y, down -> right A. Only the selected hand is active.
			if (y > 0.0f) {
				if (left_role) phys |= HWREXT_PBTN_L_Y;
			} else {
				if (!left_role) phys |= HWREXT_PBTN_R_A;
			}
		} else if (ax >= 0.55f && ax > ay) {
			// Left -> left X, right -> right B. Only the selected hand is active.
			if (x < 0.0f) {
				if (left_role) phys |= HWREXT_PBTN_L_X;
			} else {
				if (!left_role) phys |= HWREXT_PBTN_R_B;
			}
		} else {
			phys |= left_role ? HWREXT_PBTN_L_GRIP : HWREXT_PBTN_R_GRIP;
		}
	}
	// Stick clicks follow the selected hand too: minus=left, plus=right.
	if ((raw.buttons & HWREXT_BTN_VOL_DOWN) != 0 && left_role) {
		phys |= HWREXT_PBTN_L_STICK;
	}
	if ((raw.buttons & HWREXT_BTN_VOL_UP) != 0 && !left_role) {
		phys |= HWREXT_PBTN_R_STICK;
	}
	// Home/menu and Back/red-ball are global exceptions: they stay available
	// regardless of which hand the CF20 currently represents.
	if ((raw.buttons & HWREXT_BTN_HOME) != 0) {
		phys |= HWREXT_PBTN_L_MENU;
	}
	if ((raw.buttons & HWREXT_BTN_BACK) != 0) {
		phys |= HWREXT_PBTN_R_BALL;
	}
	return phys;
}

std::string
env_string(const char *name)
{
	char buf[512] = {0};
	size_t len = 0;
	if (getenv_s(&len, buf, sizeof(buf), name) == 0 && len > 0) {
		return std::string(buf);
	}
	return std::string();
}

std::string
exe_dir(void)
{
	char path[MAX_PATH] = {0};
	GetModuleFileNameA(nullptr, path, MAX_PATH);
	std::string s(path);
	size_t pos = s.find_last_of("\\/");
	return pos == std::string::npos ? std::string(".") : s.substr(0, pos);
}

float
clamp_deadzone(float dz)
{
	if (dz < 0.0f) return 0.0f;
	if (dz > 0.9f) return 0.9f;
	return dz;
}

void
copy_str(char *dst, size_t n, const std::string &src)
{
	if (n == 0) return;
	strncpy_s(dst, n, src.c_str(), _TRUNCATE);
}

void
read_cfg(float off[3], float *dz)
{
	uint32_t s1 = g_shm->cfg_seq;
	if ((s1 & 1u) == 0u && s1 != 0u) {
		float o0 = g_shm->offset[0], o1 = g_shm->offset[1], o2 = g_shm->offset[2];
		float d = g_shm->deadzone;
		uint32_t s2 = g_shm->cfg_seq;
		if (s1 == s2) {
			off[0] = o0;
			off[1] = o1;
			off[2] = o2;
			if (g_hand_offsets_ready && g_profile.role <= 1) {
				float *cur = g_hand_offsets[g_profile.role];
				if (cur[0] != o0 || cur[1] != o1 || cur[2] != o2) {
					cur[0] = o0;
					cur[1] = o1;
					cur[2] = o2;
					save_hand_offsets();
				}
			}
			if (d >= 0.0f && d <= 0.9f) *dz = d;
		}
	}
}

void
update_device_count(void)
{
	uint32_t n = 0;
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		if (g_shm->dev[i].active) n++;
	}
	g_shm->device_count = n;
}

void
reset_all_origins(void)
{
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		g_slots[i].origin_valid = false;
	}
}

void
discover_profiles(const std::string &dir)
{
	g_profile_files = profile_list(dir);
	if (g_profile_files.empty()) {
		g_profile_files = profile_list("profiles");
	}
	g_selectable_files.clear();
	g_profile_names.clear();
	g_source_profiles.clear();
	for (auto const &f : g_profile_files) {
		device_profile pf;
		std::string err;
		if (!profile_load_file(f, &pf, &err)) {
			fprintf(stderr, "fusion: skip profile '%s': %s\n", f.c_str(), err.c_str());
			continue;
		}
		if (pf.source == HWREXT_SOURCE_CF20_BLE) {
			if (g_selectable_files.size() < HWREXT_MAX_PROFILES) {
				g_selectable_files.push_back(f);
				g_profile_names.push_back(pf.name);
			}
		} else if (g_source_profiles.find(pf.source) == g_source_profiles.end()) {
			g_source_profiles[pf.source] = pf;
		}
	}
	// If no CF20 profile exists, still expose all files to the panel selector.
	if (g_selectable_files.empty()) {
		g_selectable_files = g_profile_files;
		g_profile_names.clear();
		for (auto const &f : g_selectable_files) {
			std::string nm = f.substr(f.find_last_of("\\/") + 1);
			size_t dot = nm.find_last_of('.');
			if (dot != std::string::npos) nm = nm.substr(0, dot);
			g_profile_names.push_back(nm);
		}
	}
	std::lock_guard<std::mutex> lk(g_state_mutex);
	g_shm->profile_count = (uint32_t)g_profile_names.size();
	char list[HWREXT_PROFILE_LIST_LEN] = {0};
	size_t used = 0;
	for (size_t i = 0; i < g_profile_names.size(); i++) {
		int n = snprintf(list + used, sizeof(list) - used, "%s%zu=%s", i == 0 ? "" : "  ", i,
		                 g_profile_names[i].c_str());
		if (n < 0 || used + (size_t)n >= sizeof(list)) break;
		used += (size_t)n;
	}
	copy_str(g_shm->profile_list, sizeof(g_shm->profile_list), list);
	fprintf(stderr, "fusion: profiles available: %s\n", list);
	fflush(stderr);
}

bool
load_profile_by_index(uint32_t index)
{
	const std::vector<std::string> &files =
	    g_selectable_files.empty() ? g_profile_files : g_selectable_files;
	std::string path;
	if (!files.empty()) {
		index = index % (uint32_t)files.size();
		path = files[index];
	}
	device_profile pf;
	if (!path.empty()) {
		std::string err;
		if (!profile_load_file(path, &pf, &err)) {
			fprintf(stderr, "fusion: profile '%s' failed: %s; using built-in CF20 defaults\n",
			        path.c_str(), err.c_str());
			pf = profile_default_cf20();
		} else {
			fprintf(stderr, "fusion: profile loaded '%s' (%s, source=%s role=%u)\n",
			        path.c_str(), pf.name.c_str(), pf.source_name.c_str(), pf.role);
		}
	} else {
		pf = profile_default_cf20();
		fprintf(stderr, "fusion: no profile files, using built-in CF20 defaults\n");
	}
	fflush(stderr);
	std::lock_guard<std::mutex> lk(g_state_mutex);
	uint32_t old_role = g_profile.role;
	if (g_hand_offsets_ready && old_role <= 1 && pf.role <= 1 && old_role != pf.role) {
		read_cfg(g_hand_offsets[old_role], &g_profile.deadzone);
		g_shm->offset[0] = g_hand_offsets[pf.role][0];
		g_shm->offset[1] = g_hand_offsets[pf.role][1];
		g_shm->offset[2] = g_hand_offsets[pf.role][2];
		g_shm->cfg_seq = g_shm->cfg_seq + 2;
		save_hand_offsets();
		fprintf(stderr, "fusion: hand offset restore role=%u offset=(%.3f %.3f %.3f)\n",
		        pf.role, g_shm->offset[0], g_shm->offset[1], g_shm->offset[2]);
		fflush(stderr);
	}
	g_profile = pf;
	g_profile_index = index;
	copy_str(g_shm->active_profile, sizeof(g_shm->active_profile), g_profile.name);
	if (g_backend) g_backend->set_profile(g_profile);
	reset_all_origins();
	return true;
}

//! Relative orientation conj(origin) * attitude, xyzw, normalized.
void
quat_relative_xyzw(const float origin[4], const float attitude[4], float out[4])
{
	// conj(origin) = (-ox, -oy, -oz, ow); xyzw multiplication.
	float ax = -origin[0], ay = -origin[1], az = -origin[2], aw = origin[3];
	float bx = attitude[0], by = attitude[1], bz = attitude[2], bw = attitude[3];
	out[0] = aw * bx + ax * bw + ay * bz - az * by;
	out[1] = aw * by - ax * bz + ay * bw + az * bx;
	out[2] = aw * bz + ax * by - ay * bx + az * bw;
	out[3] = aw * bw - ax * bx - ay * by - az * bz;
	float l = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
	if (l > 1e-6f) {
		for (int i = 0; i < 4; i++) out[i] /= l;
	} else {
		out[0] = out[1] = out[2] = 0.0f;
		out[3] = 1.0f;
	}
}

void
publish_report(const ext_raw_report &raw)
{
	uint64_t now = GetTickCount64();
	std::lock_guard<std::mutex> lk(g_state_mutex);
	if (g_shm == nullptr) return;
	if (g_shm->magic != HWREXT_SHM_MAGIC) return;

	std::string id = raw.id.empty() ? std::string("device") : raw.id;
	int slot = -1;
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		if (g_shm->dev[i].active && g_slots[i].id == id) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
			if (!g_shm->dev[i].active && g_slots[i].id.empty()) {
				slot = i;
				break;
			}
		}
	}
	if (slot < 0) slot = 0; // table full: reuse slot 0 (single-device today)
	slot_state &st = g_slots[slot];
	hwrx_ext_device &d = g_shm->dev[slot];
	if (st.id != id) {
		st = slot_state{};
		st.id = id;
	}

	// Panel recenter request: reset every active slot's origin.
	uint32_t req = g_shm->recenter_req;
	bool global_recenter = req != g_last_req;
	if (global_recenter) {
		g_last_req = req;
		reset_all_origins();
	}

	// CF20 uses the panel-selected profile; other transports auto-match the
// first profile declared for their source.
	const device_profile *pfp = &g_profile;
	if (raw.source != HWREXT_SOURCE_CF20_BLE) {
		auto it = g_source_profiles.find(raw.source);
		if (it != g_source_profiles.end()) pfp = &it->second;
	}
	const device_profile &pf = *pfp;
	const uint32_t phys = cf20_phys_buttons(pf, raw);
	static uint32_t last_phys_log = 0;
	if (raw.source == HWREXT_SOURCE_CF20_BLE && phys != last_phys_log) {
		fprintf(stderr, "fusion: cf20 phys=0x%03x\n", phys);
		fflush(stderr);
		last_phys_log = phys;
	}

	// Common identity fields.
	d.active = 1;
	d.source = raw.source;
	d.role = pf.role;
	d.caps = pf.caps;
	d.phys_buttons = phys;
	d.battery_level = (raw.battery_percent >= 0 && raw.battery_percent <= 100)
	                      ? (uint32_t)raw.battery_percent : 0;
	d.battery_flags = (raw.battery_percent >= 0 && raw.battery_percent <= 100) ? 1u : 0u;
	copy_str(d.id, sizeof(d.id), id);
	copy_str(d.name, sizeof(d.name), raw.name.empty() ? id : raw.name);
	copy_str(d.profile, sizeof(d.profile), pf.name);

	if (!raw.connected) {
		d.connected = 0;
		d.buttons = 0;
		d.phys_buttons = 0;
		d.trigger = 0.0f;
		d.stick[0] = d.stick[1] = 0.0f;
		d.touch_active = 0;
		d.quat_valid = 0;
		d.tick_ms = (uint32_t)now;
		st.prev_phys = 0;
		update_device_count();
		return;
	}

	bool want_recenter = global_recenter;
	uint32_t logical = profile_map_buttons(pf, raw.buttons, &st.prev_phys, &want_recenter);
	// Home long-press recenter is handled by the menu overlay (same 1.5 s
	// hold as the 6DoF menu button), once CF20 is exposed as physical buttons.
	if (want_recenter) {
		st.origin_valid = false;
	}
	float trig = 0.0f;
	if (((raw.buttons & HWREXT_BTN_TRIGGER) != 0) || ((logical & HWREXT_LBTN_TRIGGER) != 0)) {
		trig = raw.trigger > 0.0f ? raw.trigger : 1.0f;
	}
	if (trig > 1.0f) trig = 1.0f;

	float off[3] = {pf.offset[0], pf.offset[1], pf.offset[2]};
	float dz = pf.deadzone;
	read_cfg(off, &dz);
	(void)off;
	float pad[2] = {0.0f, 0.0f};
	profile_map_axes(pf, dz, raw.touching, raw.pad, pad);

	bool qv = false;
	float qrel[4] = {0.0f, 0.0f, 0.0f, 1.0f};
	if (raw.quat_valid && (pf.caps & HWREXT_CAP_ORIENTATION) != 0) {
		float qabs[4];
		profile_map_quat(pf, raw.quat_xyzw, qabs);
		if (raw.source == HWREXT_SOURCE_CF20_BLE) {
			/* Left/right turn was mirrored: after the steam-axes remap the CF20
			 * body frame sits 180 deg about local X away from the wand frame we
			 * aim with (+Y up, -Z forward). Right-multiplying the attitude by
			 * C=(1,0,0,0) conjugates the relative rotation, qrel -> C qrel C,
			 * so at the recenter instant qrel is still identity (wand points
			 * along the new head heading) while later yaw turns follow the
			 * controller's real direction (ray dir x flips, elevation kept). */
			float qc[4] = {qabs[3], qabs[2], -qabs[1], -qabs[0]};
			for (int i = 0; i < 4; i++) {
				qabs[i] = qc[i];
			}
		}
		if (!st.origin_valid) {
			for (int i = 0; i < 4; i++) st.origin[i] = qabs[i];
			st.origin_valid = true;
			st.gen = ++g_shm->recenter_gen;
			fprintf(stderr, "fusion: %s recenter origin set (gen=%u)\n", id.c_str(), st.gen);
			fflush(stderr);
		}
		quat_relative_xyzw(st.origin, qabs, qrel);
		qv = true;
	}

	d.connected = 1;
	d.buttons = logical;
	d.trigger = trig;
	d.stick[0] = pad[0];
	d.stick[1] = pad[1];
	d.touch_active = (raw.touching && (pad[0] != 0.0f || pad[1] != 0.0f)) ? 1u : 0u;
	d.quat[0] = qrel[0];
	d.quat[1] = qrel[1];
	d.quat[2] = qrel[2];
	d.quat[3] = qrel[3];
	d.quat_valid = qv ? 1u : 0u;
	d.tick_ms = (uint32_t)now;
	g_total_packets = raw.packet_count;
	g_shm->packet_count = g_total_packets;
	update_device_count();

	if (now - st.last_log_ms > 5000) {
		st.last_log_ms = now;
		fprintf(stderr, "fusion: %s connected profile=%s role=%u buttons=0x%02x stick=(%.2f %.2f)\n",
		        id.c_str(), pf.name.c_str(), pf.role, logical, (double)pad[0], (double)pad[1]);
		fflush(stderr);
	}
}

BOOL WINAPI
ctrl_handler(DWORD type)
{
	(void)type;
	g_stop.store(true);
	return TRUE;
}

} // namespace

hwrx_ext_shm *
fusion_shm(void)
{
	return g_shm;
}

int
main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	// 1225-opt3 C1 (same treatment as posehost / hwrx-3dof): the CF20 and
	// XInput backends poll with Sleep(8), which Windows otherwise rounds up to
	// the 15.6 ms tick. Requesting 1 ms makes the loop run at ~125 Hz as the
	// code intends. Released by the OS at process exit.
	timeBeginPeriod(1);
	HANDLE mtx = CreateMutexA(nullptr, TRUE, "Local\\HuaweiXR_CF20Fusion");
	if (mtx != nullptr && GetLastError() == ERROR_ALREADY_EXISTS) {
		fprintf(stderr, "fusion: another hwrx-fusion is already running\n");
		return 0;
	}

	try {
		winrt::init_apartment(winrt::apartment_type::multi_threaded);
	} catch (...) {
	}

	// Profile directory: <exe dir>\profiles, fallback .\profiles.
	std::string dir = exe_dir() + "\\profiles";

	HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
	                                (DWORD)sizeof(hwrx_ext_shm), HWREXT_SHM_NAME);
	if (map == nullptr) {
		fprintf(stderr, "fusion: CreateFileMapping failed err=%lu\n", GetLastError());
		return 1;
	}
	g_shm = (hwrx_ext_shm *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(hwrx_ext_shm));
	if (g_shm == nullptr) {
		fprintf(stderr, "fusion: MapViewOfFile failed err=%lu\n", GetLastError());
		CloseHandle(map);
		return 1;
	}
	memset(g_shm, 0, sizeof(*g_shm));
	g_shm->magic = HWREXT_SHM_MAGIC;
	g_shm->version = HWREXT_SHM_VERSION;
	g_shm->cfg_seq = 2u;
	copy_str(g_shm->backend, sizeof(g_shm->backend), "fusion");
	g_shm->tick_ms = (uint32_t)GetTickCount64();

	discover_profiles(dir);

	// Select initial profile: numeric index from config (0 = first file), then
	// an optional explicit path/name override for manual testing.
	uint32_t index = 0;
	bool has_idx = false;
	float idx_f = env_float("HWRX_CF20_PROFILE", 0.0f, &has_idx);
	if (has_idx && idx_f > 0.0f) index = (uint32_t)idx_f;
	load_profile_by_index(index);

	std::string override_path = env_string("HWRX_FUSION_PROFILE");
	if (!override_path.empty()) {
		device_profile pf;
		std::string err;
		if (profile_load_file(override_path, &pf, &err)) {
			std::lock_guard<std::mutex> lk(g_state_mutex);
			g_profile = pf;
			copy_str(g_shm->active_profile, sizeof(g_shm->active_profile), pf.name);
			for (uint32_t i = 0; i < g_selectable_files.size(); i++) {
				if (g_selectable_files[i] == override_path) {
					g_profile_index = i;
					break;
				}
			}
		} else {
			fprintf(stderr, "fusion: HWRX_FUSION_PROFILE '%s' failed: %s\n",
			        override_path.c_str(), err.c_str());
		}
	}
	g_shm->profile_req = g_profile_index;
	g_shm->profile_gen = 0;
	g_last_profile_gen = 0;

	// Fixed offset / deadzone: environment (from hwrx.config.json) wins over
	// profile defaults; the control centre can then push live edits.
	g_shm->offset[0] = env_float("HWRX_CF20_OFFSET_RIGHT", g_profile.offset[0]);
	g_shm->offset[1] = env_float("HWRX_CF20_OFFSET_UP", g_profile.offset[1]);
	g_shm->offset[2] = env_float("HWRX_CF20_OFFSET_FORWARD", g_profile.offset[2]);
	g_shm->deadzone = clamp_deadzone(env_float("HWRX_CF20_DEADZONE", g_profile.deadzone));
	uint32_t init_role = g_profile.role <= 1 ? g_profile.role : 1;
	for (int h = 0; h < 2; h++) {
		g_hand_offsets[h][0] = g_shm->offset[0];
		g_hand_offsets[h][1] = g_shm->offset[1];
		g_hand_offsets[h][2] = g_shm->offset[2];
	}
	g_hand_offsets[1 - init_role][0] = -g_hand_offsets[init_role][0];
	g_hand_offsets_ready = true;
	load_hand_offsets();
	// The active hand's current panel values win over the last persisted file;
	// the other hand keeps its independently remembered values.
	g_shm->offset[0] = g_hand_offsets[init_role][0];
	g_shm->offset[1] = g_hand_offsets[init_role][1];
	g_shm->offset[2] = g_hand_offsets[init_role][2];
	g_shm->offset[0] = env_float("HWRX_CF20_OFFSET_RIGHT", g_hand_offsets[init_role][0]);
	g_shm->offset[1] = env_float("HWRX_CF20_OFFSET_UP", g_hand_offsets[init_role][1]);
	g_shm->offset[2] = env_float("HWRX_CF20_OFFSET_FORWARD", g_hand_offsets[init_role][2]);
	for (int k = 0; k < 3; k++) g_hand_offsets[init_role][k] = g_shm->offset[k];
	save_hand_offsets();
	g_shm->cfg_seq = 2u;
	g_shm->recenter_req = 0;
	g_shm->recenter_gen = 0;
	g_last_req = 0;

	fprintf(stderr, "fusion: dispatcher starting profile=%s offset=(%.2f %.2f %.2f) dz=%.2f\n",
	        g_profile.name.c_str(), (double)g_shm->offset[0], (double)g_shm->offset[1],
	        (double)g_shm->offset[2], (double)g_shm->deadzone);
	fflush(stderr);

	SetConsoleCtrlHandler(ctrl_handler, TRUE);

	// Layer 1: backends. CF20 BLE, then standard XInput gamepads (auto profile).
	std::vector<std::unique_ptr<fusion_backend>> backends;
	backends.push_back(make_cf20_backend());
	backends.push_back(make_xinput_backend());
	for (auto &b : backends) {
		if (strcmp(b->name(), "cf20") == 0) {
			b->set_profile(g_profile);
			g_backend = b.get();
		}
	}
	std::vector<std::thread> threads;
	for (auto &b : backends) {
		fusion_backend *bp = b.get();
		threads.emplace_back([bp]() { bp->run(g_stop, publish_report); });
	}

	// Dispatcher main loop: heartbeat, profile hot-switch from control centre,
	// and profile directory rescans requested by the control centre (the panel
	// touches <profiles>\.reload after adding or deleting a JSON profile).
	std::string reload_marker = dir + "\\.reload";
	auto marker_stamp = [&]() -> uint64_t {
		WIN32_FILE_ATTRIBUTE_DATA fad;
		if (!GetFileAttributesExA(reload_marker.c_str(), GetFileExInfoStandard, &fad)) {
			return 0;
		}
		return ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | (uint64_t)fad.ftLastWriteTime.dwLowDateTime;
	};
	uint64_t last_reload_stamp = marker_stamp();
	while (!g_stop.load()) {
		uint64_t now = GetTickCount64();
		g_shm->tick_ms = (uint32_t)now;
		uint32_t pg = g_shm->profile_gen;
		if (pg != g_last_profile_gen) {
			g_last_profile_gen = pg;
			uint32_t want = g_shm->profile_req;
			fprintf(stderr, "fusion: profile switch requested idx=%u\n", want);
			fflush(stderr);
			load_profile_by_index(want);
			g_shm->recenter_gen = g_shm->recenter_gen + 1;
			g_shm->tick_ms = (uint32_t)GetTickCount64();
		}
		uint64_t ms = marker_stamp();
		if (ms != 0 && ms != last_reload_stamp) {
			last_reload_stamp = ms;
			fprintf(stderr, "fusion: profile directory changed, rescanning\n");
			fflush(stderr);
			discover_profiles(dir);
			load_profile_by_index(g_profile_index);
			g_shm->profile_req = g_profile_index;
			g_shm->tick_ms = (uint32_t)GetTickCount64();
		}
		Sleep(100);
	}

	g_stop.store(true);
	for (auto &t : threads) {
		if (t.joinable()) t.join();
	}
	for (int i = 0; i < HWREXT_MAX_DEVICES; i++) {
		g_shm->dev[i].connected = 0;
		g_shm->dev[i].quat_valid = 0;
	}
	UnmapViewOfFile(g_shm);
	CloseHandle(map);
	try {
		winrt::uninit_apartment();
	} catch (...) {
	}
	if (mtx != nullptr) {
		ReleaseMutex(mtx);
		CloseHandle(mtx);
	}
	return 0;
}