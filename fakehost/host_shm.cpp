// host_shm.cpp - shared memory publishing: vendor poses, display geometry,
// vendor status/props flush and the optional raw CSV capture.
#include <windows.h>
#include <share.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "host_internal.h"
static HANDLE g_shm = nullptr;
static struct hwrx_shm_block* g_shm_view = nullptr;

// P5-2/P5-3: copy the collected vendor status and properties into the shared
// block and bump the sequence so the runtime picks them up.
void shm_flush_vendor(void)
{
    if (!g_shm_view) return;
    struct hwrx_vendor_status st;
    struct hwrx_vendor_props pr;
    EnterCriticalSection(&g_cs);
    st = g_vstatus;
    pr = g_vprops;
    LeaveCriticalSection(&g_cs);
    const uint32_t tick = (uint32_t)GetTickCount();
    st.tick_ms = tick;
    pr.tick_ms = tick;
    if (pr.flags & HWRX_VP_IPD) {
        g_shm_view->ipd_m = pr.ipd_m;
        g_shm_view->disp_flags |= HWRX_D_IPD;
    }
    if (pr.flags & HWRX_VP_REFRESH) {
        g_shm_view->refresh_hz = pr.refresh_hz;
        g_shm_view->disp_flags |= HWRX_D_TIMING;
    }
    g_shm_view->status = st;
    g_shm_view->props = pr;
    _ReadWriteBarrier();
    InterlockedIncrement((volatile LONG*)&g_shm_view->seq);
}

// Optional raw capture: HWRX_CSV=<path> writes one line per published sample
// (vendor values, untouched) so the adapter can be tuned against real data.
static FILE* g_csv = nullptr;
static void
csv_open(void)
{
    char path[512] = {0};
    size_t len = 0;
    if (getenv_s(&len, path, sizeof(path), "HWRX_CSV") != 0 || len == 0) {
        return;
    }
    g_csv = _fsopen(path, "w", _SH_DENYNO);
    if (g_csv) {
        fprintf(g_csv, "qpc,dev,px,py,pz,qx,qy,qz,qw,vx,vy,vz,wx,wy,wz,pto,flags,result,packet\n");
    }
}

static void
csv_row(int dev, const struct hwrx_dev_pose* d, uint64_t qpc)
{
    if (!g_csv) return;
    fprintf(g_csv, "%llu,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.6f,%u,%u,%u\n",
            (unsigned long long)qpc, dev, d->pos[0], d->pos[1], d->pos[2], d->quat[0], d->quat[1],
            d->quat[2], d->quat[3], d->vel[0], d->vel[1], d->vel[2], d->angvel[0], d->angvel[1],
            d->angvel[2], d->pto, d->flags, d->result, d->packet);
}

static bool honest_ts_on(void);

void host_shm_open(void)
{    g_shm = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, HWRX_SHM_SIZE, HWRX_SHM_NAME);
    if (!g_shm) { logf_("SHM CreateFileMapping failed %lu", GetLastError()); return; }
    g_shm_view = (struct hwrx_shm_block*)MapViewOfFile(g_shm, FILE_MAP_ALL_ACCESS, 0, 0, HWRX_SHM_SIZE);
    if (!g_shm_view) { logf_("SHM MapView failed %lu", GetLastError()); return; }
    memset(g_shm_view, 0, HWRX_SHM_SIZE);
    g_shm_view->magic = HWRX_SHM_MAGIC;
    // Sensible defaults until the vendor driver pushes its own geometry.
    g_shm_view->ipd_m = (g_vprops.flags & HWRX_VP_IPD) ? g_vprops.ipd_m : 0.063f;
    g_shm_view->refresh_hz = (g_vprops.flags & HWRX_VP_REFRESH) ? g_vprops.refresh_hz : 90.0f;
    if (g_vprops.flags & HWRX_VP_IPD) {
        g_shm_view->disp_flags |= HWRX_D_IPD;
    }
    if (g_vprops.flags & HWRX_VP_REFRESH) {
        g_shm_view->disp_flags |= HWRX_D_TIMING;
    }
    logf_("SHM display: ipd=%.4f(%d) hz=%.2f(%d) eye_h=%.3f(%d) eye_d=%.4f(%d)", g_shm_view->ipd_m,
          (int)((g_vprops.flags & HWRX_VP_IPD) != 0), g_shm_view->refresh_hz,
          (int)((g_vprops.flags & HWRX_VP_REFRESH) != 0), g_vprops.eye_height_m,
          (int)((g_vprops.flags & HWRX_VP_EYE_HEIGHT) != 0), g_vprops.eye_depth_m,
          (int)((g_vprops.flags & HWRX_VP_EYE_DEPTH) != 0));
    logf_("SHM vendor: props_flags=0x%x serial=%s model=%s manufacturer=%s status_flags=0x%x events=%u",
          g_vprops.flags, g_vprops.serial, g_vprops.model, g_vprops.manufacturer, g_vstatus.flags,
          g_vstatus.event_count);
    logf_("SHM ready %s size=%d v2", HWRX_SHM_NAME, HWRX_SHM_SIZE);
    shm_flush_vendor();
    csv_open();
    logf_("pose timestamp: honest=%d lead_relax(service)=%s", (int)honest_ts_on(),
          getenv("HWRX_RELAX_MAX_LEAD") ? getenv("HWRX_RELAX_MAX_LEAD") : "(unset)");
}

