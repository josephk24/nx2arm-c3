// nx2arm-c3 (black flashes, DM_C3_FADELOG=1): what a dark frame was drawn with that the frames beside it were not, and what the GPU really read for it.
// In screens of few draws (the menus: up to C3F_DRAWS a present) every draw's constants, vertices, indices, textures and state are kept for the last presents, with the
// light of the picture read back from the GPU (c3_black_check, gfx_vk_present.c). A present darker than the one before AND one just after is a flash: a [c3fade] block
// then lists only what stands out in it (before > dark > after). Words that move steadily (time) are left out.
// The GPU's side: right after the pass that used them, the GPU copies the same constants, vertices and indices out of the game's memory, and what it read is compared with what
// the game had written (bad): other bytes there = the GPU does not see the CPU's writes (gfx_vk_zc_coherent.inc). late: the game wrote there again before the GPU was done (a race).
// Off by default: it waits for the GPU at each present of such a screen. DM_C3_FADELOG=1: the whole run; n > 1: only presents with the menus' videos, the first n of them, then it is off
// and costs nothing. C3_FADELOG_DEFAULT is the same number for a test patch that leaves env.txt alone.
// What it found (docs/c3/black-flash-investigation.md): the missing video's vertex constants were given as 0x40 or 0x10 bytes, fewer than its shader reads (ubo_extent,
// gfx_vk_exec_descriptors.inc, binds them whole now). The sizes here are those the game gives: with the fix "videos given short constants" goes on counting and the flashes stay 0
#ifndef C3F_HERE   // (once: gfx_vk_exec_draws.inc includes it; gfx_vk_exec.c did before)
#define C3F_HERE
#ifndef C3_FADELOG_DEFAULT
#define C3_FADELOG_DEFAULT 0
#endif
enum { C3F_DRAWS = 96, C3F_RING = 6, C3F_RNG = 8, C3F_WORDS = 64, C3F_TEX = 8, C3F_DYN = 28, C3F_EVENTS = 40, C3F_PEND = C3F_DRAWS * C3F_RNG, C3F_VTX = 6, C3F_IDX = 7 };
typedef struct { int st, reg; uint64_t addr; uint32_t nw, given, late, bad, bk, bg; const void *g; uint64_t ep; uint32_t w[C3F_WORDS]; } c3f_rng;   // st: 0 / 1 the vertex / fragment stage's constants, C3F_VTX, C3F_IDX; given: the bytes the game gave (constants are kept to where they are bound, ubo_extent); g: the GPU's copy, made in submission ep; bk, bg: the first other word, and what the GPU read
typedef struct { int st, slot, id, samp; unsigned w, h; } c3f_tex;
typedef struct { uint64_t vs, fs, state; int occ, nr, nt, pass, video; float vp[4]; uint32_t x[C3F_DYN], pipe, set[2], ndofs, dofs[8]; c3f_rng r[C3F_RNG]; c3f_tex t[C3F_TEX]; } c3f_draw;   // video: it samples a menu video's three planes; pipe, set, dofs: what was bound in Vulkan (c3f_bound)
typedef struct { uint64_t n, gf; double light; int nd, passes; c3f_draw *d; } c3f_frame;   // gf: the frame's number for its GPU time (mtl_gpu_ms)
static const struct { const char *name; int flt; } C3F_DYN_NAME[C3F_DYN] = {{"scissor x", 0}, {"scissor y", 0}, {"scissor w", 0}, {"scissor h", 0}, {"stencil ref front", 0}, {"stencil ref back", 0},
    {"stencil mask front", 0}, {"stencil mask back", 0}, {"stencil write mask front", 0}, {"stencil write mask back", 0}, {"blend constant r", 1}, {"blend constant g", 1}, {"blend constant b", 1},
    {"blend constant a", 1}, {"depth near", 1}, {"depth far", 1}, {"depth bias units", 1}, {"depth bias factor", 1}, {"depth bias clamp", 1}, {"pass width", 0}, {"pass height", 0}, {"primitive restart", 0},
    {"count", 0}, {"instances", 0}, {"first / base vertex", 0}, {"vertex stride", 0}, {"index size", 0}, {"pass number", 0}};
