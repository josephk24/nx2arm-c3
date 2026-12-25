#!/usr/bin/env python3
"""nx2arm-c3 (c3esplo2): the explosives' prompt icon of Crysis 3, a rocket launcher over a block of C4, as the touch key (gfx_vk_present.c cv_expl): the
Colour look's bitmap (130) and the Nanosuit look's (41054) in porter/mods/0100CD3010AE2000/buttons.gfxdelta. The delta holds our whole file as one
literal, so no game file is needed. Usage: c3_expl_icon.py <buttons.gfxdelta> [preview.png]"""
import json, math, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c3_buttons_recolor as R
from PIL import Image, ImageChops, ImageDraw, ImageFilter

S, N = 6, 184   # drawn S times larger; the key's own cell is 184 pixels
BLACK, RIM, RED, WHITE = (14, 16, 18), (222, 228, 230), (240, 70, 60), (255, 255, 255)   # (c3nero1) the launcher black with a thin light line round it (it was amber)


def launcher(c):
    a = math.radians(22); d = ImageDraw.Draw(im := Image.new('RGBA', (N * S, N * S)))
    for p in (((-50, -9), (34, -9), (34, 9), (-50, 9)), ((-58, -15), (-48, -9), (-48, 9), (-58, 15)), ((38, -12), (50, -7), (62, 0), (50, 7), (38, 12)),
              ((-6, 12), (6, 12), (2, 32), (-10, 32)), ((16, 12), (25, 12), (22, 26), (13, 26)), ((-2, -20), (18, -20), (18, -12), (-2, -12))):
        d.polygon([((90 + x * math.cos(a) + y * math.sin(a)) * S, (66 - x * math.sin(a) + y * math.cos(a)) * S) for x, y in p], fill=c + (255,))
    return im


def charge(c):
    k = 0.84; d = ImageDraw.Draw(im := Image.new('RGBA', (N * S, N * S))); X = lambda x, y: ((96 + x * k) * S, (113 + y * k) * S)
    for y in (-30, -6, 18): d.rounded_rectangle(X(-50, y) + X(50, y + 19), 5 * k * S, fill=c + (255,))
    for r, f in ((27, (0, 0, 0, 0)), (20, c + (255,)), (9, (0, 0, 0, 0)), (4, c + (255,))): d.ellipse(X(-r, 3 - r) + X(r, 3 + r), fill=f)
    return im


def icon(a, b, size=128, zoom=1.12):
    over, base = launcher(a), charge(b)
    if a == BLACK: m0 = over.getchannel('A').filter(ImageFilter.MaxFilter(2 * round(2.6 * S) + 1)); rim = Image.new('RGBA', over.size, RIM + (255,)); rim.putalpha(m0); rim.alpha_composite(over); over = rim
    gap = over.getchannel('A').filter(ImageFilter.GaussianBlur(2.4 * S)).point(lambda v: 0 if v > 28 else 255).filter(ImageFilter.GaussianBlur(S / 2))
    base.putalpha(ImageChops.multiply(base.getchannel('A'), gap)); base.alpha_composite(over)
    o = Image.new('RGBA', base.size); o.putalpha(base.getchannel('A').filter(ImageFilter.GaussianBlur(4 * S)).point(lambda v: int(v * 0.9))); o.alpha_composite(base)
    m = N * S * (1 - 1 / zoom) / 2; cy = -2 * S   # a little larger than on the key: here there is no cap round it
    return o.convert('RGBa').resize((size, size), Image.LANCZOS, (m, m + cy, N * S - m, N * S - m + cy)).convert('RGBA')


if __name__ == '__main__':
    p = sys.argv[1]; head, lit = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    sheet = Image.new('RGBA', (560, 280), (58, 72, 74, 255))
    for n, (cid, im) in enumerate(((130, icon(BLACK, RED)), (41054, icon(WHITE, WHITE)))):
        s, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); assert (w, h) == im.size
        q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, a = t[k:k + 4]; q += bytes((a, r * a // 255, g * a // 255, b * a // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9)
        head, lit = R.splice(head, lit, s, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d); sheet.alpha_composite(im.resize((256, 256), Image.LANCZOS), (12 + n * 280, 12))
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode()
    open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 2: sheet.save(sys.argv[2])
