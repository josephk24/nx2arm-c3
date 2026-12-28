// Multi-module loading (playing the role of Horizon's rtld): mapping, claiming thread slots, gate registration, cross-module relocation, take-over by name, segment permissions.
// The code area (original text and patch area) is set to read-only+execute as soon as it is copied in, and from then on the loader only writes data: on iOS these two blocks must be embedded as is as signed code segments.
#include "dm.h"
#include "dm_pacing.h"   // the frame-pacing policy
#include <strings.h>
#include <TargetConditionals.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include "hle.h"

module_t g_mod[MAX_MOD];
int g_nmod;
// Stable module addresses live in g_mod; lookup order follows activation, including unload/reload.
static module_t *g_loaded[MAX_MOD]; static int g_nloaded;
static pthread_rwlock_t g_modules_mu = PTHREAD_RWLOCK_INITIALIZER;
pthread_key_t g_key18, g_keytls, g_keytlr, g_keygate;
enum { KEY_K18, KEY_KTLS, KEY_KTLR, KEY_KGATE, KEY_N };

uint64_t resolve_import(module_t *m, const char *name);
int hle_implements(const char *name);
void gate_register(uint64_t ret_addr, const char *kind, int arg, uint64_t orig);

static pthread_key_t key_value(unsigned i) {
    switch (i) {
    case KEY_K18: return g_key18; case KEY_KTLS: return g_keytls; case KEY_KTLR: return g_keytlr;
    default: return g_keygate;
    }
}
#if defined(__APPLE__) || defined(DM_TSD_APPLE)
static void create_keys(void) {
    if (pthread_key_create(&g_key18, NULL) || pthread_key_create(&g_keytls, NULL) ||
        pthread_key_create(&g_keytlr, NULL) || pthread_key_create(&g_keygate, NULL)) die("cannot create the host key");
    LOG("key numbers K18=%lu KTLS=%lu KTLR=%lu KGATE=%lu", g_key18, g_keytls, g_keytlr, g_keygate);
}

// K slot check: the pthread TSD layout is fixed, slot = tpidrro_el0 + 8*key
static void tsd_check(void) {
    pthread_setspecific(g_key18, (void *)0x1234);
    uint64_t base; __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(base));
    uint64_t off = *(uint64_t *)(g_mod[0].base + g_mod[0].key_page_off + g_mod[0].key_idx[KEY_K18] * 8);
    if (((uint64_t *)(base & ~7ull))[off / 8] != 0x1234) die("TSD layout mismatch");
    pthread_setspecific(g_key18, 0);
}
#elif defined(DM_TSD_LINUX)
// Linux (glibc): the same shape as Android's TLS_SLOT_APP block — every thread that runs guest
// code owns a replica of the guest's TLS layout, as the loader's initial-exec array
// __thread dm_slots[512] (static TLS: every pthread has it at tp + a fixed per-process offset,
// computed at startup). The rewritten sites compute their base as tpidr_el0 + that offset
// (install_tpbase bakes it into each site's ADDI imm12 at load), and the key page holds plain
// key*8 offsets — so both the key-mediated slots and the SDK's cached-base fixed-offset slots
// (e.g. the current-thread record at +104) land in dm_slots, never in glibc's own TCB fields.
__thread uint64_t dm_slots[512];
// DM_TRACETLS: log the moment a thread's TLS area (KTLS) or thread-object (KTLR) changes -- the guest's
// `msr tpidr_el0` rewrites land here, and an area switch the game makes on one platform but not the
// other is exactly the kind of divergence the boot comparison hunts for
static int g_tsd_trace = -1;
void dm_tsd_set_traced(int k, uint64_t v) {
    if (g_tsd_trace < 0) g_tsd_trace = !!getenv("DM_TRACETLS");
    int hot = g_tsd_trace && (k == 2 || k == 3);
    uint64_t oldv = dm_slots[k];
    dm_slots[k] = v;
    if (hot && oldv != v) { uint32_t thr_cur_handle(void); LOG("[tls] thr=%#x slot%d %#llx -> %#llx", thr_cur_handle(), k, (unsigned long long)oldv, (unsigned long long)v); }
}
uint64_t dm_tsd_get_traced(int k) { return dm_slots[k]; }
static uint64_t **tp_now(void) { uint64_t **tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp)); return tp; }
static unsigned long g_slot_off;
static void create_keys(void) {
    uint64_t tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    g_slot_off = (unsigned long)((uint8_t *)dm_slots - (uint8_t *)tp);
    g_key18 = 1; g_keytls = 2; g_keytlr = 3; g_keygate = 4;
    LOG("guest TLS replica in the loader's IE-TLS array: slot_off=%lu (512 slots), K18=1 KTLS=2 KTLR=3 KGATE=4", g_slot_off);
}
// Bake the IE-TLS slot offset into every site's tp base ("mrs xt, tpidr_el0; addi xt, xt, #0"), while
// the text is still writable: after it, xt = &dm_slots[0] = the replica array, the linux equivalent of
// android's TLS_SLOT_APP block pointer. The addressing contract the three sides share: a site reaches
// dm_slots[key] as [tp + slot_off + key*8] (key page), the host's dm_tsd_set/get as dm_slots[key], and
// tsd_check verifies the same arithmetic through tp.
static void install_tpbase(module_t *m) {
    for (unsigned i = 0; i < m->ntpbase; i++) {
        uint32_t *w = (uint32_t *)(m->base + m->tpbase[i]);
        if ((*w >> 22) != 0x244 || ((*w >> 10) & 0xFFF)) die("%s: tp base site %u is not a zero-imm addi", m->name, i);
        *w = (*w & ~0x3FFC00u) | ((unsigned)(g_slot_off & 0xFFF) << 10);
    }
    if (m->ntpbase) {
        uint32_t w = *(uint32_t *)(m->base + m->tpbase[0]);
        LOG("%s: tp base baked into %u sites (slot_off=%lu); site[0] = %#llx = addi x%d, x%d, #%llu",
            m->name, m->ntpbase, g_slot_off, (unsigned long long)w, (w >> 0) & 31, (w >> 5) & 31, (unsigned long long)((w >> 10) & 0xFFF));
    }
    if (m->ntpbase) __builtin___clear_cache((char *)(m->base + m->tpbase[0]), (char *)(m->base + m->tpbase[m->ntpbase - 1] + 4));
    LOG("%s: tp base baked into %u sites (slot_off=%lu)", m->name, m->ntpbase, g_slot_off);
}
// K slot check: the slot the rewritten code reads (base + key*8, base = tp + slot_off) is the one dm_tsd_set wrote
static void tsd_check(void) {
    dm_tsd_set(g_key18, (void *)0x1234);
    uint64_t off = *(uint64_t *)(g_mod[0].base + g_mod[0].key_page_off + g_mod[0].key_idx[KEY_K18] * 8);
    if (*(uint64_t *)((uint8_t *)tp_now() + g_slot_off + off) != 0x1234) die("guest thread slot layout mismatch");
    dm_tsd_set(g_key18, 0);
}
#else
// Android: bionic owns tpidr_el0 (its TLS) and 64-bit tasks read 0 from tpidrro_el0. Each thread that runs guest code gets a block of slots whose address
// sits in bionic's TLS_SLOT_APP (tpidr_el0[2], reserved for app use); the "keys" are indices 1..4 into it (0 stays unused: the loader takes a 0 key page
// entry as a missing key), and the rewriter (DM_TARGET=android) reads a slot as tpidr_el0[2] + key page entry. The block is freed when the thread exits.
#define TLS_SLOT_APP 2
#define TSD_SLOTS 8
static pthread_key_t g_tsd_free;
static uint64_t **tp_now(void) { uint64_t **tp; __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp)); return tp; }
static void tsd_block_free(void *b) { uint64_t **tp = tp_now(); if (tp[TLS_SLOT_APP] == b) tp[TLS_SLOT_APP] = NULL; free(b); }
static uint64_t *tsd_block(void) {
    uint64_t **tp = tp_now(), *b = tp[TLS_SLOT_APP];
    if (!b) {
        if (!(b = calloc(TSD_SLOTS, sizeof *b))) die("guest thread slot block allocation failed");
        tp[TLS_SLOT_APP] = b; pthread_setspecific(g_tsd_free, b);
    }
    return b;
}
void dm_tsd_set(pthread_key_t k, const void *v) { tsd_block()[k] = (uint64_t)(uintptr_t)v; }
void *dm_tsd_get(pthread_key_t k) { return (void *)(uintptr_t)tsd_block()[k]; }
static void create_keys(void) {
    if (pthread_key_create(&g_tsd_free, tsd_block_free)) die("cannot create the slot block key");
    uint64_t **tp = tp_now();
    if (tp[TLS_SLOT_APP]) die("bionic's TLS_SLOT_APP is already in use on this thread (%p): the guest thread slots cannot live there", (void *)tp[TLS_SLOT_APP]);
    g_key18 = 1; g_keytls = 2; g_keytlr = 3; g_keygate = 4;
    LOG("guest thread slots in TLS_SLOT_APP blocks: K18=%lu KTLS=%lu KTLR=%lu KGATE=%lu", (unsigned long)g_key18, (unsigned long)g_keytls, (unsigned long)g_keytlr, (unsigned long)g_keygate);
}
// K slot check: the slot the rewritten code reads (tpidr_el0[2] + the key page entry) is the one dm_tsd_set wrote
static void tsd_check(void) {
    dm_tsd_set(g_key18, (void *)0x1234);
    uint64_t off = *(uint64_t *)(g_mod[0].base + g_mod[0].key_page_off + g_mod[0].key_idx[KEY_K18] * 8);
    if (*(uint64_t *)((uint8_t *)tp_now()[TLS_SLOT_APP] + off) != 0x1234) die("guest thread slot layout mismatch");
    dm_tsd_set(g_key18, 0);
}
#endif

static void build_symhash(module_t *m);
static void parse_dynamic(module_t *m) {
    uint32_t mod0 = *(uint32_t *)(m->base + 4);
    if (memcmp(m->base + mod0, "MOD0", 4)) die("%s: no MOD0", m->name);
    m->dyn = (const Elf64_Dyn *)(m->base + mod0 + *(int32_t *)(m->base + mod0 + 4));
    for (const Elf64_Dyn *d = m->dyn; d->d_tag; d++) switch (d->d_tag) {
        case DT_SYMTAB: m->symtab = (const Elf64_Sym *)(m->base + d->d_un.d_ptr); break;
        case DT_STRTAB: m->strtab = (const char *)(m->base + d->d_un.d_ptr); break;
        case DT_INIT: m->init = d->d_un.d_ptr; break;
        case DT_FINI: m->fini = d->d_un.d_ptr; break;
        case DT_INIT_ARRAY: m->init_array = d->d_un.d_ptr; break;
        case DT_INIT_ARRAYSZ: m->init_arraysz = d->d_un.d_val; break;
    }
    m->nsym = (unsigned)(((const uint8_t *)m->strtab - (const uint8_t *)m->symtab) / sizeof(Elf64_Sym));
    build_symhash(m);
}

static void *module_sym_linear(module_t *m, const char *name) {
    for (unsigned i = 1; i < m->nsym; i++) {
        const Elf64_Sym *s = &m->symtab[i];
        if (s->st_shndx && !strcmp(m->strtab + s->st_name, name)) return m->base + s->st_value;
    }
    return NULL;
}
// Symbol name hash table: inserted in ascending index order, not overwritten if the same name is already there ⇒ lookup results are identical, entry by entry, to a linear scan (the first defined symbol with that name).
// Of the 91–99 ms of ① host loading, relocation + forced take-over took 77–86 ms, mainly because every by-name relocation scanned the symbol tables of two modules linearly
static uint32_t sym_hash(const char *s) { uint32_t h = 2166136261u; while (*s) h = (h ^ (uint8_t)*s++) * 16777619u; return h; }
static void build_symhash(module_t *m) {
    unsigned cap = 16; while (cap < m->nsym * 2) cap <<= 1;
    m->symh = calloc(cap, sizeof *m->symh); m->symh_mask = cap - 1;
    for (unsigned i = 1; i < m->nsym; i++) {
        const Elf64_Sym *s = &m->symtab[i]; if (!s->st_shndx) continue;
        const char *nm = m->strtab + s->st_name;
        for (unsigned j = sym_hash(nm) & m->symh_mask;; j = (j + 1) & m->symh_mask) {
            if (!m->symh[j]) { m->symh[j] = i; break; }
            if (!strcmp(m->strtab + m->symtab[m->symh[j]].st_name, nm)) break;   // The same name already exists with a smaller index: keep that one
        }
    }
}
static unsigned long g_symchk_n, g_symchk_bad;
void *module_sym(module_t *m, const char *name) {
    unsigned long nq; (void)nq;
    if (!m->symh) return module_sym_linear(m, name);
    void *r = NULL;
    for (unsigned j = sym_hash(name) & m->symh_mask; m->symh[j]; j = (j + 1) & m->symh_mask) {
        const Elf64_Sym *s = &m->symtab[m->symh[j]];
        if (!strcmp(m->strtab + s->st_name, name)) { r = m->base + s->st_value; break; }
    }
    static int chk = -1; if (chk < 0) chk = getenv("DM_SYMCHECK") != NULL;
    if (chk) { void *l = module_sym_linear(m, name); g_symchk_n++; nq = g_symchk_n;
               if (l != r) { g_symchk_bad++; LOG("[RED] DM_SYMCHECK: %s in %s hash %p ≠ linear %p", name, m->name, r, l); } }
    return r;
}
static void *loaded_sym(const char *name) {   // caller holds g_modules_mu, or is doing startup relocation before guest threads run
    for (int i = 0; i < g_nloaded; i++) { void *p = module_sym(g_loaded[i], name); if (p) return p; }
    return NULL;
}
void *guest_sym(const char *name) {
    pthread_rwlock_rdlock(&g_modules_mu); void *p = loaded_sym(name); pthread_rwlock_unlock(&g_modules_mu);
    return p;
}
// For modules with the patch area before the base (patch_off < 0) addresses in the patch area count too, as for modules whose patch area follows the image (crash reports, the GC pause's "in guest code" test)
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) {
        const uint8_t *b = g_mod[i].base;
        if ((const uint8_t *)p >= b && (const uint8_t *)p < b + g_mod[i].size) return &g_mod[i];
        if (g_mod[i].patch_off < 0 && (const uint8_t *)p >= b + g_mod[i].patch_off && (const uint8_t *)p < b + g_mod[i].patch_off + g_mod[i].patch_len) return &g_mod[i];
    }
    return NULL;
}

// Whether main imports a symbol whose name starts with prefix (an undefined dynamic symbol: one main calls but another module defines), for behaviour that follows what the game uses
int dm_main_imports(const char *prefix) {
    size_t n = strlen(prefix);
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        module_t *m = &g_mod[i];
        for (unsigned k = 1; k < m->nsym; k++) if (!m->symtab[k].st_shndx && !strncmp(m->strtab + m->symtab[k].st_name, prefix, n)) return 1;
    }
    return 0;
}

// SDK major version, from the version string the SDK's libraries keep in the sdk module's read-only data ("NintendoSDK_nnSdk-10_4_0"; SDK 12 spells it NintendoSdk_).
// Behaviour that follows the SDK version is decided by it (the NVN API version, the shared-font layout), not by the game profile. 0 = no sdk module or no version string
int dm_sdk_major(void) {
    static int major = -1;
    if (major >= 0) return major;
    major = 0;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "sdk")) {
        const char *b = (const char *)g_mod[i].base + g_mod[i].ro_off, *e = (const char *)g_mod[i].base + g_mod[i].key_page_off;   // read-only data, data and bss
        for (const char *p = b; (p = memmem(p, (size_t)(e - p), "_nnSdk-", 7)); p += 7)
            if (p - b >= 11 && !strncasecmp(p - 11, "NintendoSDK", 11) && p[7] >= '0' && p[7] <= '9') {
                major = atoi(p + 7); LOG("sdk: NintendoSDK nnSdk-%.12s (major %d)", p + 7, major); break; }
    }
    if (!major) LOG("[RED] sdk: no SDK version string in the sdk module; SDK-dependent behaviour takes the newer SDKs' side");
    return major;
}

// Cross-module symbol resolution: first look for a definition in the loaded modules, and only if not found hand over to HLE / stubs
static uint64_t resolve_sym(module_t *m, const char *name) {
    void *p = loaded_sym(name); if (p) return (uint64_t)p;
    return resolve_import(m, name);
}

// Forced take-over table (hle.h HLE_FORCE, the __DATA,swforce section): a hit overrides the definition inside the module
static const hle_force_ent *g_force; static unsigned g_nforce; static unsigned *g_force_hits;
static void force_init(void) {
    unsigned long sz; g_force = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &sz);
    g_nforce = g_force ? (unsigned)(sz / sizeof *g_force) : 0;
    g_force_hits = calloc(g_nforce + 1, sizeof *g_force_hits);
    for (unsigned i = 0; i < g_nforce; i++)
        for (unsigned j = i + 1; j < g_nforce; j++)
            if (!strcmp(g_force[i].name, g_force[j].name)) die("duplicate entry in the forced takeover list: %s", g_force[i].name);
}
static void *force_lookup(const char *name) {
    for (unsigned i = 0; i < g_nforce; i++)
        if (!strcmp(g_force[i].name, name)) {
            if (g_force[i].gate) { const char *e = getenv(g_force[i].gate); if (!e || !strtol(e, NULL, 0)) return NULL; }   // Gated entry, switch off: the module keeps its definition
            if (!g_force_hits[i]++ && g_flag.imports) LOG("force %s  (%s)", name, g_force[i].why);
            void *hlecount_wrap(const char *, const char *, void *); return hlecount_wrap("FORCE", name, g_force[i].fn);   // A counting stub when DM_HLECOUNT is set
        }
    return NULL;
}
// Generic host: the list serves several games, so entries a game does not reference are only noted; with DM_FORCE_STRICT=1 it still fails loudly (for checking a mistyped list)
static void force_check(void) {
    unsigned unused = 0; int strict = getenv("DM_FORCE_STRICT") != NULL;
    for (unsigned i = 0; i < g_nforce; i++)
        if (!g_force_hits[i]) { if (strict || g_flag.imports) LOG("forced takeover entry with no reference at all: %s", g_force[i].name); unused++; }
    if (unused && strict) die("forced takeover list is wrong");
    LOG("force: %u entries hit, %u not referenced by this game", g_nforce - unused, unused);
}

// Read the rewriter table header (segment boundaries, slot numbers); any row beyond the header means an old-format build output (code modified at load time), which is rejected
static void read_layout(module_t *m, const char *dir) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s.fixups.tsv", dir, m->name);
    FILE *f = fopen(path, "r");
    if (!f) die("open %s", path);
    static const char *kn[KEY_N] = {"K18", "KTLS", "KTLR", "KGATE"};
    char line[256], key[32], target[16] = "apple"; unsigned long v; unsigned seen = 0, ntb = 0;   // an output without TARGET predates the Android port: Apple
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "# TARGET", 8)) { sscanf(line + 8, "%15s", target); continue; }
        if (sscanf(line, "# %31s %lx", key, &v) != 2) die("%s: the output comes from an old rewriter; rewrite the modules again with dm/tools/patch_nso.py", path);
        if (!strcmp(key, "PATCH_OFF")) m->patch_off = strtoll(line + 2 + strlen(key), NULL, 16);   // may be negative (patch area before the base)
        else if (!strcmp(key, "IMAGE_SIZE")) m->image_size = v;
        else if (!strcmp(key, "FILE_IMAGE_LEN")) m->file_image_len = v;
        else if (!strcmp(key, "KEY_PAGE_OFF")) m->key_page_off = v;
        else if (!strcmp(key, "KEY_PAGE_SIZE")) m->key_page_size = v;
        else if (!strcmp(key, "TEXT_END")) m->text_end = v;
        else if (!strcmp(key, "RO_OFF")) m->ro_off = v;
        else if (!strcmp(key, "DATA_OFF")) m->data_off = v;
        else if (!strcmp(key, "FPS_STATE_OFF")) m->fps_state_off = v;
        else if (!strcmp(key, "BUILD_ID")) sscanf(line, "# %*s %32s", m->build_id);
        else if (!strcmp(key, "TPBASE_N")) { m->ntpbase = v; m->tpbase = malloc(sizeof *m->tpbase * (v ? v : 1)); }
        else if (!strcmp(key, "TPBASE_OFF")) { if (m->tpbase && ntb < m->ntpbase) m->tpbase[ntb++] = (int32_t)v; }   // negative for a FAR module (patch area before the base): keep the sign
        else for (int k = 0; k < KEY_N; k++) {
            size_t n = strlen(kn[k]);
            if (!strncmp(key, "KEY_", 4) && !strncmp(key + 4, kn[k], n) && !strcmp(key + 4 + n, "_IDX")) {
                m->key_idx[k] = (unsigned)strtoul(strrchr(line, '\t') + 1, 0, 10); seen |= 1u << k;
            }
        }
    }
    fclose(f);
#if defined(__APPLE__) || defined(DM_TSD_APPLE)
    static const char *const want = "apple";
#elif defined(DM_TSD_LINUX)
    static const char *const want = "linux";
#else
    static const char *const want = "android";
#endif
    if (strcmp(target, want)) die("%s: the module was rewritten for %s, this host runs on %s: rewrite it with DM_TARGET=%s dm/tools/patch_nso.py", path, target, want, want);
    if (!m->patch_off || m->key_page_off % 0x4000 || m->key_page_size != 0x4000 || seen != (1u << KEY_N) - 1)
        die("%s: the output comes from an old rewriter; rewrite the modules again with dm/tools/patch_nso.py", path);
#ifdef DM_TSD_LINUX
    if (!m->ntpbase) die("%s: the output comes from an old rewriter (no TPBASE sites); rewrite the modules again with DM_TARGET=linux dm/tools/patch_nso.py", path);
#endif
    if (m->patch_off < 0 && (!m->image_size || !m->file_image_len || m->file_image_len % 0x4000 || m->patch_off % 0x4000 || m->key_page_off + m->key_page_size > m->image_size))
        die("%s: patch area before the base, but IMAGE_SIZE / FILE_IMAGE_LEN missing or wrong", path);
}

// Frame step state (the page after the key page, read-write; layout in patch_nso.py FRAME_STEP): the rewriter's stubs step the game by the host's whole vsyncs capped at this
// target, 0 = the game's own interval logic. The profile's fps_target, overridden by DM_FPS_TARGET (0, 30 or 60); the graphics layer decides the steps and paces presents
// (hle_nvn.c fstep_tick)
uint8_t *dm_fps_state;
static const char *g_fps_mod;   // the module holding the state page (for the log)
static void install_fps_state(module_t *m) {
    if (m->fps_state_off + 0x40 > m->size || m->fps_state_off < m->key_page_off + m->key_page_size) die("%s: frame step state page out of range", m->name);
    dm_fps_state = m->base + m->fps_state_off; g_fps_mod = m->name;
}
// The settings in the state page, written when the game starts (main.c, after host loading): on iOS the loading runs at app launch, before the launcher has set DM_FPS_TARGET and
// DM_RENDER_SCALE (Launcher.swift), and nothing reads the page before the game runs
void dm_fps_state_apply(void) {
    dm_pacing_log();   // every game's pacing policy, in one line (dm_pacing.c); main.c calls this once the switches are set
    if (!dm_fps_state) return;
    const char *src; int t = dm_pacing_target(&src);   // dm_pacing.c
    float f = (float)t; memcpy(dm_fps_state, &f, sizeof f);
    // Render scale of the 3D views (the stubs at Tears of the Kingdom's main+0xd5cc0, Breath of the Wild's main+0x1266880): 1.0 keeps the game's own size and dynamic resolution;
    // another factor fixes the size at that fraction (DM_RENDER_SCALE, 0.5 to 1.0). Independent of the frame step: written at target 0 too
    const char *rs = getenv("DM_RENDER_SCALE"); float sc = 1.0f;
    if (rs) { char *end; sc = strtof(rs, &end); if (end == rs || *end || !(sc >= 0.5f && sc <= 1.0f)) { LOG("[RED] DM_RENDER_SCALE=%s: must be 0.5 to 1.0; keeping the game's size", rs); sc = 1.0f; } else LOG("%s: 3D views rendered at %.2f of the game's size (DM_RENDER_SCALE)", g_fps_mod, sc); }
    memcpy(dm_fps_state + 0x10, &sc, sizeof sc);
    char cap[32]; snprintf(cap, sizeof cap, ", capped at %d fps", t);
    LOG("%s: frame step %s%s (%s)", g_fps_mod, !t ? "as the game sets it" : "in whole vsyncs decided by the host", t ? cap : "", src);
}
static void install_key_page(module_t *m) {
    if (m->key_page_off + m->key_page_size > m->size) die("%s: key page out of range", m->name);
    uint64_t *page = (uint64_t *)(m->base + m->key_page_off);
    memset(page, 0, m->key_page_size);
#ifdef DM_TSD_LINUX
    install_tpbase(m);   // the text is still writable here
#endif
    for (unsigned i = 0; i < KEY_N; i++) page[m->key_idx[i]] = (uint64_t)key_value(i) * 8;   // 偏移 = key*8：key 槽与 SDK 固定偏移槽同落 dm_slots 复刻块
    for (int k = 0; k < KEY_N; k++) if (!page[m->key_idx[k]]) die("%s: key page entry %d is 0 (host key not created) -- the game would read TSD slot 0", m->name, k);
    if (mprotect(m->base + m->key_page_off, m->key_page_size, PROT_READ)) die("%s key page mprotect", m->name);
    if (m->fps_state_off) install_fps_state(m);
}

static void register_gates(module_t *m, const char *dir) {
    char path[1024], line[256]; snprintf(path, sizeof path, "%s/%s.gates.tsv", dir, m->name);
    FILE *f = fopen(path, "r");
    int ng = 0;
    if (f) {
        unsigned long ret, orig; char kind[16]; int arg;
        while (fgets(line, sizeof line, f))
            if (sscanf(line, "%lx %15s %d %lx", &ret, kind, &arg, &orig) == 4) { gate_register((uint64_t)m->base + ret, kind, arg, orig); ng++; }
        fclose(f);
    }
    LOG("%s: gates %d patch_off %#llx keys %lu/%lu/%lu/%lu", m->name, ng, m->patch_off, g_key18, g_keytls, g_keytlr, g_keygate);
}

