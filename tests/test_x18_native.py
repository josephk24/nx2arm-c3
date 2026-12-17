"""The guest's x18 back in the real x18 (nxnative/dm/android/x18_native.h, DM_X18_NATIVE): the production code with the host's C compiler, on stubs made by the
rewriter's own functions (patch_nso.py site_*), taken from its source since importing it rewrites a module.

LLVM's disassembler stands in for capstone here, in the rewriter's `subst` as in the choice of the instructions: random words that name x18 on a Cortex-A57.
"""
from itertools import combinations
from pathlib import Path
import ast
import ctypes
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
import nso_asm  # noqa: E402

MC, OBJDUMP = (shutil.which(x) or shutil.which(x + '-18') for x in ('llvm-mc', 'llvm-objdump'))
BRANCHES = ('b', 'bl', 'br', 'blr', 'ret', 'cbz', 'cbnz', 'tbz', 'tbnz', 'adr', 'adrp')
N = int(os.environ.get('X18_TEST_N', 3000))   # random instructions of test_back
KEY_OFF, PATCH_OFF, TEXT_N, SLOT = 0x200000, 0x210000, 0x40000, 1

HARNESS = r'''
#include "x18_native.h"
uint32_t t_back(uint32_t w, unsigned s) { int n; return x18_back(w, s, &n); }
static x18_img im(uint32_t *t, int64_t nt, uint32_t *p, int64_t np, int64_t po, int64_t key) { x18_img m = {t, nt, p, np, po, key, 0, 1}; return m; }
static void out(x18_count c, int *o) { int v[9] = {c.stubs, c.plain, c.cond, c.pcrel, c.sp, c.br, c.window, c.kept, c.strange}; memcpy(o, v, sizeof v); }
void t_check(uint32_t *t, int64_t nt, uint32_t *p, int64_t np, int64_t po, int64_t key, int *o) { x18_img m = im(t, nt, p, np, po, key); out(x18_check(&m), o); }
void t_native(uint32_t *t, int64_t nt, uint32_t *p, int64_t np, int64_t po, int64_t key, int *o) { x18_img m = im(t, nt, p, np, po, key); out(x18_native(&m), o); }
void t_short(uint32_t *t, int64_t nt, uint32_t *p, int64_t np, int64_t po, int64_t key, int *o) { x18_img m = im(t, nt, p, np, po, key); out(x18_short(&m), o); }
'''
NAMES = ('stubs', 'plain', 'cond', 'pcrel', 'sp', 'br', 'window', 'kept', 'strange')


class Ins:
    """What the rewriter reads of a capstone instruction"""
    def __init__(self, w, at, text):
        self.address, self.bytes = at, struct.pack('<I', w)
        self.mnemonic, _, self.op_str = text.partition(' ')
        imm = re.findall(r'(?<![\w])(0x[0-9a-f]+)$', self.op_str)
        v = int(imm[0], 16) if imm else None
        self.operands = [type('O', (), {'imm': v})()] * 3

    def regs_access(self): raise ValueError   # regs_in goes on with the operand text


