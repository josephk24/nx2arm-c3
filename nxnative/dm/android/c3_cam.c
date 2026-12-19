// nx2arm-c3 (c3cam1, DM_C3_CAMSCAN=1, diagnostic only): where Crysis 3 Remastered keeps the player's view direction, step 1 of the finger writing the camera directly.
// No game file is read here and nothing is written to the game's memory: the game's own memory is read with process_vm_readv (a page that went away is an error,
// not a crash) on a low-priority thread. A first pass over the process's writable anonymous memory keeps every place that looks like a turn about the vertical:
// a quaternion (x y z w) with x = y = 0, or a 3x4 matrix with no tilt (m02 m12 m20 m21 = 0, m22 = 1, m00 = m11). Then, every 0.4 s, the finger's own turn
// (front_android.c dm_tl_yaw_total, revolutions) is compared with each place's angle: a place that keeps still while the finger turns, or turns the other way
// half the time, is dropped. What is left is logged as [c3cam] with its address, its kind, its angle and the ratio of its turn to the finger's.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>
#include "dm.h"
#include "game_profile.h"

void dm_c3_cam_tick(void);
#if DM_GAME_PROGRAM_ID == 0x0100CD3010AE2000ull
double dm_tl_yaw_total(void) __attribute__((weak));   // front_android.c: the finger's turn about the vertical so far, revolutions
uint32_t dm_c3_ctx_mask(void) __attribute__((weak));   // loader.c: ~0u in play
void dm_haptics_android_tap(void) __attribute__((weak));   // front_android.c: one short buzz
static void buzz(int n) { for (int i = 0; i < n && dm_haptics_android_tap; i++) { dm_haptics_android_tap(); usleep(250000); } }   // (c3cam5) the search's steps felt, nothing is drawn
enum { CAP = 1 << 20, BATCH = 256, QSZ = 16, MSZ = 48 };
typedef struct { uint64_t a; float ang, rs, rmin, rmax; int16_t hit, miss, act; uint8_t kind; } cand_t;   // (c3cam2) rmin / rmax: the spread of its turn / the finger's   // kind 0 quaternion, 1 matrix
static cand_t *g_c; static size_t g_n;
static _Atomic int g_state;   // 0 not started, 1 running
static int64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000 + t.tv_nsec; }
static int peekv(const uint64_t *a, size_t sz, size_t n, uint8_t *out, uint8_t *ok) {   // n reads of sz bytes; ok[i] = 1 where read
    struct iovec l[BATCH], r[BATCH]; size_t i = 0;
    while (i < n) {
        size_t k = n - i < BATCH ? n - i : BATCH;
        for (size_t j = 0; j < k; j++) { l[j].iov_base = out + (i + j) * sz; l[j].iov_len = sz; r[j].iov_base = (void *)(uintptr_t)a[i + j]; r[j].iov_len = sz; }
        ssize_t got = process_vm_readv(getpid(), l, k, r, k, 0); size_t full = got > 0 ? (size_t)got / sz : 0;
        for (size_t j = 0; j < k; j++) ok[i + j] = j < full;
        if (full < k) { ok[i + full] = 0; i += full + 1; } else i += k;   // the one that failed is dropped, the rest read again
    }
    return 1;
}
static int yaw_of(const float *f, int kind, float *ang) {
    if (kind == 0) {
        float x = f[0], y = f[1], z = f[2], w = f[3];
        if (!(fabsf(x) < 1e-5f && fabsf(y) < 1e-5f && fabsf(z) > 0.02f && fabsf(z * z + w * w - 1.f) < 2e-4f)) return 0;
        *ang = 2.f * atan2f(z, w); return 1;
    }
    float m00 = f[0], m02 = f[2], m10 = f[4], m11 = f[5], m12 = f[6], m20 = f[8], m21 = f[9], m22 = f[10];
    if (!(fabsf(m02) < 1e-5f && fabsf(m12) < 1e-5f && fabsf(m20) < 1e-5f && fabsf(m21) < 1e-5f && fabsf(m22 - 1.f) < 1e-4f && fabsf(m00 - m11) < 1e-4f &&
          fabsf(m10) > 0.02f && fabsf(m00 * m00 + m10 * m10 - 1.f) < 2e-4f)) return 0;
    *ang = atan2f(m10, m00); return 1;
}
static void first_pass(void) {
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) { LOG("[c3cam] [RED] /proc/self/maps not readable"); return; }
    static float buf[1 << 18]; char line[512]; uint64_t bytes = 0; int64_t t0 = mono(); size_t over = 0;
    g_c = calloc(CAP, sizeof *g_c); if (!g_c) { fclose(f); LOG("[c3cam] [RED] no memory for the candidates"); return; }
    while (fgets(line, sizeof line, f)) {
        unsigned long long lo, hi, off, ino; char perm[8], dev[16], path[256] = "";
        if (sscanf(line, "%llx-%llx %7s %llx %15s %llu %255[^\n]", &lo, &hi, perm, &off, dev, &ino, path) < 6) continue;
        if (strcmp(perm, "rw-p") || ino) continue;
        char *p = path; while (*p == ' ') p++;
        if (*p && strncmp(p, "[anon:", 6) && strcmp(p, "[heap]")) continue;   // anonymous only: no file, no GPU mapping, no stack
        for (uint64_t a = lo; a < hi; ) {
            size_t n = hi - a < sizeof buf ? (size_t)(hi - a) : sizeof buf;
            struct iovec l = {buf, n}, r = {(void *)(uintptr_t)a, n}; ssize_t got = process_vm_readv(getpid(), &l, 1, &r, 1, 0);
            if (got <= 0) { a += 4096; continue; }
            size_t nf = (size_t)got / 4; bytes += (uint64_t)got;
            for (size_t i = 0; i + 12 <= nf; i++) {
                if (fabsf(buf[i + 0]) >= 1e-5f) { /* not a quaternion's x; maybe a matrix's m00 */ }
                float ang;
                for (int kind = 0; kind < 2; kind++) {
                    if (kind == 0 && !(fabsf(buf[i]) < 1e-5f && fabsf(buf[i + 1]) < 1e-5f)) continue;
                    if (kind == 1 && !(fabsf(buf[i + 2]) < 1e-5f && fabsf(buf[i + 10] - 1.f) < 1e-4f)) continue;
                    if (!yaw_of(buf + i, kind, &ang)) continue;
                    if (g_n < CAP) g_c[g_n++] = (cand_t){a + i * 4, ang, 0, 1e9f, -1e9f, 0, 0, 0, (uint8_t)kind}; else over++;
                }
            }
            a += (uint64_t)got - 44 > 0 && got > 48 ? (uint64_t)got - 44 : (uint64_t)got;   // overlap: a matrix that crosses the chunk's end
        }
    }
    fclose(f);
    buzz(1); LOG("[c3cam] first pass: %zu places that look like a turn about the vertical (%zu more not kept) in %.0f MB, %.1f s", g_n, over, bytes / 1048576.0, (mono() - t0) / 1e9);
    LOG("[c3cam] NOW: keep the phone still and turn LEFT and RIGHT with your finger, slowly, for about 40 s, stopping a moment between turns, until the log says done");
}
static void narrow(double df, int active) {
    static uint64_t addr[BATCH * 16]; static uint8_t data[BATCH * 16 * MSZ], ok[BATCH * 16];
    size_t w = 0;
    for (size_t i = 0; i < g_n; i += BATCH * 16) {
        size_t k = g_n - i < BATCH * 16 ? g_n - i : BATCH * 16;
        for (size_t j = 0; j < k; j++) addr[j] = g_c[i + j].a;
        peekv(addr, MSZ, k, data, ok);
        for (size_t j = 0; j < k; j++) {
            cand_t c = g_c[i + j]; float ang;
            if (!ok[j] || !yaw_of((const float *)(data + j * MSZ), c.kind, &ang)) continue;   // gone, or no longer a pure turn: dropped
            if (active) {
                float da = ang - c.ang; if (da > (float)M_PI) da -= 2.f * (float)M_PI; else if (da < -(float)M_PI) da += 2.f * (float)M_PI;
                c.act++;
                if (fabsf(da) < 1e-5f) c.miss++;
                else { float r = da / (float)(df * 2 * M_PI); c.hit += (da > 0) == (df > 0) ? 1 : -1; c.rs += r; if (r < c.rmin) c.rmin = r; if (r > c.rmax) c.rmax = r; }
                // (c3cam2) patient: dropped only when it mostly kept still while the finger turned, or turned both ways about as often
                if ((c.miss >= 4 && c.miss * 2 > c.act) || (c.act >= 6 && abs(c.hit) * 10 < (c.act - c.miss) * 7)) continue;
            }
            c.ang = ang; g_c[w++] = c;
        }
    }
    g_n = w;
}
static int score(const cand_t *c) { return abs(c->hit) * 4 - c->miss * 3; }
static int by_score(const void *x, const void *y) { return score((const cand_t *)y) - score((const cand_t *)x); }
static void report(int final) {
    if (final) qsort(g_c, g_n, sizeof *g_c, by_score);
    LOG("[c3cam] %s: %zu places left", final ? "RESULT" : "so far", g_n);
    FILE *f = final ? fopen("/proc/self/maps", "r") : NULL; char line[512];
    for (size_t i = 0; i < g_n && i < 24; i++) {
        cand_t *c = &g_c[i]; char where[160] = "";
        if (f) { rewind(f); while (fgets(line, sizeof line, f)) { unsigned long long lo, hi; if (sscanf(line, "%llx-%llx", &lo, &hi) == 2 && c->a >= lo && c->a < hi) {
            line[strcspn(line, "\n")] = 0; snprintf(where, sizeof where, " in %.150s", line); break; } } }
        int n = c->act - c->miss;
        LOG("[c3cam]   #%zu %#llx %s angle %.1f deg, agreed %d of %d turns (still %d), its turn / the finger's %.3f (%.3f..%.3f)%s", i, (unsigned long long)c->a, c->kind ? "matrix" : "quaternion",
            c->ang * 57.29578f, abs(c->hit), c->act, c->miss, n > 0 ? c->rs / n : 0.f, n > 0 ? c->rmin : 0.f, n > 0 ? c->rmax : 0.f, where);
    }
    if (f) fclose(f);
}
// (c3cam4) step 2: which of the places that turn with the finger is the one the others copy. Each one in turn is turned by +10 degrees (written with
// process_vm_writev), then the others are read 0.25 s later: the one that the others follow, and that keeps the new value, is the game's own. It is then put back.
// Only while the finger is still (a finger turn in that time spoils the reading: it is done again).
static int peek1(uint64_t a, float *f, int n) { struct iovec l = {f, (size_t)n * 4}, r = {(void *)(uintptr_t)a, (size_t)n * 4}; return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == n * 4; }
static int poke1(uint64_t a, const float *f, int n) { struct iovec l = {(void *)f, (size_t)n * 4}, r = {(void *)(uintptr_t)a, (size_t)n * 4}; return process_vm_writev(getpid(), &l, 1, &r, 1, 0) == n * 4; }
static int ang_now(const cand_t *c, float *ang) { float f[12]; return peek1(c->a, f, 12) && yaw_of(f, c->kind, ang); }
static int turn_by(const cand_t *c, float d) {   // turn the place by d radians about the vertical
    float f[12]; if (!peek1(c->a, f, 12)) return 0; float ang; if (!yaw_of(f, c->kind, &ang)) return 0;
    float cs = cosf(d), sn = sinf(d);
    if (c->kind == 0) { float ch = cosf(d / 2), sh = sinf(d / 2), z = f[2], w = f[3]; f[2] = z * ch + w * sh; f[3] = w * ch - z * sh; return poke1(c->a + 8, f + 2, 2); }
    float m00 = f[0], m01 = f[1], m10 = f[4], m11 = f[5];
    f[0] = cs * m00 - sn * m10; f[1] = cs * m01 - sn * m11; f[4] = sn * m00 + cs * m10; f[5] = sn * m01 + cs * m11;
    return poke1(c->a, f, 2) && poke1(c->a + 16, f + 4, 2);
}
static float wrapd(float a) { while (a > (float)M_PI) a -= 2.f * (float)M_PI; while (a < -(float)M_PI) a += 2.f * (float)M_PI; return a; }
static void poke_test(void) {
    size_t n = 0; float ref = g_c[0].ang;
    for (size_t i = 0; i < g_n && n < 24; i++) if (fabsf(wrapd(g_c[i].ang - ref)) < 0.01f) g_c[n++] = g_c[i];   // the group with the best one's angle
    LOG("[c3cam] STEP 2: %zu places with the same angle. Keep your finger OFF the screen and the phone still: the view may jump by 10 degrees a few times", n);
    sleep(3);
    const float D = 10.f * (float)M_PI / 180.f;
    for (size_t i = 0; i < n; i++) {
        for (int tries = 0; tries < 6; tries++) {
            double f0 = dm_tl_yaw_total ? dm_tl_yaw_total() : 0;
            float before[24], after[24]; int okb[24] = {0}, oka[24] = {0};
            for (size_t j = 0; j < n; j++) okb[j] = ang_now(&g_c[j], &before[j]);
            if (!okb[i] || !turn_by(&g_c[i], D)) { LOG("[c3cam]   #%zu %#llx: gone, skipped", i, (unsigned long long)g_c[i].a); break; }
            usleep(250000);
            for (size_t j = 0; j < n; j++) oka[j] = ang_now(&g_c[j], &after[j]);
            double f1 = dm_tl_yaw_total ? dm_tl_yaw_total() : 0;
            if (fabs(f1 - f0) > 0.001) { turn_by(&g_c[i], -D); LOG("[c3cam]   #%zu: the finger moved, again", i); sleep(1); continue; }
            int follow = 0, kept = oka[i] && fabsf(wrapd(after[i] - before[i] - D)) < 0.02f;
            for (size_t j = 0; j < n; j++) if (j != i && okb[j] && oka[j] && fabsf(wrapd(after[j] - before[j] - D)) < 0.05f) follow++;
            LOG("[c3cam]   #%zu %#llx %s: turned +10 deg -> %s, %d of %zu others followed%s", i, (unsigned long long)g_c[i].a, g_c[i].kind ? "matrix" : "quaternion",
                kept ? "kept" : "put back by the game", follow, n - 1, follow * 2 >= (int)n - 1 && kept ? "   <== THE GAME'S OWN" : "");
            if (kept) turn_by(&g_c[i], -D);   // back as it was
            sleep(1);
            break;
        }
    }
    LOG("[c3cam] STEP 2 done");
}
static void *cam_main(void *arg) {
    (void)arg; setpriority(PRIO_PROCESS, 0, 10);
    LOG("[c3cam] camera search on (DM_C3_CAMSCAN=1, diagnostic): it starts 8 s after you are in play");
    int64_t inplay = 0;
    while (1) {   // wait for 8 s of play
        usleep(500000);
        int on = dm_c3_ctx_mask && dm_c3_ctx_mask() == ~0u;
        if (!on) { inplay = 0; continue; }
        if (!inplay) inplay = mono(); else if (mono() - inplay > 8000000000LL) break;
    }
    first_pass(); if (!g_n) return NULL;
    double fp = dm_tl_yaw_total ? dm_tl_yaw_total() : 0; int turns = 0;
    for (int it = 0; it < 1500 && g_n; it++) {   // at most 10 minutes
        usleep(400000);
        double fn = dm_tl_yaw_total ? dm_tl_yaw_total() : 0, df = fn - fp; fp = fn;
        int active = fabs(df) > 0.004;   // the finger turned more than 1.4 degrees in 0.4 s
        if (!(dm_c3_ctx_mask && dm_c3_ctx_mask() == ~0u)) active = 0;   // a menu or a film: not counted
        narrow(df, active);
        if (active) { turns++; if (turns % 5 == 0) { LOG("[c3cam] %d finger turns, %zu places left", turns, g_n); if (g_n <= 40) report(1); } }   // (c3cam3) the ranked list every 5 turns once few are left
        if (turns >= 20) break;   // (c3cam5) enough: the phone buzzes twice
    }
    report(1);
    buzz(2);
    if (g_n && turns >= 20) poke_test();
    buzz(3);
    LOG("[c3cam] done (%d finger turns counted). Exit the game and send the log", turns);
    return NULL;
}
void dm_c3_cam_tick(void) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_CAMSCAN"); en = e && atoi(e) > 0; }
    if (!en) return;
    int z = 0; if (!atomic_compare_exchange_strong(&g_state, &z, 1)) return;
    pthread_t t; if (!pthread_create(&t, NULL, cam_main, NULL)) pthread_detach(t);
}
#else
void dm_c3_cam_tick(void) {}
#endif
