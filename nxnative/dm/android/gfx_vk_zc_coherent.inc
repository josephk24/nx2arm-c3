// nx2arm-c3: do the zero-copy pools share the CPU's caches with the GPU? (gfx_vk_core.c includes this; Turnip on Qualcomm's KGSL kernel driver)
// A zero-copy pool is one memory for the game and the GPU, mapped cached for the CPU. The GPU sees a write that is still in a CPU cache only when the kernel maps the buffer
// IO-coherent for it. Qualcomm's driver asks for that (probes/vkzc.c: 0 stale words on an Adreno 830). Mesa's Turnip imports a dma-buf with KGSL flags 0: no cache mode,
// no IOCOHERENT, and then whether the GPU looks into the CPU's caches is up to the kernel. Where it does not, the GPU reads what memory held before: mostly the cache line
// was written back in time, now and then not, and one draw gets old constants or vertices for a frame. The same fault on Mali (zc_flush) showed as a flickering screen,
// videos worse. Here it is measured, not assumed, once at start-up, with a buffer made as the pools' are:
//   1. as the driver imports it: lines written by the CPU, then read by the GPU at once and 8 ms later; how many came out as they were before?
//   2. the same with the import's flags changed to write-back + IOCOHERENT (zcc_ioctl, in front of the driver's ioctl: only for imports made by zc_import)
//   3. only if 2 does not settle it: with each line cleaned by the CPU first (dc cvac), what the zc_flush quirk does before each submission
// Stale lines in 1: the pools are imported as in 2, or, if that is not clean either, zc_flush is turned on. None in 1: nothing changes.
// DM_VK_ZC_COHERENT (start-up): unset = as above; 0 = not measured, as before; 1 = coherent imports without the measure
#ifndef ZCC_DEFAULT
#define ZCC_DEFAULT 0   // off until a phone has shown it (a test patch sets -1: measure and decide)
#endif
#ifdef DM_LINUX
static VkResult zc_import(const VkMemoryAllocateInfo *ai, VkDeviceMemory *m) { return vkAllocateMemory(V.dev, ai, NULL, m); }   // (the Linux pools are not imports)
static void zc_coherent_init(void) {}
#else
#include <sys/ioctl.h>
typedef struct { uint64_t priv, priv_len, flags; uint32_t type, id; } zcc_imp;                    // struct kgsl_gpuobj_import (third_party/libadrenotools/src/hook/kgsl.h)
typedef struct { uint64_t gpuaddr, flags, size, va_len, va_addr; uint32_t id; } zcc_info;         // struct kgsl_gpuobj_info
_Static_assert(sizeof(zcc_imp) == 32 && sizeof(zcc_info) == 48, "kgsl structures");
#define ZCC_IMPORT ((uint32_t)_IOWR(0x09, 0x48, zcc_imp))
#define ZCC_INFO ((uint32_t)_IOWR(0x09, 0x47, zcc_info))
#define ZCC_DMABUF 3u                       // KGSL_USER_MEM_TYPE_DMABUF
#define ZCC_CACHEMODE (3ull << 26)          // KGSL_CACHEMODE_MASK; all set: KGSL_CACHEMODE_WRITEBACK
#define ZCC_IOCOHERENT (1ull << 31)         // KGSL_MEMFLAGS_IOCOHERENT
static void dc_cvac_range(const void *addr, size_t len);   // (below)
static int (*g_zcc_real)(int, int, void *);                // libc's ioctl; NULL: the driver's calls do not pass here
static int g_zcc;                                          // pools are imported IO-coherent
static __thread int t_zcc;                                 // this thread is importing a pool's buffer: 1 as the driver asks, 2 IO-coherent
static _Atomic uint64_t g_zcc_asked, g_zcc_kernel;         // the last pool import: the flags the driver asked for, and what the kernel says the object has
static _Atomic unsigned g_zcc_done, g_zcc_refused;         // imports made IO-coherent; refused by the kernel (made as the driver asked instead)
static int zcc_ioctl(int fd, int req, void *arg) {         // (variadic for its callers: on arm64 the third argument is in the same register)
    if (t_zcc && arg && (uint32_t)req == ZCC_IMPORT && ((zcc_imp *)arg)->type == ZCC_DMABUF) {
        zcc_imp *i = arg; uint64_t asked = i->flags;
        if (t_zcc == 2 && (asked & (ZCC_CACHEMODE | ZCC_IOCOHERENT)) != (ZCC_CACHEMODE | ZCC_IOCOHERENT)) {
            i->flags = asked | ZCC_CACHEMODE | ZCC_IOCOHERENT;
            int r = g_zcc_real(fd, req, arg);
            if (!r) { g_zcc_asked = asked; g_zcc_done++; return 0; }
            if (errno == EINTR || errno == EAGAIN) { i->flags = asked; return r; }   // the driver calls again
            g_zcc_refused++; i->flags = asked;
        }
        g_zcc_asked = asked;
        return g_zcc_real(fd, req, arg);
    }
    int r = g_zcc_real(fd, req, arg);
    if (t_zcc && !r && arg && (uint32_t)req == ZCC_INFO) g_zcc_kernel = ((zcc_info *)arg)->flags;
    return r;
}
static VkResult zc_import(const VkMemoryAllocateInfo *ai, VkDeviceMemory *m) {   // vkAllocateMemory for a pool's hardware buffer (the import's ioctl is made inside it, on this thread)
    t_zcc = g_zcc ? 2 : 1; VkResult r = vkAllocateMemory(V.dev, ai, NULL, m); t_zcc = 0; return r;
}
int vk_hook_ioctl(const char *lib, void *to, void **real);   // gfx_vk_ioctl_hook.c
static int zcc_hook(void) {   // → the pointers changed
    const char *drv = getenv("DM_VK_DRIVER"), *b = drv ? strrchr(drv, '/') : NULL; b = b ? b + 1 : drv;
    if (!b || !*b) { VKLOG("[zcc] no driver library of the app's own (DM_VK_DRIVER): its imports cannot be changed"); return 0; }
    g_zcc_real = (int (*)(int, int, void *))dlsym(RTLD_DEFAULT, "ioctl"); if (!g_zcc_real) return 0;   // (set before the first call can pass through zcc_ioctl)
    void *real; int n = vk_hook_ioctl(b, (void *)zcc_ioctl, &real);
    if (n <= 0) VKLOG("[zcc] %s: no pointer to ioctl found (%d could not be written): its imports cannot be changed", b, -n);
    return n > 0 ? n : 0;
}

