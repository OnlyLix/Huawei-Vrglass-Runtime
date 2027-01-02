// fakehost.cpp - minimal fake SteamVR driver host.
// Loads driver_huaweiVR.dll and lets it run on its own, logging every interface
// it asks for and every pose it reports.
#include <windows.h>
#include <mmsystem.h>          // 1225-opt3 C1-a: timeBeginPeriod (needs mmsystem.h after windows.h)
#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
#include <share.h>
#include <string>
#include <vector>

#include "openvr_driver.h"
#include "host_cam.h"
#include "host_camtap.h"

// Shared memory contract with the runtime. Only plain types, no Monado headers.
#include "hwrx_shm.h"
#include "host_internal.h"

FILE* g_log = nullptr;
CRITICAL_SECTION g_cs;

// P5-2 / P5-3: vendor status (presence, battery) and device properties. The
// driver reports these through IVRProperties writes and VendorSpecificEvent;
// they are collected here and flushed into the shared block for the runtime.
struct hwrx_vendor_status g_vstatus;
struct hwrx_vendor_props g_vprops;
static void
vendor_copy_str(char* dst, size_t dstsz, const char* src, uint32_t srclen)
{
    if (dstsz == 0) return;
    size_t n = srclen < dstsz - 1 ? (size_t)srclen : dstsz - 1;
    if (src != nullptr) {
        memcpy(dst, src, n);
    } else {
        n = 0;
    }
    dst[n] = '\0';
}

// Apply one IVRProperties write. The type comes from unTag; when the vendor
// leaves the tag invalid fall back to the property id tables.
static void
vendor_apply_prop(vr::PropertyContainerHandle_t cont, int prop, uint32_t tag, const void* buf, uint32_t size)
{
    if (buf == nullptr || size == 0) return;
    const bool hmd = (cont == 1);
    EnterCriticalSection(&g_cs);
    if (tag == vr::k_unStringPropertyTag || (tag == 0 && prop >= 1000 && prop < 1050 && prop != 1011 && prop != 1012 && prop != 1026)) {
        const char* s = (const char*)buf;
        if (hmd) {
            if (prop == 1002) { vendor_copy_str(g_vprops.serial, sizeof(g_vprops.serial), s, size); g_vprops.flags |= HWRX_VP_SERIAL; }
            else if (prop == 1001) { vendor_copy_str(g_vprops.model, sizeof(g_vprops.model), s, size); g_vprops.flags |= HWRX_VP_MODEL; }
            else if (prop == 1005) { vendor_copy_str(g_vprops.manufacturer, sizeof(g_vprops.manufacturer), s, size); g_vprops.flags |= HWRX_VP_MANUFACTURER; }
            else if (prop == 1007) { vendor_copy_str(g_vprops.hwrev, sizeof(g_vprops.hwrev), s, size); g_vprops.flags |= HWRX_VP_HWREV; }
            else if (prop == 1000) { vendor_copy_str(g_vprops.tracking_system, sizeof(g_vprops.tracking_system), s, size); g_vprops.flags |= HWRX_VP_TRACKING_SYSTEM; }
        }
    } else if (tag == vr::k_unFloatPropertyTag || (tag == 0 && (prop == 2001 || prop == 2002 || prop == 2003 || prop == 2026 || prop == 1012))) {
        if (size < 4) { LeaveCriticalSection(&g_cs); return; }
        float f = 0.0f;
        memcpy(&f, buf, 4);
        if (hmd) {
            if (prop == 2001) { g_vprops.eye_height_m = f; g_vprops.flags |= HWRX_VP_EYE_HEIGHT; }
            else if (prop == 2002) { g_vprops.refresh_hz = f; g_vprops.flags |= HWRX_VP_REFRESH; }
            else if (prop == 2003) { if (f > 0.03f && f < 0.12f) { g_vprops.ipd_m = f; g_vprops.flags |= HWRX_VP_IPD; } }
            else if (prop == 2026) { g_vprops.eye_depth_m = f; g_vprops.flags |= HWRX_VP_EYE_DEPTH; }
            else if (prop == 1012) {
                if (f >= 0.0f && f <= 1.0f) {
                    g_vstatus.battery = f;
                    g_vstatus.flags |= HWRX_VS_BATTERY;
                }
            }
        }
    } else if (tag == vr::k_unBoolPropertyTag || (tag == 0 && (prop == 1011 || prop == 1026))) {
        if (size < 1) { LeaveCriticalSection(&g_cs); return; }
        bool b = *(const uint8_t*)buf != 0;
        if (hmd) {
            if (prop == 1011) { g_vstatus.charging = b ? 1u : 0u; g_vstatus.flags |= HWRX_VS_CHARGING; }
            else if (prop == 1026) { if (b) g_vstatus.flags |= HWRX_VS_BATTERY_PROVIDED; else g_vstatus.flags &= ~HWRX_VS_BATTERY_PROVIDED; }
        }
    } else if (tag == vr::k_unUint64PropertyTag) {
        if (size < 8) { LeaveCriticalSection(&g_cs); return; }
        uint64_t v = 0;
        memcpy(&v, buf, 8);
        if (hmd && prop == 1018) {
            g_vprops.firmware_version = v;
            snprintf(g_vprops.firmware, sizeof(g_vprops.firmware), "%llu", (unsigned long long)v);
            g_vprops.flags |= HWRX_VP_FIRMWARE;
        }
    }
    g_vprops.tick_ms = (uint32_t)GetTickCount();
    g_vstatus.tick_ms = g_vprops.tick_ms;
    LeaveCriticalSection(&g_cs);
}

void logf_(const char* fmt, ...)
{
    if (!g_log) return;
    EnterCriticalSection(&g_cs);
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
    LeaveCriticalSection(&g_cs);
}

// ---------------------------------------------------------------- settings
class SettingsImpl : public vr::IVRSettings
{
public:
    std::map<std::string, std::string> m_store;

