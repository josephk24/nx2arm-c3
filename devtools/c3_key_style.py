#!/usr/bin/env python3
"""nx2arm-c3: the Nanosuit look's keys (themes/crysis3/phone_verde.png) in one style on every pad: the same shape with two corners cut, a ground that shades from top
to bottom, a thin edge and a soft shadow. The pictures on them are kept: a pressed key of play takes its picture's own sprite, the others' (letters, arrows, white on a
plain ground) are taken off the old key. It also puts the fire key's picture (the round and its muzzle flash, 168 x 168 at 440, 2860) in both sheets.
Run once, on sheets that still have the old keys (git show 7679e4a:...phone_verde.png). Usage: c3_key_style.py <old phone_verde.png> [preview.png]"""
import sys
from pathlib import Path
import numpy as np
from PIL import Image, ImageFilter
T = Path(__file__).resolve().parent.parent / 'nxnative/dm/android/themes/crysis3'
S = 4
PLAY, MENU, HELD = 0, 1, 2
#        ground top, bottom, its opacity; edge, its opacity, its width (of a 184 cell)
LOOK = {PLAY: ((52, 70, 72), (16, 27, 29), .55, (150, 208, 190), .62, 2.4), MENU: ((52, 70, 72), (22, 33, 36), .82, (138, 188, 175), .92, 2.4), HELD: ((76, 146, 125), (46, 102, 88), .90, (190, 250, 228), 1, 3.4)}


def key(n, half, kind):   # n: the cell's side, half: the key's half side in it
    top, bot, ga, ec, ea, ew = LOOK[kind]; ew *= n / 184
    y, x = (np.mgrid[0:n * S, 0:n * S] + .5) / S - n / 2
    def dist(dx, dy, r): return np.maximum(np.maximum(abs(x - dx), abs(y - dy)) - r, abs((x - dx) - (y - dy)) * .70710678 - r * 1.151)
    d = dist(0, 0, half); cov = np.clip(.5 - d * S, 0, 1); edge = np.clip(.5 - (abs(d + ew / 2) - ew / 2) * S, 0, 1) * cov
    sh = np.clip(1 - np.maximum(dist(0, n * .012, half), 0) / (n * .05), 0, 1) ** 2 * .42 * (1 - cov)
    g = np.clip((y + half) / (2 * half), 0, 1)[..., None]; col = np.array(top) * (1 - g) + np.array(bot) * g
    a = cov * ga * (1 - edge) + edge * np.maximum(ea, ga); m = (edge / np.maximum(cov, 1e-6))[..., None]; col = col * (1 - m) + np.array(ec) * m
    A = a + sh * (1 - a); C = col * a[..., None] / np.maximum(A, 1e-6)[..., None]   # the shadow is black
    P = np.dstack([C * A[..., None], A * 255]).reshape(n, S, n, S, 4).mean((1, 3)); al = P[..., 3:] / 255
    return Image.fromarray(np.dstack([P[..., :3] / np.maximum(al, 1e-6), P[..., 3:]]).round().clip(0, 255).astype('uint8'), 'RGBA')


