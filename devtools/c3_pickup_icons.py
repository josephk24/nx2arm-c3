#!/usr/bin/env python3
"""nx2arm-c3 (c3raccogli1): the pick up button shows the weapon on the ground, tilted with the muzzle up and to the left, instead of the hand. The pictures are the top
HUD's (c3_weapon_icons.py), turned and drawn into two rows added under the phone skins' sheets (gfx_vk_present.c ov_c3_picktex has the same places).
Usage: c3_pickup_icons.py <repository> [preview.png]"""
import sys
from PIL import Image
import c3_weapon_icons as w
TOP, S, PER = 2644, 208, 9   # the sheet's old height, a picture's cell, cells in a row
def tilted(k):
    m = k(); m = m.crop(m.getbbox())
    m = m.resize((236, max(1, round(236 * m.height / m.width))), Image.LANCZOS).rotate(-40, expand=True, resample=Image.BICUBIC); m = m.crop(m.getbbox())
    if max(m.size) > S - 16: f = (S - 16) / max(m.size); m = m.resize((round(m.width * f), round(m.height * f)), Image.LANCZOS)
    a = Image.new('L', (S, S)); a.paste(m, ((S - m.width) // 2, (S - m.height) // 2))
    o = Image.new('RGBA', (S, S), (236, 255, 247, 0)); o.putalpha(a); return o
if __name__ == '__main__':
    pics = [tilted(k) for k in w.KINDS]
    for f in ('phone.png', 'phone_verde.png'):
        p = f'{sys.argv[1]}/nxnative/dm/android/themes/crysis3/{f}'; im = Image.open(p); assert im.mode == 'RGBA' and im.width == 2048 and im.height >= TOP
        o = Image.new('RGBA', (2048, TOP + S * ((len(pics) + PER - 1) // PER))); o.paste(im.crop((0, 0, 2048, TOP)), (0, 0))
        for i, c in enumerate(pics): o.paste(c, (i % PER * S, TOP + i // PER * S))
        o.save(p, optimize=True)
    if len(sys.argv) > 2:
        v = Image.new('RGB', (S * PER, S * 2), (20, 40, 34))
        for i, c in enumerate(pics): v.paste(c, (i % PER * S, i // PER * S), c)
        v.save(sys.argv[2])
