// nx2arm-c3 (black flashes, DM_C3_DRVTEST=1 with DM_C3_FADELOG=1): one run that compares the driver's modes on the menu, by itself. Included by gfx_vk_c3_fade.inc, whose frames it reads;
// gfx_vk_c3_drv.c tells the driver. Why: after a level the menu's dark frames come at the same offsets with the same light in every run (docs/c3/black-flash-investigation.md), with the
// same data, so something decides them that a draw's inputs do not show. What it does, by what is on the screen:
//   the game (more draws than C3F_DRAWS): the driver's own choice, as always; loading and other plain screens: sysmem, so that it is in force when the menu opens (LRZ stays on there:
//   a level makes its depth buffers while it loads)
//   a menu with its videos: C3T_OPEN presents of C3T_CLEAN (20 flashes are known to fall there with the driver's own choice), then each mode of C3T_MODE for C3T_BLOCK presents,
//   C3T_CYCLES times, then C3T_CLEAN for good. In the modes' turns a present darker than usual is not shown (the last picture stays up): the modes may flash a lot
// In the log: [c3mode] a line per turn with the light of each present; [c3vd] a line per present of the opening and of two modes: all that was bound for the two videos' draws
int c3_drv_test(void) __attribute__((weak)); int c3_drv_set(const char *flags) __attribute__((weak)); void c3_drv_log(void) __attribute__((weak)); double mtl_gpu_ms(uint64_t f);
#define C3T_CLEAN "sysmem,nolrz"
enum { C3T_OPEN = 150, C3T_BLOCK = 60, C3T_CYCLES = 2, C3T_RECORDS = 620, C3T_AFTER = 12 };
static const struct { const char *name, *flags; int ours, record; } C3T_MODE[] = {
    {"the driver's own choice", "", 0, 1}, {"gmem", "gmem", 0, 1}, {"sysmem", "sysmem", 0, 0}, {"gmem,nobin", "gmem,nobin", 0, 0}, {"nolrz", "nolrz", 0, 0}, {"gmem,nolrz", "gmem,nolrz", 0, 0},
    {"sysmem,flushall,syncdraw", "sysmem,flushall,syncdraw", 0, 0}, {"gmem,flushall,syncdraw", "gmem,flushall,syncdraw", 0, 0}, {"the driver's own choice, our caches off", "", 1, 0},
    {"gmem, loads and stores one at a time", "gmem,noconcurrentresolves,noconcurrentunresolves,3d_load", 0, 0}};   // (a gmem turn never after another: the usual light is kept from the turns between)
