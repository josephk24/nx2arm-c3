#!/usr/bin/env python3
"""nx2arm-c3: the Nanosuit look's hexagons of the weapon menu, one soft tone each (not the arrows' own colours), the same on the touch keys (themes/crysis3/phone_verde.png: A, B, X, Y at 612, 2884,
150 each, 152 apart, and a light veil for a pressed one) and beside the weapon (the prompts 42151, 42161, 42171, 42181 in porter/mods/0100CD3010AE2000/buttons.gfxdelta).
Usage: c3_weapon_hexagons.py [preview.png]"""
import json, math, struct, sys, zlib
from PIL import Image, ImageDraw, ImageFont
import c3_buttons_recolor as R
from c3_chevron_icon import SHEET, DELTA
S, FONT, EDGE = 4, '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', (170, 236, 212, 255)
TONE = {'A': (190, 120, 112), 'B': (146, 134, 196), 'X': (84, 146, 176), 'Y': (96, 160, 112)}


def hexagon(L, n, r):   # L None: the veil
    im = Image.new('RGBA', (n * S, n * S)); m = n * S / 2; P = lambda q: [(m + q * S * math.cos(k * math.pi / 3), m + q * S * math.sin(k * math.pi / 3)) for k in range(6)]; k = Image.new('L', im.size); ImageDraw.Draw(k).polygon(P(r), fill=255)
    if L is None: im.paste((255, 255, 255, 80), (0, 0), k); return im.resize((n, n), Image.LANCZOS)
    c = TONE[L]; g = Image.new('RGBA', im.size); d = ImageDraw.Draw(g)
    for y in range(n * S): t = min(1, max(0, (y / S - n / 2 + r * .87) / (1.74 * r))); d.line((0, y, n * S, y), fill=tuple(round(v * (.86 - .30 * t)) for v in c) + (235,))
    im.paste(g, (0, 0), k); d = ImageDraw.Draw(im); a = P(r * .89); d.line(a + a[:2], fill=tuple(round(v * .42) for v in c) + (255,), width=round(r * .06 * S), joint='curve')
    a = P(r); d.line(a + a[:2], fill=EDGE, width=round(r * .055 * S), joint='curve'); d.text((m, m), L, font=ImageFont.truetype(FONT, round(r * .95 * S)), fill=(255, 255, 255, 255), anchor='mm')
    return im.convert('RGBa').resize((n, n), Image.LANCZOS).convert('RGBA')


def main():
    s = Image.open(SHEET).convert('RGBA'); new = [hexagon(L, 150, 70) for L in ('A', 'B', 'X', 'Y', None)]
    for i, g in enumerate(new): s.paste(g, (612 + 152 * i, 2884))
    s.save(SHEET); head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    for cid, L in ((42151, 'A'), (42161, 'B'), (42171, 'X'), (42181, 'Y')):
        i, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); im = hexagon(L, w, w * .44); new.append(im); q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, v = t[k:k + 4]; q += bytes((v, r * v // 255, g * v // 255, b * v // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, i, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (155 * len(new), 155), (40, 48, 46, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i * 155 + 2, 2))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
