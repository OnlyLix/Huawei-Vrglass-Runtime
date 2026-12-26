// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Shared core for the HWRX OpenXR API Layer manager (hwrx-layer).
 *
 * The OpenXR loader assembles API layers before xrCreateInstance, so layers
 * are configured outside the runtime: implicit layers through the Khronos
 * registry, explicit layers through the registry or XR_API_LAYER_PATH /
 * XR_ENABLE_API_LAYERS. This file discovers manifests, checks them against the
 * extensions our runtime advertises, toggles global state and builds the
 * per-application environment used by the launcher.
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HL_MAX_LAYERS 32
#define HL_NAME_LEN 128
#define HL_DESC_LEN 256
#define HL_PATH_LEN 600
#define HL_STATUS_LEN 256
#define HL_EXTS_LEN 512
#define HL_MAX_RULES 32
#define HL_MAX_ENV 32

struct HwrxAppRule
{
	char exe[HL_NAME_LEN];
	char layer[HL_NAME_LEN];
	int enable;
};

struct HwrxLayerInfo
{
	char name[HL_NAME_LEN];
	char desc[HL_DESC_LEN];
	char lib_path[HL_PATH_LEN];
	char manifest[HL_PATH_LEN];
	int implicit;   /* 1 = implicit layer, 0 = explicit */
	int hive;       /* 0 = HKLM, 1 = HKCU, -1 = not registered (found via env path) */
	int registered; /* found under ApiLayers\Explicit/Implicit */
	int enabled;    /* effective: registry DWORD == 0 */
	int compatible; /* 1 = manifest ok and declared requirements are met */
	int is_x86;     /* 1 = DLL PE header says 32-bit x86 */
	int has_disable_env; /* manifest declares disable_environment (required for implicit layers) */
	char disable_env[HL_NAME_LEN]; /* manifest disable_environment env var name, "" if none */
	char status[HL_STATUS_LEN];
	char exts[HL_EXTS_LEN];
};

struct HwrxLayerList
{
	int count;
	struct HwrxLayerInfo items[HL_MAX_LAYERS];
};

struct HwrxLayerEnv
{
	char path[2048];    /* XR_API_LAYER_PATH */
	char enable[1024];  /* XR_ENABLE_API_LAYERS */
	char disable[1024]; /* XR_DISABLE_API_LAYERS (explicit layers) */
	int disable_env_count; /* implicit layers disabled via manifest disable_environment vars */
	char disable_envs[HL_MAX_ENV][HL_NAME_LEN];
};

int hwrx_layers_scan(struct HwrxLayerList *out);
int hwrx_layer_set_enabled(const char *name_or_manifest, int enable, char *msg, size_t msg_len);
int hwrx_layer_disable_all(char *msg, size_t msg_len);
int hwrx_layer_set_app_rule(const char *exe, const char *layer, int enable);
int hwrx_layer_list_app_rules(struct HwrxAppRule *out, int max_count);
int hwrx_layer_delete_app_rule(const char *exe, const char *layer);
int hwrx_layer_clear_app_rules(void);
int hwrx_layer_elevated_action(const char *action, const char *arg, char *msg, size_t msg_len);
int hwrx_layer_build_env(const char *exe, struct HwrxLayerEnv *out);
int hwrx_layer_main(int argc, wchar_t **argv);

#ifdef __cplusplus
}
#endif