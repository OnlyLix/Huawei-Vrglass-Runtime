/* hwrx-light - wake the Huawei VR Glass panel and put it in 3200x1600@90.
 *
 * Same two steps the vendor assistant does, without the assistant and without
 * SteamVR:
 *   1. HID feature report 04 02 0E 01 (16 bytes) on VID_12D1&PID_107E
 *      -> the glasses switch from "phone" to "PC" mode.
 *   2. Wait for the HWV0003 display target; if it is attached but not active,
 *      force an EXTEND topology; then force 3200x1600@90 next to the primary
 *      monitor.
 *
 * Usage: hwrx-light [--timeout SEC] [--quiet]
 * Exit:  0 = panel is live at 3200x1600, 2 = timeout, 3 = no HID control
 *        interface (glasses not plugged in / wrong port).
 */
#define WIN32_LEAN_AND_MEAN
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "user32.lib")

static FILE *g_log;
static int g_quiet;

static void
logf_(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	if (!g_quiet) {
		vprintf(fmt, ap);
		printf("\n");
		fflush(stdout);
	}
	if (g_log != NULL) {
		va_start(ap, fmt);
		vfprintf(g_log, fmt, ap);
		va_end(ap);
		fprintf(g_log, "\n");
		fflush(g_log);
	}
	va_end(ap);
}

/* GUID_DEVINTERFACE_HID = {4d1e55b2-f16f-11cf-88cb-001111000030}, but the
 * first three fields are little endian in memory. */
static const GUID GUID_HID_DEV = {0x4d1e55b2,
                                 0xf16f,
                                 0x11cf,
                                 {0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};

static int
send_pc_mode(void)
{
	HDEVINFO set = SetupDiGetClassDevsA(&GUID_HID_DEV, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (set == INVALID_HANDLE_VALUE) {
		logf_("[light] SetupDiGetClassDevs failed %lu", GetLastError());
		return 0;
	}
	int sent = 0;
	for (DWORD i = 0;; i++) {
		SP_DEVICE_INTERFACE_DATA did = {0};
		did.cbSize = sizeof(did);
		if (!SetupDiEnumDeviceInterfaces(set, NULL, &GUID_HID_DEV, i, &did)) {
			break;
		}
		DWORD need = 0;
		SetupDiGetDeviceInterfaceDetailA(set, &did, NULL, 0, &need, NULL);
		if (need == 0) {
			continue;
		}
		SP_DEVICE_INTERFACE_DETAIL_DATA_A *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_A *)malloc(need + 8);
		if (det == NULL) {
			break;
		}
		det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_A);
		SP_DEVINFO_DATA dev = {0};
		dev.cbSize = sizeof(dev);
		if (!SetupDiGetDeviceInterfaceDetailA(set, &did, det, need, &need, &dev)) {
			free(det);
			continue;
		}
		char inst[512] = {0};
		SetupDiGetDeviceInstanceIdA(set, &dev, inst, sizeof(inst), NULL);
		char low[512];
		size_t k = 0;
		for (; det->DevicePath[k] != '\0' && k < sizeof(low) - 1; k++) {
			char c = det->DevicePath[k];
			low[k] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
		}
		low[k] = '\0';
		if (strstr(low, "vid_12d1") != NULL &&
		    (strstr(low, "pid_107e") != NULL || strstr(low, "pid_1092") != NULL || strstr(low, "pid_109") != NULL)) {
			HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			                       NULL, OPEN_EXISTING, 0, NULL);
			if (h != INVALID_HANDLE_VALUE) {
				/* The vendor command is 4 bytes wide, but HidD_SetFeature wants
				 * exactly the collection's feature report length: a 2 byte
				 * collection cannot carry it (that was the "failed 87" case),
				 * a longer one needs zero padding. */
				unsigned char cmd[4] = {0x04, 0x02, 0x0E, 0x01};
				ULONG feat_len = 0;
				PHIDP_PREPARSED_DATA pp = NULL;
				if (HidD_GetPreparsedData(h, &pp)) {
					HIDP_CAPS caps = {0};
					if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
						feat_len = caps.FeatureReportByteLength;
						logf_("[light] %s usagePage=0x%04X feature=%lu",
						      det->DevicePath + (strlen(det->DevicePath) > 60 ? strlen(det->DevicePath) - 60 : 0),
						      caps.UsagePage, (unsigned long)feat_len);
					}
					HidD_FreePreparsedData(pp);
				}
				if (feat_len < sizeof(cmd)) {
					logf_("[light] skip: feature report is %lu bytes, too small for the 4 byte command",
					      (unsigned long)feat_len);
				} else {
					unsigned char *buf = (unsigned char *)calloc(feat_len, 1);
					if (buf != NULL) {
						memcpy(buf, cmd, sizeof(cmd));
						if (HidD_SetFeature(h, buf, feat_len)) {
							logf_("[light] pc-mode report sent (%lu bytes)", (unsigned long)feat_len);
							sent = 1;
						} else {
							logf_("[light] HidD_SetFeature failed %lu", GetLastError());
						}
						free(buf);
					}
				}
				CloseHandle(h);
			} else {
				logf_("[light] open %s failed %lu", det->DevicePath, GetLastError());
			}
			continue;
		}
		/* The real vendor control interface is a vendor-defined HID collection
		 * on VID_12D1&PID_107E whose device path is generic
		 * (hid#class_03&subclass_00&prot_00#...) and does not contain vid/pid.
		 * Match it by HID attributes instead (feature report length 128). */
		{
			HANDLE h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			                       NULL, OPEN_EXISTING, 0, NULL);
			HIDD_ATTRIBUTES attr = {0};
			attr.Size = sizeof(attr);
			if (h != INVALID_HANDLE_VALUE && HidD_GetAttributes(h, &attr) &&
			    attr.VendorID == 0x12D1 && attr.ProductID == 0x107E) {
				unsigned char cmd[4] = {0x04, 0x02, 0x0E, 0x01};
				ULONG feat_len = 0;
				unsigned page = 0;
				PHIDP_PREPARSED_DATA pp = NULL;
				if (HidD_GetPreparsedData(h, &pp)) {
					HIDP_CAPS caps = {0};
					if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) {
						feat_len = caps.FeatureReportByteLength;
						page = caps.UsagePage;
					}
					HidD_FreePreparsedData(pp);
				}
				logf_("[light] control %s usagePage=0x%04X feature=%lu", inst, page, (unsigned long)feat_len);
				if (feat_len >= sizeof(cmd)) {
					unsigned char *buf = (unsigned char *)calloc(feat_len, 1);
					if (buf != NULL) {
						memcpy(buf, cmd, sizeof(cmd));
						if (HidD_SetFeature(h, buf, feat_len)) {
							logf_("[light] pc-mode report sent via PID_107E control (%lu bytes)",
							      (unsigned long)feat_len);
							sent = 1;
						} else {
							logf_("[light] PID_107E HidD_SetFeature failed %lu", GetLastError());
						}
						free(buf);
					}
				} else if (feat_len > 0) {
					logf_("[light] PID_107E control feature=%lu too small", (unsigned long)feat_len);
				}
			}
			if (h != INVALID_HANDLE_VALUE) {
				CloseHandle(h);
			}
		}
		free(det);
	}
	SetupDiDestroyDeviceInfoList(set);
	if (!sent) {
		logf_("[light] no VID_12D1&PID_107E control interface (glasses unplugged?)");
	}
	return sent;
}

