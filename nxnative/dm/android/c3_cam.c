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
enum { CAP = 1 << 21, BATCH = 256, QSZ = 16, MSZ = 48 };
typedef struct { uint64_t a; float ang, rs, rmin, rmax; int16_t hit, miss, act; uint8_t kind; } cand_t;   // (c3cam10) kinds 2..5: a view with its pitch (quaternion, 3x4 and 3x3 matrix) and the angles (pitch, roll 0, yaw)
static const char *const KIND[6] = {"quaternion", "matrix", "quaternion+pitch", "matrix34+pitch", "matrix33+pitch", "angles"};   // (c3cam2) rmin / rmax: the spread of its turn / the finger's   // kind 0 quaternion, 1 matrix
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
static int yaw_gen(const float *f, int kind, int first, float *ang) {   // (c3cam10) a view that may look up or down: no roll, its yaw about the vertical (z up, y forward)
    if (kind == 2) {
        float x = f[0], y = f[1], z = f[2], w = f[3];
        if (!(fabsf(x * x + y * y + z * z + w * w - 1.f) < 2e-4f)) return 0;
        float fx = 2.f * (x * y - w * z), fy = 1.f - 2.f * (x * x + z * z), fz = 2.f * (y * z + w * x), rz = 2.f * (x * z - w * y);
        if (!(fabsf(rz) < 0.02f && fabsf(fz) < 0.995f && fx * fx + fy * fy > 0.01f) || (first && fabsf(fz) < 1e-4f)) return 0;
        *ang = atan2f(-fx, fy); return 1;
    }
    if (kind == 3 || kind == 4) {
        int st = kind == 3 ? 4 : 3;   // a row's length: 3x4 (the translation in the 4th) or 3x3
        float m00 = f[0], m01 = f[1], m02 = f[2], m10 = f[st], m11 = f[st + 1], m12 = f[st + 2], m20 = f[2 * st], m21 = f[2 * st + 1], m22 = f[2 * st + 2];
        float n0 = m00 * m00 + m10 * m10 + m20 * m20, n1 = m01 * m01 + m11 * m11 + m21 * m21, n2 = m02 * m02 + m12 * m12 + m22 * m22;
        float d01 = m00 * m01 + m10 * m11 + m20 * m21, d02 = m00 * m02 + m10 * m12 + m20 * m22;
        if (!(fabsf(n0 - 1.f) < 2e-4f && fabsf(n1 - 1.f) < 2e-4f && fabsf(n2 - 1.f) < 2e-4f && fabsf(d01) < 1e-3f && fabsf(d02) < 1e-3f)) return 0;
        if (!(fabsf(m20) < 0.02f && fabsf(m21) < 0.995f && m01 * m01 + m11 * m11 > 0.01f) || (first && fabsf(m21) < 1e-4f)) return 0;
        *ang = atan2f(-m01, m11); return 1;
    }
    if (kind == 5) {   // CryEngine's Ang3: x pitch, y roll (exactly 0), z yaw, radians
        float x = f[0], y = f[1], z = f[2];
        if (!(y == 0.f && fabsf(x) <= 1.58f && fabsf(z) <= 6.3f)) return 0;
        if (first && !(fabsf(x) >= 1e-4f && fabsf(z) >= 0.01f)) return 0;
        *ang = z; return 1;
    }
    return 0;
}
static int yaw_of1(const float *f, int kind, int first, float *ang) {
    if (kind >= 2) return yaw_gen(f, kind, first, ang);
    if (kind == 0) {
        float x = f[0], y = f[1], z = f[2], w = f[3];
        if (!(fabsf(x) < 1e-5f && fabsf(y) < 1e-5f && (!first || fabsf(z) > 0.02f) && fabsf(z * z + w * w - 1.f) < 2e-4f)) return 0;
        *ang = 2.f * atan2f(z, w); return 1;
    }
    float m00 = f[0], m02 = f[2], m10 = f[4], m11 = f[5], m12 = f[6], m20 = f[8], m21 = f[9], m22 = f[10];
    if (!(fabsf(m02) < 1e-5f && fabsf(m12) < 1e-5f && fabsf(m20) < 1e-5f && fabsf(m21) < 1e-5f && fabsf(m22 - 1.f) < 1e-4f && fabsf(m00 - m11) < 1e-4f &&
          (!first || fabsf(m10) > 0.02f) && fabsf(m00 * m00 + m10 * m10 - 1.f) < 2e-4f)) return 0;
    *ang = atan2f(m10, m00); return 1;
}
static int yaw_of(const float *f, int kind, float *ang) { return yaw_of1(f, kind, 0, ang); }
static void first_pass(void) {
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) { LOG("[c3cam] [RED] /proc/self/maps not readable"); return; }
    static float buf[1 << 18]; char line[512]; uint64_t bytes = 0; int64_t t0 = mono(); size_t over = 0, nk[6] = {0};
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
                for (int kind = 0; kind < 6; kind++) {
                    if (kind == 0 && !(fabsf(buf[i]) < 1e-5f && fabsf(buf[i + 1]) < 1e-5f)) continue;
                    if (kind == 1 && !(fabsf(buf[i + 2]) < 1e-5f && fabsf(buf[i + 10] - 1.f) < 1e-4f)) continue;
                    if (kind == 2 && !(fabsf(buf[i]) < 1.f && fabsf(buf[i + 3]) <= 1.f && (fabsf(buf[i]) >= 1e-5f || fabsf(buf[i + 1]) >= 1e-5f))) continue;
                    if (kind == 3 && !(fabsf(buf[i + 8]) < 0.02f && fabsf(buf[i + 9]) >= 1e-4f && fabsf(buf[i + 9]) < 0.995f)) continue;
                    if (kind == 4 && !(fabsf(buf[i + 6]) < 0.02f && fabsf(buf[i + 7]) >= 1e-4f && fabsf(buf[i + 7]) < 0.995f)) continue;
                    if (kind == 5 && buf[i + 1] != 0.f) continue;
                    if (!yaw_of1(buf + i, kind, 1, &ang)) continue;
                    nk[kind]++;
                    if (kind == 5 && nk[5] > CAP / 2) { over++; continue; }   // (c3cam10) the angles may be many: at most half the room, the rest stays for the views
                    if (g_n < CAP) g_c[g_n++] = (cand_t){a + i * 4, ang, 0, 1e9f, -1e9f, 0, 0, 0, (uint8_t)kind}; else over++;
                }
            }
            a += (uint64_t)got - 44 > 0 && got > 48 ? (uint64_t)got - 44 : (uint64_t)got;   // overlap: a matrix that crosses the chunk's end
        }
    }
    fclose(f);
    buzz(1); LOG("[c3cam] first pass (c3cam10): %zu places that look like a view (%zu more not kept) in %.0f MB, %.1f s", g_n, over, bytes / 1048576.0, (mono() - t0) / 1e9);
    LOG("[c3cam]   by kind: quaternion %zu, matrix %zu, quaternion+pitch %zu, matrix34+pitch %zu, matrix33+pitch %zu, angles %zu", nk[0], nk[1], nk[2], nk[3], nk[4], nk[5]);
    LOG("[c3cam] NOW: phone on the table, still; turn LEFT and RIGHT with your finger, slowly, stopping a moment between turns, until the phone buzzes twice");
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
                if (fabsf(da) < 1e-5f) { c.miss++; if (c.kind >= 2 && c.act <= 3) continue; }   // (c3cam10) the new kinds are many: one that kept still in the first turns goes at once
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
        LOG("[c3cam]   #%zu %#llx %s angle %.1f deg, agreed %d of %d turns (still %d), its turn / the finger's %.3f (%.3f..%.3f)%s", i, (unsigned long long)c->a, KIND[c->kind],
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
    if (c->kind == 2) { float ch = cosf(d / 2), sh = sinf(d / 2), x = f[0], y = f[1], z = f[2], w = f[3];   // (c3cam10) a turn about the world's vertical, on the left
        f[0] = ch * x - sh * y; f[1] = ch * y + sh * x; f[2] = ch * z + sh * w; f[3] = ch * w - sh * z; return poke1(c->a, f, 4); }
    if (c->kind == 3 || c->kind == 4) { int st = c->kind == 3 ? 4 : 3; float r0[3], r1[3];
        for (int k = 0; k < 3; k++) { r0[k] = cs * f[k] - sn * f[st + k]; r1[k] = sn * f[k] + cs * f[st + k]; }
        for (int k = 0; k < 3; k++) { f[k] = r0[k]; f[st + k] = r1[k]; }
        return poke1(c->a, f, 3) && poke1(c->a + 4 * st, f + st, 3); }
    if (c->kind == 5) { f[2] += d; return poke1(c->a + 8, f + 2, 1); }
    if (c->kind == 0) { float ch = cosf(d / 2), sh = sinf(d / 2), z = f[2], w = f[3]; f[2] = z * ch + w * sh; f[3] = w * ch - z * sh; return poke1(c->a + 8, f + 2, 2); }
    float m00 = f[0], m01 = f[1], m10 = f[4], m11 = f[5];
    f[0] = cs * m00 - sn * m10; f[1] = cs * m01 - sn * m11; f[4] = sn * m00 + cs * m10; f[5] = sn * m01 + cs * m11;
    return poke1(c->a, f, 2) && poke1(c->a + 16, f + 4, 2);
}
static float wrapd(float a) { while (a > (float)M_PI) a -= 2.f * (float)M_PI; while (a < -(float)M_PI) a += 2.f * (float)M_PI; return a; }
static int kprio(int k) { static const int pr[6] = {2, 4, 1, 5, 3, 0}; return pr[k]; }   // (c3cam11) step 2's order: angles, a quaternion with its pitch, a flat quaternion first; the 3x4 matrices (the camera's copies in the log 003609) last
static int by_step2(const void *x, const void *y) { const cand_t *a = x, *b = y; int d = kprio(a->kind) - kprio(b->kind); return d ? d : score(b) - score(a); }
static void poke_test(void) {
    enum { NT = 48 };
    size_t n = g_n < NT ? g_n : NT;   // (c3cam6) all that are left (c3cam11: up to 48, the likely sources first)
    qsort(g_c, n, sizeof *g_c, by_step2);
    LOG("[c3cam] STEP 2: %zu places. Keep your finger OFF the screen and the phone still: the view may jump by 10 degrees a few times", n);
    sleep(3);
    const float D = 10.f * (float)M_PI / 180.f;
    for (size_t i = 0; i < n; i++) {
        for (int tries = 0; tries < 6; tries++) {
            double f0 = dm_tl_yaw_total ? dm_tl_yaw_total() : 0;
            float before[NT], after[NT]; int okb[NT] = {0}, oka[NT] = {0};
            for (size_t j = 0; j < n; j++) okb[j] = ang_now(&g_c[j], &before[j]);
            if (!okb[i] || !turn_by(&g_c[i], D)) { LOG("[c3cam]   #%zu %#llx: gone, skipped", i, (unsigned long long)g_c[i].a); break; }
            usleep(500000);   // (c3cam11) half a second: a smoothed camera has time to follow
            for (size_t j = 0; j < n; j++) oka[j] = ang_now(&g_c[j], &after[j]);
            double f1 = dm_tl_yaw_total ? dm_tl_yaw_total() : 0;
            if (fabs(f1 - f0) > 0.001) { turn_by(&g_c[i], -D); LOG("[c3cam]   #%zu: the finger moved, again", i); sleep(1); continue; }
            float mine = oka[i] ? wrapd(after[i] - before[i]) : 0.f; int kept = oka[i] && fabsf(mine - D) < 0.02f;
            int moved = 0, follow = 0; float sum = 0;   // (c3cam11) the others: moved at all (more than 1 degree), followed (half of the turn or more, the same way)
            for (size_t j = 0; j < n; j++) if (j != i && okb[j] && oka[j]) { float dj = wrapd(after[j] - before[j]); if (fabsf(dj) > 0.017f) { moved++; sum += dj; } if (dj > 0.5f * D && dj < 1.5f * D) follow++; }
            LOG("[c3cam]   #%zu %#llx %s: turned +10 deg -> %s (now %+.1f deg), %d of %zu others moved (mean %+.1f deg), %d followed%s", i, (unsigned long long)g_c[i].a, KIND[g_c[i].kind],
                kept ? "kept" : "put back by the game", mine * 57.29578f, moved, n - 1, moved ? sum / moved * 57.29578f : 0.f, follow, kept && follow >= 3 ? "   <== THE GAME'S OWN" : "");
            if (oka[i] && fabsf(mine) > 0.017f) turn_by(&g_c[i], -mine);   // back as it was
            usleep(300000);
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
// (c3dlook1) Direct look (the Crysis tab's "Direct look (beta)"): the finger turns the game's own view angles instead of emulating the gyroscope. The search above
// found them (log 004411): CryEngine's Ang3 (pitch, roll exactly 0, yaw; radians), with the view's quaternion 12 bytes after it, which the game makes from them
// each frame, and a write to them is kept (the game's copies are put back). Their place changes at every start, so it is found again: the anonymous memory
// (the game's heap first) is scanned for angles followed by a quaternion with the same yaw, and the one that keeps a 0.1 degree write is the game's own. Then a
// few finger moves, still through the gyroscope, teach how much the view turns for the finger's turn (yaw and pitch, sign and size); from then on the finger's
// turn is written into the angles at once. Lost (a new level): found again, the ratios kept. Off, or not ready yet: the gyroscope as before.
static _Atomic uint64_t g_dl_a; static _Atomic int g_dl_ready, g_dl_on, g_dl_started;
static pthread_mutex_t g_dl_mu = PTHREAD_MUTEX_INITIALIZER; static double g_dl_f[2];   // the finger's turn since the last sample (rev): [0] up / down, [1] left / right
static double g_dl_r[2]; static int g_dl_learnt;
static double g_dl_w[2];   // (c3dlook7) what the finger wrote since the last check (rad): [0] pitch, [1] yaw   // learnt: the view's turn (rad) per finger rev, [0] pitch, [1] yaw (kept across levels)
int dm_menu_state(void) __attribute__((weak));   // front_android.c: -1 while the overlay's menu is shut
static int dl_play(void) { return dm_c3_ctx_mask && dm_c3_ctx_mask() == ~0u && !(dm_menu_state && dm_menu_state() >= 0); }   // (c3dlook14) not while the menu or the layout editor is open (the editor shows the game's pad: it looked like play, log 100820)
static int dl_sig(const float *f) {   // the view's shape: angles (pitch, 0, yaw) and, after them, a quaternion with the same yaw
    if (!(f[1] == 0.f && fabsf(f[0]) <= 1.58f && fabsf(f[2]) <= 6.3f)) return 0;
    float qy; return yaw_gen(f + 3, 2, 0, &qy) && fabsf(wrapd(qy - f[2])) < 0.05f;
}
// (c3dlook9) the crash of the log 013948: a search writes a small turn into every place with the view's shape and takes it off again 80 ms later. One of them had been freed
// meanwhile and held an object's pointer; its low half, read as a float, is as good as 0, so with a yaw near -0.035 it looked like the turn kept, and "putting it back" wrote
// -0.035 (0xbd0f5c2a) over the pointer. Now a place is written only if, read again just before, it is still what was read, and put back only if it holds the very
// value that was written, or still has the whole shape (the game's own, that moved a little).
// A pointer's high half (0x00000077) read as a float is a number no view ever has (a denormal): such a place is never written.
static int dl_noptr(const float *f) { for (int i = 2; i < 7; i++) { uint32_t b; memcpy(&b, f + i, 4); if (!(b & 0x7f800000u) && (b & 0x007fffffu)) return 0; } return 1; }
static int dl_put(uint64_t a, const float *f, float y) { float g[7]; return peek1(a, g, 7) && !memcmp(g, f, 12) && dl_noptr(g) && dl_sig(g) && poke1(a + 8, &y, 1); }
static int dl_back(uint64_t a, const float *f, float y, float e) {
    float g[7]; if (!peek1(a, g, 7)) return 0;
    if (!dl_noptr(g)) return 0;
    if (!memcmp(&g[2], &y, 4) && !memcmp(g, f, 8)) return poke1(a + 8, &f[2], 1);
    if (!dl_sig(g)) return 0;
    float b = wrapd(g[2] - e); return poke1(a + 8, &b, 1);
}
static int dl_live(const float *f) {   // in use: the angles with a unit quaternion after them (its yaw is one frame late and the view may lean: only its length is looked at)
    float n = f[3] * f[3] + f[4] * f[4] + f[5] * f[5] + f[6] * f[6]; return f[1] == 0.f && fabsf(f[0]) <= 1.58f && fabsf(f[2]) <= 6.3f && fabsf(n - 1.f) < 0.02f && dl_noptr(f);
}
static int dl_kept(uint64_t a) {   // (c3dlook2) a 2 degree turn written, with the finger still: the game's own keeps it (then put back), a copy is made again from it.
    const float E = 0.035f;                // 1 kept, 0 a copy, -1 the view moved meanwhile (tried again later)
    float f[7], g[7]; if (!peek1(a, f, 7) || !dl_sig(f)) return 0;
    float y = wrapd(f[2] + E); if (!dl_put(a, f, y)) return -1;
    usleep(120000);
    if (!peek1(a, g, 7)) return 0;
    float d = wrapd(g[2] - f[2]);
    if (fabsf(d - E) < E / 3) return dl_back(a, f, y, E);
    return fabsf(d) < E / 3 ? 0 : -1;
}
// (c3dlook2) the log 005731: the shape alone also matched still memory (angles 0 and a quaternion with no turn, at 0x2011e74, outside the game), which
// kept the test write because nothing writes it. Now every place with the shape and a yaw (up to 2048 a region, 8192 in all) is watched while the finger
// turns, through the gyroscope; one that turns with the finger, the same way, 5 times is tried with the write: a copy is put back, the game's own keeps it.
enum { DLN = 8192, DLR = 2048 };
typedef struct { uint64_t a; float prev[3]; float ys[9], ps[9]; int8_t ny, np, miss, sgn; } dlc_t;
static dlc_t *g_dlc; static int g_dln;
// (c3dlook10) in every log so far (more than 30 starts and levels) the game's own angles sit 0x18 bytes after a multiple of 0x100: only such places are looked at, about
// 15 instead of 1000. Few enough to be tried also while the view moves, and far fewer places written to. DM_C3_DLOOK_ALL=1: every place, as before.
static uint64_t g_dl_last;   // where they were the last time: looked at first, with the memory around it, after a death or a new level
static int dl_search(uint64_t wlo, uint64_t whi) {   // the window [wlo, whi) of the memory
    static int all = -1; if (all < 0) { const char *e = getenv("DM_C3_DLOOK_ALL"); all = e && atoi(e) > 0; }
    FILE *m = fopen("/proc/self/maps", "r"); if (!m) return 0;
    if (!g_dlc && !(g_dlc = calloc(DLN, sizeof *g_dlc))) { fclose(m); return 0; }
    static float buf[1 << 16]; char line[512]; uint64_t bytes = 0; int64_t t0 = mono(); int full = 0; unsigned rest = 0; g_dln = 0;
    for (int pass = 0; pass < 2; pass++) {
        rewind(m);
        while (fgets(line, sizeof line, m) && g_dln < DLN) {
            unsigned long long lo, hi, off, ino; char perm[8], dev[16], path[256] = "";
            if (sscanf(line, "%llx-%llx %7s %llx %15s %llu %255[^\n]", &lo, &hi, perm, &off, dev, &ino, path) < 6) continue;
            if (strcmp(perm, "rw-p") || ino) continue;
            char *p = path; while (*p == ' ') p++;
            if (*p && strncmp(p, "[anon:", 6) && strcmp(p, "[heap]")) continue;
            if (lo < wlo) lo = wlo;
            if (hi > whi) hi = whi;
            if (lo >= hi) continue;
            if ((hi - lo >= (256ull << 20)) != (pass == 0)) continue;   // pass 0: the big regions (the game's heap), pass 1: the rest
            int nr = 0;
            for (uint64_t a = lo; a < hi && nr < DLR && g_dln < DLN; ) {
                size_t n = hi - a < sizeof buf ? (size_t)(hi - a) : sizeof buf;
                struct iovec l = {buf, n}, r = {(void *)(uintptr_t)a, n}; ssize_t got = process_vm_readv(getpid(), &l, 1, &r, 1, 0);
                if (got <= 0) { a += 4096; continue; }
                size_t nfl = (size_t)got / 4; bytes += (uint64_t)got;
                // (c3dlook11) reading 3 GB at full speed made the game stutter (log 013948: 18 long frames in the 4 s of a search, 4 in the 4 s before): the whole search rests 1 ms every 4 MB (it reads 3 GB in 0.6 to 1.1 s now that it looks at fewer places, log 015717); the one near the last place does not
                if (!wlo && !(++rest & 15)) usleep(1000);
                for (size_t i = all ? 0 : ((0x18 - a) & 0xff) / 4, st = all ? 1 : 64; i + 7 <= nfl && nr < DLR && g_dln < DLN; i += st)
                    if (buf[i + 1] == 0.f && fabsf(buf[i + 2]) >= 0.01f && dl_sig(buf + i)) {   // a yaw: not the still memory of the log 005731 (angles 0)
                        dlc_t *c = &g_dlc[g_dln++]; memset(c, 0, sizeof *c); c->a = a + i * 4; memcpy(c->prev, buf + i, 12); nr++; }
                a += got > 64 ? (uint64_t)got - 24 : (uint64_t)got;   // overlap: a shape that crosses the chunk's end
            }
            if (nr >= DLR) full++;
        }
    }
    fclose(m);
    LOG("[c3dlook] search%s: %d places with the view's shape (%d regions full), %.0f MB in %.1f s", wlo ? " near the last place" : "", g_dln, full, bytes / 1048576.0, (mono() - t0) / 1e9);
    return g_dln;
}
// (c3dlook10) which of the places is the game's own, also while the view moves (before, it had to be still: after a death the finger never let it, log 013948). A 1 degree
// turn is written into the yaw and taken off again, three to five times; the turn between the two readings is twice that where it is kept, whatever the finger adds in the meantime
// (its share is about the same both times and goes away in the difference). The game's own keeps it AND its quaternion, made from it every frame, follows; a copy is
// put back; still memory keeps it but its quaternion stays.
static double fmed(const float *v, int n);
static double dl_finger(void) { pthread_mutex_lock(&g_dl_mu); double f = fabs(g_dl_f[1]); g_dl_f[0] = g_dl_f[1] = 0; pthread_mutex_unlock(&g_dl_mu); return f; }   // the finger's turn since the last call
static int dl_prove(const uint64_t *a, int n, uint8_t *pass, float *best) {
    enum { MX = 256, REP = 5 }; const float E = 0.0175f;
    static float sa[MX][REP], sq[MX][REP]; static uint8_t good[MX]; int np = 0;   // (c3dlook12) the middle of up to five: a quick finger spoils one or two of them (log 015717: "followed 397%")
    if (n > MX) n = MX;
    for (int j = 0; j < n; j++) { good[j] = 0; pass[j] = 0; }
    int64_t end = mono() + 5000000000LL; int rest = 0;   // rest: the last pair was clean, the next follows at once
    for (int rep = 0; rep < REP; rep++) {
        // (c3dlook13) only while the finger rests (a tenth of a second or more): its own turn between the readings, up to 3 degrees, made a copy pass and the real one fail
        for (int q = rest ? 2 : 0; q < 2; ) { (void)dl_finger(); usleep(60000); if (dl_finger() < 0.0006) q++; else q = 0; if (mono() > end || !dl_play()) { *best = -1; return 0; } }
        static float f0[MX][7], f1[MX][7], f2[MX][7]; static uint8_t st[MX]; static float y[MX];
        for (int j = 0; j < n; j++) { st[j] = peek1(a[j], f0[j], 7) && dl_live(f0[j]); if (st[j]) { y[j] = wrapd(f0[j][2] + E); st[j] = dl_put(a[j], f0[j], y[j]); } }
        usleep(70000);
        for (int j = 0; j < n; j++) if (st[j]) { int ok = peek1(a[j], f1[j], 7) && dl_live(f1[j]);
            // taken off where it is still there: the exact value, or (the view moved on) the same turn back, if the place still has the view's shape
            float d = ok ? wrapd(f1[j][2] - f0[j][2]) : 0; int same = ok && !memcmp(&f1[j][2], &y[j], 4);
            float yb = same ? f0[j][2] : wrapd(f1[j][2] - E);
            if (!ok || (!same && !(fabsf(d - E) < fabsf(d)))) st[j] = 0;   // gone, or put back (nearer to where it was): nothing to take off
            else st[j] = same ? dl_back(a[j], f0[j], y[j], E) : dl_put(a[j], f1[j], yb); }
        usleep(70000);
        if (dl_finger() > 0.0012) { rep--; rest = 0; continue; }   // it moved meanwhile: not counted
        rest = 1;
        for (int j = 0; j < n; j++) if (st[j]) { float q0, q1, q2; if (!peek1(a[j], f2[j], 7) || !dl_live(f2[j])) continue;
            if (!yaw_gen(f0[j] + 3, 2, 0, &q0) || !yaw_gen(f1[j] + 3, 2, 0, &q1) || !yaw_gen(f2[j] + 3, 2, 0, &q2)) continue;
            sa[j][good[j]] = (wrapd(f1[j][2] - f0[j][2]) - wrapd(f2[j][2] - f1[j][2])) / 2 / E; sq[j][good[j]++] = (wrapd(q1 - q0) - wrapd(q2 - q1)) / 2 / E; }
        if (rep == 2) { int sure = 1;   // three that agree everywhere: enough
            for (int j = 0; j < n && sure; j++) { if (good[j] == 1 || good[j] == 2) sure = 0;
                for (int i = 1; i < good[j]; i++) if (fabsf(sq[j][i] - sq[j][0]) > 0.4f || fabsf(sa[j][i] - sa[j][0]) > 0.4f) sure = 0; }
            if (sure) break; }
    }
    *best = 0;
    for (int j = 0; j < n; j++) if (good[j] >= 2) { float ma = (float)fmed(sa[j], good[j]), mq = (float)fmed(sq[j], good[j]); if (mq > *best) *best = mq;
        if (ma > 0.5f && ma < 1.6f && mq > 0.5f && mq < 1.6f) { pass[j] = 1; np++; } }
    return np;
}
// (c3dlook13) whose angles they are. The user, log 094307: the view stuck while the direct look was on. Every character of the level has the same angles with their quaternion
// (three passed the test above, at 0x76e8a8ee18 and beside it: the first mission's companions), so the write alone does not tell the player's from theirs. The player's turn
// with the finger, which works through the gyroscope until then: the places are only watched, thirty times a second, and one whose yaw goes with the finger's turn over the last
// seconds, both to the left and to the right (a straight line through the two, up to 0.15 s late, R2 0.97 or more: a character that turns by itself does not do that),
// is tried with the write, alone. Nothing is written to the others any more.
static int dl_watch(double maxturn) {   // the index of the player's among g_dlc, -1 none; maxturn: given up after this much finger (rev)
    enum { MX = 256, NS = 90, LG = 6 };   // 3 s
    static float (*Y)[NS]; if (!Y && !(Y = calloc(MX, sizeof *Y))) return -1;
    static double F[NS]; static float py[MX]; static uint8_t ok[MX], tried[MX];
    int n = g_dln < MX ? g_dln : MX, ns = 0, tk = 0; double F0 = 0, turn = 0, top = 0, topk = 0; float g[7];
    for (int j = 0; j < n; j++) { ok[j] = peek1(g_dlc[j].a, g, 7) && dl_live(g); py[j] = ok[j] ? g[2] : 0; Y[j][0] = 0; tried[j] = 0; }
    F[0] = 0; ns = 1; pthread_mutex_lock(&g_dl_mu); g_dl_f[0] = g_dl_f[1] = 0; pthread_mutex_unlock(&g_dl_mu);
    for (int it = 0; it < 1800 && turn < maxturn; it++) {   // a minute at most: without the finger there is nothing to tell
        usleep(33000); if (!dl_play() || !atomic_load(&g_dl_on)) return -1;
        pthread_mutex_lock(&g_dl_mu); double f = g_dl_f[1]; g_dl_f[0] = g_dl_f[1] = 0; pthread_mutex_unlock(&g_dl_mu);
        turn += fabs(f); F0 += f;
        if (ns == NS) { memmove(F, F + 1, (NS - 1) * sizeof *F); for (int j = 0; j < n; j++) memmove(Y[j], Y[j] + 1, (NS - 1) * sizeof(float)); ns--; }
        int left = 0;
        for (int j = 0; j < n; j++) { float d = 0; if (ok[j]) { if (peek1(g_dlc[j].a, g, 7) && dl_live(g)) { d = wrapd(g[2] - py[j]); py[j] = g[2]; left++; } else ok[j] = 0; } Y[j][ns] = Y[j][ns - 1] + d; }
        F[ns++] = F0; if (!left) return -1;
        if (++tk % 5 || ns < 30) continue;
        double hi = F[0], lo = F[0], up = 0, dn = 0; for (int i = 1; i < ns; i++) { hi = fmax(hi, F[i]); lo = fmin(lo, F[i]); up = fmax(up, F[i] - lo); dn = fmax(dn, hi - F[i]); }
        if (up < 0.008 || dn < 0.008) continue;   // 3 degrees of the finger each way
        int bi = -1; double br = 0, bk = 0;
        for (int j = 0; j < n; j++) if (ok[j] && !tried[j]) for (int L = 0; L < LG; L++) {
            double sx = 0, sy = 0, xx = 0, yy = 0, xy = 0; int m = ns - L;
            for (int i = L; i < ns; i++) { double x = F[i - L], y = Y[j][i]; sx += x; sy += y; xx += x * x; yy += y * y; xy += x * y; }
            double vx = xx - sx * sx / m, vy = yy - sy * sy / m, c = xy - sx * sy / m; if (vx < 1e-9 || vy < 1e-7) continue;
            double r2 = c * c / (vx * vy), k = c / vx;
            if (g_dl_learnt ? (k / g_dl_r[1] < 0.15 || k / g_dl_r[1] > 3) : (fabs(k) < 0.5 || fabs(k) > 60)) continue;
            if (r2 > br) { br = r2; bi = j; bk = k; } }
        if (br > top) { top = br; topk = bk; }
        if (bi < 0 || br < 0.97) continue;
        uint8_t ps; float best; uint64_t a = g_dlc[bi].a; int k = dl_prove(&a, 1, &ps, &best);
        LOG("[c3dlook] %#llx turns with the finger (R2 %.3f, %.1f rad per rev, %d places watched): %s", (unsigned long long)a, br, bk, left, k ? "the player's" : best < 0 ? "the finger never rests, again" : "a copy, or not sure yet");
        if (k) return bi;
        if (best >= 0 && best <= 0.3f) tried[bi] = 1;   // not followed at all: a copy
        for (int j = 0; j < n; j++) if (ok[j] && peek1(g_dlc[j].a, g, 7)) { py[j] = g[2]; Y[j][0] = 0; }
        F[0] = F0 = 0; ns = 1;
        pthread_mutex_lock(&g_dl_mu); g_dl_f[0] = g_dl_f[1] = 0; pthread_mutex_unlock(&g_dl_mu);
    }
    LOG("[c3dlook] none of %d places turned with the finger (%.2f rev of it; the nearest R2 %.3f, %.1f rad per rev)", n, turn, top, topk); return -1;
}
static int dl_find_any(int tries) {   // around the last place first (0.1 s of reading), then all the memory. The index in g_dlc, -1 none
    int k = -1;
    if (g_dl_last && !(tries & 1)) {
        if (dl_search(g_dl_last > (64ull << 20) ? g_dl_last - (64ull << 20) : 1, g_dl_last + (64ull << 20)) && (k = dl_watch(0.12)) >= 0) return k;
        if (!dl_play()) return -1;
    }
    if (!dl_search(0, ~0ull)) return -1;
    return dl_watch(0.6);
}
static int dcmp(const void *x, const void *y) { double a = *(const double *)x, b = *(const double *)y; return (a > b) - (a < b); }
static double fmed(const float *v, int n) { double t[9]; for (int i = 0; i < n; i++) t[i] = v[i]; qsort(t, (size_t)n, sizeof *t, dcmp); return t[n / 2]; }
static void *dl_main(void *arg) {
    (void)arg; setpriority(PRIO_PROCESS, 0, 10);
    LOG("[c3dlook] direct look (beta): the game's view angles are looked for in play; until then the finger works through the gyroscope");
    int64_t inplay = 0, last = 0, lg = 0; int bad = 0; int chosen = -1; int tries = 0;
    static uint64_t addr[256]; static uint8_t data[256 * 28], ok[256];
    for (;;) {
        usleep(200000);
        int play = dl_play(); int64_t now = mono();
        if (!play) inplay = 0; else if (!inplay) inplay = now;
        pthread_mutex_lock(&g_dl_mu); double fx = g_dl_f[0], fy = g_dl_f[1]; g_dl_f[0] = g_dl_f[1] = 0; pthread_mutex_unlock(&g_dl_mu);
        if (!atomic_load(&g_dl_on)) { atomic_store(&g_dl_ready, 0); continue; }
        uint64_t a = atomic_load(&g_dl_a);
        if (a && atomic_load(&g_dl_ready)) {   // in use: still the view's angles?
            // (c3dlook3) the log 011125: in use, the quaternion after the angles is made from them one frame later, so while the finger moves it lags behind
            // what was just written and the check failed ("gone" after 2 s). The quaternion is compared only with the finger still; the angles' own shape always.
            float f[7]; int still = fabs(fx) < 0.0003 && fabs(fy) < 0.0003; static float pv[7]; static uint64_t pa; static int dead;
            int okv = peek1(a, f, 7) && dl_live(f) && (!still || dl_sig(f));
            {   // (c3dlook7) the user: the horizontal look moves very little. Every 2 s with the finger moving: what it wrote against what the view turned (kept?)
                static float p0[3]; static int64_t tw; static int hv;
                if (!hv || now - tw > 2000000000LL) { pthread_mutex_lock(&g_dl_mu); double wp = g_dl_w[0], wy = g_dl_w[1]; g_dl_w[0] = g_dl_w[1] = 0; pthread_mutex_unlock(&g_dl_mu);
                    static int dg = -1; if (dg < 0) { const char *e = getenv("DM_C3_DLOOK_LOG"); dg = e && atoi(e) > 0; }   // (c3dlook8) the check is done (log 145403: nothing lost): only with DM_C3_DLOOK_LOG=1
                    if (dg && hv && okv && (fabs(wy) > 0.05 || fabs(wp) > 0.05)) LOG("[c3dlook] in 2 s the finger wrote yaw %+.3f rad, pitch %+.3f rad; the view turned yaw %+.3f rad, pitch %+.3f rad", wy, wp, wrapd(f[2] - p0[2]), f[0] - p0[0]);
                    if (okv) { memcpy(p0, f, sizeof p0); hv = 1; } tw = now; }
            }
            // (c3dlook10) after a death the old place can stay as it was, with the view's shape, and the finger wrote into it for up to 7 s with nothing on the screen (log 013948,
            // 744 to 751 s): the angle turned but its quaternion, made by the game every frame, stayed the same to the bit. Twice in a row: looked for again.
            if (okv && pa == a && play && fabsf(wrapd(f[2] - pv[2])) > 0.003f && !memcmp(f + 3, pv + 3, 16)) dead++; else dead = 0;
            if (okv) { memcpy(pv, f, sizeof pv); pa = a; }
            if (dead >= 2) { okv = 0; bad = 3; dead = 0; }
            if (okv) bad = 0; else if (++bad >= 3) {   // three times in a row: not the view any more (a new level)
                LOG("[c3dlook] the view's angles are gone (%#llx): looked for again", (unsigned long long)a); atomic_store(&g_dl_ready, 0); g_dl_last = a; atomic_store(&g_dl_a, 0); g_dln = 0; chosen = -1; bad = 0; last = 0; tries = 0; }
            continue;
        }
        if (!g_dln) {
            if (play && now - inplay > 1000000000LL && now - last > 1000000000LL) {   // (c3dlook7) 1 s in play; (c3dlook12) again 1 s after a miss (dl_find_any)
                int k = dl_find_any(tries); last = mono();
                if (k < 0) { g_dln = 0; tries++; }
                else { tries = 0; dlc_t c = g_dlc[k]; g_dlc[0] = c; g_dln = 1; chosen = 0; g_dl_last = c.a;
                    LOG("[c3dlook] the game's view angles at %#llx%s", (unsigned long long)c.a, g_dl_learnt ? ": direct look on" : ": now move the view left / right and up / down to learn how much it turns");
                    if (g_dl_learnt) { atomic_store(&g_dl_a, c.a); atomic_store(&g_dl_ready, 1); g_dln = 0; chosen = -1; } }
            }
            continue;
        }
        if (!play) continue;
        int yw = fabs(fy) > 0.003, pw = fabs(fx) > 0.003;   // this 0.2 s: the finger turned left / right, up / down
        int w = 0;
        for (int i0 = 0; i0 < g_dln; i0 += 256) {
            int k = g_dln - i0 < 256 ? g_dln - i0 : 256;
            for (int j = 0; j < k; j++) addr[j] = g_dlc[i0 + j].a;
            peekv(addr, 28, (size_t)k, data, ok);
            for (int j = 0; j < k; j++) {
                dlc_t c = g_dlc[i0 + j]; const float *f = (const float *)(data + j * 28);
                if (!ok[j] || !dl_sig(f)) { if (i0 + j == chosen) chosen = -1; continue; }
                float dy = wrapd(f[2] - c.prev[2]), dp = f[0] - c.prev[0];
                if (yw) {
                    double ry = dy / fy;
                    if (dy == 0.f || !(fabs(ry) > 0.5 && fabs(ry) < 60)) c.miss++;
                    else { int sg = ry > 0 ? 1 : -1; if (!c.sgn) c.sgn = (int8_t)sg; if (sg != c.sgn) c.miss++; else if (c.ny < 9) c.ys[c.ny++] = (float)ry; }
                    if (c.miss >= 3 && c.miss > c.ny && i0 + j != chosen) continue;   // still, or the wrong way, more often than with the finger: not the view
                }
                if (pw) { double rp = dp / fx; if (fabs(rp) > 0.5 && fabs(rp) < 60 && c.np < 9) c.ps[c.np++] = (float)rp; }
                memcpy(c.prev, f, 12);
                if (i0 + j == chosen) chosen = w;
                g_dlc[w++] = c;
            }
        }
        g_dln = w;
        if (chosen < 0 && fabs(fx) < 0.0003 && fabs(fy) < 0.0003) for (int i = 0; i < g_dln && chosen < 0; i++) if (g_dlc[i].ny >= 5) {   // it turns with the finger, and the finger is still now: the game's own, or a copy?
            int k = dl_kept(g_dlc[i].a);
            if (k > 0) { chosen = i; LOG("[c3dlook] the game's view angles at %#llx (%d places still turning with the finger)", (unsigned long long)g_dlc[i].a, g_dln); }
            else if (k == 0) { g_dlc[i].ny = 0; g_dlc[i].miss = 9; LOG("[c3dlook]   %#llx: a copy (the game put it back)", (unsigned long long)g_dlc[i].a); }   // left out from now on
            else break;   // the view moved during the test: at the next pause
        }
        if (chosen >= 0) {
            dlc_t *c = &g_dlc[chosen];
            if (!g_dl_learnt && c->ny >= 5 && c->np >= 5) { g_dl_r[1] = fmed(c->ys, c->ny); g_dl_r[0] = fmed(c->ps, c->np); g_dl_learnt = 1;
                { void dm_c3_settings_save(void) __attribute__((weak)); if (dm_c3_settings_save) dm_c3_settings_save(); }   // (c3dlook5) kept in settings.txt (c3dlr=): learnt once
                LOG("[c3dlook] learnt: the view turns %.2f rad (yaw) and %.2f rad (pitch) per finger rev", g_dl_r[1], g_dl_r[0]); }
            if (g_dl_learnt) { atomic_store(&g_dl_a, c->a); atomic_store(&g_dl_ready, 1); LOG("[c3dlook] direct look on"); g_dln = 0; chosen = -1; continue; }
        }
        if (now - lg > 3000000000LL) { lg = now;
            if (chosen >= 0) LOG("[c3dlook] learning: up / down %d of 5 (move the view up and down)", g_dlc[chosen].np);
            else { int best = 0; for (int i = 0; i < g_dln; i++) if (g_dlc[i].ny > best) best = g_dlc[i].ny; LOG("[c3dlook] watching %d places: the best turned with the finger %d of 5 times (move the view left and right, stopping a moment now and then)", g_dln, best); }
            if (!g_dln) { LOG("[c3dlook] no place turned with the finger: looked for again in 10 s"); last = now; } }
    }
    return NULL;
}
void dm_c3_dlook_set_ratios(double ry, double rp);
void dm_c3_dlook_set_ratios(double ry, double rp) {   // (c3dlook5) front_android.c, from settings.txt: the ratios learnt before (sane ones only)
    if (fabs(ry) > 0.5 && fabs(ry) < 60 && fabs(rp) > 0.5 && fabs(rp) < 60) { g_dl_r[1] = ry; g_dl_r[0] = rp; g_dl_learnt = 1; LOG("[c3dlook] ratios from settings.txt: %.2f (yaw), %.2f (pitch)", ry, rp); }
}
int dm_c3_dlook_ratios(double *ry, double *rp);
int dm_c3_dlook_ratios(double *ry, double *rp) { if (!g_dl_learnt) return 0; *ry = g_dl_r[1]; *rp = g_dl_r[0]; return 1; }
int dm_c3_dlook_state(void);
int dm_c3_dlook_state(void) { return !atomic_load(&g_dl_on) ? 0 : atomic_load(&g_dl_a) && atomic_load(&g_dl_ready) ? 1 : 2; }   // (c3dlook10) gfx_vk_present.c's counter: 0 the row is off, 1 the finger writes the view, 2 not found yet (the gyroscope meanwhile)
int dm_c3_dlook_add(double ax, double ay, int on);
int dm_c3_dlook_add(double ax, double ay, int on) {   // front_android.c: the finger's turn (rev: ax up / down, ay left / right). 1: written into the view, 0: the caller feeds the gyroscope
    atomic_store(&g_dl_on, on);
    if (!on) return 0;
    uint64_t a = atomic_load(&g_dl_a);
    if (!a || !atomic_load(&g_dl_ready) || !dl_play()) { pthread_mutex_lock(&g_dl_mu); g_dl_f[0] += ax; g_dl_f[1] += ay; pthread_mutex_unlock(&g_dl_mu); return 0; }
    pthread_mutex_lock(&g_dl_mu); g_dl_f[0] += ax; g_dl_f[1] += ay; pthread_mutex_unlock(&g_dl_mu);   // (c3dlook3) also in use: the thread knows when the finger is still
    float f[7]; if (!peek1(a, f, 7) || !dl_live(f)) return 0;   // (c3dlook9) no write where the view is gone (a new level): before, a 0 in the middle was enough
    float p = f[0] + (float)(ax * g_dl_r[0]), y = wrapd(f[2] + (float)(ay * g_dl_r[1]));
    if (p > 1.40f) p = 1.40f; else if (p < -1.40f) p = -1.40f;   // 80 degrees up or down at most
    pthread_mutex_lock(&g_dl_mu); g_dl_w[0] += p - f[0]; g_dl_w[1] += wrapd(y - f[2]); pthread_mutex_unlock(&g_dl_mu);
    return poke1(a, &p, 1) && poke1(a + 8, &y, 1);
}
void dm_c3_dlook_tick(int on);
void dm_c3_dlook_tick(int on) {   // front_android.c, with each gyroscope sample: the search thread, once the row is on
    atomic_store(&g_dl_on, on);
    int z = 0; if (on && atomic_compare_exchange_strong(&g_dl_started, &z, 1)) { pthread_t t; if (!pthread_create(&t, NULL, dl_main, NULL)) pthread_detach(t); }
}
void dm_c3_cam_tick(void) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_CAMSCAN"); en = e && atoi(e) > 0; }
    if (!en) return;
    int z = 0; if (!atomic_compare_exchange_strong(&g_state, &z, 1)) return;
    pthread_t t; if (!pthread_create(&t, NULL, cam_main, NULL)) pthread_detach(t);
}
#else
void dm_c3_cam_tick(void) {}
int dm_c3_dlook_state(void) { return 0; }
int dm_c3_dlook_add(double ax, double ay, int on) { (void)ax; (void)ay; (void)on; return 0; }
void dm_c3_dlook_tick(int on) { (void)on; }
void dm_c3_dlook_set_ratios(double ry, double rp) { (void)ry; (void)rp; }
int dm_c3_dlook_ratios(double *ry, double *rp) { (void)ry; (void)rp; return 0; }
#endif
