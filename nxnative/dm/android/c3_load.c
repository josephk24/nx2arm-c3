// nx2arm-c3: the game's loading screens (Crysis 3 Remastered). A level takes 30.1-30.3 s on the phone in 8 loads of 10, hot or cool, fast or throttled (logs of 2026-12-17): a wait or
// work done once a frame, not the CPU's speed. The game marks a load itself: nn::oe::SetPerformanceConfiguration 0x20003 at its start, another one at its end (hle_oe.c).
//   DM_C3_LOADFAST (default 1): frames are paced at 60 instead of the profile's 30 while a level loads (DM_FPS_PIN, read every 30 frames), the player's rate is back at the end
//   DM_C3_LOADLOG (default C3_LOADLOG_DEFAULT): [c3load] a line a second of a load (frames, files read, the busiest threads), and every guest thread's wait at 8 and 20 s
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../host/dm.h"
#ifndef C3_LOADLOG_DEFAULT
#define C3_LOADLOG_DEFAULT 0
#endif
#define C3L_CFG 0x20003
#define C3L_MAX_S 120   // a load that never says it ended: the pace goes back on its own
void dm_thread_cpu(char *out, size_t n, double secs);
void svc_thread_dump(void);
uint64_t vk_cur_frame(void) __attribute__((weak));   // gfx_vk_core.c

static _Atomic unsigned g_load;   // odd while a load runs; counts up at each start and end
static _Atomic uint64_t g_rb, g_rn, g_rns, g_opens;
static char g_pin[8]; static int g_pinned;   // under g_mu
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static int opt(const char *k, int def) { const char *e = getenv(k); return e && *e ? atoi(e) : def; }
static void pace(int fast) {
    pthread_mutex_lock(&g_mu);
    if (fast && !g_pinned) { const char *e = getenv("DM_FPS_PIN");
        if (e && (!strcmp(e, "30") || !strcmp(e, "40"))) { snprintf(g_pin, sizeof g_pin, "%s", e); setenv("DM_FPS_PIN", "60", 1); g_pinned = 1; } }
    else if (!fast && g_pinned) { const char *e = getenv("DM_FPS_PIN"); if (e && !strcmp(e, "60")) setenv("DM_FPS_PIN", g_pin, 1); g_pinned = 0; }
    pthread_mutex_unlock(&g_mu);
}
static void *watch(void *a) {
    unsigned me = (unsigned)(uintptr_t)a; int log = opt("DM_C3_LOADLOG", C3_LOADLOG_DEFAULT) > 0; pthread_setname_np(pthread_self(), "c3 load");
    uint64_t t0 = now_ns(), pb = atomic_load(&g_rb), pn = atomic_load(&g_rn), pt = atomic_load(&g_rns), po = atomic_load(&g_opens), last = t0; int pf = vk_cur_frame ? (int)vk_cur_frame() : 0; char cpu[400];
    if (log) dm_thread_cpu(cpu, sizeof cpu, 1);   // the threads' baseline
    for (int s = 1; s <= C3L_MAX_S; s++) {
        uint64_t due = t0 + (uint64_t)s * 1000000000ull; while (now_ns() < due && atomic_load(&g_load) == me) usleep(20000);
        if (atomic_load(&g_load) != me) return NULL;
        if (!log) continue;
        uint64_t t = now_ns(), b = atomic_load(&g_rb), n = atomic_load(&g_rn), r = atomic_load(&g_rns), o = atomic_load(&g_opens); int f = vk_cur_frame ? (int)vk_cur_frame() : 0;
        dm_thread_cpu(cpu, sizeof cpu, (t - last) / 1e9);
        LOG("[c3load] %2d s: frames %d, read %.1f MB in %llu reads (%.0f ms), opened %llu; CPU %s", s, f - pf, (b - pb) / 1e6, (unsigned long long)(n - pn), (r - pt) / 1e6, (unsigned long long)(o - po), cpu);
        pb = b; pn = n; pt = r; po = o; pf = f; last = t;
        if (s == 8 || s == 20) { LOG("[c3load] %d s: guest threads", s); svc_thread_dump(); }
    }
    LOG("[c3load] no end after %d s: the player's frame rate is back", C3L_MAX_S); pace(0); return NULL;
}
void dm_c3_load_cfg(int cfg) {   // hle_oe.c, each nn::oe::SetPerformanceConfiguration
    static uint64_t t0; static int f0; static uint64_t b0; unsigned g = atomic_load(&g_load); int on = cfg == C3L_CFG, fast = opt("DM_C3_LOADFAST", 1) > 0;
    if (on == (int)(g & 1)) return;
    g = atomic_fetch_add(&g_load, 1) + 1;
    if (on) { t0 = now_ns(); f0 = vk_cur_frame ? (int)vk_cur_frame() : 0; b0 = atomic_load(&g_rb); if (fast) pace(1);
        LOG("[c3load] a load starts (%s)", fast ? "paced at 60 fps" : "DM_C3_LOADFAST=0: the player's rate");
        pthread_t p; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&p, &at, watch, (void *)(uintptr_t)g)) pace(0);   // nobody to end an endless load: the pace as it was
        pthread_attr_destroy(&at);
    } else { pace(0); LOG("[c3load] the load ended: %.1f s, %d frames, %.1f MB read", (now_ns() - t0) / 1e9, (vk_cur_frame ? (int)vk_cur_frame() : 0) - f0, (atomic_load(&g_rb) - b0) / 1e6); }
}
int dm_c3_load_on(void) { return atomic_load_explicit(&g_load, memory_order_relaxed) & 1; }
void dm_c3_load_read(uint64_t bytes, uint64_t ns) { atomic_fetch_add(&g_rb, bytes); atomic_fetch_add(&g_rn, 1); atomic_fetch_add(&g_rns, ns); }   // hle_fs.c, a read during a load
void dm_c3_load_open(const char *path) {   // hle_fs.c, a file opened during a load
    static _Atomic int said; atomic_fetch_add(&g_opens, 1);
    if (opt("DM_C3_LOADLOG", C3_LOADLOG_DEFAULT) > 0 && atomic_fetch_add(&said, 1) < 300) LOG("[c3load] opens %s", path);
}
