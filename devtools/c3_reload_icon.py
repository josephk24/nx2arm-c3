#!/usr/bin/env python3
"""nx2arm-c3: the Nanosuit look's reload picture (a round arrow) and the weapon menu's gear in the green of the weapon swap's arrows
(white: the weapon, green: what the key does to it): the keys at rest and pressed in themes/crysis3/phone_verde.png, the prompts 41018 and 41003 in
porter/mods/0100CD3010AE2000/buttons.gfxdelta. Usage: c3_reload_icon.py [preview.png]"""
import json, math, struct, sys, zlib
import numpy as np
from PIL import Image, ImageDraw, ImageFilter
import c3_buttons_recolor as R
from c3_chevron_icon import SHEET, DELTA
S, N, GREEN = 8, 184, (110, 235, 190)


def reload_pic(n=N, cx=98, cy=99):   # a round arrow, open on the right; low and right in the key, clear of the small Y in its corner
    m = Image.new('L', (N * S, N * S)); d = ImageDraw.Draw(m); w, r, a = 7, 38, 30; A = lambda t: ((cx + r * math.cos(math.radians(t))) * S, (cy + r * math.sin(math.radians(t))) * S)
    p = [A(a + 280 * i / 90) for i in range(91)]; d.line(p, fill=255, width=round(w * S), joint='curve'); x, y = p[-1]; d.ellipse((x - w * S / 2, y - w * S / 2, x + w * S / 2, y + w * S / 2), fill=255)
    tip = A(a - math.degrees(22 / r)); x, y = p[0]; vx, vy = tip[0] - x, tip[1] - y; q = math.hypot(vx, vy); vx, vy, h = vx / q, vy / q, 11.5
    d.polygon([tip, (x - vy * h * S, y + vx * h * S), (x + vx * 3 * S, y + vy * 3 * S), (x + vy * h * S, y - vx * h * S)], fill=255)
    m = m.resize((n, n), Image.LANCZOS); o = Image.new('RGBA', (n, n)); t = Image.new('RGBA', (n, n), (252, 252, 252, 255)); t.putalpha(m); o.alpha_composite(t); return o


def green(im, bottom):   # the picture's rows above bottom (the gear), white to green
    a = np.array(im).astype(float); z = a[:bottom]; z[..., :3] = np.clip(z[..., :3].max(-1, keepdims=True) / 252, 0, 1) * np.array(GREEN); return Image.fromarray(a.round().astype('uint8'), 'RGBA')


def main():
    s = Image.open(SHEET).convert('RGBA'); cut = lambda x, y, n: s.crop((x, y, x + n, y + n)); new = []
    def put(im, x, y): s.paste(im, (x, y)); new.append(im)
    g = green(cut(1804, 1262, 150), 67); put(g, 1804, 1262); r = reload_pic(); put(r, 1116, 0)
    k = cut(746, 2092, 184); k.alpha_composite(r); put(k, 1650, 1620)
    k = cut(1450, 1850, 150); a = np.array(k).astype(float); b = np.array(g).astype(float); z = slice(30, 67); w = np.clip((a[z, 30:120, :3].min(-1) - 95) / 157, 0, 1)[..., None]   # the pressed key: the gear's white on it turned green, brighter
    a[z, 30:120, :3] = a[z, 30:120, :3] * (1 - w) + np.array((160, 255, 220)) * w; put(Image.fromarray(a.round().astype('uint8'), 'RGBA'), 1450, 1850)
    s.save(SHEET); head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    for cid in (41018, 41003):
        i, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid)
        if cid == 41018: im = reload_pic(w)   # (then c3_hint_match.py)
        else:
            raw = zlib.decompress(lit[i + (6 if struct.unpack_from('<H', lit, i)[0] & 63 == 63 else 2) + 7:e]); a = np.frombuffer(raw, 'uint8').reshape(h, w, 4).astype(float); c = np.dstack([a[..., 1:] * 255 / np.maximum(a[..., :1], 1), a[..., :1]]).clip(0, 255).round().astype('uint8')
            rows = (c[..., 3] > 120).sum(1) * 1; lum = ((c[..., 0] > 150) & (c[..., 3] > 120)).sum(1); ys = np.where(lum)[0]; mid = ys[0] + 12 + int(np.argmin(lum[ys[0] + 12:ys[0] + 34])); im = green(Image.fromarray(c, 'RGBA'), mid); print('gear', ys[0], mid)
        new.append(im); q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, v = t[k:k + 4]; q += bytes((v, r * v // 255, g * v // 255, b * v // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, i, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (200 * len(new), 200), (72, 88, 94, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i * 200 + 100 - k.width // 2, 100 - k.height // 2))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
