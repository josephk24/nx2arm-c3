// nx2arm-c3 (DM_C3_LOADLOG=1): what a loading screen of Crysis 3 Remastered spends its 30 s on. The game marks a load itself: nn::oe::SetPerformanceConfiguration 0x20003 at its start,
// another one at its end (hle_oe.c). Log 234432: it is one thread's work at a time, the main thread for 10 s, then 'RenderLoadingThread' at 90% of a core for 16 s with 50 MB/s read.
// [c3load], a line a second: frames, what was read, the busiest thread with its user and kernel time, the cores it ran on and their clock; and at the end where that thread's
// time went (its program counter 40 times a second, by 256 bytes of a module). Three seconds in six the busiest thread is kept to the fastest cores, so one load compares the two.
// Build with C3_LOADLOG_DEFAULT 1 for a test patch that leaves env.txt alone. docs/c3/loading-times.md
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "dm.h"
#ifndef C3_LOADLOG_DEFAULT
#define C3_LOADLOG_DEFAULT 0
#endif
#define C3L_CFG 0x20003
enum { MAX_S = 120, TASKS = 512, CORES = 16, PCS = 4096, WHO = 2 };
void dm_c3_load_cfg(int cfg); int dm_c3_load_on(void); void dm_c3_load_read(uint64_t bytes, uint64_t ns);
uint64_t vk_cur_frame(void) __attribute__((weak));   // gfx_vk_core.c
static _Atomic unsigned g_load;   // odd while a load runs; counts up at each start and end
static _Atomic uint64_t g_rb, g_rn, g_rns;
static int frames(void) { return vk_cur_frame ? (int)vk_cur_frame() : 0; }
static int on(void) { const char *e = getenv("DM_C3_LOADLOG"); return e && *e ? atoi(e) > 0 : C3_LOADLOG_DEFAULT; }

