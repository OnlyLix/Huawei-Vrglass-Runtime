// host_guard.cpp - SteamVR watchdog, service watchdog and the in-process
// launch guard that keeps the vendor driver from starting SteamVR.
#include <windows.h>
#include <tlhelp32.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <string>

#include "host_internal.h"
// ---- SteamVR watchdog ---------------------------------------------------
// The vendor assistant treats the DirectMode display removal during driver
// init as "headset unplugged" and launches SteamVR to recover. Our runtime
// owns the headset, so any SteamVR process that shows up is terminated.
static volatile LONG g_watchdog_stop = 0;

static bool name_is_steamvr(const char* n)
{
    static const char* kNames[] = {"vrserver.exe", "vrmonitor.exe", "vrcompositor.exe",
                                   "vrdashboard.exe", "vrstartup.exe", "vrmonitor_secure.exe"};
    for (auto k : kNames) {
        if (_stricmp(n, k) == 0) return true;
    }
    return false;
}

static int collect_steamvr(DWORD* pids, int max)
{
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(pe);
    if (Process32First(snap, &pe)) {
        do {
            if (!name_is_steamvr(pe.szExeFile)) continue;
            if (n < max) pids[n++] = pe.th32ProcessID;
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return n;
}

static BOOL CALLBACK watchdog_close_window(HWND h, LPARAM lp)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == (DWORD)lp) PostMessageW(h, WM_CLOSE, 0, 0);
    return TRUE;
}

// ---- Service watchdog ---------------------------------------------------
// This host holds the "HwPCVRAssistant.exe" mutex, which is what keeps the
// official assistant from launching behind our back. The side effect: if
// monado-service goes away, a leftover posehost keeps holding that mutex, and
// the hand-over to the official assistant then burns its whole 5 s retry
// budget waiting for a lock nobody will ever release. So when the host runs as
// part of our runtime, it exits soon after the service disappears.
static bool process_running(const wchar_t* name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, name) == 0) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

DWORD WINAPI service_watchdog_thread(LPVOID param)
{
    (void)param;
    bool seen = false;
    DWORD unseen_since = 0;
    // Give the runtime time to bring the service up; never exit before it was
    // actually seen, or a slow start would kill the pose source.
    for (int i = 0; i < 40; i++) {
        if (process_running(L"monado-service.exe")) { seen = true; break; }
        Sleep(250);
    }
    if (!seen) logf_("service watchdog: monado-service never appeared, staying up");

    while (InterlockedCompareExchange(&g_watchdog_stop, 0, 0) == 0) {
        if (!seen) break;
        if (process_running(L"monado-service.exe")) {
            unseen_since = 0;
            Sleep(500);
            continue;
        }
        if (unseen_since == 0) {
            unseen_since = GetTickCount();
            logf_("service watchdog: monado-service gone, waiting briefly");
        } else if (GetTickCount() - unseen_since > 1500) {
            logf_("service watchdog: monado-service stayed gone, releasing the assistant guard mutex and exiting");
            if (g_log) fflush(g_log);
            ExitProcess(0);
        }
        Sleep(250);
    }
    return 0;
}

DWORD WINAPI watchdog_thread(LPVOID param)
{    (void)param;
    while (InterlockedCompareExchange(&g_watchdog_stop, 0, 0) == 0) {
        DWORD pids[16];
        int n = collect_steamvr(pids, 16);
        if (n == 0) {
            Sleep(2000);
            continue;
        }
        // Ask before killing. vrcompositor holds the headset panel in direct
        // mode; TerminateProcess skips its cleanup and leaves the DP sink in a
        // state Windows cannot re-attach (the CM_PROB_PHANTOM black screen that
        // needs a power cycle). WM_CLOSE lets it release the output first.
        for (int i = 0; i < n; i++) {
            EnumWindows(watchdog_close_window, (LPARAM)pids[i]);
            logf_("WATCHDOG asking pid=%lu to close", (unsigned long)pids[i]);
        }
        Sleep(1500);
        n = collect_steamvr(pids, 16);
        for (int i = 0; i < n; i++) {
            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pids[i]);
            if (!h) continue;
            if (TerminateProcess(h, 1)) {
                logf_("WATCHDOG killed pid=%lu after grace", (unsigned long)pids[i]);
            }
            CloseHandle(h);
        }
        Sleep(500);
    }
    return 0;
}