// 1225-opt3 r3 (D1): optional honest sample timestamp. Default off; developer
// only switch HWRX_HONEST_TS=1 (panel debug page "honest timestamp").
// The vendor driver only changes its pose about every 10 ms while posehost
// polls faster and re-publishes the same values several times. Stamping every
// publish "now" tells the runtime a repeated sample is fresh, so its
// extrapolation gets the wrong sample age. With the switch on ts_qpc only
// advances when the pose value actually changes, and sits at the middle of
// the poll window in which that change was observed.
static bool
honest_ts_on(void)
{
    static int cached = -1;
    if (cached < 0) {
        char b[16] = {0};
        size_t l = 0;
        cached = (getenv_s(&l, b, sizeof(b), "HWRX_HONEST_TS") == 0 && l > 0 && atoi(b) != 0) ? 1 : 0;
    }
    return cached != 0;
}

// True when the vendor handed over a different pose value than the last one we
// accepted as new. q and -q are the same orientation, so align the sign first.
static bool
pose_changed(const vr::DriverPose_t& p, const float last_pos[3], const float last_quat[4])
{
    for (int i = 0; i < 3; i++) {
        float d = (float)p.vecPosition[i] - last_pos[i];
        if (d < 0.0f) d = -d;
        if (d > 1e-4f) return true;
    }
    double dot = (double)p.qRotation.x * last_quat[0] + (double)p.qRotation.y * last_quat[1] +
                 (double)p.qRotation.z * last_quat[2] + (double)p.qRotation.w * last_quat[3];
    double s = dot < 0.0 ? -1.0 : 1.0;
    const double q[4] = {p.qRotation.x * s, p.qRotation.y * s, p.qRotation.z * s, p.qRotation.w * s};
    for (int i = 0; i < 4; i++) {
        float d = (float)(q[i] - last_quat[i]);
        if (d < 0.0f) d = -d;
        if (d > 1e-4f) return true;
    }
    return false;
}

// Copies every field the vendor handed over. Nothing is interpreted here: this
// side only transports, the runtime decides what to do with it.
static void
shm_fill_dev(struct hwrx_dev_pose* d, const vr::DriverPose_t& p, uint32_t idx)
{
    d->pos[0] = (float)p.vecPosition[0];
    d->pos[1] = (float)p.vecPosition[1];
    d->pos[2] = (float)p.vecPosition[2];
    d->quat[0] = p.qRotation.x;
    d->quat[1] = p.qRotation.y;
    d->quat[2] = p.qRotation.z;
    d->quat[3] = p.qRotation.w;

    d->vel[0] = (float)p.vecVelocity[0];
    d->vel[1] = (float)p.vecVelocity[1];
    d->vel[2] = (float)p.vecVelocity[2];
    d->angvel[0] = (float)p.vecAngularVelocity[0];
    d->angvel[1] = (float)p.vecAngularVelocity[1];
    d->angvel[2] = (float)p.vecAngularVelocity[2];
    d->pto = (float)p.poseTimeOffset;

    d->wfd_q[0] = p.qWorldFromDriverRotation.x;
    d->wfd_q[1] = p.qWorldFromDriverRotation.y;
    d->wfd_q[2] = p.qWorldFromDriverRotation.z;
    d->wfd_q[3] = p.qWorldFromDriverRotation.w;
    d->dfh_q[0] = p.qDriverFromHeadRotation.x;
    d->dfh_q[1] = p.qDriverFromHeadRotation.y;
    d->dfh_q[2] = p.qDriverFromHeadRotation.z;
    d->dfh_q[3] = p.qDriverFromHeadRotation.w;
    d->dfh_t[0] = (float)p.vecDriverFromHeadTranslation[0];
    d->dfh_t[1] = (float)p.vecDriverFromHeadTranslation[1];
    d->dfh_t[2] = (float)p.vecDriverFromHeadTranslation[2];

    d->flags = (p.poseIsValid ? HWRX_F_POSE_VALID : 0u) |
               (p.deviceIsConnected ? HWRX_F_CONNECTED : 0u) |
               (p.willDriftInYaw ? HWRX_F_DRIFT_YAW : 0u) |
               (p.shouldApplyHeadModel ? HWRX_F_HEAD_MODEL : 0u);
    if (p.vecVelocity[0] != 0.0 || p.vecVelocity[1] != 0.0 || p.vecVelocity[2] != 0.0) {
        d->flags |= HWRX_F_HAS_VELOCITY;
    }
    if (p.vecAngularVelocity[0] != 0.0 || p.vecAngularVelocity[1] != 0.0 ||
        p.vecAngularVelocity[2] != 0.0) {
        d->flags |= HWRX_F_HAS_ANGVEL;
    }
    if (p.poseTimeOffset != 0.0) {
        d->flags |= HWRX_F_HAS_PTO;
    }
    d->result = (uint32_t)p.result;
    // The vendor leaves this at zero, so derive a usable sequence from the
    // publish counter: 0 would look like "never written" to the reader.
    d->packet = idx;
    d->tick_ms = (uint32_t)GetTickCount();

    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    d->ts_qpc = (uint64_t)qpc.QuadPart;
}

