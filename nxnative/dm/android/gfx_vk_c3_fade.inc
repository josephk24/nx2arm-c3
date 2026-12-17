// nx2arm-c3 (black flashes, DM_C3_FADELOG=1): what a dark frame was drawn with that the frames beside it were not. In screens of few draws (the menus: up to
// C3F_DRAWS a present) every draw's constants, first vertices, textures and state are kept for the last presents, with the light of the picture read back from the GPU
// (c3_black_check, gfx_vk_present.c). A present darker than the one before AND the one after is a flash: one [c3fade] block then lists only the words that stand out
// in it (before > dark > after), so a fade value the game sends shows by its shader, register and byte. Words that move steadily (time) are left out.
// Also noted: constants whose memory changed between the replay and the end of the GPU's work (a race), and whether a video plane was copied before the draw or after it.
// Off by default: it waits for the GPU at each present of such a screen. Build with C3_FADELOG_DEFAULT 1 for a test patch that leaves env.txt alone.
#ifndef C3_FADELOG_DEFAULT
#define C3_FADELOG_DEFAULT 0
#endif
enum { C3F_DRAWS = 96, C3F_RING = 6, C3F_UBO = 6, C3F_WORDS = 256, C3F_TEX = 8, C3F_VTX = 32, C3F_EVENTS = 40, C3F_COPIES = 16 };
typedef struct { int st, reg; uint64_t addr; uint32_t nw, late; uint32_t w[C3F_WORDS]; } c3f_ubo;
typedef struct { int st, slot, id; unsigned w, h; const void *im; int copies; } c3f_tex;   // copies: of this image made in this present before the draw
typedef struct { uint64_t vs, fs, state; int occ, nu, nt, nv, pass; float vp[4]; c3f_ubo u[C3F_UBO]; c3f_tex t[C3F_TEX]; uint32_t v[C3F_VTX]; } c3f_draw;
typedef struct { uint64_t n; double light; int nd, ncp; struct { const void *im; int k; } cp[C3F_COPIES]; c3f_draw *d; } c3f_frame;
static c3f_frame g_c3f[C3F_RING]; static int g_c3f_at, g_c3f_events;
static int c3f_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("DM_C3_FADELOG"); on = e ? atoi(e) > 0 : C3_FADELOG_DEFAULT;
        for (int i = 0; on && i < C3F_RING; i++) if (!(g_c3f[i].d = calloc(C3F_DRAWS, sizeof(c3f_draw)))) on = 0;
        if (on) VKLOG("[c3fade] on: flashes are looked for in screens of up to %d draws", C3F_DRAWS); }
    return on && g_c3f_events < C3F_EVENTS;
}
// The menu videos' planes (8-bit, 1280x720 / 640x360), each measured three times on a grid of 18 rows x 32: the game's bytes at the replay, the same bytes once the GPU is done,
// and the image on the GPU. Black video is 16 (luma) with 128 (chroma), not 0: "not zero" ([c3b2t]) does not tell a black picture from a good one.
// DM_C3_VIDHOLD=1: a plane that comes out flat (one value) right after a picture is not copied, for up to C3V_HOLD copies in a row: the picture before stays
// up, and a real cut to black comes that much later. Off by default until proven on the phone (C3_FADELOG_DEFAULT 1 turns it on as well)
enum { C3V_N = 12, C3V_HOLD = 3, C3V_ROWS = 18, C3V_COLS = 32 };
typedef struct { int mean, lo, hi; } c3v_m;
typedef struct { const void *im; unsigned w, h; uint64_t src, pitch, present; c3v_m at, last; int held, skipped; } c3v_plane;
typedef struct { const void *im; unsigned w, h; int copied, skipped; uint64_t src; c3v_m at, late, gpu; } c3v_seen;
static c3v_plane g_c3v[C3V_N]; static c3v_seen g_c3v_fr[C3F_RING][C3V_N]; static int g_c3v_nfr[C3F_RING];
static struct { vkimg_t *im; const uint8_t *p; } g_c3v_rb[C3V_N]; static int g_c3v_nrb;
static int c3v_hold(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_VIDHOLD"); on = e ? atoi(e) > 0 : C3_FADELOG_DEFAULT; if (on) VKLOG("[c3vid] a flat plane right after a picture is held back (up to %d copies)", C3V_HOLD); } return on; }
static int c3v_size(unsigned w, unsigned h) { return (w == 1280 && h == 720) || (w == 640 && h == 360); }
static void c3v_add(c3v_m *m, int *sum, int *n, const uint8_t *row, unsigned w) {
    for (unsigned i = 0; i < C3V_COLS; i++) { int v = row[(2 * i + 1) * w / (2 * C3V_COLS)]; if (!*n || v < m->lo) m->lo = v; if (!*n || v > m->hi) m->hi = v; *sum += v; ++*n; m->mean = *sum / *n; }
}
static c3v_m c3v_src(uint64_t src, uint64_t pitch, unsigned w, unsigned h) {
    c3v_m m = {-1, -1, -1}; int sum = 0, n = 0; static uint8_t row[1280];
    for (unsigned i = 0; i < C3V_ROWS; i++) { uint64_t a = src + pitch * ((2 * i + 1) * h / (2 * C3V_ROWS)); vkpool_t *p = vk_pool_of(a, 1);
        if (!p || a + w > p->hi) continue;
        vk_ubd_read(a, w, row); c3v_add(&m, &sum, &n, row, w); }
    return m;
}
static int c3v_copy(vkimg_t *im, uint64_t src, uint64_t pitch, unsigned w, unsigned h) {   // a plane about to be copied: 1 = leave it out
    if (!c3v_hold() && !c3f_on()) return 0;
    if (!c3v_size(w, h) || im->fmt != VK_FORMAT_R8_UNORM || im->w != w || im->h != h) return 0;
    c3v_plane *v = NULL, *old = &g_c3v[0];
    for (int i = 0; i < C3V_N && !v; i++) { if (g_c3v[i].im == im) v = &g_c3v[i]; else if (g_c3v[i].present < old->present) old = &g_c3v[i]; }
    uint64_t vk_present_count(void); uint64_t now = vk_present_count();
    if (v && now - v->present > 120) memset(v, 0, sizeof *v);   // another video since, or another image at the same address
    if (!v) { v = old; memset(v, 0, sizeof *v); }
    v->im = im; v->w = w; v->h = h; v->src = src; v->pitch = pitch; v->present = now; v->at = c3v_src(src, pitch, w, h); v->skipped = 0;
    int flat = v->at.mean >= 0 && v->at.hi - v->at.lo <= 3, pic = v->last.hi - v->last.lo > 3;
    if (c3v_hold() && flat && pic && v->held < C3V_HOLD) { v->held++; v->skipped = 1;
        static int lines; if (lines++ < 600) VKLOG("[c3vid] present %llu: image %p %ux%u, the game's plane is flat (%d..%d, the one before %d..%d): held back (%d)", (unsigned long long)now, (void *)im, w, h, v->at.lo, v->at.hi, v->last.lo, v->last.hi, v->held);
        return 1; }
    v->held = 0; v->last = v->at; return 0;
}
static int c3f_copies(const c3f_frame *f, const void *im) { for (int i = 0; i < f->ncp; i++) if (f->cp[i].im == im) return f->cp[i].k; return 0; }
static void c3f_copy(const void *im) {   // a buffer → texture copy into im
    if (!c3f_on()) return;
    c3f_frame *f = &g_c3f[g_c3f_at]; int i = 0; while (i < f->ncp && f->cp[i].im != im) i++;
    if (i == f->ncp) { if (i == C3F_COPIES) return; f->ncp++; f->cp[i].im = im; f->cp[i].k = 0; }
    f->cp[i].k++;
}
static int c3f_read(uint64_t a, uint32_t bytes, uint32_t *w) {   // only memory of a pool, inside one chunk
    vkpool_t *p = a ? vk_pool_of(a, 1) : NULL; if (!p || a + bytes > p->hi) return 0;
    vk_ubd_read(a, bytes, (uint8_t *)w); return 1;
}
static void c3f_note(uint64_t vs, uint64_t fs, uint64_t state) {   // a draw about to be recorded (prepare_draw's end)
    if (!c3f_on()) return;
    c3f_frame *f = &g_c3f[g_c3f_at]; if (f->nd >= C3F_DRAWS) { f->nd = C3F_DRAWS + 1; return; }   // too many: not such a screen
    c3f_draw *d = &f->d[f->nd]; d->vs = vs; d->fs = fs; d->state = state; d->occ = d->nu = d->nt = d->nv = 0; d->pass = g_sub_pass - 1; memcpy(d->vp, S.vp[0], sizeof d->vp);
    for (int i = 0; i < f->nd; i++) d->occ += f->d[i].vs == vs && f->d[i].fs == fs;
    f->nd++;
    for (int st = 0; st < 2; st++) { const vkshader_t *s = S.sh[st]; if (!s || (st == 1 && !fs)) continue;
        for (int i = 0; i < s->nbind; i++) { const dmsv_bind *b = &s->b[i];
            if (b->kind == RK_CBUF && b->reg >= 0 && b->reg < 16 && d->nu < C3F_UBO) {
                const p_bind_buf *u = &S.ubo[st][b->reg]; uint32_t by = u->size > C3F_WORDS * 4 ? C3F_WORDS * 4 : (uint32_t)u->size & ~3u; c3f_ubo *o = &d->u[d->nu];
                if (!by || !c3f_read(u->addr, by, o->w)) continue;
                o->st = st; o->reg = b->reg; o->addr = u->addr; o->nw = by / 4; o->late = 0; d->nu++;
            } else if (b->kind == RK_TEX && b->reg >= 0 && b->reg < 256 && d->nt < C3F_TEX) {
                uint64_t h = vk_tex_slot_handle(S.tex[st], S.img[st], (unsigned)b->reg); int tid = (int)(h & 0xfffff); const view_t *v = NULL; const tex_t *t = NULL;
                c3f_tex *o = &d->t[d->nt++]; *o = (c3f_tex){.st = st, .slot = b->reg, .id = tid};
                if (tid && vk_tex_by_id(tid, &v, &t) && t) { o->w = (unsigned)t->d.width; o->h = (unsigned)t->d.height; o->im = vk_tex(t); o->copies = c3f_copies(f, o->im); }
            } } }
    if (S.vbuf[0].address) { uint32_t by = S.vbuf[0].size > C3F_VTX * 4 ? C3F_VTX * 4 : (uint32_t)S.vbuf[0].size & ~3u; if (by && c3f_read(S.vbuf[0].address, by, d->v)) d->nv = (int)by / 4; }
}
void c3_fade_readback(VkCommandBuffer cb) {   // in c3_black_check's submission: the video planes this present's draws sampled, as the GPU has them
    g_c3v_nrb = 0; if (!c3f_on()) return;
    const c3f_frame *f = &g_c3f[g_c3f_at];
    for (int i = 0; i < f->nd && i < C3F_DRAWS; i++) for (int j = 0; j < f->d[i].nt; j++) {
        const c3f_tex *t = &f->d[i].t[j]; vkimg_t *im = (vkimg_t *)(uintptr_t)t->im; int k = 0;
        if (!im || !c3v_size(t->w, t->h) || g_c3v_nrb >= C3V_N) continue;
        while (k < g_c3v_nrb && g_c3v_rb[k].im != im) k++;
        if (k < g_c3v_nrb || im->fmt != VK_FORMAT_R8_UNORM || im->w != t->w || im->h != t->h || im->layout != VK_IMAGE_LAYOUT_GENERAL) continue;
        VkBuffer b; VkDeviceSize o; uint8_t *p = vk_scratch((VkDeviceSize)im->w * im->h, 16, &b, &o); if (!p) continue;
        VkBufferImageCopy r = {o, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {im->w, im->h, 1}};
        vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r); g_c3v_rb[g_c3v_nrb].im = im; g_c3v_rb[g_c3v_nrb++].p = p; }
}
void c3_fade_measure(void) {   // the GPU is done: the planes' three measures into this present's record
    for (int i = 0; i < g_c3v_nrb; i++) { const vkimg_t *im = g_c3v_rb[i].im; c3v_seen *s = &g_c3v_fr[g_c3f_at][i]; memset(s, 0, sizeof *s);
        s->im = im; s->w = im->w; s->h = im->h; s->at.mean = s->late.mean = -1; s->copied = c3f_copies(&g_c3f[g_c3f_at], im); int sum = 0, n = 0;
        for (unsigned y = 0; y < C3V_ROWS; y++) c3v_add(&s->gpu, &sum, &n, g_c3v_rb[i].p + (size_t)((2 * y + 1) * im->h / (2 * C3V_ROWS)) * im->w, im->w);
        for (int k = 0; k < C3V_N; k++) if (g_c3v[k].im == im) { s->src = g_c3v[k].src; s->at = g_c3v[k].at; s->skipped = g_c3v[k].skipped; s->late = c3v_src(g_c3v[k].src, g_c3v[k].pitch, im->w, im->h); } }
    g_c3v_nfr[g_c3f_at] = g_c3v_nrb; g_c3v_nrb = 0;
}
static void c3v_report(const c3f_frame *x, const char *name) {
    int r = (int)(x - g_c3f);
    for (int i = 0; i < g_c3v_nfr[r]; i++) { const c3v_seen *s = &g_c3v_fr[r][i];
        VKLOG("[c3fade]   %s plane %p %ux%u: copied %d%s, from %#llx; game's bytes %d (%d..%d), at the end %d (%d..%d), on the GPU %d (%d..%d)", name, s->im, s->w, s->h, s->copied, s->skipped ? " (held back)" : "",
              (unsigned long long)s->src, s->at.mean, s->at.lo, s->at.hi, s->late.mean, s->late.lo, s->late.hi, s->gpu.mean, s->gpu.lo, s->gpu.hi); }
}
int c3_fade_want(void) { return c3f_on() && g_c3f[g_c3f_at].nd > 0 && g_c3f[g_c3f_at].nd <= C3F_DRAWS; }
static const c3f_draw *c3f_same(const c3f_frame *f, const c3f_draw *d) { for (int i = 0; i < f->nd; i++) if (f->d[i].vs == d->vs && f->d[i].fs == d->fs && f->d[i].occ == d->occ) return &f->d[i]; return NULL; }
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
    char t[1600]; int odd = 0; g_c3f_events++;
    VKLOG("[c3fade] flash %d: presents %llu>%llu>%llu, light %.1f>%.1f>%.1f, draws %d>%d>%d", g_c3f_events, (unsigned long long)a->n, (unsigned long long)x->n, (unsigned long long)c->n, a->light, x->light, c->light, a->nd, x->nd, c->nd);
    c3v_report(a, "before"); c3v_report(x, "DARK"); c3v_report(c, "after");
    for (int i = 0; i < a->nd; i++) if (!c3f_same(x, &a->d[i])) { odd++; VKLOG("[c3fade]   draw %d vs %016llx fs %016llx of the frame before is MISSING", i, (unsigned long long)a->d[i].vs, (unsigned long long)a->d[i].fs); }
    for (int i = 0; i < x->nd; i++) {
        const c3f_draw *d = &x->d[i], *p = c3f_same(a, d), *q = c3f_same(c, d); char who[96]; snprintf(who, sizeof who, "draw %d pass %d vs %016llx fs %016llx", i, d->pass, (unsigned long long)d->vs, (unsigned long long)d->fs);
        int video = 0; for (int j = 0; j < d->nt; j++) video |= (d->t[j].w == 1280 && d->t[j].h == 720) || (d->t[j].w == 640 && d->t[j].h == 360);
        if (video) { int k = 0; for (int j = 0; j < d->nt && k < 1400; j++) { const c3f_tex *o = &d->t[j]; k += snprintf(t + k, sizeof t - (size_t)k, " t%d #%d %ux%u %p copied %d/%d (%d before, %d after)", o->slot, o->id, o->w, o->h, o->im, o->copies, c3f_copies(x, o->im), c3f_copies(a, o->im), c3f_copies(c, o->im)); }
            VKLOG("[c3fade]   video %s:%s   (copied: before this draw / in the present; in the presents beside it)", who, t); }
        if (!p || !q) { odd++; VKLOG("[c3fade]   %s: not in the frame %s", who, !p ? "before" : "after"); continue; }
        if (p->state == q->state && d->state != p->state) { odd++; VKLOG("[c3fade]   %s: pipeline state %016llx>%016llx", who, (unsigned long long)p->state, (unsigned long long)d->state); }
        if (!memcmp(p->vp, q->vp, sizeof p->vp) && memcmp(p->vp, d->vp, sizeof p->vp)) { odd++; VKLOG("[c3fade]   %s: viewport %g,%g,%g,%g", who, d->vp[0], d->vp[1], d->vp[2], d->vp[3]); }
        for (int j = 0; j < d->nt && j < p->nt && j < q->nt; j++) if (p->t[j].id == q->t[j].id && d->t[j].id != p->t[j].id) { odd++; VKLOG("[c3fade]   %s: texture %d is #%d %ux%u, not #%d %ux%u", who, d->t[j].slot, d->t[j].id, d->t[j].w, d->t[j].h, p->t[j].id, p->t[j].w, p->t[j].h); }
        for (int j = 0; j < d->nu; j++) { const c3f_ubo *u = &d->u[j];
            if (j >= p->nu || j >= q->nu || p->u[j].st != u->st || p->u[j].reg != u->reg || q->u[j].st != u->st || q->u[j].reg != u->reg) continue;
            if (u->late || p->u[j].late || q->u[j].late) VKLOG("[c3fade]   %s: %s c%d changed after the replay (words %u>%u>%u)", who, u->st ? "fragment" : "vertex", u->reg, p->u[j].late, u->late, q->u[j].late);
            uint32_t n = u->nw < 12 ? u->nw : 12;   /* the bound ranges run on into other draws' bytes: past 48 bytes it was all noise (log 104426) */ if (p->u[j].nw < n) n = p->u[j].nw; if (q->u[j].nw < n) n = q->u[j].nw;
            int h = c3f_words(t, sizeof t, p->u[j].w, u->w, q->u[j].w, n); if (h) { odd++; VKLOG("[c3fade]   %s: %s c%d, %d words:%s", who, u->st ? "fragment" : "vertex", u->reg, h, t); } }
    }
    if (!odd) VKLOG("[c3fade]   nothing stands out in the dark frame: the same constants (first 48 bytes), textures and state");
}
void c3_fade_present(uint64_t n, double light) {   // the present's end, its picture measured (light < 0: not read)
    if (!c3f_on()) return;
    c3f_frame *f = &g_c3f[g_c3f_at]; f->n = n; f->light = f->nd > 0 && f->nd <= C3F_DRAWS ? light : -1;
    static uint32_t now[C3F_WORDS];
    if (f->light >= 0) for (int i = 0; i < f->nd; i++) for (int j = 0; j < f->d[i].nu; j++) { c3f_ubo *u = &f->d[i].u[j];
        if (c3f_read(u->addr, u->nw * 4, now)) for (uint32_t k = 0; k < u->nw; k++) u->late += now[k] != u->w[k]; }
    // judged two presents later: x dark, a before it, c the first light one after
    const c3f_frame *c2 = f, *c1 = &g_c3f[(g_c3f_at + C3F_RING - 1) % C3F_RING], *x = &g_c3f[(g_c3f_at + C3F_RING - 2) % C3F_RING], *a = &g_c3f[(g_c3f_at + C3F_RING - 3) % C3F_RING];
    if (n > 3 && a->n == n - 3 && x->n == n - 2 && c1->n == n - 1 && a->light > 8 && x->light >= 0 && c1->light >= 0 && c2->light >= 0) {
        double lim = x->light / 0.95; if (a->light > lim && (c1->light > lim || c2->light > lim)) c3f_report(a, x, c1->light > lim ? c1 : c2); }
    static double sum; static int k; if (f->light >= 0) { sum += f->light; if (++k == 600) { VKLOG("[c3fade] up to present %llu: 600 presents watched, average light %.1f, flashes so far %d", (unsigned long long)n, sum / k, g_c3f_events); sum = 0; k = 0; } }
    g_c3f_at = (g_c3f_at + 1) % C3F_RING; g_c3f[g_c3f_at].nd = g_c3f[g_c3f_at].ncp = 0; g_c3v_nfr[g_c3f_at] = 0; g_c3f[g_c3f_at].n = 0; g_c3f[g_c3f_at].light = -1;
}
