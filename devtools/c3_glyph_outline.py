#!/usr/bin/env python3
"""nx2arm-c3: a thin, soft dark line round every white picture of the Nanosuit look's keys at rest (themes/crysis3/phone_verde.png): the slim ones were lost on a bright scene.
(The cross: c3_cross_icon.py; the chevrons: c3_chevron_icon.py.) Run once, after the pictures' own tools (c3_key_style.py, c3_chevron_icon.py, c3_reload_icon.py). The explosives key's is in gfx_vk_present.c cv_expl_slim. Usage: c3_glyph_outline.py [preview.png]"""
import sys
import numpy as np
from PIL import Image, ImageFilter
from c3_chevron_icon import SHEET
DARK, S = (8, 14, 15), 4
ALONE = ((744, 0, 184), (1116, 0, 184), (1488, 0, 192), (0, 194, 192), (388, 194, 192), (1900, 2360, 140), (1500, 1262, 150), (1652, 1262, 150), (1804, 1262, 150), (480, 388, 140), (764, 388, 140), (1048, 388, 140), (440, 2860, 168))
ON_KEY = ((1440, 194, 136),)   # the picture and its key in one sprite


def line(a):   # the picture's opacity -> the line's
    return a.resize((a.width * S, a.height * S), Image.LANCZOS).filter(ImageFilter.MaxFilter(2 * int(2.2 * S) + 1)).filter(ImageFilter.GaussianBlur(1.1 * S)).resize(a.size, Image.LANCZOS).point(lambda v: int(v * .72))


def main():
    s = Image.open(SHEET).convert('RGBA'); new = []
    for x, y, n in ALONE:
        g = s.crop((x, y, x + n, y + n)); a = np.array(g).astype(int); m = Image.fromarray(np.where((a[..., :3].max(-1) > 120) & (a[..., 3] > 80), a[..., 3], 0).astype('uint8'))   # (not the soft shadow some have, nor stray faint dots)
        o = Image.new('RGBA', (n, n), DARK + (255,)); o.putalpha(line(m)); o.alpha_composite(g); s.paste(o, (x, y)); new.append(o)
    for x, y, n in ON_KEY:
        p = np.array(s.crop((x, y, x + n, y + n))).astype(float); g = np.clip((p[..., :3].min(-1) * p[..., 3] / 255 - 70) / 170, 0, 1); q = round(n * .15); g[:q] = g[-q:] = 0; g[:, :q] = g[:, -q:] = 0
        o = np.array(line(Image.fromarray((g * 255).astype('uint8')))) / 255 * (1 - g); a = p[..., 3] / 255; A = o + a * (1 - o)
        c = (np.array(DARK) * o[..., None] + p[..., :3] * (a * (1 - o))[..., None]) / np.maximum(A, 1e-6)[..., None]
        k = Image.fromarray(np.dstack([c, A * 255]).round().clip(0, 255).astype('uint8'), 'RGBA'); s.paste(k, (x, y)); new.append(k)
    s.save(SHEET)
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (9 * 200, 400), (170, 180, 184, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i % 9 * 200 + 100 - k.width // 2, i // 9 * 200 + 100 - k.height // 2))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
