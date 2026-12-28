#!/usr/bin/env python3
"""nx2arm-c3: a darker line inside the edge of every key of the Nanosuit look (themes/crysis3/phone_verde.png), as a sunken frame. Run once, last, on the finished sheet (the pictures do not reach
it); a key made again by another tool needs it again, alone: c3_key_inner.py [--only x,y,n,held ...] [preview.png]. gfx_vk_present.c CVS_KEYF has the same line for the keys drawn there"""
import sys
import numpy as np
from PIL import Image
from c3_chevron_icon import SHEET
S, REST, HELD = 4, (34, 56, 54), (38, 92, 78)
KEYS = [(700, 1620, 184, 0), (890, 1620, 150, 0), (746, 2092, 184, 1), (1270, 1620, 184, 0), (1164, 194, 136, 0), (1440, 194, 136, 0), (908, 2280, 172, 0), (1082, 2280, 172, 1)]
KEYS += [(x, 1620, 184, 1) for x in (1080, 1460, 1650, 1840)] + [(x, 1850, 184, 1) for x in (500, 690, 880)] + [(x, 1850, 150, 1) for x in (1070, 1260, 1450)]
KEYS += [(558, 0, 184, 1), (1302, 194, 136, 1), (1578, 194, 136, 1), (1842, 194, 124, 1), (126, 388, 124, 1), (366, 388, 112, 1)]
KEYS += [(186 * i, 1262, 184, i & 1) for i in range(8)] + [(142 * i, 1450, 140, i & 1) for i in range(8)] + [(186 * i, 2455, 184, i & 1) for i in range(4)]


def main():
    a = sys.argv[1:]; keys = KEYS
    if a and a[0] == '--only': keys = [tuple(map(int, v.split(','))) for v in a[1:] if ',' in v]; a = [v for v in a[1:] if ',' not in v]
    s = Image.open(SHEET).convert('RGBA'); new = []
    for x, y, n, held in keys:
        c = s.crop((x, y, x + n, y + n)); r = np.array(c)[n // 2, :n // 3]; i = int(np.argmax((r[:, 1] > 150) & (r[:, 3] > 100))); assert i, (x, y); h, q = n / 2 - i + .5, n / 184
        yy, xx = (np.mgrid[0:n * S, 0:n * S] + .5) / S - n / 2; d = np.maximum(np.maximum(abs(xx), abs(yy)) - h, abs(xx - yy) * .70710678 - h * 1.151)
        e = np.clip(.5 - (abs(d + 5.25 * q) - 2.25 * q) * S, 0, 1).reshape(n, S, n, S).mean((1, 3)); o = Image.fromarray(np.dstack([np.full((n, n, 3), HELD if held else REST), e * .8 * 255]).round().astype('uint8'), 'RGBA')
        c.alpha_composite(o); s.paste(c, (x, y)); new.append(c)
    s.save(SHEET)
    if a:
        v = Image.new('RGBA', (12 * 190, -(-len(new) // 12) * 190), (96, 106, 100, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i % 12 * 190 + 3, i // 12 * 190 + 3))
        v.convert('RGB').save(a[0])


if __name__ == '__main__': main()