    const char* GetSettingsErrorNameFromEnum(vr::EVRSettingsError e) override
    {
        return "FakeSettingsError";
    }
    void SetBool(const char* s, const char* k, bool v, vr::EVRSettingsError* e) override
    {
        logf_("SETTINGS SetBool   [%s] %s = %d", s, k, (int)v);
        m_store[std::string(s) + "/" + k] = v ? "1" : "0";
    }
    void SetInt32(const char* s, const char* k, int32_t v, vr::EVRSettingsError* e) override
    {
        logf_("SETTINGS SetInt32  [%s] %s = %d", s, k, v);
        char b[32];
        sprintf_s(b, "%d", v);
        m_store[std::string(s) + "/" + k] = b;
    }
    void SetFloat(const char* s, const char* k, float v, vr::EVRSettingsError* e) override
    {
        logf_("SETTINGS SetFloat  [%s] %s = %f", s, k, v);
        char b[32];
        sprintf_s(b, "%f", v);
        m_store[std::string(s) + "/" + k] = b;
    }
    void SetString(const char* s, const char* k, const char* v, vr::EVRSettingsError* e) override
    {
        logf_("SETTINGS SetString [%s] %s = %s", s, k, v);
        m_store[std::string(s) + "/" + k] = v;
    }
    bool GetBool(const char* s, const char* k, vr::EVRSettingsError* e) override
    {
        std::string key = std::string(s) + "/" + k;
        auto it = m_store.find(key);
        bool v = (it != m_store.end()) && it->second == "1";
        logf_("SETTINGS GetBool   [%s] %s -> %d", s, k, (int)v);
        return v;
    }
    int32_t GetInt32(const char* s, const char* k, vr::EVRSettingsError* e) override
    {
        std::string key = std::string(s) + "/" + k;
        auto it = m_store.find(key);
        int32_t v = (it != m_store.end()) ? atoi(it->second.c_str()) : 0;
        logf_("SETTINGS GetInt32  [%s] %s -> %d", s, k, v);
        return v;
    }
    float GetFloat(const char* s, const char* k, vr::EVRSettingsError* e) override
    {
        std::string key = std::string(s) + "/" + k;
        auto it = m_store.find(key);
        float v = (it != m_store.end()) ? (float)atof(it->second.c_str()) : 0.0f;
        logf_("SETTINGS GetFloat  [%s] %s -> %f", s, k, v);
        return v;
    }
    void GetString(const char* s, const char* k, char* out, uint32_t n, vr::EVRSettingsError* e) override
    {
        std::string key = std::string(s) + "/" + k;
        auto it = m_store.find(key);
        const char* v = (it != m_store.end()) ? it->second.c_str() : "";
        logf_("SETTINGS GetString [%s] %s -> '%s'", s, k, v);
        if (out && n) strncpy_s(out, n, v, _TRUNCATE);
    }
    void RemoveSection(const char* s, vr::EVRSettingsError* e) override
    {
        logf_("SETTINGS RemoveSection [%s]", s);
    }
    void RemoveKeyInSection(const char* s, const char* k, vr::EVRSettingsError* e) override
    {
        logf_("SETTINGS RemoveKey [%s] %s", s, k);
    }
};

class DriverLogImpl : public vr::IVRDriverLog
{
public:
    void Log(const char* m) override { logf_("DRVLOG %s", m ? m : "(null)"); }
};

class ResourcesImpl : public vr::IVRResources
{
public:
    uint32_t LoadSharedResource(const char* name, char* buf, uint32_t len) override
    {
        logf_("RESOURCES LoadSharedResource %s (len %u)", name ? name : "?", len);
        return 0;
    }
    uint32_t GetResourceFullPath(const char* name, const char* dir, char* path, uint32_t len) override
    {
        logf_("RESOURCES GetResourceFullPath %s in %s", name ? name : "?", dir ? dir : "?");
        if (path && len) path[0] = 0;
        return 0;
    }
};

class DriverManagerImpl : public vr::IVRDriverManager
{
public:
    uint32_t GetDriverCount() const override { return 1; }
    uint32_t GetDriverName(vr::DriverId_t id, char* out, uint32_t size) override
    {
        const char* n = "huaweiVR";
        if (out && size) strncpy_s(out, size, n, _TRUNCATE);
        return (uint32_t)strlen(n) + 1;
    }
    vr::DriverHandle_t GetDriverHandle(const char* name) override
    {
        logf_("DRIVERMGR GetDriverHandle(%s) -> 1", name ? name : "?");
        return 1;
    }
    bool IsEnabled(vr::DriverId_t id) const override { return true; }
};

struct DevEntry
{
    std::string serial;
    vr::ETrackedDeviceClass cls;
    vr::ITrackedDeviceServerDriver* drv;
    uint32_t index;
};

class HostImpl : public vr::IVRServerDriverHost
{
public:
    std::vector<DevEntry> m_devs;
    uint32_t m_next = 0;

    bool TrackedDeviceAdded(const char* serial, vr::ETrackedDeviceClass cls,
                            vr::ITrackedDeviceServerDriver* drv) override
    {
        logf_("HOST TrackedDeviceAdded serial=%s class=%d drv=%p", serial ? serial : "?", (int)cls, drv);
        DevEntry e;
        e.serial = serial ? serial : "";
        e.cls = cls;
        e.drv = drv;
        e.index = m_next++;
        m_devs.push_back(e);
        return true;
    }
    void TrackedDevicePoseUpdated(uint32_t idx, const vr::DriverPose_t& p, uint32_t sz) override
    {
        static uint32_t ctrl_log = 0;
        if (idx != 0 && ctrl_log < 6) {
            ctrl_log++;
            logf_("HOST PoseUpdated idx=%u pos=(%.4f %.4f %.4f) q=(%.4f %.4f %.4f %.4f) valid=%d conn=%d result=%d",
                  idx, p.vecPosition[0], p.vecPosition[1], p.vecPosition[2],
                  p.qRotation.w, p.qRotation.x, p.qRotation.y, p.qRotation.z,
                  (int)p.poseIsValid, (int)p.deviceIsConnected, (int)p.result);
        }
        if (idx != 0) {
            // Rate limited trace: is the vendor actually animating the controller pose?
            static uint32_t n[3];
            static double last_log[3];
            if (++n[idx] % 15 == 0) {
                double now = GetTickCount() / 1000.0;
                if (now - last_log[idx] > 0.3) {
                    last_log[idx] = now;
                    logf_("CTRTRACE idx=%u n=%u pos=(%.4f %.4f %.4f) valid=%d conn=%d result=%d",
                          idx, n[idx], p.vecPosition[0], p.vecPosition[1], p.vecPosition[2],
                          (int)p.poseIsValid, (int)p.deviceIsConnected, (int)p.result);
                }
            }
        }
        shm_publish_ctrl(idx, p);
    }
    void VsyncEvent(double off) override { host_vsync(off); }
    void VendorSpecificEvent(uint32_t idx, vr::EVREventType t, const vr::VREvent_Data_t& d, double when) override
    {
        logf_("HOST VendorSpecificEvent idx=%u type=%d", idx, (int)t);
        EnterCriticalSection(&g_cs);
        g_vstatus.event_count++;
        g_vstatus.last_event = (uint32_t)t;
        if ((int)t == 103) { // VREvent_TrackedDeviceUserInteractionStarted
            g_vstatus.flags |= HWRX_VS_PRESENT | HWRX_VS_PRESENT_WORN;
            g_vstatus.present = 1;
            logf_("VENDOR user interaction started idx=%u -> presence 1", idx);
        } else if ((int)t == 104) { // VREvent_TrackedDeviceUserInteractionEnded
            g_vstatus.flags |= HWRX_VS_PRESENT;
            g_vstatus.flags &= ~HWRX_VS_PRESENT_WORN;
            g_vstatus.present = 0;
            logf_("VENDOR user interaction ended idx=%u -> presence 0", idx);
        }
        g_vstatus.tick_ms = (uint32_t)GetTickCount();
        LeaveCriticalSection(&g_cs);
        shm_flush_vendor();
    }
    bool IsExiting() override { return false; }
    bool PollNextEvent(vr::VREvent_t* ev, uint32_t cb) override
    {
        if (!ev || cb < sizeof(vr::VREvent_t)) {
            return false;
        }
        HapRequest r;
        if (!g_hap_pop(&r)) {
            return false;
        }
        memset(ev, 0, sizeof(*ev));
        ev->eventType = vr::VREvent_Input_HapticVibration;
        ev->trackedDeviceIndex = 0;
        ev->eventAgeSeconds = 0.0f;
        ev->data.hapticVibration.containerHandle = r.container;
        ev->data.hapticVibration.componentHandle = r.component;
        ev->data.hapticVibration.fDurationSeconds = r.duration_s;
        ev->data.hapticVibration.fFrequency = 0.0f;
        ev->data.hapticVibration.fAmplitude = r.amplitude;
        /* 游戏可能每秒更新几十次震动事件；逐条写日志并刷新会把 fakehost.log 撑大
         * （20 分钟约 3 MB），而且这些 I/O 还发生在给厂商驱动喂数据的同一线程上。
         * 这里只保留开头几条，之后每 1000 条打一条心跳日志。 */
        static unsigned hap_log_n;
        if (hap_log_n < 4u || (hap_log_n % 1000u) == 0u) {
            logf_("HOST haptic event cont=%llu comp=%u dur=%.3f amp=%.2f (#%u)",
                  (unsigned long long)r.container, r.component, r.duration_s, r.amplitude,
                  hap_log_n + 1u);
        }
        hap_log_n++;
        return true;
    }
    void GetRawTrackedDevicePoses(float predicted, vr::TrackedDevicePose_t* arr, uint32_t count) override
    {
        if (arr)
            for (uint32_t i = 0; i < count; i++) memset(&arr[i], 0, sizeof(arr[i]));
    }
    void RequestRestart(const char* a, const char* b, const char* c, const char* d) override
    {
        logf_("HOST RequestRestart %s", a ? a : "");
    }
    uint32_t GetFrameTimings(vr::Compositor_FrameTiming* t, uint32_t n) override { return 0; }
    void SetDisplayEyeToHead(uint32_t idx, const vr::HmdMatrix34_t& l, const vr::HmdMatrix34_t& r) override
    {
        host_set_eye_to_head(l, r);
    }
    void SetDisplayProjectionRaw(uint32_t idx, const vr::HmdRect2_t& l, const vr::HmdRect2_t& r) override
    {
        host_set_projection_raw(l, r);
    }
    void SetRecommendedRenderTargetSize(uint32_t idx, uint32_t w, uint32_t h) override
    {
        logf_("HOST SetRecommendedRenderTargetSize idx=%u %ux%u", idx, w, h);
    }
};

