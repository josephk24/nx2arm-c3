// The guest's x18 in the real x18 (x18_native.c): the part that only reads and writes the module's words, no system call, so that tests/test_x18_native.py runs it on any machine.
// dm/tools/patch_nso.py sends every instruction that names x18 to a stub of its own in the patch area, which keeps the guest's x18 in a thread slot (site_plain: 11 words, two
// branches, six memory accesses for one instruction). Nothing but the shadow call stack of libraries built with it uses x18 on Android, so the instruction itself can run. Here:
//   x18_check    every stub that uses the slot has a form known below, or the module stays as it is
//   x18_native   each stub reads and writes x18 in place of the slot, then the site gets its original instruction back (the stub's copy with the stand-in register turned into
//                x18 again). A site whose instruction is not understood keeps its stub, which is right too: both use the same x18
//   x18_short    the slot stays, but a plain stub is 8 words: Android's slot is at a fixed place in the thread's block, the key page need not be read
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t *text; int64_t ntext;     // the module's text from its base, in words
    uint32_t *patch; int64_t npatch;   // the patch area
    int64_t patch_off, key_off;        // patch area and key page, relative to the base
    unsigned key_idx, slot;            // K18: its entry in the key page, its index in the thread's slot block
} x18_img;
typedef struct { int stubs, plain, cond, pcrel, sp, br, window, kept, strange; } x18_count;   // kept: sites that keep their stub; strange: uses of the slot in no known form

