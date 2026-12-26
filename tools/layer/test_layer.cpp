// Offline unit test for hwrx_layer core. Uses an isolated HKCU registry root
// (HWRX_LAYER_REG_ROOT) and temp folder; never touches the system Khronos keys.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "hwrx_layer.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail = 0;

#define CHECK(cond, label) do { \
	if (cond) { printf("ok: %s\n", label); } \
	else { printf("FAIL: %s (line %d)\n", label, __LINE__); g_fail++; } \
} while (0)

static void
cleanup_reg(const char *root)
{
	char sub[512];
	snprintf(sub, sizeof(sub), "%s\\Implicit", root);
	RegDeleteKeyExA(HKEY_CURRENT_USER, sub, KEY_WOW64_64KEY, 0);
	snprintf(sub, sizeof(sub), "%s\\Explicit", root);
	RegDeleteKeyExA(HKEY_CURRENT_USER, sub, KEY_WOW64_64KEY, 0);
	RegDeleteKeyExA(HKEY_CURRENT_USER, root, KEY_WOW64_64KEY, 0);
	RegDeleteKeyExA(HKEY_CURRENT_USER, "SOFTWARE\\HuaweiXR\\LayerManagerTest", KEY_WOW64_64KEY, 0);
	RegDeleteKeyExA(HKEY_CURRENT_USER, "SOFTWARE\\HuaweiXR", KEY_WOW64_64KEY, 0);
}

static void
write_file(const char *path, const char *text)
{
	FILE *f = NULL;
	fopen_s(&f, path, "wb");
	if (f != NULL) {
		fwrite(text, 1, strlen(text), f);
		fclose(f);
	}
}

static void
write_bytes(const char *path, const unsigned char *data, size_t len)
{
	FILE *f = NULL;
	fopen_s(&f, path, "wb");
	if (f != NULL) {
		fwrite(data, 1, len, f);
		fclose(f);
	}
}