// ---- the measure ----
enum { ZCC_SIZE = 1 << 20, ZCC_LINES = 512, ZCC_NLINE = ZCC_SIZE / 64 };
typedef struct { AHardwareBuffer *ahb; uint8_t *map; VkBuffer buf; VkDeviceMemory mem; } zcc_hb;
typedef struct { VkQueue q; VkCommandPool pool; VkCommandBuffer cb; VkFence f; VkBuffer rb; VkDeviceMemory rm; const uint8_t *rp; uint32_t tag; } zcc_rig;
static void zcc_hb_drop(zcc_hb *h) {
    if (h->buf) vkDestroyBuffer(V.dev, h->buf, NULL); if (h->mem) vkFreeMemory(V.dev, h->mem, NULL);
    if (h->map) munmap(h->map, ZCC_SIZE); if (h->ahb) AHardwareBuffer_release(h->ahb); memset(h, 0, sizeof *h);
}
static int zcc_hb_make(zcc_hb *h) {   // as slab_new / pool_zero_copy make a pool's
    memset(h, 0, sizeof *h);
    AHardwareBuffer_Desc d = {ZCC_SIZE, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (AHardwareBuffer_allocate(&d, &h->ahb)) { h->ahb = NULL; return 0; }
    int fd = ahb_fd(h->ahb, NULL); void *m = fd >= 0 ? mmap(NULL, ZCC_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED; if (fd >= 0) close(fd);
    if (m == MAP_FAILED) { zcc_hb_drop(h); return 0; }
    h->map = m;
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, ZCC_SIZE, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    if (vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, h->ahb, &ap) || vkCreateBuffer(V.dev, &bi, NULL, &h->buf)) { h->buf = VK_NULL_HANDLE; zcc_hb_drop(h); return 0; }
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, h->buf};
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, h->ahb};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
    if (zc_import(&ai, &h->mem)) { h->mem = VK_NULL_HANDLE; zcc_hb_drop(h); return 0; }
    if (vkBindBufferMemory(V.dev, h->buf, h->mem, 0)) { zcc_hb_drop(h); return 0; }
    return 1;
}
static void zcc_rig_drop(zcc_rig *g) {
    if (g->f) vkDestroyFence(V.dev, g->f, NULL); if (g->pool) vkDestroyCommandPool(V.dev, g->pool, NULL);
    if (g->rb) vkDestroyBuffer(V.dev, g->rb, NULL); if (g->rm) vkFreeMemory(V.dev, g->rm, NULL); memset(g, 0, sizeof *g);
}
static int zcc_rig_make(zcc_rig *g) {   // a queue, a command buffer, a fence, and a buffer the CPU reads uncached, so what it holds is what the GPU wrote there
    memset(g, 0, sizeof *g); vkGetDeviceQueue(V.dev, V.qf, 0, &g->q);
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf}; VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, ZCC_SIZE, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateCommandPool(V.dev, &pi, NULL, &g->pool)) { g->pool = VK_NULL_HANDLE; return 0; }
    VkCommandBufferAllocateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (vkAllocateCommandBuffers(V.dev, &ci, &g->cb)) return 0;
    if (vkCreateFence(V.dev, &fi, NULL, &g->f)) { g->f = VK_NULL_HANDLE; return 0; }
    if (vkCreateBuffer(V.dev, &bi, NULL, &g->rb)) { g->rb = VK_NULL_HANDLE; return 0; }
    VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, g->rb, &rq);
    uint32_t t = vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT); if (t == UINT32_MAX) return 0;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, t};
    if (vkAllocateMemory(V.dev, &ai, NULL, &g->rm)) { g->rm = VK_NULL_HANDLE; return 0; }
    void *p; if (vkBindBufferMemory(V.dev, g->rb, g->rm, 0) || vkMapMemory(V.dev, g->rm, 0, VK_WHOLE_SIZE, 0, &p)) return 0;
    g->rp = p; return 1;
}
// rounds x ZCC_LINES lines written by the CPU, a GPU copy of the whole buffer us microseconds later, and the copy read: → the lines that came out as they were before; -1: refused
static int zcc_run(zcc_rig *g, const zcc_hb *h, int clean, int rounds, int us) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkMemoryBarrier in = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT}, out = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    VkBufferCopy r = {0, 0, ZCC_SIZE}; int stale = 0;
    if (vkBeginCommandBuffer(g->cb, &bi)) return -1;
    vkCmdPipelineBarrier(g->cb, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &in, 0, NULL, 0, NULL);
    vkCmdCopyBuffer(g->cb, h->buf, g->rb, 1, &r);
    vkCmdPipelineBarrier(g->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &out, 0, NULL, 0, NULL);
    if (vkEndCommandBuffer(g->cb)) return -1;
    for (int k = 0; k < rounds; k++) {
        uint32_t tag = ++g->tag;
        for (uint32_t i = 0; i < ZCC_LINES; i++) { uint32_t l = (i * 37u + tag * 101u) % ZCC_NLINE; uint64_t *p = (uint64_t *)(void *)(h->map + l * 64u);
            for (int j = 0; j < 8; j++) p[j] = (uint64_t)tag << 32 | (l + (uint32_t)j);
            if (clean) dc_cvac_range(p, 64); }
        __sync_synchronize(); if (us) usleep((useconds_t)us);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &g->cb, 0, NULL};
        if (vkResetFences(V.dev, 1, &g->f) || vkQueueSubmit(g->q, 1, &si, g->f)) return -1;
        if (vkWaitForFences(V.dev, 1, &g->f, VK_TRUE, 3000000000ull)) { vkDeviceWaitIdle(V.dev); return -1; }
        for (uint32_t i = 0; i < ZCC_LINES; i++) { uint32_t l = (i * 37u + tag * 101u) % ZCC_NLINE; const volatile uint64_t *p = (const volatile uint64_t *)(const void *)(g->rp + l * 64u);
            stale += p[0] != ((uint64_t)tag << 32 | l) || p[7] != ((uint64_t)tag << 32 | (l + 7u)); }
    }
    return stale;
}
static void zc_coherent_init(void) {   // (vk_init: the device is there, no pool yet, the vkCmd* calls still the driver's own)
    const char *e = getenv("DM_VK_ZC_COHERENT"); int mode = e && *e ? atoi(e) : ZCC_DEFAULT;
    if (!mode || g_vk_gpu.driver != VK_DRIVER_ID_MESA_TURNIP || vk_quirk(VQ_ZC_FLUSH) || vk_quirk(VQ_ZC_UNCACHED)) return;   // (those two keep memory right by themselves)
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    int slots = zcc_hook();
    if (mode == 1) { g_zcc = slots > 0; VKLOG("[zcc] pools imported IO-coherent %s (DM_VK_ZC_COHERENT=1, not measured)", g_zcc ? "from now on" : "is not possible here"); return; }
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) { VkMemoryPropertyFlags f = V.mem.memoryTypes[i].propertyFlags;
        VKLOG("[zcc] driver memory type %u:%s%s%s", i, f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT ? " CPU-visible" : "", f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? " cached" : "", f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? " coherent" : ""); }
    enum { R = 16, RW = 8, N = R * ZCC_LINES, NW = RW * ZCC_LINES };
    zcc_rig g; zcc_hb h; int now = -1, later = -1, fixed = -1, cleaned = -1; const char *verdict = "the measure could not be made: nothing changed";
    if (zcc_rig_make(&g)) {
        if (zcc_hb_make(&h)) {
            now = zcc_run(&g, &h, 0, R, 0); if (now >= 0) later = zcc_run(&g, &h, 0, RW, 8000);
            VKLOG("[zcc] 1. as the driver imports it (flags asked %#llx, kernel %#llx, IO-coherent %s): the GPU read %d of %d lines as they were BEFORE the CPU's write; 8 ms after the write %d of %d",
                  (unsigned long long)g_zcc_asked, (unsigned long long)g_zcc_kernel, !slots ? "not known" : g_zcc_kernel & ZCC_IOCOHERENT ? "yes" : "NO", now, N, later, NW);
            if (now > 0 || later > 0) cleaned = zcc_run(&g, &h, 1, R, 0);
            zcc_hb_drop(&h);
        }
        if (now > 0 || later > 0) {
            if (slots) { g_zcc = 1; if (zcc_hb_make(&h)) { fixed = zcc_run(&g, &h, 0, R, 0); zcc_hb_drop(&h); }
                VKLOG("[zcc] 2. imported IO-coherent (flags added to %#llx, kernel %#llx, IO-coherent %s, refused %u times): stale lines %d of %d", (unsigned long long)g_zcc_asked, (unsigned long long)g_zcc_kernel,
                      g_zcc_kernel & ZCC_IOCOHERENT ? "yes" : "NO", (unsigned)g_zcc_refused, fixed, N); }
            VKLOG("[zcc] 3. cleaned by the CPU before the GPU reads: stale lines %d of %d", cleaned, N);
            if (cleaned == N && fixed != 0) { g_zcc = 0; verdict = "[RED] even cleaned lines come out stale, so the measure itself does not work here: nothing changed"; }
            else if (fixed == 0 && !g_zcc_refused) verdict = "STALE as before, right when imported IO-coherent: every pool is imported that way from here on";
            else { g_zcc = 0; g_vk_quirks[VQ_ZC_FLUSH] = 1; verdict = cleaned == 0 ? "STALE as before: the CPU's writes are cleaned before each submission (zc_flush)" : "[RED] STALE, and neither way is clean: zc_flush is on all the same"; }
        } else if (now == 0) verdict = "the GPU sees the CPU's writes: nothing to change";
    }
    zcc_rig_drop(&g); clock_gettime(CLOCK_MONOTONIC, &t1);
    VKLOG("[zcc] verdict: %s (%.0f ms)", verdict, (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6);
}
#endif
