#!/usr/bin/env python3
"""nx2arm-c3 (c3ricarica3): the reload key's picture, a round arrow with a bullet in its middle, centred in the key: the Nanosuit pad's sheet (phone_verde.png: at rest and pressed) and the prompt's
picture (buttons.gfxdelta: id 41018). It takes the place of c3_reload_icon.py's round arrow, which lay low and right to be clear of the key's letter. Usage: python3 devtools/c3_reload_bullet.py"""
import json, math, struct, sys, zlib
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw
from c3_glyph_outline import DARK, line

ROOT = Path(__file__).resolve().parent.parent
SHEET = ROOT / 'nxnative/dm/android/themes/crysis3/phone_verde.png'
DELTA = ROOT / 'porter/mods/0100CD3010AE2000/buttons.gfxdelta'
WHITE = (252, 252, 252)


def picture(n, r=50.0, bold=1.0):
    """n x n; r: the arrow's radius in a key of 184"""
    k = 8; m = Image.new('L', (n * k, n * k)); d = ImageDraw.Draw(m); c = n * k / 2; u = n * k / 184; w = 7.0 * bold * u; R = r * u
    at = lambda t, q=R: (c + q * math.cos(math.radians(t)), c + q * math.sin(math.radians(t)))
    a0, a1 = -48, 238   # from the upper right all the way round to the upper left, where the tip goes on
    d.arc((c - R - w / 2, c - R - w / 2, c + R + w / 2, c + R + w / 2), a0, a1, fill=255, width=round(w))
    x, y = at(a0); d.ellipse((x - w / 2, y - w / 2, x + w / 2, y + w / 2), fill=255)
    x, y = at(a1); t = math.radians(a1 + 9); f = (-math.sin(t), math.cos(t)); s = (math.cos(t), math.sin(t)); L, h = 21 * u, 12 * u * (1 + (bold - 1) / 2)
    d.polygon([(x + f[0] * L, y + f[1] * L), (x + s[0] * h - f[0] * 2 * u, y + s[1] * h - f[1] * 2 * u), (x - s[0] * h - f[0] * 2 * u, y - s[1] * h - f[1] * 2 * u)], fill=255)
    H = 56 * u; W = H * .37; top = c - H / 2; tip = H * .42; g = H * .055 * (1 + (bold - 1) / 2); q = [i / 24 * math.pi for i in range(25)]   # the bullet: tip, case, rim
    d.polygon([(c - W / 2 * math.cos(i), top + tip - tip * math.sin(i)) for i in q], fill=255)
    d.rectangle((c - W / 2, top + tip + g, c + W / 2, top + H * .84), fill=255); d.rectangle((c - W * .62, top + H * .84 + g, c + W * .62, top + H), fill=255)
    m = m.resize((n, n), Image.LANCZOS); o = Image.new('RGBA', (n, n), WHITE + (0,)); o.putalpha(m); return o


def outlined(im):
    o = Image.new('RGBA', im.size, DARK + (255,)); o.putalpha(line(im.getchannel('A'))); o.alpha_composite(im); return o


def sheet():
    s = Image.open(SHEET).convert('RGBA'); p = picture(184); s.paste(outlined(p), (1116, 0))
    held = s.crop((746, 2092, 930, 2276)); held.alpha_composite(p); s.paste(held, (1650, 1620)); s.save(SHEET, optimize=True); print(SHEET.name)


def prompt():
    raw = DELTA.read_bytes(); n = struct.unpack('<I', raw[:4])[0]; head = json.loads(raw[4:4 + n]); lit = zlib.decompress(raw[4 + n:])
    if head['ops'] != [['l', 0, len(lit)]]: sys.exit('buttons.gfxdelta: not one whole literal')
    i = (5 + 4 * (lit[0] >> 3) + 7) // 8 + 4; out = bytearray(lit[:i]); done = []
    while i < len(lit):
        c = struct.unpack('<H', lit[i:i + 2])[0]; h, size = 2, c & 63
        if size == 63: h, size = 6, struct.unpack('<I', lit[i + 2:i + 6])[0]
        tag = lit[i + h:i + h + size]
        if c >> 6 == 36 and struct.unpack('<H', tag[:2])[0] == 41018:
            _, fmt, w, hh = struct.unpack('<HBHH', tag[:7]); r, g, b, a = picture(w, 56, 1.25).split(); r, g, b = (ImageChops.multiply(ch, a) for ch in (r, g, b))   # the format's colours carry their alpha
            tag = tag[:7] + zlib.compress(Image.merge('RGBA', (a, r, g, b)).tobytes(), 9); done.append((w, hh)); out += struct.pack('<HI', 36 << 6 | 63, len(tag)) + tag
        else: out += lit[i:i + h + size]
        i += h + size
    if len(done) != 1 or done[0][0] != done[0][1] or i != len(lit): sys.exit(f'buttons.gfxdelta: pictures found {done}')
    head.update(out_len=len(out), out_crc=zlib.crc32(out), ops=[['l', 0, len(out)]]); j = json.dumps(head).encode()
    DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(bytes(out), 9)); print(DELTA.name, done)


if __name__ == '__main__': sheet(); prompt()
