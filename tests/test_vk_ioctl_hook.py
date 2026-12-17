"""gfx_vk_ioctl_hook.c: a library's calls to ioctl passed through a function of the host's.

The source is compiled as it is, with a small library that calls ioctl the way a Vulkan driver does (through its GOT, read-only after relocation), opened with
dlopen. Checked: the library's calls reach the replacement and their results come back, another library's do not, and an unknown library name changes nothing.
"""
import shutil
import subprocess
import tempfile
import textwrap
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_ioctl_hook.c'
CC = shutil.which('clang') or shutil.which('gcc')

DRIVER = '''
#include <sys/ioctl.h>
int call(int fd, unsigned long req, void *arg) { return ioctl(fd, req, arg); }
int (*pointer(void))(int, unsigned long, ...) { static int (*const volatile p)(int, unsigned long, ...) = ioctl; return p; }
'''
MAIN = '''
#include <dlfcn.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>
int vk_hook_ioctl(const char *lib, void *to, void **real);
static int (*g_real)(int, int, void *); static int g_seen;
static int mine(int fd, int req, void *arg) { g_seen++; if ((unsigned)req == 0xC0200948u) { *(int *)arg = 42; return 7; } return g_real(fd, req, arg); }
int main(int c, char **v) {
    void *a = dlopen(v[1], RTLD_NOW | RTLD_LOCAL), *b = dlopen(v[2], RTLD_NOW | RTLD_LOCAL), *real; if (!a || !b) { puts(dlerror()); return 2; }
    int (*ca)(int, unsigned long, void *) = dlsym(a, "call"), (*cb)(int, unsigned long, void *) = dlsym(b, "call");
    int p[2], n = 0, x = 0; if (pipe(p) || write(p[1], "abc", 3) != 3) return 3;
    if (vk_hook_ioctl("libnone.so", (void *)mine, &real)) return 4;
    g_real = (int (*)(int, int, void *))dlsym(RTLD_DEFAULT, "ioctl");
    int slots = vk_hook_ioctl("libdrv.so", (void *)mine, &real);
    if (slots < 1) { printf("slots %d\\n", slots); return 5; }
    if ((void *)g_real != real) return 6;
    if (ca(p[0], FIONREAD, &n) || n != 3 || g_seen != 1) return 7;          // through the replacement, to libc's and back
    if (ca(-1, 0xC0200948ul, &x) != 7 || x != 42 || g_seen != 2) return 8;  // answered by the replacement
    n = 0; if (cb(p[0], FIONREAD, &n) || n != 3 || g_seen != 2) return 9;   // the other library: untouched
    printf("ok %d\\n", slots); return 0;
}
'''


@unittest.skipUnless(CC, 'no C compiler')
class IoctlHook(unittest.TestCase):
    def build(self, d, flags):
        (d / 'drv.c').write_text(DRIVER)
        (d / 'main.c').write_text(MAIN)
        for name in ('libdrv.so', 'libother.so'):
            subprocess.run([CC, '-shared', '-fPIC', '-O1', *flags, str(d / 'drv.c'), '-o', str(d / name)], check=True, capture_output=True)
        subprocess.run([CC, '-D_GNU_SOURCE', '-O1', str(d / 'main.c'), str(SRC), '-ldl', '-o', str(d / 'main')], check=True, capture_output=True)

    def check(self, flags):
        with tempfile.TemporaryDirectory() as t:
            d = Path(t)
            self.build(d, flags)
            r = subprocess.run([str(d / 'main'), str(d / 'libdrv.so'), str(d / 'libother.so')], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_read_only_got(self):
        """Full RELRO, as Android's linker leaves a library: the pointers lie in pages that are read-only by then."""
        self.check(['-Wl,-z,relro', '-Wl,-z,now'])

    def test_no_plt(self):
        self.check(['-fno-plt', '-Wl,-z,relro', '-Wl,-z,now'])


if __name__ == '__main__':
    unittest.main()
