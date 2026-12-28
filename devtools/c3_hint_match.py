#!/usr/bin/env python3
"""nx2arm-c3: the Nanosuit look's hints of play (the game's prompts, porter/mods/0100CD3010AE2000/buttons.gfxdelta) take the very pictures of the keys (themes/crysis3/phone_verde.png):
some were thicker, blurred or of another size. Each keeps the size its hint had, over a soft shadow (a hint has no key round it). Run after the keys' own tools. Usage: c3_hint_match.py [preview.png]"""
import json, struct, sys, zlib
import numpy as np
from PIL import Image, ImageFilter
import c3_buttons_recolor as R
from c3_chevron_icon import SHEET, DELTA
#          hint: the key's picture; the hint's longer side
HINTS = {41000: (1652, 1262, 150, 81), 41006: (1500, 1262, 150, 81), 41018: (1116, 0, 184, 80), 41021: (1488, 0, 192, 81), 41024: (0, 194, 192, 84), 41048: (764, 388, 140, 98)}


def main():
    s = Image.open(SHEET).convert('RGBA'); head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'; new = []
    for cid, (x, y, n, side) in HINTS.items():
        i, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); a = np.array(s.crop((x, y, x + n, y + n))); m = (a[..., 3] > 130) & (a[..., :3].max(-1) > 120); r, c = np.where(m)
        g = Image.fromarray(a, 'RGBA').crop((c.min() - 3, r.min() - 3, c.max() + 4, r.max() + 4)); f = side / max(c.max() - c.min() + 1, r.max() - r.min() + 1); g = g.convert('RGBa').resize((round(g.width * f), round(g.height * f)), Image.LANCZOS).convert('RGBA')
        t = Image.new('RGBA', (w, h)); t.alpha_composite(g, ((w - g.width) // 2, (h - g.height) // 2)); im = Image.new('RGBA', (w, h)); im.putalpha(t.getchannel('A').filter(ImageFilter.GaussianBlur(3)).point(lambda v: int(v * .8))); im.alpha_composite(t); new.append(im)
        q = bytearray(); b = im.tobytes()
        for k in range(0, len(b), 4): u, v, z, o = b[k:k + 4]; q += bytes((o, u * o // 255, v * o // 255, z * o // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, i, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (140 * len(new), 140), (72, 88, 94, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i * 140 + 6, 6))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