/* Monitor whose device id mentions HWV0003; returns the adapter device name
 * (e.g. \\.\DISPLAY2) and whether it is part of the desktop right now. */
static int
find_glass(char *name, size_t nlen)
{
	int found = 0;
	name[0] = '\0';
	DISPLAY_DEVICEA ad = {0};
	ad.cb = sizeof(ad);
	for (DWORD a = 0; EnumDisplayDevicesA(NULL, a, &ad, 0); a++) {
		DISPLAY_DEVICEA md = {0};
		md.cb = sizeof(md);
		for (DWORD m = 0; EnumDisplayDevicesA(ad.DeviceName, m, &md, 0); m++) {
			if (strstr(md.DeviceID, "HWV0003") != NULL || strstr(md.DeviceID, "hwv0003") != NULL) {
				snprintf(name, nlen, "%s", ad.DeviceName);
				found = (ad.StateFlags & DISPLAY_DEVICE_ACTIVE) ? 2 : 1;
				return found;
			}
			ZeroMemory(&md, sizeof(md));
			md.cb = sizeof(md);
		}
		ZeroMemory(&ad, sizeof(ad));
		ad.cb = sizeof(ad);
	}
	/* No HWV0003 id: fall back to any 3200x1600 mode monitor that is not primary. */
	ZeroMemory(&ad, sizeof(ad));
	ad.cb = sizeof(ad);
	for (DWORD a = 0; EnumDisplayDevicesA(NULL, a, &ad, 0); a++) {
		DEVMODEA dm = {0};
		dm.dmSize = sizeof(dm);
		if (EnumDisplaySettingsA(ad.DeviceName, ENUM_CURRENT_SETTINGS, &dm)) {
			if (dm.dmPelsWidth == 3200 && dm.dmPelsHeight == 1600) {
				snprintf(name, nlen, "%s", ad.DeviceName);
				return (ad.StateFlags & DISPLAY_DEVICE_ACTIVE) ? 2 : 1;
			}
		}
		ZeroMemory(&ad, sizeof(ad));
		ad.cb = sizeof(ad);
	}
	return 0;
}

static int
extend_topology(void)
{
	LONG r = SetDisplayConfig(0, NULL, 0, NULL, SDC_TOPOLOGY_EXTEND | SDC_APPLY);
	return r == ERROR_SUCCESS;
}