class Dis:
    """word, address → Ins, through llvm-objdump; a whole batch at a time (load), since a process an instruction is slow"""
    def __init__(self, tmp): self.tmp, self.seen = Path(tmp), {}

    def load(self, words):
        """[(word, address)], the ones PC-relative text does not matter for at any address"""
        todo = sorted({(w, at) for w, at in words if (w, at) not in self.seen}, key=lambda x: x[1])
        if not todo: return
        (self.tmp / 'a.s').write_text('.text\n' + ''.join(f'.inst {w:#x}\n' for w, _ in todo))
        subprocess.run([MC, '-triple=aarch64-linux-gnu', '-filetype=obj', '-o', str(self.tmp / 'a.o'), str(self.tmp / 'a.s')], check=True)
        r = subprocess.run([OBJDUMP, '-d', '--mcpu=cortex-a57', '--no-show-raw-insn', str(self.tmp / 'a.o')], check=True, capture_output=True, text=True).stdout
        got = {}
        for line in r.splitlines():
            m = re.match(r'\s*([0-9a-f]+):\s+(.*)$', line)
            if m: got[int(m.group(1), 16)] = re.sub(r'\s+', ' ', re.sub(r'\s*(<.*>|//.*)$', '', m.group(2))).strip()
        for i, (w, at) in enumerate(todo):
            t = got.get(4 * i, '<unknown>')
            if t.split(' ')[0] in BRANCHES or t.startswith('b.') or re.match(r'(ldr|ldrsw|prfm) [^\[]*$', t):   # printed for 4 * i: move the target to where the word is
                def move(m, pg=t.startswith('adrp ')):
                    v = int(m.group(0), 16); v -= 1 << 64 if v >> 63 else 0
                    return hex((v - ((4 * i & ~0xFFF) if pg else 4 * i) + ((at & ~0xFFF) if pg else at)) & 0xFFFFFFFFFFFFFFFF)
                t = re.sub(r'0x[0-9a-f]+$', move, t)
            self.seen[w, at] = t

    def __call__(self, w, at):
        self.load([(w, at)]); t = self.seen[w, at]
        assert '<unknown>' not in t and 'udf' not in t, hex(w)
        return Ins(w, at, t)


def rewriter(dis):
    """patch_nso.py's stub functions, writing into a patch area of their own"""
    want = {'here', 'emit', 'emit_tp', 'emit_key_addr', 'emit_slot_addr', 'regset', 'num', 'has18', 'regs_in', 'pick', 'subst', 'sp_delta', 'site_plain', 'site_sp', 'site_cond', 'site_pcrel',
            'site_br', 'site_br_tab', 'site_blr', 'site_br_call', 'site_window', 'site_retry_window', 'site_sysreg_read', 'site_tpidr_write'}
    tree = ast.parse((TOOLS / 'patch_nso.py').read_text(encoding='utf-8'))
    ns = {k: v for k, v in vars(nso_asm).items() if not k.startswith('__')}
    ns.update(struct=struct, re=re, combinations=combinations, dis=dis, patch=bytearray(), fix=[], tpbase=[], TARGET='android', PATCH_OFF=PATCH_OFF, KEY_PAGE_OFF=KEY_OFF,
              KEY_INDEX={k: i for i, k in enumerate(('K18', 'KTLS', 'KTLR', 'KGATE'))})
    body = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in want]
    assert {n.name for n in body} == want
    exec(compile(ast.Module(body, []), 'patch_nso.py', 'exec'), ns)
    return ns


def canonical(w):
    """the registers an exclusive or acquire / release instruction does not use are all ones, as every assembler writes them"""
    if (w >> 24) & 63 != 8: return True
    other, load, pair = (w >> 23) & 1, (w >> 22) & 1, (w >> 21) & 1
    return (not (other or load) or (w >> 16) & 31 == 31) and (pair and not other or (w >> 10) & 31 == 31)


def x18_text(dis, rnd, n):
    """n random instructions that name x18 and are no branch: [(word, text)]"""
    out, seen = [], set()
    tops = [rnd.getrandbits(32) for _ in range(40 * n)]
    words = []
    for w in tops:
        for p in rnd.sample((0, 5, 10, 16), rnd.choice((1, 1, 1, 2, 3))): w = (w & ~(31 << p)) | 18 << p
        words.append(w)
    dis.load([(w, 0) for w in words])
    for w in words:
        t = dis.seen[w, 0]
        if 'unknown' in t or t.startswith('udf') or not re.search(r'\b[xw]18\b', t) or w in seen or not canonical(w): continue
        m = t.split(' ')[0]
        if m in BRANCHES or m.startswith('b.') or (m in ('ldr', 'ldrsw', 'prfm') and '[' not in t): continue
        seen.add(w); out.append((w, t))
        if len(out) == n: break
    return out


def stand_ins(w, t):
    """the words `subst` may try for (w, t), to disassemble them all at once"""
    used = {int(x) for x in re.findall(r'\b[xw](\d+)\b', t)}; s = next(r for r in range(16) if r not in used)
    pos = [p for p in (0, 5, 10, 16) if (w >> p) & 31 == 18]; out = []
    for k in range(1, len(pos) + 1):
        for c in combinations(pos, k):
            v = w
            for p in c: v = (v & ~(31 << p)) | s << p
            out.append(v)
    return out


