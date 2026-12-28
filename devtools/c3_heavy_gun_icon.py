#!/usr/bin/env python3
"""nx2arm-c3: the two pictures the Nanosuit look's keys take while a heavy gun is used: the gun on the melee key (tear it off its mount: an arrow up beside it) and the way out on Y (let it go), as the vehicles' own key.
In themes/crysis3/phone_verde.png (the way out at 1374, 2884, the gun at 1515, 2884, 140 each; gfx_vk_present.c ov_c3_gunkey) and in the prompts: the gun is 42001 (frame 87, the one jump / crouch
key's old hint, which is no longer used), the way out is the vehicles' 43111. Usage: c3_heavy_gun_icon.py [preview.png]"""
import json, struct, sys, zlib
import numpy as np
from PIL import Image, ImageDraw, ImageFilter
import c3_buttons_recolor as R
from c3_chevron_icon import SHEET, DELTA
from c3_glyph_outline import DARK, line


def white(g, side):   # the picture alone in white, its longer side
    a = np.array(g).astype(int); m = Image.fromarray(np.where(a[..., :3].max(-1) > 130, a[..., 3], 0).astype('uint8')); m = m.crop(m.point(lambda v: 255 if v > 100 else 0).getbbox()); f = side / max(m.size)
    return m.resize((round(m.width * f), round(m.height * f)), Image.LANCZOS)


def cell(m, n, shadow=0):
    k = Image.new('L', (n, n)); k.paste(m, ((n - m.width) // 2, (n - m.height) // 2)); o = Image.new('RGBA', (n, n), DARK + (255,) if not shadow else (0, 0, 0, 255))
    o.putalpha(line(k) if not shadow else k.filter(ImageFilter.GaussianBlur(shadow)).point(lambda v: int(v * .8))); w = Image.new('RGBA', (n, n), (252, 252, 252, 255)); w.putalpha(k); o.alpha_composite(w); return o


def off(g, n):   # the gun and, in its free corner, an arrow up: off the mount. n: the cell's side, the drawing made for 184
    S = 8; o = Image.new('L', (184 * S, 184 * S)); m = white(g, 104 * S); o.paste(m, (86 * S - m.width // 2, 100 * S - m.height // 2)); d = ImageDraw.Draw(o); x, y0, y1, r = 131 * S, 84 * S, 42 * S, 3.5 * S
    d.rectangle([x - r, y1 + 12 * S, x + r, y0], fill=255); d.ellipse([x - r, y0 - r, x + r, y0 + r], fill=255); d.polygon([(x, y1 - 3 * S), (x - 13 * S, y1 + 15 * S), (x + 13 * S, y1 + 15 * S)], fill=255)
    b = o.getbbox(); o = o.crop(b); f = n / 184 / S; return o.resize((round(o.width * f), round(o.height * f)), Image.LANCZOS)


def main():
    s = Image.open(SHEET).convert('RGBA'); head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'; B = {t[2]: t for t in R.bitmaps(lit)}
    i, e, _, w, h, _ = B[43111]; a = np.frombuffer(zlib.decompress(lit[i + (6 if struct.unpack_from('<H', lit, i)[0] & 63 == 63 else 2) + 7:e]), 'uint8').reshape(h, w, 4).astype(float)
    out = Image.fromarray(np.dstack([a[..., 1:] * 255 / np.maximum(a[..., :1], 1), a[..., :1]]).clip(0, 255).astype('uint8'), 'RGBA'); gun = s.crop((1040, 2644, 1248, 2852)); new = [cell(white(out, 76), 140), cell(off(gun, 184), 140)]
    s.paste(new[0], (1374, 2884)); s.paste(new[1], (1515, 2884)); s.save(SHEET)
    i, e, _, w, h, _ = B[42001]; im = cell(off(gun, 150), w, 3); new.append(im); q = bytearray(); t = im.tobytes()
    for k in range(0, len(t), 4): r, g, b, v = t[k:k + 4]; q += bytes((v, r * v // 255, g * v // 255, b * v // 255))
    d = struct.pack('<HBHH', 42001, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, i, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (150 * len(new), 150), (72, 88, 94, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i * 150 + 5, 5))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
