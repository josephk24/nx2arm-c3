#!/usr/bin/env python3
"""nx2arm-c3 (c3menutasti1): the cloak's prompt icon of Crysis 3 (40001, white, both looks), the touch key's own crossed eye (gfx_vk_present.c cv_eye, ringed 0), in
porter/mods/0100CD3010AE2000/buttons.gfxdelta. Usage: c3_eye_icon.py <buttons.gfxdelta>"""
import json, math, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c3_buttons_recolor as R
from PIL import Image, ImageFilter


def eye(w, h, s=4, th=1.25):   # the eye 0.66 r wide each way: it fills the picture's width but for the halo
    r = w * s / 2 / 0.66 * 0.86; a, b = r * 0.66, r * 0.37; q = (a * a + b * b) / (2 * b); k = q - b; t = r * 0.029 * th; bx, bt, gap = r * 0.48, r * 0.031 * th, r * 0.060
    m = Image.new('L', (w * s, h * s)); px = m.load()
    for y in range(h * s):
        for x in range(w * s):
            X, Y = x + 0.5 - w * s / 2, y + 0.5 - h * s / 2; ax, ay, l = abs(X), abs(Y), math.hypot(X, Y)
            lid = (math.hypot(ax - a, ay) if (ax - a) * k > ay * a else abs(math.hypot(ax, ay + k) - q)) - t
            u, v = (X - Y) * 0.70710678, abs((X + Y) * 0.70710678); bar = math.hypot(max(abs(u) - bx * 1.41421356, 0), v) - bt
            px[x, y] = max(0, min(255, round(255 * (0.5 - min(max(min(lid, l - r * 0.170), gap - bar), bar)))))
    o = Image.new('RGBA', m.size); o.putalpha(m.filter(ImageFilter.GaussianBlur(3 * s)).point(lambda v: int(v * 0.9))); f = Image.new('RGBA', m.size, (255, 255, 255, 255)); f.putalpha(m); o.alpha_composite(f)
    return o.convert('RGBa').resize((w, h), Image.LANCZOS).convert('RGBA')


if __name__ == '__main__':
    p = sys.argv[1]; head, lit = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    s, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == 40001); im = eye(w, h); q = bytearray(); t = im.tobytes(); print(40001, w, h)
    for k in range(0, len(t), 4): r, g, b, a = t[k:k + 4]; q += bytes((a, r * a // 255, g * a // 255, b * a // 255))
    d = struct.pack('<HBHH', 40001, 5, w, h) + zlib.compress(bytes(q), 9)
    head, lit = R.splice(head, lit, s, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
