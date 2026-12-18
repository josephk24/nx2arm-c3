// The guest's x18 in the real x18 (DM_X18_NATIVE; x18_native.h has the rewriting itself). Crysis 3 Remastered's main names x18 at 14,656 places, and in a loading screen 60% of the
// busiest thread's time went into their stubs (docs/c3/loading-times.md). dm/tools/patch_nso.py makes the stubs because Apple's kernel clobbers x18; Linux keeps it, and code built
// for Android leaves it alone, the host included (-ffixed-x18). The one user is the shadow call stack: a library built with it pushes x30 at [x18], so with the guest's x18 in there
// it would write into the game's memory. The loaded libraries are looked through for that push first, and again a minute later for the ones loaded meanwhile (the GPU driver).
// Across calls nothing has to be kept: x18 is a scratch register that no function expects to find again after a call.
// 1 = native where no library has a shadow call stack, else the slot with shorter stubs; 2 = the shorter stubs; 3 = native whatever the libraries; 0 = as the rewriter wrote them
#include "dm.h"
#include "hle.h"
#include "game_profile.h"
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include "x18_native.h"
#ifndef X18_NATIVE_DEFAULT
#define X18_NATIVE_DEFAULT (DM_GAME_PROGRAM_ID == 0x0100CD3010AE2000ull)   // Crysis 3 Remastered only: each Crysis is changed on its own (the player's rule)
#endif
void dm_x18_module(module_t *m); int dm_x18_reg(void);
static int g_mode = -1, g_slots;   // g_slots: modules whose x18 is still in the thread slot
int dm_x18_reg(void) { return (g_mode == 1 || g_mode == 3) && !g_slots; }   // is the guest's x18 in the register (hle_thread.c, for a thread's context)

#ifdef __ANDROID__
#define SCS_PUSH 0xF800865Eu   // str x30, [x18], #8
#define SCS_POP 0xF85F8E5Eu    // ldr x30, [x18, #-8]!
typedef struct { int libs, scs; uint64_t bytes, unread; char who[400]; } scs_t;
static double ms_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static scs_t scs_look(void) {
    scs_t r = {0}; enum { N = 1 << 18 }; uint32_t *buf = malloc(N); FILE *f = fopen("/proc/self/maps", "r"); char line[1024], last[512] = "";
    if (!buf || !f) { r.scs = -1; if (f) fclose(f); free(buf); return r; }
    while (fgets(line, sizeof line, f)) {
        unsigned long lo, hi, off; char perm[8], path[512] = "";
        if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %511[^\n]", &lo, &hi, perm, &off, path) < 4 || perm[2] != 'x') continue;
        if (!strstr(path, ".so") && !strstr(path, "/linker64") && !strstr(path, ".apk") && strcmp(path, "[vdso]")) continue;
        uint64_t push = 0, pop = 0; int fd = -1;
        for (unsigned long a = lo; a < hi; a += N) {
            // read through the kernel: a library another thread unloads meanwhile is an error here, not a fault
            size_t n = hi - a < N ? hi - a : N; struct iovec to = {buf, n}, from = {(void *)a, n}; ssize_t got = process_vm_readv(getpid(), &to, 1, &from, 1, 0);
            if (got <= 0 && path[0] == '/') { if (fd < 0) fd = open(path, O_RDONLY | O_CLOEXEC); if (fd >= 0) got = pread(fd, buf, n, (off_t)(off + (a - lo))); }   // execute-only
            if (got <= 0) { r.unread += n; continue; }
            r.bytes += (uint64_t)got;
            for (ssize_t i = 0; i < got / 4; i++) { push += buf[i] == SCS_PUSH; pop += buf[i] == SCS_POP; }
        }
        if (fd >= 0) close(fd);
        if (strcmp(last, path)) { r.libs++; snprintf(last, sizeof last, "%s", path); }
        if (push && pop) {
            const char *b = strrchr(path, '/'); size_t l = strlen(r.who); r.scs++;
            snprintf(r.who + l, sizeof r.who - l, " %s(%llu)", b ? b + 1 : path, (unsigned long long)push);
        }
    }
    fclose(f); free(buf);
    return r;
}
static void *scs_again(void *a) {
    (void)a; sleep(60); scs_t r = scs_look();
    LOG("%s[x18] libraries a minute on: %d, %.0f MB, %d with a shadow call stack%s%s", r.scs ? "[RED] " : "", r.libs, r.bytes / 1e6, r.scs, r.scs > 0 ? ":" : "", r.who);
    return NULL;
}
static void choose(void) {
    const char *e = getenv("DM_X18_NATIVE"); g_mode = e && *e ? atoi(e) : X18_NATIVE_DEFAULT;
    if (g_mode != 1 && g_mode != 3) { LOG("[x18] %s", g_mode == 2 ? "in the thread slot, shorter stubs" : "in the thread slot, stubs as rewritten"); return; }
    double t = ms_now(); scs_t r = scs_look(); uint64_t here; __asm__ volatile("mov %0, x18" : "=r"(here));
    LOG("[x18] libraries: %d, %.0f MB read (%.0f MB not readable) in %.0f ms, %d with a shadow call stack%s%s; the host's x18 here %#llx", r.libs, r.bytes / 1e6, r.unread / 1e6, ms_now() - t,
        r.scs, r.scs > 0 ? ":" : "", r.who, (unsigned long long)here);
    if (g_mode == 1 && (r.scs || !r.libs)) { g_mode = 2; LOG("[RED] [x18] not safe in the register here: kept in the thread slot, with shorter stubs"); return; }
    pthread_t th; if (!pthread_create(&th, NULL, scs_again, NULL)) pthread_detach(th);
}
// called by the loader with the module's image still writable, before its code becomes executable
void dm_x18_module(module_t *m) {
    if (g_mode < 0) choose();
    if (g_mode <= 0) { g_slots++; return; }
    uint64_t np = m->patch_off < 0 ? m->patch_len : m->size - (uint64_t)m->patch_off; double t = ms_now();
    x18_img im = {(uint32_t *)m->base, (int64_t)(m->text_end / 4), (uint32_t *)(m->base + m->patch_off), (int64_t)(np / 4), m->patch_off, (int64_t)m->key_page_off, m->key_idx[0], (unsigned)g_key18};
    x18_count c = x18_check(&im);
    if (c.strange) { g_slots++; LOG("[RED] [x18] %s: %d of %d stubs in no known form: left as rewritten", m->name, c.strange, c.stubs); return; }
    if (g_mode == 2) { c = x18_short(&im); g_slots++; LOG("[x18] %s: %d of %d stubs shortened, in %.0f ms", m->name, c.plain, c.stubs, ms_now() - t); return; }
    c = x18_native(&im); if (c.strange) die("[x18] %s: out of memory", m->name);
    LOG("[x18] %s: %d of %d places run the game's own instruction again (plain %d, branches %d, addresses %d, sp %d, jump tables %d, exclusive %d), %d keep a stub, in %.0f ms", m->name, c.stubs - c.kept, c.stubs,
        c.plain, c.cond, c.pcrel, c.sp, c.br, c.window, c.kept, ms_now() - t);
}
#else
void dm_x18_module(module_t *m) { (void)m; g_mode = 0; }   // Linux: the thread slots are elsewhere, and its compilers use x18 as a scratch register
#endif