// ---- values the vendor registers through IVRProperties --------------------
static float g_prop_ipd;
static float g_prop_hz;
static float g_prop_eye_height;
static float g_prop_eye_depth;
static bool g_prop_ipd_ok;
static bool g_prop_hz_ok;
static bool g_prop_eye_height_ok;
static bool g_prop_eye_depth_ok;

// ---- IVRProperties stub: ???????????????"???" ----
class PropertiesImpl : public vr::IVRProperties
{
public:
    vr::ETrackedPropertyError ReadPropertyBatch(vr::PropertyContainerHandle_t c, vr::PropertyRead_t* batch, uint32_t n) override
    {
        for (uint32_t i = 0; i < n; ++i) {
            const int prop = (int)batch[i].prop;
            vr::ETrackedPropertyError r = vr::TrackedProp_UnknownProperty;
            EnterCriticalSection(&g_cs);
            if (c == 1) {
                const char* s = nullptr;
                float f = 0.0f;
                uint64_t u64 = 0;
                uint32_t u32 = 0;
                bool have = false;
                switch (prop) {
                case 1002: if (g_vprops.flags & HWRX_VP_SERIAL) { s = g_vprops.serial; have = true; } break;
                case 1001: if (g_vprops.flags & HWRX_VP_MODEL) { s = g_vprops.model; have = true; } break;
                case 1005: if (g_vprops.flags & HWRX_VP_MANUFACTURER) { s = g_vprops.manufacturer; have = true; } break;
                case 1007: if (g_vprops.flags & HWRX_VP_HWREV) { s = g_vprops.hwrev; have = true; } break;
                case 1000: if (g_vprops.flags & HWRX_VP_TRACKING_SYSTEM) { s = g_vprops.tracking_system; have = true; } break;
                case 1018: if (g_vprops.flags & HWRX_VP_FIRMWARE) { u64 = g_vprops.firmware_version; have = true; } break;
                case 2003: if (g_vprops.flags & HWRX_VP_IPD) { f = g_vprops.ipd_m; have = true; } break;
                case 2002: if (g_vprops.flags & HWRX_VP_REFRESH) { f = g_vprops.refresh_hz; have = true; } break;
                case 2026: if (g_vprops.flags & HWRX_VP_EYE_DEPTH) { f = g_vprops.eye_depth_m; have = true; } break;
                case 2001: if (g_vprops.flags & HWRX_VP_EYE_HEIGHT) { f = g_vprops.eye_height_m; have = true; } break;
                case 1012: if (g_vstatus.flags & HWRX_VS_BATTERY) { f = g_vstatus.battery; have = true; } break;
                case 1011: if (g_vstatus.flags & HWRX_VS_CHARGING) { u32 = g_vstatus.charging; have = true; } break;
                case 1026: if (g_vstatus.flags & HWRX_VS_BATTERY_PROVIDED) { u32 = 1; have = true; } break;
                default: break;
                }
                if (have && batch[i].pvBuffer != nullptr) {
                    if (s != nullptr) {
                        size_t len = strlen(s) + 1;
                        if (len > batch[i].unBufferSize) { r = vr::TrackedProp_BufferTooSmall; }
                        else { memcpy(batch[i].pvBuffer, s, len); r = vr::TrackedProp_Success; }
                    } else if (batch[i].unBufferSize >= 8 && (prop == 1018)) {
                        memcpy(batch[i].pvBuffer, &u64, 8);
                        r = vr::TrackedProp_Success;
                    } else if (batch[i].unBufferSize >= 4) {
                        if (prop == 1011 || prop == 1026) memcpy(batch[i].pvBuffer, &u32, 4);
                        else memcpy(batch[i].pvBuffer, &f, 4);
                        r = vr::TrackedProp_Success;
                    }
                }
            }
            LeaveCriticalSection(&g_cs);
            batch[i].eError = r;
        }
        return vr::TrackedProp_Success;
    }
    vr::ETrackedPropertyError WritePropertyBatch(vr::PropertyContainerHandle_t c, vr::PropertyWrite_t* batch, uint32_t n) override
    {
        for (uint32_t i = 0; i < n; ++i) {
            const vr::PropertyWrite_t& w = batch[i];
            const uint32_t tag = (uint32_t)w.unTag;
            if (w.writeType == vr::PropertyWrite_Set && w.pvBuffer != nullptr && w.unBufferSize > 0) {
                if (tag == vr::k_unStringPropertyTag) {
                    logf_("PROP write cont=%llu prop=%u tag=str \"%.96s\"", (unsigned long long)c, (unsigned)w.prop, (const char*)w.pvBuffer);
                } else if (tag == vr::k_unFloatPropertyTag && w.unBufferSize >= 4) {
                    float f = 0.0f;
                    memcpy(&f, w.pvBuffer, 4);
                    logf_("PROP write cont=%llu prop=%u tag=float f=%g", (unsigned long long)c, (unsigned)w.prop, (double)f);
                } else if (tag == vr::k_unBoolPropertyTag && w.unBufferSize >= 1) {
                    logf_("PROP write cont=%llu prop=%u tag=bool v=%d", (unsigned long long)c, (unsigned)w.prop, (int)(*(const uint8_t*)w.pvBuffer != 0));
                } else if (tag == vr::k_unUint64PropertyTag && w.unBufferSize >= 8) {
                    uint64_t v = 0;
                    memcpy(&v, w.pvBuffer, 8);
                    logf_("PROP write cont=%llu prop=%u tag=u64 v=%llu", (unsigned long long)c, (unsigned)w.prop, (unsigned long long)v);
                } else {
                    logf_("PROP write cont=%llu prop=%u tag=%u size=%u", (unsigned long long)c, (unsigned)w.prop, tag, (unsigned)w.unBufferSize);
                }
                vendor_apply_prop(c, (int)w.prop, tag, w.pvBuffer, w.unBufferSize);
            } else {
                logf_("PROP write cont=%llu prop=%u type=%d tag=%u (skip)", (unsigned long long)c, (unsigned)w.prop, (int)w.writeType, tag);
            }
        }
        shm_flush_vendor();
        return vr::TrackedProp_Success;
    }
    vr::PropertyContainerHandle_t TrackedDeviceToPropertyContainer(vr::TrackedDeviceIndex_t n) override { return (vr::PropertyContainerHandle_t)(n + 1); }
    const char* GetPropErrorNameFromEnum(vr::ETrackedPropertyError e) override
    {
        switch (e) {
        case vr::TrackedProp_Success: return "TrackedProp_Success";
        case vr::TrackedProp_WrongDataType: return "WrongDataType";
        case vr::TrackedProp_UnknownProperty: return "UnknownProperty";
        default: return "TrackedProp_Other";
        }
    }
};