void shm_publish(const vr::DriverPose_t& p)
{
    if (!g_shm_view) return;
    // The vendor alternates valid poses with empty "out of range" samples at the
    // poll rate (about 2 of every 3 polls). Publishing those would hand the
    // runtime a zero pose at full rate, so skip them while a fresh valid pose
    // exists; once the gap is long enough, let the invalid sample through so the
    // runtime can drop tracking.
    static uint64_t last_valid_qpc = 0;
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    // r3 (D1): the previous poll's time is the lower edge of the window in
    // which a pose change could have arrived. Kept up to date even when this
    // poll is skipped below, so the window stays continuous.
    static uint64_t prev_poll_qpc = 0;
    static float last_pos[3];
    static float last_quat[4];
    static bool have_last = false;
    static uint64_t last_ts_qpc = 0;
    const uint64_t poll_prev = prev_poll_qpc;
    prev_poll_qpc = (uint64_t)now.QuadPart;
    if (!p.poseIsValid) {
        uint64_t age_ns = last_valid_qpc ? (uint64_t)((now.QuadPart - (LONGLONG)last_valid_qpc) *
                                                      1000000000.0 / (double)freq.QuadPart)
                                         : UINT64_MAX;
        if (age_ns < 150000000ull) {
            return;
        }
    } else {
        last_valid_qpc = (uint64_t)now.QuadPart;
    }
    shm_fill_dev(&g_shm_view->hmd, p, 0);
    if (honest_ts_on()) {
        if (p.poseIsValid && have_last && !pose_changed(p, last_pos, last_quat)) {
            // Repeated sample: keep the timestamp of the change that produced it.
            // seq still bumps below, so the reader's state machine is untouched.
            g_shm_view->hmd.ts_qpc = last_ts_qpc;
        } else {
            uint64_t ts = (uint64_t)now.QuadPart;
            const uint64_t win = (uint64_t)now.QuadPart - poll_prev;
            // Midpoint of the poll window, only when the loop is running at its
            // normal cadence (a stall longer than 100 ms falls back to "now").
            if (p.poseIsValid && poll_prev != 0 && win > 0 && win <= (uint64_t)freq.QuadPart / 10) {
                ts = poll_prev + win / 2;
            }
            g_shm_view->hmd.ts_qpc = ts;
            last_ts_qpc = ts;
            last_pos[0] = (float)p.vecPosition[0];
            last_pos[1] = (float)p.vecPosition[1];
            last_pos[2] = (float)p.vecPosition[2];
            last_quat[0] = p.qRotation.x;
            last_quat[1] = p.qRotation.y;
            last_quat[2] = p.qRotation.z;
            last_quat[3] = p.qRotation.w;
            // An invalid sample resets the memory, so the next valid one is new.
            have_last = p.poseIsValid;
        }
    }
    g_shm_view->ts_qpc = g_shm_view->hmd.ts_qpc;
    csv_row(0, &g_shm_view->hmd, g_shm_view->hmd.ts_qpc);
    _ReadWriteBarrier();
    InterlockedIncrement((volatile LONG*)&g_shm_view->seq);
}