// The places a cheat must not write: the rewriter changed them or hooked them. It leaves three tables: sites.tsv (the
// sites it rewrote or recognized: the svc gates, the branches it fixed, the jump tables, the spin waits, the windows it
// filled), cuts.tsv (the words it cut out) and obs.tsv (the observation gates: the instruction whose place it took with
// a jump to its own stub - those sites are not in sites.tsv, the rewriter keeps them apart). The stubs themselves live
// in the patch area, which is refused as well. The list is sorted by offset so a lookup is a binary search
static void avoid_add(module_t *m, uint32_t off, uint32_t len) {
    if (!len) return;
    dm_avoid_t *a = realloc(m->avoid, sizeof *a * (size_t)(m->n_avoid + 1));
    if (!a) die("%s: out of memory for the avoid list", m->name);
    m->avoid = a; a[m->n_avoid].off = off; a[m->n_avoid].len = len; m->n_avoid++;
}
static int avoid_cmp(const void *x, const void *y) {
    uint32_t a = ((const dm_avoid_t *)x)->off, b = ((const dm_avoid_t *)y)->off;
    return a < b ? -1 : a > b ? 1 : 0;
}
static void read_avoid(module_t *m, const char *dir) {
    char path[1024], line[512];
    snprintf(path, sizeof path, "%s/%s.sites.tsv", dir, m->name);
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            unsigned long off = 0; char kind[16] = "";
            if (sscanf(line, "%lx %15s", &off, kind) != 2) continue;
            if (!strcmp(kind, "W")) {   // a window it filled: start \t W \t end
                unsigned long end = 0;
                if (sscanf(line, "%*lx %*s %lx", &end) == 1 && end > off) avoid_add(m, (uint32_t)off, (uint32_t)(end - off));
                continue;
            }
            avoid_add(m, (uint32_t)off, 4);
            if (kind[0] == 'J' || kind[0] == 'T' || kind[0] == 'S') {
                // the rest of the row: the addresses of the rewriter's own stubs and the back edges it rewrote
                int col = 0; char *save = NULL;
                for (char *tok = strtok_r(line, " \t\n", &save); tok; tok = strtok_r(NULL, " \t\n", &save)) {
                    if (col++ < 2) continue;
                    unsigned long a = strtoul(tok, NULL, 16);
                    if (a) avoid_add(m, (uint32_t)a, 4);
                }
            }
        }
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/%s.cuts.tsv", dir, m->name);
    f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            unsigned long off = 0; char orig[64] = "";
            if (sscanf(line, "%lx %63s", &off, orig) != 2) continue;
            avoid_add(m, (uint32_t)off, (uint32_t)(strlen(orig) / 2));
        }
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/%s.obs.tsv", dir, m->name);
    f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {   // offset 	 original id 	 original word 	 why
            unsigned long off = 0;
            if (sscanf(line, "%lx", &off) != 1) continue;
            avoid_add(m, (uint32_t)off, 4);
        }
        fclose(f);
    }
    if (m->n_avoid) qsort(m->avoid, (size_t)m->n_avoid, sizeof *m->avoid, avoid_cmp);
    LOG("%s: %d places a cheat must not write (the rewriter's own words and sites)", m->name, m->n_avoid);
}

// Does the range [off, off+len) touch a place the rewriter changed or hooked?
int dm_module_avoided(module_t *m, uint64_t off, uint64_t len) {
    int lo = 0, hi = m->n_avoid;
    while (lo < hi) {   // the first range that ends after off
        int mid = (lo + hi) / 2;
        if ((uint64_t)m->avoid[mid].off + m->avoid[mid].len <= off) lo = mid + 1; else hi = mid;
    }
    return lo < m->n_avoid && (uint64_t)m->avoid[lo].off < off + len;
}

// DT_RELR (from SDK 20; all three modules of The Legend of Zelda: Breath of the Wild 1.9.0 have it): a compact table of relative relocations with the addend in the slot (*slot += base).
// Each 8-byte entry: even = a new start offset (relocate it, the pointer moves to the next slot); odd = a bitmap whose bits 1-63 stand for the 63 slots after the pointer, which then moves on by 63 slots.
// Without it main's GOT and vtables hold module offsets (main's RELA keeps only symbol relocations)
static unsigned relr_apply(module_t *m, uint64_t relr, uint64_t relrsz, uint64_t delta) {
    const uint64_t *e = (const uint64_t *)(m->base + relr); uint64_t *where = NULL; unsigned n = 0;
    for (uint64_t i = 0; i < relrsz / 8; i++) {
        uint64_t v = e[i];
        if (!(v & 1)) { where = (uint64_t *)(m->base + v); *where++ += delta; n++; continue; }
        if (!where) die("%s: DT_RELR bitmap entry with no start before it", m->name);
        for (unsigned b = 0; (v >>= 1); b++) if (v & 1) { where[b] += delta; n++; }
        where += 63;
    }
    return n;
}

// The address a symbol relocation of module m binds to, as Horizon's rtld would with the modules loaded now (forced take-over, then the loaded modules in load order, then HLE / stub).
// *other: the module's own definition was taken over by an earlier module's; *weak0: an undefined weak symbol nothing defines, bound to 0
static uint64_t bind_sym(module_t *m, const Elf64_Sym *s, int *other, int *weak0) {
    uint64_t v = (uint64_t)force_lookup(m->strtab + s->st_name);
    *other = *weak0 = 0;
    // Symbols the module defines itself are also looked up globally in load order (the ELF default; Horizon's rtld does the same): the definition of an earlier-loaded module overrides a later one; only local / non-default visibility binds to itself.
    // Engage's main defines its own operator new / delete (Unity's memory manager) and sdk has a copy too (forwarding to malloc / free): previously sdk bound its own delete,
    // so blocks from main's new were freed by sdk's libc++ string code into the SDK heap, and CentralHeap::Free reported NotNMallocPtr
    if (!v && s->st_shndx) {
        uint64_t self = (uint64_t)m->base + s->st_value;
        v = ELF64_ST_BIND(s->st_info) == STB_LOCAL || ELF64_ST_VISIBILITY(s->st_other) != STV_DEFAULT ? self : resolve_sym(m, m->strtab + s->st_name);
        if (!v) v = self;
        *other = v != self;
    }
    // An undefined weak symbol that no module defines and the host does not implement is 0, as Horizon's rtld binds it: the code tests its address before calling it.
    // Octopath Traveler 0's main imports the thread_local init function _ZTHN13LowLevelTasks5FTask10ActiveTaskE weakly; a named stub made it look defined and the game called it
    const char *nm = m->strtab + s->st_name;
    *weak0 = !v && !s->st_shndx && ELF64_ST_BIND(s->st_info) == STB_WEAK && !loaded_sym(nm) && !hle_implements(nm);
    if (!v && !*weak0) v = resolve_sym(m, nm);
    return v;
}

typedef struct { const Elf64_Rela *tab[2]; uint64_t n[2]; uint64_t relr, relrsz; } relocs_t;
static relocs_t relocs_of(const module_t *m) {
    uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0; relocs_t r = {0};
    for (const Elf64_Dyn *d = m->dyn; d->d_tag; d++) switch (d->d_tag) {
        case DT_RELA: rela = d->d_un.d_ptr; break;
        case DT_RELASZ: relasz = d->d_un.d_val; break;
        case DT_JMPREL: jmprel = d->d_un.d_ptr; break;
        case DT_PLTRELSZ: pltsz = d->d_un.d_val; break;
        case DT_RELR: r.relr = d->d_un.d_ptr; break;
        case DT_RELRSZ: r.relrsz = d->d_un.d_val; break;
    }
    r.tab[0] = (const Elf64_Rela *)(m->base + rela); r.tab[1] = (const Elf64_Rela *)(m->base + jmprel);
    r.n[0] = relasz / sizeof(Elf64_Rela); r.n[1] = pltsz / sizeof(Elf64_Rela);
    return r;
}

static void relocate(module_t *m) {
    relocs_t rl = relocs_of(m);
    int cnt[3] = {0}, nint = 0, nweak0 = 0;
    unsigned nrelr = rl.relr ? relr_apply(m, rl.relr, rl.relrsz, (uint64_t)m->base) : 0;
    for (int t = 0; t < 2; t++)
        for (uint64_t i = 0; i < rl.n[t]; i++) {
            const Elf64_Rela *r = &rl.tab[t][i];
            uint64_t *where = (uint64_t *)(m->base + r->r_offset);
            unsigned type = ELF64_R_TYPE(r->r_info), si = ELF64_R_SYM(r->r_info);
            if (type == R_AARCH64_RELATIVE) { *where = (uint64_t)m->base + r->r_addend; cnt[0]++; continue; }
            const Elf64_Sym *s = &m->symtab[si]; int other, weak0;
            uint64_t v = bind_sym(m, s, &other, &weak0);
            if (other && nint++ < 8) LOG("%s: %s bound to an earlier module's definition (%s)", m->name, m->strtab + s->st_name, module_of((void *)v) ? module_of((void *)v)->name : "?");
            if (weak0 && nweak0++ < 8) LOG("%s: undefined weak %s bound to 0", m->name, m->strtab + s->st_name);
            if (type == R_AARCH64_JUMP_SLOT) { *where = v; cnt[2]++; }
            else { *where = v + r->r_addend; cnt[1]++; }       // ABS64 / GLOB_DAT
        }
    if (!m->nro || m->loads <= 1)
        LOG("%s: reloc relative=%d relr=%u abs/glob=%d jump=%d%s", m->name, cnt[0], nrelr, cnt[1], cnt[2], nint ? " (some bound to an earlier module's definition)" : "");
    if (nint > 8) LOG("%s: %d bound to an earlier module's definition in all", m->name, nint);
}

// ---- NRO modules (nn::ro, hle_ro.c) ----
// A game may load modules at run time: nn::ro::LoadModule hands over an NRO image it read from its files (Super Smash Bros. Ultimate: the fighters' code, 98 NROs in data.arc, whose
// exports main imports: 1,045 lua2cpp::create_agent_* functions). iOS runs no code loaded at run time, so the NROs are rewritten offline like the other modules (dm/tools/nro_collect.py,
// patch_nso.py) and listed in <patched dir>/nro.tsv with their SHA-256. All are mapped at start (code read-only + execute from then on); none takes part in symbol lookups until the game
// loads it. A load restores the NRO's data and bss as rewritten (after the first), relocates it against the modules loaded then, in load order (Horizon's rtld does the same), and binds the
// symbol relocations of the modules loaded before it that it defines and nothing loaded defined (Horizon: BindVariables, and functions bound lazily at their first call): main's lua2cpp
// imports are stubs until then. Only data is written, so the same works with code embedded in the iOS executable. An unload binds every relocation that pointed into the NRO again
static void map_image(module_t *m, const char *dir);
static uint8_t g_refused[16][32]; static int g_nrefused;   // NROs the pack refused (online SDKs, nro.tsv rows named "refused")
int nro_refused(const uint8_t sha256[32]) {
    for (int i = 0; i < g_nrefused && i < 16; i++) if (!memcmp(g_refused[i], sha256, 32)) return 1;
    return 0;
}
static void preload_nros(const char *dir) {
    char path[1024], line[512]; snprintf(path, sizeof path, "%s/nro.tsv", dir);
    const char *off = getenv("DM_NRO");
    if (off && !atoi(off)) { LOG("NRO: loading off (DM_NRO=0): every LoadModule fails"); return; }
    FILE *f = fopen(path, "r");
    if (!f) return;
    int n0 = g_nmod; size_t data = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        char name[16], hex[65]; unsigned size;
        if (sscanf(line, "%15s %64s %u", name, hex, &size) != 3 || strlen(hex) != 64) die("%s: bad row %s", path, line);
        if (!strcmp(name, "refused")) {   // an online SDK the pack left out (dm/tools/nro_collect.py ONLINE_SDKS): LoadModule refuses its hash
            if (g_nrefused < (int)(sizeof g_refused / sizeof *g_refused)) for (int k = 0; k < 32; k++) sscanf(hex + 2 * k, "%2hhx", &g_refused[g_nrefused][k]);
            g_nrefused++; continue;
        }
        if (g_nmod >= MAX_MOD) die("%s: more NROs than module slots (MAX_MOD %d)", path, MAX_MOD);
        module_t *m = &g_mod[g_nmod];
        strlcpy(m->name, name, sizeof m->name); m->nro = 1; m->nro_size = size;
        for (int k = 0; k < 32; k++) sscanf(hex + 2 * k, "%2hhx", &m->sha256[k]);
        read_layout(m, dir); map_image(m, dir); parse_dynamic(m); register_gates(m, dir); read_avoid(m, dir);
        m->pristine_len = m->key_page_off - m->data_off;
        if (!(m->pristine = malloc(m->pristine_len))) die("%s: pristine data copy", m->name);
        memcpy(m->pristine, m->base + m->data_off, m->pristine_len); data += m->pristine_len;
        g_nmod++;
    }
    fclose(f);
    LOG("NRO: %d modules mapped (%s), loaded when the game asks; data and bss kept as rewritten %.1f MB", g_nmod - n0, path, data / 1048576.0);
}

module_t *nro_find(const uint8_t sha256[32]) {
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].nro && !memcmp(g_mod[i].sha256, sha256, 32)) return &g_mod[i];
    return NULL;
}

// Bind the symbol relocations of module k again: those whose symbol nm defines (load) or whose slot points into nm (unload). Returns how many changed
static unsigned rebind(module_t *k, module_t *nm, int load) {
    relocs_t rl = relocs_of(k); unsigned n = 0;
    uint64_t lo = (uint64_t)nm->base, hi = lo + nm->size;
    for (int t = 0; t < 2; t++)
        for (uint64_t i = 0; i < rl.n[t]; i++) {
            const Elf64_Rela *r = &rl.tab[t][i];
            unsigned type = ELF64_R_TYPE(r->r_info);
            if (type == R_AARCH64_RELATIVE) continue;
            const Elf64_Sym *s = &k->symtab[ELF64_R_SYM(r->r_info)];
            uint64_t *where = (uint64_t *)(k->base + r->r_offset), add = type == R_AARCH64_JUMP_SLOT ? 0 : (uint64_t)r->r_addend, cur = *where - add;
            if (load ? s->st_shndx || !module_sym(nm, k->strtab + s->st_name) : !(cur >= lo && cur < hi)) continue;
            int other, weak0; uint64_t v = bind_sym(k, s, &other, &weak0);
            if (v != cur) { *where = v + add; n++; }
        }
    return n;
}

void nro_load(module_t *m) {
    pthread_rwlock_wrlock(&g_modules_mu);
    if (m->loads) memcpy(m->base + m->data_off, m->pristine, m->pristine_len);
    m->loads++; m->loaded = 1; g_loaded[g_nloaded++] = m;
    relocate(m);
    unsigned n = 0;
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].loaded && &g_mod[i] != m) n += rebind(&g_mod[i], m, 1);
    pthread_rwlock_unlock(&g_modules_mu);
    LOG("NRO %s loaded (load %u, base %p): %u imports of the modules loaded before bound to it", m->name, m->loads, m->base, n);
}

void nro_unload(module_t *m) {
    pthread_rwlock_wrlock(&g_modules_mu);
    m->loaded = 0;
    for (int i = 0; i < g_nloaded; i++) if (g_loaded[i] == m) { memmove(g_loaded + i, g_loaded + i + 1, (size_t)(--g_nloaded - i) * sizeof *g_loaded); break; }
    unsigned n = 0;
    for (int i = 0; i < g_nmod; i++) if (g_mod[i].loaded) n += rebind(&g_mod[i], m, 0);
    pthread_rwlock_unlock(&g_modules_mu);
    LOG("NRO %s unloaded: %u imports that pointed into it bound again", m->name, n);
}

// DM_LOADHASH=1 (diagnostics): after loading, output an address-independent sha256 per module, to prove that the load results of "early start / no early start" are byte-identical.
// Module base addresses and host ASLR differ every run, and only the values of the relocation slots change with them: copy the image and, using the same relocation table, replace every slot with an address-independent token --
// RELATIVE → (0, addend); symbol target falls in some module → (1 + module number, offset within the module); otherwise (host forced take-over / host symbol) → (name FNV, addend); all other bytes as is.
#include <CommonCrypto/CommonDigest.h>
void loader_hash_log(void) {
    if (!getenv("DM_LOADHASH")) return;
    for (int k = 0; k < g_nmod; k++) {
        module_t *m = &g_mod[k];
        uint8_t *cp = malloc(m->size); memcpy(cp, m->base, m->size);
        uint64_t rela = 0, relasz = 0, jmprel = 0, pltsz = 0, relr = 0, relrsz = 0;
        for (const Elf64_Dyn *d = m->dyn; d->d_tag; d++) switch (d->d_tag) {
            case DT_RELA: rela = d->d_un.d_ptr; break; case DT_RELASZ: relasz = d->d_un.d_val; break;
            case DT_JMPREL: jmprel = d->d_un.d_ptr; break; case DT_PLTRELSZ: pltsz = d->d_un.d_val; break;
            case DT_RELR: relr = d->d_un.d_ptr; break; case DT_RELRSZ: relrsz = d->d_un.d_val; break;
        }
        // DT_RELR slots: subtracting the base makes them address-independent (done on the copy, reusing relr_apply's walk)
        if (relr) { uint8_t *b = m->base; m->base = cp; relr_apply(m, relr, relrsz, -(uint64_t)b); m->base = b; }
        const Elf64_Rela *tabs[2] = {(const Elf64_Rela *)(m->base + rela), (const Elf64_Rela *)(m->base + jmprel)};
        uint64_t sizes[2] = {relasz, pltsz}; unsigned nslot = 0;
        for (int t = 0; t < 2; t++)
            for (uint64_t i = 0; i < sizes[t] / sizeof(Elf64_Rela); i++) {
                const Elf64_Rela *r = &tabs[t][i]; uint64_t tok[1] = {0};
                if (ELF64_R_TYPE(r->r_info) != R_AARCH64_RELATIVE) {
                    uint64_t v = *(const uint64_t *)(m->base + r->r_offset); int hit = 0;
                    for (int j = 0; j < g_nmod; j++) if (v >= (uint64_t)g_mod[j].base && v < (uint64_t)g_mod[j].base + g_mod[j].size) { tok[0] = 1 + j; hit = 1; break; }
                    if (!hit) { const char *nm = m->strtab + m->symtab[ELF64_R_SYM(r->r_info)].st_name; uint64_t h = 0xcbf29ce484222325ull;
                                for (; *nm; nm++) h = (h ^ (uint8_t)*nm) * 0x100000001b3ull; tok[0] = h | 1ull << 63; }
                }
                memcpy(cp + r->r_offset, &tok[0], 8);                // The 8 slot bytes are replaced by the token head; the token tail is appended below in slot order
                nslot++;
            }
        CC_SHA256_CTX c; CC_SHA256_Init(&c); CC_SHA256_Update(&c, cp, (CC_LONG)m->size);
        for (int t = 0; t < 2; t++)                                // Token tails (addend / offset) are appended in slot order, and together with the slot head uniquely determine the slot value
            for (uint64_t i = 0; i < sizes[t] / sizeof(Elf64_Rela); i++) {
                const Elf64_Rela *r = &tabs[t][i]; uint64_t tail = (uint64_t)r->r_addend;
                if (ELF64_R_TYPE(r->r_info) != R_AARCH64_RELATIVE) {
                    uint64_t v = *(const uint64_t *)(m->base + r->r_offset);
                    for (int j = 0; j < g_nmod; j++) if (v >= (uint64_t)g_mod[j].base && v < (uint64_t)g_mod[j].base + g_mod[j].size) { tail = v - (uint64_t)g_mod[j].base; break; }
                }
                CC_SHA256_Update(&c, &tail, 8);
            }
        uint8_t d[32]; CC_SHA256_Final(d, &c); free(cp);
        char hx[65]; for (int i = 0; i < 32; i++) sprintf(hx + 2 * i, "%02x", d[i]);
        LOG("DM_LOADHASH %s size %#zx relocation slots %u sha256 %s", m->name, m->size, nslot, hx);
    }
}