// ---- Launch guard -------------------------------------------------------
// After Init the driver decides the SLAM map needs a fresh scan and calls
// ShellExecuteA("open", "...\steamvr_room_setup.exe"). That single call boots
// the whole SteamVR stack, which then takes the headset panel over. We never
// want to start SteamVR ourselves, so the driver's own import slot is pointed
// at a stub that refuses exactly those launches and forwards everything else.
// Nothing outside this process is affected: SteamVR still starts normally when
// the user launches it.
typedef HINSTANCE(WINAPI* ShellExecuteA_t)(HWND, LPCSTR, LPCSTR, LPCSTR, LPCSTR, INT);
typedef HINSTANCE(WINAPI* ShellExecuteW_t)(HWND, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, INT);
typedef BOOL(WINAPI* CreateProcessA_t)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
                                      BOOL, DWORD, LPVOID, LPCSTR,
                                      LPSTARTUPINFOA, LPPROCESS_INFORMATION);
typedef BOOL(WINAPI* CreateProcessW_t)(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES, LPSECURITY_ATTRIBUTES,
                                      BOOL, DWORD, LPVOID, LPCWSTR,
                                      LPSTARTUPINFOW, LPPROCESS_INFORMATION);

typedef int(WINAPI* MessageBoxA_t)(HWND, LPCSTR, LPCSTR, UINT);
typedef int(WINAPI* MessageBoxW_t)(HWND, LPCWSTR, LPCWSTR, UINT);

// ---- Test-only GPU identity shim ----------------------------------------
// This is intentionally confined to the IAT of the official driver DLL inside
// posehost.exe. It never changes the system registry, display stack, or any
// other process, so monado-service and external tools still see the real GPU.
// Enabled only by HWRX_TEST_FAKE_GPU (e.g. "3060" or "AMD"); logging only by
// HWRX_TEST_GPU_LOG=1. Default: completely inactive.
typedef BOOL(WINAPI* EnumDisplayDevicesA_t)(LPCSTR, DWORD, DISPLAY_DEVICEA*, DWORD);
static EnumDisplayDevicesA_t real_EnumDisplayDevicesA = nullptr;
static char g_test_fake_gpu[128] = {0};
static bool g_test_gpu_log = false;
static bool g_test_gpu_inited = false;

static void test_gpu_shim_init()
{
    if (g_test_gpu_inited) return;
    g_test_gpu_inited = true;
    size_t n = 0;
    if (getenv_s(&n, g_test_fake_gpu, sizeof(g_test_fake_gpu), "HWRX_TEST_FAKE_GPU") != 0 || n == 0) {
        g_test_fake_gpu[0] = 0;
    }
    char b[16] = {0};
    if (getenv_s(&n, b, sizeof(b), "HWRX_TEST_GPU_LOG") == 0 && n > 0 && atoi(b) != 0) {
        g_test_gpu_log = true;
    }
}

static bool gpu_adapter_string(const DISPLAY_DEVICEA* dd)
{
    if (!dd) return false;
    if (strstr(dd->DeviceID, "PCI\\VEN_") != nullptr) return true;
    const char* s = dd->DeviceString;
    return strstr(s, "NVIDIA") || strstr(s, "GeForce") || strstr(s, "GTX") || strstr(s, "RTX") ||
           strstr(s, "AMD") || strstr(s, "Radeon") || strstr(s, "Intel");
}