void shm_publish_ctrl(uint32_t idx, const vr::DriverPose_t& p)
{
    if (!g_shm_view || idx == 0 || idx > 2) return;
    struct hwrx_dev_pose* c = &g_shm_view->ctrl[idx - 1];
    // Same rule as the head: an empty sample must not erase a live pose.
    static uint64_t last_valid_qpc[3];
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!p.poseIsValid) {
        uint64_t lv = last_valid_qpc[idx];
        uint64_t age_ns = lv ? (uint64_t)((now.QuadPart - (LONGLONG)lv) * 1000000000.0 /
                                         (double)freq.QuadPart)
                             : UINT64_MAX;
        if (age_ns < 150000000ull) {
            return;
        }
    } else {
        last_valid_qpc[idx] = (uint64_t)now.QuadPart;
    }
    shm_fill_dev(c, p, idx);
    csv_row((int)idx, c, c->ts_qpc);
    _ReadWriteBarrier();
    InterlockedIncrement((volatile LONG*)&g_shm_view->seq);
}

// ---- display geometry pushed by the vendor driver ----------------------
// These used to be empty overrides: the vendor was telling us the real IPD,
// eye placement and optical FOV and the host threw it away, which is why the
// runtime fell back to 63 mm / 90 deg constants.
void
host_set_eye_to_head(const vr::HmdMatrix34_t& l, const vr::HmdMatrix34_t& r)
{
    if (!g_shm_view) return;
    memcpy(g_shm_view->eye_to_head_l, l.m, sizeof(float) * 12);
    memcpy(g_shm_view->eye_to_head_r, r.m, sizeof(float) * 12);
    float ipd = 2.0f * fabsf(l.m[0][3]);
    if (ipd > 0.03f && ipd < 0.12f) {
        g_shm_view->ipd_m = ipd;
        g_shm_view->disp_flags |= HWRX_D_IPD;
    }
    g_shm_view->disp_flags |= HWRX_D_EYE_TO_HEAD;
    logf_("HOST EyeToHead l=(%.4f %.4f %.4f) r=(%.4f %.4f %.4f) ipd=%.4f", l.m[0][3], l.m[1][3],
          l.m[2][3], r.m[0][3], r.m[1][3], r.m[2][3], ipd);
}

void
host_set_projection_raw(const vr::HmdRect2_t& l, const vr::HmdRect2_t& r)
{
    if (!g_shm_view) return;
    // HmdRect2_t: topLeft = (left, top) tangent, bottomRight = (right, bottom).
    g_shm_view->proj_raw_l[0] = l.vTopLeft.v[0];
    g_shm_view->proj_raw_l[1] = l.vBottomRight.v[0];
    g_shm_view->proj_raw_l[2] = l.vTopLeft.v[1];
    g_shm_view->proj_raw_l[3] = l.vBottomRight.v[1];
    g_shm_view->proj_raw_r[0] = r.vTopLeft.v[0];
    g_shm_view->proj_raw_r[1] = r.vBottomRight.v[0];
    g_shm_view->proj_raw_r[2] = r.vTopLeft.v[1];
    g_shm_view->proj_raw_r[3] = r.vBottomRight.v[1];
    g_shm_view->disp_flags |= HWRX_D_PROJECTION;
    logf_("HOST ProjectionRaw L=(%.4f %.4f %.4f %.4f) R=(%.4f %.4f %.4f %.4f)", l.vTopLeft.v[0],
          l.vBottomRight.v[0], l.vTopLeft.v[1], l.vBottomRight.v[1], r.vTopLeft.v[0], r.vBottomRight.v[0],
          r.vTopLeft.v[1], r.vBottomRight.v[1]);
}

// The vendor never hands us a refresh rate, but it does tick VsyncEvent, so
// measure the interval instead of hard coding 90 Hz.
void
host_vsync(double offset_s)
{
    if (!g_shm_view) return;
    LARGE_INTEGER qpc, freq;
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    static uint64_t last = 0;
    if (last != 0 && qpc.QuadPart > last) {
        double dt = (double)(qpc.QuadPart - last) / (double)freq.QuadPart;
        if (dt > 0.005 && dt < 0.05) {
            float hz = (float)(1.0 / dt);
            // Light smoothing, a single long frame must not read as 40 Hz.
            g_shm_view->refresh_hz = g_shm_view->refresh_hz * 0.9f + hz * 0.1f;
        }
    }
    last = (uint64_t)qpc.QuadPart;
    g_shm_view->last_vsync = (float)offset_s;
    g_shm_view->disp_flags |= HWRX_D_TIMING;
}

// Accessors for the other modules (haptic thread and main cleanup).
struct hwrx_shm_block*
host_shm_view(void)
{
    return g_shm_view;
}

void
host_shm_close(void)
{
    if (g_shm_view) { UnmapViewOfFile(g_shm_view); g_shm_view = nullptr; }
    if (g_shm) { CloseHandle(g_shm); g_shm = nullptr; }
}
