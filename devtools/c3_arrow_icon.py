#!/usr/bin/env python3
"""nx2arm-c3 (c3arcopic1): the bow with its arrow on the fire key of Crysis 3, by the kind of arrow, and the arrow's tip alone for the counter: each in its colour and in
grey (none left). Drawn into free cells of the phone skins' sheets (gfx_vk_present.c ov_c3_arrowtex has the same places). Usage: c3_arrow_icon.py <repository> [preview.png | --redraw]   (--redraw: over the pictures already there)"""
import math, sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter

Z, N, T = 1024, 168, 84   # the drawing's side; the cells: the bow, the tip
KINDS = (('n', (80, 220, 100)), ('e', (20, 205, 240)), ('x', (255, 84, 62)), ('a', (255, 160, 30)))
GREY = (134, 144, 150)
BOW = (((744, 2456), (912, 2456), (1080, 2456), (1248, 2456)), ((1432, 2280), (1600, 2280), (1604, 1808), (1772, 1808)))   # in colour, in grey
TIP = ((1872, 0), (972, 1092))   # two cells of four tips each, 2 x 2


def rot(p, a=math.pi / 4): return p[0] * math.cos(a) + p[1] * math.sin(a), -p[0] * math.sin(a) + p[1] * math.cos(a)


def tip(poly, kind, wide=1.0):
    if kind == 'n': poly([(1.24, 0), (.70, .25), (.80, 0), (.70, -.25)])
    if kind == 'e': poly([(1.34, -.20), (.92, .03), (1.02, .10), (.60, .30), (.70, .10), (.50, .02), (.86, -.13), (.78, -.22)])
    if kind == 'x':
        q = []   # a burst, longest ahead
        for i in range(16):
            a = 2 * math.pi * i / 16; r = .25 if i % 2 else .52 + .20 * max(0, math.cos(a)); q.append((.80 + r * math.cos(a), r * math.sin(a) * .98))
        poly(q)
    if kind == 'a':
        poly([(.88, 0), (.52, .17 * wide), (.60, 0), (.52, -.17 * wide)] if wide == 1 else [(.92, 0), (.36, .27), (.48, 0), (.36, -.27)])
        for a, r0, r1, h in ((0, 1.02, 1.42, .070), (27, .98, 1.34, .064), (-27, .98, 1.34, .064), (54, .86, 1.14, .056), (-54, .86, 1.14, .056)):
            t = math.radians(a); ux, uy = math.cos(t), math.sin(t); o = -.06; m = r0 + (r1 - r0) * .30; h *= wide
            poly([(o + ux * r1, uy * r1), (o + ux * m - uy * h, uy * m + ux * h), (o + ux * r0, uy * r0), (o + ux * m + uy * h, uy * m - ux * h)])


