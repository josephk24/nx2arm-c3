#!/usr/bin/env python3
"""nx2arm-c3: the visor key of the high minimap as a piece of the game's own HUD: the binoculars as a hologram, leaning as the minimap does, in the HUD's pale green and in its light blue
(an alien weapon in hand), and the red light an asked key beats with. Added to the Nanosuit look's phone sheet (themes/crysis3/phone_verde.png) from 960, 3064, beside the shaded reds (run
after c3_red_shade.py), and the sheet grows to 3344 rows, by which gfx_vk_present.c ov_c3_mapvisor knows it has them. Two texels are a point of a picture 1080 high. Usage: c3_map_visor.py [preview.png]"""
from pathlib import Path
import sys
import numpy as np
from PIL import Image
from scipy import ndimage as nd
sys.path.insert(0, str(Path(__file__).resolve().parent))
import c3_buttons_recolor as R   # noqa: E402
ROOT = Path(__file__).resolve().parent.parent
SHEET = ROOT / 'nxnative/dm/android/themes/crysis3/phone_verde.png'
DELTA = ROOT / 'porter/mods/0100CD3010AE2000/buttons.gfxdelta'
D, SIZE = 2, 32                   # texels a point; the binoculars' height, points
LEAN = -0.2255                    # how the minimap's lower edge goes up to the right
Y, HIGH = 3064, 3344
CELLS = {'green': 960, 'blue': 1076, 'red': 1192}   # their left edges in the sheet
LOOK = {'green': dict(glow=(188, 240, 214), lite=.34), 'blue': dict(glow=(120, 214, 255), lite=.60)}


def over(lo, hi):   # two pictures of (r, g, b times alpha, alpha), 0..1
    return hi + lo * (1 - hi[..., 3:])


def ink(mask, c, k=1.0):
    a = (mask * k).clip(0, 1); return np.dstack([a * (v / 255) for v in c] + [a])


def rows(p, k):   # the hologram's fine rows, two points apart
    p = p.copy(); y = np.arange(p.shape[0]) // D % 2 == 0; p[y] *= 1 - k; return p


def binoculars():
    _, lit = R.load(str(DELTA)); i = next(np.asarray(R.image(t[3], t[4], t[5]), float) for t in R.bitmaps(lit) if t[2] == 41045)
    v = i[..., :3].max(-1); m = np.where(v > 110, v / 255 * i[..., 3] / 255, 0); y, x = np.where(m > 0.3); return m[y.min():y.max() + 1, x.min():x.max() + 1]


def icon(w, h, cx, cy, size):   # leaning as the minimap does, in a cell of w x h points
    m = np.pad(binoculars(), 4); k = size * D / (m.shape[0] - 8); yy, xx = np.mgrid[0:h * D, 0:w * D] + .5; x = (xx - cx * D) / (k * 0.94); y = (yy - cy * D - LEAN * (xx - cx * D)) / k
    q = nd.map_coordinates(nd.gaussian_filter(m, 0.35 / k), [y + m.shape[0] / 2 - .5, x + m.shape[1] / 2 - .5], order=1); return (nd.maximum_filter(q, 2) * .5 + q * .75).clip(0, 1)


def hologram(m, look):
    c = look['glow']; lite = [v + (255 - v) * look['lite'] for v in c]; p = ink(nd.gaussian_filter(m, 1.7 * D), (5, 12, 18), .95); p = over(p, ink(nd.gaussian_filter(m, 2.4 * D), c, .75)); return over(p, rows(ink(m, lite), .14))


def red(n):   # c3_red_shade.py's light, n points across
    y, x = np.mgrid[0:n * D, 0:n * D] + .5; r = (np.hypot(x / D - n / 2, y / D - n / 2) / (n / 2 - 1)).clip(0, 1); return ink((1 - r ** 1.6) * .95, (228, 26, 30))


def straight(p):
    a = p[..., 3:]; c = np.where(a > 0, p[..., :3] / np.maximum(a, 1e-6), 0); return Image.fromarray((np.concatenate([c, a], -1).clip(0, 1) * 255).round().astype('uint8'))


def main():
    P = {n: hologram(icon(56, 56, 28, 28, SIZE), l) for n, l in LOOK.items()}; P['red'] = red(72)
    s = Image.open(SHEET).convert('RGBA'); o = Image.new('RGBA', (2048, HIGH)); o.paste(s.crop((0, 0, 2048, 3336)), (0, 0)); o.paste((0, 0, 0, 0), (956, Y - 4, 2048, HIGH))
    for n, x in CELLS.items(): i = straight(P[n]); assert x + i.width <= 2048 and Y + i.height <= HIGH; o.paste(i, (x, Y)); print(n, x, Y, i.size)
    o.save(SHEET)
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (400, 156), (46, 58, 62, 255)); v.alpha_composite(o.crop((952, Y - 6, 1352, Y + 150)), (0, 0)); v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
