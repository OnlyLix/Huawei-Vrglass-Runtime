// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief Shared-memory contract for optional external input devices (v3).
 *
 * Producer: tools/fusion/hwrx-fusion.exe (dispatcher + pluggable backends).
 * Consumers: the Huawei controller driver (pose/buttons) and the control centre
 * (live offset/deadzone edit, recenter request, profile switch, status).
 *
 * v3 is source-agnostic and multi-device:
 *   - up to HWREXT_MAX_DEVICES device slots, each carrying source type
 *     (CF20 BLE / BLE HID / XInput / Raw HID / SteamVR tracker ...), role
 *     (left / right / head / waist), capability bits and already-profile-mapped
 *     logical inputs;
 *   - a global control/config block shared by the control centre;
 *   - no device-specific fields in the header: new handhelds add a backend plus
 *     a JSON profile, not a new struct.
 *
 * Pure POD, no runtime dependencies. Windows named file mapping only.
 */
#pragma once

#include <stdint.h>

#define HWREXT_SHM_NAME "Local\\HuaweiXR_ExtInput"
#define HWREXT_SHM_MAGIC 0x49455848u /* 'HXEI' */
#define HWREXT_SHM_VERSION 5u

#define HWREXT_MAX_DEVICES 4
#define HWREXT_ID_LEN 24
#define HWREXT_NAME_LEN 32
#define HWREXT_PROFILE_LEN 48
#define HWREXT_MAX_PROFILES 8
#define HWREXT_PROFILE_LIST_LEN 192

/* Device source / transport. */
#define HWREXT_SOURCE_NONE 0u
#define HWREXT_SOURCE_CF20_BLE 1u
#define HWREXT_SOURCE_BLE_HID 2u
#define HWREXT_SOURCE_XINPUT 3u
#define HWREXT_SOURCE_RAW_HID 4u
#define HWREXT_SOURCE_STEAMVR_TRACKER 5u
#define HWREXT_SOURCE_OTHER 255u

/* Device role. */
#define HWREXT_ROLE_LEFT 0u
#define HWREXT_ROLE_RIGHT 1u
#define HWREXT_ROLE_HEAD 2u
#define HWREXT_ROLE_WAIST 3u
#define HWREXT_ROLE_UNKNOWN 255u

/* Capability bits (what the device can actually provide). */
#define HWREXT_CAP_BUTTONS 0x01u
#define HWREXT_CAP_ORIENTATION 0x02u
#define HWREXT_CAP_POSITION 0x04u

/*
 * Logical input bits in struct hwrx_ext_device::buttons, already mapped by the
 * active device profile. The driver maps these straight onto the existing
 * Touch/Generic controller inputs; it no longer knows any physical button id.
 */
#define HWREXT_LBTN_TRIGGER 0x01u
#define HWREXT_LBTN_GRIP 0x02u
#define HWREXT_LBTN_PRIMARY 0x04u
#define HWREXT_LBTN_SECONDARY 0x08u
#define HWREXT_LBTN_STICK_CLICK 0x10u
#define HWREXT_LBTN_MENU 0x20u
#define HWREXT_LBTN_SYSTEM 0x40u

/*
 * Physical 6DoF-controller button mask (same order as hw_ctrl_phys_btn). A
 * profile may fill this instead of the logical bits above so the driver can
 * run the user's existing 6DoF remap table on an external device (CF20).
 */
#define HWREXT_PBTN_L_TRIGGER (1u << 0)
#define HWREXT_PBTN_L_GRIP    (1u << 1)
#define HWREXT_PBTN_L_X       (1u << 2)
#define HWREXT_PBTN_L_Y       (1u << 3)
#define HWREXT_PBTN_L_STICK   (1u << 4)
#define HWREXT_PBTN_L_MENU    (1u << 5)
#define HWREXT_PBTN_R_TRIGGER (1u << 6)
#define HWREXT_PBTN_R_GRIP    (1u << 7)
#define HWREXT_PBTN_R_A       (1u << 8)
#define HWREXT_PBTN_R_B       (1u << 9)
#define HWREXT_PBTN_R_STICK   (1u << 10)
#define HWREXT_PBTN_R_BALL    (1u << 11)

/*
 * CF20 physical button bits in the raw 20-byte notification. These are only
 * the bit indices that the CF20 backend puts in its raw report; the JSON
 * profile maps bit index 0..31 (bit i = 1<<i) to logical actions.
 */