def mask(kind, alone):
    m = Image.new('L', (Z, Z)); d = ImageDraw.Draw(m)
    if alone:   # the tip as large as the cell
        k = Z * .42; P = lambda p: (Z * .3 + rot(p)[0] * k, Z * .7 + rot(p)[1] * k)
    else: k = Z * .365; P = lambda p: (Z * .485 + rot(p)[0] * k, Z * .515 + rot(p)[1] * k)
    poly = lambda q: d.polygon([P(p) for p in q], fill=255)

    def stroke(pts, w):   # w(t): half the width along the line
        n, a, b = len(pts), [], []
        for i, (x, y) in enumerate(pts):
            (x0, y0), (x1, y1) = pts[max(i - 1, 0)], pts[min(i + 1, n - 1)]; r = math.hypot(x1 - x0, y1 - y0) or 1; h = w(i / (n - 1)); nx, ny = -(y1 - y0) / r * h, (x1 - x0) / r * h
            a.append((x + nx, y + ny)); b.append((x - nx, y - ny))
        poly(a + b[::-1])

    def bez(p, n): return [tuple((1 - t) ** 3 * p[0][k] + 3 * (1 - t) ** 2 * t * p[1][k] + 3 * (1 - t) * t * t * p[2][k] + t ** 3 * p[3][k] for k in (0, 1)) for t in (i / n for i in range(n + 1))]
    if not alone:
        for s in (1, -1):   # a recurve bow: two limbs, each narrowing to a hooked end
            stroke(bez(((.26, 0), (.30, .34 * s), (.10, .70 * s), (-.34, .98 * s)), 40), lambda t: .085 * (1 - t) + .034 * t)
            stroke(bez(((-.34, .98 * s), (-.44, 1.03 * s), (-.47, 1.05 * s), (-.42, 1.16 * s)), 12), lambda t: .036)
        stroke([(.25, -.24), (.29, 0), (.25, .24)], lambda t: .115)
        for s in (1, -1): stroke([(-.40, 1.02 * s), (-.62, 0)], lambda t: .016)   # the drawn string
        cut = Image.new('L', (Z, Z)); ImageDraw.Draw(cut).line([P((-.60, 0)), P((.62, 0))], fill=255, width=int(.20 * k)); m.paste(0, (0, 0), cut)   # clear round the arrow
        stroke([(-.92, 0), ({'n': .80, 'e': .52, 'x': .56, 'a': .60}[kind], 0)], lambda t: .040)
        for s in (1, -1): poly([(-.98, .055 * s), (-.66, .055 * s), (-.84, .23 * s), (-1.10, .23 * s)])   # the feathers
    tip(poly, kind, 1.7 if alone else 1.0)
    if alone:
        m = m.crop(m.getbbox()); f = Z * .84 / max(m.size); m = m.resize((round(m.width * f), round(m.height * f)), Image.LANCZOS)
        o = Image.new('L', (Z, Z)); o.paste(m, ((Z - m.width) // 2, (Z - m.height) // 2)); m = o
    return m.filter(ImageFilter.GaussianBlur(1.2)).transpose(Image.FLIP_LEFT_RIGHT)   # up left, as the bullet: towards the middle of the screen


def icon(kind, c, size, alone=False):
    m = mask(kind, alone); o = Image.new('RGBA', (Z, Z)); L = lambda a, col: (i := Image.new('RGBA', (Z, Z), col + (255,)), i.putalpha(a))[0]
    if alone: o.alpha_composite(L(m.filter(ImageFilter.GaussianBlur(26)).point(lambda v: min(255, int(v * 2.6))), (0, 0, 0)))   # the counter lies on the bare picture: a black edge
    else: o.alpha_composite(L(m.filter(ImageFilter.GaussianBlur(16)).point(lambda v: int(v * .75)), (0, 0, 0))); o.alpha_composite(L(m.filter(ImageFilter.GaussianBlur(26)).point(lambda v: int(v * .55)), c))
    o.alpha_composite(L(m, c)); core = m.filter(ImageFilter.GaussianBlur(14)).point(lambda v: max(0, min(255, (v - 150) * (1 if alone else 3))))
    o.alpha_composite(L(ImageChops.multiply(m, core), tuple(int(v + (255 - v) * .38) for v in c)))
    s = o.convert('RGBa').resize((size - 4, size - 4), Image.LANCZOS).convert('RGBA'); r = Image.new('RGBA', (size, size)); r.paste(s, (2, 2)); return r


if __name__ == '__main__':
    cells = [(icon(k, GREY if g else c, N), BOW[g][i]) for g in (0, 1) for i, (k, c) in enumerate(KINDS)]
    cells += [(icon(k, GREY if g else c, T, True), (TIP[g][0] + T * (i & 1), TIP[g][1] + T * (i >> 1))) for g in (0, 1) for i, (k, c) in enumerate(KINDS)]
    for f in ('phone.png', 'phone_verde.png'):
        p = f'{sys.argv[1]}/nxnative/dm/android/themes/crysis3/{f}'; im = Image.open(p); assert im.mode == 'RGBA' and im.width == 2048 and im.height >= 2644
        for c, at in cells:
            old = im.crop(at + (at[0] + c.width, at[1] + c.height)); assert old.getbbox() is None or '--redraw' in sys.argv or old.tobytes() == c.tobytes(), f'{f}: {at} is taken'
            im.paste(c, at)
        im.save(p, optimize=True)
    if len(sys.argv) > 2 and sys.argv[2] != '--redraw':
        s = Image.new('RGBA', (4 * N + 40, 2 * N + 2 * T + 40), (70, 84, 86, 255))
        for i, (c, _) in enumerate(cells): s.alpha_composite(c, (10 + (i % 4) * N, 10 + (i // 4) * N) if i < 8 else (10 + (i % 4) * N, 10 + 2 * N + (i // 4 - 2) * T))
        s.save(sys.argv[2])