#define X18_STP(s, t, off) (0xA9000000u | ((uint32_t)((off) / 8) & 0x7F) << 15 | (uint32_t)(t) << 10 | 31u << 5 | (uint32_t)(s))   // stp xs, xt, [sp, #off]
#define X18_LDP(s, t, n) (0xA9400000u | (uint32_t)(t) << 10 | (uint32_t)(n) << 5 | (uint32_t)(s))                                   // ldp xs, xt, [xn, #any] without its offset
#define X18_PAIR(w) ((w) & ~(0x7Fu << 15))       // a pair instruction without its offset
#define X18_LDR(t, n, i) (0xF9400000u | (uint32_t)(i) << 10 | (uint32_t)(n) << 5 | (uint32_t)(t))
#define X18_STR(t, n, i) (0xF9000000u | (uint32_t)(i) << 10 | (uint32_t)(n) << 5 | (uint32_t)(t))
#define X18_MOV(d, m) (0xAA0003E0u | (uint32_t)(m) << 16 | (uint32_t)(d))
#define X18_NOP 0xD503201Fu
static inline int x18_is_b(uint32_t w) { return w >> 26 == 5; }
static inline int64_t x18_sx(uint32_t v, int bits) { return (int64_t)((uint64_t)v << (64 - bits)) >> (64 - bits); }
static inline int64_t x18_b_to(uint32_t w, int64_t at) { return at + 4 * x18_sx(w & 0x3FFFFFF, 26); }                 // where the b at offset `at` goes
static inline uint32_t x18_b(int64_t at, int64_t to) { return 0x14000000u | ((uint32_t)((to - at) >> 2) & 0x3FFFFFF); }
static inline int x18_is_adrp(uint32_t w) { return (w & 0x9F000000u) == 0x90000000u; }
static inline int64_t x18_adrp_to(uint32_t w, int64_t at) { return (at & ~0xFFFll) + 4096 * x18_sx(((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3), 21); }
static inline uint32_t x18_adr(int page, int64_t d) { return (page ? 0x90000000u : 0x10000000u) | ((uint32_t)d & 3) << 29 | ((uint32_t)(d >> 2) & 0x7FFFF) << 5 | 18; }

// Which of an instruction's four register places (bits 0, 5, 10, 16) name a general register: bit 0..3 of the result; -1 = not a form known here. An immediate or a vector
// register in one of those places is not in it. PC-relative instructions and branches are not asked about: their stubs have forms of their own
static int x18_places(uint32_t w) {
    enum { D = 1, N = 2, A = 4, M = 8 };
    unsigned c = (w >> 25) & 15;
    if ((c & 14) == 8) switch ((w >> 23) & 7) {                         // data processing, immediate
        case 2: case 4: case 6: return D | N;                           // add / sub, and / orr / eor, sbfm / bfm / ubfm
        case 5: return D;                                               // movn / movz / movk
        case 7: return D | N | M;                                       // extr
        default: return -1;
    }
    if ((c & 14) == 10) return (w & 0xFFC00000u) == 0xD5000000u ? D : -1;   // mrs / msr / sys
    if ((c & 7) == 5) {                                                 // data processing, register
        unsigned op2 = (w >> 21) & 15;
        if (!(w & 1u << 28)) return D | N | M;                          // logical, add / sub (shifted and extended)
        if (op2 & 8) return D | N | A | M;                              // madd ... umulh
        if (op2 == 0) return (w >> 10) & 63 ? -1 : D | N | M;           // adc / sbc
        if (op2 == 2) return w & 1u << 11 ? N : N | M;                  // ccmp / ccmn
        if (op2 == 4) return D | N | M;                                 // csel ...
        if (op2 == 6) return !(w & 1u << 30) ? D | N | M : (w >> 16) & 31 ? -1 : D | N;   // two sources; one source
        return -1;
    }
    if ((c & 5) == 4) {                                                 // loads and stores
        int v = (w >> 26) & 1; unsigned hi = (w >> 24) & 63, prfm = !v && w >> 30 == 3 && ((w >> 22) & 3) == 2;
        if (hi == 8) return D | N | A | M;                              // exclusive, acquire / release
        if ((hi | 1) == 13 && !(w >> 31)) return w & 1u << 23 ? N | M : N;   // ld1 / st1 ... (the last: with a register added after)
        if (((w >> 27) & 7) == 5) return v ? N : D | N | A;             // ldp / stp
        if (((w >> 27) & 7) == 7) {
            if (w & 1u << 24 || !(w & 1u << 21)) return v || prfm ? N : D | N;   // immediate offset, all its forms
            if (((w >> 10) & 3) == 2) return v || prfm ? N | M : D | N | M;      // register offset
            if (((w >> 10) & 3) == 0 && !v) return D | N | M;                    // ldadd, swp ...
        }
        return -1;
    }
    if ((c & 7) == 7) {                                                 // floating point and vectors: the forms with a general register
        unsigned op = (w >> 16) & 7, i4 = (w >> 11) & 15;
        if ((w & 0x7F20FC00u) == 0x1E200000u) return op == 2 || op == 3 || op == 7 ? N : D;   // scvtf, ucvtf, fmov to; fcvt*, fmov from
        if ((w & 0x7F200000u) == 0x1E000000u) return op == 2 || op == 3 ? N : D;              // the same with a fixed point
        if ((w & 0xBFE08400u) == 0x0E000400u) return i4 == 1 || i4 == 3 ? N : i4 == 5 || i4 == 7 ? D : 0;   // dup, ins; smov, umov
    }
    return -1;
}
// The original instruction from a stub's copy: the stand-in xs is a register the original does not name, so each of its general registers that reads xs was x18. 0 = not understood
static uint32_t x18_back(uint32_t w, unsigned s, int *n) {
    static const int at[4] = {0, 5, 10, 16};
    int p = x18_places(w); *n = 0; if (p < 0) return 0;
    for (int i = 0; i < 4; i++) if (p >> i & 1 && ((w >> at[i]) & 31) == s) { w = (w & ~(31u << at[i])) | 18u << at[i]; ++*n; }
    return w;
}

// The slot's address in a stub (emit_tp + emit_slot_addr): mrs xt, tpidr_el0; ldr xt, [xt, #16]; adrp xs, key page; ldr xs, [xs, #K18]; add xt, xt, xs
static int x18_seq(const x18_img *m, int64_t p, unsigned *s, unsigned *t) {
    const uint32_t *w = m->patch + p;
    if (p + 6 > m->npatch || (w[0] & ~31u) != 0xD53BD040u) return 0;
    *t = w[0] & 31; *s = w[2] & 31;
    return w[1] == X18_LDR(*t, *t, 2) && x18_is_adrp(w[2]) && x18_adrp_to(w[2], m->patch_off + 4 * (p + 2)) == m->key_off
        && w[3] == X18_LDR(*s, *s, m->key_idx) && w[4] == (0x8B000000u | *s << 16 | *t << 5 | *t);
}
// What the stub around the slot address at p is: the kind, its first word, the site it stands for (-1: only a branch to it tells) and the site's original instruction
// (0: not understood). K_NONE: no known form
enum { K_NONE, K_PLAIN, K_COND, K_PCREL, K_SP, K_BR, K_WINDOW };
typedef struct { int kind; int64_t start, site; uint32_t orig; } x18_stub;
static int64_t x18_exit(const x18_img *m, int64_t e, unsigned s, unsigned t) {   // a window's way out at e: str, ldp, b, nop. → where it goes, -1 = not one
    const uint32_t *w = m->patch + e;
    return e + 4 <= m->npatch && w[0] == X18_STR(s, t, 0) && w[1] == X18_STP(s, t, -16) + 0x400000u && x18_is_b(w[2]) && w[3] == X18_NOP ? x18_b_to(w[2], m->patch_off + 4 * (e + 2)) : -1;
}
static x18_stub x18_stub_at(const x18_img *m, int64_t p, unsigned s, unsigned t) {
    const uint32_t *w = m->patch + p; int64_t off = m->patch_off + 4 * p, n = m->npatch - p; int hit;
    x18_stub r = {K_NONE, p - 1, -1, 0};
#define W_B(i) ((i) < n && x18_is_b(w[i]))
#define W_TO(i) x18_b_to(w[i], off + 4 * (i))
    if (t == 16 && s == 17) {   // br / blr x18: x16 gets the target
        if (w[5] != X18_LDR(16, 16, 0)) return r;
        r.kind = K_BR; r.start = p; r.orig = 0xD61F0240;                                     // br x18
        if (p >= 2 && w[-2] == 0xF81F03F0u && w[-1] == 0xF81E83F1u) r.start = p - 2;         // a jump table: stur x16, [sp, #-16]; stur x17, [sp, #-24]
        else if (n > 8 && x18_is_adrp(w[6]) && (w[6] & 31) == 30 && w[8] == 0xD61F0200u) {   // blr: x30 = the instruction after the site
            r.orig = 0xD63F0240; r.site = x18_adrp_to(w[6], off + 24) + ((w[7] >> 10) & 0xFFF) - 4;
        } else if (n <= 6 || w[6] != 0xD61F0200u) r.kind = K_NONE;
        return r;
    }
    if (!p || X18_PAIR(w[-1]) != X18_STP(s, t, 0)) return r;
    if (w[5] == X18_LDR(s, t, 0)) {
        if (n > 9 && w[7] == X18_STR(s, t, 0) && X18_PAIR(w[8]) == X18_LDP(s, t, 31) && W_B(9)) {
            r.kind = K_PLAIN; r.site = W_TO(9) - 4; r.orig = x18_back(w[6], s, &hit); if (!hit) r.orig = 0;
        } else if (n > 9 && w[6] == (0x910003E0u | t) && X18_PAIR(w[8]) == X18_LDP(s, t, t) && W_B(9)) {
            r.kind = K_SP; r.site = W_TO(9) - 4; r.orig = x18_back(w[7], s, &hit); if (!hit) r.orig = 0;
        } else if (n > 10 && (w[6] & 0x7C000000u) == 0x34000000u && (w[6] & 31) == s && X18_PAIR(w[7]) == X18_LDP(s, t, 31) && W_B(8) && w[9] == w[7] && W_B(10)) {   // cbz / cbnz / tbz / tbnz
            r.kind = K_COND; r.site = W_TO(8) - 4; int tb = (w[6] & 0x7E000000u) == 0x36000000u, bits = tb ? 14 : 19; int64_t d = (W_TO(10) - r.site) >> 2;
            if (d >= -(1ll << (bits - 1)) && d < 1ll << (bits - 1)) r.orig = (w[6] & (tb ? 0xFFF80000u : 0xFF000000u)) | ((uint32_t)d & ((1u << bits) - 1)) << 5 | 18;
        } else if ((w[6] & 0x3FC00000u) == 0x08400000u) {   // an exclusive load: a window (site_window, site_retry_window). Only its first instruction was replaced in the text
            for (int64_t e = 7; e < 7 + 17 && e < n; e++) {
                int64_t hi = x18_exit(m, p + e, s, t); if (hi < 0) continue;
                r.kind = K_WINDOW; r.site = hi - 4 * (e - 6); r.orig = x18_back(w[6], s, &hit);
                // the rest of it is still in the text: it has to be what the copy says
                for (int64_t k = 1; r.orig && k < e - 6; k++) {
                    uint32_t c = w[6 + k]; int64_t a = r.site / 4 + k; if (a < 1 || a >= m->ntext) { r.orig = 0; break; }
                    if (((c >> 25) & 14) == 10) continue;   // a branch: the copy's goes elsewhere
                    uint32_t o = x18_back(c, s, &hit); if (o && o != m->text[a]) r.orig = 0;
                }
                break;
            }
        }
        return r;
    }
    if (x18_is_adrp(w[5]) && (w[5] & 31) == s) {   // adr / adrp x18
        int adr = n > 6 && (w[6] & 0xFFC003FFu) == (0x91000000u | s << 5 | s), e = 6 + adr; int64_t to = x18_adrp_to(w[5], off + 20);
        if (n <= e + 2 || w[e] != X18_STR(s, t, 0) || X18_PAIR(w[e + 1]) != X18_LDP(s, t, 31) || !W_B(e + 2)) return r;
        r.kind = K_PCREL; r.site = W_TO(e + 2) - 4;
        if (adr) { int64_t d = to + ((w[6] >> 10) & 0xFFF) - r.site; if (d >= -(1 << 20) && d < 1 << 20) r.orig = x18_adr(0, d); }
        else { int64_t d = (to - (r.site & ~0xFFFll)) >> 12; if (d >= -(1 << 20) && d < 1 << 20) r.orig = x18_adr(1, d); }
    }
    return r;
#undef W_B
#undef W_TO
}

// Counts the stubs of the slot; strange counts those of no known form and every other read of the slot's key page entry. Writes nothing
static x18_count x18_check(const x18_img *m) {
    x18_count c = {0}; unsigned s, t; int refs = 0;
    for (int64_t p = 0; p < m->npatch; p++) {
        uint32_t w = m->patch[p];
        if (x18_is_adrp(w) && p + 1 < m->npatch && x18_adrp_to(w, m->patch_off + 4 * p) == m->key_off && m->patch[p + 1] == X18_LDR(w & 31, w & 31, m->key_idx)) refs++;
        if (!x18_seq(m, p, &s, &t)) continue;
        c.stubs++; if (!x18_stub_at(m, p, s, t).kind) c.strange++;
    }
    c.strange += refs - c.stubs;
    return c;
}
// After x18_check found nothing strange
static x18_count x18_native(x18_img *m) {
    x18_count c = {0}; unsigned s, t;
    // who branches into the patch area: a site is a b to its stub's first word, and the only one
    uint32_t *from = calloc((size_t)m->npatch, sizeof *from); if (!from) { c.strange = 1; return c; }   // the site's word + 1; ~0 = several
    for (int64_t i = 0; i < m->ntext; i++) if (x18_is_b(m->text[i])) {
        int64_t to = x18_b_to(m->text[i], 4 * i) - m->patch_off; if (to < 0 || to >= 4 * m->npatch) continue;
        from[to / 4] = from[to / 4] ? ~0u : (uint32_t)(i + 1);
    }
    for (int64_t p = 0; p < m->npatch; p++) {
        if (!x18_seq(m, p, &s, &t)) continue;
        x18_stub k = x18_stub_at(m, p, s, t); uint32_t *w = m->patch + p, f = k.start >= 0 ? from[k.start] : 0; c.stubs++;
        // the stub: past the slot's address, x18 itself in place of the load and of each store (always followed by the ldp that gives xs and xt back)
        w[0] = x18_b(0, 20);
        if (t == 16 && s == 17) w[5] = X18_MOV(16, 18);
        else {
            if (w[5] == X18_LDR(s, t, 0)) w[5] = X18_MOV(s, 18);
            for (int64_t q = p + 6; q + 1 < m->npatch && (m->patch[q] & ~31u) != 0xD53BD040u; q++)
                if (m->patch[q] == X18_STR(s, t, 0) && X18_PAIR(m->patch[q + 1]) == X18_LDP(s, t, 31)) m->patch[q] = X18_MOV(18, s);
        }
        if (!k.orig || !f || f == ~0u || (k.site != -1 && k.site != 4 * (int64_t)(f - 1))) { c.kept++; continue; }
        m->text[f - 1] = k.orig;
        switch (k.kind) { case K_PLAIN: c.plain++; break; case K_COND: c.cond++; break; case K_PCREL: c.pcrel++; break; case K_SP: c.sp++; break; case K_BR: c.br++; break; default: c.window++; }
    }
    free(from);
    return c;
}
static x18_count x18_short(x18_img *m) {
    x18_count c = {0}; unsigned s, t;
    for (int64_t p = 1; p < m->npatch; p++) {
        if (!x18_seq(m, p, &s, &t)) continue;
        uint32_t *w = m->patch + p; int64_t off = m->patch_off + 4 * p; c.stubs++;
        if (x18_stub_at(m, p, s, t).kind != K_PLAIN) { c.kept++; continue; }
        uint32_t op = w[6], ldp = w[8]; int64_t next = x18_b_to(w[9], off + 36);
        w[2] = X18_LDR(s, t, m->slot); w[3] = op; w[4] = X18_STR(s, t, m->slot); w[5] = ldp; w[6] = x18_b(off + 24, next); c.plain++;
    }
    return c;
}
