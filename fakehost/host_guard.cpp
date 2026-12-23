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
}
