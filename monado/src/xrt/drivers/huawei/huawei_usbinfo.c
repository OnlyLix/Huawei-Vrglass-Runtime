// Copyright 2026, The Monado Contributors.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  OS-level USB identification for the Huawei VR Glass (CV10) and the
 *         6DoF kit (P1-2 / P5-3 fallback for serial and firmware revision).
 * @ingroup drv_huawei
 */

#include "huawei_usbinfo.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>

#pragma comment(lib, "hid.lib")
#pragma comment(lib, "setupapi.lib")

static void
w2u8(const wchar_t *src, char *dst, size_t dstsz)
{
	if (dstsz == 0) {
		return;
	}
	dst[0] = '\0';
	if (src == NULL || src[0] == L'\0') {
		return;
	}
	int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)dstsz, NULL, NULL);
	if (n <= 0) {
		dst[0] = '\0';
	}
	dst[dstsz - 1] = '\0';
}

/*! Read product and serial strings from every present HID interface. */
static void
query_hid(struct hw_usb_ids *out)
{
	GUID guid;
	HidD_GetHidGuid(&guid);
	HDEVINFO set = SetupDiGetClassDevsA(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (set == INVALID_HANDLE_VALUE) {
		return;
	}

	int best_score = 0;
	for (DWORD i = 0; i < 256; i++) {
		SP_DEVICE_INTERFACE_DATA did;
		memset(&did, 0, sizeof(did));
		did.cbSize = sizeof(did);
		if (!SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &did)) {
			break;
		}
		DWORD need = 0;
		SetupDiGetDeviceInterfaceDetailW(set, &did, NULL, 0, &need, NULL);
		if (need == 0) {
			continue;
		}
		SP_DEVICE_INTERFACE_DETAIL_DATA_W *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(need);
		if (det == NULL) {
			continue;
		}
		det->cbSize = sizeof(*det);
		if (SetupDiGetDeviceInterfaceDetailW(set, &did, det, need, &need, NULL)) {
			// Query-only open: the device interface only has to answer the
			// string descriptors, no read/write access is needed.
			HANDLE h = CreateFileW(det->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
			                       OPEN_EXISTING, 0, NULL);
			if (h != INVALID_HANDLE_VALUE) {
				wchar_t wp[256] = {0};
				if (HidD_GetProductString(h, wp, sizeof(wp))) {
					char prod[128];
					char serial[64] = "";
					w2u8(wp, prod, sizeof(prod));
					wchar_t ws[256] = {0};
					if (HidD_GetSerialNumberString(h, ws, sizeof(ws))) {
						w2u8(ws, serial, sizeof(serial));
					}
					if (strstr(prod, "HUAWEI GLASS") != NULL && strstr(prod, "CV10") != NULL) {
						// Several Huawei HID interfaces carry a placeholder serial
						// ("1"); the CV10 one answers with the real per-unit serial.
						int score = (int)strlen(serial) + 100;
						if (serial[0] != '\0' && serial[0] != '1' && score > best_score) {
							best_score = score;
							strncpy(out->serial, serial, sizeof(out->serial) - 1);
							out->has_serial = true;
						}
					} else if (strstr(prod, "6DoF") != NULL) {
						if (serial[0] != '\0') {
							strncpy(out->kit_serial, serial, sizeof(out->kit_serial) - 1);
							out->has_kit = true;
						}
					}
				}
				CloseHandle(h);
			}
		}
		free(det);
	}
	SetupDiDestroyDeviceInfoList(set);
}

/*! Read the USB bcdDevice release (REV_xxxx) from the CV10 composite device. */
static void
query_usb_release(struct hw_usb_ids *out)
{
	HDEVINFO set = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
	if (set == INVALID_HANDLE_VALUE) {
		return;
	}
	for (DWORD i = 0; i < 256; i++) {
		SP_DEVINFO_DATA dev;
		memset(&dev, 0, sizeof(dev));
		dev.cbSize = sizeof(dev);
		if (!SetupDiEnumDeviceInfo(set, i, &dev)) {
			break;
		}
		wchar_t wid[512] = {0};
		if (!SetupDiGetDeviceInstanceIdW(set, &dev, wid, sizeof(wid) / sizeof(wid[0]), NULL)) {
			continue;
		}
		char id[512];
		w2u8(wid, id, sizeof(id));
		// Composite device only (no &MI_xx): USB\VID_12D1&PID_1092\<serial>.
		if (strstr(id, "VID_12D1&PID_1092\\") == NULL) {
			continue;
		}
		wchar_t hw[1024] = {0};
		if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, NULL, (PBYTE)hw,
		                                        sizeof(hw), NULL)) {
			continue;
		}
		for (size_t off = 0; off < sizeof(hw) / sizeof(hw[0]);) {
			wchar_t *s = &hw[off];
			size_t len = wcslen(s);
			if (len == 0) {
				break;
			}
			char hs[256];
			w2u8(s, hs, sizeof(hs));
			const char *rev = strstr(hs, "REV_");
			if (rev != NULL && strlen(rev) >= 8) {
				char r[5] = {rev[4], rev[5], rev[6], rev[7], '\0'};
				strncpy(out->fw_rev, r, sizeof(out->fw_rev) - 1);
				out->has_fw = true;
			}
			off += len + 1;
		}
		if (out->has_fw) {
			break;
		}
	}
	SetupDiDestroyDeviceInfoList(set);
}

bool
hw_usb_query_ids(struct hw_usb_ids *out)
{
	if (out == NULL) {
		return false;
	}
	memset(out, 0, sizeof(*out));
	query_hid(out);
	query_usb_release(out);
	return out->has_serial || out->has_fw || out->has_kit;
}
#else
bool
hw_usb_query_ids(struct hw_usb_ids *out)
{
	if (out != NULL) {
		memset(out, 0, sizeof(*out));
	}
	return false;
}
#endif