typedef struct { int tid; uint64_t u, s; } task_t_;
typedef struct { int tid, n, np; char name[24]; struct { uint64_t pc; int n; } p[PCS]; } prof_t;
static int stat_of(int tid, uint64_t *u, uint64_t *s, int *cpu, int *nice) {   // utime, stime, nice and the core it last ran on
    char p[64], b[512]; snprintf(p, sizeof p, "/proc/self/task/%d/stat", tid); FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0; char *q = strrchr(b, ')'); if (!q) return 0;
    char *sv, *t = strtok_r(q + 2, " ", &sv); *u = *s = 0; *cpu = -1; *nice = 0;
    for (int i = 3; t; i++, t = strtok_r(NULL, " ", &sv)) { if (i == 14) *u = strtoull(t, 0, 10); else if (i == 15) *s = strtoull(t, 0, 10); else if (i == 19) *nice = atoi(t); else if (i == 39) { *cpu = atoi(t); break; } }
    return 1;
}
static int tasks(task_t_ *o) {
    DIR *d = opendir("/proc/self/task"); if (!d) return 0; int n = 0, c, k; struct dirent *e;
    while ((e = readdir(d)) && n < TASKS) { int t = atoi(e->d_name); if (t > 0 && stat_of(t, &o[n].u, &o[n].s, &c, &k)) o[n++].tid = t; }
    closedir(d); return n;
}
static void name_of(int tid, char *o, size_t n) { char p[64]; snprintf(p, sizeof p, "/proc/self/task/%d/comm", tid); FILE *f = fopen(p, "r"); o[0] = 0; if (f) { if (fgets(o, (int)n, f)) o[strcspn(o, "\n")] = 0; fclose(f); } }
static long mhz(int c, const char *what) { char p[96]; long v = 0; snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/cpufreq/%s", c, what); FILE *f = fopen(p, "r"); if (f) { if (fscanf(f, "%ld", &v) != 1) v = 0; fclose(f); } return v / 1000; }
static void sample(prof_t *w, int tid) {   // where the thread is now: parked for a moment, as a thread dump does (darwin_compat.c)
    if (!tid || tid == gettid()) return;
    prof_t *p = NULL; for (int i = 0; i < WHO && !p; i++) if (w[i].tid == tid) p = &w[i];
    for (int i = 0; i < WHO && !p; i++) if (!w[i].tid) { p = &w[i]; p->tid = tid; name_of(tid, p->name, sizeof p->name); }
    if (!p || thread_suspend((thread_act_t)tid) != KERN_SUCCESS) return;
    arm_thread_state64_t st; mach_msg_type_number_t n = ARM_THREAD_STATE64_COUNT; int ok = thread_get_state((thread_act_t)tid, ARM_THREAD_STATE64, (thread_state_t)&st, &n) == KERN_SUCCESS;
    thread_resume((thread_act_t)tid); if (!ok) return;
    uint64_t pc = __darwin_arm_thread_state64_get_pc(st) & ~0xffull; p->n++;
    for (int i = 0; i < p->np; i++) if (p->p[i].pc == pc) { p->p[i].n++; return; }
    if (p->np < PCS) { p->p[p->np].pc = pc; p->p[p->np++].n = 1; }
}
static void where(uint64_t pc, char *o, size_t n) {
    module_t *m = module_of((void *)(uintptr_t)(pc + 0x80)); Dl_info d;
    if (m) snprintf(o, n, "%s+%#llx", m->name, (unsigned long long)(pc - (uint64_t)(uintptr_t)m->base));
    else if (dladdr((void *)(uintptr_t)(pc + 0x80), &d) && d.dli_fname) { const char *b = strrchr(d.dli_fname, '/'); snprintf(o, n, "%s+%#llx(%s)", b ? b + 1 : d.dli_fname, (unsigned long long)(pc - (uint64_t)(uintptr_t)d.dli_fbase), d.dli_sname ? d.dli_sname : "?"); }
    else snprintf(o, n, "%#llx", (unsigned long long)pc);
}
static void report(prof_t *w) {
    for (int k = 0; k < WHO; k++) { prof_t *p = &w[k]; if (!p->n) continue;
        char l[1600]; size_t o = 0;
        for (int i = 0; i < 24 && o < sizeof l - 120; i++) { int b = -1; for (int j = 0; j < p->np; j++) if (p->p[j].n && (b < 0 || p->p[j].n > p->p[b].n)) b = j;
            if (b < 0) break; char s[110]; where(p->p[b].pc, s, sizeof s); o += (size_t)snprintf(l + o, sizeof l - o, " %.1f%% %s;", 100.0 * p->p[b].n / p->n, s); p->p[b].n = 0; }
        LOG("[c3load] thread %d '%s', %d samples at %d places:%s", p->tid, p->name, p->n, p->np, l); }
}
static void *watch(void *a) {
    unsigned me = (unsigned)(uintptr_t)a; pthread_setname_np(pthread_self(), "c3 load");
    task_t_ *was = calloc(TASKS, sizeof *was), *now = calloc(TASKS, sizeof *now); prof_t *w = calloc(WHO, sizeof *w); if (!was || !now || !w) { free(was); free(now); free(w); return NULL; }
    long top = 0, hz = sysconf(_SC_CLK_TCK), nc = sysconf(_SC_NPROCESSORS_CONF); if (nc > CORES) nc = CORES; if (hz <= 0) hz = 100; cpu_set_t fast, old; CPU_ZERO(&fast); CPU_ZERO(&old);
    char ml[160] = ""; size_t mo = 0; for (int c = 0; c < nc; c++) { long v = mhz(c, "cpuinfo_max_freq"); if (v > top) top = v; mo += (size_t)snprintf(ml + mo, sizeof ml - mo, " %ld", v); }
    for (int c = 0; c < nc; c++) if (top && mhz(c, "cpuinfo_max_freq") == top) CPU_SET(c, &fast);
    LOG("[c3load] a load starts; the cores' highest clocks (MHz):%s", ml);
    int nw = tasks(was), busy = 0, pinned = 0, err = 0, pf = frames(); uint64_t pb = atomic_load(&g_rb), pn = atomic_load(&g_rn), pr = atomic_load(&g_rns), last = now_ns(), t0 = last;
    for (int s = 1; s <= MAX_S && atomic_load(&g_load) == me; s++) {
        int core[CORES] = {0}, nice = 0, c; uint64_t u, sy; long clk = 0; int nclk = 0;
        for (int k = 1; k <= 40; k++) { uint64_t due = t0 + (uint64_t)(s - 1) * 1000000000ull + (uint64_t)k * 25000000ull, t = now_ns(); if (due > t) usleep((useconds_t)((due - t) / 1000));
            if (atomic_load(&g_load) != me) break;
            if (busy) { sample(w, busy); if (stat_of(busy, &u, &sy, &c, &nice) && c >= 0 && c < nc) { core[c]++; if (k % 8 == 0) { clk += mhz(c, "scaling_cur_freq"); nclk++; } } } }
        if (atomic_load(&g_load) != me) break;
        int nn = tasks(now), bi = -1; uint64_t bu = 0, bs = 0;
        for (int i = 0; i < nn; i++) for (int j = 0; j < nw; j++) if (was[j].tid == now[i].tid) { uint64_t du = now[i].u - was[j].u, ds = now[i].s - was[j].s; if (bi < 0 || du + ds > bu + bs) { bi = i; bu = du; bs = ds; } break; }
        uint64_t t = now_ns(), b = atomic_load(&g_rb), n = atomic_load(&g_rn), r = atomic_load(&g_rns); double d = (double)(t - last) / 1e9; int f = frames(), tid = bi < 0 ? 0 : now[bi].tid; char nm[24] = "", cl[96] = ""; size_t o = 0; if (tid) name_of(tid, nm, sizeof nm);
        for (int i = 0; i < nc && o < sizeof cl - 12; i++) if (core[i]) o += (size_t)snprintf(cl + o, sizeof cl - o, " %d:%d", i, core[i]);
        LOG("[c3load] %2d s%s: frames %d, read %.1f MB in %llu (%.0f ms); busiest %d '%s' user %.0f + kernel %.0f ms/s; %d was on cores%s (of 40), %ld MHz, nice %d", s, pinned ? " FAST CORES" : err ? " (fast cores refused)" : "", f - pf, (double)(b - pb) / 1e6, (unsigned long long)(n - pn), (double)(r - pr) / 1e6,
            tid, nm, (double)bu * 1000 / (double)hz / d, (double)bs * 1000 / (double)hz / d, busy, cl, nclk ? clk / nclk : 0, nice);
        pb = b; pn = n; pr = r; pf = f; last = t; task_t_ *x = was; was = now; now = x; nw = nn;
        if (pinned && (tid != busy || s % 6 < 3)) { sched_setaffinity(busy, sizeof old, &old); pinned = 0; }
        busy = tid; err = 0;
        if (!pinned && busy && s % 6 >= 3 && CPU_COUNT(&fast) && !sched_getaffinity(busy, sizeof old, &old)) { if (sched_setaffinity(busy, sizeof fast, &fast)) err = errno; else pinned = 1; }
    }
    if (pinned) sched_setaffinity(busy, sizeof old, &old);
    report(w); free(was); free(now); free(w); return NULL;
}
void dm_c3_load_cfg(int cfg) {   // hle_oe.c, each nn::oe::SetPerformanceConfiguration
    static uint64_t t0, b0; static int f0; unsigned g = atomic_load(&g_load); int start = cfg == C3L_CFG;
    if (start == (int)(g & 1) || (start && !on())) return;
    g = atomic_fetch_add(&g_load, 1) + 1;
    if (!start) { LOG("[c3load] the load ended: %.1f s, %d frames, %.1f MB read", (double)(now_ns() - t0) / 1e9, frames() - f0, (double)(atomic_load(&g_rb) - b0) / 1e6); return; }
    t0 = now_ns(); f0 = frames(); b0 = atomic_load(&g_rb);
    pthread_t p; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED); pthread_create(&p, &at, watch, (void *)(uintptr_t)g); pthread_attr_destroy(&at);
}
int dm_c3_load_on(void) { return atomic_load_explicit(&g_load, memory_order_relaxed) & 1; }
void dm_c3_load_read(uint64_t bytes, uint64_t ns) { atomic_fetch_add(&g_rb, bytes); atomic_fetch_add(&g_rn, 1); atomic_fetch_add(&g_rns, ns); }   // hle_fs.c, a read during a load
