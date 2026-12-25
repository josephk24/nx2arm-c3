#!/usr/bin/env python3
"""nx2arm-c3 (c3salto1): the jump / crouch key's prompt icons of Crysis 3, the touch key's own picture (gfx_vk_present.c SP_CHV*): two chevrons up, a thin line, one down. The Colour
look's bitmap (40021: mint and blue) and the Nanosuit look's (42011: white) in porter/mods/0100CD3010AE2000/buttons.gfxdelta. Usage: c3_jump_icon.py <buttons.gfxdelta> [preview.png]"""
import json, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c3_buttons_recolor as R
from PIL import Image, ImageDraw, ImageFilter

UP, DOWN, LINE, HALF = (-0.60, -0.23), 0.54, 0.15, 0.56   # centres in key radii, the chevrons' unit (gfx_vk_present.c has the same)


def chevron(d, x, y, u, up, col):   # unit u: arms from +-0.9 to the middle, 0.52 high, the ends cut upright
    s = 1 if up else -1; k = 0.52 / 0.9; t = 0.125 * (1 + k * k) ** 0.5
    P = [(-0.9, 0.26 - t), (0, -0.26 - t), (0.9, 0.26 - t), (0.9, 0.26 + t), (0, -0.26 + t), (-0.9, 0.26 + t)]
    d.polygon([(x + px * u, y + s * py * u) for px, py in P], fill=col)


def jump(w, h, white, s=4, r=None):   # r: the key's radius in pixels
    r = (r or min(w, h) / 2 * 1.02) * s; f = Image.new('RGBA', (w * s, h * s)); d = ImageDraw.Draw(f); cx, cy = w * s / 2, h * s / 2
    a, b = ((255, 255, 255, 255),) * 2 if white else ((135, 210, 185, 255), (70, 150, 255, 255))   # SP_MINT, SP_BLUE
    for y in UP: chevron(d, cx, cy + y * r, HALF * r, True, a)
    chevron(d, cx, cy + DOWN * r, HALF * r, False, b); d.rectangle((cx - 0.42 * r, cy + (LINE - 0.011) * r, cx + 0.42 * r, cy + (LINE + 0.011) * r), fill=a[:3] + (130,))
    al = f.getchannel('A'); o = Image.new('RGBA', f.size); o.putalpha(al.filter(ImageFilter.GaussianBlur(3 * s)).point(lambda v: int(v * 0.8))); o.alpha_composite(f)
    return o.convert('RGBa').resize((w, h), Image.LANCZOS).convert('RGBA')


if __name__ == '__main__':
    p = sys.argv[1]; head, lit = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    sheet = Image.new('RGBA', (560, 280), (58, 72, 74, 255))
    for n, cid in enumerate((40021, 42011)):
        s, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); im = jump(w, h, n == 1); print(cid, w, h)
        q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, a = t[k:k + 4]; q += bytes((a, r * a // 255, g * a // 255, b * a // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9)
        head, lit = R.splice(head, lit, s, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d); sheet.alpha_composite(im.resize((256, 256), Image.LANCZOS), (12 + n * 280, 12))
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode()
    open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 2: sheet.save(sys.argv[2])
