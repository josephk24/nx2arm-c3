#!/usr/bin/env python3
"""nx2arm-c3 (c3armi1): the change-weapon key's picture of Crysis 3, a rifle over two swap arrows, in the Colour look (white, yellow arrows) and the Nanosuit look (white, mint arrows): the pad's sheets
(themes/crysis3 phone.png, phone_verde.png, the sprite at 744, 0, and the pressed key at 1460, 1620) and the prompts (bitmaps 91 and 41015 of buttons.gfxdelta). The rifle is the weapon menu key's own.
Usage: c3_swap_icon.py <repository root>"""
import json, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c3_buttons_recolor as R
from PIL import Image, ImageChops, ImageDraw, ImageFilter

COL = ((245, 248, 246), (245, 248, 246))
ARROWS = ((255, 205, 45), (110, 235, 190))   # (c3armi3) in another colour than the rifle, the user's choice: yellow, mint


def rifle(sheet):   # the rifle's own coverage (0..255), eight times as large with smooth edges, pointing left (the weapon menu's points right); its halo and the gear over it left out
    im = sheet.crop((1804, 1262, 1954, 1412)); r, g, b, a = im.split(); top = ImageChops.lighter(ImageChops.lighter(r, g), b); peak = top.getextrema()[1]
    m = ImageChops.multiply(top.point(lambda v: min(255, round(v * 255 / peak))), a); ImageDraw.Draw(m).rectangle((0, 0, 150, 69), fill=0)
    m = m.resize((1200, 1200), Image.BICUBIC).filter(ImageFilter.GaussianBlur(6)).point(lambda v: max(0, min(255, round((v - 105) * 5 + 128)))).transpose(Image.FLIP_LEFT_RIGHT)
    return m.crop(m.point(lambda v: 255 * (v > 90)).getbbox())


def picture(rif, size, k, s=4):   # size: the picture's side; k: the look, 0 Colour, 1 Nanosuit
    n = size * s; u = n / 184; m = Image.new('L', (n, n)); w = 128 * u; h = w * rif.height / rif.width; m.paste(rif.resize((round(w), round(h)), Image.LANCZOS), (round(n / 2 - w / 2), round(68 * u - h / 2)))
    m2 = Image.new('L', (n, n)); d = ImageDraw.Draw(m2); cx = 92 * u; hw = 40 * u
    for y, q in ((119, 1), (147, -1)):
        y *= u; d.rectangle((min(cx - q * hw, cx + q * hw * 0.35), y - 5.2 * u, max(cx - q * hw, cx + q * hw * 0.35), y + 5.2 * u), fill=255)
        d.polygon([(cx + q * hw * 0.28, y - 13 * u), (cx + q * hw, y), (cx + q * hw * 0.28, y + 13 * u)], fill=255)
    o = Image.new('RGBA', (n, n)); o.putalpha(ImageChops.lighter(m, m2).filter(ImageFilter.GaussianBlur(4 * u)).point(lambda v: int(v * 0.75)))
    for a, c in ((m, COL[k]), (m2, ARROWS[k])): f = Image.new('RGBA', (n, n), c + (255,)); f.putalpha(a); o.alpha_composite(f)
    return o.convert('RGBa').resize((size, size), Image.LANCZOS).convert('RGBA')


def pressed(sheet, cut):   # the pressed key at 1460, 1620 without its picture: each row's own ground, from the side its corner is not cut on (cut: how far the two cut corners are left alone)
    c = sheet.crop((1460, 1620, 1644, 1804)); px = c.load()
    for y in range(28, 152):
        g = px[21, y] if y < 92 else px[160, y]
        for x in range(22, 160):
            if abs(x - y) < cut: px[x, y] = g
    return c


if __name__ == '__main__':
    root = sys.argv[1]; T = os.path.join(root, 'nxnative/dm/android/themes/crysis3'); p = os.path.join(root, 'porter/mods/0100CD3010AE2000/buttons.gfxdelta')
    sheets = [Image.open(os.path.join(T, n)).convert('RGBA') for n in ('phone.png', 'phone_verde.png')]; rif = rifle(sheets[0])
    for n, sh in zip(('phone.png', 'phone_verde.png'), sheets):
        k = n != 'phone.png'; sh.paste(picture(rif, 184, k), (744, 0)); cap = pressed(sh, 106 if k else 135); cap.alpha_composite(picture(rif, 184, k)); sh.paste(cap, (1460, 1620)); sh.save(os.path.join(T, n), optimize=True)
    head, lit = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    for k, cid in enumerate((91, 41015)):
        s, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); im = picture(rif, w, k); q = bytearray(); t = im.tobytes(); assert w == h
        for i in range(0, len(t), 4): r, g, b, a = t[i:i + 4]; q += bytes((a, r * a // 255, g * a // 255, b * a // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, s, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d); print(cid, w, h)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