#define HWREXT_BTN_TRIGGER 0x01u
#define HWREXT_BTN_PAD 0x02u
#define HWREXT_BTN_VOL_DOWN 0x04u
#define HWREXT_BTN_VOL_UP 0x08u
#define HWREXT_BTN_HOME 0x10u
#define HWREXT_BTN_BACK 0x20u

/* One external device slot (logical inputs + recenter-relative orientation). */
typedef struct hwrx_ext_device
{
	/*! 1 while a backend owns this slot; 0 = slot free. */
	volatile uint32_t active;
	/*! HWREXT_SOURCE_* / HWREXT_ROLE_* / HWREXT_CAP_*. */
	uint32_t source;
	uint32_t role;
	uint32_t caps;

	/*! 1 while the backend has fresh samples; 0 when stale/disconnected. */
	volatile uint32_t connected;
	/*! Logical button mask (HWREXT_LBTN_*), trigger 0..1, stick in -1..1. */
	volatile uint32_t buttons;
	volatile float trigger;
	volatile float stick[2];
	volatile uint32_t touch_active;

	/*! Orientation in OpenXR hand axes relative to the recenter origin:
	 *  quat = x, y, z, w. */
	volatile float quat[4];
	volatile uint32_t quat_valid;

	/*! Backend heartbeat for this slot (GetTickCount low 32 bits). */
	volatile uint32_t tick_ms;
	volatile uint32_t packet_count;

	/*! Stable backend device id (e.g. "cf20"), advertised name, profile name. */
	char id[HWREXT_ID_LEN];
	char name[HWREXT_NAME_LEN];
	char profile[HWREXT_PROFILE_LEN];

	/*! Physical 6DoF button mask (HWREXT_PBTN_*), 0 when unused. Kept in the
	 *  first reserved word so the struct layout and SHM version stay intact. */
	volatile uint32_t phys_buttons;
	/*! Standard Bluetooth Battery Service percentage 0..100, or UNKNOWN. */
	volatile uint32_t battery_level;
	/*! Bit 0 = battery level is valid; other bits reserved. */
	volatile uint32_t battery_flags;
	uint32_t reserved[1];
} hwrx_ext_device;

typedef struct hwrx_ext_shm
{
	/*! HWREXT_SHM_MAGIC / HWREXT_SHM_VERSION. */
	uint32_t magic;
	uint32_t version;

	/*
	 * Global control/config block written by the control centre:
	 *   cfg_seq odd while updating offset[3]/deadzone, even when stable.
	 *   offset = right (+x), up (+y), forward (+distance along head facing,
	 *   local -z) in metres.
	 *   recenter_req is incremented by the control centre to ask the
	 *   dispatcher to reset every device origin.
	 *   profile_req/profile_gen select a profile (sorted index under
	 *   tools/fusion/profiles); profile_gen is incremented on each request.
	 */
	volatile uint32_t cfg_seq;
	volatile float offset[3];
	volatile float deadzone;
	volatile uint32_t recenter_req;
	volatile uint32_t recenter_gen;
	volatile uint32_t profile_req;
	volatile uint32_t profile_gen;

	/*! Incremented by the control centre's "蓝牙连接" button to scan for an
	 *  unknown CF20 and add it to the paired-device archive. Archived devices
	 *  are reconnected automatically at startup without bumping this. */
	volatile uint32_t connect_req;

	/*! Incremented by the control centre's "删除手柄" button: the CF20 backend
	 *  disconnects the current device and removes it (or the last archived
	 *  device when idle) from the paired-device archive. */
	volatile uint32_t forget_req;

	/*! Dispatcher heartbeat and total received packet counter. */
	volatile uint32_t tick_ms;
	volatile uint32_t packet_count;

	/*! Active profile name and backend name (UTF-8, NUL terminated). */
	char active_profile[HWREXT_PROFILE_LEN];
	char backend[HWREXT_NAME_LEN];
	/*! Number of available profiles and a display list ("0=name  1=name"). */
	uint32_t profile_count;
	uint32_t device_count;
	char profile_list[HWREXT_PROFILE_LIST_LEN];

	hwrx_ext_device dev[HWREXT_MAX_DEVICES];
} hwrx_ext_shm;

/*! CF20 default fixed offset: right 0.16 m, down 0.15 m, forward 0.35 m. */
#define HWREXT_DEFAULT_OFF_RIGHT 0.16f
#define HWREXT_DEFAULT_OFF_UP (-0.15f)
#define HWREXT_DEFAULT_OFF_FORWARD 0.35f
#define HWREXT_DEFAULT_DEADZONE 0.15f