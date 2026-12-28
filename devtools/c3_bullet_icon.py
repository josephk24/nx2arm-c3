#!/usr/bin/env python3
"""nx2arm-c3 (c3storto1): the fire key's prompt icon of Crysis 3, the touch key's picture with no ring round it: the leaning bullet
(gfx_vk_present.c CVS_BULLET) in the Colour look's bitmap (40031), the round with its muzzle flash (c3_key_style.py: phone_verde.png, 440, 2860) in the Nanosuit look's (42021), in porter/mods/0100CD3010AE2000/buttons.gfxdelta. The delta holds our whole file as one literal, so no game
file is needed. Usage: c3_bullet_icon.py <buttons.gfxdelta> [preview.png]"""
import json, math, os, struct, sys, zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import c3_buttons_recolor as R
from PIL import Image, ImageFilter


def bullet(w, h, scale=1.06, s=4):   # scale: the shape's unit in half pictures
    a = Image.new('L', (w * s, h * s)); px = a.load(); r = min(w, h) * s / 2 * scale; c = math.sqrt(0.5)
    for y in range(h * s):
        for x in range(w * s):
            ux, uy = (x + 0.5 - w * s / 2) / r, (y + 0.5 - h * s / 2) / r; X, Y = (uy - ux) * c, (ux + uy) * c
            qx, qy = abs(X) - 0.135 + 0.025, abs(Y - 0.19) - 0.23 + 0.025
            body = math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - 0.025
            tip = max(math.hypot(abs(X) + 0.355, Y + 0.09) - 0.49, Y + 0.09)
            px[x, y] = max(0, min(255, round(255 * (0.5 - min(body, tip) * r))))
    o = Image.new('RGBA', a.size); o.putalpha(a.filter(ImageFilter.GaussianBlur(3.5 * s)).point(lambda v: int(v * 0.9)))
    f = Image.new('RGBA', a.size, (255, 255, 255, 255)); f.putalpha(a); o.alpha_composite(f)
    return o.convert('RGBa').resize((w, h), Image.LANCZOS).convert('RGBA')


def flash(w, h):
    s = Image.open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '../nxnative/dm/android/themes/crysis3/phone_verde.png')).convert('RGBA').crop((440, 2860, 608, 3028))
    s = s.crop(s.getchannel('A').point(lambda v: 255 if v > 60 else 0).getbbox()); f = min(w * 0.96 / s.width, h * 0.96 / s.height); s = s.resize((round(s.width * f), round(s.height * f)), Image.LANCZOS)
    o = Image.new('RGBA', (w, h)); o.alpha_composite(s, ((w - s.width) // 2, (h - s.height) // 2)); return o


if __name__ == '__main__':
    p = sys.argv[1]; head, lit = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    sheet = Image.new('RGBA', (560, 280), (58, 72, 74, 255))
    for n, cid in enumerate((40031, 42021)):
        s, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); im = bullet(w, h) if cid == 40031 else flash(w, h); print(cid, w, h)
        q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, a = t[k:k + 4]; q += bytes((a, r * a // 255, g * a // 255, b * a // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9)
        head, lit = R.splice(head, lit, s, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d); sheet.alpha_composite(im.resize((256, 256), Image.LANCZOS), (12 + n * 280, 12))
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode()
    open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 2: sheet.save(sys.argv[2])
