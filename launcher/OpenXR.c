/*
 * OpenXR.exe - direct launcher for the Huawei VR Glass OpenXR runtime.
 *
 * Installed next to uninstall.exe. It starts the control centre in direct
 * boot mode (hwrx-panel.exe --boot-direct); if the official HwPCVR assistant
 * is already open, the panel stays open, shows "官方助手已打开，请关闭" and
 * waits until that assistant is closed before continuing the startup flow.
 */
#define WIN32_LEAN_AND_MEAN
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <wchar.h>

static int
file_exists(const wchar_t *path)
{
	DWORD a = GetFileAttributesW(path);
	return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

int WINAPI
wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmdline, int show)
{
	(void)inst;
	(void)prev;
	(void)cmdline;
	(void)show;

	wchar_t root[1024];
	DWORD n = GetModuleFileNameW(NULL, root, (DWORD)(sizeof(root) / sizeof(root[0])));
	if (n == 0 || n >= (DWORD)(sizeof(root) / sizeof(root[0]))) {
		MessageBoxW(NULL, L"无法确定安装目录。", L"HUAWEI XR OpenXR", MB_OK | MB_ICONERROR);
		return 1;
	}
	wchar_t *slash = wcsrchr(root, L'\\');
	if (slash == NULL) {
		MessageBoxW(NULL, L"无法确定安装目录。", L"HUAWEI XR OpenXR", MB_OK | MB_ICONERROR);
		return 1;
	}
	*slash = 0;

	wchar_t panel[1200];
	swprintf_s(panel, sizeof(panel) / sizeof(panel[0]), L"%ls\\tools\\hwrx-panel.exe", root);
	if (!file_exists(panel)) {
		MessageBoxW(NULL,
			L"未找到控制中心程序：\r\n" L"tools\\hwrx-panel.exe\r\n\r\n"
			L"请确认运行时已完整安装。",
			L"HUAWEI XR OpenXR", MB_OK | MB_ICONERROR);
		return 1;
	}

	wchar_t workdir[1200];
	swprintf_s(workdir, sizeof(workdir) / sizeof(workdir[0]), L"%ls\\tools", root);

	wchar_t command[1400];
	swprintf_s(command, sizeof(command) / sizeof(command[0]), L"\"%ls\" --boot-direct", panel);

	STARTUPINFOW si;
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_SHOWNORMAL;
	ZeroMemory(&pi, sizeof(pi));

	if (!CreateProcessW(panel, command, NULL, NULL, FALSE,
	                    CREATE_NEW_PROCESS_GROUP, NULL, workdir, &si, &pi)) {
		wchar_t msg[512];
		swprintf_s(msg, sizeof(msg) / sizeof(msg[0]),
			L"无法启动 OpenXR 运行时控制中心（错误 %lu）。\r\n\r\n%ls",
			GetLastError(), panel);
		MessageBoxW(NULL, msg, L"HUAWEI XR OpenXR", MB_OK | MB_ICONERROR);
		return 1;
	}
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return 0;
}