// ---- IVRDriverInput stub: ????????????????? ----
class DriverInputImpl : public vr::IVRDriverInput
{
public:
    vr::EVRInputError CreateBooleanComponent(vr::PropertyContainerHandle_t, const char* n, vr::VRInputComponentHandle_t* h) override
    {
        logf_("INPUT CreateBoolean %s", n ? n : "?");
        if (h) *h = ++m_next;
        return vr::VRInputError_None;
    }
    vr::EVRInputError UpdateBooleanComponent(vr::VRInputComponentHandle_t, bool v, double) override { return vr::VRInputError_None; }
    vr::EVRInputError CreateScalarComponent(vr::PropertyContainerHandle_t, const char* n, vr::VRInputComponentHandle_t* h, vr::EVRScalarType, vr::EVRScalarUnits) override
    {
        logf_("INPUT CreateScalar %s", n ? n : "?");
        if (h) *h = ++m_next;
        return vr::VRInputError_None;
    }
    vr::EVRInputError UpdateScalarComponent(vr::VRInputComponentHandle_t, float, double) override { return vr::VRInputError_None; }
    vr::EVRInputError CreateHapticComponent(vr::PropertyContainerHandle_t container, const char* n, vr::VRInputComponentHandle_t* h) override
    {
        logf_("INPUT CreateHaptic %s", n ? n : "?");
        vr::VRInputComponentHandle_t comp = ++m_next;
        if (h) *h = comp;
        g_hap_record(container, comp);
        return vr::VRInputError_None;
    }
    vr::EVRInputError CreateSkeletonComponent(vr::PropertyContainerHandle_t, const char* n, const char*, const char*,
                                              vr::EVRSkeletalTrackingLevel, const vr::VRBoneTransform_t*, uint32_t,
                                              vr::VRInputComponentHandle_t* h) override
    {
        logf_("INPUT CreateSkeleton %s", n ? n : "?");
        if (h) *h = ++m_next;
        return vr::VRInputError_None;
    }
    vr::EVRInputError UpdateSkeletonComponent(vr::VRInputComponentHandle_t, vr::EVRSkeletalMotionRange, const vr::VRBoneTransform_t*, uint32_t) override { return vr::VRInputError_None; }
    vr::EVRInputError CreatePoseComponent(vr::PropertyContainerHandle_t, const char* n, vr::VRInputComponentHandle_t* h) override
    {
        logf_("INPUT CreatePose %s", n ? n : "?");
        if (h) *h = ++m_next;
        return vr::VRInputError_None;
    }
    vr::EVRInputError UpdatePoseComponent(vr::VRInputComponentHandle_t, const vr::HmdMatrix34_t*, double) override { return vr::VRInputError_None; }
    vr::EVRInputError CreateEyeTrackingComponent(vr::PropertyContainerHandle_t, const char* n, vr::VRInputComponentHandle_t* h) override
    {
        logf_("INPUT CreateEye %s", n ? n : "?");
        if (h) *h = ++m_next;
        return vr::VRInputError_None;
    }
    vr::EVRInputError UpdateEyeTrackingComponent(vr::VRInputComponentHandle_t, const vr::VREyeTrackingData_t*, double) override { return vr::VRInputError_None; }

private:
    vr::VRInputComponentHandle_t m_next = 100;
};
class DriverContextImpl : public vr::IVRDriverContext
{
public:
    SettingsImpl settings;
    DriverLogImpl drvlog;
    ResourcesImpl resources;
    DriverManagerImpl drvmgr;
    PropertiesImpl props;
    DriverInputImpl input;
    HostImpl host;

    void* GetGenericInterface(const char* ver, vr::EVRInitError* err) override
    {
        logf_("CTX GetGenericInterface(\"%s\")", ver ? ver : "?");
        if (err) *err = vr::VRInitError_None;
        if (!ver) return nullptr;
        std::string v(ver);
        if (v.rfind("IVRServerDriverHost_", 0) == 0) return static_cast<vr::IVRServerDriverHost*>(&host);
        if (v.rfind("IVRSettings_", 0) == 0) return static_cast<vr::IVRSettings*>(&settings);
        if (v.rfind("IVRDriverLog_", 0) == 0) return static_cast<vr::IVRDriverLog*>(&drvlog);
        if (v.rfind("IVRResources_", 0) == 0) return static_cast<vr::IVRResources*>(&resources);
        if (v.rfind("IVRDriverManager_", 0) == 0) return static_cast<vr::IVRDriverManager*>(&drvmgr);
        if (v.rfind("IVRProperties_", 0) == 0) return static_cast<vr::IVRProperties*>(&props);
        if (v.rfind("IVRDriverInput_", 0) == 0) return static_cast<vr::IVRDriverInput*>(&input);
        logf_("  -> NOT PROVIDED (nullptr)");
        if (err) *err = vr::VRInitError_Init_InterfaceNotFound;
        return nullptr;
    }
    vr::DriverHandle_t GetDriverHandle() override { return 1; }
};

static DriverContextImpl* g_ctx = nullptr;
static vr::IServerTrackedDeviceProvider* g_provider = nullptr;

// ---------------------------------------------------------------- camera probe
// The probe itself lives in host_cam.cpp; this is only the bridge to the
// host device table.
void host_cam_logf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    logf_("%s", buf);
}

static void cam_probe()
{
    std::vector<HostCamDev> devs;
    for (auto& d : g_ctx->host.m_devs) {
        HostCamDev c;
        c.cls = (int)d.cls;
        c.serial = d.serial;
        c.index = d.index;
        c.drv = d.drv;
        devs.push_back(c);
    }
    host_cam_probe(devs);
}

// ------------------------------------------- official component locations
// Nothing here may assume the dev machine's D:\ paths: the same exe runs from
// an installed copy on any drive. Order: environment override -> the paths the
// installer wrote next to us (env_paths.txt / assistant_dir.txt) -> the
// assistant folder's own bundled copy -> the legacy dev path if it exists.