def main():
    old = Image.open(sys.argv[1]).convert('RGBA'); old.paste(old.crop((776, 194, 968, 386)).transpose(Image.FLIP_LEFT_RIGHT), (776, 194))   # the round flies to the left, as the arrows
    O = np.array(old).astype(float); out = Image.open(T / 'phone_verde.png').convert('RGBA'); preview = []
    def half(x, y, n):   # the old key's: its bright left edge on the middle row
        r = O[y + n // 2, x:x + n // 3]; i = int(np.argmax((r[:, 1] > 150) & (r[:, 3] > 100))); assert i, (x, y); return n / 2 - i + .5
    def glyph(x, y, n, h, kind):   # the white picture on the old key's plain ground
        c = O[y:y + n, x:x + n]; bg = np.median(c[int(n / 2 - h * .8):int(n / 2 - h * .72), n // 3:2 * n // 3].reshape(-1, 4), 0); a0 = bg[3] / 255 * bg[0]
        g = np.clip((c[..., 0] * c[..., 3] / 255 - a0) / (252 - a0), 0, 1); g[g < .05] = 0
        q = n / 2 - h * .86; k = int(q); g[:k] = g[n - k:] = 0; g[:, :k] = g[:, n - k:] = 0
        yy, xx = np.mgrid[0:n, 0:n]; g[abs((xx - n / 2) - (yy - n / 2)) * .7071 > h * 1.151 - h * .14] = 0
        return Image.fromarray(np.dstack([np.full((n, n, 3), 252.), g * 255]).round().astype('uint8'), 'RGBA')
    def put(x, y, n, kind, pic=None, own=False):
        h = half(x, y, n); k = key(n, h, kind)
        if own: k.alpha_composite(glyph(x, y, n, h, kind))
        for px, py, pn in pic or (): k.alpha_composite(old.crop((px, py, px + pn, py + pn)), ((n - pn) // 2, (n - pn) // 2)) if pn <= n else k.alpha_composite(old.crop((px + (pn - n) // 2, py + (pn - n) // 2, px + (pn - n) // 2 + n, py + (pn - n) // 2 + n)))
        out.paste(k, (x, y)); preview.append(k)
    for c in ((700, 1620, 184), (890, 1620, 150)): put(*c, PLAY)
    put(746, 2092, 184, HELD)
    for c, p in (((1080, 1620, 184), (0, 0, 184)), ((1460, 1620, 184), (744, 0, 184)), ((1650, 1620, 184), (1116, 0, 184)), ((1840, 1620, 184), (1488, 0, 192)), ((500, 1850, 184), (0, 194, 192)), ((690, 1850, 184), (388, 194, 192)),
                 ((880, 1850, 184), (776, 194, 192)), ((1070, 1850, 150), (1500, 1262, 150)), ((1260, 1850, 150), (1652, 1262, 150)), ((1450, 1850, 150), (1804, 1262, 150))): put(*c, HELD, [p])
    for c in ((1270, 1620, 184), (1164, 194, 136), (1440, 194, 136)): put(*c, PLAY, own=True)
    for c in ((558, 0, 184), (1302, 194, 136), (1578, 194, 136), (1842, 194, 124), (126, 388, 124), (366, 388, 112)): put(*c, HELD, own=True)
    for i in range(4):
        for j, kind in enumerate((MENU, HELD)): put(372 * i + 186 * j, 1262, 184, kind, own=True); put(284 * i + 142 * j, 1450, 140, kind, own=True)
    for i in range(2):
        for j, kind in enumerate((MENU, HELD)): put(372 * i + 186 * j, 2455, 184, kind, own=True)
    for j, kind in enumerate((MENU, HELD)): put(908 + 174 * j, 2280, 172, kind, own=True)
    for name in ('phone.png', 'phone_verde.png'):
        s = out if name == 'phone_verde.png' else Image.open(T / name).convert('RGBA'); p = (old.crop((776, 194, 968, 386)) if s is out else s.crop((776, 194, 968, 386)).transpose(Image.FLIP_LEFT_RIGHT)); p = p.crop(p.getchannel('A').point(lambda v: 255 if v > 60 else 0).getbbox())
        f = 158 / p.width; p = p.resize((158, round(p.height * f)), Image.LANCZOS); c = Image.new('RGBA', (168, 168)); c.alpha_composite(p, (5, (168 - p.height) // 2)); s.paste(c, (440, 2860)); s.save(T / name)
    if len(sys.argv) > 2:
        v = Image.new('RGBA', (8 * 192, -(-len(preview) // 8) * 192), (70, 86, 92, 255))
        for i, k in enumerate(preview): v.alpha_composite(k, (i % 8 * 192 + 4, i // 8 * 192 + 4))
        v.convert('RGB').save(sys.argv[2])


if __name__ == '__main__': main()
