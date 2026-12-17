// nx2arm-c3: a library's calls to libc's ioctl passed through a function of ours (gfx_vk_zc_coherent.inc: the Vulkan driver's KGSL imports).
// The library's GOT holds the address of ioctl; every such pointer in its writable segments is changed to ours. Found by their value, so the kind of relocation that wrote them
// (a PLT slot, a data pointer, packed or not) does not matter, and it works for a library in a linker namespace of its own (adrenotools): dl_iterate_phdr lists them all.
// A source of its own: <link.h> brings <elf.h>, whose types the host's dm.h defines again for the guest's modules
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

typedef struct { const char *name; void *from, *to; int slots, failed; } hook_t;
static int hook_lib(struct dl_phdr_info *li, size_t sz, void *ctx) {
    (void)sz; hook_t *s = ctx; const char *nm = li->dlpi_name ? li->dlpi_name : "", *b = strrchr(nm, '/'); b = b ? b + 1 : nm;
    if (strcmp(b, s->name)) return 0;
    uintptr_t pg = (uintptr_t)sysconf(_SC_PAGESIZE), rlo = 0, rhi = 0;
    for (int p = 0; p < li->dlpi_phnum; p++) if (li->dlpi_phdr[p].p_type == PT_GNU_RELRO) { rlo = li->dlpi_addr + li->dlpi_phdr[p].p_vaddr; rhi = rlo + li->dlpi_phdr[p].p_memsz; }
    for (int p = 0; p < li->dlpi_phnum; p++) {
        const ElfW(Phdr) *h = &li->dlpi_phdr[p]; if (h->p_type != PT_LOAD || !(h->p_flags & PF_W) || !(h->p_flags & PF_R)) continue;
        uintptr_t a = (li->dlpi_addr + h->p_vaddr + 7) & ~(uintptr_t)7, e = li->dlpi_addr + h->p_vaddr + h->p_filesz;
        for (; a + 8 <= e; a += 8) {
            if (*(void *const volatile *)a != s->from) continue;
            void *page = (void *)(a & ~(pg - 1)); int ro = a >= rlo && a < rhi;   // (relocated once by the linker, then read-only)
            if (ro && mprotect(page, pg, PROT_READ | PROT_WRITE)) { s->failed++; continue; }
            *(void *volatile *)a = s->to; s->slots++;
            if (ro) mprotect(page, pg, PROT_READ);
        }
    }
    return 0;
}
// lib: the library's file name; to: int (*)(int fd, int request, void *arg); *real: libc's. → the pointers changed, 0: none found (-n: n found that could not be written)
int vk_hook_ioctl(const char *lib, void *to, void **real) {
    *real = dlsym(RTLD_DEFAULT, "ioctl"); if (!*real || !lib || !*lib) return 0;
    hook_t s = {lib, *real, to, 0, 0}; dl_iterate_phdr(hook_lib, &s);
    return s.slots ? s.slots : -s.failed;
}