static bool
file_exists_a(const char* p)
{
    return p != nullptr && p[0] != 0 && GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}

static void
dir_of_a(const char* path, char* out, size_t cap)
{
    if (cap == 0) return;
    snprintf(out, cap, "%s", path ? path : "");
    char* s = strrchr(out, '\\');
    if (s != nullptr && s > out + 2) *s = 0;
    else out[0] = 0;
}

static bool
env_str(const char* name, char* out, size_t cap)
{
    size_t n = 0;
    if (cap > 0) out[0] = 0;
    if (getenv_s(&n, out, cap, name) == 0 && n > 0 && out[0] != 0) return true;
    if (cap > 0) out[0] = 0;
    return false;
}

static void
exe_dir_path(const char* leaf, char* out, size_t cap)
{
    char exe[MAX_PATH] = {0};
    char dir[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe, MAX_PATH) != 0) dir_of_a(exe, dir, sizeof(dir));
    if (dir[0] != 0) snprintf(out, cap, "%s\\%s", dir, leaf);
    else snprintf(out, cap, "%s", leaf);
}

// Read <dir>\<file>: whole first line when key == nullptr, otherwise the value
// after "<key>=". Walks from the exe folder up a few levels.
static bool
find_in_root_file(const char* file, const char* key, char* out, size_t cap)
{
    if (cap > 0) out[0] = 0;
    char exe[MAX_PATH] = {0};
    if (GetModuleFileNameA(nullptr, exe, MAX_PATH) == 0) return false;
    char dir[MAX_PATH];
    dir_of_a(exe, dir, sizeof(dir));
    const size_t klen = (key != nullptr) ? strlen(key) : 0;
    for (int up = 0; up < 4; up++) {
        char path[MAX_PATH + 64];
        snprintf(path, sizeof(path), "%s\\%s", dir, file);
        FILE* f = nullptr;
        if (fopen_s(&f, path, "rb") == 0 && f != nullptr) {
            char line[1024];
            while (fgets(line, sizeof(line), f)) {
                if (klen == 0) {
                    size_t e = strlen(line);
                    while (e > 0 && (line[e - 1] == '\r' || line[e - 1] == '\n')) line[--e] = 0;
                    if (line[0] != 0) { snprintf(out, cap, "%s", line); break; }
                    continue;
                }
                if (strncmp(line, key, klen) == 0 && line[klen] == '=') {
                    char* s = line + klen + 1;
                    size_t e = strlen(s);
                    while (e > 0 && (s[e - 1] == '\r' || s[e - 1] == '\n' || s[e - 1] == ' ')) s[--e] = 0;
                    if (s[0] != 0) snprintf(out, cap, "%s", s);
                    break;
                }
            }
            fclose(f);
            if (out[0] != 0) return true;
        }
        char parent[MAX_PATH];
        dir_of_a(dir, parent, sizeof(parent));
        if (parent[0] == 0 || strcmp(parent, dir) == 0) break;
        snprintf(dir, sizeof(dir), "%s", parent);
    }
    if (cap > 0) out[0] = 0;
    return false;
}

// Folder holding driver_huaweiVR.dll. Accepts a driver root (…\6DoF Driver)
// or the bin\win64 folder itself.
static bool
resolve_6dof_dir(char* out, size_t cap)
{
    if (cap > 0) out[0] = 0;
    const char* dllName = "driver_huaweiVR.dll";
    auto accept = [&](const char* base) -> bool {
        char a[MAX_PATH + 64], b[MAX_PATH + 64];
        snprintf(a, sizeof(a), "%s\\bin\\win64", base);
        snprintf(b, sizeof(b), "%s\\%s", a, dllName);
        if (file_exists_a(b)) { snprintf(out, cap, "%s", a); return true; }
        snprintf(b, sizeof(b), "%s\\%s", base, dllName);
        if (file_exists_a(b)) { snprintf(out, cap, "%s", base); return true; }
        return false;
    };
    char v[MAX_PATH + 64];
    if (env_str("HWRX_6DOF_DIR", v, sizeof(v)) && accept(v)) return true;
    if (find_in_root_file("env_paths.txt", "6dof", v, sizeof(v)) && accept(v)) return true;
    if (find_in_root_file("assistant_dir.txt", nullptr, v, sizeof(v))) {
        char cand[MAX_PATH + 64], dll[MAX_PATH + 64];
        snprintf(cand, sizeof(cand), "%s\\steamVRDriver\\huaweiVR\\bin\\win64", v);
        snprintf(dll, sizeof(dll), "%s\\%s", cand, dllName);
        if (file_exists_a(dll)) { snprintf(out, cap, "%s", cand); return true; }
        snprintf(cand, sizeof(cand), "%s\\pcCastScreen", v);
        snprintf(dll, sizeof(dll), "%s\\%s", cand, dllName);
        if (file_exists_a(dll)) { snprintf(out, cap, "%s", cand); return true; }
    }
    // legacy dev machine layout, used only when it really exists
    if (accept("D:\\steam\\steamapps\\common\\HUAWEI VR Glass 6DoF Driver")) return true;
    return false;
}

// Full path of Hmd.dll inside the official assistant install.
static bool
resolve_hmd_dll(char* out, size_t cap)
{
    if (cap > 0) out[0] = 0;
    char v[MAX_PATH + 64];
    if (env_str("HWRX_HMD", v, sizeof(v)) && file_exists_a(v)) { snprintf(out, cap, "%s", v); return true; }
    auto accept = [&](const char* base) -> bool {
        char a[MAX_PATH + 64], b[MAX_PATH + 64];
        snprintf(a, sizeof(a), "%s\\pcCastScreen\\Hmd.dll", base);
        if (file_exists_a(a)) { snprintf(out, cap, "%s", a); return true; }
        snprintf(b, sizeof(b), "%s\\steamVRDriver\\huaweiVR\\bin\\win64\\Hmd.dll", base);
        if (file_exists_a(b)) { snprintf(out, cap, "%s", b); return true; }
        return false;
    };
    if (env_str("HWRX_HMD_DIR", v, sizeof(v)) && accept(v)) return true;
    if (find_in_root_file("assistant_dir.txt", nullptr, v, sizeof(v)) && accept(v)) return true;
    if (find_in_root_file("env_paths.txt", "assistant", v, sizeof(v)) && accept(v)) return true;
    if (accept("D:\\Program Files (x86)\\HwPCVR Assistant")) return true;
    return false;
}

// ===== 1225-opt3 r2 - D0/D3/D4: posehost profiling, priority, probe gate =====
// D0: per-stage timing (RunFrame / GetPose / shm_publish) and loop cadence,
//     written to a csv only when HWRX_PROFILE_OUT names a file (default off).
// D3: raise the poll thread to ABOVE_NORMAL (HWRX_POSEHOST_PRIO=0 disables),
//     optional core pin via HWRX_POSEHOST_CORE=<n>.
// D4: the periodic POSE / "pose invalid" lines stay behind HWRX_DIAG_RAW=1.
static bool
hwrx_diag_raw_h(void)
{
    static int cached = -1;
    if (cached < 0) {
        char b[8] = {0};
        size_t l = 0;
        cached = (getenv_s(&l, b, sizeof(b), "HWRX_DIAG_RAW") == 0 && l > 0 && atoi(b) != 0) ? 1 : 0;
    }
    return cached != 0;
}

