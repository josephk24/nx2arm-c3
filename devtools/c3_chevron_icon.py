#!/usr/bin/env python3
"""nx2arm-c3: the Nanosuit look's jump and crouch pictures, two slim chevrons with sharp edges: the two keys at rest and
pressed and the jump's picture alone in themes/crysis3/phone_verde.png, and the same pictures in the game's prompts (41012 jump, 41009 crouch) in
porter/mods/0100CD3010AE2000/buttons.gfxdelta. Usage: c3_chevron_icon.py [preview.png]"""
import json, struct, sys, zlib
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter
import c3_buttons_recolor as R
ROOT = Path(__file__).resolve().parent.parent
SHEET, DELTA, S = ROOT / 'nxnative/dm/android/themes/crysis3/phone_verde.png', ROOT / 'porter/mods/0100CD3010AE2000/buttons.gfxdelta', 8


def chevrons(up, n=184, zoom=1.0, shadow=0):   # in units of a 184 cell, after the key: the slope of its cut corners (45 degrees), the ends cut upright as its sides, as wide as high
    f = n / 184 * zoom * S; c = n * S / 2; m = Image.new('L', (n * S, n * S)); d = ImageDraw.Draw(m); k = 1 if up else -1
    for q in (-17, 17): d.polygon([(c + x * f, c + (q + y) * f) for x, y in ((-46, k * 23 - 7), (0, -k * 23 - 7), (46, k * 23 - 7), (46, k * 23 + 7), (0, -k * 23 + 7), (-46, k * 23 + 7))], fill=255)
    o = Image.new('RGBA', m.size)
    if shadow: o.putalpha(m.filter(ImageFilter.GaussianBlur(shadow * S)).point(lambda v: int(v * .9)))
    t = Image.new('RGBA', m.size, (252, 252, 252, 255)); t.putalpha(m); o.alpha_composite(t)
    return o.convert('RGBa').resize((n, n), Image.LANCZOS).convert('RGBA')


def main():
    from c3_glyph_outline import DARK, line
    s = Image.open(SHEET).convert('RGBA'); cut = lambda x, y: s.crop((x, y, x + 184, y + 184)); rest, held = cut(700, 1620), cut(746, 2092); new = []
    for (x, y), cap, up in (((0, 0), None, False), ((1524, 2452), None, True), ((1270, 1620), rest, True), ((558, 0), held, True), ((1080, 1620), held, False)):
        k = cap.copy() if cap else Image.new('RGBA', (184, 184)); g = chevrons(up)
        if cap is not held: o = Image.new('RGBA', g.size, DARK + (255,)); o.putalpha(line(g.getchannel('A'))); k.alpha_composite(o)   # at rest: the thin dark line of the other pictures
        k.alpha_composite(g); s.paste(k, (x, y)); new.append(k)
    s.save(SHEET); head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    for cid, up in ((41012, True), (41009, False)):
        a, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == cid); assert w == h; im = chevrons(up, w, 1.08, 3); new.append(im); q = bytearray(); t = im.tobytes()
        for k in range(0, len(t), 4): r, g, b, v = t[k:k + 4]; q += bytes((v, r * v // 255, g * v // 255, b * v // 255))
        d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, a, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
    assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
    if len(sys.argv) > 1:
        v = Image.new('RGBA', (200 * len(new), 200), (72, 88, 94, 255))
        for i, k in enumerate(new): v.alpha_composite(k, (i * 200 + 100 - k.width // 2, 100 - k.height // 2))
        v.convert('RGB').save(sys.argv[1])


if __name__ == '__main__': main()
