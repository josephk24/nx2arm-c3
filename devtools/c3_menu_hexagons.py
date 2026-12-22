#!/usr/bin/env python3
"""nx2arm-c3: draws the menus' plain keys (states plain / plainheld, and the back arrow c3back) of the crysis3 gamepad theme as white
flat-topped hexagons, in their own cells of the atlas; everything else in the sheet stays as it is.
Usage: c3_menu_hexagons.py theme.tsv in.png out.png"""
import math, sys
from PIL import Image, ImageDraw, ImageFilter, ImageFont

FONT = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
S = 4   # drawn this much larger, then reduced
LETTER = {'a': 'A', 'b': 'B', 'x': 'X', 'y': 'Y', 'l': 'L', 'r': 'R', 'zl': 'ZL'}


def hexagon(c, r): return [(c + r * math.cos(math.radians(60 * k)), c + r * math.sin(math.radians(60 * k))) for k in range(6)]


def key(size, name, held):
    n = size * S; c = n / 2; r = n * (0.485 if held else 0.455); edge = n * 0.030
    im = Image.new('RGBA', (n, n), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    d.polygon(hexagon(c, r), fill=(232, 236, 239, 255))
    d.polygon(hexagon(c, r - edge * 1.1547), fill=(0, 0, 0, 0)); d.polygon(hexagon(c, r - edge * 1.1547), fill=(160, 178, 178, 190) if held else (16, 24, 26, 150))
    art = Image.new('L', (n, n), 0); a = ImageDraw.Draw(art)
    if name in LETTER:
        t = LETTER[name]; f = ImageFont.truetype(FONT, int(n * (0.32 if len(t) > 1 else 0.48))); b = a.textbbox((0, 0), t, font=f)
        a.text((c - (b[0] + b[2]) / 2, c - (b[1] + b[3]) / 2), t, font=f, fill=255)
    elif name == 'back':
        w, h, s = n * 0.25, n * 0.19, n * 0.075
        a.polygon([(c - w, c), (c - w * 0.1, c - h), (c - w * 0.1, c - s), (c + w, c - s), (c + w, c + s), (c - w * 0.1, c + s), (c - w * 0.1, c + h)], fill=255)
    else:
        h, w = n * 0.19, n * 0.23; p = [(0, -h), (w, h * 0.85), (-w, h * 0.85)]
        q = {'up': p, 'down': [(x, -y) for x, y in p], 'left': [(y, x) for x, y in p], 'right': [(-y, x) for x, y in p]}[name]
        a.polygon([(c + x, c + y) for x, y in q], fill=255)
    if held: im.paste((16, 24, 26, 255), (0, 0), art.filter(ImageFilter.MaxFilter(2 * S + 1)))
    im.paste((255, 255, 255, 255), (0, 0), art)
    return im.resize((size, size), Image.LANCZOS)


def main(tsv, src, dst):
    im = Image.open(src).convert('RGBA'); done = {}
    for line in open(tsv, encoding='utf-8'):
        p = line.rstrip('\n').split('\t')
        if p[0] != 'sprite' or p[1] != 'phone': continue
        ctl, way, st = p[2:5]; x, y, w, h = map(int, p[5:9])
        if ctl == 'c3back' and st in ('idle', 'held'): name, held = 'back', st == 'held'
        elif st in ('plain', 'plainheld') and (ctl in LETTER or ctl.startswith('dpad')): name, held = LETTER.get(ctl) and ctl or (way if ctl == 'dpad' else ctl[5:]), st == 'plainheld'
        else: continue
        if done.setdefault((x, y), (name, held)) != (name, held): raise SystemExit(f'{ctl} {st}: its cell is shared with another key')
        im.paste(key(w, name, held), (x, y))
    im.save(dst); print(f'{dst}: {len(done)} keys')


if __name__ == '__main__': main(*sys.argv[1:4])
