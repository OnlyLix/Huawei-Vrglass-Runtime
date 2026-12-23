// Copyright 2020, Collabora, Ltd.
// Copyright 2024-2026, NVIDIA CORPORATION.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief  Main file for Monado service.
 * @author Pete Black <pblack@collabora.com>
 * @author Jakob Bornecrantz <jakob@collabora.com>
 * @ingroup ipc
 */

#include "xrt/xrt_config_os.h"

#include "util/u_debug.h"
#include "util/u_metrics.h"
#include "util/u_logging.h"
#include "util/u_trace_marker.h"

#ifdef XRT_OS_WINDOWS
#include "util/u_windows.h"
#include <stdio.h>
#include <string.h>
#endif

#include "server/ipc_server_interface.h"

#include "target_ipc_defaults.h"
#include "target_lists.h"

DEBUG_GET_ONCE_BOOL_OPTION(exit_on_disconnect, "IPC_EXIT_ON_DISCONNECT", false)


#ifdef XRT_OS_WINDOWS
/*
 * Crash log.
 *
 * A 0xc0000005 in this process used to leave nothing behind but a WER entry
 * with a bare offset, which is useless without a PDB (we build Release). Log
 * the faulting module and the return addresses as module+offset instead, and
 * pair it with the INFO traces the compositor prints while tearing down.
 */
static LONG WINAPI
hwrx_crash_filter(EXCEPTION_POINTERS *ep)
{
	HANDLE f = CreateFileA("D:\\huawei\\monado\\service_crash.log", FILE_APPEND_DATA, FILE_SHARE_READ, NULL,
	                       OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) {
		return EXCEPTION_CONTINUE_SEARCH;
	}

	char buf[2048];
	int n = 0;
	SYSTEMTIME st;
	GetLocalTime(&st);
	n += sprintf_s(buf + n, sizeof(buf) - n, "=== %04d-%02d-%02d %02d:%02d:%02d build %s %s ===\r\n", st.wYear,
	               st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, __DATE__, __TIME__);

	void *addr = (void *)ep->ExceptionRecord->ExceptionAddress;
	HMODULE mod = NULL;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                   (LPCWSTR)addr, &mod);
	char modname[MAX_PATH] = "?";
	if (mod != NULL) {
		GetModuleFileNameA(mod, modname, sizeof(modname));
	}
	n += sprintf_s(buf + n, sizeof(buf) - n, "code=0x%08lx addr=%p mod=%s rva=0x%llx\r\n",
	               (unsigned long)ep->ExceptionRecord->ExceptionCode, addr, modname,
	               (unsigned long long)((uintptr_t)addr - (uintptr_t)mod));

	void *frames[32];
	USHORT count = CaptureStackBackTrace(0, 32, frames, NULL);
	for (USHORT i = 0; i < count && n < (int)sizeof(buf) - 160; i++) {
		HMODULE fm = NULL;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
		                   (LPCWSTR)frames[i], &fm);
		char fname[MAX_PATH] = "?";
		if (fm != NULL) {
			GetModuleFileNameA(fm, fname, sizeof(fname));
			char *leaf = strrchr(fname, '\\');
			if (leaf != NULL) {
				memmove(fname, leaf + 1, strlen(leaf) + 1);
			}
		}
		n += sprintf_s(buf + n, sizeof(buf) - n, "  #%02u %s+0x%llx\r\n", i, fname,
		               (unsigned long long)((uintptr_t)frames[i] - (uintptr_t)fm));
	}

	DWORD written = 0;
	WriteFile(f, buf, (DWORD)n, &written, NULL);
	CloseHandle(f);

	return EXCEPTION_CONTINUE_SEARCH;
}
#endif


// Insert the on load constructor to init trace marker.
U_TRACE_TARGET_SETUP(U_TRACE_WHICH_SERVICE)


int
main(int argc, char *argv[])
{
#ifdef XRT_OS_WINDOWS
	u_win_try_privilege_or_priority_from_args(U_LOGGING_INFO, argc, argv);
	SetUnhandledExceptionFilter(hwrx_crash_filter);
#endif

	u_trace_marker_init();
	u_metrics_init();

	struct ipc_server_main_info ismi = {
	    .udgci =
	        {
	            .window_title = "Monado! ✨⚡🔥",
	            .open = U_DEBUG_GUI_OPEN_AUTO,
	        },
	    .exit_on_disconnect = debug_get_bool_option_exit_on_disconnect(),
	    .socket_filename = XRT_IPC_MSG_SOCK_FILENAME,
	    .pid_filename = XRT_IPC_SERVICE_PID_FILENAME,
	};

	int ret = ipc_server_main(argc, argv, &ismi);

	u_metrics_close();

	return ret;
}