static BOOL WINAPI guard_EnumDisplayDevicesA(LPCSTR lpDevice, DWORD iDevNum,
                                             DISPLAY_DEVICEA* lpDisplayDevice, DWORD dwFlags)
{
    if (!real_EnumDisplayDevicesA) {
        SetLastError(ERROR_PROC_NOT_FOUND);
        return FALSE;
    }
    BOOL r = real_EnumDisplayDevicesA(lpDevice, iDevNum, lpDisplayDevice, dwFlags);
    if (!r || !lpDisplayDevice) return r;
    test_gpu_shim_init();
    bool adapter = gpu_adapter_string(lpDisplayDevice);
    if (g_test_gpu_log || g_test_fake_gpu[0]) {
        logf_("GPUSPOOF EnumDisplayDevicesA(%s,%lu) adapter=%d name='%s' str='%s' id='%s' flags=0x%lx",
              lpDevice ? lpDevice : "(null)", (unsigned long)iDevNum, adapter ? 1 : 0,
              lpDisplayDevice->DeviceName, lpDisplayDevice->DeviceString,
              lpDisplayDevice->DeviceID, (unsigned long)lpDisplayDevice->StateFlags);
    }
    if (!adapter || !g_test_fake_gpu[0]) return r;

    const char* fake_str = nullptr;
    const char* fake_id = nullptr;
    if (_stricmp(g_test_fake_gpu, "3060") == 0) {
        fake_str = "NVIDIA GeForce RTX 3060";
        fake_id = "PCI\\VEN_10DE&DEV_2504&SUBSYS_00000000&REV_A1";
    } else if (_stricmp(g_test_fake_gpu, "AMD") == 0) {
        fake_str = "AMD Radeon RX 7900 XTX";
        fake_id = "PCI\\VEN_1002&DEV_744C&SUBSYS_00000000&REV_C8";
    } else {
        fake_str = g_test_fake_gpu;
        fake_id = nullptr;
    }
    if (fake_str) {
        strncpy_s(lpDisplayDevice->DeviceString, sizeof(lpDisplayDevice->DeviceString), fake_str, _TRUNCATE);
    }
    if (fake_id) {
        strncpy_s(lpDisplayDevice->DeviceID, sizeof(lpDisplayDevice->DeviceID), fake_id, _TRUNCATE);
    }
    logf_("GPUSPOOF rewrote adapter str='%s' id='%s'", lpDisplayDevice->DeviceString, lpDisplayDevice->DeviceID);
    return r;
}

// Test-only: log/optionally block dynamic GPU-vendor libraries (nvapi64.dll)
// inside the driver process, and log the driver's registry queries so the
// isolation test can see whether it actually probes GPU identity.
typedef HMODULE(WINAPI* LoadLibraryA_t)(LPCSTR);
typedef HMODULE(WINAPI* LoadLibraryW_t)(LPCWSTR);
typedef HMODULE(WINAPI* LoadLibraryExW_t)(LPCWSTR, HANDLE, DWORD);
typedef LONG(WINAPI* RegOpenKeyExA_t)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG(WINAPI* RegQueryValueExA_t)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
static LoadLibraryA_t real_LoadLibraryA_guard = nullptr;
static LoadLibraryW_t real_LoadLibraryW_guard = nullptr;
static LoadLibraryExW_t real_LoadLibraryExW_guard = nullptr;
static RegOpenKeyExA_t real_RegOpenKeyExA_guard = nullptr;
static RegQueryValueExA_t real_RegQueryValueExA_guard = nullptr;

static bool test_block_nvapi()
{
    char b[16] = {0};
    size_t n = 0;
    if (getenv_s(&n, b, sizeof(b), "HWRX_TEST_BLOCK_NVAPI") == 0 && n > 0 && atoi(b) != 0) return true;
    return false;
}

static bool name_is_nvapi_a(const char* n)
{
    if (!n) return false;
    std::string t(n);
    for (auto& c : t) c = (char)tolower((unsigned char)c);
    size_t p = t.find_last_of("\\/");
    std::string base = (p == std::string::npos) ? t : t.substr(p + 1);
    return base.rfind("nvapi", 0) == 0 && base.find(".dll") != std::string::npos;
}

static bool name_is_nvapi_w(const wchar_t* n)
{
    if (!n) return false;
    char buf[1024];
    size_t out = 0;
    wcstombs_s(&out, buf, sizeof(buf), n, _TRUNCATE);
    return name_is_nvapi_a(buf);
}

