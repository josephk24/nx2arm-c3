// nx2arm-c3 (black flashes, DM_C3_DRVTEST=1): the Vulkan driver's own switches, changed while the game runs. Mesa's Turnip picks for each render pass whether to draw it in the
// GPU's tile memory (gmem) or straight to memory (sysmem), from what the same pass did before, and keeps a low-resolution depth (LRZ) beside each depth buffer: state a draw's
// inputs say nothing about. It re-reads its debug flags from a file while it runs (TU_DEBUG_FILE, Mesa's docs/drivers/freedreno.rst), so one run can compare the modes
// (gfx_vk_c3_drvtest.inc). A file of its own: its functions are weak where they are called, so the other files may travel in a patch without it.
// Build with C3_DRVTEST_DEFAULT 1 for a test patch that leaves env.txt alone. Only with a driver of the app's (DM_VK_DRIVER); Qualcomm's has no such file.
#include "gfx_vk.h"
#include <fcntl.h>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef C3_DRVTEST_DEFAULT
#define C3_DRVTEST_DEFAULT 0
#endif
#define C3_DRV_FIRST "sysmem"   // the mode from the start on (gfx_vk_c3_drvtest.inc changes it). Not nolrz: depth buffers made while the environment says so have no LRZ for good
int c3_drv_test(void); void c3_drv_init(void); int c3_drv_set(const char *flags); void c3_drv_log(void);
static char g_flags[512], g_mlog[512];   // the flags' file, the driver's own log
int c3_drv_test(void) { static int on = -1; if (on < 0) { const char *e = getenv("DM_C3_DRVTEST"); on = e ? atoi(e) > 0 : C3_DRVTEST_DEFAULT; } return on; }
// Which of the switches the driver's library knows at all: its strings, read on a thread of their own (about 15 MB)
static void *c3_drv_scan(void *path) {
    static const char *const name[] = {"TU_DEBUG_FILE", "TU_AUTOTUNE_ALGO", "TU_AUTOTUNE_FLAGS", "tu_autotune_algorithm", "prefer_sysmem", "profiled_imm", "preempt_optimize", "tune_small", "noconcurrentresolves",
                                       "noconcurrentunresolves", "nobinmerging", "3d_load", "nolrz", "nocb"};
    char yes[400] = "", no[400] = ""; struct stat st; int fd = open(path, O_RDONLY | O_CLOEXEC); free(path);
    if (fd < 0) return NULL;
    void *m = fstat(fd, &st) || st.st_size <= 0 ? MAP_FAILED : mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0); close(fd);
    if (m == MAP_FAILED) return NULL;
    for (unsigned i = 0; i < sizeof name / sizeof *name; i++) { char *t = memmem(m, (size_t)st.st_size, name[i], strlen(name[i])) ? yes : no; size_t k = strlen(t); snprintf(t + k, sizeof yes - k, " %s", name[i]); }
    munmap(m, (size_t)st.st_size);
    VKLOG("[c3drv] the driver's library knows:%s; not:%s", *yes ? yes : " none", *no ? no : " none"); return NULL;
}
// 1: the driver has been told. It watches the file from a thread of its own, hence the short sleep: the next frame's passes are recorded with the new flags
int c3_drv_set(const char *flags) {
    static char cur[160]; static int have; size_t n = strlen(flags);
    if (!g_flags[0]) return 0;
    if (have && !strcmp(cur, flags)) return 1;
    int fd = open(g_flags, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600), ok = fd >= 0 && write(fd, flags, n) == (ssize_t)n; if (fd >= 0) close(fd);
    if (!ok) { static int said; if (!said++) VKLOG("[RED] [c3drv] cannot write %s: the driver's mode does not change", g_flags); return 0; }
    snprintf(cur, sizeof cur, "%s", flags); if (have) usleep(5000); have = 1; return 1;
}
void c3_drv_init(void) {   // before the driver is loaded (vk_init): it reads its environment once, when the first instance is made
    const char *root = getenv("DM_ROOT"), *drv = getenv("DM_VK_DRIVER"); if (!c3_drv_test()) return;
    if (!root || !*root || !drv || drv[0] != '/') { VKLOG("[c3drv] no driver of the app's own (DM_VK_DRIVER): its modes are not tested"); return; }
    snprintf(g_mlog, sizeof g_mlog, "%s/c3_tu_log.txt", root); snprintf(g_flags, sizeof g_flags, "%s/c3_tu_debug", root); unlink(g_mlog);
    if (!c3_drv_set(C3_DRV_FIRST)) { g_flags[0] = 0; return; }
    // TU_DEBUG too: a driver that knows no TU_DEBUG_FILE then stays in this mode for the whole run, and the test still says whether the flashes go with it
    setenv("TU_DEBUG", "startup," C3_DRV_FIRST, 0); setenv("TU_DEBUG_FILE", g_flags, 0); setenv("MESA_LOG_FILE", g_mlog, 0);
    const char *td = getenv("TU_DEBUG"), *tf = getenv("TU_DEBUG_FILE"), *ta = getenv("TU_AUTOTUNE_ALGO");
    VKLOG("[c3drv] test of the driver's modes: TU_DEBUG=%s, TU_DEBUG_FILE=%s, TU_AUTOTUNE_ALGO=%s", td ? td : "", tf ? tf : "", ta ? ta : "(unset)");
    pthread_t t; char *p = strdup(drv); if (p && pthread_create(&t, NULL, c3_drv_scan, p)) free(p); else if (p) pthread_detach(t);
}
void c3_drv_log(void) {   // what the driver wrote into its own log since the last call
    static off_t at; static int lines; static char b[16384]; if (!g_mlog[0] || lines >= 120) return;
    int fd = open(g_mlog, O_RDONLY | O_CLOEXEC); if (fd < 0) return;
    ssize_t n = pread(fd, b, sizeof b - 1, at); close(fd); if (n <= 0) return;
    b[n] = 0; char *s = b, *e; while (lines < 120 && (e = strchr(s, '\n'))) { *e = 0; lines++; VKLOG("[c3drv] driver: %s", s); s = e + 1; }
    at += s - b;
}
