#!/usr/bin/env python3
"""nx2arm-c3: the shaded red an asked key beats with: a red light behind the picture that fades out toward the edges. Added under both phone sheets
(themes/crysis3/phone.png, phone_verde.png), from y 3064: the asked key's (0), the cloak's key's, the same (192), a disc for the fire key (384), the one jump /
crouch key's tall one (576), and the first in the light blue of the hand's silent kill (768); gfx_vk_present.c ov_c3_edge, ov_c3_shade. Usage: c3_red_shade.py [preview.png]"""
from pathlib import Path
import sys
from PIL import Image
import numpy as np
from scipy import ndimage as nd
T = Path(__file__).resolve().parent.parent / 'nxnative/dm/android/themes/crysis3'
RED, N, Y, H = (1712, 2452), 184, 3064, 3336
TALL = 1.615   # gfx_vk_present.c C3T_K


def shade(dist, x, y, c=(228, 26, 30)):   # dist: from the edge inwards, pixels, only to stay inside the key; x, y: from the middle, 1 where the light ends
    a = (.05 + .95 * (1 - np.hypot(x, y).clip(0, 1) ** 1.6)) * np.clip(dist + .5, 0, 1)
    o = np.zeros(dist.shape + (4,)); o[..., :3] = c; o[..., 3] = a * 255; return Image.fromarray(o.round().astype('uint8'))


def box(w, h, hx, hy, r):   # a rounded box's distance, inwards positive
    y, x = np.mgrid[0:h, 0:w] + .5; qx = abs(x - w / 2) - hx + r; qy = abs(y - h / 2) - hy + r
    return -(np.hypot(qx.clip(0), qy.clip(0)) + np.minimum(np.maximum(qx, qy), 0) - r)


show = []
for name in ('phone.png', 'phone_verde.png'):
    s = Image.open(T / name).convert('RGBA'); s = s.crop((0, 0, 2048, 3060)); edge = s.crop((*RED, RED[0] + N, RED[1] + N)); a = np.array(edge).astype(int)
    ring = (a[..., 0] - a[..., 1] > 90) & (a[..., 3] > 100); body = nd.binary_fill_holes(ring); ys, xs = np.where(body); assert body[92, 92] and not ring[92, 92], name
    d = nd.distance_transform_edt(body); r = (xs.max() - xs.min() + 1) / 2; print(name, 'body', xs.min(), ys.min(), xs.max(), ys.max())
    y, x = np.mgrid[0:N, 0:N] + .5; cx, cy = (xs.min() + xs.max() + 1) / 2, (ys.min() + ys.max() + 1) / 2; x, y = (x - cx) / r / 1.1, (y - cy) / r / 1.1
    full = plain = shade(d - .5, x, y); blue = shade(d - .5, x, y, (40, 175, 230))   # the user: the shade alone, from the middle, no line round it
    y, x = np.mgrid[0:N, 0:N] + .5; disc = shade(80 - np.hypot(x - 92, y - 92), (x - 92) / 84, (y - 92) / 84)
    hy = 80 * TALL; y, x = np.mgrid[0:272, 0:N] + .5; tall = shade(box(N, 272, 80, hy, 80 * .26), (x - 92) / 88, (y - 136) / 88 / TALL)
    o = Image.new('RGBA', (2048, H)); o.paste(s, (0, 0))
    for k, p in enumerate((full, plain, disc, tall, blue)): o.paste(p, (192 * k, Y)); show.append(p)
    o.save(T / name)
if len(sys.argv) > 1:
    v = Image.new('RGBA', (192 * 10, 280), (72, 88, 94, 255))
    for i, p in enumerate(show): v.alpha_composite(p, (192 * i + 4, 4))
    v.convert('RGB').save(sys.argv[1])