int
main()
{
	char tmp[MAX_PATH];
	DWORD n = GetEnvironmentVariableA("TEMP", tmp, sizeof(tmp));
	if (n == 0) {
		strcpy_s(tmp, sizeof(tmp), ".");
	}
	char dir[MAX_PATH];
	snprintf(dir, sizeof(dir), "%s\\hwrx_layer_test", tmp);
	CreateDirectoryA(dir, NULL);

	char good[MAX_PATH], bad[MAX_PATH], dll[MAX_PATH], state[MAX_PATH];
	snprintf(good, sizeof(good), "%s\\good_layer.json", dir);
	snprintf(bad, sizeof(bad), "%s\\bad_layer.json", dir);
	snprintf(dll, sizeof(dll), "%s\\good.dll", dir);
	snprintf(state, sizeof(state), "%s\\state.txt", dir);
	write_file(dll, "x");
	write_file(good,
	           "{\n"
	           "  \"file_format_version\": \"1.0.0\",\n"
	           "  \"api_layer\": {\n"
	           "    \"name\": \"XR_APILAYER_HWRX_TEST_good\",\n"
	           "    \"library_path\": \"good.dll\",\n"
	           "    \"api_version\": \"1.0.0\",\n"
	           "    \"implementation_version\": \"1\",\n"
	           "    \"description\": \"test good layer\",\n"
	           "    \"disable_environment\": \"DISABLE_TEST_GOOD_LAYER\",\n"
	           "    \"instance_extensions\": [ { \"name\": \"XR_KHR_composition_layer_depth\", \"spec_version\": \"1\" } ],\n"
	           "    \"device_extensions\": [ { \"name\": \"XR_EXT_hand_tracking\", \"spec_version\": \"1\" } ],\n"
	           "    \"required_extensions\": [ \"XR_KHR_composition_layer_depth\", \"XR_EXT_local_floor\" ]\n"
	           "  }\n"
	           "}\n");
	write_file(bad,
	           "{\n"
	           "  \"file_format_version\": \"1.0.0\",\n"
	           "  \"api_layer\": {\n"
	           "    \"name\": \"XR_APILAYER_HWRX_TEST_bad\",\n"
	           "    \"library_path\": \"good.dll\",\n"
	           "    \"api_version\": \"1.0.0\",\n"
	           "    \"description\": \"test bad requirement\",\n"
	           "    \"required_extensions\": [ \"XR_KHR_does_not_exist\" ]\n"
	           "  }\n"
	           "}\n");

	const char *root = "SOFTWARE\\HuaweiXR\\LayerManagerTest\\ApiLayers";
	SetEnvironmentVariableA("HWRX_LAYER_REG_ROOT", root);
	SetEnvironmentVariableA("HWRX_LAYERS_STATE", state);
	SetEnvironmentVariableA("XR_API_LAYER_PATH", dir);
	cleanup_reg(root);

	/* Register good as implicit disabled (1) and bad as explicit enabled (0). */
	HKEY h = NULL;
	char sub[512];
	snprintf(sub, sizeof(sub), "%s\\Implicit", root);
	RegCreateKeyExA(HKEY_CURRENT_USER, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
	DWORD one = 1;
	RegSetValueExA(h, good, 0, REG_DWORD, (const BYTE *)&one, sizeof(one));
	RegCloseKey(h);
	snprintf(sub, sizeof(sub), "%s\\Explicit", root);
	RegCreateKeyExA(HKEY_CURRENT_USER, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
	DWORD zero = 0;
	RegSetValueExA(h, bad, 0, REG_DWORD, (const BYTE *)&zero, sizeof(zero));
	RegCloseKey(h);

	struct HwrxLayerList list;
	int count = hwrx_layers_scan(&list);
	CHECK(count == 2, "scan finds implicit good and explicit bad");
	struct HwrxLayerInfo *li_good = NULL;
	struct HwrxLayerInfo *li_bad = NULL;
	for (int i = 0; i < list.count; i++) {
		if (strstr(list.items[i].name, "good") != NULL) li_good = &list.items[i];
		if (strstr(list.items[i].name, "bad") != NULL) li_bad = &list.items[i];
	}
	CHECK(li_good != NULL && li_bad != NULL, "parsed both layer manifests");
	if (li_good != NULL) {
		CHECK(li_good->implicit == 1 && li_good->registered == 1, "good is registered implicit");
		CHECK(li_good->enabled == 0, "registry DWORD 1 means disabled");
		CHECK(li_good->compatible == 1, "good compatible with advertised runtime extensions");
		CHECK(li_good->has_disable_env == 1 &&
		          strcmp(li_good->disable_env, "DISABLE_TEST_GOOD_LAYER") == 0,
		      "records manifest disable_environment variable");
		CHECK(strstr(li_good->exts, "XR_KHR_composition_layer_depth") != NULL, "records provided extensions");
		CHECK(strstr(li_good->lib_path, "good.dll") != NULL, "resolves relative library_path");
	}
	if (li_bad != NULL) {
		CHECK(li_bad->compatible == 0, "bad missing required extension is flagged");
		CHECK(strstr(li_bad->status, "XR_KHR_does_not_exist") != NULL, "reports missing extension name");
	}

	char msg[256];
	int rc = hwrx_layer_set_enabled("XR_APILAYER_HWRX_TEST_good", 1, msg, sizeof(msg));
	CHECK(rc == 0, "enable implicit layer");
	hwrx_layers_scan(&list);
	li_good = NULL;
	for (int i = 0; i < list.count; i++) {
		if (strstr(list.items[i].name, "good") != NULL) li_good = &list.items[i];
	}
	CHECK(li_good != NULL && li_good->enabled == 1, "layer reports enabled after toggle");

	/* Per-app rule built for MyGame.exe only. */
	CHECK(hwrx_layer_set_app_rule("C:\\Games\\MyGame.exe", "XR_APILAYER_HWRX_TEST_good", 1) == 0,
	      "save per-app rule");
	struct HwrxLayerEnv env;
	hwrx_layer_build_env("D:\\Other\\MyGame.exe", &env);
	CHECK(strstr(env.enable, "XR_APILAYER_HWRX_TEST_good") != NULL, "per-app enable injects layer name");
	CHECK(strstr(env.path, "hwrx_layer_test") != NULL, "per-app enable injects layer directory");
	hwrx_layer_build_env("OtherGame.exe", &env);
	CHECK(strstr(env.enable, "XR_APILAYER_HWRX_TEST_good") == NULL, "rule not applied to another exe");
	CHECK(hwrx_layer_set_app_rule("MyGame.exe", "XR_APILAYER_HWRX_TEST_good", 0) == 0,
	      "save per-app disable rule");
	hwrx_layer_build_env("MyGame.exe", &env);
	CHECK(env.disable_env_count == 1 && strcmp(env.disable_envs[0], "DISABLE_TEST_GOOD_LAYER") == 0,
	      "per-app disable injects implicit disable_environment");
	CHECK(env.disable[0] == '\0', "implicit per-app disable does not rely on XR_DISABLE_API_LAYERS");
	{
		struct HwrxAppRule rules[8];
		int nr = hwrx_layer_list_app_rules(rules, 8);
		CHECK(nr == 1, "lists saved per-app rule");
		CHECK(nr == 1 && strcmp(rules[0].exe, "mygame.exe") == 0 && rules[0].enable == 0,
		      "rule records normalized exe and state");
		CHECK(hwrx_layer_delete_app_rule("C:\\Other\\MyGame.exe", "XR_APILAYER_HWRX_TEST_good") == 0,
		      "delete per-app rule");
		CHECK(hwrx_layer_list_app_rules(rules, 8) == 0, "rule gone after delete");
		hwrx_layer_set_app_rule("MyGame.exe", "XR_APILAYER_HWRX_TEST_good", 0);
	}

	/* Incompatible layer must never be enabled through the env builder. */
	int brc = hwrx_layer_set_enabled("XR_APILAYER_HWRX_TEST_bad", 1, msg, sizeof(msg));
	CHECK(brc != 0 && strstr(msg, "refuse") != NULL, "incompatible layer is refused");
	hwrx_layer_build_env("OtherGame.exe", &env);
	CHECK(strstr(env.enable, "XR_APILAYER_HWRX_TEST_bad") == NULL, "incompatible layer skipped by env builder");

	rc = hwrx_layer_disable_all(msg, sizeof(msg));
	CHECK(rc == 0, "disable-all succeeds under test root");
	hwrx_layers_scan(&list);
	for (int i = 0; i < list.count; i++) {
		CHECK(list.items[i].enabled == 0, "all layers disabled after disable-all");
	}
	hwrx_layer_build_env("MyGame.exe", &env);
	CHECK(env.disable[0] == '\0' && env.enable[0] == '\0' && env.disable_env_count == 0,
	      "per-app rules cleared by disable-all");

	/* Duplicate-name implicit x64/x86 manifests (OFXR Bridge shape) and x86 DLL detection. */
	char x86dll[MAX_PATH], dup64[MAX_PATH], dup86[MAX_PATH];
	snprintf(x86dll, sizeof(x86dll), "%s\\x86_layer.dll", dir);
	snprintf(dup64, sizeof(dup64), "%s\\dup64.json", dir);
	snprintf(dup86, sizeof(dup86), "%s\\dup86.json", dir);
	unsigned char pe[0x80];
	memset(pe, 0, sizeof(pe));
	pe[0] = 'M';
	pe[1] = 'Z';
	*(DWORD *)(pe + 0x3C) = 0x40;
	memcpy(pe + 0x40, "PE\0\0", 4);
	*(WORD *)(pe + 0x44) = 0x014c; /* IMAGE_FILE_MACHINE_I386 */
	write_bytes(x86dll, pe, sizeof(pe));
	write_file(dup64,
	           "{\n  \"file_format_version\": \"1.0.0\",\n  \"api_layer\": {\n"
	           "    \"name\": \"XR_APILAYER_HWRX_TEST_dup\",\n"
	           "    \"library_path\": \"good.dll\",\n"
	           "    \"disable_environment\": \"DISABLE_TEST_DUP\",\n"
	           "    \"description\": \"dup x64\"\n  }\n}\n");
	write_file(dup86,
	           "{\n  \"file_format_version\": \"1.0.0\",\n  \"api_layer\": {\n"
	           "    \"name\": \"XR_APILAYER_HWRX_TEST_dup\",\n"
	           "    \"library_path\": \"x86_layer.dll\",\n"
	           "    \"disable_environment\": \"DISABLE_TEST_DUP\",\n"
	           "    \"description\": \"dup x86\"\n  }\n}\n");
	snprintf(sub, sizeof(sub), "%s\\Implicit", root);
	RegCreateKeyExA(HKEY_CURRENT_USER, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &h, NULL);
	DWORD zero_dup = 0;
	RegSetValueExA(h, dup64, 0, REG_DWORD, (const BYTE *)&zero_dup, sizeof(zero_dup));
	RegSetValueExA(h, dup86, 0, REG_DWORD, (const BYTE *)&zero_dup, sizeof(zero_dup));
	RegCloseKey(h);
	hwrx_layers_scan(&list);
	struct HwrxLayerInfo *dup_a = NULL, *dup_b = NULL;
	for (int i = 0; i < list.count; i++) {
		if (strcmp(list.items[i].name, "XR_APILAYER_HWRX_TEST_dup") == 0) {
			if (strstr(list.items[i].manifest, "dup64") != NULL) dup_a = &list.items[i];
			if (strstr(list.items[i].manifest, "dup86") != NULL) dup_b = &list.items[i];
		}
	}
	CHECK(dup_a != NULL && dup_b != NULL, "scan finds both duplicate-name manifests");
	CHECK(dup_a != NULL && dup_a->compatible == 1, "x64 duplicate is compatible");
	CHECK(dup_b != NULL && dup_b->compatible == 0 && strstr(dup_b->status, "32-bit") != NULL,
	      "x86 duplicate is flagged incompatible");
	if (dup_a != NULL && dup_b != NULL) {
		char name_dup[MAX_PATH];
		strcpy_s(name_dup, sizeof(name_dup), dup_a->name);
		char m86[MAX_PATH];
		strcpy_s(m86, sizeof(m86), dup_b->manifest);
		CHECK(hwrx_layer_set_enabled(name_dup, 0, msg, sizeof(msg)) == 0,
		      "disable duplicate-name layer by name");
		CHECK(hwrx_layer_set_enabled(name_dup, 1, msg, sizeof(msg)) == 0,
		      "enable duplicate-name layer by name");
		struct HwrxLayerList after;
		hwrx_layers_scan(&after);
		int e64 = -1, e86 = -1;
		for (int i = 0; i < after.count; i++) {
			if (strstr(after.items[i].manifest, "dup64") != NULL) e64 = after.items[i].enabled;
			if (strstr(after.items[i].manifest, "dup86") != NULL) e86 = after.items[i].enabled;
		}
		CHECK(e64 == 1 && e86 == 1,
		      "name toggle enables both duplicate manifests (x86 stays registered for 3rd-party watchdog)");
		CHECK(hwrx_layer_set_enabled(m86, 1, msg, sizeof(msg)) != 0 && strstr(msg, "refuse") != NULL,
		      "explicit manifest enable refuses x86 duplicate");
		CHECK(hwrx_layer_set_enabled(name_dup, 0, msg, sizeof(msg)) == 0,
		      "disable duplicate-name layer again");
		hwrx_layer_set_app_rule("DupGame.exe", name_dup, 0);
		hwrx_layer_build_env("DupGame.exe", &env);
		CHECK(env.disable_env_count == 1 && strcmp(env.disable_envs[0], "DISABLE_TEST_DUP") == 0,
		      "duplicate-name implicit disable emits one disable_environment");
		hwrx_layer_clear_app_rules();
	}

	cleanup_reg(root);
	DeleteFileA(good);
	DeleteFileA(bad);
	DeleteFileA(dll);
	DeleteFileA(x86dll);
	DeleteFileA(dup64);
	DeleteFileA(dup86);
	DeleteFileA(state);
	RemoveDirectoryA(dir);

	if (g_fail == 0) {
		printf("layer manager tests: ALL PASS\n");
		return 0;
	}
	printf("layer manager tests: %d FAILED\n", g_fail);
	return 1;
}