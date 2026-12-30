/* Work around pcCastScreen\Hmd.dll picking the wrong HID collection on PID_107E.
 *
 * The official Hmd.dll HID locator only checks VID=12D1 / PID=107E and opens the
 * first matching HID interface.  Windows exposes two HID interfaces on that USB
 * composite device:
 *   - consumer control (UsagePage 0x000C), FeatureReportByteLength = 0;
 *   - vendor-defined control (UsagePage 0x00FF), FeatureReportByteLength = 128.
 * When the consumer collection enumerates first, Hmd.dll's enableHmdImu() and
 * setPCMode() call HidD_SetFeature on the wrong collection and silently fail.
 *
 * This in-process IAT patch touches only Hmd.dll's own CreateFileA import: when
 * Hmd.dll tries to open the 12D1:107E collection that has no usable feature
 * report, return INVALID_HANDLE_VALUE so its loop proceeds to the vendor
 * collection.  Nothing on disk, in the registry, or in other processes changes.
 */
#ifndef HWRX_HMD_HID_FIX_H
#define HWRX_HMD_HID_FIX_H

#include <windows.h>
#include <hidsdi.h>
#include <hidpi.h>

typedef HANDLE (WINAPI *HwrxCreateFileAFn)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);

static HwrxCreateFileAFn g_hwrx_hmd_real_CreateFileA = NULL;
static int g_hwrx_hmd_hid_skipped = 0;

static HANDLE WINAPI
hwrx_hmd_CreateFileA_filter(LPCSTR path, DWORD access, DWORD share,
                            LPSECURITY_ATTRIBUTES sa, DWORD disp,
                            DWORD flags, HANDLE tmpl)
{
	HANDLE h = g_hwrx_hmd_real_CreateFileA(path, access, share, sa, disp, flags, tmpl);
	if (h == INVALID_HANDLE_VALUE)
		return h;
	PHIDP_PREPARSED_DATA ppd = NULL;
	if (HidD_GetPreparsedData(h, &ppd)) {
		HIDP_CAPS caps;
		memset(&caps, 0, sizeof(caps));
		NTSTATUS st = HidP_GetCaps(ppd, &caps);
		HidD_FreePreparsedData(ppd);
		if (st == HIDP_STATUS_SUCCESS && (caps.UsagePage != 0x00FF || caps.FeatureReportByteLength < 4)) {
			HIDD_ATTRIBUTES attr;
			memset(&attr, 0, sizeof(attr));
			attr.Size = sizeof(attr);
			if (HidD_GetAttributes(h, &attr) &&
			    attr.VendorID == 0x12D1 && attr.ProductID == 0x107E) {
				/* Skip the consumer-control collection; Hmd.dll's loop continues. */
				CloseHandle(h);
				g_hwrx_hmd_hid_skipped++;
				SetLastError(ERROR_ACCESS_DENIED);
				return INVALID_HANDLE_VALUE;
			}
		}
	}
	return h;
}

/* Patch only the CreateFileA slot in Hmd.dll's import table. Returns 1 on success. */
static int
hwrx_hmd_patch_createfilea(HMODULE mod)
{
	BYTE *base = (BYTE *)mod;
	IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
	if (dos == NULL || dos->e_magic != IMAGE_DOS_SIGNATURE)
		return 0;
	IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE)
		return 0;
	DWORD rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
	if (rva == 0)
		return 0;
	IMAGE_IMPORT_DESCRIPTOR *desc = (IMAGE_IMPORT_DESCRIPTOR *)(base + rva);
	int patched = 0;
	for (; desc->Name != 0; desc++) {
		IMAGE_THUNK_DATA *orig = (IMAGE_THUNK_DATA *)(base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
		IMAGE_THUNK_DATA *iat = (IMAGE_THUNK_DATA *)(base + desc->FirstThunk);
		for (; orig->u1.AddressOfData != 0; orig++, iat++) {
			if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal))
				continue;
			IMAGE_IMPORT_BY_NAME *ibn = (IMAGE_IMPORT_BY_NAME *)(base + orig->u1.AddressOfData);
			if (strcmp((const char *)ibn->Name, "CreateFileA") != 0)
				continue;
			DWORD old = 0;
			if (VirtualProtect(&iat->u1.Function, sizeof(void *), PAGE_READWRITE, &old)) {
				g_hwrx_hmd_real_CreateFileA = (HwrxCreateFileAFn)(void *)iat->u1.Function;
				iat->u1.Function = (ULONG_PTR)hwrx_hmd_CreateFileA_filter;
				VirtualProtect(&iat->u1.Function, sizeof(void *), old, &old);
				patched++;
			}
		}
	}
	return patched;
}

#endif /* HWRX_HMD_HID_FIX_H */