static int
cmp_dbl(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

#define HWRX_PROF_N 1000
struct hwrx_prof
{
    FILE* fp;
    int n;
    double rf_us[HWRX_PROF_N]; // RunFrame, microseconds
    double lp_ms[HWRX_PROF_N]; // loop-to-loop interval, milliseconds
    double rf_sum, gp_sum, pb_sum, lp_sum, rf_max;
    ULONGLONG t0_ms;
    ULONGLONG cpu0; // process kernel+user time, 100 ns units
};

static ULONGLONG
proc_cpu_100ns(void)
{
    FILETIME ct, et, kt, ut;
    if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) return 0;
    return (((ULONGLONG)kt.dwHighDateTime << 32) | kt.dwLowDateTime) +
           (((ULONGLONG)ut.dwHighDateTime << 32) | ut.dwLowDateTime);
}

static void
prof_flush(struct hwrx_prof* p)
{
    if (p == NULL || p->fp == NULL || p->n <= 0) return;
    double rf[HWRX_PROF_N], lp[HWRX_PROF_N];
    int n = p->n;
    memcpy(rf, p->rf_us, sizeof(double) * (size_t)n);
    memcpy(lp, p->lp_ms, sizeof(double) * (size_t)n);
    qsort(rf, (size_t)n, sizeof(double), cmp_dbl);
    qsort(lp, (size_t)n, sizeof(double), cmp_dbl);
    ULONGLONG now = GetTickCount64();
    ULONGLONG cpu = proc_cpu_100ns();
    double wall_ms = (double)(now - p->t0_ms);
    double cpu_ms = (double)(cpu - p->cpu0) / 10000.0;
    int i99 = (int)(n * 0.99);
    if (i99 >= n) i99 = n - 1;
    fprintf(p->fp, "%.0f,%d,%.1f,%.1f,%.1f,%.1f,%.1f,%.3f,%.3f,%.2f\n", wall_ms, n,
            p->rf_sum / n, rf[i99], p->rf_max, p->gp_sum / n, p->pb_sum / n,
            p->lp_sum / n, lp[i99], wall_ms > 0 ? cpu_ms * 100.0 / wall_ms : 0.0);
    fflush(p->fp);
    p->n = 0;
    p->rf_sum = p->gp_sum = p->pb_sum = p->lp_sum = p->rf_max = 0.0;
    p->t0_ms = now;
    p->cpu0 = cpu;
}