void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst);   // gfx_vk_core.c
static c3f_frame g_c3f[C3F_RING]; static int g_c3f_at, g_c3f_events, g_c3f_big;   // big: the last present had too many draws; only counted until a screen of few comes back
static int g_c3f_lim = -1; static uint64_t g_c3f_watched, g_c3f_short;   // DM_C3_FADELOG; presents measured; video draws whose vertex constants were given as fewer than C3F_VIDEO_CB bytes
enum { C3F_VIDEO_CB = 0x50 };   // the videos' vertex constants: given as 0x50 bytes the picture was whole, as 0x40 the video was missing (log 140616)
static c3f_rng *g_c3f_pend[C3F_PEND]; static c3f_draw *g_c3f_last; static uint64_t g_c3f_ranges, g_c3f_bad, g_c3f_late; static int g_c3f_badlines;
static int c3t_busy(void);   // gfx_vk_c3_drvtest.inc
static int c3f_on(void) {
    if (g_c3f_lim < 0) { const char *e = getenv("DM_C3_FADELOG"); int on = e ? atoi(e) : C3_FADELOG_DEFAULT; if (on < 0) on = 0;
        for (int i = 0; on && i < C3F_RING; i++) if (!(g_c3f[i].d = calloc(C3F_DRAWS, sizeof(c3f_draw)))) on = 0;
        if (on == 1) VKLOG("[c3fade] on: flashes are looked for in screens of up to %d draws", C3F_DRAWS);
        else if (on) VKLOG("[c3fade] on: flashes are looked for in the menus with videos, for their first %d presents", on);
        g_c3f_lim = on; }
    return g_c3f_lim && (g_c3f_lim == 1 || g_c3f_watched < (uint64_t)g_c3f_lim) && (g_c3f_events < C3F_EVENTS || c3t_busy());
}
static int c3f_videos(const c3f_frame *f) { int v = 0; for (int i = 0; i < f->nd && i < C3F_DRAWS; i++) v += f->d[i].video; return v; }
static c3f_rng *c3f_take(c3f_draw *d, int st, int reg, uint64_t a, uint64_t size) {   // the CPU's bytes now (the replay), the GPU's when the pass ends
    uint32_t by = size > C3F_WORDS * 4 ? C3F_WORDS * 4 : (uint32_t)size & ~3u; if (d->nr >= C3F_RNG || !by || !a) return NULL;
    vkpool_t *p = vk_pool_of(a, 1); if (!p || a + by > p->hi) return NULL;   // only memory of a pool, inside one chunk
    c3f_rng *r = &d->r[d->nr++]; r->st = st; r->reg = reg; r->addr = a; r->nw = by / 4; r->given = by; r->late = r->bad = 0; r->g = NULL; vk_ubd_read(a, by, (uint8_t *)r->w);
    if (g_c3f_np < C3F_PEND) g_c3f_pend[g_c3f_np++] = r;
    return r;
}
static void c3f_note(uint64_t vs, uint64_t fs, uint64_t state) {   // a draw about to be recorded (prepare_draw's end)
    g_c3f_last = NULL; if (!c3f_on()) return;
    c3f_frame *f = &g_c3f[g_c3f_at]; if (f->nd >= C3F_DRAWS) { f->nd = C3F_DRAWS + 1; return; }   // too many: not such a screen
    if (g_c3f_big) { f->nd++; return; }
    c3f_draw *d = &f->d[f->nd]; d->vs = vs; d->fs = fs; d->state = state; d->occ = d->nr = d->nt = d->video = 0; d->pipe = d->set[0] = d->set[1] = d->ndofs = 0; d->pass = g_sub_pass - 1; memcpy(d->vp, S.vp[0], sizeof d->vp); memset(d->x, 0, sizeof d->x);
    for (int i = 0; i < f->nd; i++) d->occ += f->d[i].vs == vs && f->d[i].fs == fs;
    f->nd++; g_c3f_last = d;
    VkRect2D sc = scissor_rect(); int32_t x[14] = {sc.offset.x, sc.offset.y, (int32_t)sc.extent.width, (int32_t)sc.extent.height, S.sref[0], S.sref[1], S.smask[0], S.smask[1], S.swmask[0], S.swmask[1]};
    memcpy(d->x, x, 40); memcpy(&d->x[10], S.blendc, 16); memcpy(&d->x[14], &S.dnear, 4); memcpy(&d->x[15], &S.dfar, 4); memcpy(&d->x[16], &S.pofs.units, 4); memcpy(&d->x[17], &S.pofs.factor, 4);
    memcpy(&d->x[18], &S.pofs.clamp, 4); d->x[19] = S.pass_w; d->x[20] = S.pass_h; d->x[21] = (uint32_t)S.prim_restart; d->x[27] = (uint32_t)d->pass;
    for (int st = 0; st < 2; st++) { const vkshader_t *s = S.sh[st]; if (!s || (st == 1 && !fs)) continue;
        for (int i = 0; i < s->nbind; i++) { const dmsv_bind *b = &s->b[i];
            if (b->kind == RK_CBUF && b->reg >= 0 && b->reg < 16 && d->nr < C3F_RNG - 2) { const p_bind_buf *u = &S.ubo[st][b->reg]; c3f_rng *r = u->size ? c3f_take(d, st, b->reg, u->addr, ubo_extent(u)) : NULL; if (r) r->given = (uint32_t)(u->size < 65536 ? u->size : 65536); }
            else if (b->kind == RK_TEX && b->reg >= 0 && b->reg < 256 && d->nt < C3F_TEX) {
                uint64_t h = vk_tex_slot_handle(S.tex[st], S.img[st], (unsigned)b->reg); int tid = (int)(h & 0xfffff); const view_t *v = NULL; const tex_t *t = NULL;
                c3f_tex *o = &d->t[d->nt++]; *o = (c3f_tex){st, b->reg, tid, (int)(h >> 20 & 0xfff), 0, 0};
                if (tid && vk_tex_by_id(tid, &v, &t) && t) { o->w = (unsigned)t->d.width; o->h = (unsigned)t->d.height; }
                d->video += (o->w == 1280 && o->h == 720) || (o->w == 640 && o->h == 360);
            } } }
    d->video = d->video >= 3;
}
static void c3f_bound(uint64_t pipe, const VkDescriptorSet *sets, int nsets, const uint32_t *dofs, uint32_t ndofs) {   // the draw just noted: its pipeline, sets and dynamic offsets
    c3f_draw *d = g_c3f_last; if (!d) return;
    d->pipe = (uint32_t)pipe; for (int i = 0; i < 2 && i < nsets; i++) d->set[i] = (uint32_t)(uint64_t)sets[i]; d->ndofs = ndofs < 8 ? ndofs : 8; memcpy(d->dofs, dofs, d->ndofs * sizeof *dofs);
}
static void c3f_geom(uint32_t count, uint32_t inst, int32_t first, uint64_t ibuf, uint32_t isz) {   // the draw just noted: its indices and the vertices they name (the first ones)
    c3f_draw *d = g_c3f_last; g_c3f_last = NULL; if (!d) return;
    uint32_t mn = 0, mx = count ? count - 1 : 0, st = S.vstream[0].stride; d->x[22] = count; d->x[23] = inst; d->x[24] = (uint32_t)first; d->x[25] = st; d->x[26] = isz;
    if (ibuf && isz) { uint32_t n = count < 48 ? count : 48; c3f_rng *r = c3f_take(d, C3F_IDX, 0, ibuf, ((uint64_t)n * isz + 3) & ~3ull); if (!r) return;
        const uint8_t *b = (const uint8_t *)r->w; if (n * isz > r->nw * 4) n = r->nw * 4 / isz; mn = ~0u; mx = 0;
        for (uint32_t i = 0; i < n; i++) { uint32_t v = isz == 1 ? b[i] : isz == 2 ? ((const uint16_t *)(const void *)b)[i] : r->w[i]; if (v < mn) mn = v; if (v > mx) mx = v; }
        if (mn == ~0u) return; }
    int64_t v0 = (int64_t)first + mn; if (!st || !S.vbuf[0].address || v0 < 0 || (uint64_t)v0 * st >= S.vbuf[0].size) return;
    uint64_t a = (uint64_t)v0 * st, n = (uint64_t)(mx - mn + 1) * st; if (n > S.vbuf[0].size - a) n = S.vbuf[0].size - a;
    c3f_take(d, C3F_VTX, 0, S.vbuf[0].address + a, n);
}
static void c3f_pass_end(void) {   // the pass that read them is over (vk_end_pass): the GPU copies the same bytes out, as it sees them
    int n = g_c3f_np; g_c3f_np = 0; VkDeviceSize total = 0; for (int i = 0; i < n; i++) total += (g_c3f_pend[i]->nw * 4u + 15u) & ~15u;
    if (!total) return;
    VkBuffer sb, b; VkDeviceSize so, o, at = 0; uint8_t *p = vk_scratch(total, 16, &sb, &so); VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    for (int i = 0; i < n; i++) { c3f_rng *r = g_c3f_pend[i]; uint32_t by = r->nw * 4; if (!vk_buf_at(r->addr, by, &b, &o)) continue;
        VkBufferCopy c = {o, so + at, by}; vkCmdCopyBuffer(cb, b, sb, 1, &c); r->g = p + at; r->ep = g_set_epoch; at += (by + 15u) & ~15u; }
    vk_img_barrier_all(cb);
}
static const char *c3f_what(const c3f_rng *r, char *t, size_t n) { snprintf(t, n, r->st == C3F_VTX ? "vertices" : r->st == C3F_IDX ? "indices" : r->st ? "fragment c%d" : "vertex c%d", r->reg); return t; }
int c3_fade_want(void) { const c3f_frame *f = &g_c3f[g_c3f_at]; return c3f_on() && !g_c3f_big && f->nd > 0 && f->nd <= C3F_DRAWS && (g_c3f_lim == 1 || c3f_videos(f)); }
void c3_fade_measure(void) {   // the GPU is done (c3_black_check waited): what it read, beside what the game had written
    if (!c3_fade_want()) return;
    const c3f_frame *f = &g_c3f[g_c3f_at]; uint64_t vk_present_count(void); uint32_t got[C3F_WORDS]; char nm[32];
    for (int i = 0; i < f->nd; i++) for (int j = 0; j < f->d[i].nr; j++) { c3f_rng *r = &f->d[i].r[j]; if (!r->g) continue;
        if (g_set_epoch - r->ep > 4) { r->g = NULL; continue; }   // (scratch memory is used again 6 submissions later, NSLOT: a loading frame of many submissions)
        memcpy(got, r->g, r->nw * 4u); r->g = NULL; g_c3f_ranges++;
        for (uint32_t k = 0; k < r->nw; k++) if (got[k] != r->w[k] && !r->bad++) { r->bk = k; r->bg = got[k]; }
        if (!r->bad) continue;
        g_c3f_bad++; if (g_c3f_badlines >= 60) continue;
        g_c3f_badlines++; float a, b; memcpy(&a, &r->w[r->bk], 4); memcpy(&b, &r->bg, 4);
        VKLOG("[c3fade] present %llu draw %d of %d (vs %08x fs %08x) %s at %#llx: the GPU read OTHER bytes, %u words of %u; the first at +%u: written %08x (%g), read %08x (%g)", (unsigned long long)vk_present_count(), i, f->nd,
              (unsigned)f->d[i].vs, (unsigned)f->d[i].fs, c3f_what(r, nm, sizeof nm), (unsigned long long)r->addr, r->bad, r->nw, r->bk * 4, r->w[r->bk], a, r->bg, b); }
}
static const c3f_draw *c3f_same(const c3f_frame *f, const c3f_draw *d) { for (int i = 0; i < f->nd; i++) if (f->d[i].vs == d->vs && f->d[i].fs == d->fs && f->d[i].occ == d->occ) return &f->d[i]; return NULL; }
static const c3f_rng *c3f_range(const c3f_draw *d, const c3f_rng *r) { for (int i = 0; i < d->nr; i++) if (d->r[i].st == r->st && d->r[i].reg == r->reg) return &d->r[i]; return NULL; }
static int c3f_odd(uint32_t a, uint32_t x, uint32_t c) {   // 2: the same before and after, another in the dark frame; 1: outside the range of the two
    if (a == x || x == c) return 0;
    if (a == c) return 2;
    float fa, fx, fc; memcpy(&fa, &a, 4); memcpy(&fx, &x, 4); memcpy(&fc, &c, 4);
    if (!isfinite(fa) || !isfinite(fc)) return 0;
    if (!isfinite(fx)) return 1;
    float lo = fa < fc ? fa : fc, hi = fa < fc ? fc : fa, m = (hi - lo) * 0.5f + 1e-4f; return fx < lo - m || fx > hi + m;
}
static int c3f_words(char *t, size_t cap, const uint32_t *a, const uint32_t *x, const uint32_t *c, uint32_t n) {
    int k = 0, hits = 0; t[0] = 0;
    for (uint32_t i = 0; i < n; i++) { int o = c3f_odd(a[i], x[i], c[i]); if (!o) continue;
        if (++hits > 12 || k > (int)cap - 110) continue;
        float fa, fx, fc; memcpy(&fa, &a[i], 4); memcpy(&fx, &x[i], 4); memcpy(&fc, &c[i], 4);
        k += snprintf(t + k, cap - (size_t)k, " +%u%s %g>%g>%g (%08x)", i * 4, o == 2 ? "!" : "", fa, fx, fc, x[i]); }
    return hits;
}
static void c3f_report(const c3f_frame *a, const c3f_frame *x, const c3f_frame *c) {
    char t[1600], nm[32]; int odd = 0; g_c3f_events++;
    VKLOG("[c3fade] flash %d: presents %llu>%llu>%llu, light %.1f>%.1f>%.1f, draws %d>%d>%d", g_c3f_events, (unsigned long long)a->n, (unsigned long long)x->n, (unsigned long long)c->n, a->light, x->light, c->light, a->nd, x->nd, c->nd);
    for (int i = 0; i < a->nd; i++) if (!c3f_same(x, &a->d[i])) { odd++; VKLOG("[c3fade]   draw %d vs %016llx fs %016llx of the frame before is MISSING", i, (unsigned long long)a->d[i].vs, (unsigned long long)a->d[i].fs); }
    for (int i = 0; i < x->nd; i++) {
        const c3f_draw *d = &x->d[i], *p = c3f_same(a, d), *q = c3f_same(c, d); char who[96];
        snprintf(who, sizeof who, "%sdraw %d vs %016llx fs %016llx", d->video ? "VIDEO " : "", i, (unsigned long long)d->vs, (unsigned long long)d->fs);
        for (int j = 0; j < d->nr; j++) { const c3f_rng *r = &d->r[j];
            if (r->bad) { odd++; VKLOG("[c3fade]   %s: %s: the GPU READ OTHER BYTES than the game wrote (%u words of %u, from +%u)", who, c3f_what(r, nm, sizeof nm), r->bad, r->nw, r->bk * 4); }
            if (r->late) { odd++; VKLOG("[c3fade]   %s: %s: written again before the GPU was done (%u words)", who, c3f_what(r, nm, sizeof nm), r->late); } }
        if (!p || !q) { odd++; VKLOG("[c3fade]   %s: not in the frame %s", who, !p ? "before" : "after"); continue; }
        if (p->state == q->state && d->state != p->state) { odd++; VKLOG("[c3fade]   %s: pipeline state %016llx>%016llx", who, (unsigned long long)p->state, (unsigned long long)d->state); }
        if (!memcmp(p->vp, q->vp, sizeof p->vp) && memcmp(p->vp, d->vp, sizeof p->vp)) { odd++; VKLOG("[c3fade]   %s: viewport %g,%g,%g,%g", who, d->vp[0], d->vp[1], d->vp[2], d->vp[3]); }
        for (int j = 0; j < C3F_DYN; j++) if (p->x[j] == q->x[j] && d->x[j] != p->x[j]) { float fp, fd; memcpy(&fp, &p->x[j], 4); memcpy(&fd, &d->x[j], 4); odd++;
            if (C3F_DYN_NAME[j].flt) VKLOG("[c3fade]   %s: %s %g, not %g", who, C3F_DYN_NAME[j].name, fd, fp); else VKLOG("[c3fade]   %s: %s %d, not %d", who, C3F_DYN_NAME[j].name, (int)d->x[j], (int)p->x[j]); }
        for (int j = 0; j < d->nt && j < p->nt && j < q->nt; j++) if (p->t[j].id == q->t[j].id && p->t[j].samp == q->t[j].samp && (d->t[j].id != p->t[j].id || d->t[j].samp != p->t[j].samp)) { odd++;
            VKLOG("[c3fade]   %s: texture %d is #%d %ux%u sampler %d, not #%d %ux%u sampler %d", who, d->t[j].slot, d->t[j].id, d->t[j].w, d->t[j].h, d->t[j].samp, p->t[j].id, p->t[j].w, p->t[j].h, p->t[j].samp); }
        for (int j = 0; j < d->nr; j++) { const c3f_rng *r = &d->r[j], *rp = c3f_range(p, r), *rq = c3f_range(q, r); if (!rp || !rq) continue;
            if (r->st < 2 && r->given < rp->given && r->given < rq->given) { odd++; VKLOG("[c3fade]   %s: %s given as %u bytes, not %u", who, c3f_what(r, nm, sizeof nm), r->given, rp->given); }
            uint32_t n = r->st >= 2 ? r->nw : r->st == 0 && d->video ? C3F_VIDEO_CB / 4 : 12; if (n > r->nw) n = r->nw;   // (constants past 48 bytes: what an earlier use of the block left there, all noise in log 104426; the videos' vertex ones are known to be read to 0x50)
            if (rp->nw < n) n = rp->nw; if (rq->nw < n) n = rq->nw;
            int h = c3f_words(t, sizeof t, rp->w, r->w, rq->w, n); if (h) { odd++; VKLOG("[c3fade]   %s: %s, %d words:%s", who, c3f_what(r, nm, sizeof nm), h, t); } }
    }
    if (!odd) VKLOG("[c3fade]   nothing stands out in the dark frame: the same constants (first 48 bytes), vertices, indices, textures and state, and the GPU read them as written");
}
#include "gfx_vk_c3_drvtest.inc"   // DM_C3_DRVTEST: the driver's modes compared on the menu
uint64_t vk_cur_frame(void) __attribute__((weak));   // gfx_vk_core.c
void c3_fade_present(uint64_t n, double light) {   // the present's end, its picture measured (light < 0: not read)
    if (!c3f_on()) return;
    c3f_frame *f = &g_c3f[g_c3f_at]; int ok = !g_c3f_big && f->nd > 0 && f->nd <= C3F_DRAWS; f->n = ok ? n : 0; f->light = ok ? light : -1;
    static uint64_t passes; f->passes = (int)(g_vkst.passes - passes); passes = g_vkst.passes; f->gf = vk_cur_frame ? vk_cur_frame() : 0;
    uint32_t now[C3F_WORDS];
    if (f->light >= 0) for (int i = 0; i < f->nd; i++) for (int j = 0; j < f->d[i].nr; j++) { c3f_rng *r = &f->d[i].r[j];
        vkpool_t *p = vk_pool_of(r->addr, 1); if (!p || r->addr + r->nw * 4u > p->hi) continue;
        vk_ubd_read(r->addr, r->nw * 4u, (uint8_t *)now); for (uint32_t k = 0; k < r->nw; k++) r->late += now[k] != r->w[k]; g_c3f_late += r->late != 0; }
    // judged two presents later: x dark, a before it, c the first light one after
    const c3f_frame *c2 = f, *c1 = &g_c3f[(g_c3f_at + C3F_RING - 1) % C3F_RING], *x = &g_c3f[(g_c3f_at + C3F_RING - 2) % C3F_RING], *a = &g_c3f[(g_c3f_at + C3F_RING - 3) % C3F_RING];
    if (n > 3 && a->n == n - 3 && x->n == n - 2 && c1->n == n - 1 && a->light > 8 && x->light >= 0 && c1->light >= 0 && c2->light >= 0) {
        double lim = x->light / 0.95; if (a->light > lim && (c1->light > lim || c2->light > lim) && !g_c3t.turn && g_c3f_events < C3F_EVENTS) c3f_report(a, x, c1->light > lim ? c1 : c2); }
    c3t_step(n, f, x);
    static double sum; static int k;
    if (f->light >= 0) { sum += f->light; g_c3f_watched++; k++;
        for (int i = 0; i < f->nd; i++) for (int j = 0; f->d[i].video && j < f->d[i].nr; j++) g_c3f_short += f->d[i].r[j].st == 0 && f->d[i].r[j].given < C3F_VIDEO_CB;
        int last = g_c3f_lim > 1 && g_c3f_watched == (uint64_t)g_c3f_lim;
        if (k == 150 || last) { VKLOG("[c3fade] up to present %llu: %llu presents watched (average light %.1f in the last %d), flashes %d; videos given short constants %llu; of %llu pieces of data the GPU read, %llu were not what the game had written, %llu were written again too early%s",
            (unsigned long long)n, (unsigned long long)g_c3f_watched, sum / k, k, g_c3f_events, (unsigned long long)g_c3f_short, (unsigned long long)g_c3f_ranges, (unsigned long long)g_c3f_bad, (unsigned long long)g_c3f_late, last ? "; the log is off from here" : ""); sum = 0; k = 0; } }
    g_c3f_big = f->nd > C3F_DRAWS; g_c3f_np = 0; g_c3f_last = NULL;
    g_c3f_at = (g_c3f_at + 1) % C3F_RING; g_c3f[g_c3f_at].nd = 0; g_c3f[g_c3f_at].n = 0; g_c3f[g_c3f_at].light = -1;
}
#endif