static HMODULE WINAPI guard_LoadLibraryA(LPCSTR name)
{
    test_gpu_shim_init();
    if (g_test_fake_gpu[0] && test_block_nvapi() && name_is_nvapi_a(name)) {
        logf_("GPUSPOOF blocked LoadLibraryA(\"%s\") -> ERROR_MOD_NOT_FOUND", name ? name : "");
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    HMODULE h = real_LoadLibraryA_guard ? real_LoadLibraryA_guard(name) : nullptr;
    if (g_test_fake_gpu[0] || g_test_gpu_log) {
        logf_("GPUSPOOF LoadLibraryA(\"%s\") -> %p err=%lu", name ? name : "", (void*)h, GetLastError());
    }
    return h;
}

static HMODULE WINAPI guard_LoadLibraryW(LPCWSTR name)
{
    test_gpu_shim_init();
    if (g_test_fake_gpu[0] && test_block_nvapi() && name_is_nvapi_w(name)) {
        logf_("GPUSPOOF blocked LoadLibraryW(nvapi) -> ERROR_MOD_NOT_FOUND");
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    HMODULE h = real_LoadLibraryW_guard ? real_LoadLibraryW_guard(name) : nullptr;
    if (g_test_fake_gpu[0] || g_test_gpu_log) {
        char buf[1024];
        size_t out = 0;
        wcstombs_s(&out, buf, sizeof(buf), name ? name : L"", _TRUNCATE);
        logf_("GPUSPOOF LoadLibraryW(\"%s\") -> %p", buf, (void*)h);
    }
    return h;
}

static HMODULE WINAPI guard_LoadLibraryExW(LPCWSTR name, HANDLE file, DWORD flags)
{
    test_gpu_shim_init();
    if (g_test_fake_gpu[0] && test_block_nvapi() && name_is_nvapi_w(name)) {
        logf_("GPUSPOOF blocked LoadLibraryExW(nvapi, flags=0x%lx) -> ERROR_MOD_NOT_FOUND", (unsigned long)flags);
        SetLastError(ERROR_MOD_NOT_FOUND);
        return nullptr;
    }
    HMODULE h = real_LoadLibraryExW_guard ? real_LoadLibraryExW_guard(name, file, flags) : nullptr;
    if (g_test_fake_gpu[0] || g_test_gpu_log) {
        char buf[1024];
        size_t out = 0;
        wcstombs_s(&out, buf, sizeof(buf), name ? name : L"", _TRUNCATE);
        logf_("GPUSPOOF LoadLibraryExW(\"%s\", flags=0x%lx) -> %p", buf, (unsigned long)flags, (void*)h);
    }
    return h;
}

static LONG WINAPI guard_RegOpenKeyExA(HKEY root, LPCSTR subkey, DWORD options, REGSAM sam, PHKEY out)
{
    LONG r = real_RegOpenKeyExA_guard ? real_RegOpenKeyExA_guard(root, subkey, options, sam, out) : ERROR_CALL_NOT_IMPLEMENTED;
    if (g_test_fake_gpu[0] || g_test_gpu_log) {
        logf_("GPUSPOOF RegOpenKeyExA(subkey=\"%s\", sam=0x%x) -> %ld", subkey ? subkey : "", (unsigned)sam, r);
    }
    return r;
}

static LONG WINAPI guard_RegQueryValueExA(HKEY key, LPCSTR value, LPDWORD reserved, LPDWORD type, LPBYTE data, LPDWORD size)
{
    LONG r = real_RegQueryValueExA_guard ? real_RegQueryValueExA_guard(key, value, reserved, type, data, size) : ERROR_CALL_NOT_IMPLEMENTED;
    if (g_test_fake_gpu[0] || g_test_gpu_log) {
        char v[260] = {0};
        if (value) strncpy_s(v, sizeof(v), value, _TRUNCATE);
        logf_("GPUSPOOF RegQueryValueExA(value=\"%s\") -> %ld", v, r);
    }
    return r;
}

static ShellExecuteA_t real_ShellExecuteA = nullptr;
static ShellExecuteW_t real_ShellExecuteW = nullptr;
static CreateProcessA_t real_CreateProcessA = nullptr;
static CreateProcessW_t real_CreateProcessW = nullptr;
static MessageBoxA_t real_MessageBoxA = nullptr;
static MessageBoxW_t real_MessageBoxW = nullptr;

static bool is_steam_launch(const char* s)
{
    if (!s) return false;
    std::string t(s);
    for (auto& c : t) c = (char)tolower((unsigned char)c);
    return t.find("steamvr_room_setup") != std::string::npos || t.find("steam://") != std::string::npos;
}

static bool is_steam_launch_w(const wchar_t* s)
{
    if (!s) return false;
    char buf[1024];
    size_t n = 0;
    wcstombs_s(&n, buf, sizeof(buf), s, _TRUNCATE);
    return is_steam_launch(buf);
}

static bool mentions_steam(const char* s)
{
    if (!s) return false;
    std::string t(s);
    for (auto& c : t) c = (char)tolower((unsigned char)c);
    return t.find("steam") != std::string::npos;
}

static bool mentions_steam_w(const wchar_t* s)
{
    if (!s) return false;
    std::wstring t(s);
    for (auto& c : t) c = (wchar_t)towlower(c);
    return t.find(L"steam") != std::wstring::npos;
}

static int WINAPI guard_MessageBoxA(HWND h, LPCSTR text, LPCSTR caption, UINT type)
{
    if (mentions_steam(text) || mentions_steam(caption)) {
        logf_("GUARD swallowed MessageBoxA(\"%s\", \"%s\")", caption ? caption : "",
              text ? text : "");
        return IDOK;
    }
    return real_MessageBoxA ? real_MessageBoxA(h, text, caption, type) : IDOK;
}

static int WINAPI guard_MessageBoxW(HWND h, LPCWSTR text, LPCWSTR caption, UINT type)
{
    if (mentions_steam_w(text) || mentions_steam_w(caption)) {
        logf_("GUARD swallowed MessageBoxW");
        return IDOK;
    }
    return real_MessageBoxW ? real_MessageBoxW(h, text, caption, type) : IDOK;
}

static HINSTANCE WINAPI guard_ShellExecuteA(HWND h, LPCSTR op, LPCSTR file, LPCSTR params, LPCSTR dir, INT show)
{
    if (is_steam_launch(file) || is_steam_launch(params)) {
        logf_("GUARD vetoed ShellExecuteA(\"%s\", \"%s\")", op ? op : "", file ? file : "");
        SetLastError(ERROR_ACCESS_DENIED);
        return (HINSTANCE)SE_ERR_ACCESSDENIED;
    }
    return real_ShellExecuteA ? real_ShellExecuteA(h, op, file, params, dir, show) : (HINSTANCE)SE_ERR_ACCESSDENIED;
}

static HINSTANCE WINAPI guard_ShellExecuteW(HWND h, LPCWSTR op, LPCWSTR file, LPCWSTR params, LPCWSTR dir, INT show)
{
    if (is_steam_launch_w(file) || is_steam_launch_w(params)) {
        logf_("GUARD vetoed ShellExecuteW");
        SetLastError(ERROR_ACCESS_DENIED);
        return (HINSTANCE)SE_ERR_ACCESSDENIED;
    }
    return real_ShellExecuteW ? real_ShellExecuteW(h, op, file, params, dir, show) : (HINSTANCE)SE_ERR_ACCESSDENIED;
}

static BOOL WINAPI guard_CreateProcessA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES pa,
                                        LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env,
                                        LPCSTR dir, LPSTARTUPINFOA si, LPPROCESS_INFORMATION pi)
{
    if (is_steam_launch(app) || is_steam_launch(cmd)) {
        logf_("GUARD vetoed CreateProcessA(\"%s\")", cmd ? cmd : (app ? app : ""));
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return real_CreateProcessA ? real_CreateProcessA(app, cmd, pa, ta, inherit, flags, env, dir, si, pi) : FALSE;
}

static BOOL WINAPI guard_CreateProcessW(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa,
                                        LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags, LPVOID env,
                                        LPCWSTR dir, LPSTARTUPINFOW si, LPPROCESS_INFORMATION pi)
{
    if (is_steam_launch_w(app) || is_steam_launch_w(cmd)) {
        logf_("GUARD vetoed CreateProcessW");
        SetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }
    return real_CreateProcessW ? real_CreateProcessW(app, cmd, pa, ta, inherit, flags, env, dir, si, pi) : FALSE;
}

//! Replace one import slot of \p mod with \p hook, remembering the original.
static bool
patch_import(HMODULE mod, const char* dll_name, const char* func_name, void* hook, void** real)
{
    auto base = (BYTE*)mod;
    auto dos = (IMAGE_DOS_HEADER*)base;
    auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;
    auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress);
    for (; imp->Name; imp++) {
        const char* dn = (const char*)(base + imp->Name);
        if (_stricmp(dn, dll_name) != 0) continue;
        auto thunk = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        auto orig = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk
                                                                      : imp->FirstThunk));
        for (; orig->u1.AddressOfData; orig++, thunk++) {
            if (orig->u1.Ordinal & IMAGE_ORDINAL_FLAG) continue;
            auto name = (IMAGE_IMPORT_BY_NAME*)(base + orig->u1.AddressOfData);
            if (strcmp((const char*)name->Name, func_name) != 0) continue;
            DWORD old = 0;
            if (!VirtualProtect(&thunk->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) return false;
            if (real) *real = (void*)thunk->u1.Function;
            thunk->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&thunk->u1.Function, sizeof(void*), old, &old);
            logf_("GUARD hooked %s!%s", dll_name, func_name);
            return true;
        }
    }
    return false;
}

