#!/usr/bin/env python3
"""nx2arm-c3: the weapon menu's hexagons with the picture of the part they change in place of the letter, the same on the touch keys and beside the weapon: sight, barrel, under the barrel, ammo, arrows, how hard
the bow is drawn (loader.c c3_wm_icon's order, 1 to 6). The touch keys' in a row of their own under themes/crysis3/phone_verde.png (4 + 202 k, 3346, 200 each: gfx_vk_present.c ov_c3_partkey); the prompts' in
the frames 106..111 of the "Button" clip, no longer used (pictures 42191 + 10 k of porter/mods/0100CD3010AE2000/buttons.gfxdelta). Usage: c3_part_hexagons.py [preview.png]"""
import json, math, struct, sys, zlib
from PIL import Image, ImageDraw, ImageFilter
import c3_buttons_recolor as R
from c3_chevron_icon import SHEET, DELTA
from c3_weapon_hexagons import EDGE, TONE
S, ROW, CELL = 4, 3346, 200
PARTS = [(1, 'A'), (2, 'X'), (3, 'Y'), (4, 'B'), (5, 'B'), (6, 'X')]   # part, the letter whose tone it has


def picture(part, n, k):   # the picture in white; k: pixels for one unit, the hexagon's half width is 88 units
    im = Image.new('L', (n * S, n * S)); d = ImageDraw.Draw(im); m = n * S / 2; f = k * S; P = lambda x, y: (m + x * f, m + y * f)
    box = lambda x0, y0, x1, y1, v=255: d.rectangle(P(x0, y0) + P(x1, y1), fill=v)
    line = lambda pts, w: d.line([P(*p) for p in pts], fill=255, width=round(w * f), joint='curve')
    if part == 1:
        d.ellipse(P(-33, -33) + P(33, 33), outline=255, width=round(6 * f)); d.ellipse(P(-4.5, -4.5) + P(4.5, 4.5), fill=255)
        for a, b in (((-51, 0), (-15, 0)), ((15, 0), (51, 0)), ((0, -51), (0, -15)), ((0, 15), (0, 51))): line([a, b], 6)
    elif part == 2:
        box(-62, -5, 6, 5); box(4, -16, 62, 16)
        for x in (19, 33, 47): box(x, -8, x + 5, 8, 0)
    elif part == 3:
        box(-60, -28, 60, -15); box(34, -42, 40, -28); box(-40, -10, 24, 4); d.polygon([P(-16, 4), P(8, 4), P(0, 41), P(-22, 41)], fill=255)
    elif part == 4:
        for x in (-29, 0, 29): box(x - 9.5, -12, x + 9.5, 30); d.pieslice(P(x - 9.5, -42) + P(x + 9.5, 18), 180, 360, fill=255); box(x - 11, 34, x + 11, 40)
    elif part == 5:
        line([(-46, 32), (34, -24)], 7); d.polygon([P(55, -39), P(21, -30), P(38, -6)], fill=255)
        for t in (0, 14): x, y = -46 + t, 32 - t * .7; line([(x, y), (x - 6, y - 19)], 6); line([(x, y), (x + 18, y + 7)], 6)
    else:
        for x in (-46, -14, 18): d.polygon([P(x, -32), P(x + 13, -32), P(x + 32, 0), P(x + 13, 32), P(x, 32), P(x + 19, 0)], fill=255)
    return im


def hexagon(part, L, n, r):
    N = n * S; m = N / 2; P = lambda q: [(m + q * S * math.cos(k * math.pi / 3), m + q * S * math.sin(k * math.pi / 3)) for k in range(6)]; c = TONE[L]
    im = Image.new('RGBA', (N, N)); k = Image.new('L', im.size); ImageDraw.Draw(k).polygon(P(r), fill=255); g = Image.new('RGBA', im.size); d = ImageDraw.Draw(g)
    for y in range(N): t = min(1, max(0, (y / S - n / 2 + r * .87) / (1.74 * r))); d.line((0, y, N, y), fill=tuple(round(v * (.86 - .30 * t)) for v in c) + (235,))
    im.paste(g, (0, 0), k); d = ImageDraw.Draw(im); a = P(r * .89); d.line(a + a[:2], fill=tuple(round(v * .42) for v in c) + (255,), width=round(r * .06 * S), joint='curve')
    a = P(r); d.line(a + a[:2], fill=EDGE, width=round(r * .055 * S), joint='curve')
    w = picture(part, n, r / 88); o = Image.new('RGBA', im.size, (6, 14, 14, 0)); o.putalpha(w.filter(ImageFilter.GaussianBlur(r * .03 * S)).point(lambda v: int(v * .7))); im.alpha_composite(o)
    o = Image.new('RGBA', im.size, (252, 252, 252, 0)); o.putalpha(w); im.alpha_composite(o); return im.convert('RGBa').resize((n, n), Image.LANCZOS).convert('RGBA')


def main():
    s = Image.open(SHEET).convert('RGBA'); o = Image.new('RGBA', (s.width, ROW + CELL + 2)); o.paste(s.crop((0, 0, s.width, min(s.height, ROW - 2))), (0, 0)); new = [hexagon(p, L, CELL, 96) for p, L in PARTS]
    for i, g in enumerate(new): o.paste(g, (4 + 202 * i, ROW))
    o.save(SHEET); head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    for p, L in PARTS:
        cid = 42181 + 10 * p; i, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); im = hexagon(p, L, w, w * .44); new.append(im); q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, v = t[k:k + 4]; q += bytes((v, r * v // 255, g * v // 255, b * v // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, i, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (205 * 6, 340), (40, 48, 46, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i % 6 * 205 + 2, 2 if i < 6 else 206))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
