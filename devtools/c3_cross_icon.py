#!/usr/bin/env python3
"""nx2arm-c3: the Nanosuit look's action cross picture in themes/crysis3/phone_verde.png, slimmer: a thin ring, a point in the middle, four small dots. Whole (604, 2092, 140: the editor, a sheet's
other users) and in its two parts, the ring (1656, 2888, 140) and one dot (1864, 2648, 40), which gfx_vk_present.c spreads out while the key is touched. Usage: c3_cross_icon.py [preview.png]"""
import math, sys
from PIL import Image, ImageDraw
from c3_chevron_icon import SHEET
from c3_glyph_outline import DARK, line
S = 8


def done(m, n):
    m = m.resize((n, n), Image.LANCZOS); g = Image.new('RGBA', (n, n), (252, 252, 252, 255)); g.putalpha(m); o = Image.new('RGBA', (n, n), DARK + (255,)); o.putalpha(line(m)); o.alpha_composite(g); return o


def disc(d, x, y, r, f): d.ellipse(((x - r) * S, (y - r) * S, (x + r) * S, (y + r) * S), fill=f)


def ring(n=140, r=41, w=4.6):
    m = Image.new('L', (n * S, n * S)); d = ImageDraw.Draw(m); disc(d, n / 2, n / 2, r + w / 2, 255); disc(d, n / 2, n / 2, r - w / 2, 0); disc(d, n / 2, n / 2, 5.5, 255); return m


def main():
    s = Image.open(SHEET).convert('RGBA'); m = ring(); d = ImageDraw.Draw(m)
    for a in range(4):
        x, y = 70 + 41 * math.cos(a * math.pi / 2), 70 + 41 * math.sin(a * math.pi / 2); disc(d, x, y, 12.9, 0); disc(d, x, y, 9.5, 255)
    one = Image.new('L', (40 * S, 40 * S)); disc(ImageDraw.Draw(one), 20, 20, 9.5, 255); new = [done(m, 140), done(ring(), 140), done(one, 40)]
    for g, p in zip(new, ((604, 2092), (1656, 2888), (1864, 2648))): s.paste(g, p)
    s.save(SHEET)
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (450, 150), (72, 88, 94, 255))
        for i, g in enumerate(new): v.alpha_composite(g, (i * 150 + 5, 5))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