enum { C3T_MODES = sizeof C3T_MODE / sizeof *C3T_MODE, C3T_TURNS = C3T_MODES * C3T_CYCLES };
static struct { int scene, gone, turn, turns, after, n, len, hide, hidden, rec, recs, ngpu; const char *name; uint64_t from, last; double ref, gpu; float l[C3T_OPEN]; } g_c3t;   // scene: 1 the game, 2 a plain screen, 3 the menu; turn: 1 in a mode's turn
static int c3t_on(void) { return c3_drv_test && c3_drv_set && c3_drv_test(); }
static int c3t_busy(void) { return c3t_on() && (g_c3t.turns < C3T_TURNS || g_c3t.turn); }   // the flash log goes on whatever it found, until every mode had its turns
int c3_fade_hide(void) { return g_c3t.hide; }   // mtl_present: this present is not to be shown
static void c3t_flags(const char *flags, int ours) {
    static int was; c3_drv_set(flags); if (ours == was) return;
    was = ours; const char *v = ours ? "1" : "0"; setenv("DM_VK_X_NOBC", v, 1); setenv("DM_VK_X_NOSETMEMO", v, 1); setenv("DM_VK_X_NOSETC", v, 1); setenv("DM_VK_X_NODRVC", v, 1);
}
static void c3t_close(void) {   // the turn's line: how many presents were darker than the ones beside them, and every light
    int n = g_c3t.n, fl = 0, low = 0; g_c3t.n = 0; g_c3t.turn = 0; if (n < 3 || !g_c3t.name) return;
    const float *l = g_c3t.l; double sum = 0, mn = 1e9; char t[C3T_OPEN * 5 + 8]; int k = 0; t[0] = 0;
    for (int i = 0; i < n; i++) { sum += l[i]; if (l[i] < mn) mn = l[i]; low += g_c3t.ref > 0 && l[i] < 0.95 * g_c3t.ref; k += snprintf(t + k, sizeof t - (size_t)k, " %.0f", l[i]);
        if (i && i + 1 < n && l[i - 1] > 8) { double lim = l[i] / 0.95; fl += l[i - 1] > lim && (l[i + 1] > lim || (i + 2 < n && l[i + 2] > lim)); } }
    VKLOG("[c3mode] %s: presents %llu-%llu (%d): %d FLASHES, %d under the usual light %.1f; light %.1f on average, %.1f at the lowest; GPU %.2f ms |%s", g_c3t.name, (unsigned long long)g_c3t.from,
          (unsigned long long)g_c3t.last, n, fl, low, g_c3t.ref, sum / n, mn, g_c3t.ngpu ? g_c3t.gpu / g_c3t.ngpu : 0.0, t);
}
static void c3t_start(const char *name, const char *flags, int ours, int len, int record) {
    c3t_close(); c3t_flags(flags, ours); g_c3t.name = name; g_c3t.len = len; g_c3t.rec = record; g_c3t.ngpu = 0; g_c3t.gpu = 0;
}
static void c3t_next(void) {   // the turn after the one that just ended (the menu is still up)
    if (g_c3t.turns < C3T_TURNS) {
        if (!g_c3t.turns) VKLOG("[c3mode] the modes' turns start: %d presents each, %d times; dark presents are not shown meanwhile", C3T_BLOCK, C3T_CYCLES);
        int m = g_c3t.turns % C3T_MODES, first = g_c3t.turns < C3T_MODES; g_c3t.turns++; c3t_start(C3T_MODE[m].name, C3T_MODE[m].flags, C3T_MODE[m].ours, C3T_BLOCK, C3T_MODE[m].record && first); g_c3t.turn = 1; return; }
    if (!g_c3t.after++) { c3t_close(); VKLOG("[c3mode] every mode had its turns: the menu stays with %s from here, every present shown", C3T_CLEAN); }
    if (g_c3t.after <= C3T_AFTER) c3t_start("after the test, " C3T_CLEAN, C3T_CLEAN, 0, C3T_OPEN, 0); else { c3t_close(); g_c3t.name = NULL; g_c3t.len = C3T_OPEN; }
}
static const c3f_rng *c3t_rng(const c3f_draw *d, int st) { for (int i = 0; i < d->nr; i++) if (d->r[i].st == st) return &d->r[i]; return NULL; }
static uint32_t c3t_hash(const c3f_rng *r, uint32_t n) { uint32_t h = 2166136261u; if (!r) return 0; for (uint32_t i = 0; i < r->nw && i < n; i++) h = (h ^ r->w[i]) * 16777619u; return h; }
static void c3t_record(const c3f_frame *x) {   // (called two presents later: the frame's GPU time is in by then)
    char t[2200]; int k = snprintf(t, sizeof t, "[c3vd] %llu light %.1f gpu %.2f draws %d passes %d", (unsigned long long)x->n, x->light, mtl_gpu_ms(x->gf), x->nd, x->passes);
    for (int i = 0; i < x->nd && k < (int)sizeof t - 620; i++) { const c3f_draw *d = &x->d[i]; if (!d->video) continue;
        const c3f_rng *v = c3t_rng(d, 0), *f = c3t_rng(d, 1), *vx = c3t_rng(d, C3F_VTX), *ix = c3t_rng(d, C3F_IDX);
        k += snprintf(t + k, sizeof t - (size_t)k, " | #%d pass %d pipe %x sets %x %x v %llx/%x f %llx/%x x %llx/%x i %llx n %u offs", i, d->pass, d->pipe, d->set[0], d->set[1], v ? (unsigned long long)v->addr : 0ull, v ? v->nw * 4 : 0,
                      f ? (unsigned long long)f->addr : 0ull, f ? f->nw * 4 : 0, vx ? (unsigned long long)vx->addr : 0ull, vx ? vx->nw * 4 : 0, ix ? (unsigned long long)ix->addr : 0ull, d->x[22]);
        for (uint32_t j = 0; j < d->ndofs && j < 8; j++) k += snprintf(t + k, sizeof t - (size_t)k, " %x", d->dofs[j]);
        k += snprintf(t + k, sizeof t - (size_t)k, " hash v %x f %x x %x i %x tex", c3t_hash(v, 12), c3t_hash(f, 12), c3t_hash(vx, 64), c3t_hash(ix, 64));
        for (int j = 0; j < d->nt && j < 4; j++) k += snprintf(t + k, sizeof t - (size_t)k, " %d", d->t[j].id);
        k += snprintf(t + k, sizeof t - (size_t)k, " fade"); for (uint32_t j = 0; f && j < 12 && j < f->nw; j++) { float y; memcpy(&y, &f->w[j], 4); k += snprintf(t + k, sizeof t - (size_t)k, " %.4g", y); } }
    g_c3t.recs++; VKLOG("%s", t);
}
static void c3t_step(uint64_t n, const c3f_frame *f, const c3f_frame *x) {   // a present's end; x: the frame two presents before
    g_c3t.hide = 0; if (!c3t_on()) return;
    static unsigned calls; if (++calls % 128 == 8 && c3_drv_log) c3_drv_log();
    int big = f->nd > C3F_DRAWS, v = 0; for (int i = 0; !big && f->light >= 0 && i < f->nd; i++) v += f->d[i].video;
    if (g_c3t.scene == 3 && g_c3t.rec && g_c3t.recs < C3T_RECORDS && x->n && x->n + 2 == n && x->n >= g_c3t.from && x->light >= 0) c3t_record(x);
    if (big) { if (g_c3t.scene != 1) { c3t_close(); g_c3t.scene = 1; c3t_flags("", 0); } return; }
    if (!v) { if (g_c3t.scene == 3 && ++g_c3t.gone < 10) return;   // (a present or two without its videos is still the menu)
        if (g_c3t.scene != 2) { c3t_close(); g_c3t.scene = 2; c3t_flags("sysmem", 0); } return; }
    g_c3t.gone = 0; if (g_c3t.scene != 3) { g_c3t.scene = 3; g_c3t.ref = 0; c3t_start("the menu opens, " C3T_CLEAN, C3T_CLEAN, 0, C3T_OPEN, 1); }
    if (!g_c3t.n) g_c3t.from = n; g_c3t.last = n; g_c3t.l[g_c3t.n++] = (float)f->light;
    double g = x->n ? mtl_gpu_ms(x->gf) : -1; if (g > 0 && x->n >= g_c3t.from) { g_c3t.gpu += g; g_c3t.ngpu++; }
    if (g_c3t.ref > 0 && f->light >= 0.95 * g_c3t.ref) { g_c3t.ref += (f->light - g_c3t.ref) * 0.1; g_c3t.hidden = 0; }
    else if (g_c3t.ref > 0 && g_c3t.turn) { if (++g_c3t.hidden <= 45) g_c3t.hide = 1; else if (g_c3t.hidden > 90) { g_c3t.ref = f->light; g_c3t.hidden = 0; } }   // (longer than a turn: another page of the menu, darker as it is)
    if (g_c3t.n < g_c3t.len) return;
    if (!g_c3t.turn) { float s[31]; int m = 0; for (int i = g_c3t.n - 31; i < g_c3t.n; i++) { float y = g_c3t.l[i]; int j = m++; while (j > 0 && s[j - 1] > y) { s[j] = s[j - 1]; j--; } s[j] = y; } g_c3t.ref = s[15]; }   // the usual light: the middle one of the last 31
    c3t_next();
}