static int
force_mode(const char *name, int x, int y)
{
	DEVMODEA dm = {0};
	dm.dmSize = sizeof(dm);
	if (!EnumDisplaySettingsA(name, ENUM_CURRENT_SETTINGS, &dm)) {
		return 0;
	}
	dm.dmPelsWidth = 3200;
	dm.dmPelsHeight = 1600;
	dm.dmDisplayFrequency = 90;
	dm.dmPosition.x = x;
	dm.dmPosition.y = y;
	dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_POSITION;
	LONG r = ChangeDisplaySettingsExA(name, &dm, NULL, CDS_UPDATEREGISTRY, NULL);
	if (r != DISP_CHANGE_SUCCESSFUL) {
		logf_("[light] set 3200x1600 on %s failed, code %ld", name, (long)r);
		return 0;
	}
	return 1;
}

static int
glass_is_3200(const char *name)
{
	DEVMODEA dm = {0};
	dm.dmSize = sizeof(dm);
	if (!EnumDisplaySettingsA(name, ENUM_CURRENT_SETTINGS, &dm)) {
		return 0;
	}
	return dm.dmPelsWidth == 3200 && dm.dmPelsHeight == 1600 && dm.dmDisplayFrequency == 90;
}

/* The panel can sit in a dark display-sleep latch where Windows still reports
 * 3200x1600@90. A physical replug wakes it by re-initialising the mode; do the
 * same in software by briefly switching refresh rate (90 -> 70 -> 90). */
static void
wake_panel_mode(const char *name)
{
	DEVMODEA cur = {0};
	cur.dmSize = sizeof(cur);
	if (!EnumDisplaySettingsA(name, ENUM_CURRENT_SETTINGS, &cur)) {
		return;
	}
	if (cur.dmPelsWidth != 3200 || cur.dmPelsHeight != 1600) {
		return;
	}
	DEVMODEA step = cur;
	step.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_POSITION;
	step.dmDisplayFrequency = (cur.dmDisplayFrequency == 90) ? 70 : 90;
	LONG r = ChangeDisplaySettingsExA(name, &step, NULL, CDS_FULLSCREEN, NULL);
	logf_("[light] wake: %luHz -> %luHz code=%ld", (unsigned long)cur.dmDisplayFrequency,
	      (unsigned long)step.dmDisplayFrequency, (long)r);
	Sleep(700);
	step.dmDisplayFrequency = 90;
	r = ChangeDisplaySettingsExA(name, &step, NULL, CDS_UPDATEREGISTRY, NULL);
	logf_("[light] wake: restore %luHz code=%ld", (unsigned long)step.dmDisplayFrequency, (long)r);
	Sleep(600);
}

int
main(int argc, char **argv)
{
	int timeout = 30;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
			timeout = atoi(argv[++i]);
		} else if (strcmp(argv[i], "--quiet") == 0) {
			g_quiet = 1;
		}
	}

	char logpath[MAX_PATH] = {0};
	GetModuleFileNameA(NULL, logpath, sizeof(logpath));
	char *dot = strrchr(logpath, '.');
	if (dot) {
		strcpy(dot, ".log");
	}
	g_log = fopen(logpath, "a");

	/* Primary monitor width, so the panel lands to its right. */
	int px = 2560, py = -1600;
	{
		DEVMODEA dm = {0};
		dm.dmSize = sizeof(dm);
		if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm)) {
			px = (int)dm.dmPelsWidth;
			py = 0;
		}
	}

	logf_("=== hwrx-light %s ===", "start");
	int hid = send_pc_mode();
	int hid_retry = 0;

	/* Wake a panel stuck in the dark display-sleep latch: toggle 90 -> 70 -> 90. */
	{
		char wname[64];
		if (find_glass(wname, sizeof(wname)) == 2 && glass_is_3200(wname)) {
			wake_panel_mode(wname);
		}
	}

	int64_t t0 = GetTickCount64();
	const char *last = "waiting";
	for (;;) {
		/* Check at the top as well: the "mode forced / topology extended"
		 * branches below `continue` and must not bypass the deadline. */
		if ((int64_t)(GetTickCount64() - t0) > (int64_t)timeout * 1000) {
			logf_("[light] TIMEOUT after %ds: %s (hid=%d)", timeout, last, hid);
			if (g_log) fclose(g_log);
			return hid ? 2 : 3;
		}
		/* Right after a USB re-enumeration the control collection can show up
		 * a moment later than the display node: keep trying while we wait. */
		if (!hid && hid_retry < 15) {
			hid_retry++;
			hid = send_pc_mode();
			if (hid) {
				logf_("[light] pc-mode report sent after retry %d", hid_retry);
			}
		}
		char name[64];
		int st = find_glass(name, sizeof(name));
		if (st == 2) {
			if (glass_is_3200(name)) {
				logf_("[light] OK: %s is 3200x1600", name);
				if (g_log) fclose(g_log);
				return 0;
			}
			if (force_mode(name, px, py)) {
				logf_("[light] forced mode on %s", name);
				Sleep(1500);
				continue;
			}
			last = "mode rejected";
		} else if (st == 1) {
			if (extend_topology()) {
				logf_("[light] EXTEND applied, panel should attach");
				last = "extend applied";
				Sleep(2000);
				continue;
			}
			last = "extend failed";
		} else {
			last = "panel not enumerated";
		}

		Sleep(1000);
	}
}