void
host_install_launch_guard(HMODULE driver)
{
    if (!driver) return;
    patch_import(driver, "SHELL32.dll", "ShellExecuteA", (void*)guard_ShellExecuteA,
                 (void**)&real_ShellExecuteA);
    patch_import(driver, "SHELL32.dll", "ShellExecuteW", (void*)guard_ShellExecuteW,
                 (void**)&real_ShellExecuteW);
    patch_import(driver, "KERNEL32.dll", "CreateProcessA", (void*)guard_CreateProcessA,
                 (void**)&real_CreateProcessA);
    patch_import(driver, "KERNEL32.dll", "CreateProcessW", (void*)guard_CreateProcessW,
                 (void**)&real_CreateProcessW);
    // The driver pops a modal "cannot open SteamVR" box when its room setup
    // request is refused; swallow exactly the SteamVR related ones.
    patch_import(driver, "USER32.dll", "MessageBoxA", (void*)guard_MessageBoxA,
                 (void**)&real_MessageBoxA);
    patch_import(driver, "USER32.dll", "MessageBoxW", (void*)guard_MessageBoxW,
                 (void**)&real_MessageBoxW);
    // Test-only GPU identity shim: only this official driver DLL's USER32
    // import is redirected inside posehost; no patch at all unless env enables it.
    test_gpu_shim_init();
    if (g_test_fake_gpu[0] || g_test_gpu_log) {
        if (patch_import(driver, "USER32.dll", "EnumDisplayDevicesA", (void*)guard_EnumDisplayDevicesA,
                         (void**)&real_EnumDisplayDevicesA)) {
            if (g_test_fake_gpu[0]) {
                logf_("GPUSPOOF enabled target=%s (driver DLL IAT only; process-local)", g_test_fake_gpu);
            } else {
                logf_("GPUSPOOF logging enabled (no rewrite)");
            }
        } else {
            logf_("GPUSPOOF EnumDisplayDevicesA import not found in driver DLL");
        }
        // Isolation-test instrumentation: observe (and optionally block nvapi)
        // the driver's dynamic GPU-related calls; all confined to this process.
        patch_import(driver, "KERNEL32.dll", "LoadLibraryA", (void*)guard_LoadLibraryA,
                     (void**)&real_LoadLibraryA_guard);
        patch_import(driver, "KERNEL32.dll", "LoadLibraryW", (void*)guard_LoadLibraryW,
                     (void**)&real_LoadLibraryW_guard);
        patch_import(driver, "KERNEL32.dll", "LoadLibraryExW", (void*)guard_LoadLibraryExW,
                     (void**)&real_LoadLibraryExW_guard);
        patch_import(driver, "ADVAPI32.dll", "RegOpenKeyExA", (void*)guard_RegOpenKeyExA,
                     (void**)&real_RegOpenKeyExA_guard);
        patch_import(driver, "ADVAPI32.dll", "RegQueryValueExA", (void*)guard_RegQueryValueExA,
                     (void**)&real_RegQueryValueExA_guard);
    }
}
