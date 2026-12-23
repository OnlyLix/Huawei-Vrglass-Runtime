// host_haptic.cpp - haptic event queue (vendor driver -> host) and the thread
// that turns shared-memory haptic requests into vendor haptic events.
#include <windows.h>

#include "host_internal.h"

// ---- haptic event queue -------------------------------------------------
// The vendor driver polls IVRServerDriverHost::PollNextEvent for
// VREvent_Input_HapticVibration and turns it into a serial packet for the
// controllers. Nothing in this host ever produced an event before, so the
// motors stayed silent no matter what the application asked for.
static HapRequest g_hap_q[16];
static volatile LONG g_hap_head = 0; // written by producers
static volatile LONG g_hap_tail = 0; // written by the driver thread

static uint64_t g_hap_container[4] = {0, 0, 0, 0};
static uint32_t g_hap_component[4] = {0, 0, 0, 0};
static volatile LONG g_hap_count = 0;

void
g_hap_record(uint64_t container, uint32_t component)
{
    LONG i = InterlockedIncrement(&g_hap_count) - 1;
    if (i >= 0 && i < 4) {
        g_hap_container[i] = container;
        g_hap_component[i] = component;
    }
    logf_("HAPTIC component %u on container %llu (index %ld)", component,
          (unsigned long long)container, i);
}

static void
g_hap_push(uint64_t container, uint32_t component, float duration_s, float amplitude)
{
    LONG head = g_hap_head;
    HapRequest* r = &g_hap_q[head & 15];
    r->container = container;
    r->component = component;
    r->duration_s = duration_s;
    r->amplitude = amplitude;
    _ReadWriteBarrier();
    InterlockedExchange(&g_hap_head, head + 1);
}

bool
g_hap_pop(HapRequest* out)
{
    LONG tail = g_hap_tail;
    if (tail == g_hap_head) {
        return false;
    }
    *out = g_hap_q[tail & 15];
    InterlockedExchange(&g_hap_tail, tail + 1);
    return true;
}

// Watches the haptic request slots in the shared memory and turns changes into
// haptic events for the vendor driver.
DWORD WINAPI
haptic_thread(void*)
{
    uint32_t last_seq[2] = {0, 0};
    while (true) {
        struct hwrx_shm_block* shm = host_shm_view();
        if (shm) {
            for (int i = 0; i < 2; i++) {
                uint32_t s = shm->haptic[i].seq;
                if (s != last_seq[i]) {
                    last_seq[i] = s;
                    float amp = shm->haptic[i].amplitude;
                    float dur = shm->haptic[i].duration_s;
                    if (amp > 0.001f) {
                        if (dur <= 0.0f) dur = 0.05f;
                        if (dur > 0.5f) dur = 0.5f;
                        LONG n = g_hap_count;
                        uint64_t cont = (n > i) ? g_hap_container[i] : 0;
                        uint32_t comp = (n > i) ? g_hap_component[i] : 0;
                        if (cont != 0) {
                            g_hap_push(cont, comp, dur, amp);
                        }
                    }
                }
            }
        }
        Sleep(4);
    }
    return 0;
}