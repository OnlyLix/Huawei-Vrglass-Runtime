// host_internal.h - declarations shared by the posehost modules.
#pragma once

#include <windows.h>
#include <cstdio>
#include <cstdint>

#include "openvr_driver.h"
#include "hwrx_shm.h"

typedef void* (*HmdDriverFactory_t)(const char* pInterfaceName, int* pReturnCode);

void logf_(const char* fmt, ...);

extern FILE* g_log;
extern CRITICAL_SECTION g_cs;
extern struct hwrx_vendor_status g_vstatus;
extern struct hwrx_vendor_props g_vprops;

// host_shm.cpp: shared memory publishing and vendor status/props flush.
void shm_flush_vendor(void);
void shm_publish(const vr::DriverPose_t& p);
void shm_publish_ctrl(uint32_t idx, const vr::DriverPose_t& p);
void host_set_eye_to_head(const vr::HmdMatrix34_t& l, const vr::HmdMatrix34_t& r);
void host_set_projection_raw(const vr::HmdRect2_t& l, const vr::HmdRect2_t& r);
void host_vsync(double offset_s);
void host_shm_open(void);
void host_shm_close(void);
struct hwrx_shm_block* host_shm_view(void);

// host_haptic.cpp: haptic event queue and its polling thread.
struct HapRequest
{
    uint64_t container;
    uint32_t component;
    float duration_s;
    float amplitude;
};
void g_hap_record(uint64_t container, uint32_t component);
bool g_hap_pop(HapRequest* out);
DWORD WINAPI haptic_thread(void*);

// host_guard.cpp: SteamVR/service watchdogs and the in-process launch guard.
void host_install_launch_guard(HMODULE driver);
DWORD WINAPI watchdog_thread(LPVOID param);
DWORD WINAPI service_watchdog_thread(LPVOID param);
