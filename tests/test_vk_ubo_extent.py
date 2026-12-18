"""How far a uniform buffer binding reaches (gfx_vk_exec_descriptors.inc ubo_extent, cbuf_desc; DM_VK_UBO_ROUND): the production code with the host's C compiler.

Crysis 3 Remastered gives some blocks of constants as 0x40 or 0x10 bytes while the shader reads 0x50: bound at the size given, its menu videos went missing for a
frame (docs/c3/black-flash-investigation.md).
"""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402
import host_cc  # noqa: E402

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define DM_GAME_PROGRAM_ID 0x0100CD3010AE2000ull
typedef uint64_t VkDeviceSize; typedef uintptr_t VkBuffer;
typedef struct { VkBuffer buffer; VkDeviceSize offset, range; } VkDescriptorBufferInfo;
typedef struct { int32_t stage, index; uint64_t addr, size; } p_bind_buf;
typedef struct { int16_t reg; } dmsv_bind;
typedef struct { uint64_t key; } vkshader_t;
typedef struct { uint64_t lo, hi, end, boff; VkBuffer buf; int has_inner; } vkpool_t;
static struct { p_bind_buf ubo[6][16]; } S;
static struct { struct { struct { VkDeviceSize minUniformBufferOffsetAlignment; } limits; } props; } V = {{{64}}};
enum { POOL = 1, SCRATCH = 2, SHADOW = 3, ZERO = 4 };
// a pool in two chunks, 0x10000..0x50000..0x90000, whose first buffer starts 0x100 before it
static vkpool_t P[2] = {{0x10000, 0x50000, 0x90000, 0x100, POOL, 0}, {0x50000, 0x90000, 0x90000, 0, POOL, 0}};
static vkpool_t *vk_pool_of(uint64_t a, uint64_t n) { (void)n; for (int i = 0; i < 2; i++) if (a >= P[i].lo && a < P[i].hi) return &P[i]; return NULL; }
uint32_t vk_pool_gen(void) { return 1; }
static VkBuffer vk_zero_buffer(void) { return ZERO; }
static int g_var_now, g_sub_pass, g_ubolog_n; static uint64_t g_ubolog_key, g_tex_frame, g_set_epoch = 1, g_ubd_gen = 1, g_cbpath[3], crossed, copied, shadow_from, shadow_n;
static uint8_t scratch[65536 + 256];
static uint8_t *vk_scratch(uint64_t n, uint64_t al, VkBuffer *b, VkDeviceSize *o) { (void)al; if (n > sizeof scratch) abort(); *b = SCRATCH; *o = 0; return scratch; }
static void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *d) { (void)a; (void)d; copied = n; }
static void vk_cross(int k, uint64_t a, uint64_t n, const vkpool_t *p) { (void)k; (void)a; (void)n; (void)p; crossed++; }
static void ubo_log(const vkshader_t *s, int st, int reg, uint64_t a, uint64_t n) { (void)s; (void)st; (void)reg; (void)a; (void)n; }
// a deferred update of [shadow_from, shadow_from + 16)
static int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) { if (!shadow_from || shadow_from >= a + n || shadow_from + 16 <= a) return 0; *b = SHADOW; *o = 0; shadow_n = n; return 1; }
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(...) ((void)0)
CODE
int main(int argc, char **argv) {   // harness <deferred update's address> {<address> <size>}...: buffer offset range crossed copied shadowed
    shadow_from = strtoull(argv[1], NULL, 0); vkshader_t s = {1}; dmsv_bind b = {3};
    for (int i = 2; i + 1 < argc; i += 2) { VkDescriptorBufferInfo d; crossed = copied = shadow_n = 0;
        S.ubo[0][3] = (p_bind_buf){0, 3, strtoull(argv[i], NULL, 0), strtoull(argv[i + 1], NULL, 0)}; cbuf_desc(0, &s, &b, &d);
        printf("%d %#llx %#llx %d %#llx %#llx\n", (int)d.buffer, (unsigned long long)d.offset, (unsigned long long)d.range, (int)crossed, (unsigned long long)copied, (unsigned long long)shadow_n); }
    return 0;
}
'''
POOL, SCRATCH, SHADOW, ZERO = 1, 2, 3, 4


@unittest.skipUnless(shutil.which('cc') and host_cc.ubsan(), 'a host C compiler with UBSan')
class UboExtent(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory(); d = Path(cls.dir.name)
        src = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        code = csrc.between(src, '#ifndef UBO_ROUND_DEFAULT', 'static void cbuf_desc(int st') + csrc.function(src, 'static void cbuf_desc(int st, const vkshader_t *s, const dmsv_bind *b, VkDescriptorBufferInfo *bi) {')
        (d / 'h.c').write_text(HARNESS.replace('CODE', code), encoding='utf-8')
        cls.exe = d / 'h'
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-variable', '-Wno-unused-but-set-variable', '-g', '-fsanitize=undefined', '-fno-sanitize-recover=all', str(d / 'h.c'), '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def desc(self, *binds, update=0, **env):
        e = {k: v for k, v in os.environ.items() if k != 'DM_VK_UBO_ROUND'}; e.update(env)
        out = subprocess.run([str(self.exe), hex(update), *(hex(x) for b in binds for x in b)], check=True, capture_output=True, text=True, env=e).stdout
        rows = [[int(x, 0) for x in line.split()] for line in out.splitlines()]
        self.assertEqual(len(rows), len(binds))
        return rows

    def ranges(self, *binds, **kw):
        return [r[2] for r in self.desc(*binds, **kw)]

    def test_a_binding_reaches_the_end_of_its_256_bytes(self):
        sizes = [0x10, 0x40, 0x50, 0x80, 0xff, 0x100, 0x101, 0x1f0, 0x200, 0xfff0, 0xffff, 0x10000]
        self.assertEqual(self.ranges(*((0x20000, n) for n in sizes)), [0x100, 0x100, 0x100, 0x100, 0x100, 0x100, 0x200, 0x200, 0x200, 0x10000, 0x10000, 0x10000])
        # the address is where it was: in the pool's buffer, which starts 0x100 before the pool
        self.assertEqual(self.desc((0x20000, 0x40)), [[POOL, 0x10100, 0x100, 0, 0, 0]])

    def test_no_size_and_more_than_a_descriptor_may_reach(self):
        self.assertEqual(self.ranges((0x20000, 0), (0x20000, 0x10001), (0x20000, 0x80000), (0x20000, 2**64 - 1)), [0x10000] * 4)

    def test_off_gives_the_size_as_it_is(self):
        sizes = [0x10, 0x40, 0x50, 0x101, 0xffff, 0x10000, 0x10001, 0]
        self.assertEqual(self.ranges(*((0x20000, n) for n in sizes), DM_VK_UBO_ROUND='0'), [0x10, 0x40, 0x50, 0x101, 0xffff, 0x10000, 0x10000, 0x10000])
        self.assertEqual(self.ranges((0x20000, 0x40), DM_VK_UBO_ROUND='1'), [0x100])
        self.assertEqual(self.ranges((0x20000, 0x40), DM_VK_UBO_ROUND=''), [0x100])

    def test_the_round_never_reaches_into_another_chunk_or_past_the_pool(self):
        # the last 256 bytes of a chunk and of the pool: whole, and no copy across
        self.assertEqual(self.desc((0x4ff00, 0x40), (0x8ff00, 0x10)), [[POOL, 0x40000, 0x100, 0, 0, 0], [POOL, 0x3ff00, 0x100, 0, 0, 0]])
        # a size that itself runs into the next chunk is copied whole, as before; one that runs past the pool ends with it
        self.assertEqual(self.desc((0x4ff00, 0x140)), [[SCRATCH, 0, 0x200, 1, 0x200, 0]])
        self.assertEqual(self.ranges((0x8ff00, 0x400)), [0x100])

    def test_an_address_off_the_boundary_ends_at_the_same_boundary(self):
        # (NVN does not allow one; the range still stays inside the 256 bytes: from the descriptor's own alignment below the address, 64 here)
        self.assertEqual(self.desc((0x20040, 0x20), (0x20050, 0x20)), [[POOL, 0x10140, 0xc0, 0, 0, 0], [POOL, 0x10140, 0xc0, 0, 0, 0]])

    def test_a_deferred_update_past_the_given_size_is_seen(self):
        # an inline update of bytes 0x40..0x50 of a block given as 0x40 bytes: the shadow holds it
        self.assertEqual(self.desc((0x20000, 0x40), update=0x20040), [[SHADOW, 0, 0x100, 0, 0, 0x100]])
        self.assertEqual(self.desc((0x20000, 0x40), update=0x20040, DM_VK_UBO_ROUND='0'), [[POOL, 0x10100, 0x40, 0, 0, 0]])
        self.assertEqual(self.desc((0x20000, 0x40), update=0x20100)[0][0], POOL)

    def test_no_memory_pool_is_zeros_as_before(self):
        self.assertEqual(self.desc((0x1000, 0x40), (0, 0)), [[ZERO, 0, 0x10000, 0, 0, 0]] * 2)


if __name__ == '__main__':
    unittest.main()