#if TARGET_OS_IPHONE
// iOS does not allow code loaded at run time to execute, and Apple allows an executable only one segment with execute permission (ITMS-90999): the image is compiled into this executable by dm/ios/tools/gen_embed.py --
// the two code blocks (original text, patch area) are sections in __TEXT, and W (the rest of ro + data + bss) is a separate RW segment. The three blocks are not adjacent in the file; here one contiguous address range is reserved,
// and they are vm_remap'ed back at their original relative positions: code pages with copy=FALSE (sharing the same signed pages with __TEXT, r-x), W with copy=TRUE (copy-on-write, paged only when used).
// The run-time layout is byte-identical to the original image. Remapping signed pages to a new address and then executing them on iOS is exactly what libffi's trampoline table (FFI_EXEC_TRAMPOLINE_TABLE) does
#include <mach/mach.h>
static void remap_at(module_t *m, vm_address_t to, const void *from, unsigned long size, boolean_t copy, vm_prot_t need) {
    vm_address_t a = to; vm_prot_t cur = 0, max = 0;
    kern_return_t kr = vm_remap(mach_task_self(), &a, size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(), (vm_address_t)from, copy, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS || a != to) die("%s vm_remap %p → %#lx (%#lx bytes) failed: %d", m->name, from, (unsigned long)to, size, kr);
    if ((cur & need) != need) die("%s permissions after vm_remap %#x, missing %#x", m->name, cur, need);
}
#define IMAGE_MH (&_mh_execute_header)
// The NRO modules (loader.c "NRO modules") are packed instead of getting sections of their own: a Mach-O file has at most 255 sections, and Super Smash Bros. Ultimate's 98 NROs would
// take 294. gen_embed.py puts their pieces one after another, each 16K aligned, in __TEXT,__dm_nro_x0 / __DM_NRO_W,__img / __TEXT,__dm_nro_x1, and __DATA,__dm_nro_tab lists them:
// 32 bytes of name, then the offset and length of its x0, W and x1 pieces in their sections (u64 each). A module name never holds an underscore, so these names meet no module's
typedef struct { char name[32]; uint64_t off[3][2]; } nro_ent;
static int nro_pieces(const char *name, const uint8_t **x0, unsigned long *z0, const uint8_t **w, unsigned long *zw, const uint8_t **x1, unsigned long *z1) {
    unsigned long zt, s0, sw, s1;
    const nro_ent *t = (const nro_ent *)getsectiondata(IMAGE_MH, "__DATA", "__dm_nro_tab", &zt);
    const uint8_t *b0 = getsectiondata(IMAGE_MH, "__TEXT", "__dm_nro_x0", &s0), *bw = getsectiondata(IMAGE_MH, "__DM_NRO_W", "__img", &sw), *b1 = getsectiondata(IMAGE_MH, "__TEXT", "__dm_nro_x1", &s1);
    if (!t || !b0 || !bw || !b1) return 0;
    for (unsigned long i = 0; i < zt / sizeof *t; i++) if (!strncmp(t[i].name, name, sizeof t[i].name)) {
        *x0 = b0 + t[i].off[0][0]; *z0 = t[i].off[0][1]; *w = bw + t[i].off[1][0]; *zw = t[i].off[1][1]; *x1 = b1 + t[i].off[2][0]; *z1 = t[i].off[2][1];
        return 1;
    }
    return 0;
}
static void map_image(module_t *m, const char *dir) {
    (void)dir;
    char sx0[17], sx1[17], dm[17]; snprintf(sx0, sizeof sx0, "__dm%sx0", m->name); snprintf(sx1, sizeof sx1, "__dm%sx1", m->name); snprintf(dm, sizeof dm, "__DM%sW", m->name);
    unsigned long z0 = 0, zw = 0, z1 = 0;
    const uint8_t *x0 = NULL, *w = NULL, *x1 = NULL;
    if (m->nro) { if (!nro_pieces(m->name, &x0, &z0, &w, &zw, &x1, &z1)) die("NRO %s: not in the embedded NRO table (__DATA,__dm_nro_tab)", m->name); }
    else { x0 = getsectiondata(IMAGE_MH, "__TEXT", sx0, &z0); w = getsectiondata(IMAGE_MH, dm, "__img", &zw); x1 = getsectiondata(IMAGE_MH, "__TEXT", sx1, &z1); }
    if (!x0 || !w || !x1) die("embedded sections %s / %s / %s missing", sx0, dm, sx1);
    // Patch area before the base (patch_off < 0): W ends at the end of data (FILE_IMAGE_LEN); bss and the key page are zero pages from vm_allocate and are not in the executable
    int front = m->patch_off < 0;
    if (z0 + zw != (front ? m->file_image_len : (uint64_t)m->patch_off) || (z0 & 0x3FFF) || (zw & 0x3FFF) || (z1 & 0x3FFF) || ((uintptr_t)x0 & 0x3FFF) || ((uintptr_t)w & 0x3FFF) || ((uintptr_t)x1 & 0x3FFF))
        die("%s embedded section layout mismatch (x0 %#lx w %#lx x1 %#lx, PATCH_OFF %#llx)", m->name, z0, zw, z1, (unsigned long long)m->patch_off);
    m->size = front ? m->image_size : m->patch_off + z1;
    uint64_t pre = front ? (uint64_t)-m->patch_off : 0;
    if (front) m->patch_len = z1;
    vm_address_t base = 0;
    if (vm_allocate(mach_task_self(), &base, pre + m->size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS) die("%s failed to reserve %#llx bytes of address space", m->name, (unsigned long long)(pre + m->size));
    base += pre;
    remap_at(m, base, x0, z0, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    remap_at(m, base + z0, w, zw, TRUE, VM_PROT_READ | VM_PROT_WRITE);
    remap_at(m, base + m->patch_off, x1, z1, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    m->code_end = z0;   // the whole text segment is the code here (and it is signed: it cannot be written at all)
    m->base = (uint8_t *)base; install_key_page(m);
}
#else
static uint8_t *slurp(const char *path, size_t *n) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("open %s", path);
    struct stat st; fstat(fd, &st);
    uint8_t *p = malloc(st.st_size);
    if (read(fd, p, st.st_size) != st.st_size) die("read %s", path);
    close(fd); *n = st.st_size; return p;
}

// Seal the code area immediately after copying into anonymous pages (16 KB pages): [0, text_end) and the patch area are read-only+execute, and from then on any write to the code area crashes on the spot;
// what lies between (ro and data on the same page can only go together) is writable

// Readable zero pages behind each module's image, in the same mapping (Android only). A game may read a little past its own image: The Legend of Zelda: Link's
// Awakening's main reads a byte of table[0xFFFF] (88-byte records, an index of -1 for "none") from its camera's constructor at the first frame, 4.2 MB past the end
// of the image. Where that lands is whatever the allocator put there: inside a big heap block it read garbage and went on, in a gap it faulted (SIGSEGV at main+0x1c180,
// about half of the launches, as the addresses are random). The slack holds the read to zeros. It is address space only (zero pages cost nothing until touched)
#if defined(__ANDROID__) || defined(DM_TSD_LINUX)
#define MODULE_SLACK (16ull << 20)
static void module_slack(module_t *m) { if (mprotect(m->base + m->size, MODULE_SLACK, PROT_READ)) die("%s mprotect slack", m->name); }
#else
#define MODULE_SLACK 0ull
static void module_slack(module_t *m) { (void)m; }
#endif

void dm_x18_module(module_t *m) __attribute__((weak));   // android/x18_native.c: the rewriter's x18 stubs, while the code is still writable
static void map_image(module_t *m, const char *dir) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s.patched.bin", dir, m->name);
    LOG("module %s loads from %s", m->name, path);
    size_t sz; uint8_t *raw = slurp(path, &sz);
    if (m->patch_off < 0) {
        // Patch area before the base: file = the first part of the image (text + ro + data) + patch area; bss and the key page are anonymous zero pages. The gap from the patch area's end to the base is left inaccessible (PROT_NONE)
        uint64_t pre = (uint64_t)-m->patch_off, fl = m->file_image_len;
        if (sz < fl) die("%s is shorter than FILE_IMAGE_LEN %#llx", path, (unsigned long long)fl);
        m->size = m->image_size; m->patch_len = (sz - fl + 0x3FFF) & ~0x3FFFull;
        if (m->patch_len > pre) die("%s patch area of %#llx bytes does not fit in the %#llx before the base", path, (unsigned long long)m->patch_len, (unsigned long long)pre);
        uint8_t *a = mmap(NULL, pre + m->size + MODULE_SLACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (a == MAP_FAILED) die("%s mmap %#llx", m->name, (unsigned long long)(pre + m->size));
        m->base = a + pre; module_slack(m);
        memcpy(m->base, raw, fl); memcpy(a, raw + fl, sz - fl); free(raw); install_key_page(m);
        if (dm_x18_module) dm_x18_module(m);
        uint64_t rx = (m->text_end + 0x3FFF) & ~0x3FFFull;
        if (mprotect(m->base, rx, PROT_READ | PROT_EXEC)) die("%s mprotect text", m->name);
        if (mprotect(a, m->patch_len, PROT_READ | PROT_EXEC)) die("%s mprotect patch", m->name);
        if (pre > m->patch_len && mprotect(a + m->patch_len, pre - m->patch_len, PROT_NONE)) die("%s mprotect gap", m->name);
        return;
    }
    m->size = (sz + 0x3FFF) & ~0x3FFFull;
    m->base = mmap(NULL, m->size + MODULE_SLACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m->base == MAP_FAILED) die("%s mmap", m->name);
    module_slack(m);
    memcpy(m->base, raw, sz); free(raw); install_key_page(m);
    if (dm_x18_module) dm_x18_module(m);
    uint64_t rx = (m->text_end + 0x3FFF) & ~0x3FFFull;
    if (mprotect(m->base, rx, PROT_READ | PROT_EXEC)) die("%s mprotect text", m->name);
    m->code_end = rx;   // the sealed code area: a cheat that writes there needs the host's help (the write bit, the instruction cache)
    uint64_t po = m->patch_off & ~0x3FFFull;
    if (mprotect(m->base + po, m->size - po, PROT_READ | PROT_EXEC)) die("%s mprotect patch", m->name);
}
#endif

// A cheat that writes the game's code: the host opens the write bit on the pages it needs, writes, and flushes the
// instruction cache so the other cores run the new code. The execution bit never goes off: a thread that is executing
// there would fault (SIGSEGV) and take the game down with it
#if TARGET_OS_IPHONE
// iOS: the image sits in the app's signed __TEXT and is remapped read+execute: it cannot be made writable, so a cheat
// that writes the game's code is refused there
int dm_module_code_write(module_t *m, uint64_t off, const void *src, size_t len) { (void)m; (void)off; (void)src; (void)len; return 0; }
#else
int dm_module_code_write(module_t *m, uint64_t off, const void *src, size_t len) {
    size_t ps = (size_t)sysconf(_SC_PAGESIZE);
    if (!ps) return 0;
    uint64_t lo = off & ~(uint64_t)(ps - 1), hi = (off + len + ps - 1) & ~(uint64_t)(ps - 1);
    if (hi - lo > m->size) return 0;
    // the write bit goes on (the execution bit stays on the whole time), the write happens, and the pages go back to
    // read+execute: the kernel flushes the instruction cache of a page whose protection changes (the other cores need
    // that), and the sequence below flushes this core's
    if (mprotect(m->base + lo, (size_t)(hi - lo), PROT_READ | PROT_WRITE | PROT_EXEC)) return 0;
    memcpy(m->base + off, src, len);
    __builtin___clear_cache((char *)m->base + lo, (char *)m->base + hi);
    mprotect(m->base + lo, (size_t)(hi - lo), PROT_READ | PROT_EXEC);
    return 1;
}
#endif

// A write into a module: the code area needs the host's help (the write bit, the instruction cache), the rest is a
// plain copy (the data area is writable). 1 = written, 0 = refused
int dm_module_write(module_t *m, uint64_t off, const void *src, size_t len) {
    if (!len || off + len > m->size) return 0;
    if (off < m->code_end) return dm_module_code_write(m, off, src, len);
    memcpy(m->base + off, src, len);
    return 1;
}

// ---- patch-c3hint (NxBridge, Crysis 3 Remastered 1.3.0): tasti che si accendono quando il gioco li chiede ----
// main+0x19caf10 is the game's "key name -> button icon" function (it compares x0 with pad_cross, xi_a, nx_b ... nx_y): the HUD calls it for
// each button prompt it shows. With DM_C3_HINT=1 the loader writes an observation gate there at run time (no Port): the first 4 words of the
// prologue go to a host stub that enters the common gate (_dm_gate via thread slot KGATE, like patch_nso.py's site_obs), runs those 4 words and
// jumps back. The callback only reads x0 (the key name) and the caller's return address, and marks that button as "asked for" with a time.
static volatile int64_t g_c3h_t[24]; static uint64_t g_c3h_base; static volatile int g_c3h_n;
static volatile int64_t g_c3h_press[24];   // (c3lamp1) forward: the press time of each button (defined again below)
// (patch-c3hint6) per button, what the game's last request for it was: g_c3h_hold = an action only "on hold" (CryEngine activation flags: 1 press,
// 2 release, 4 hold; itemPickup / skip_cutscene = 0x4), g_c3h_take = an interaction (use, itemPickup): drawn with a green halo
static volatile uint8_t g_c3h_hold[24]; static volatile uint32_t g_c3h_take;
// (patch-c3use3) g_c3h_lasty: the prompt widget's last button request (UpdateActionButton) was Y for use / pickup;
// g_c3v_on / g_c3v_t: the interaction prompt shown or not, as CHUD_Interactive::Update decides it each frame (-1: never seen), and when
int dm_c3_ammo(int *clip, int *size, int *reserve, int *weapon);   // (below) 1: known, the weapon's id in *weapon
static volatile int64_t g_c3h_stopt, g_c3h_spect;   // (c3mitra1) when the game last asked for Y to let a mounted gun go (0: Y's last request was another), and for R3
static volatile int g_c3v_gun; static volatile int64_t g_c3v_gunt;   // (c3mitra2) the message on screen is a heavy gun's: 1 tear it off or let it go (mounted), 2 let it go; since when
static volatile int g_c3h_lasty, g_c3v_on = -1; static volatile int64_t g_c3v_t;
static volatile int g_c3v_nano;   // the message on screen is night vision's own (switch it on or off)
static volatile int g_c3v_visor;   // (c3lamp6) moved up: the visor hint is on screen
static volatile int g_c3v_notuse;   // (patch-c3use11, c3_vis_obs) the prompt on screen is a hint naming another action: no USA / PRENDI pop-up
static volatile int64_t g_c3g_last;   // (patch-c3use7) the last time the AFFERRA prompt was on screen; 0 once R3 is pressed
// (patch-c3use8) the prompt's target is a person: the shown entry's class name at +0x490 is "Human" (log 05/12 15:24: "use" on Human 3755 = afferra una persona);
// g_c3g_key: the AFFERRA pop-up's button, 1 = R3 ("special", uccisione silenziosa), 2 = Y ("use" on a Human, afferra)
static volatile int g_c3v_human, g_c3g_key;
static volatile int g_c3v_bombmsg;   // (c3bomba1) the written hint on screen is about the grenade / explosives
#define C3_SILENT_POP_DEFAULT 0   // (c3silenzio2) 0: the melee key (played and liked by the user), 1: the hand
static int c3h_bit(const char *k) {
    static const char *nm[] = {"nx_a","nx_b","nx_x","nx_y","nx_l3","nx_r3","nx_l","nx_r","nx_zl","nx_zr","nx_start","nx_select","nx_left","nx_up","nx_right","nx_down"};
    for (int i = 0; i < 16; i++) if (!strcmp(k, nm[i])) return i;   // = the DM_BTN_* bit order (dm_input.h)
    return -1;
}
// ---- patch-c3ctx1 (NxBridge): pads by context. From the log of 05/12 17:28 (patch-c3ctx0):
//  - a legend menu (the suit's, others): UpdateActionButton asks menu_confirm / menu_back (+ the menu's own keys, menu_toggle_*_finger...) and the menu's
//    closing releases those widgets (main+0x19ca700 from main+0x1b8f240/258);
//  - the weapon menu (− held): menu_toggle_barrel / bottom / scope / ammo, closed by the release of those widgets (from main+0x1b87288/2a0);
//  - a film or a loading screen: skip_cutscene / skip_loadingscreen; the in-game HUD's update (CHUD_Interactive::Update) stops meanwhile and resumes after;
//  - the pause menu: the HUD's update stops with nothing asked;  - death: respawn (Y).
// dm_c3_ctx_mask: the gamepad's buttons to show (DM_BTN bits; ~0 = the whole pad, as before). DM_C3_CTX=0 turns it off
enum { C3X_GAME, C3X_PAUSE, C3X_LEGEND, C3X_WEAPON, C3X_FILM, C3X_DEATH };
int dm_c3_ctx_set(void);
static volatile int64_t g_c3h_re[24];   // (c3lampre1) a key pressed while its written hint was on screen: when the game had asked for it. The hint still there 3 s later: the action was not done, the key blinks again
static volatile int64_t g_c3v_hack_t;   // (c3lucch1) when the prompt on screen last was the hacking's
static volatile int g_c3x_legend, g_c3x_weapon, g_c3x_film, g_c3x_death, g_c3x_nw; static volatile uint32_t g_c3x_keys;
static volatile uint64_t g_c3x_w[24]; static volatile int64_t g_c3x_film_t;
static volatile int g_c3x_fkind;   // (patch-c3load1) 1 a loading screen (skip_loadingscreen), 2 a film (skip_cutscene)
static volatile int64_t g_c3x_skipcut_t;   // (patch-c3load3) the last skip_cutscene request: an in-engine film keeps the game's HUD running (log 234916, 681 s), so its pad is the game's
// (patch-c3ctx3) while nx2Arm's menu is open (the game held, its HUD stopped) the context stays as it was: g_c3x_frozen; the last one computed: g_c3x_ctx, g_c3x_mask
static volatile int g_c3x_frozen, g_c3x_ctx; static volatile uint32_t g_c3x_mask = ~0u;
// ---- patch-c3wm1: the weapon menu's groups on our buttons. Each menu prompt (menu_toggle_scope / barrel / bottom / ammo) says which key moves which group:
// g_c3x_grp[key bit] = C3G_*. The weapon comes from CMenuWeaponCustomization::PushData (main+0x1b87de0): the name it passes to the menu's setWeapon
// (the item's vtable 0x230, x0 at main+0x1b87f18), read by a gate there; "bow" in it = the bow (LIBBRAGGIO on the barrel's key, arrows on the ammo's)
enum { C3G_SCOPE = 1, C3G_BARREL, C3G_BOTTOM, C3G_AMMO };
static volatile unsigned char g_c3x_grp[16]; static volatile int g_c3x_bow, g_c3x_wknown; static volatile uint32_t g_c3x_wgroups;   // (c3gruppi1) bit C3G_*: the groups the weapon in the menu has
static int c3_wm_grp_of(const char *act) {
    if (strncmp(act, "menu_toggle_", 12)) return 0;
    const char *g = act + 12;
    return !strcmp(g, "scope") ? C3G_SCOPE : !strcmp(g, "barrel") ? C3G_BARREL : !strcmp(g, "bottom") ? C3G_BOTTOM : !strcmp(g, "ammo") ? C3G_AMMO : 0;
}
// the drawing on our button (1 mirino, 2 canna, 3 sotto-canna, 4 proiettile, 5 freccia, 6 libbraggio: the theme's c3g_* sprites, in the group's colour)
static int c3_wm_icon(int g) { return g == C3G_SCOPE ? 1 : g == C3G_BARREL ? (g_c3x_bow ? 6 : 2) : g == C3G_BOTTOM ? 3 : g == C3G_AMMO ? (g_c3x_bow ? 5 : 4) : 0; }
static int c3_wm_opt(const char *name) { const char *e = getenv(name); return !(e && !strcmp(e, "0")); }
static int c3_wm_hidden(int g) {   // a group this weapon has not: the bow has no scope / underbarrel, the guns no ammo (DM_C3_WM_HIDE=0: all four shown)
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_WM_HIDE"); en = !(e && !strcmp(e, "0")); }   // (c3arcoxb1) the user: with the bow Y and A do nothing, and four coloured letters look like the kinds of arrow: X and B only
    if (!en || !g_c3x_wknown) return 0;
    // (c3gruppi1) the user: does the game not know which letters are in use? It does: the groups it has just listed. (c3gruppi2) the ammo's too (the SCAR and the DSG-1 have no choice of
    // ammo: B did nothing); kept for the bow, and when a group came with a name not known here (bit 0)
    if (g_c3x_wgroups > 1) return g == C3G_AMMO ? !g_c3x_bow && !(g_c3x_wgroups & (1u | 1u << C3G_AMMO)) : !(g_c3x_wgroups >> g & 1);
    return g_c3x_bow ? (g == C3G_SCOPE || g == C3G_BOTTOM) : 0;   // (patch-c3wmb1: the guns have their ammo too, the user's screenshot of the Marshall: B shown)
}
static void c3_wpn_obs(const uint64_t *regs) {
    const char *nm = (const char *)(uintptr_t)regs[0]; if (!nm) return;
    char lo[64]; int i = 0; for (; i < 63 && nm[i]; i++) lo[i] = (char)(nm[i] >= 'A' && nm[i] <= 'Z' ? nm[i] + 32 : nm[i]); lo[i] = 0;
    int bow = strstr(lo, "bow") != NULL; g_c3x_bow = bow; g_c3x_wknown = 1; g_c3x_wgroups = 0;
    static int n; if (n++ < 200) LOG("[c3grp] weapon menu: weapon '%s'%s", lo, bow ? " (the bow)" : "");
}
// (c3gruppi1) main+0x1b88394, in PushData's loop over the accessories the weapon can carry (hidden ones left out): x22 = the accessory, its group's name at [x22 + 0x48]
// ("scope", "barrel", "bottom"), what the game hands to the menu's film. It comes after the weapon's name, all within one call as the menu opens
static void c3_wgrp_obs(const uint64_t *regs) {
    if (regs[22] < 0x10000) return; const char *g = *(const char *const *)(uintptr_t)(regs[22] + 0x48); if ((uint64_t)g < 0x10000) return;
    int k = !strcasecmp(g, "scope") ? C3G_SCOPE : !strcasecmp(g, "barrel") ? C3G_BARREL : !strcasecmp(g, "bottom") ? C3G_BOTTOM : !strcasecmp(g, "ammo") ? C3G_AMMO : 0;
    static int n; const char *it = regs[29] > 0x10000 ? *(const char *const *)(uintptr_t)(regs[29] - 0xd8) : NULL; const uint8_t *e = (const uint8_t *)(uintptr_t)regs[22];   // the accessory's name, as the code around keeps it for the film
    if (n++ < 400) LOG("[c3grp] group '%.24s'%s: '%.40s' b4 %d b5 %d b6 %d b7 %d", g, k ? "" : " (not known)", (uint64_t)it >= 0x10000 ? it : "?", e[0xb4], e[0xb5], e[0xb6], e[0xb7]);
    if ((uint64_t)it >= 0x10000 && !strncmp(it, "NoAttachment", 12)) return;   // (c3gruppi3) "nothing here" alone is not a choice: the Hammer II showed Y with nothing to pick. A real accessory of the group lists it all the same
    g_c3x_wgroups |= 1u << k;
}
// The red ring of a fall or a death, and the red arcs that show where a shot came from (NewDamageIndicator, drawn at main+0x1d018e0): the game shapes them
// for its own 16:10 target, so on a 20:9 screen the ring is an oval, 1.39 times as wide as it is high. main+0x1cfee78 is the end of the HUD's layout helper
// (x22 -> x, x21 -> y, x20 -> width, x19 -> height, on the 800 x 600 grid that covers the whole picture; x29 = its frame). For that one caller the width
// becomes what is round on the picture's real shape, about the same centre; every other caller is left alone. DM_C3_RING=0: as the game does
int dm_c3_pic_aspect(void) __attribute__((weak));   // gfx_vk_present.c: width / height * 10000 of the picture on the screen
static void c3_ring_obs(const uint64_t *regs) {
    if (regs[29] < 0x10000) return;
    uint64_t lr = *(const uint64_t *)(uintptr_t)(regs[29] + 8) - g_c3h_base; if (lr < 0x1d01b3c || lr > 0x1d01f9c) return;
    if (regs[19] < 0x10000 || regs[20] < 0x10000 || regs[22] < 0x10000) return;
    int a = dm_c3_pic_aspect ? dm_c3_pic_aspect() : 0; if (a < 10000 || a > 40000) return;
    float *x = (float *)(uintptr_t)regs[22], *w = (float *)(uintptr_t)regs[20], h = *(const float *)(uintptr_t)regs[19], was = *w, now = h * (800.0f / 600.0f) * 10000.0f / (float)a;
    if (!(was > 0) || !(h > 0)) return;
    *x += (was - now) * 0.5f; *w = now;
    static int n; if (n++ < 3) LOG("[c3ring] the damage ring: width %.1f -> %.1f, height %.1f, picture %d.%04d", was, now, h, a / 10000, a % 10000);
}
// (patch-c3ctx5) a menu's pad that stayed: the options' legend (menu_back, menu_apply on A / B, title screen and pause) is not released through
// CControllerButtons (log 122139: from 570.9 s the legend pad stayed through the loading film, whose skip pad never came, and into play). It goes when
// a film, a loading screen or death begins, and (one opened with the HUD stopped) once the HUD has run again for 0.3 s (dm_c3_ctx_mask)
static volatile int g_c3x_leg_hud; static volatile int64_t g_c3x_leg_t;   // (c3ctx6) when the legend came
static void c3_ctx_menus_gone(const char *why) {
    if (!g_c3x_legend && !g_c3x_weapon) return;
    g_c3x_legend = g_c3x_weapon = 0; g_c3x_nw = 0; g_c3x_keys = 0;
    static int n; if (n++ < 100) LOG("[c3ctx] the menu's pad goes: %s", why);
}
// (c3auto) in a vehicle or not. In: the game's own hint as the player gets in (xi_v_accelerate; v_boost later), five times out of five in log 230658. Out: the weapon comes back in hand
// (c3_aev_obs), a hint of a player on foot, a death or a load; at the latest 4 s after Y (get out). DM_C3_CAR=0: never, the game's pad stays
static volatile int g_c3x_car; static volatile int64_t g_c3x_car_t; static volatile uint32_t g_c3x_car_keys;   // the keys its hints asked for since the player got in
static void c3_car_set(int on, const char *why) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_CAR"); en = !(e && !atoi(e)); } if (!en) return;
    if (on) g_c3x_car_t = now_ns(); if (g_c3x_car == on) return; g_c3x_car = on; g_c3x_car_keys = 0;
    static int n; if (n++ < 200) LOG("[c3car] %s (%s)", on ? "in a vehicle: its pad" : "out: the game's pad", why);
}
uint32_t dm_c3_car_keys(void);
uint32_t dm_c3_car_keys(void) { return g_c3x_car_keys; }   // front_android.c
static void c3_ctx_hint(const char *act, int b, uint64_t w) {
    if (!strncmp(act, "xi_v_", 5) || !strncmp(act, "v_", 2)) { c3_car_set(1, act); if (g_c3x_car && b >= 0 && b < 16) g_c3x_car_keys |= 1u << b; }
    else if (g_c3x_car && now_ns() - g_c3x_car_t > 700000000 && (!strcmp(act, "itemPickup") || !strcmp(act, "special") || !strcmp(act, "stopusing") || !strcmp(act, "respawn")
             || !strcmp(act, "skip_loadingscreen") || !strcmp(act, "menu_open_customizeweapon"))) c3_car_set(0, act);
    int weap = !strncmp(act, "menu_toggle_", 12) && (strstr(act, "barrel") || strstr(act, "bottom") || strstr(act, "scope") || strstr(act, "ammo"));
    if (weap && b >= 0 && b < 16) { if (!g_c3x_weapon) for (int i = 0; i < 16; i++) g_c3x_grp[i] = 0; g_c3x_grp[b] = (unsigned char)c3_wm_grp_of(act); }   // (patch-c3wm1)
    int leg = !weap && (!strcmp(act, "menu_confirm") || !strcmp(act, "menu_back") || !strcmp(act, "menu_apply") || !strncmp(act, "menu_toggle_", 12)
                        || ((g_c3x_legend || g_c3x_weapon) && !strncmp(act, "menu_", 5)));
    if (weap || leg) {
        if (weap && !g_c3x_weapon) { g_c3x_weapon = 1; g_c3x_legend = 0; g_c3x_nw = 0; g_c3x_keys = 0; }
        else if (leg && !g_c3x_legend && !g_c3x_weapon) { g_c3x_legend = 1; g_c3x_nw = 0; g_c3x_keys = 0;
            g_c3x_leg_t = now_ns();
            g_c3x_leg_hud = strcmp(act, "menu_apply") && g_c3v_on >= 0 && g_c3x_leg_t - g_c3v_t < 200000000; }   // (c3ctx6) menu_apply is never the suit's menu: in the tutorial + opens a menu with it over the running HUD, and its pad stayed in play (log 212921)
          // (patch-c3ctx5) opened over the running game (its HUD updated in the last 0.2 s: the suit's menu) or not (title, pause, options)
        if (g_c3x_nw < 24) g_c3x_w[g_c3x_nw++] = w;
        if (b >= 0) g_c3x_keys |= 1u << b;
        return;
    }
    if (!strcmp(act, "skip_cutscene")) g_c3x_skipcut_t = now_ns();
    if (!strcmp(act, "skip_cutscene") || !strcmp(act, "skip_loadingscreen")) { g_c3x_fkind = act[5] == 'l' ? 1 : 2; g_c3x_film = 1; g_c3x_film_t = now_ns(); g_c3x_death = 0; c3_ctx_menus_gone("a film or a loading screen"); return; }
    if (!strcmp(act, "respawn")) { g_c3x_death = 1; c3_ctx_menus_gone("death"); return; }
    if (strncmp(act, "menu_", 5)) g_c3x_death = 0;   // a gameplay prompt: alive again
}
// ---- patch-c3slow1: the weapon menu slows the game down (it went on in real time, choosing an arrow under fire was a mess). CryEngine's time scale, the
// console's t_Scale ("Game time scaled by this - for variable slow motion"), is CTimer+0x254: CTimer::Init (main+0x11dfba0) registers it, GetTimeScale /
// SetTimeScale are the vtable's 0x50 / 0x58 (main+0x11df6e0 / 0x11df6f0), the frame start multiplies the game's frame time by it (main+0x11df270) while the
// UI's stays real (+0x5c); gEnv->pTimer is the pointer at main+0x2d8b328 (main+0x12668a0 reads the scale through it). Nothing is written unless the object
// there has CTimer's vtable (main+0x28b1e10). Written as SetTimeScale does: its smoothing history (100 floats from +0xac) rescaled by new / old.
// DM_C3_WM_SLOW: the scale while the weapon menu is open (default 0.1; 1 or 0 = off; at least 0.02: SetTimeScale divides by the old value),
// DM_C3_WM_SLOW_MS: from the menu's first prompts to the slow-down (default 250: the weapon's raise at full speed). Back to normal when the menu's
// prompts are released, or at once when MENU ARMA lets − go (dm_c3_wm_minus from front_android.c)
static volatile int g_c3s_letgo;
static _Atomic int g_c3s_audio;   // (c3slowaudio1) 1 while the weapon menu's slow-down is on: hle_audren.c muffles the sound then (DM_C3_WM_SLOW_AUDIO=0: not)
int dm_c3_slow_audio(void) { static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_WM_SLOW_AUDIO"); en = !(e && !atoi(e)); } return en && atomic_load(&g_c3s_audio); }
static float *c3_tscale_ptr(void) {
    uint64_t b = g_c3h_base; if (!b) return NULL;
    uint64_t t = *(volatile uint64_t *)(b + 0x2d8b328);
    if (!t || *(volatile uint64_t *)t != b + 0x28b1e10) return NULL;
    return (float *)(t + 0x254);
}
static void c3_tscale_set(float *p, float v) {
    float o = *p; if (o == v) return;
    if (o > 0) { float k = v / o; volatile float *h = (volatile float *)((char *)p - 0x254 + 0xac); for (int i = 0; i < 100; i++) h[i] *= k; }
    *(volatile float *)p = v;
}
void dm_c3_wm_minus(int held);
void dm_c3_wm_minus(int held) { g_c3s_letgo = !held; }
int dm_c3_sw(int bit) __attribute__((weak));   // nx2arm-c3: front_android.c, the Crysis tab's switches (0 armour, 3 slow motion)
int dm_c3_touch(void) __attribute__((weak));   // nx2arm-c3: front_android.c, 0 while a controller is in use
float dm_c3_slow(void) __attribute__((weak));   // nx2arm-c3: front_android.c, the chosen game-time scale in the weapon menu (0 = off; settings.txt c3slow=)
static void c3_slow_tick(int ctx) {
    static int en = -1, dms; static float tgt;
    if (en < 0) { const char *e = getenv("DM_C3_WM_SLOW"); tgt = e ? (float)atof(e) : 0.1f; en = tgt > 0 && tgt < 1; if (tgt < 0.02f) tgt = 0.02f;
        e = getenv("DM_C3_WM_SLOW_MS"); dms = e && atoi(e) >= 0 ? atoi(e) : 250;
        LOG("[c3slow] weapon menu slow-down %s (DM_C3_WM_SLOW %.2f, after %d ms)", en ? "on" : "off", tgt, dms); }
    if (!en) return;
    if ((dm_c3_sw && !dm_c3_sw(3)) || (dm_c3_touch && !dm_c3_touch()) || (dm_c3_slow && !(dm_c3_slow() > 0))) ctx = -1;   // nx2arm-c3: the switch off, or a controller in use (touch-only aid): as out of the weapon menu (the game's speed back)
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; if (pthread_mutex_trylock(&mu)) return;
    static int on; static int64_t since; static float saved, mine;
    int64_t now = now_ns();
    if (ctx != C3X_WEAPON) { since = 0; g_c3s_letgo = 0; }
    else if (!since) since = now;
    static int dms_bow = -1; if (dms_bow < 0) { const char *e = getenv("DM_C3_WM_SLOW_MS_BOW"); dms_bow = e && atoi(e) >= 0 ? atoi(e) : 250; }   // (patch-c3wmb1) the bow: sooner (default 250 ms)
    int want = ctx == C3X_WEAPON && !g_c3s_letgo && now - since >= (int64_t)(g_c3x_bow ? dms_bow : dms) * 1000000;
    if (want && !on) {
        float *p = c3_tscale_ptr();
        float k = dm_c3_slow && dm_c3_slow() > 0 && dm_c3_slow() < 1 ? dm_c3_slow() : tgt; if (k < 0.02f) k = 0.02f;   // nx2arm-c3: the Crysis tab's level, live (read at each opening)
        if (p) { saved = *p; if (!(saved > 0 && saved <= 4)) saved = 1; mine = saved * k; c3_tscale_set(p, mine); on = 1; atomic_store(&g_c3s_audio, 1);
            LOG("[c3slow] weapon menu open: game time x%.2f (was x%.2f)", mine, saved); }
        else { static int n; if (n++ < 3) LOG("[c3slow] [RED] the game's timer is not where expected (main+0x2d8b328): no slow-down"); }
    } else if (!want && on) {
        float *p = c3_tscale_ptr(); float c = p ? *p : 0;
        if (p && c > mine - 0.0001f && c < mine + 0.0001f) c3_tscale_set(p, saved);   // (left alone if the game set its own scale meanwhile)
        on = 0; atomic_store(&g_c3s_audio, 0); LOG("[c3slow] weapon menu %s: game time x%.2f", g_c3s_letgo ? "let go" : "closed", p ? *p : 0.0f);
    }
    pthread_mutex_unlock(&mu);
}
static uint32_t c3_wm_hidden_keys(void) { uint32_t m = 0; for (int i = 0; i < 16; i++) if (g_c3x_grp[i] && c3_wm_hidden(g_c3x_grp[i])) m |= 1u << i; return m; }
// gfx_vk_present.c: the drawing for a pad button (its DM_BTN bit) while the weapon menu is open: 1..6 (c3_wm_icon), -1 none, 0 its own look (DM_C3_WM_ICONS=0: always)
int dm_c3_wm_group(uint32_t btn);
int dm_c3_wm_group(uint32_t btn) {
    static int en = -1; if (en < 0) en = c3_wm_opt("DM_C3_WM_ICONS");
    if (!en || g_c3x_ctx != C3X_WEAPON || !btn || (btn & (btn - 1)) || btn > 0x8000) return 0;
    int g = g_c3x_grp[__builtin_ctz(btn)]; return !g ? 0 : c3_wm_hidden(g) ? -1 : c3_wm_icon(g);   // (-1: a group this weapon has not, not drawn)
}
// (patch-c3aa1, NxBridge) Crysis 3: automatic armour, done by us (the game's AutoArmour perk works only in multiplayer, log 160401). The player's
// health in percent comes from the HUD (c3_hp_obs, log 161536: 100 -> 0 while hit, back to 100 after), the suit's mode from HUD event 59 (+0x18: 0 normal,
// 1 armour, 2 cloak; log 161536: armour on 673-680 s, cloak 681-684 s). Hit with the suit in normal mode and the health below DM_C3_AUTOARMOR percent
// (default 70, as the game's perk; 0 = off): L (armour) is pressed. Armour turned on that way goes off again (L once more) DM_C3_AUTOARMOR_OFF_MS after the
// last hit (default 3000, as the perk; 0 = it stays on). Armour or cloak turned on by the player is never touched. Only in play
void dm_c3_press(uint32_t bits, unsigned ms) __attribute__((weak));   // front_android.c: a short press on the controller path
static int g_c3aa_on = -1, g_c3aa_off_ms = 3000; static _Atomic int g_c3_suit = -1, g_c3aa_ours; static _Atomic int64_t g_c3aa_hit, g_c3aa_press;
int dm_c3_suit(void) { return atomic_load(&g_c3_suit); }   // nx2arm-c3: the suit's mode for the pad (0 normal, 1 armour, 2 cloak, -1 not known yet)
static int c3aa_enabled(void) {
    if (g_c3aa_on < 0) { const char *e = getenv("DM_C3_AUTOARMOR"); g_c3aa_on = e ? atoi(e) : 70; if (g_c3aa_on < 0 || g_c3aa_on > 100) g_c3aa_on = 70;
        e = getenv("DM_C3_AUTOARMOR_OFF_MS"); if (e) g_c3aa_off_ms = atoi(e);
        LOG("[c3aa] automatic armour: %s (below %d%% health, off %d ms after the last hit; DM_C3_AUTOARMOR, DM_C3_AUTOARMOR_OFF_MS)", g_c3aa_on ? "on" : "off", g_c3aa_on, g_c3aa_off_ms); }
    return g_c3aa_on > 0;
}
static void c3aa_suit(int mode) {   // HUD event 59
    int was = atomic_exchange(&g_c3_suit, mode); if (was == mode) return;
    static const char *const nm[] = {"normal", "armour", "cloak"}; static int n;
    if (n++ < 400) LOG("[c3aa] suit: %s%s", mode >= 0 && mode <= 2 ? nm[mode] : "?", atomic_load(&g_c3aa_ours) && mode != 1 ? " (our armour went: the player or the game changed it)" : "");
    if (mode != 1) atomic_store(&g_c3aa_ours, 0);
}
static void c3aa_health(int hp, int was) {   // the HUD's health changed (c3_hp_obs)
    if (!c3aa_enabled() || (dm_c3_sw && !dm_c3_sw(0)) || (dm_c3_touch && !dm_c3_touch()) || was < 0 || hp >= was || hp <= 0 || hp >= g_c3aa_on) return;   // (nx2arm-c3: the switch)   // a hit, alive, below the threshold
    int64_t now = now_ns(); atomic_store(&g_c3aa_hit, now);
    if (atomic_load(&g_c3_suit) != 0 || g_c3x_ctx != C3X_GAME || g_c3x_car || !dm_c3_press) return;   // (in a vehicle L is its gun)   // armour already, cloak, unknown, or not in play
    if (now - atomic_load(&g_c3aa_press) < 800000000) return;   // pressed a moment ago: wait for the suit's answer
    atomic_store(&g_c3aa_press, now); atomic_store(&g_c3aa_ours, 1); dm_c3_press(1u << 6, 120);   // L
    static int n; if (n++ < 400) LOG("[c3aa] hit, health %d%% (< %d%%): armour on", hp, g_c3aa_on);
}
static void c3aa_tick(int ctx) {   // every frame (dm_c3_ctx_mask): our armour off again after a while without hits
    if (g_c3aa_on <= 0 || g_c3aa_off_ms <= 0 || !atomic_load(&g_c3aa_ours) || atomic_load(&g_c3_suit) != 1 || ctx != C3X_GAME || g_c3x_car || !dm_c3_press) return;
    int64_t now = now_ns(); if (now - atomic_load(&g_c3aa_hit) < (int64_t)g_c3aa_off_ms * 1000000 || now - atomic_load(&g_c3aa_press) < 800000000) return;
    atomic_store(&g_c3aa_press, now); atomic_store(&g_c3aa_ours, 0); dm_c3_press(1u << 6, 120);
    static int n; if (n++ < 400) LOG("[c3aa] %d ms without hits: armour off", g_c3aa_off_ms);
}
// (c3siono1) the game's question windows (Libs/UI/Warnings.xml: invert the Y axis in the tutorial, skip the video, leave...) open over whatever runs, the
// HUD's update included: the pad stayed the game's, without the A / B they ask for. CGame (main+0x359e938) +0x368 is the WarningsManager (vtable
// main+0x290af48); +0x60..+0x68 its open windows (0x30 each: +0 the id), +0x30..+0x38 the definitions read from the xml (0x78 each: +0 the id, +8 the
// title, +0x18 / 0x28 / 0x38 / 0x48 the texts of the A / B / X / Y buttons). Gives the buttons of the open ones, 0 = none open (or none with buttons).
// DM_C3_WARN=0: off
static uint32_t c3_warn_keys(void) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_WARN"); en = !(e && !atoi(e)); }
    uint64_t b = g_c3h_base; if (!en || !b) return 0;
    uint64_t game = *(volatile uint64_t *)(b + 0x359e938); if (!game) return 0;
    uint64_t w = *(volatile uint64_t *)(game + 0x368); if (!w) return 0;
    if (*(volatile uint64_t *)w != b + 0x290af48) { static int n; if (n++ < 1) LOG("[c3siono] [RED] the warnings manager is not where expected (vtable main+%#llx)", (unsigned long long)(*(volatile uint64_t *)w - b)); return 0; }
    uint64_t o0 = *(volatile uint64_t *)(w + 0x60), o1 = *(volatile uint64_t *)(w + 0x68); static uint32_t lastid;
    if (!o0 || o1 <= o0 || (o1 - o0) % 0x30 || o1 - o0 > 8 * 0x30) { lastid = 0; return 0; }
    uint64_t d0 = *(volatile uint64_t *)(w + 0x30), d1 = *(volatile uint64_t *)(w + 0x38); if (!d0 || d1 <= d0 || (d1 - d0) % 0x78 || d1 - d0 > 1024 * 0x78) return 0;
    uint32_t keys = 0;
    for (uint64_t o = o0; o < o1; o += 0x30) {
        uint32_t id = *(volatile uint32_t *)o, k = 0;
        for (uint64_t d = d0; d < d1; d += 0x78) if (*(volatile uint32_t *)d == id) {
            for (int i = 0; i < 4; i++) { const char *t = *(const char *volatile *)(d + 0x18 + 0x10 * (unsigned)i); if (t && *t) k |= 1u << i; }
            if (id != lastid) { static int n; const char *t = *(const char *volatile *)(d + 8); if (n++ < 100) LOG("[c3siono] the game asks '%.60s': buttons %#x", t ? t : "", k); }
            break; }
        lastid = id; keys |= k;
    }
    return keys;
}
// (c3edpad1) front_android.c: the layout editor shows any of the pads, not only the one in use: the buttons each may have. -1: the one in use again
static volatile uint32_t g_c3x_ed;
void dm_c3_ctx_edit(int set);
void dm_c3_ctx_edit(int set) {   // 0 the game's, 1 the menus', 2 the weapon menu's, 3 the suit menu's (the bits: dm_c3_ctx_mask below)
    static const uint32_t M[5] = {~0u, 0xf5cf, 0x104080f, 0xfdcf, ~0u}; g_c3x_ed = set >= 0 && set < 5 ? M[set] : 0;   // (4: the vehicle's, c3auto)
}
uint32_t dm_c3_ctx_mask(void) {
    static int en = -1; if (en < 0) { const char *e = getenv("DM_C3_CTX"); en = e ? atoi(e) != 0 : 1; if (en) LOG("[c3ctx] pads by context on (DM_C3_CTX=0 turns them off)"); }
    if (!en) return ~0u;
    if (g_c3x_ed) return g_c3x_ed;   // (c3edpad1)
    if (g_c3x_frozen) return g_c3x_mask;   // (patch-c3ctx3)
    static int64_t pause_ns = -1; if (pause_ns < 0) { const char *e = getenv("DM_C3_PAUSE_MS"); pause_ns = (int64_t)(e && atoi(e) > 0 ? atoi(e) : 300) * 1000000; }   // nx2arm-c3: 0.3 s (was 0.7): the menu's pad comes sooner
    int64_t now = now_ns(); int run = g_c3v_on >= 0 && now - g_c3v_t < pause_ns;   // the HUD's update: seen in the last DM_C3_PAUSE_MS (frame hitches stay "running")
    static int prev_run = 0; static int64_t run_since;
    if (run && !prev_run) run_since = now;
    prev_run = run;
    static int64_t film_hold = -1; if (film_hold < 0) { const char *e = getenv("DM_C3_FILM_HOLD_MS"); film_hold = (int64_t)(e && atoi(e) >= 0 ? atoi(e) : 0) * 1000000; }   // nx2arm-c3: an in-engine film keeps the HUD running, so the menus' pad stays this long after its skip request
    if (g_c3x_film && run && now - run_since > 500000000 && now - g_c3x_film_t > 300000000 && !(g_c3x_fkind == 2 && now - g_c3x_film_t < film_hold)) g_c3x_film = 0;   // the HUD back for half a second: the film is over
    if (g_c3x_death && !run) g_c3x_death = 0;   // the reload after a death
    if (g_c3x_legend && !g_c3x_leg_hud && run && (run_since > g_c3x_leg_t ? now - run_since > 300000000 : now - g_c3x_leg_t > 1000000000)) c3_ctx_menus_gone("the game's HUD runs again");   // (patch-c3ctx5)
    // (patch-c3ctx2) before the in-game HUD's first update (title screen, main menu, the first loading) the pad is the menu's too, once the gates are in
    uint32_t wk = c3_warn_keys();   // (c3siono1)
    int ctx = wk ? C3X_PAUSE : g_c3x_weapon ? C3X_WEAPON : g_c3x_legend ? C3X_LEGEND : g_c3x_film ? C3X_FILM : g_c3x_death ? C3X_DEATH : (!run && (g_c3v_on >= 0 || g_c3h_base)) ? C3X_PAUSE : C3X_GAME;
    enum { BA = 1u << 0, BB = 1u << 1, BY = 1u << 3, BPLUS = 1u << 10, BMINUS = 1u << 11, DP = 0xfu << 12 };   // the DM_BTN_* bits (dm_input.h): A B X Y LS RS L R ZL ZR + - left up right down
    uint32_t m = wk ? DP | wk : ctx == C3X_PAUSE ? DP | BA | BB | (g_c3v_on >= 0 ? (1u << 8) : 0)   /* (patch-c3pause1, revisione 5) the pause with the map: ZL (Riduci visuale) instead of +; (c3pause2) not on the title / main menu, before the game's HUD ran */
               : ctx == C3X_LEGEND ? DP | g_c3x_keys | BPLUS | (g_c3x_leg_hud ? BMINUS : 0)   /* nx2arm-c3: the - (back arrow) only in the suit's menu (opened over the running HUD) */
               : ctx == C3X_WEAPON ? (g_c3x_keys & ~c3_wm_hidden_keys() & ~DP) | BMINUS | (1u << 18) | (1u << 24)   /* (patch-c3act1: MENU ARMA, to close it; c3wm1: not the groups this weapon has not;
                                                                                                 patch-c3sep1: no d-pad, the left stick instead, 1 << 24 = DM_C3_SHOW_STICK_L) */
               : ctx == C3X_FILM && g_c3x_fkind == 1 ? BY   /* (patch-c3load1, revisione 2b) a loading screen: only Y (start), no + */
               : ctx == C3X_FILM || ctx == C3X_DEATH ? BY | BPLUS : ~0u;
    static int last = -1; static uint32_t lastm;
    if (ctx != last || m != lastm) { static int n; static const char *nm[] = {"game", "pause / menu", "menu with legend", "weapon menu", "film / loading", "death"};
        if (n++ < 400) LOG("[c3ctx] pad -> %s (buttons %#x)", nm[ctx], m); last = ctx; lastm = m; }
    g_c3x_ctx = ctx; g_c3x_mask = m;   // (patch-c3ctx3)
    c3_slow_tick(ctx);   // (patch-c3slow1)
    if (g_c3x_car && g_c3h_press[3] > g_c3x_car_t + 500000000 && now - g_c3h_press[3] > 4000000000LL) c3_car_set(0, "4 s after Y");   // (c3auto)
    c3aa_tick(ctx);   // (patch-c3aa1)
    return m;
}
// (patch-c3load1) gfx_vk_present.c: what Y does on the films' pad: 1 a loading screen (start: the triangle), 2 a film (skip), 0 anything else
int dm_c3_film_kind(void);
// (patch-c3load3) gfx_vk_present.c: Y on the game's pad is "skip" (an in-engine film asked for it in the last DM_C3_HINT_MS, default 4 s)
int dm_c3_y_skip(void);
int dm_c3_y_skip(void) {
    static int ms = -1; if (ms < 0) { const char *e = getenv("DM_C3_HINT_MS"); ms = e && atoi(e) > 0 ? atoi(e) : 4000; }
    int64_t t = g_c3x_skipcut_t; return g_c3x_ctx == C3X_GAME && t && now_ns() - t < (int64_t)ms * 1000000;
}
int dm_c3_film_kind(void) { return g_c3x_ctx == C3X_FILM ? g_c3x_fkind : g_c3x_ctx == C3X_DEATH ? 3 : 0; }   // (3: death, respawn: the retry arrow)
// (patch-c3ctx3) front_android.c: nx2Arm's menu opens / closes. Closing counts the HUD as fresh again, so the game's pad does not flash the pause pad meanwhile
void dm_c3_ctx_freeze(int on) {
    if (on) { (void)dm_c3_ctx_mask(); g_c3x_frozen = 1; LOG("[c3ctx] context kept while the menu is open (set %d)", dm_c3_ctx_set()); }
    else { if (g_c3v_on >= 0) g_c3v_t = now_ns(); g_c3x_frozen = 0; }
}
// the layout set of the context (front_android.c g_cset): 0 the game's, 1 menus (pause, title, legend menus), 2 the weapon menu, 3 films / loading / death
int dm_c3_ctx_set(void) {
    (void)dm_c3_ctx_mask(); int c = g_c3x_ctx;
    return c == C3X_GAME ? (g_c3x_car ? 4 : 0) : c == C3X_WEAPON ? 2 : c == C3X_LEGEND && g_c3x_leg_hud ? 3 : 1;   // nx2arm-c3: films / loading / death use the menus' pad (1); set 3 is the suit's menu (a legend menu opened over the running HUD)
}
// (patch-c3icon1) the prompt's button icon for the actions that have their own touch button: night vision (Up held), the weapon menu (− held), the
// grenade. The key function above returns the frame of the "Button" clip of Libs/UI/Buttons.gfx (1..21: A, B, ... d-pad); RomFS/patch/patch5.pak
// (opened by the game after patch1..4, so its files win) carries a Buttons.gfx with frames 27..29 = our NANOVISIONE / MENU ARMA / GRANATA icons,
// blinking. The gate runs before the function, so for those actions it points the saved return address (regs+808, reloaded by the stub) at a
// 5-word stub here: w0 = our frame, then back to UpdateActionButton (main+0x19ca8a8, "mov w1, w0" = the frame it passes to gotoAndStop).
// DM_C3_ICON=0: the game's own icons.
// (patch-c3pop4) the hacking minigame (minigame_waveddr_lockon, Y on the wave): the game asks once when it starts and its prompt is gone at once
// (log 230303), so VIOLA stays DM_C3_HACK_MS (20000) after that request, until another prompt shows or the minigame's button widget is released
static volatile int64_t g_c3m_t; static volatile uint64_t g_c3m_w;
static uint64_t g_c3i_tr[139];   // (c3occhio7: 138, the Colour look's eye)   // (c3auto: 122..137, the vehicle's keys)   // (c3nano4: up to 105, the Nanosuit look's frames 87..105; c3colmenu1: 106..121 Colour's menu keys)   // (c3wmhex5: 53..56 the weapon menu hexagon letters)   // (patch-c3wm2: 49..52 the weapon menu's groups' colours)   // (patch-c3icon4) per frame 27..48 (48: VIOLA, c3pop2): the stub that returns it
static int c3_icon_mode(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_ICON"); v = e ? atoi(e) : 1; } return v; }
// (patch-c3icon4) which frame of our Buttons.gfx (patch4.pak, built by layout/ui/mk_buttons2.py from the skin) a prompt shows: by action first
// (the action buttons, USA / PRENDI), then by key = the icon of the touch button for that key. 0 = the game's own (menus' and films' legends: the
// plain pads show letters there). DM_C3_ICON: 0 off, 1 all (default), 2 only NANOVISIONE / MENU ARMA / GRANATA
int dm_c3_touch_ui(void) __attribute__((weak));   // front_android.c (patch-c3icon5): 0 = a controller is in use
static volatile int g_c3v_bowmsg;   // (c3arcomano1) the written hint on screen is the drawn bow's (@ui_prompt_cancelBowCharge, R3 lets it go): our R3 key all the time it is there, never the hand
// (c3silenzio2) the silent kill on the hand by the fire key (1, as before) or on the melee key alone (0: the key blinks and the game's hint shows its picture). DM_C3_SILENT_POP
int dm_c3_silpop(void) __attribute__((weak));   // (c3silpop1) front_android.c: the menu's row, live; without it DM_C3_SILENT_POP
static int c3_silent_pop(void) { if (dm_c3_silpop) return dm_c3_silpop(); static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_SILENT_POP"); on = e ? strcmp(e, "0") != 0 : C3_SILENT_POP_DEFAULT; } return on; }
static volatile int g_c3v_melee;   // (c3mischia1) the written hint on screen is a lesson for R3 "special" with no target (the tutorial's melee): our punch / knife key, not the hand
// (c3nano4 / c3colmenu1) the weapon menu's four groups as its touch keys, in their colours: Buttons.gfx frames 102..105 Nanosuit, 118..121 Colour (devtools/c3_nano_menu.py).
// (c3lettere3) the user: every other line of the menus, the films, the loading and the death screens keeps the game's own letters. Its text leaves the room of a small letter, and the game
// names confirm / back by the other console's places (nx_b / nx_a) and turns them round itself (frames 90..101 and 106..117 are not used)
static int c3_menu_key(const char *key, int nano) {
    static const char *const k[4] = {"nx_a", "nx_b", "nx_x", "nx_y"};
    for (int i = 0; i < 4; i++) if (!strcmp(key, k[i])) return (nano ? 102 : 118) + i;
    return 0;
}
static int c3_icon_for(const char *act, const char *key) {
    int dm_c3_icostyle(void) __attribute__((weak)); int nano = dm_c3_icostyle && dm_c3_icostyle() > 0, touch = !(dm_c3_touch_ui && !dm_c3_touch_ui());
    int play = strncmp(act, "menu_", 5) && strncmp(act, "skip_", 5) && strcmp(act, "respawn");   // (c3iconx1) an action of play: its hint, asked again while a menu closes (the pad follows 0.3 s later), kept the game's letter (log 223840, 357 s)
    if (!play && dm_c3_ctx_set() == 2 && c3_icon_mode() && !(dm_c3_touch_ui && !dm_c3_touch_ui())) {   // nx2arm-c3 (c3wmhex4): the weapon customisation menu's letters as the touch pad's
        // coloured hexagons (A red, B violet, X blue, Y green): Buttons.gfx frames DM_C3_WM_HEXFRAME.. +3 (default 53, patch4.pak of patch-c3wmhex4); DM_C3_WM_HEX=0: the game's letters
        static int hx = -1, fr = -1; if (hx < 0) { const char *e = getenv("DM_C3_WM_HEX"); hx = !(e && !atoi(e)); e = getenv("DM_C3_WM_HEXFRAME"); fr = e ? atoi(e) : 53; }
        if (hx && fr > 0 && !strncmp(act, "menu_toggle_", 12)) { static const char *const k4[4] = {"nx_a", "nx_b", "nx_x", "nx_y"}; for (int i = 0; i < 4; i++) if (!strcmp(key, k4[i])) return fr == 53 ? c3_menu_key(key, nano) : fr + i; }
    }
    if (!play && dm_c3_ctx_set() != 0) return 0;   // (patch-c3lettere2) in the menus (pause, suit, weapon, films) the game's own letters; our icons only on the game's pad
    if (dm_c3_touch_ui && !dm_c3_touch_ui()) return 0;   // a controller: its letters, as on the Switch
    if (c3_icon_mode() == 1 && (!strncmp(act, "xi_v_", 5) || !strncmp(act, "v_", 2))) {   // (c3auto) a vehicle's hint: the picture of its key (frames 122..129 Colour, 130..137 Nanosuit: devtools/c3_car_prompts.py; the order of android/c3_car_icons.h)
        static const char *const ck[8] = {"nx_zr", "nx_zl", "nx_b", "nx_y", "nx_a", "nx_l3", "nx_l", "nx_r"};
        for (int i = 0; i < 8; i++) if (!strcmp(key, ck[i])) return 122 + (nano ? 8 : 0) + i; return 0; }
    if (c3_icon_mode() == 1 && g_c3x_car && !strcmp(act, "use")) return 125 + (nano ? 8 : 0);   // (c3scendi1)
    if (!strcmp(act, "nanosuit_toggleVision")) return 27;
    if (!strcmp(act, "menu_open_customizeweapon")) return 28;
    if (!strcmp(act, "grenade") || !strcmp(act, "xi_grenade") || !strcmp(act, "throwgrenade")) return 29;
    if (c3_icon_mode() != 1) return 0;
    if (!strcmp(act, "menu_open_customizeperks")) return 41;   // (patch-c3skin3) − = the suit's menu (personalizza armatura): the − button's icon
    { int g = c3_wm_grp_of(act); if (g) { static int en = -1; if (en < 0) en = c3_wm_opt("DM_C3_WM_ICONS"); if (en) return 48 + g; } }   // (patch-c3wm2) the weapon menu's groups: their colour (49 scope 50 barrel 51 bottom 52 ammo), the same for every weapon (the menu asks for its icons before PushData names the weapon: wm1's drawings were one weapon late)
    if (!strncmp(act, "menu_", 5) || !strcmp(act, "respawn") || !strncmp(act, "skip_", 5)) return 0;
    // the heavy gun's two keys (dm_c3_gun_keys): the way out, as a vehicle's; the gun, in the Nanosuit look (devtools/c3_heavy_gun_icon.py)
    if (!strcmp(act, "stopusing") || (!strcmp(act, "use") && g_c3v_gun == 1)) return 125 + (nano ? 8 : 0);
    if (nano && !strcmp(act, "special") && g_c3v_gun == 1) return 87;
    if (!strcmp(act, "use") && g_c3v_gun != 1) return 46;          // the USA pop-up's hand; (c3mitra2) not the mounted gun's "let it go": Y's own picture, the key to press
    if (!strcmp(act, "special")) { int dm_c3_bow_drawn(void); if (g_c3v_bowmsg || dm_c3_bow_drawn()) return 39; }   // (c3giro3) R3 with the bow drawn (let it go): our R3 key's icon, as the key that lights
    if ((g_c3v_melee || !c3_silent_pop()) && !strcmp(act, "special")) return 39;   // (c3mischia1); (c3silenzio2) no hand: the melee key's own picture
    if (dm_c3_sw && dm_c3_sw(9) && (strstr(act, "ickup") || !strcmp(act, "special"))) return 46;   // (c3giro2) one hand for every action: R3 "special" (kick, silent kill) too   /* nx2arm-c3: "special" (R3: kick / grab / silent kill) keeps its own button icon, the hand did not match the R3 button that pulses */
    if (0) return 46;   // nx2arm-c3 (beta, C3SW_HAND = 9): one hand for every action
    if (strstr(act, "ickup")) return 47;         // the PRENDI pop-up's rifle
    if (!strcmp(act, "visor_hacking") || (!strncmp(act, "minigame_", 9) && !strcmp(key, "nx_y"))) return 48;   // (patch-c3pop2 / c3pop3) the VIOLA pop-up's padlock
    { int dm_c3_cloakst(void) __attribute__((weak)); if (!strcmp(key, "nx_r") && dm_c3_cloakst && dm_c3_cloakst() == 0) return 57; }   // the eye is white in both looks   // (c3eye1) the cloak key shows the crossed eye (menu: Cloak key = Eye): the prompt shows it too (frame 57, devtools/c3_buttons_eye.py)
    { int dm_c3_jcswipe_on(void) __attribute__((weak)); static int ja = -1; if (ja < 0) { const char *e = getenv("DM_C3_JUMP_ARROWS"); ja = !(e && !strcmp(e, "0")); }
      int dm_c3_jcts(void) __attribute__((weak)); if ((!strcmp(key, "nx_b") || !strcmp(key, "nx_a")) && ja && dm_c3_jcswipe_on && dm_c3_jcswipe_on()) return dm_c3_jcts && dm_c3_jcts() ? 59 : 58; }   // (c3jcs2) 59: the old TAP / SWIPE look   // (c3jump1) the jump key drawn as arrows (up: jump, down: crouch): the prompt shows them too (frame 58)   // (c3jcs13) the crouch's prompt (A) too: with the one key on, A has no key of its own on the pad
    { static int fi = -1; if (fi < 0) { const char *e = getenv("DM_C3_FIRE_ICON"); fi = !(e && !strcmp(e, "0")); } if (fi && !strcmp(key, "nx_zr")) { void dm_c3_ammo_name(char *out, int n); char nm[48] = ""; dm_c3_ammo_name(nm, sizeof nm); return strstr(nm, "Arrow") ? 43 : 60; } }   /* the bow in hand: the fire key shows it, and so does the hint (the bow key's picture) */   // (c3fire1) the fire key's own look (a white ring and bullet): the prompt shows it too (frame 60)
    static const char *const keys[16] = {"nx_a", "nx_b", "nx_x", "nx_y", "nx_l", "nx_r", "nx_zl", "nx_zr", "nx_l3", "nx_r3", "nx_start", "nx_select", "nx_up", "nx_down", "nx_left", "nx_right"};
    for (int i = 0; i < 16; i++) if (!strcmp(key, keys[i])) return 30 + i;
    return 0;
}
static void c3_icon_init(module_t *m) {
    if (!c3_icon_mode()) { LOG("[c3icon] DM_C3_ICON=0: the game's own icons"); return; }
    static const uint32_t want = 0x2a0003e1;   // main+0x19ca8a8: mov w1, w0
    if (0x19ca8ac > m->code_end || memcmp(m->base + 0x19ca8a8, &want, 4)) { LOG("[c3icon] [RED] main+0x19ca8a8 is not the expected code: no icons"); return; }
    uint32_t *st = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (st == MAP_FAILED) { LOG("[c3icon] [RED] mmap failed"); return; }
    uint64_t back = (uint64_t)m->base + 0x19ca8a8;
    for (int f = 27; f < (int)(sizeof g_c3i_tr / sizeof g_c3i_tr[0]); f++) {   // (c3wmhex5: up to 56, the weapon menu's hexagon letters 53..56; a frame without its stub jumped to 0: log 145127)
        uint32_t *t = st + (f - 27) * 8;
        t[0] = 0x52800000u | (uint32_t)f << 5;         // mov w0, #frame
        t[1] = 0x58000050; t[2] = 0xd61f0200;          // ldr x16, #8 ; br x16
        memcpy(&t[3], &back, 8);
        g_c3i_tr[f] = (uint64_t)t;
    }
    __builtin___clear_cache((char *)st, (char *)st + 4096);
    if (mprotect(st, 4096, PROT_READ | PROT_EXEC)) { LOG("[c3icon] [RED] mprotect failed"); memset(g_c3i_tr, 0, sizeof g_c3i_tr); return; }
    LOG("[c3icon] prompt icons (mode %d): frames 27..86 of Buttons.gfx (27..60 colour, 61..86 green) in RomFS/patch/patch4.pak, stubs %p", c3_icon_mode(), (void *)st);
}
static void c3_hint_obs(const uint64_t *regs) {
    const char *k = (const char *)regs[0]; uint64_t lr = *(const uint64_t *)((const uint8_t *)regs + 808);   // the stub saved x29/x30 just above _dm_gate's 800-byte frame
    if (!k || (uint64_t)k < 0x10000) return;
    int b = c3h_bit(k); int n = __atomic_add_fetch(&g_c3h_n, 1, __ATOMIC_RELAXED);
    // (patch-c3hint5) the action behind the key. Caller main+0x19ca8a4 (UpdateActionButton): x19 = the prompt widget, [x19+256] = the action
    // name (the caller compares it with menu_confirm / menu_apply / menu_back), w23 = the action input's flags ([input+212], bit 2 = HoldBar).
    // Caller main+0x15e2b84: [x19+528] = the name it formats as "@cc_%s". The gate runs before the callee's prologue, so x19/x23 are the caller's.
    uint64_t ro = lr - g_c3h_base; const char *act = 0; uint32_t fl = 0;
    if (ro == 0x19ca8a8 && regs[19] >= 0x10000) { act = *(const char *const *)(regs[19] + 256); fl = (uint32_t)regs[23]; }
    else if (ro == 0x15e2b88 && regs[19] >= 0x10000) act = *(const char *const *)(regs[19] + 528);
    if ((uint64_t)act < 0x10000) act = 0;
    if (n <= 600 || (n & 1023) == 0) LOG("[c3hint] #%d key %.16s -> bit %d (from main+%#llx) action %.40s flags %#x w %#llx", n, k, b, (unsigned long long)ro, act ? act : "?", fl, (unsigned long long)regs[19]);
    if (act && ro == 0x19ca8a8) c3_ctx_hint(act, b, regs[19]);   // (patch-c3ctx1)
    if (ro == 0x19ca8a8) {   // (patch-c3use3) per widget: a Y use / pickup request sets it; a later request of the SAME widget for something else clears it (another widget's, a tutorial hint's, does not).
        // (patch-c3pop1) before the returns below: the use prompt's widget turned into "− customize the suit" (menu_open_customizeperks, log 224846) and the hand stayed 60 s
        static uint64_t ly_w; int k = 0;   // (patch-c3use6) 1 = Y use / pickup, 3 = R3 "special" (afferra / uccisione silenziosa: log 05/12, a prompt on an enemy entity)
        if (b == 3 && act && (!strcmp(act, "use") || strstr(act, "ickup"))) k = 1; else if (b == 5 && act && !strcmp(act, "special")) k = 3;
        else if (b == 3 && act && (!strcmp(act, "visor_hacking") || !strncmp(act, "minigame_", 9))) k = 4;
        if (b == 3 && act && !strncmp(act, "minigame_", 9)) { g_c3m_t = now_ns(); g_c3m_w = regs[19]; } else if (k == 1) g_c3m_t = 0;   // (patch-c3pop4)   // (patch-c3pop2) VIOLA: hacking with the visor, Y; (c3pop3) and its minigame (minigame_waveddr_lockon: Y on the wave, log 05/12): the pop-up stays
        if (g_c3h_lasty == 3 && k != 3 && (k || regs[19] == ly_w)) g_c3h_t[5] = g_c3h_re[5] = 0;   // (c3mano2) the game asks something else now (the cloak off, a "use"): the melee key's blink goes with its request
        if (k) { ly_w = regs[19]; g_c3h_lasty = k; } else if (regs[19] == ly_w) g_c3h_lasty = 0; }
    if (act && ro == 0x19ca8a8 && g_c3i_tr[27]) {   // (patch-c3icon1 / c3icon4) our icon in the game's prompt
        int dm_c3_x_in_cross(void) __attribute__((weak));
        int fr = g_c3v_bombmsg && !strcmp(act, "toggle_weapon") && dm_c3_x_in_cross && dm_c3_x_in_cross() ? 29 : c3_icon_for(act, k);   // (c3bomba1) its picture too
        { int dm_c3_icostyle(void) __attribute__((weak)); int st = dm_c3_icostyle ? dm_c3_icostyle() : 0; if (st > 0 && fr >= 27 && fr <= 48) fr += 34; else if (st > 0 && fr >= 58 && fr <= 60) fr += 29; }   // (c3nano3) the Nanosuit look's jump, swipe and fire are frames 87..89   // (c3styles1) the green set is frames 61..: the same pictures as 27..48 in that style
        if (fr > 0 && fr < (int)(sizeof g_c3i_tr / sizeof g_c3i_tr[0]) && g_c3i_tr[fr]) { *(uint64_t *)((uint8_t *)regs + 808) = g_c3i_tr[fr]; static int nl; if (nl++ < 60) LOG("[c3icon] %s: frame %d instead of %s", act, fr, k); }
    }
    if (act && b >= 0) {   // (patch-c3act2) night vision (Up held) and the weapon menu (− held) have their own buttons: the light goes there, not on Up / −
        int mb = !strcmp(act, "nanosuit_toggleVision") ? 17 : !strcmp(act, "menu_open_customizeweapon") ? 18 : -1;
        if (mb >= 0) { if (now_ns() - g_c3h_press[mb] < 2000000000LL) { g_c3h_re[mb] = now_ns();   /* (c3lampre2) asked again right after the press (the weapon menu closed, its hint back 1.1 s later, log 233949): quiet now, but if the message stays the key blinks (dm_c3_hint_mask) */ static int nl2; if (nl2++ < 200) LOG("[c3lamp] ask IGNORED (own key %d) %s: %d ms after its press", mb, act, (int)((now_ns() - g_c3h_press[mb]) / 1000000)); return; } { static int nl3; if (nl3++ < 200) LOG("[c3lamp] ask ACCEPTED (own key %d) %s: blinks", mb, act); } /* (c3lamp1) the game asks again while its prompt goes away: not a new request */ g_c3h_t[mb] = now_ns(); g_c3h_hold[mb] = 0; return; }
    }
    if (act && !strncmp(act, "menu_", 5) && strncmp(act, "menu_storyinfo_", 15) && strcmp(act, "menu_open_customizeperks")) return;   // a menu's own legend (confirm / back / apply): no light
                                                     // (patch-c3hub4: but + "a new item in the story's info" and − "customize the suit" are asked in play: the gear blinks for them)
    // (patch-c3hint4) the game asks once, when the prompt appears (log 05/12: no call per frame). Several different buttons asked in the same
    // instant (< 40 ms apart: A, B, X, Y, - at once) are a screen's legend, not "press this": none of them lights
    static int64_t last; static uint32_t burst; int64_t now = now_ns();
    if (now - last > 40000000) burst = 0;
    last = now;
    if (b < 0) return;
    g_c3h_hold[b] = act && (fl & 4) && !(fl & 3);
    if (act && (!strcmp(act, "use") || strstr(act, "ickup") || !strcmp(act, "visor_hacking") || !strncmp(act, "minigame_", 9))) __atomic_or_fetch(&g_c3h_take, 1u << b, __ATOMIC_RELAXED);   // (c3pop2: + VIOLA, its pop-up instead of Y's light) else __atomic_and_fetch(&g_c3h_take, ~(1u << b), __ATOMIC_RELAXED);
    if (act && !strcmp(act, "skip_cutscene")) { static int ns; if (ns++ < 60) LOG("[c3skip] the game's message: hold Y to skip (%d ms after the last press of Y)", (int)((now - g_c3h_press[3]) / 1000000)); }   // (c3skiplog1) only a line in the log
    if (!(g_c3h_take >> b & 1) && now - g_c3h_press[b] < 2000000000LL) { g_c3h_re[b] = now; static int nl4; if (nl4++ < 200) LOG("[c3lamp] ask IGNORED (bit %d) %s: %d ms after its press", b, act ? act : "?", (int)((now - g_c3h_press[b]) / 1000000)); return; }
    { static int nl5; if (nl5++ < 200) LOG("[c3lamp] ask ACCEPTED (bit %d) %s: blinks", b, act ? act : "?"); }   // (c3lamp1) the user: after the press the game asks again for a second or two while its prompt goes away: that is not a new request, the key stays quiet
    burst |= 1u << b; g_c3h_t[b] = now;
    if (b == 3) g_c3h_stopt = act && !strcmp(act, "stopusing") ? now : 0; else if (b == 5) g_c3h_spect = now;   // (c3mitra1)
    if (__builtin_popcount(burst) >= 3) for (int i = 0; i < 16; i++) if (burst >> i & 1) g_c3h_t[i] = 0;
}
// a button just pressed on the touch gamepad stops blinking: it lights again only if the game asks for it again after the press (patch-c3hint3)
static volatile int64_t g_c3h_press[24];
// (patch-c3hint6) returns the pressed buttons whose last request was an "on hold" action still pending (asked less than DM_C3_HOLD_WIN_MS, default
// 8000, ago and not pressed since): front_android.c then keeps them held for DM_C3_HOLD_MS, so a tap is enough to pick up a weapon or skip a film
uint32_t dm_c3_hint_pressed(uint32_t bits) {
    static int win = -1; if (win < 0) { const char *e = getenv("DM_C3_HOLD_WIN_MS"); win = e && atoi(e) >= 0 ? atoi(e) : 8000; }
    int64_t now = now_ns(); uint32_t hold = 0;
    int skl = 0; if (bits >> 3 & 1) { int cl, sz, rs, wp = 0; skl = g_c3x_ctx == C3X_FILM || !dm_c3_ammo(&cl, &sz, &rs, &wp) || !wp; }   // (c3skiplog1) Y in a film or a scene
    for (int i = 0; i < 19; i++) if (bits >> i & 1) {
        int64_t t = g_c3h_t[i]; if (t && g_c3h_hold[i] && now - t < (int64_t)win * 1000000) hold |= 1u << i;
        if (i == 5) g_c3g_last = 0;   // (patch-c3use7) R3 pressed: AFFERRA no longer lingers
        { static int nl6; if (nl6++ < 200) LOG("[c3lamp] PRESS bit %d (was %s)", i, t ? "asked/blinking" : "not asked"); }
        if (t && !(g_c3h_take >> i & 1) && g_c3v_on == 1 && g_c3v_notuse) g_c3h_re[i] = t;   // (c3lampre1)
        g_c3h_t[i] = 0; g_c3h_press[i] = now; }
    if (skl) { static int ny; if (ny++ < 100) LOG("[c3skip] Y pressed in a scene or a film: %s", hold >> 3 & 1 ? "held for the player" : "as long as the finger"); }
    return hold;
}
uint32_t dm_c3_hint_take(void) { return g_c3h_take; }
int dm_c3_bow_drawn(void) {   // (c3giro3) an arrow loaded and fire (ZR) held: the bow drawn
    if (g_c3x_car) return 0;   // (c3auto) ZR goes, there is no bow
    uint32_t dm_c3_touch_btn(void); void dm_c3_ammo_name(char *out, int n); if (!(dm_c3_touch_btn() >> 9 & 1)) return 0;
    char nm[48]; dm_c3_ammo_name(nm, sizeof nm); return strstr(nm, "Arrow") != NULL;
}
// (c3giro1) R3 asked while an arrow is loaded (the drawn bow: "R3 to let go"): its key blinks by the left stick (front_android.c dm_c3_r3left), the right hand is aiming.
// DM_C3_R3_BOW=0: as before (the pop-up by the fire button)
void dm_c3_ammo_name(char *out, int n);
int dm_c3_r3bow(void) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_R3_BOW"); on = !(e && !strcmp(e, "0")); }
    if (!on || dm_c3_ctx_mask() != ~0u) return 0;
    int64_t now = now_ns(), t = g_c3h_t[5]; uint32_t dm_c3_touch_btn(void);
    if (!t || now - t > (g_c3v_on == 1 ? 30000000000LL : 4000000000LL) || (dm_c3_touch_btn() >> 5 & 1) || now - g_c3h_press[5] < 700000000LL) return 0;   // (lamp9) while the message is on screen
    if (!(dm_c3_touch_btn() >> 9 & 1)) return 0;   // (c3giro2) the bow drawn = fire (ZR) held: otherwise it is a kick or a silent kill (log 224157: the same "special")
    char nm[48]; dm_c3_ammo_name(nm, sizeof nm); return strstr(nm, "Arrow") != NULL;
}
// (patch-c3use1) the pop-up USA / PRENDI button beside Y: shown while the game's last request for Y was an interaction (use = 1, an "on hold" pickup = 2)
// made less than DM_C3_USE_MS (default 6000) ago and not pressed since (a press of Y or of the button clears it: dm_c3_hint_pressed). The game says when
// the prompt appears, not when it goes, hence the time. Its place: DM_C3_USE_DX / DM_C3_USE_DY Y-radii from Y's centre (default -2.3, 0: to Y's left)
int dm_c3_use_state(void) {
    if (dm_c3_ctx_mask() != ~0u) return 0;   // (patch-c3ctx1) only on the game's pad
    { static int hk = -1; if (hk < 0) { const char *e = getenv("DM_C3_HACK_MS"); hk = e && atoi(e) > 0 ? atoi(e) : 20000; }   // (patch-c3pop4) VIOLA through the hacking minigame
      int64_t n2 = now_ns(); if (g_c3m_t && n2 - g_c3m_t < (int64_t)hk * 1000000 && !(g_c3v_on > 0 && n2 - g_c3v_t < 500000000)) return 3; }
    static int ms = -1; if (ms < 0) { const char *e = getenv("DM_C3_USE_MS"); ms = e && atoi(e) > 0 ? atoi(e) : 6000; }
    int64_t now = now_ns();
    if (g_c3x_car) return 0;   // (c3scendi1)
    // (patch-c3use3) the game's own decision, seen less than half a second ago: shown exactly while the prompt is on screen and its last request was Y use / pickup
    if (g_c3v_on >= 0 && now - g_c3v_t < 500000000) {
        if (g_c3v_on && g_c3h_lasty == 4 && (g_c3h_take & 8u)) return !g_c3v_notuse || now - g_c3v_hack_t < 700000000 ? 3 : 0;   // (c3lucch1) not while another hint is on screen (night vision's, log 223840); the visor's own hint flickers between two hacking ones: 0.7 s
          // (patch-c3pop2) VIOLA (visor_hacking)
        return g_c3v_on && g_c3h_lasty == 1 && !g_c3v_human && !g_c3v_notuse && (g_c3h_take & 8u) ? (g_c3h_hold[3] ? 2 : 1) : 0;   // (c3use8: not on a person; c3use11: not for a hint)
    }
    int64_t t = g_c3h_t[3]; if (!t || !(g_c3h_take & 8u) || now - t > (int64_t)ms * 1000000) return 0;   // (else: the time, patch-c3use1)
    return g_c3h_lasty == 4 ? 3 : g_c3h_hold[3] ? 2 : 1;
}
// (patch-c3fixy2, test) the USA / PRENDI button stays on the pad where its pop-up was: dimmed while there is no prompt, lit (pulsing) while the game's "use" /
// "raccogli" prompt shows; touching it with no prompt does nothing (it never reloads: only the pop-up's hit area, with a prompt, sends Y). DM_C3_FIXEDUSE=0: the pop-up as before
int dm_c3_use_fixed(void) { if (dm_c3_sw) return dm_c3_sw(6); static int v = -1; if (v < 0) { const char *e = getenv("DM_C3_FIXEDUSE"); v = !(e && !strcmp(e, "0")); } return v; }   // (nx2arm-c3: the Crysis tab's Use button row, live; bit 6 = C3SW_USEFIX)
// (patch-c3use6) the second pop-up, AFFERRA (R3 "special"), by ZR: only with the prompt's own state (no timer); DM_C3_GRAB_DX / DY Y-radii from ZR's centre
// (c3mitra2) the user: with a heavy gun in hands the key that lets it go (Y) blinks softly all the time. The gun: the weapon that came to hand as its message showed (the pickup and the message
// are 30 ms apart, log 957-979 s), with no Y pressed since; over as soon as another weapon is in hand
int dm_c3_heavy(void);   // 0 no; 1 in hands; 2 mounted, its message on screen
static volatile int g_c3v_gunkind;   // the gun in hands: 1 on its mount, 2 carried
static int c3_ceph_gun(int settled) {   // a Ceph weapon in hand, by its class ("Heavy_mortar") or its ammunition ("alienassaultbullet_Rapid"), which the HUD's ammo element keeps (settled: not just changed, the ammunition's name
    // comes a moment after the weapon). All of them are let go with Y, as a heavy gun, whether the game's message was seen or not: a save loaded with one in hand shows none (the user, log 031727)
    static const char *const N[] = {"Heavy_", "Grunt_", "Stalker_", "Lightning", "plasma", "Pinger", "FY71alien", "alien"}; void dm_c3_weapon_name(char *, int), dm_c3_ammo_name(char *, int); int dm_c3_hud_blue(void);
    char wn[32], nm[48]; dm_c3_weapon_name(wn, sizeof wn); dm_c3_ammo_name(nm, sizeof nm); int is = 0;
    for (unsigned i = 0; !is && i < sizeof N / sizeof *N; i++) { size_t k = strlen(N[i]); is = !strncasecmp(wn, N[i], k) || (settled && !strncasecmp(nm, N[i], k)); }
    static int was, n; if (is != was) { was = is; if (n++ < 40) LOG("[c3mitra] %s: '%s' with '%s', the HUD %s", is ? "a Ceph weapon in hand" : "no Ceph weapon any more", wn, nm, dm_c3_hud_blue() ? "blue" : "green"); } return is;
}
int dm_c3_heavy(void) {
    static int was, gun; static int64_t cht, seen; int cl, sz, rs, wp = 0; int64_t now = now_ns(); int dm_c3_ammo(int *, int *, int *, int *);
    if (!dm_c3_ammo(&cl, &sz, &rs, &wp)) wp = was;   // the HUD stands still (a menu, the binoculars): still the weapon of before. Taken for none, two seconds in a menu and the way out was gone for good (the user, log 031727)
    if (wp != was) { was = wp; cht = now; if (gun && wp != gun) { gun = 0; LOG("[c3mitra] the heavy gun is gone"); } }
    int64_t t0 = g_c3v_gunt;
    if (g_c3v_gun && t0 != seen && wp && cht > t0 - 1500000000LL && cht < t0 + 1500000000LL && g_c3h_press[3] < t0) { void dm_c3_ammo_name(char *, int); char nm[48]; dm_c3_ammo_name(nm, sizeof nm); seen = t0; gun = wp; g_c3v_gunkind = g_c3v_gun; LOG("[c3mitra] a heavy gun in hand (weapon %d, %s, message %d)", wp, nm, g_c3v_gun); }
    if (g_c3v_gun && gun && wp == gun) g_c3v_gunkind = g_c3v_gun;   // (torn off: the same gun, another message)
    if (!gun) g_c3v_gunkind = 0;
    if (g_c3v_gun == 1 && now - g_c3v_t < 500000000) return 2;   // mounted, its message on screen: only R3 blinks
    return g_c3x_ctx == C3X_GAME && ((gun && wp == gun) || (wp && c3_ceph_gun(now - cht > 300000000)));
}
// the user: without the written hints the heavy gun's two keys said nothing. Their pictures, as long as it is used: 1 on its mount (R3 tears it off, Y lets it go), 2 carried, a Ceph heavy weapon too (Y lets it go), 0 no
int dm_c3_gun_keys(void);
int dm_c3_gun_keys(void) { int h = dm_c3_heavy(); return h == 2 ? 1 : h == 1 ? (g_c3v_gunkind == 1 ? 1 : 2) : 0; }
static int c3_silent_asked(void) {   // R3 "special" with a target asked for (a silent kill, a kick), not the drawn bow's, not the melee lesson
    uint32_t dm_c3_touch_btn(void); int64_t now = now_ns(), t = g_c3h_t[5];
    /* (c3lamp8) the hand stays while the written hint is on screen, as the blink does */ if (!g_c3v_melee && !g_c3v_bowmsg && g_c3h_lasty == 3 && t && now - t < (g_c3v_on == 1 ? 30000000000LL : 4000000000LL) && !(dm_c3_touch_btn() >> 5 & 1) && now - g_c3h_press[5] > 700000000LL) { int dm_c3_r3bow(void); if (!dm_c3_r3bow()) return 1; }   // (c3giro1) the bow's: by the left stick instead
    return 0;
}
// (c3silenzio2) without the hand the melee key blinks for the silent kill; a finger that only slides over it (the left stick is beside it) does not do it: a press does
static volatile int g_c3v_kick = 1;   // the last R3 "special" message is not a silent kill's: a kick, a blow
int dm_c3_silent_is(void);
int dm_c3_silent_is(void) { return !g_c3v_kick; }
int dm_c3_silent_key(void);
int dm_c3_silent_key(void) { return dm_c3_ctx_mask() == ~0u && !c3_silent_pop() && c3_silent_asked(); }
int dm_c3_grab_state(void) {
    if (dm_c3_ctx_mask() != ~0u) return 0;   // (patch-c3ctx1)
    static int linger = -1; if (linger < 0) { const char *e = getenv("DM_C3_GRAB_LINGER_MS"); linger = e && atoi(e) >= 0 ? atoi(e) : 1500; }
    int64_t now = now_ns();
    (void)linger;   // (patch-c3use10) R3 "special" has no pop-up any more: the player's own R3 lights (it is the same button, corpo a corpo / uccisione silenziosa)
    if (g_c3v_on > 0 && now - g_c3v_t < 500000000 && g_c3h_lasty == 1 && g_c3v_human) return 2;   // (patch-c3use8) Y "use" on a person: shown as long as its prompt
    {   // (c3silenzio1) R3 "special" (silent kill / kick) asked for: the pop-up by ZR again, with the R3 button's knife (gfx_vk_present.c draws it for 1); a swipe over it does it. DM_C3_SILENT_POP=0: the lit R3 button as before
        if (c3_silent_pop() && g_c3v_gun != 1 && c3_silent_asked()) return 1;   // (tearing a gun off its mount is the key's, with the gun on it, not the silent kill's hand)
    }
    return 0;
}
void dm_c3_grab_off(float *dx, float *dy) {
    static float x = 1e9f, y = 0; if (x > 1e8f) { const char *e = getenv("DM_C3_GRAB_DX"); x = e ? (float)atof(e) : 0.f; e = getenv("DM_C3_GRAB_DY"); y = e ? (float)atof(e) : -2.8f; }
    *dx = x; *dy = y;
}
void dm_c3_use_off(float *dx, float *dy) {
    static float x = 1e9f, y = 0; if (x > 1e8f) { const char *e = getenv("DM_C3_USE_DX"); x = e ? (float)atof(e) : -2.3f; e = getenv("DM_C3_USE_DY"); y = e ? (float)atof(e) : 0.f; }
    *dx = x; *dy = y;
}   // the buttons whose last request was an interaction (gfx_vk_present.c: green halo)
// the buttons to light now: asked for in the last DM_C3_HINT_MS (default 1500) milliseconds, not held now, not pressed in the last
// DM_C3_HINT_QUIET_MS (default 700: the prompt that goes away after the press stops asking meanwhile), blinking (on 350 ms, off 250 ms)
int dm_c3_ask_armour(void);
int dm_c3_ask_armour(void) {   // (c3corazza1) the written hint on screen asked for the armour (L): front_android.c shows its key until the message goes, although hidden (automatic armour)
    static _Atomic int64_t asked; int64_t t = g_c3h_t[6], now = now_ns();   // (kept past the press, which clears g_c3h_t: a press the game missed can be repeated)
    if (g_c3v_on != 1 || now - g_c3v_t > 500000000) { atomic_store(&asked, 0); return 0; }
    if (t) atomic_store(&asked, t);
    int64_t a = atomic_load(&asked); return a && now - a < 60000000000LL && dm_c3_ctx_mask() == ~0u;
}
uint32_t dm_c3_hint_asked(void) {   // (patch-c3ctx1) the buttons asked for now, without the blink
    static int ms = -1; if (ms < 0) { const char *e = getenv("DM_C3_HINT_MS"); ms = e && atoi(e) > 0 ? atoi(e) : 4000; }
    int64_t now = now_ns(); uint32_t m = 0;
    for (int i = 0; i < 19; i++) { int64_t t = g_c3h_t[i]; if (t && now - t < (int64_t)ms * 1000000) m |= 1u << i; }
    return m & ~g_c3h_take;
}
uint32_t dm_c3_hint_mask(void) {
    static int ms = -1, quiet = -1; if (ms < 0) { const char *e = getenv("DM_C3_HINT_MS"); ms = e && atoi(e) > 0 ? atoi(e) : 4000; /* (patch-c3hint4: 4 s, the game asks only once) */ e = getenv("DM_C3_HINT_QUIET_MS"); quiet = e && atoi(e) >= 0 ? atoi(e) : 700; }
    int64_t now = now_ns();
    { static int run = -1; int r = g_c3v_on >= 0 && now - g_c3v_t < 300000000;   // (patch-c3ctx0) the in-game HUD's per-frame update running or not (menus, films, loading)
      if (r != run) { static int nr; if (nr++ < 400) LOG("[c3ctx] HUD update %s", r ? "running" : "stopped"); run = r; } }
    { static int soft = -1; if (soft < 0) { const char *e = getenv("DM_C3_SOFT"); soft = !(e && !strcmp(e, "0")); }   // (patch-c3pop4) soft: steady here, gfx_vk_present.c pulses it
      if (!soft && (now / 1000000) % 600 >= 350) return 0; }
    if (g_c3x_ctx == C3X_DEATH || g_c3x_ctx == C3X_FILM) {   // (c3lamp11) the user: Y blinks as long as the death screen or a film is there: the game's message asks for it
        // (c3lamp13) a loading screen starts the level by itself; with a film over it the game waits for Y once the level is loaded ("Hold Y to enter game"). Both ask at their start, alike: the
        // load's end tells them apart (the clock config, 160 loads in the logs: without a film it comes with the HUD already running, with one 0.6 to 22 s before)
        if (g_c3x_ctx == C3X_FILM && g_c3x_fkind == 1) { extern volatile int64_t g_oe_perf_change_t; int64_t t = g_oe_perf_change_t;
            if (t < g_c3x_film_t + 3000000000LL || now - t < 700000000 || (g_c3v_on >= 0 && now - g_c3v_t < 300000000)) return 0; }
        uint32_t dm_c3_touch_btn(void); return dm_c3_touch_btn() >> 3 & 1 ? 0 : 1u << 3; }
    if (g_c3v_on == 0) return 0;   // (c3lamp3) no written hint on screen: nothing blinks
    uint32_t dm_c3_touch_btn(void); uint32_t held = dm_c3_touch_btn();
    for (int i = 0; i < 19; i++) if (g_c3h_re[i] && g_c3v_on == 1 && !(held >> i & 1) && now - g_c3h_press[i] > 3000000000LL) {   // (c3lampre1)
        if (!g_c3h_t[i]) { g_c3h_t[i] = g_c3h_re[i]; static int nr; if (nr++ < 100) LOG("[c3lamp] bit %d: pressed, its message still on screen: blinks again", i); }
        g_c3h_re[i] = 0; }
    uint32_t m = 0; for (int i = 0; i < 19; i++) { int64_t t = g_c3h_t[i];
        if (t && now - t < (int64_t)(g_c3v_on == 1 ? ((g_c3v_visor && i == 13) || (g_c3v_nano && i == 17) ? 3600000 : 30000) : ms) * 1000000 && !(held >> i & 1) && now - g_c3h_press[i] > (int64_t)quiet * 1000000) m |= 1u << i; }
    if (g_c3x_ctx != C3X_GAME) m &= 1u << 10;   // (c3lamp9) the user: no key blinks on the pads of the menus, the films, the loading screens and the death screen: they show only the keys
        // that count there. All but +: it is in the gear, and the title screen's "press +" puts it there through this mask (c3_hub_items)
    if (g_c3v_on >= 0 && now - g_c3v_t > 500000000)   // (c3lamp8) the game's HUD stopped (a pause, a level loaded again): what it asked before that is not on screen, so its keys do not light on the menus'
        for (int i = 0; i < 19; i++) if (g_c3h_t[i] <= g_c3v_t) m &= ~(1u << i);   // pad (R beside the loading screen's Y, up to 30 s). Kept, not cleared: back from a pause the message is there again
    // the user: the visor's key and night vision's blinked together: with the visor open its one message ("close the visor") offers night vision too. The message's own action alone, as long as it is
    // there: the visor's for its messages, night vision's for its own
    if (g_c3v_on == 1 && g_c3v_visor) m &= ~(1u << 17); else if (g_c3v_on == 1 && g_c3v_nano) m &= ~(1u << 13);
    // (c3mitra1) the user: at a mounted machine gun two keys blinked together, R3 (tear it off) and Y (let it go): R3 alone. Y asked by itself blinks as before
    if (g_c3h_stopt && g_c3h_spect > g_c3h_stopt - 3000000000LL) m &= ~(1u << 3);
    if (dm_c3_heavy()) m &= ~(1u << 3);   // (c3mitra2) its soft blink instead (gfx_vk_present.c)
    m &= ~(g_c3x_car ? g_c3h_take & ~8u : g_c3h_take);   // (c3scendi1)
    //   // (patch-c3use1: usa / raccogli has its own pop-up button, dm_c3_use_state; Y lights only for the rest, ricarica stays Y's)
    { int dm_c3_grab_state(void), dm_c3_r3bow(void), dm_c3_bow_drawn(void); if (dm_c3_grab_state() == 1 || (c3_silent_pop() && g_c3v_gun != 1 && !g_c3v_melee && !g_c3v_bowmsg && !dm_c3_bow_drawn() && !dm_c3_r3bow())) m &= ~(1u << 5); }   // (c3mano1) silent kill on the hand: the melee key never blinks for it, not even once the hand is gone (cloak off, another message); the bow's R3 and the melee lesson still light it
    { int dm_c3_x_in_cross(void) __attribute__((weak));   // (c3bomba1) the bomb asked for and the weapons key in the wheel (no double tap there): the bomb's own key, not the cross
      if ((m & 1u << 2) && g_c3v_bombmsg && dm_c3_x_in_cross && dm_c3_x_in_cross()) m = (m & ~(1u << 2)) | 1u << 16; }
    return m;
}
// (patch-c3use3) CHUD_Interactive::Update (main+0x1a0bf80) decides each frame whether the interaction prompt shows: w20, then "this->vtbl[240](this, w20)" at
// main+0x1a0c08c (4 words without pc-relative operands and no branch into their middle). An observation gate there reads w20 each frame
// (patch-c3use5, diagnostic) which prompt it is: x25 = the interaction entry the HUD shows (CHUD_Interactive's list [x19+80]; the game reads its
// [1856] [1860] floats, [1864] and [1869]). On each new entry shown: its fields there, the text runs in its first 1856 bytes, and the HUD's own state
static void c3_dump_entry(uint64_t e, uint64_t hud) {
    const uint8_t *p = (const uint8_t *)e; float f0, f1; int32_t i0; memcpy(&f0, p + 1856, 4); memcpy(&f1, p + 1860, 4); memcpy(&i0, p + 1864, 4);
    char runs[400]; int rl = 0; runs[0] = 0; int nr = 0;
    for (int i = 0; i < 1856 && nr < 6;) {
        int j = i; while (j < 1856 && p[j] >= 32 && p[j] < 127) j++;
        if (j - i >= 4 && rl < (int)sizeof runs - 80) { rl += snprintf(runs + rl, sizeof runs - rl, " %#x:'%.48s'", i, (const char *)p + i); nr++; }
        i = j + 1;
    }
    const uint8_t *h = (const uint8_t *)hud; int32_t h244, h252, h256, h268; uint16_t h272; memcpy(&h244, h + 244, 4); memcpy(&h252, h + 252, 4); memcpy(&h256, h + 256, 4); memcpy(&h268, h + 268, 4); memcpy(&h272, h + 272, 2);
    LOG("[c3hint] prompt entry %#llx: f1856 %g f1860 %g i1864 %d b1868 %d b1869 %d | hud b196-199 %d %d %d %d i244 %d i252 %d i256 %d n %d h272 %#x | text%s",
        (unsigned long long)e, f0, f1, i0, p[1868], p[1869], h[196], h[197], h[198], h[199], h244, h252, h256, h268, h272, runs);
}
// (patch-c3use11) the prompt on screen names its own action at entry+0x4d8 when it is a hint (menu_open_customizeweapon, nanosuit_visor, special ...; a "use" prompt
// on an object has none there): such a prompt is not a use prompt, so the hand does not come back for it (log 124918: the "open weapon customization" prompt
// showed the USA hand, the Y use of 15 s before still the last Y request)
// (patch-c3visor1) (declared above, c3lamp6)
// the prompt on screen is the hint 'nanosuit_visor': the visor is on (log 090549: up, prompt shown; up again, gone)
int dm_c3_visor_on(void);
// the binoculars are open now: the game's own message says how to close them, or how to hack what they point at (a lesson that asks to open them has another name). Seen in the last 0.5 s, so a load or a death leaves nothing behind
static volatile int64_t g_c3v_open_t;
int dm_c3_visor_open(void);
int dm_c3_visor_open(void) { int64_t t = g_c3v_open_t; return t && now_ns() - t < 500000000; }
static int c3_no_weapon(void);
int dm_c3_visor_on(void) { return g_c3v_on > 0 && (g_c3v_visor || dm_c3_visor_open()); }
// (c3raccogli1) the class of what the pick up prompt is on, at entry+0x490 ("CellSCAR", "Jackal", "Mk60"; log): the USA button shows that weapon
static char g_c3v_pick[32]; static volatile int64_t g_c3v_pick_t;
void dm_c3_pick_name(char *o, int n);
void dm_c3_pick_name(char *o, int n) { o[0] = 0; if (g_c3v_pick_t && now_ns() - g_c3v_pick_t < 500000000) snprintf(o, (size_t)n, "%s", g_c3v_pick); }
static void c3_vis_obs(const uint64_t *regs) {
    int on = (int)(regs[20] & 1), was = g_c3v_on; g_c3v_t = now_ns(); g_c3v_on = on;
    if (!on) { g_c3v_visor = 0; g_c3v_nano = 0; g_c3v_gun = 0; }
    if (!on && was != 0) { for (int i = 0; i < 24; i++) g_c3h_t[i] = g_c3h_re[i] = 0; { static int nl7; if (nl7++ < 200) LOG("[c3lamp] message gone: the blinking stops"); } }   // (c3lamp3) the written hint is gone: every key stops
    { int nu = 0; uint64_t e0 = regs[25];
      if (on && e0 >= 0x10000) { const char *a = (const char *)e0 + 0x4d8; int i = 0;
          while (i < 48 && ((a[i] >= 'a' && a[i] <= 'z') || (a[i] >= 'A' && a[i] <= 'Z') || (a[i] >= '0' && a[i] <= '9') || a[i] == '_')) i++;
          if (i >= 3 && i < 48 && !a[i] && strcmp(a, "use") && !strstr(a, "ickup")) nu = 1;
          g_c3v_visor = i >= 3 && i < 48 && !a[i] && !strcmp(a, "nanosuit_visor"); g_c3v_nano = i >= 3 && i < 48 && !a[i] && !strcmp(a, "nanosuit_toggleVision");
          if (nu && (!strcmp(a, "visor_hacking") || !strncmp(a, "minigame_", 9))) g_c3v_hack_t = now_ns();   // (c3lucch1)
          static int nl; if (nu && !g_c3v_notuse && nl < 100) { nl++; LOG("[c3hint] the prompt is the hint '%s': no USA / PRENDI pop-up for it", a); } }
      g_c3v_notuse = nu;
      if (on && e0 >= 0x10000 && !strcmp((const char *)e0 + 0x4d8, "itemPickup")) { const char *c = (const char *)e0 + 0x490; int i = 0; while (i < 31 && c[i] > 32 && c[i] < 127) { g_c3v_pick[i] = c[i]; i++; } g_c3v_pick[i] = 0; g_c3v_pick_t = now_ns(); } else if (on && e0 >= 0x10000 && !strcmp((const char *)e0 + 0x4d8, "use")) { strcpy(g_c3v_pick, "use"); g_c3v_pick_t = now_ns(); }   // (c3raccogli2) something else to use now: the hand
      { static uint32_t was_h; uint32_t h = 5381; if (on && e0 >= 0x10000) for (int q = 0; q < 2; q++) { const char *x = (const char *)e0 + (q ? 0x4d8 : 0x438); for (int k = 0; k < 48 && x[k] > 32 && x[k] < 127; k++) h = h * 33 + (unsigned char)x[k]; }
        if (h != was_h) { was_h = h; for (int i = 0; i < 24; i++) g_c3h_re[i] = 0; } }   // (c3lampre1) another message
      int ml = 0, bm = 0; if (on && e0 >= 0x10000) { const char *lb = (const char *)e0 + 0x438; char b[64]; int k = 0; while (k < 63 && lb[k] > 32 && lb[k] < 127) { b[k] = lb[k]; k++; } b[k] = 0;
          ml = b[0] == '@' && !strcmp((const char *)e0 + 0x4d8, "special") && !strncmp((const char *)e0 + 0x490, "None", 5) && !strstr(b, "tealth") && !strstr(b, "BowCharge");
          { int gk = b[0] == '@' && strstr(b, "ripoff") && !strcmp((const char *)e0 + 0x4d8, "special") ? 1 : !strcmp((const char *)e0 + 0x4d8, "stopusing") ? 2 : 0; if (gk != g_c3v_gun) { g_c3v_gun = gk; if (gk) g_c3v_gunt = now_ns(); } }   // (c3mitra2)
          if (!strcmp((const char *)e0 + 0x4d8, "special")) {   // a silent kill by its name, or asked on a being; a name of another kind or a thing (a car: RigidBodyEx) is a kick. "None" with no name is the target
              // just lost (the message fades, 0.05 s to 2 s): it says nothing, the last one stays (taken for a being it turned the car's kick light blue)
              const char *tc = (const char *)e0 + 0x490; int none = !tc[0] || !strncmp(tc, "None", 5), being = !strncmp(tc, "Human", 5) || !strncmp(tc, "Alien", 5) || !strcmp(tc, "Drone");
              if (strstr(b, "tealth")) g_c3v_kick = 0; else if (b[0] == '@') g_c3v_kick = 1; else if (!none) g_c3v_kick = !being; }
          bm = b[0] == '@' && strstr(b, "BowCharge") != NULL;   // (c3arcomano1) told only by the fire key held, the hand came for a moment when it was let go with the hint still there
          static int nm; if (ml && !g_c3v_melee && nm < 40) { nm++; LOG("[c3hint] melee lesson '%s': the R3 key, no hand", b); } }
      g_c3v_melee = ml; g_c3v_bowmsg = bm; }
    { uint64_t ev = regs[25]; if (on && ev >= 0x10000 && (!strncmp((const char *)ev + 0x438, "@ui_interaction_visor_close", 27) || !strncmp((const char *)ev + 0x438, "@ui_interaction_closevisor", 26) || !strncmp((const char *)ev + 0x438, "@ui_interaction_visor_hack", 26))) g_c3v_open_t = now_ns();
      // the user: visor and night vision both on, the pad went as in a film. The message is then night vision's ("switch it off"), the visor's own is gone, and with no weapon in hand it looked like a scene (dm_c3_scene).
      // That message with no weapon in hand: the visor is open; the weapon back, it is closed
      else if (on && ev >= 0x10000 && !strncmp((const char *)ev + 0x438, "@ui_interaction_deactivatenanovision", 36) && c3_no_weapon()) g_c3v_open_t = now_ns(); }
    { int gm = 0, om = 0; uint64_t e1 = regs[25]; if (on && e1 >= 0x10000) { char t[64]; const char *lb = (const char *)e1 + 0x438; int k = 0; while (k < 63 && lb[k] > 32 && lb[k] < 127) { t[k] = lb[k]; k++; } t[k] = 0;
          gm = strstr(t, "renade") != NULL || strstr(t, "xplosi") != NULL; om = k && !gm;   // the message's own name: a plain weapon switch asks the same key and must not count
          static char was_t[64]; static int nt; if (k && nt < 200 && strcmp(was_t, t)) { snprintf(was_t, sizeof was_t, "%s", t); nt++; LOG("[c3grp] message '%s' action '%.40s' bomb %d", t, (const char *)e1 + 0x4d8, gm); } }
      static int64_t gm_t; if (gm) gm_t = now_ns(); else if (gm_t && (om || now_ns() - gm_t > 700000000)) {   // (c3bomba2) the grenade message is over: what it asked goes with it,
          int dm_c3_x_in_cross(void) __attribute__((weak)); if (g_c3h_t[2] <= gm_t && dm_c3_x_in_cross && dm_c3_x_in_cross()) g_c3h_t[2] = g_c3h_re[2] = 0; gm_t = 0; }   // or its ask lit the cross under the next message (the ammo crate)
      g_c3v_bombmsg = gm_t != 0; }
    if (on && was == 0) g_c3m_t = 0;   // (patch-c3pop4) a prompt again: the hacking minigame is over
    static int n; if (was != on && n < 300) { n++; LOG("[c3hint] interaction prompt %s", on ? "shown" : "gone"); }
    static uint64_t last_e; static int nd; uint64_t e = regs[25];
    { int hu = on && e >= 0x10000 && (!strncmp((const char *)e + 0x490, "Human", 5) || !strcmp((const char *)e + 0x490, "AlienGrunt") || !strcmp((const char *)e + 0x490, "Drone") || !strcmp((const char *)e + 0x490, "AlienStalker") || !strcmp((const char *)e + 0x490, "AlienHeavy")), hw = g_c3v_human;   // (patch-c3use8; c3frecce1: an alien is grabbed as a person is; by name: AlienHeavyWeapon is a gun, AlienBattery a thing)
      static int32_t sid; int32_t id = 0; if (on && e >= 0x10000) memcpy(&id, (const uint8_t *)e + 1864, 4);   // (patch-c3use9) sticky until the prompt goes or another target
      if (!on) hu = 0; else if (hu) sid = id; else if (hw && (!id || id == sid)) hu = 1;
      g_c3v_human = hu;
      static int nh; if (hu != hw && nh < 200) { nh++; LOG("[c3hint] prompt target %s", hu ? "a person (Human)" : "not a person"); } }
    if (on && e >= 0x10000 && e != last_e && regs[19] >= 0x10000 && nd < 120) { nd++; c3_dump_entry(e, regs[19]); }
    last_e = on ? e : 0;
}
static int c3_gate(module_t *m, uint64_t off, const uint32_t want[4], int id, void (*fn)(const uint64_t *), const char *what);   // 1: the gate is in
// (patch-c3ctx0, diagnostic for the pads by context) main+0x19ca700 releases a CControllerButtons (its flash objects [336] [344]): a prompt's or a menu legend's
// button going away. Logged with its widget and caller, to see whether a menu's closing shows here
static void c3_rel_obs(const uint64_t *regs) {
    uint64_t lr = *(const uint64_t *)((const uint8_t *)regs + 808); static int n;
    if (n++ < 600) LOG("[c3ctx] button widget %#llx released (from main+%#llx)", (unsigned long long)regs[0], (unsigned long long)(lr - g_c3h_base));
    if (g_c3m_w && regs[0] == g_c3m_w) { g_c3m_t = 0; g_c3m_w = 0; LOG("[c3hint] hacking minigame over: VIOLA goes"); }   // (patch-c3pop4)
    for (int i = 0; i < g_c3x_nw; i++) if (g_c3x_w[i] == regs[0]) { g_c3x_legend = g_c3x_weapon = 0; g_c3x_nw = 0; g_c3x_keys = 0; break; }   // (patch-c3ctx1) that menu closed
}
// (patch-c3hp2, for the automatic armour) main+0x1a02a8c: the HUD's event handler (main+0x1a029e0, x0 = the HUD element, x1 = the event) on a health
// event, after asking the client actor (gEnv->pGame vt+0x70 -> IGameFramework vt+0x258 GetClientActor -> IActor vt+0xd8 GetHealthAsRoundedPercentage)
// and finding it changed: w0 = the new health in percent, x20 = the player, [x19 + 0xb0] the old value (still)
static _Atomic int g_c3_hp = -1; static _Atomic int64_t g_c3_hp_t;
int dm_c3_hp(void) { return atomic_load(&g_c3_hp); }   // (patch-c3hud1) the player's health in percent, -1 not known yet
static void c3_hp_obs(const uint64_t *regs) {
    int hp = (int)(uint32_t)regs[0], was = regs[19] >= 0x10000 ? *(const int *)(regs[19] + 0xb0) : -1;
    atomic_store(&g_c3_hp, hp); atomic_store(&g_c3_hp_t, (int64_t)now_ns());
    static int n, dbg = -1; if (dbg < 0) { const char *e = getenv("DM_C3_HEV"); dbg = e && atoi(e); }
    if (dbg && n++ < 2000) LOG("[c3hp] health %d%% (was %d%%, player %#llx)", hp, was, (unsigned long long)regs[20]);
    c3aa_health(hp, was);   // (patch-c3aa1)
}
// (patch-c3hp2, diagnostic) main+0x1a029e0: every HUD event (type = *(int *)x1; the handler switches on it): each type logged when first seen and
// whenever its fields change, to find the one that says the suit changed mode (armour / cloak)
static void c3_hev_obs(const uint64_t *regs) {
    uint64_t e = regs[1]; if (e < 0x10000) return;
    int ty = *(const int *)e; if (ty < 0 || ty >= 512) return;
    if (ty == 59) c3aa_suit((int)*(const uint32_t *)(e + 0x18));   // (patch-c3aa1) the suit's mode
    static int dbg = -1; if (dbg < 0) { const char *d = getenv("DM_C3_HEV"); dbg = d && atoi(d); } if (!dbg) return;
    uint32_t f8 = *(const uint32_t *)(e + 8), f10 = *(const uint32_t *)(e + 0x10), f18 = *(const uint32_t *)(e + 0x18);
    static uint32_t last[512][3]; static unsigned seen[512]; static int lines;
    unsigned s = seen[ty]++;
    if (lines < 4000 && (!s || last[ty][0] != f8 || last[ty][1] != f10 || last[ty][2] != f18)) {
        lines++; LOG("[c3ev] HUD event %d (#%u): +8 %#x +0x10 %#x +0x18 %#x (element %#llx)", ty, s + 1, f8, f10, f18, (unsigned long long)regs[0]); }
    last[ty][0] = f8; last[ty][1] = f10; last[ty][2] = f18;
}
// (patch-c3hudlog1, diagnostic for our own HUD) main+0x19e9eb0: the event handler of the HUD's ammo element (CHUD_Ammo: weapon, ammunition, fire mode,
// arrows, grenades; x0 element, x1 event, type = *(int *)x1). Every event logged when first seen and whenever its data change: its data are 16-byte entries
// {int kind; 8-byte value} from [event+8] to [event+0x10] (as for event 60, patch-c3en1). DM_C3_AEV=0 turns it off
// (patch-c3bow1) the weapon in hand from the ammo element's event 76 (sent at every weapon change): +4 = 0 with the bow, an item id (0x75, 0x77) with a gun
// (log 094042, the user: rifle first, then bow / rifle / bow ...). dm_c3_bow_now: 1 the bow, 0 a gun, -1 not known yet
static volatile int g_c3_hudbow = -1;
int dm_c3_bow_now(void);
void dm_c3_weapon_name(char *out, int n);   // (below)
int dm_c3_bow_now(void) {   // (c3arco1) by the names the HUD's ammo element keeps: the weapon's own ("...Bow...") or its ammunition's ("StickyArrow_Single"). The item in hand told it before
    // (0 the bow), and in the last level the aim no longer came off after the arrow (the user): that number is not always the bow's, and a Ceph weapon has it too. No name yet: the item, as before
    if (g_c3x_car) return 0;   // (c3auto) in a vehicle the item in hand is 0, as the bow
    char nm[48], wn[32]; dm_c3_ammo_name(nm, sizeof nm); dm_c3_weapon_name(wn, sizeof wn);
    if (nm[0] || wn[0]) return strstr(wn, "Bow") != NULL || strstr(nm, "Arrow") != NULL;
    return g_c3_hudbow;
}
// (c3det1) the item in hand from the same event (+4), and the detonator's: DM_C3_DET_ID=<id>[,<id>...] (hex or decimal, as [c3item] logs them; unset: not known, nothing changes)
static volatile int g_c3_item = -1, g_c3_c4;   // (c3det2) g_c3_c4: the HUD's ammo element shows the C4 (c3_ammo_obs)
static int c3_det_id(int it) {
    static int n = -1, ids[8]; if (n < 0) { n = 0; const char *e = getenv("DM_C3_DET_ID"); while (e && *e && n < 8) { char *q; long v = strtol(e, &q, 0); if (q == e) break; ids[n++] = (int)v; e = *q == ',' ? q + 1 : q; } }
    for (int k = 0; k < n; k++) if (ids[k] == it) return 1; return 0;
}
static _Atomic int64_t g_c3_am_t;   // (below: when the ammo element last updated)
int dm_c3_det_now(void);
int dm_c3_det_now(void) { return (g_c3_c4 && (int64_t)now_ns() - atomic_load(&g_c3_am_t) < 2000000000ll) || (g_c3_item >= 0 && c3_det_id(g_c3_item)); }
// (patch-c3ammo1, diagnostic) main+0x19e9100: CHUD_Ammo's update (x0 = this). It caches what it shows in the object: shorts at +0x14c +0x14e +0x150 +0x152 (the clip and ammo counts?),
// the weapon's entity id at +0x138, the fire mode at +0x148, flags at +0x156 / +0x15c / +0x15d / +0x163 / +0x164. Logged as [c3ammo] each time one of them changes (DM_C3_AMMOLOG=0 off).
static _Atomic int g_c3_scn_had;   // (c3scena1) a weapon was in hand since this HUD was built
static _Atomic int g_c3_am[4]; static _Atomic int64_t g_c3_am_t;   // (patch-c3ammo2) clip, clip size, reserve (arrows for the bow), weapon id; when last seen
int dm_c3_ammo(int *clip, int *size, int *reserve, int *weapon) {   // 1 when the HUD's ammo element updated in the last 2 s
    if ((int64_t)now_ns() - atomic_load(&g_c3_am_t) > 2000000000ll) return 0;
    *clip = atomic_load(&g_c3_am[0]); *size = atomic_load(&g_c3_am[1]); *reserve = atomic_load(&g_c3_am[2]); *weapon = atomic_load(&g_c3_am[3]); return 1;
}
// (patch-c3ammo3, diagnostic) the ammo element's whole object (first 0x200 bytes) compared word by word: each word that changed is logged as [c3amw] (offset, value,
// and the text it points to if it looks like one), to find where the arrow's type (its name) is kept. Not the per-frame flag words +0x150..+0x167. DM_C3_AMMODUMP=0 off.
static void c3_ammo_dump(const uint8_t *o) {
    static uint64_t prev[64]; static int init, n, on = -1; if (on < 0) { const char *d = getenv("DM_C3_AMMODUMP"); on = !(d && !atoi(d)); } if (!on) return;
    for (int i = 0; i < 64; i++) {
        uint64_t v = *(const uint64_t *)(o + 8 * i); if (i >= 0x150 / 8 && i < 0x168 / 8) { prev[i] = v; continue; }
        if (init && v != prev[i] && n++ < 1500) {
            const char *t = "";   // (no pointer is followed: a value that only looks like an address crashed the game)
            LOG("[c3amw] +%#x: %#llx -> %#llx (%d / %d)", 8 * i, (unsigned long long)prev[i], (unsigned long long)v, (int)(int32_t)v, (int)(int32_t)(v >> 32)); (void)t;
        }
        prev[i] = v;
    }
    init = 1;
}
static char g_c3_am_nm[2][48]; static _Atomic int g_c3_am_ni;   // (patch-c3ammo5) the "<ammo>_<mode>" text the element keeps inline at +0x68 (length at +0x50): a double buffer
void dm_c3_ammo_name(char *out, int n) { int i = atomic_load(&g_c3_am_ni); snprintf(out, (size_t)n, "%s", g_c3_am_nm[i]); }
static char g_c3_wp_nm[2][32]; static _Atomic int g_c3_wp_ni;   // (c3armi2) the weapon's own name ("CellSCAR", "Grendel", "Jackal", ...), inline at +0xf8, its length at +0xe0
void dm_c3_weapon_name(char *out, int n); void dm_c3_weapon_name(char *out, int n) { snprintf(out, (size_t)n, "%s", g_c3_wp_nm[atomic_load(&g_c3_wp_ni)]); }
static void c3_ammo_obs(const uint64_t *regs) {
    static int on = -1, n; static int64_t last[16]; if (on < 0) { const char *d = getenv("DM_C3_AMMOLOG"); on = d && atoi(d) > 0; }
    uint64_t t = regs[0]; if (t < 0x10000 || (t & 7)) return;
    const uint8_t *o = (const uint8_t *)t;
    { static _Atomic int init; (void)init; atomic_store(&g_c3_am[0], *(const int16_t *)(o + 0x14e)); atomic_store(&g_c3_am[1], *(const int16_t *)(o + 0x14c)); atomic_store(&g_c3_am[2], *(const int16_t *)(o + 0x152)); atomic_store(&g_c3_am[3], (int)*(const uint32_t *)(o + 0x138)); atomic_store(&g_c3_am_t, (int64_t)now_ns()); if (atomic_load(&g_c3_am[3])) atomic_store(&g_c3_scn_had, 1); }
    { void dm_c3_aim_drop(void) __attribute__((weak)); static int pw = -1; int w = (int)*(const uint32_t *)(o + 0x138); if (pw >= 0 && w != pw && dm_c3_aim_drop) dm_c3_aim_drop(); pw = w; }   // (c3aim1)
    { uint64_t len = *(const uint64_t *)(o + 0x50), cap = *(const uint64_t *)(o + 0x58);   // inline text only (a longer one lives on the heap: left alone)
      if (len > 0 && len < 0x30 && cap == 0x3f) { int w = atomic_load(&g_c3_am_ni) ^ 1; int j = 0; for (; j < (int)len && o[0x68 + j] >= 0x20 && o[0x68 + j] < 0x7f; j++) g_c3_am_nm[w][j] = (char)o[0x68 + j]; g_c3_am_nm[w][j] = 0; atomic_store(&g_c3_am_ni, w); } }
    { uint64_t len = *(const uint64_t *)(o + 0xe0), at = *(const uint64_t *)(o + 0xf0); int i = atomic_load(&g_c3_wp_ni), w = i ^ 1, j = 0;
      if (len < 32 && at == t + 0xf8) { for (; j < (int)len && o[0xf8 + j] > 0x20 && o[0xf8 + j] < 0x7f; j++) g_c3_wp_nm[w][j] = (char)o[0xf8 + j]; g_c3_wp_nm[w][j] = 0;
          if (strcmp(g_c3_wp_nm[w], g_c3_wp_nm[i])) atomic_store(&g_c3_wp_ni, w); } }
    { int c4 = *(const uint64_t *)(o + 0xe0) == 2 && o[0xf8] == 'C' && o[0xf9] == '4';   // (c3det2) the weapon's name, inline at +0xf8 (its length at +0xe0): "C4" = the charges and their detonator (log 214918)
      if (c4 != g_c3_c4) { g_c3_c4 = c4; static int nc; if (nc++ < 200) LOG("[c3det] %s", c4 ? "the C4 in hand: the aim button fires the charges" : "the C4 put away"); } }
    c3_ammo_dump(o);
    int64_t v[12] = { *(const int16_t *)(o + 0x14c), *(const int16_t *)(o + 0x14e), *(const int16_t *)(o + 0x150), *(const int16_t *)(o + 0x152), *(const uint16_t *)(o + 0x156),
                      *(const uint32_t *)(o + 0x138), *(const int32_t *)(o + 0x148), o[0x15c], o[0x15d], o[0x163], o[0x164], (int64_t)(*(const uint64_t *)(o + 0x68) ^ *(const uint64_t *)(o + 0x70) * 31 ^ *(const uint64_t *)(o + 0x78) * 131 ^ *(const uint64_t *)(o + 0x80) * 1031) };
    if (!on) return;
    int ch = 0; for (int i = 0; i < 12; i++) if (v[i] != last[i]) ch = 1;
    if (!ch) return; for (int i = 0; i < 12; i++) last[i] = v[i];
    char nm[41]; { int j = 0; for (; j < 40 && o[0x68 + j] >= 0x20 && o[0x68 + j] < 0x7f; j++) nm[j] = (char)o[0x68 + j]; nm[j] = 0; }   // the text kept inline in the object: "<ammo>_<mode>"
    if (n++ < 3000) LOG("[c3ammo] name '%s' this %#llx a14c %d a14e %d a150 %d a152 %d flags156 %#x weapon %#x mode148 %d b15c %d b15d %d b163 %d b164 %d", nm, (unsigned long long)t, (int)v[0], (int)v[1], (int)v[2], (int)v[3], (unsigned)v[4], (unsigned)v[5], (int)v[6], (int)v[7], (int)v[8], (int)v[9], (int)v[10]);
}
// (c3scena1) a scene in the game's engine: the HUD keeps running, but the weapon is taken from the player's hands (the ammo element's weapon id is 0) from its first frame to its
// last (log 110719: 1799.3 .. 1850.8 s, 1894.0 .. 1899.5 s). The visor and the weapon menu do that too: not them.
// (c3scena3) a level that opens with a scene (log 213826: level 6 from Replay mission): no weapon was in hand yet since it was loaded. The HUD runs and its ammo element has no weapon, or does
// not run at all: a scene too, but later, and not while the game has a hint on the screen (the player may be without a weapon there) other than the one to skip
static int c3_no_weapon(void) { return !atomic_load(&g_c3_am[3]) && (int64_t)now_ns() - atomic_load(&g_c3_am_t) < 2000000000ll; }
int dm_c3_scene(void) {
    static int64_t t0; static int was; int64_t now = (int64_t)now_ns();
    if (g_c3x_ctx == C3X_FILM && g_c3x_fkind == 1) { atomic_store(&g_c3_scn_had, 0); atomic_store(&g_c3_am_t, 0); }   // a loading screen: what the level before had in hand is over
    int first = !atomic_load(&g_c3_scn_had);
    int in = !first && !atomic_load(&g_c3_am[3]) && now - atomic_load(&g_c3_am_t) < 2000000000ll && g_c3x_ctx == C3X_GAME && !g_c3x_car && !dm_c3_visor_on();
    if (first) in = g_c3v_on >= 0 && now - g_c3v_t < 300000000 && g_c3x_ctx == C3X_GAME && !g_c3x_car && !dm_c3_visor_on()
                    && (g_c3v_on != 1 || (g_c3x_skipcut_t && now - g_c3x_skipcut_t < 10000000000ll));
    if (!in) t0 = 0; else if (!t0) t0 = now;
    int on = in && now - t0 > (first ? 1500000000ll : 700000000ll);
    if (on != was) { was = on; static int n; if (n++ < 200) LOG("[c3scene] %s", on ? first ? "no weapon since the level was loaded: its opening scene?" : "no weapon in hand: a scene?" : "the weapon is back, or a menu: over"); }
    return on;
}
static void c3_aev_obs(const uint64_t *regs) {
    { uint64_t e = regs[1]; if (e >= 0x10000 && !(e & 3) && *(const int *)e == 76) { int it = *(const int *)(e + 4), b = it == 0;
        if (g_c3x_car && it != 0 && now_ns() - g_c3x_car_t > 700000000) c3_car_set(0, "a weapon in hand");   // (c3auto)
        if (it != g_c3_item) { g_c3_item = it; static int ni; if (ni++ < 300) LOG("[c3item] weapon in hand: item %#x (%d)%s", it, it, c3_det_id(it) ? " = the detonator" : ""); }
        if (b != g_c3_hudbow) { g_c3_hudbow = b; static int n; if (n++ < 200) LOG("[c3bow] weapon in hand: %s", b ? "the bow" : "a gun"); } } }
    static int on = -1; if (on < 0) { const char *d = getenv("DM_C3_AEV"); on = d && atoi(d); } if (!on) return;   // (patch-c3ing3: off unless DM_C3_AEV=1)
    uint64_t e = regs[1]; if (e < 0x10000 || (e & 3)) return;
    int ty = *(const int *)e; if (ty < 0 || ty >= 512) return;
    uint64_t b = *(const uint64_t *)(e + 8), en = *(const uint64_t *)(e + 0x10); int n = 0;
    if (b > 0x10000 && !(b & 7) && en >= b && en - b <= 8 * 16 && !((en - b) & 15)) n = (int)((en - b) / 16);
    uint64_t h = 1469598103934665603ull; char buf[400]; int o = 0;
    for (int i = 0; i < n; i++) {
        int k = *(const int *)(b + 16 * i); uint64_t v = *(const uint64_t *)(b + 16 * i + 8); float f; uint32_t lo = (uint32_t)v; memcpy(&f, &lo, 4);
        h = (h ^ (uint64_t)k ^ v * 1099511628211ull) * 1099511628211ull;
        if (o < (int)sizeof buf - 60) o += snprintf(buf + o, sizeof buf - (size_t)o, " [%d] k%d %#llx (%d / %.3f)", i, k, (unsigned long long)v, (int)lo, (double)f);
        if (v >= 0x5000000000ull && v < 0x8000000000ull && o < (int)sizeof buf - 50) {   // (patch-c3bow0; only what looks like a heap address) a pointer to text: its first characters (a weapon's name?)
            const char *str = (const char *)v; char t[33]; int j = 0;
            while (j < 32 && str[j] >= 0x20 && str[j] < 0x7f) { t[j] = str[j]; j++; }
            if (j >= 3 && !str[j]) { t[j] = 0; o += snprintf(buf + o, sizeof buf - (size_t)o, " '%s'", t); } }
    }
    if (!n) { uint32_t w[4]; memcpy(w, (const void *)(e + 4), 16); for (int i = 0; i < 4; i++) h = (h ^ w[i]) * 1099511628211ull;
              o = snprintf(buf, sizeof buf, " raw +4 %#x +8 %#x +0xc %#x +0x10 %#x", w[0], w[1], w[2], w[3]); }
    buf[o] = 0;
    static uint64_t last[512]; static unsigned seen[512]; static int lines;
    unsigned s = seen[ty]++;
    if (lines < 6000 && (!s || last[ty] != h)) { lines++; LOG("[c3aev] ammo HUD event %d (#%u, el %#llx):%s", ty, s + 1, (unsigned long long)regs[0], buf); }
    last[ty] = h;
}
// (patch-c3en1, diagnostic for the energy ring) main+0x1a03920: the HUD element's meter setter (main+0x1a038e0, x0 element, s0 value, w1 meter index;
// HUD event 60 = [event+8] -> value +0x10, index +0x20), after rounding (min 100, +0.5) and finding it changed: w8 = the new value, w1 = which meter
// (patch-c3en2) which meter is the suit's energy: the one that goes down while the cloak is on (HUD event 59 mode 2), at least 3 times; DM_C3_ENERGY=<n>
// picks entry n of the table below instead (the log lists them). dm_c3_energy: 0..100, -1 not known yet
typedef struct { uint64_t el; int ix, v, down; uint64_t seq; } c3_meter_t;   // (c3en3) seq: the last time the game set this meter
static c3_meter_t g_c3_m[16]; static int g_c3_mn, g_c3_en_pick = -2;
static _Atomic int g_c3_det_put;   // (c3det3, dm_c3_det_step) a charge thrown and not fired yet
static void c3_en_obs(const uint64_t *regs) {
    int v = (int)(uint32_t)regs[8], ix = (int)(uint32_t)regs[1]; uint64_t el = regs[0]; int k = -1;
    for (int i = 0; i < g_c3_mn; i++) if (g_c3_m[i].el == el && g_c3_m[i].ix == ix) { k = i; break; }
    if (k < 0) { atomic_store(&g_c3_det_put, 0); atomic_store(&g_c3_scn_had, 0);   // (c3en4) a level loaded again builds a new HUD: its meter with the same index is the energy at once. It waited for three falls with the cloak on, and until then the old
        // element's frozen value stayed (a low one: the cloak's key blinked, the bar did not move). A full table: the meter set longest ago gives its place
        int down = 0; for (int i = 0; i < g_c3_mn; i++) if (g_c3_m[i].ix == ix && g_c3_m[i].down >= 3) down = 3;
        if (g_c3_mn < 16) k = g_c3_mn++; else { k = 0; for (int i = 1; i < 16; i++) if (g_c3_m[i].seq < g_c3_m[k].seq) k = i; }
        g_c3_m[k] = (c3_meter_t){el, ix, v, down, 0}; static int nm; if (nm++ < 64) LOG("[c3en] meter #%d: HUD element %#llx index %d (first value %d)%s", k, (unsigned long long)el, ix, v, down ? ": the energy, as the one before" : ""); }
    if (v < g_c3_m[k].v && atomic_load(&g_c3_suit) == 2) g_c3_m[k].down++;
    g_c3_m[k].v = v; static uint64_t en_seq; g_c3_m[k].seq = ++en_seq;   // (c3en3)
    static int dbg = -1; if (dbg < 0) { const char *d = getenv("DM_C3_HEV"); dbg = d && atoi(d); }
    static int n; if (dbg && n++ < 3000) LOG("[c3en] meter #%d = %d", k, v);
}
// (c3det3) the user: with the C4 in hand the fire key (throws a charge) and the aim key (fires them) blinked together. First the throw, then, with a charge out, the detonator; fired, the throw again.
// front_android.c tells the presses (dm_c3_det_press); the charges out stay so when the C4 is put away, until a level is loaded
static int64_t g_c3_det_in;   // since when the C4 is in hand, as dm_c3_det_step sees it
int dm_c3_det_step(void) {   // 0: no C4 in hand; 1: throw; 2: fire the charges
    if (dm_c3_det_now() != 1) { g_c3_det_in = 0; return 0; }
    if (!g_c3_det_in) g_c3_det_in = (int64_t)now_ns();
    return atomic_load(&g_c3_det_put) ? 2 : 1;
}
void dm_c3_det_press(int zr) {
    if (dm_c3_det_now() != 1) return;
    if (zr && (!g_c3_det_in || (int64_t)now_ns() - g_c3_det_in < 400000000ll)) return;   // (it is still being taken out)
    atomic_store(&g_c3_det_put, zr ? 1 : 0); static int n; if (n++ < 100) LOG("[c3det] %s (counts %d / %d / %d)", zr ? "a charge thrown: the detonator next" : "the charges fired: the throw next", atomic_load(&g_c3_am[0]), atomic_load(&g_c3_am[1]), atomic_load(&g_c3_am[2]));
}
int dm_c3_energy(void) {
    if (g_c3_en_pick == -2) { const char *e = getenv("DM_C3_ENERGY"); g_c3_en_pick = e ? atoi(e) : -1; }
    int k = g_c3_en_pick;
    if (k < 0) { int best = -1; for (int i = 0; i < g_c3_mn; i++) if (g_c3_m[i].ix == 0 && (best < 0 || g_c3_m[i].seq > g_c3_m[best].seq)) best = i; k = best;   // (c3en5) the user: the bar did not move with the armour or a jump. It waited for
        // three falls with the cloak on: a session without the cloak never found it. In 92 of the logs' sessions the meter found was index 0; the 5 others flipped between 0 and 1 (the health falls with the cloak on too, when hit): index 0 it is, from the start
           // (c3en3) of the meters that qualify, the one the game set last: a HUD rebuilt after a load or a death leaves the old element behind, and its frozen value kept the bar stuck
        static int said = -1; if (k != said && k >= 0) { said = k; LOG("[c3en] the suit's energy: meter #%d (index 0, at %d)", k, g_c3_m[k].v); } }
    return k >= 0 && k < g_c3_mn ? g_c3_m[k].v : -1;
}
static void c3_hint_install(module_t *m) {
#ifndef __ANDROID__
    (void)m; return;   // the stub reads the gate through bionic's TLS_SLOT_APP: Android only
#endif
    const char *e = getenv("DM_C3_HINT"); if (!e || !atoi(e)) return;
    static const uint32_t w_hint[4] = {0xa9be4ff4, 0xa9017bfd, 0x910043fd, 0xaa0003f3}, w_vis[4] = {0xf9400268, 0xf9407908, 0xaa1303e0, 0x2a1403e1};
    c3_icon_init(m);   // (patch-c3icon1) before the gate that uses it
    {   // (c3video1) the campaign's opening film (/Videos/Levels/Intro.usm, attractmode.xml's CampaignIntroVideo) can be skipped only from the second new game: its
        // start (main+0x1b640b0) asks whether "intro" is on record and takes the skip bit off when it is not (csel w2, w9, w8, eq at 0x1b640f8). There the
        // bit always goes on (mov w2, w8); the levels' own films are skippable already. DM_C3_SKIP_FIRST=0: as the game does
        const char *e = getenv("DM_C3_SKIP_FIRST"); static const uint32_t was = 0x1a880122, now1 = 0x2a0803e2;
        if (e && !atoi(e)) LOG("[c3video] the opening film's first view: not skippable, as the game does (DM_C3_SKIP_FIRST=0)");
        else if (0x1b640fc > m->code_end || memcmp(m->base + 0x1b640f8, &was, 4)) LOG("[c3video] [RED] main+0x1b640f8 is not the expected code: the opening film's first view cannot be skipped");
        else LOG("[c3video] %s", dm_module_code_write(m, 0x1b640f8, &now1, 4) ? "the opening film can be skipped the first time too" : "[RED] the code could not be written: the opening film's first view cannot be skipped");
    }
    c3_gate(m, 0x19caf10, w_hint, OBS_C3_HINT, c3_hint_obs, "key name -> button icon");
    c3_gate(m, 0x1a0c08c, w_vis, OBS_C3_VIS, c3_vis_obs, "CHUD_Interactive::Update, prompt shown or not");
    static const uint32_t w_rel[4] = {0xf81e0ff3, 0xa9017bfd, 0x910043fd, 0xaa0003f3};
    c3_gate(m, 0x19ca700, w_rel, OBS_C3_REL, c3_rel_obs, "CControllerButtons release (diagnostic)");
    static const uint32_t w_wpn[4] = {0xd10203a8, 0x91006116, 0x32000fe8, 0x381983bf};   // (patch-c3wm1) sub x8, x29, #0x80; add x22, x8, #0x18; mov w8, #15; sturb wzr, [x29, #-0x68]
    c3_gate(m, 0x1b87f18, w_wpn, OBS_C3_WPN, c3_wpn_obs, "CMenuWeaponCustomization::PushData, the weapon's name");
    { static const uint32_t w_grp[4] = {0xa951a7e2, 0x3952078a, 0xf94097f7, 0x91001c48};   // (c3gruppi1) ldp x2, x9, [sp, #0x118]; ldrb w10, [x28, #0x481]; ldr x23, [sp, #0x128]; add x8, x2, #7
      c3_gate(m, 0x1b88394, w_grp, OBS_C3_WGRP, c3_wgrp_obs, "CMenuWeaponCustomization::PushData, the weapon's groups"); }
    { const char *r = getenv("DM_C3_RING"); static const uint32_t w_ring[4] = {0x6d4423e9, 0x6d432beb, 0x6d4233ed, 0x6d413bef};   // ldp d9, d8 / d11, d10 / d13, d12 / d15, d14, [sp, ...]
      if (!r || atoi(r)) c3_gate(m, 0x1cfee78, w_ring, OBS_C3_RING, c3_ring_obs, "HUD layout helper: the damage ring made round (DM_C3_RING=0 off)"); }
    static const uint32_t w_hp[4] = {0x79418268, 0x321e0108, 0xb900b260, 0x79018268};   // (patch-c3hp2) ldrh w8, [x19, #0xc0]; orr w8, w8, #4; str w0, [x19, #0xb0]; strh w8, [x19, #0xc0]
    c3_gate(m, 0x1a02a8c, w_hp, OBS_C3_HP, c3_hp_obs, "HUD: the player's health changed");
    static const uint32_t w_en[4] = {0xb90002c8, 0x79418008, 0x32000108, 0x93407c35};   // (patch-c3en1) str w8, [x22]; ldrh w8, [x0, #0xc0]; orr w8, w8, #1; sxtw x21, w1
    c3_gate(m, 0x1a03920, w_en, OBS_C3_EN, c3_en_obs, "HUD meter changed (diagnostic)");
    static const uint32_t w_hev[4] = {0xa9bc5ff8, 0xa90157f6, 0xa9024ff4, 0xa9037bfd};   // (patch-c3hp2) the HUD event handler's prologue (stp x24,x23 / x22,x21 / x20,x19 / x29,x30)
    { static const uint32_t w_aev[4] = {0xd10443ff, 0xa90c67fc, 0xa90d5ff8, 0xa90e57f6};   // (patch-c3hudlog1) sub sp,#0x110; stp x28,x25; stp x24,x23; stp x22,x21
      c3_gate(m, 0x19e9eb0, w_aev, OBS_C3_AEV, c3_aev_obs, "HUD ammo element's events (diagnostic for our own HUD; DM_C3_AEV=0 off)"); }
    { static const uint32_t w_amm[4] = {0xd10483ff, 0xfd0063e8, 0xf90067fc, 0xa90d67fa};   // (patch-c3ammo1) sub sp,#0x120; str d8; str x28; stp x26,x25
      c3_gate(m, 0x19e9100, w_amm, OBS_C3_AMMO, c3_ammo_obs, "HUD ammo element update (diagnostic: ammo counts; DM_C3_AMMOLOG=0 off)"); }
    if (c3aa_enabled() || (getenv("DM_C3_HEV") && atoi(getenv("DM_C3_HEV")))) c3_gate(m, 0x1a029e0, w_hev, OBS_C3_HEV, c3_hev_obs, "HUD event handler (the suit's mode; DM_C3_HEV=1: every event)");   // (patch-c3aa1)
}
static int c3_gate(module_t *m, uint64_t off, const uint32_t want[4], int id, void (*fn)(const uint64_t *), const char *what) {
    if (off + 16 > m->code_end || memcmp(m->base + off, want, 16)) { LOG("[c3hint] [RED] main+%#llx is not the expected code (another game or version): no gate", (unsigned long long)off); return 0; }
    uint32_t *st = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (st == MAP_FAILED) { LOG("[c3hint] [RED] mmap failed"); return 0; }
    unsigned kg = (unsigned)key_value(KEY_KGATE);
    if (kg > 511) { LOG("[c3hint] [RED] key KGATE %u too large", kg); munmap(st, 4096); return 0; }
    int i = 0;
    st[i++] = 0xa9bf7bfd;                                   // stp x29, x30, [sp, #-16]!
    st[i++] = 0xd53bd05e;                                   // mrs x30, tpidr_el0
    st[i++] = 0xf9400bde;                                   // ldr x30, [x30, #16]      (bionic TLS_SLOT_APP: the guest thread slot block)
    st[i++] = 0xf94003de | (kg << 10);                      // ldr x30, [x30, #KGATE*8] (the gate address)
    st[i++] = 0xd63f03c0;                                   // blr x30
    int ret = i;
    st[i++] = 0xa8c17bfd;                                   // ldp x29, x30, [sp], #16
    for (int j = 0; j < 4; j++) st[i++] = want[j];          // the 4 prologue words, moved here
    st[i++] = 0x58000050; st[i++] = 0xd61f0200;             // ldr x16, #8 ; br x16
    uint64_t back = (uint64_t)m->base + off + 16; memcpy(&st[i], &back, 8); i += 2;
    __builtin___clear_cache((char *)st, (char *)st + 4096);
    if (mprotect(st, 4096, PROT_READ | PROT_EXEC)) { LOG("[c3hint] [RED] mprotect failed"); return 0; }
    g_c3h_base = (uint64_t)m->base;
    gate_register((uint64_t)&st[ret], "obs", id, off); gate_obs_set(id, fn);
    uint32_t site[4] = {0x58000050, 0xd61f0200}; uint64_t to = (uint64_t)st; memcpy(&site[2], &to, 8);
    if (!dm_module_code_write(m, off, site, 16)) { LOG("[c3hint] [RED] cannot write main+%#llx", (unsigned long long)off); return 0; }
    LOG("[c3hint] gate on main+%#llx (%s), stub %p, KGATE %u", (unsigned long long)off, what, (void *)st, kg); return 1;
}
// ---- (c3mappa1) the high minimap ----
// main+0x13ed908 is CHud3D::SetShaderParams just before a HUD panel's matrix (panel -> screen, four rows at sp + 0x60) goes to its shader: once for each panel and pass
// (the glow, the picture). x21 -> the panel {its mesh element, ...}, the element + 0x38 -> the render mesh, whose file name is at + 0x160 (CRenderMesh::GetSourceName). With
// the minimap High the matrix is changed right there (c3_hudmap.h): the minimap in its corner whatever the Safe Area and the picture's shape, and the game's own top left
// panels (the tutorial, the video messages, the alien weapons) under it, leaning as it does. Where the film is on a panel is read once a run from the panel's own points, at its first
// draws (gfx_vk_exec_draws.inc c3h_learn). All the panels share one matrix (log 023659), so a draw is known by its points: they fill the box the render mesh keeps (+0x134 its
// least corner, +0x140 its greatest). DM_C3_HUD3D=0: as before (the minimap's draw moved by fixed numbers, DM_C3_HUDSHIFT)
#include "c3_hudmap.h"
int dm_c3_hudsz(void) __attribute__((weak)), dm_c3_hudpos(void) __attribute__((weak));   // front_android.c: the size in percent; 0 high, 1 where the game puts it
static c3h_panel g_hm_p[C3H_N]; static _Atomic int g_hm_ok[C3H_N];   // what each panel shows, in its own space; 1 known, 2 not what was expected: left where it is
static struct { float lo[3], hi[3]; int ni; } g_hm_bb[C3H_N]; static _Atomic int g_hm_met[C3H_N];   // a panel the game draws: its box and how many indices it has
static _Atomic int g_hm_in, g_hm_calls, g_hm_want, g_hm_fail; static _Atomic int g_hm_box[4], g_hm_seen, g_hm_corner[3]; static _Atomic uint64_t g_hm_corner_t, g_hm_t; static float g_hm_ys = 1;
int dm_c3_hud3d(void), dm_c3_hud_want(void), dm_c3_hud_of(const float *lo, const float *hi, int ni), dm_c3_map_box(float b[4]); void dm_c3_hud_mesh(int panel, const float (*pos)[3], const float (*uv)[2], int nv, const unsigned *ix, int ni);
int dm_c3_hud3d(void) { return atomic_load(&g_hm_in) && !atomic_load(&g_hm_fail); }   // 0: the old way moves the minimap
int dm_c3_hud_want(void) {   // a HUD draw asks: is there a panel to get to know? (only for a while after one was met)
    static int n, quiet; if (!atomic_load(&g_hm_calls) && ++quiet == 1200) { atomic_store(&g_hm_fail, 1); LOG("[c3map] [RED] the HUD is drawn but its panels never came by: the minimap is moved by the old fixed numbers"); }
    if (atomic_load(&g_hm_want) <= 0) return 0;
    if (atomic_load(&g_hm_met[C3H_BL]) && !atomic_load(&g_hm_ok[C3H_BL]) && ++n == 1500) { atomic_store(&g_hm_fail, 1); LOG("[c3map] [RED] the minimap's panel could not be read: it is moved by the old fixed numbers"); }
    return atomic_fetch_sub(&g_hm_want, 1) > 0;
}
int dm_c3_hud_of(const float *lo, const float *hi, int ni) {   // which panel not known yet the draw is: as many indices and the same box (lo NULL: only the indices). -1 none, or one already known
    float all = 1e30f, best = 0.004f; int p = -1;   // (the draw's points are half floats, the box is not: a few parts in ten thousand apart)
    for (int i = 0; i < C3H_N; i++) { if (!atomic_load_explicit(&g_hm_met[i], memory_order_acquire) || g_hm_bb[i].ni != ni) continue;
        int known = atomic_load(&g_hm_ok[i]) != 0; if (!lo) { if (!known) return i; continue; }
        float d = c3h_off(lo, hi, g_hm_bb[i].lo, g_hm_bb[i].hi); all = fminf(all, d); if (!known && d < best) { best = d; p = i; } }
    return p >= 0 && best <= all + 0.0006f ? p : -1;   // (nearer to a panel already known: it is that one)
}
void dm_c3_hud_mesh(int panel, const float (*pos)[3], const float (*uv)[2], int nv, const unsigned *ix, int ni) {   // the panel's points, from its draw
    static const char *const N[C3H_N] = {"the minimap", "the minimap, visor open", "the top left panel", "the top left panel, alien"};
    if (panel < 0 || panel >= C3H_N || atomic_load(&g_hm_ok[panel])) return;
    int flip = c3h_flip(pos, uv, nv); float miss = c3h_measure(&g_hm_p[panel], panel, pos, uv, ix, ni, flip); int good = miss < 200;   // (points of the film, all of them together: a panel that ends a little before the frame is fine)
    atomic_store_explicit(&g_hm_ok[panel], good ? 1 : 2, memory_order_release);
    if (!good) { if (panel == C3H_BL) atomic_store(&g_hm_fail, 1); LOG("[c3map] [RED] %s does not show what was expected: %s", N[panel], panel == C3H_BL ? "it is moved by the old fixed numbers" : "left where it is"); }
    float u0 = 9, u1 = -9, v0 = 9, v1 = -9; for (int i = 0; i < nv; i++) { u0 = fminf(u0, uv[i][0]); u1 = fmaxf(u1, uv[i][0]); v0 = fminf(v0, uv[i][1]); v1 = fmaxf(v1, uv[i][1]); }
    LOG("[c3map] %s: %d points, %d triangles, film %.0f,%.0f - %.0f,%.0f%s, off %.1f", N[panel], nv, ni / 3, u0 * 800, v0 * 576, u1 * 800, v1 * 576, flip ? " (upside down)" : "", miss);
    for (int i = 0; i < nv && i < 48; i += 4) { char t[320]; int k = 0; for (int j = i; j < i + 4 && j < nv; j++) k += snprintf(t + k, sizeof t - (size_t)k, " %.4f,%.4f,%.4f@%.0f,%.0f", pos[j][0], pos[j][1], pos[j][2], uv[j][0] * 800, uv[j][1] * 576);
        LOG("[c3map]   %d:%s", i, t); }
}
int dm_c3_map_box(float b[4]) { if (!atomic_load(&g_hm_seen) || !dm_c3_hud3d()) return 0; for (int i = 0; i < 4; i++) b[i] = (float)atomic_load(&g_hm_box[i]) / 100000.0f; return 1; }   // front_android.c: where the high minimap is on the picture (left, top, right, bottom)
int dm_c3_map_corner(float c[3]);   // gfx_vk_present.c ov_c3_mapvisor: the stance man's lower right corner on the high minimap (parts of the picture) and how the minimap's lower edge leans; 0 while the HUD shows no minimap up there
int dm_c3_map_corner(float c[3]) { if (!atomic_load(&g_hm_seen) || !dm_c3_hud3d() || (int64_t)(atomic_load(&g_hm_t) - atomic_load(&g_hm_corner_t)) > 500000000) return 0; for (int i = 0; i < 3; i++) c[i] = (float)atomic_load(&g_hm_corner[i]) / 100000.0f; return 1; }
int dm_c3_pic_aspect(void) __attribute__((weak));
static _Atomic int g_hm_blue; int dm_c3_hud_blue(void); int dm_c3_hud_blue(void) { return atomic_load(&g_hm_blue); }   // gfx_vk_present.c: the HUD is light blue now, as with an alien weapon in hand (else its pale green)
static int c3_hud_tint(uint64_t hud, uint64_t t, uint64_t alien_t) {   // [CHud3D + 0x50] is its colour parameter ("clr_HUD3D_Color": four numbers at + 8), what the pixel shader multiplies the film with
    float c[4] = {1, 1, 1, 1}; if (hud >= 0x10000 && !(hud & 7)) { uint64_t q = *(const uint64_t *)(uintptr_t)(hud + 0x50); if (q >= 0x10000 && !(q & 7) && *(const uint64_t *)(uintptr_t)q == g_c3h_base + 0x28beb98) memcpy(c, (const void *)(uintptr_t)(q + 8), 16); }
    int blue = (alien_t && t - alien_t < 300000000) || c[2] > c[1] * 1.12f; static float was[3]; static int n, wb = -1; static uint64_t last;
    { uint64_t gap = t - last; last = t; if (wb >= 0 && gap > 300000000) return wb; }   // (the first frame after a menu: the alien panel comes after the minimap)
    if (n < 40 && (blue != wb || fabsf(c[0] - was[0]) + fabsf(c[1] - was[1]) + fabsf(c[2] - was[2]) > 0.1f)) { n++; wb = blue; memcpy(was, c, sizeof was); LOG("[c3map] the HUD's colour %.2f %.2f %.2f, the alien panel %s: %s", c[0], c[1], c[2], alien_t && t - alien_t < 300000000 ? "shown" : "not shown", blue ? "blue" : "green"); }
    return blue;
}
static void c3_hud3d_obs(const uint64_t *regs) {
    uint64_t d = regs[21]; if (d < 0x10000 || (d & 7)) return;
    uint64_t re = *(const uint64_t *)(uintptr_t)d; if (re < 0x10000 || (re & 7)) return;
    uint64_t rm = *(const uint64_t *)(uintptr_t)(re + 0x38); if (rm < 0x10000 || (rm & 7) || *(const uint64_t *)(uintptr_t)rm != g_c3h_base + 0x28bd5a8) return;   // (CRenderMesh's own vtable)
    const char *file = *(const char *const *)(uintptr_t)(rm + 0x160); if ((uint64_t)(uintptr_t)file < 0x10000) return;
    int p = c3h_which(file); atomic_store(&g_hm_calls, 1); uint64_t t = now_ns(); atomic_store(&g_hm_t, t);
    {   // once each: the panels the game draws
        static const char *seen[24]; static int ns; int k = 0; while (k < ns && seen[k] != file) k++;
        if (k == ns && ns < 24) { seen[ns++] = file; const float *bb = (const float *)(uintptr_t)(rm + 0x134); LOG("[c3map] the HUD draws %.60s (%d indices): box %.3f,%.3f,%.3f - %.3f,%.3f,%.3f", file, *(const int *)(uintptr_t)(re + 0x44), bb[0], bb[1], bb[2], bb[3], bb[4], bb[5]); }
    }
    if (p < 0) {   // not one of ours. None of the HUD's own names after many panels: the names are not where they were expected
        static unsigned odd; if (odd != ~0u) { if (strstr(file, "hud_")) odd = ~0u; else if (++odd > 4000) { odd = ~0u; atomic_store(&g_hm_fail, 1); LOG("[c3map] [RED] the HUD's panels are not known by name: the minimap is moved by the old fixed numbers"); } }
        return;
    }
    static uint64_t tl_t, tl2_t, bl_t; if (p == C3H_TL2) tl2_t = t;
    if (p <= C3H_BLT) atomic_store(&g_hm_blue, c3_hud_tint(regs[19], t, tl2_t));
    float *M = (float *)((uintptr_t)regs + 816 + 0x60);   // the stub's 16 bytes and _dm_gate's 800, then the game's own stack
    int ok = atomic_load_explicit(&g_hm_ok[p], memory_order_acquire);
    if (!ok) {
        if (!atomic_load(&g_hm_met[p])) { memcpy(g_hm_bb[p].lo, (const void *)(uintptr_t)(rm + 0x134), 12); memcpy(g_hm_bb[p].hi, (const void *)(uintptr_t)(rm + 0x140), 12);
            memcpy(&g_hm_bb[p].ni, (const void *)(uintptr_t)(re + 0x44), 4); atomic_store_explicit(&g_hm_met[p], 1, memory_order_release); }
        atomic_store(&g_hm_want, 40); return;
    }
    if (ok != 1 || !dm_c3_hud3d()) return;
    static int ys_known, low_ok; static float low[3], tl[4]; float s[C3H_PT][2], o[C3H_PT][2], b[4] = {0}, to[4] = {0}, T[4], l3[3]; int np = g_hm_p[p].n, a = dm_c3_pic_aspect ? dm_c3_pic_aspect() : 0; float aspect = a >= 10000 && a <= 40000 ? (float)a / 10000.0f : 20.0f / 9.0f;
    int on = c3h_points(M, &g_hm_p[p], g_hm_ys, s) && c3h_bounds((const float (*)[2])s, np, b);
    if (on && p <= C3H_BLT && !ys_known) { ys_known = 1; if (b[1] + b[3] < 1) { g_hm_ys = -g_hm_ys; on = c3h_points(M, &g_hm_p[p], g_hm_ys, s) && c3h_bounds((const float (*)[2])s, np, b); } }   // the game's own place is low: it tells which way the screen's y goes
    if (!on) { static int bad; if (p == C3H_BL && ++bad == 300) { atomic_store(&g_hm_fail, 1);
            LOG("[c3map] [RED] the minimap's place makes no sense (%.3f,%.3f - %.3f,%.3f): it is moved by the old fixed numbers", b[0], b[1], b[2], b[3]); } return; }
    int high = dm_c3_hudpos && dm_c3_hudpos() != 1, fit; float sz = dm_c3_hudsz ? (float)dm_c3_hudsz() : 80;
    if (p <= C3H_BLT) {
        fit = c3h_fit(b, aspect, sz, g_hm_ys, T); if (p == C3H_BL) bl_t = t;
        if (fit && (p == C3H_BL || t - bl_t > 500000000)) { c3h_low((const float (*)[2])s, T, aspect, g_hm_ys, low); low_ok = 1; }
    } else {
        if (low_ok) memcpy(l3, low, sizeof l3); else c3h_low_default(aspect, sz, l3);
        if (p == C3H_TL2 && t - tl_t < 100000000) { memcpy(T, tl, sizeof T); fit = 1; }   // the alien weapons' panel has a second sheet a little off the first one: moved as the first one is, the two keep their distance
        else { fit = c3h_under((const float (*)[2])s, l3, aspect, sz, g_hm_ys, T); if (p == C3H_TL && fit) { memcpy(tl, T, sizeof tl); tl_t = t; } }
        if (!atomic_load(&g_hm_seen)) high = 0;   // the game's own panels make room for the minimap once it is really up there
    }
    if (fit) { for (int i = 0; i < np; i++) c3h_move(T, g_hm_ys, s[i], o[i]); (void)c3h_bounds((const float (*)[2])o, np, to); }
    if (high && fit) c3h_apply(M, T);
    if (high && fit && (p == C3H_BL || (p == C3H_BLT && t - bl_t > 500000000))) { int ch = !atomic_load(&g_hm_seen); for (int i = 0; i < 4 && !ch; i++) ch = fabsf(to[i] - (float)atomic_load(&g_hm_box[i]) / 100000.0f) > 0.004f;   // (the key on it does not follow the HUD's sway)
        if (ch) { for (int i = 0; i < 4; i++) atomic_store(&g_hm_box[i], (int)lroundf(to[i] * 100000)); atomic_store(&g_hm_seen, 1); }
        for (int i = 0; i < 3; i++) atomic_store(&g_hm_corner[i], (int)lroundf((i < 2 ? o[4][i] : low[2]) * 100000)); atomic_store(&g_hm_corner_t, t); }   // (what is drawn on it does)
    static struct { float b[4], lo[2], hi[2]; int high, n; uint64_t t; } L[C3H_N]; typeof(L[0]) *l = &L[p];   // the log: at first, when it changes (the Safe Area, the shape), and once every 20 s with how much it moved
    if (!l->n || b[0] < l->lo[0]) l->lo[0] = b[0]; if (!l->n || b[0] > l->hi[0]) l->hi[0] = b[0]; if (!l->n || b[1] < l->lo[1]) l->lo[1] = b[1]; if (!l->n || b[1] > l->hi[1]) l->hi[1] = b[1];
    int diff = !l->n || l->high != high; for (int i = 0; i < 4 && !diff; i++) diff = fabsf(b[i] - l->b[i]) > 0.02f;
    if (l->n < 80 && (t - l->t > 20000000000ull || (diff && (!l->n || t - l->t > 1000000000)))) { l->n++;
        LOG("[c3map] %.40s: the game's place %.4f,%.4f - %.4f,%.4f (moved by %.4f,%.4f), picture %.3f, %s %.4f,%.4f - %.4f,%.4f x%.3f lean %.3f", file, b[0], b[1], b[2], b[3], l->hi[0] - l->lo[0], l->hi[1] - l->lo[1], aspect,
            !fit ? "[RED] no place for it:" : high ? "put at" : "left there; high it would be at", to[0], to[1], to[2], to[3], fit ? T[0] : 0, p <= C3H_BLT ? low[2] : fit ? T[3] : 0);
        memcpy(l->b, b, sizeof b); l->high = high; l->t = t; l->lo[0] = l->hi[0] = b[0]; l->lo[1] = l->hi[1] = b[1]; }
}
void dm_c3_look_obs(const uint64_t *regs) __attribute__((weak));   // android/c3_cam.c, in Crysis 3's build only
static void c3_hud3d_install(module_t *m) {
#ifdef __ANDROID__   // the stub reads the gate through bionic's TLS_SLOT_APP
    const char *e = getenv("DM_C3_HUD3D"); if (!dm_c3_look_obs || (e && !atoi(e))) return;
    static const uint32_t w_hud[4] = {0x79801d21, 0x8b010908, 0x79c01920, 0xb9409905};   // ldrsh x1, [x9, #0xe]; add x8, x8, x1, lsl #2; ldrsh w0, [x9, #0xc]; ldr w5, [x8, #0x98]
    if (c3_gate(m, 0x13ed908, w_hud, OBS_C3_HUD3D, c3_hud3d_obs, "CHud3D::SetShaderParams, a HUD panel's matrix")) atomic_store(&g_hm_in, 1);
#else
    (void)m;
#endif
}
static void c3_look_install(module_t *m) {   // Direct look: the finger's turn goes into the game's own. The gate is always in, whatever DM_C3_HINT says
#ifdef __ANDROID__   // the stub reads the gate through bionic's TLS_SLOT_APP
    static const uint32_t w_look[4] = {0x1e270300, 0x2d488e62, 0x1e214044, 0x1e2a0808};   // fmov s0, w24; ldp s2, s3, [x19, #0x44]; fneg s4, s2; fmul s8, s0, s10
    if (dm_c3_look_obs && !c3_gate(m, 0x179b918, w_look, OBS_C3_LOOK, dm_c3_look_obs, "CPlayerRotation::Process, the turn of this frame"))
        LOG("[c3dlook] [RED] the game's view is not where it was expected (another version of the game?): Direct look works through the gyroscope");
#else
    (void)m;
#endif
}

void load_modules(const char *dir, const char **names, int n) {
    // Map everything and parse the symbol tables first, then relocate all at once (cross-module symbols must all be in place first)
    // DM_BOOTPROF: breakdown of ① host loading (milliseconds), to set the upper bound for ③ pre-relocation / mmap
    uint64_t t0 = now_ns(), tm = 0, tp = 0, tg = 0, tr = 0, t;
    for (int i = 0; i < n; i++) {
        module_t *m = &g_mod[i];
        strlcpy(m->name, names[i], sizeof m->name);
        read_layout(m, dir);
    }
    create_keys();
    for (int i = 0; i < n; i++) {
        module_t *m = &g_mod[i];
        t = now_ns(); map_image(m, dir); tm += now_ns() - t;   // On return the code area is already read-only+execute; from here on the loader only writes data
        read_avoid(m, dir);   // the places a cheat must not write (the rewriter's own words and sites)
        if (!i) tsd_check();
        t = now_ns(); parse_dynamic(m); tp += now_ns() - t;
        t = now_ns(); register_gates(m, dir); tg += now_ns() - t;
        LOG("%s: base %p size %#zx", names[i], m->base, m->size);
        m->loaded = 1; g_loaded[g_nloaded++] = m; g_nmod++;
    }
    force_init();
    t = now_ns(); for (int i = 0; i < g_nmod; i++) relocate(&g_mod[i]); tr = now_ns() - t;
    force_check();
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) { c3_look_install(&g_mod[i]); c3_hud3d_install(&g_mod[i]); c3_hint_install(&g_mod[i]); }   // (patch-c3hint)
    preload_nros(dir);   // mapped now, relocated when the game loads them (hle_ro.c)
    { void hlecount_seal(void); hlecount_seal(); }   // DM_HLECOUNT: relocation done, seal the counting stub pages as read-only executable
    if (getenv("DM_SYMCHECK")) LOG("DM_SYMCHECK: %lu symbol lookups at load time, hash and linear disagree %lu", g_symchk_n, g_symchk_bad);
    if (g_flag.bootprof) LOG("① breakdown: mapping (read + copy + seal pages) %.1f ms, dynamic section parsing %.1f ms, gate registration %.1f ms, relocation + forced takeover %.1f ms, total %.1f ms",
                             tm / 1e6, tp / 1e6, tg / 1e6, tr / 1e6, (now_ns() - t0) / 1e6);
}

// Plays the role of rtld's InitModules (rtld+0x830): call each module's DT_INIT in forward order of the load list.
// The timing is decided by nn::init::Start: after nninitStartup and _init_libc2, before nnMain (the 4th argument callback of Start).
void run_module_inits(void) {
    for (int i = 0; i < g_nmod; i++) {
        module_t *m = &g_mod[i];
        if (!m->init || m->nro) continue;   // an NRO's init runs when the game loads it (hle_ro.c)
        LOG("%s: DT_INIT +%#llx (init_array %llu entries)", m->name, m->init, m->init_arraysz / 8);
        ((void (*)(void))(m->base + m->init))();
    }
}