int main(int argc, char** argv)
{
    InitializeCriticalSection(&g_cs);

    // 1225-opt3 C1-a: 1 ms timer resolution. The pose loop below sleeps 5 ms
    // expecting 200 Hz, but without this call Windows rounds Sleep(5) up to the
    // default 15.6 ms tick (measured on Win10 19045: 15.79 ms average = 63 Hz),
    // so the runtime would only see ~63 poses per second, each up to 15.6 ms
    // old. With the request Sleep(5) measures 5.98 ms (167 Hz). Win10 2004+
    // keeps this per-process, so every exe that polls with Sleep must ask for
    // itself. The OS releases the request at process exit.
    timeBeginPeriod(1);

    // Deny writers only, so the log can be tailed while the host is running.
    // Opened before the D3 block so the prio / affinity self-check lines land
    // in fakehost.log (logf_ silently drops output while g_log is NULL).
    g_log = _fsopen("fakehost.log", "w", _SH_DENYWR);

    // r2 (D3): keep the 5 ms poll cadence from being preempted. ABOVE_NORMAL,
    // never REALTIME. HWRX_POSEHOST_PRIO=0 turns it off; HWRX_POSEHOST_CORE=<n>
    // optionally pins the loop to one core (off by default).
    {
        char b[16] = {0};
        size_t bl = 0;
        bool on = !(getenv_s(&bl, b, sizeof(b), "HWRX_POSEHOST_PRIO") == 0 && bl > 0 && atoi(b) == 0);
        if (on) {
            BOOL ok = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
            logf_("posehost: prio ABOVE_NORMAL %s (GetThreadPriority=%d)", ok ? "ok" : "FAILED",
                  (int)GetThreadPriority(GetCurrentThread()));
        } else {
            logf_("posehost: prio unchanged (HWRX_POSEHOST_PRIO=0)");
        }
        if (getenv_s(&bl, b, sizeof(b), "HWRX_POSEHOST_CORE") == 0 && bl > 0) {
            int core = atoi(b);
            if (core >= 0 && core < 64) {
                DWORD_PTR prev = SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1 << core);
                logf_("posehost: affinity core=%d %s", core, prev ? "ok" : "FAILED");
            }
        }
    }

    bool coMta = false;
    for (int i = 1; i < argc; i++) if (strcmp(argv[i], "mta") == 0) coMta = true;
    HRESULT cohr = CoInitializeEx(nullptr, coMta ? COINIT_MULTITHREADED : COINIT_APARTMENTTHREADED);
    logf_("CoInitializeEx(%s) hr=0x%08X", coMta ? "MTA" : "STA", (unsigned)cohr);

    // The driver decides whether to launch HwPCVRAssistant.exe by probing a
    // mutex with this exact name: CreateMutexA(NULL, FALSE, "HwPCVRAssistant.exe")
    // plus GetLastError() == ERROR_ALREADY_EXISTS. Holding the mutex here makes
    // that probe succeed, so the assistant is never started, and since the
    // assistant is what launches SteamVR when it thinks the headset got
    // unplugged, SteamVR stays out of the picture too.
    //
    // One assistant-class owner at a time, and that rule covers us as well: the
    // official assistant and this host both drive the same HID/SLAM session, so
    // running them side by side is exactly the "one window lights up, the other
    // stays black" bug. The control centre stops the official assistant before
    // starting us and hwrx-guard keeps it out, but there is a short window
    // right after launch where the assistant is still shutting down (or a
    // previously started posehost is still exiting). Instead of immediately
    // bowing out and leaving monado-service without 6DoF data forever, wait a
    // bounded time for the old owner to release the mutex, then continue.
    {
        char coexist[8] = {0};
        size_t clen = 0;
        bool allow = (getenv_s(&clen, coexist, sizeof(coexist), "HUAWEI_ALLOW_COEXIST") == 0
                      && clen > 0 && atoi(coexist) != 0);
        const DWORD wait_budget_ms = 15000;
        DWORD wait_start = GetTickCount();
        DWORD last_log = wait_start;
        HANDLE assistant_guard = nullptr;
        DWORD guard_err = 0;
        for (;;) {
            assistant_guard = CreateMutexA(nullptr, FALSE, "HwPCVRAssistant.exe");
            guard_err = GetLastError();
            if (guard_err != ERROR_ALREADY_EXISTS || allow) {
                break;
            }
            DWORD elapsed = GetTickCount() - wait_start;
            if (elapsed >= wait_budget_ms) {
                break;
            }
            DWORD now = GetTickCount();
            if (now - last_log >= 1000) {
                logf_("assistant-class owner busy, waiting for mutex release (%lu ms elapsed)",
                      (unsigned long)elapsed);
                last_log = now;
            }
            if (assistant_guard != nullptr) {
                CloseHandle(assistant_guard);
                assistant_guard = nullptr;
            }
            Sleep(250);
        }
        DWORD waited = GetTickCount() - wait_start;
        logf_("assistant guard mutex=%p err=%lu (183 = owner still present) waited=%lu ms",
              assistant_guard, guard_err, (unsigned long)waited);
        if (guard_err == ERROR_ALREADY_EXISTS && !allow) {
            logf_("assistant-class owner still running after %lu ms, exiting: "
                  "switch modes with the control centre button instead",
                  (unsigned long)waited);
            return 5;
        }
        if (waited >= 250) {
            logf_("assistant-class owner released the mutex after %lu ms, continuing",
                  (unsigned long)waited);
        }
    }

    char dofDir[MAX_PATH] = {0};
    bool haveDof = resolve_6dof_dir(dofDir, sizeof(dofDir));
    char defaultDll[MAX_PATH + 64];
    if (haveDof) {
        snprintf(defaultDll, sizeof(defaultDll), "%s\\driver_huaweiVR.dll", dofDir);
        SetDllDirectoryA(dofDir);
    } else {
        snprintf(defaultDll, sizeof(defaultDll), "driver_huaweiVR.dll");
        logf_("6DoF driver dir not found (checked HWRX_6DOF_DIR, env_paths.txt, assistant_dir.txt)");
    }
    const char* dllPath = (argc > 1) ? argv[1] : defaultDll;
    int seconds = (argc > 2) ? atoi(argv[2]) : 0;

    logf_("loading %s", dllPath);
    HMODULE mod = LoadLibraryA(dllPath);
    if (!mod) {
        logf_("LoadLibrary failed %lu", GetLastError());
        return 1;
    }
    logf_("loaded at %p", mod);
    host_install_launch_guard(mod);

    auto factory = (HmdDriverFactory_t)GetProcAddress(mod, "HmdDriverFactory");
    if (!factory) {
        logf_("no HmdDriverFactory");
        return 2;
    }
    int rc = 0;
    g_provider = (vr::IServerTrackedDeviceProvider*)factory("IServerTrackedDeviceProvider_004", &rc);
    logf_("HmdDriverFactory -> %p rc=%d", g_provider, rc);
    if (!g_provider) return 3;

    g_ctx = new DriverContextImpl();

    bool preHmd = (argc > 3 && strcmp(argv[3], "prehmd") == 0);
    if (preHmd) {
        char hmdPath[MAX_PATH + 64] = {0};
        if (resolve_hmd_dll(hmdPath, sizeof(hmdPath))) {
            logf_("prehmd: loading Hmd.dll from %s and calling createHmdDriver first", hmdPath);
            HMODULE h = LoadLibraryA(hmdPath);
            logf_("  Hmd.dll -> %p (err %lu)", h, GetLastError());
            if (h) {
                typedef int (*Create_t)();
                auto create = (Create_t)GetProcAddress(h, "createHmdDriver");
                logf_("  createHmdDriver -> %p", create);
                if (create) logf_("  createHmdDriver() = %d", create());
            }
        } else {
            logf_("prehmd: Hmd.dll not found (checked HWRX_HMD, HWRX_HMD_DIR, assistant_dir.txt)");
        }
    }

    logf_("calling Init ...");
    vr::EVRInitError e = g_provider->Init(g_ctx);
    logf_("Init -> %d", (int)e);
    if (e != vr::VRInitError_None) {
        logf_("Init failed, aborting");
        return 4;
    }

    logf_("devices added: %zu", g_ctx->host.m_devs.size());

    // Camera frame tap for passthrough: hooks the vendor's DShow callback so
    // every SLAM camera frame is also published to Local\HuaweiXR_Camera.
    host_cam_tap_install();
    // Open the shared block before Activate: the vendor driver pushes
    // SetDisplayEyeToHead/SetDisplayProjectionRaw during activation and those
    // writes were previously dropped because g_shm_view was still null.
    host_shm_open();
    for (auto& d : g_ctx->host.m_devs) {
        logf_("activating idx=%u serial=%s class=%d", d.index, d.serial.c_str(), (int)d.cls);
        vr::EVRInitError ae = d.drv->Activate(d.index);
        logf_("  Activate -> %d", (int)ae);
        if (d.cls == vr::TrackedDeviceClass_HMD) {
            void* dcraw = nullptr;
            const char* dcvers[] = {"IVRDisplayComponent_004", "IVRDisplayComponent_003",
                                    "IVRDisplayComponent_002", "IVRDisplayComponent_001", nullptr};
            for (int vi = 0; dcvers[vi] != nullptr; vi++) {
                void* p = d.drv->GetComponent(dcvers[vi]);
                logf_("  GetComponent(%s) -> %p", dcvers[vi], p);
                if (p && !dcraw) dcraw = p;
            }
            if (dcraw) {
                auto* dc = static_cast<vr::IVRDisplayComponent*>(dcraw);
                float lL = 0, rL = 0, tL = 0, bL = 0, lR = 0, rR = 0, tR = 0, bR = 0;
                dc->GetProjectionRaw(vr::Eye_Left, &lL, &rL, &tL, &bL);
                dc->GetProjectionRaw(vr::Eye_Right, &lR, &rR, &tR, &bR);
                vr::HmdRect2_t lrect = {}, rrect = {};
                lrect.vTopLeft.v[0] = lL; lrect.vTopLeft.v[1] = tL;
                lrect.vBottomRight.v[0] = rL; lrect.vBottomRight.v[1] = bL;
                rrect.vTopLeft.v[0] = lR; rrect.vTopLeft.v[1] = tR;
                rrect.vBottomRight.v[0] = rR; rrect.vBottomRight.v[1] = bR;
                host_set_projection_raw(lrect, rrect);
                uint32_t rw = 0, rh = 0;
                dc->GetRecommendedRenderTargetSize(&rw, &rh);
                int32_t wx = 0, wy = 0;
                uint32_t ww = 0, wh = 0;
                dc->GetWindowBounds(&wx, &wy, &ww, &wh);
                logf_("  Display proj L=(%.5f %.5f %.5f %.5f) R=(%.5f %.5f %.5f %.5f) rt=%ux%u win=%dx%d",
                      lL, rL, tL, bL, lR, rR, tR, bR, rw, rh, (int)ww, (int)wh);
            }
            // IVRDisplayComponent_002 does not expose GetEyeToHead; use the
            // official driver's fixed eye placement (IPD 0.064 m, eye height
            // 0.0111 m) to fill the eye-to-head block. The driver keeps the
            // runtime's selected IPD for X and takes Y/Z from here.
            {
                vr::HmdMatrix34_t l = {}, r = {};
                l.m[0][0] = l.m[1][1] = l.m[2][2] = 1.0f;
                r.m[0][0] = r.m[1][1] = r.m[2][2] = 1.0f;
                l.m[0][3] = -0.032f;
                l.m[1][3] = 0.0111f;
                r.m[0][3] = 0.032f;
                r.m[1][3] = 0.0111f;
                host_set_eye_to_head(l, r);
            }
        }

    }


    {
        char cp[8] = {0};
        size_t clen = 0;
        bool wantCam = false;
        if (getenv_s(&clen, cp, sizeof(cp), "HUAWEI_CAM_PROBE") == 0 && clen > 0 && atoi(cp) != 0) {
            wantCam = true;
        }
        // A marker file lets us trigger the probe even when hwrx-agent is the
        // one that starts this process (its environment is not ours to set).
        char flagPath[MAX_PATH + 64];
        exe_dir_path("camprobe.flag", flagPath, sizeof(flagPath));
        if (GetFileAttributesA(flagPath) != INVALID_FILE_ATTRIBUTES) {
            wantCam = true;
        }
        if (wantCam) {
            host_cam_note("CAM probe requested");
            cam_probe();
        }
    }

    logf_("polling poses for %d s (0 = until killed)", seconds);
    CreateThread(NULL, 0, haptic_thread, NULL, 0, NULL);
    {
        char wd[8] = {0};
        size_t wlen = 0;
        if (getenv_s(&wlen, wd, sizeof(wd), "HUAWEI_NO_STEAMVR_KILL") != 0 || wlen == 0 || atoi(wd) == 0) {
            CreateThread(NULL, 0, watchdog_thread, NULL, 0, NULL);
            logf_("watchdog: SteamVR processes will be terminated");
        } else {
            logf_("watchdog: disabled by HUAWEI_NO_STEAMVR_KILL");
        }
    }
    {
        // Standalone use (pose probing by hand) keeps the host up regardless of
        // the service; the runtime's own launcher leaves this unset.
        char sv[8] = {0};
        size_t slen = 0;
        bool standalone = (getenv_s(&slen, sv, sizeof(sv), "HWRX_POSEHOST_STANDALONE") == 0
                           && slen > 0 && atoi(sv) != 0);
        if (!standalone) {
            CreateThread(NULL, 0, service_watchdog_thread, NULL, 0, NULL);
            logf_("service watchdog: will exit when monado-service is gone");
        }
    }
    // r2 (D0): optional profiling. Default off; enabled only when HWRX_PROFILE_OUT
    // names a csv file. One csv row per HWRX_PROF_N polls (~6 s at 168 Hz).
    struct hwrx_prof prof = {0};
    {
        char ppath[MAX_PATH] = {0};
        size_t plen = 0;
        if (getenv_s(&plen, ppath, sizeof(ppath), "HWRX_PROFILE_OUT") == 0 && plen > 0) {
            prof.fp = _fsopen(ppath, "w", _SH_DENYWR);
            if (prof.fp != NULL) {
                fprintf(prof.fp, "t_ms,cycles,runframe_avg_us,runframe_p99_us,runframe_max_us,"
                                 "getpose_avg_us,publish_avg_us,loop_avg_ms,loop_p99_ms,cpu_self_pct\n");
                fflush(prof.fp);
                prof.t0_ms = GetTickCount64();
                prof.cpu0 = proc_cpu_100ns();
                logf_("prof: writing %s every %d polls", ppath, HWRX_PROF_N);
            } else {
                logf_("prof: cannot open %s for writing", ppath);
            }
        }
    }
    LARGE_INTEGER qf, q_prev;
    QueryPerformanceFrequency(&qf);
    QueryPerformanceCounter(&q_prev);
    DWORD t0 = GetTickCount();
    int n = 0;
    while (seconds <= 0 || (int)((GetTickCount() - t0) / 1000) < seconds) {
        LARGE_INTEGER qa = {0}, qb = {0};
        if (prof.fp != NULL) QueryPerformanceCounter(&qa);
        g_provider->RunFrame();
        if (prof.fp != NULL) QueryPerformanceCounter(&qb);
        double us_rf = 0.0, us_gp = 0.0, us_pb = 0.0;
        if (prof.fp != NULL) us_rf = (double)(qb.QuadPart - qa.QuadPart) * 1e6 / (double)qf.QuadPart;
        for (auto& d : g_ctx->host.m_devs) {
            if (d.cls != vr::TrackedDeviceClass_HMD) continue;
            if (prof.fp != NULL) QueryPerformanceCounter(&qa);
            vr::DriverPose_t p = d.drv->GetPose();
            if (prof.fp != NULL) {
                QueryPerformanceCounter(&qb);
                us_gp = (double)(qb.QuadPart - qa.QuadPart) * 1e6 / (double)qf.QuadPart;
            }
            // Publish every poll, not every fourth one: at 5 ms polling that is
            // 200 Hz, so the runtime sees a pose at most 5 ms old instead of 20.
            // The runtime drops the repeats itself when the tracker hands back
            // the same pose.
            //
            // A frame the vendor marked invalid is not published at all. Writing
            // it would bump the sequence number and hand the runtime a zeroed
            // block, which erases whatever else is holding that slot (an
            // external six-DoF writer, or the last good sample the driver would
            // otherwise keep). "No data" is the honest message: say nothing.
            if (p.poseIsValid || p.deviceIsConnected) {
                if (prof.fp != NULL) QueryPerformanceCounter(&qa);
                shm_publish(p);
                if (prof.fp != NULL) {
                    QueryPerformanceCounter(&qb);
                    us_pb = (double)(qb.QuadPart - qa.QuadPart) * 1e6 / (double)qf.QuadPart;
                }
            } else if (hwrx_diag_raw_h() && n % 400 == 0) {
                logf_("pose invalid, slot left untouched");
            }
            // r2 (D4): periodic dump stays behind HWRX_DIAG_RAW=1 so a normal run
            // writes nothing here (was ~3.4 lines/s at 168 Hz).
            if (hwrx_diag_raw_h() && n % 50 == 0)
                logf_("POSE pos=(%.4f %.4f %.4f) q=(%.4f %.4f %.4f %.4f) valid=%d conn=%d result=%d",
                      p.vecPosition[0], p.vecPosition[1], p.vecPosition[2],
                      p.qRotation.w, p.qRotation.x, p.qRotation.y, p.qRotation.z,
                      (int)p.poseIsValid, (int)p.deviceIsConnected, (int)p.result);
        }
        n++;
        if (prof.fp != NULL) {
            QueryPerformanceCounter(&qa);
            double ms_lp = (double)(qa.QuadPart - q_prev.QuadPart) * 1000.0 / (double)qf.QuadPart;
            q_prev = qa;
            int i = prof.n;
            prof.rf_us[i] = us_rf;
            prof.lp_ms[i] = ms_lp;
            prof.rf_sum += us_rf;
            prof.gp_sum += us_gp;
            prof.pb_sum += us_pb;
            prof.lp_sum += ms_lp;
            if (us_rf > prof.rf_max) prof.rf_max = us_rf;
            prof.n = i + 1;
            if (prof.n >= HWRX_PROF_N) prof_flush(&prof);
        }
        Sleep(5);
    }

    if (prof.fp != NULL) {
        prof_flush(&prof);
        fclose(prof.fp);
        prof.fp = NULL;
    }
    for (auto& d : g_ctx->host.m_devs) d.drv->Deactivate();
    g_provider->Cleanup();
    // Average poll rate over the whole run: the acceptance number for the
    // timeBeginPeriod(1) call above. Before the change this reads ~63 Hz on
    // Windows 10, after it ~150-170 Hz for Sleep(5).
    {
        DWORD elapsed_ms = GetTickCount() - t0;
        logf_("done, polls=%d elapsed=%lums avg=%.1f Hz", n, (unsigned long)elapsed_ms,
              elapsed_ms > 0 ? (double)n * 1000.0 / (double)elapsed_ms : 0.0);
    }
    host_shm_close();
    if (g_log) fclose(g_log);
    timeEndPeriod(1);
    return 0;
}