@unittest.skipUnless(shutil.which('cc') and MC and OBJDUMP, 'a C compiler and LLVM\'s llvm-mc and llvm-objdump')
class X18Native(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(); d = Path(cls.tmp.name)
        (d / 'h.c').write_text(HARNESS)
        subprocess.run(['cc', '-O1', '-Wall', '-Werror', '-shared', '-fPIC', '-I', str(ROOT / 'nxnative/dm/android'), '-o', str(d / 'h.so'), str(d / 'h.c')], check=True)
        cls.lib = ctypes.CDLL(str(d / 'h.so')); cls.lib.t_back.restype = ctypes.c_uint32
        cls.dis = Dis(d)

    @classmethod
    def tearDownClass(cls): cls.tmp.cleanup()

    def test_back(self):
        """x18_back undoes the rewriter's subst on every kind of instruction that names x18"""
        rnd = random.Random(N); ins = x18_text(self.dis, rnd, N); self.assertEqual(len(ins), N)
        ns = rewriter(self.dis); self.dis.load([(v, 0) for w, t in ins for v in stand_ins(w, t)])
        bad, kinds = [], set()
        for w, t in ins:
            i = Ins(w, 0, t)
            try: s, _ = ns['pick'](ns['regs_in'](i)); v = ns['subst'](i, s)
            except RuntimeError: continue   # the rewriter itself stops there
            kinds.add(i.mnemonic); b = self.lib.t_back(v, s)
            if b != w: bad.append((w, v, b))
        # the same instruction in other bits is as good (a repeating bit mask's rotation, a register the instruction does not use): subst goes by the text as well
        self.dis.load([(b, 0) for _, _, b in bad]); bad = [f'{w:08x} {self.dis.seen[w, 0]} -> {v:08x} -> {b:08x}' for w, v, b in bad if self.dis.seen[b, 0] != self.dis.seen[w, 0]]
        self.assertGreater(len(kinds), 80)
        self.assertEqual(bad, [], f'{len(bad)} of {len(ins)}')

    def module(self, seed, n=500):
        """a text with x18 sites of every kind and its patch area: (original text, rewritten text, patch area, {kind: sites})"""
        rnd = random.Random(seed); d = self.dis; ns = rewriter(d); A = nso_asm
        text = [rnd.choice((0xD503201F, 0xAA0103E0, 0xF9400021, 0x14000010, 0x94000020, 0xD65F03C0)) for _ in range(TEXT_N)]
        sites, at = [], 0x1000
        def place(words):
            nonlocal at
            a = at; text[a // 4:a // 4 + len(words)] = words; at += 4 * (len(words) + rnd.randrange(0, 6)); return a
        ins = [(w, t) for w, t in x18_text(d, rnd, 2 * n) if not re.match(r'(ldx|ldax|stx|stlx)', t) and not re.search(r'\[sp.*(\]!|\], #)', t) and not re.search(r'^\S+ (w?sp),', t)][:n]
        for w, t in ins: sites.append(('plain', place([w]), None))
        for w in (0xF81F0FF2, 0xA9BF4BF1, 0xF84107F2): sites.append(('plain', place([w]), None))                      # str x18, [sp, #-16]!; stp x17, x18, [sp, #-16]!; ldr x18, [sp], #16
        for w in (0x9100025F, 0xCB3263FF): sites.append(('sp', place([w]), None))                                   # mov sp, x18; sub sp, sp, x18
        for k in range(24):
            a = at; far = rnd.randrange(-0x400, 0x400) * 4; o = (far >> 2)
            place([(rnd.choice((0x34000000, 0xB4000000, 0x35000000, 0xB5000000)) | (o & 0x7FFFF) << 5 | 18) if k % 2 else
                   (rnd.choice((0x36000000, 0x37000000)) | rnd.getrandbits(1) << 31 | rnd.randrange(32) << 19 | (o & 0x3FFF) << 5 | 18)]); sites.append(('cond', a, None))
            a = at; to = rnd.randrange(0, 0x180000)
            place([(0x90000000 | ((to >> 12) - (a >> 12) & 3) << 29 | (((to >> 12) - (a >> 12)) >> 2 & 0x7FFFF) << 5 | 18) if k % 2 else
                   (0x10000000 | ((a + far + k) - a & 3) << 29 | ((far + k) >> 2 & 0x7FFFF) << 5 | 18)]); sites.append(('pcrel', a, None))
        for k in range(8):
            sites.append(('br', place([0xD61F0240]), (0x2000 + 64 * k, 5))); sites.append(('br_tab', place([0xD61F0240]), [0x3000, 0x3010 + 4 * k, 0x3000]))
            sites.append(('blr', place([0xD63F0240]), None)); sites.append(('br_call', place([0xD61F0240]), None))
        #          ldxr x18, [x0]; add x18, x18, #1; stxr w1, x18, [x0]; cbnz w1, -12
        win = [[0xC85F7C12, 0x91000652, 0xC8017C12, 0x35FFFFA1],
               [0x885FFC12, 0x6B03025F, 0x54000081, 0x8801FC02, 0x35FFFF81],      # ldaxr w18, [x0]; cmp w18, w3; b.ne +16; stlxr w1, w2, [x0]; cbnz w1, -16
               [0xC85F7E51, 0x8B040231, 0xC8107E51]]                             # ldxr x17, [x18]; add x17, x17, x4; stxr w16, x17, [x18]
        for k in range(12): w = win[k % 3]; sites.append(('window', place(w), len(w)))
        # a retry block: ldxr x17, [x10]; cmp x18, x17; b.eq onto the stxr of the window before it (ldxr x17, [x10]; cmp x18, x17; b.ne retry; stxr w16, x18, [x10]; cbnz w16, retry)
        a = place([0xC85F7D51, 0xEB11025F, 0x54000061, 0xC8107D52, 0x35000030, 0xD503201F]); r = a + 20
        text[a // 4 + 5:a // 4 + 8] = [0xC85F7D51, 0xEB11025F, 0x54000000 | ((a + 12 - (r + 8)) >> 2 & 0x7FFFF) << 5]; at = max(at, r + 32)
        sites.append(('window', a, 5)); sites.append(('retry', r, (a + 12, 2)))
        self.assertLess(at, 4 * TEXT_N)
        orig = list(text); get = lambda o: d(orig[o // 4], o)
        d.load([(orig[o // 4], o) for _, o, _ in sites])
        d.load([(v, o) for k, o, _ in sites if k == 'plain' for v in stand_ins(orig[o // 4], d.seen[orig[o // 4], o])])
        rnd.shuffle(sites)
        for k, o, x in sites:
            if rnd.random() < .05: ns['site_sysreg_read'](d(0xD53BD040 | 3, o), 'KTLS')       # other slots' stubs in between stay as they are
            seg = lambda a, n: [get(a + 4 * i) for i in range(n)]
            st = (ns['site_plain'](get(o)) if k == 'plain' else ns['site_sp'](get(o)) if k == 'sp' else ns['site_cond'](get(o)) if k == 'cond' else ns['site_pcrel'](get(o)) if k == 'pcrel' else
                  ns['site_br'](get(o), *x) if k == 'br' else ns['site_br_tab'](get(o), x) if k == 'br_tab' else ns['site_blr'](get(o)) if k == 'blr' else ns['site_br_call'](get(o)) if k == 'br_call' else
                  ns['site_window'](seg(o, x))[0] if k == 'window' else ns['site_retry_window']([(seg(o, 3), o + 12), (seg(*x), x[0] + 4 * x[1])]))
            text[o // 4] = nso_asm.B(o, st)
        return orig, text, list(struct.unpack(f'<{len(ns["patch"]) // 4}I', ns['patch'])), sites

    def run_c(self, name, text, patch):
        t = (ctypes.c_uint32 * len(text))(*text); p = (ctypes.c_uint32 * len(patch))(*patch); o = (ctypes.c_int * 9)(); q = ctypes.c_int64
        getattr(self.lib, name)(t, q(len(text)), p, q(len(patch)), q(PATCH_OFF), q(KEY_OFF), o)
        return list(t), list(p), dict(zip(NAMES, o))

    def test_native(self):
        """every site gets its own instruction back, and no stub reads the slot any more"""
        orig, text, patch, sites = self.module(1)
        t, p, c = self.run_c('t_check', text, patch); self.assertEqual((t, p, c['stubs'], c['strange']), (text, patch, len(sites), 0))
        t, p, c = self.run_c('t_native', text, patch)
        wrong = [(k, hex(o), hex(orig[o // 4]), hex(t[o // 4])) for k, o, _ in sites if t[o // 4] != orig[o // 4]]
        self.assertEqual(wrong, []); self.assertEqual(t, orig); self.assertEqual((c['kept'], c['strange'], c['stubs']), (0, 0, len(sites)))
        self.assertEqual((c['window'], c['sp'], c['br']), (14, 2, 32))
        # the stubs themselves (what a site that kept its own runs): x18 in, x18 out
        for i, w in enumerate(patch):
            if w != p[i]: self.assertTrue(p[i] == 0x14000005 or p[i] & 0xFFFFFFE0 == 0xAA1203E0 or p[i] & 0xFFE0FFFF == 0xAA0003F2, hex(p[i]))
        self.assertEqual(sum(w == 0x14000005 for w in p) - sum(w == 0x14000005 for w in patch), len(sites))

    def test_kept(self):
        """a site whose stub is not understood, or that something else branches to, keeps it, on the same x18"""
        orig, text, patch, sites = self.module(2, 40)
        k, o, _ = next(s for s in sites if s[0] == 'plain'); i = nso_asm_target(text[o // 4], o) - PATCH_OFF >> 2
        text[8] = nso_asm.B(32, PATCH_OFF + 4 * i)   # a word of data, or another branch
        t, p, c = self.run_c('t_native', text, patch); s, tt = patch[i] & 31, patch[i] >> 10 & 31
        self.assertEqual((c['kept'], t[o // 4]), (1, text[o // 4]))
        self.assertEqual([p[i], p[i + 1], p[i + 6], p[i + 7], p[i + 8], p[i + 9], p[i + 10]],
                         [patch[i], 0x14000005, 0xAA1203E0 | s, patch[i + 7], 0xAA0003F2 | s << 16, patch[i + 9], patch[i + 10]])

    def test_strange(self):
        """a use of the slot in an unknown form is reported, so that the module stays as it is"""
        orig, text, patch, sites = self.module(3, 40)
        i = nso_asm_target(text[next(o for k, o, _ in sites if k == 'plain') // 4], next(o for k, o, _ in sites if k == 'plain')) - PATCH_OFF >> 2
        for at, w in ((i + 8, 0xD503201F), (i + 5, 0xD503201F)):   # no store back; no sum of block and slot
            bad = list(patch); bad[at] = w; self.assertEqual(self.run_c('t_check', text, bad)[2]['strange'], 1)

    def test_short(self):
        orig, text, patch, sites = self.module(4, 200); t, p, c = self.run_c('t_short', text, patch); self.assertEqual(t, text)
        n = sum(k == 'plain' for k, *_ in sites); self.assertEqual((c['plain'], c['kept']), (n, len(sites) - n))
        for k, o, _ in sites:
            if k != 'plain': continue
            i = nso_asm_target(text[o // 4], o) - PATCH_OFF >> 2; s, tt = patch[i] & 31, patch[i] >> 10 & 31
            self.assertEqual(p[i:i + 7], [patch[i], 0xD53BD040 | tt, nso_asm.LDRX(tt, tt, 2), nso_asm.LDRX(s, tt, SLOT), patch[i + 7], nso_asm.STRX(s, tt, SLOT), patch[i + 9]])
            self.assertEqual(nso_asm_target(p[i + 7], PATCH_OFF + 4 * (i + 7)), o + 4)


def nso_asm_target(w, at):
    assert w >> 26 == 5; v = w & 0x3FFFFFF
    return at + 4 * (v - (1 << 26) if v >> 25 else v)


if __name__ == '__main__': unittest.main()
