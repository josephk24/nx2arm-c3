# nx2arm-c3 (c3mira6): the aim key's sight, a slim cross with four short arcs and a dot, drawn into the pads' sheets (phone.png, phone_verde.png: the zl picture) and
# into the prompts' pictures (buttons.gfxdelta: ids 103 and 41027, coloured and white). Usage: python3 devtools/c3_sight_icon.py   (writes the files in place)
import json, math, struct, sys, zlib
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
THEME = ROOT / 'nxnative/dm/android/themes/crysis3'
DELTA = ROOT / 'porter/mods/0100CD3010AE2000/buttons.gfxdelta'
WHITE, MINT = (240, 248, 245, 255), (135, 210, 185, 255)


def sight(side, arm, tone=MINT, bold=1.0):
    """The picture, side x side; arm: from its middle to the end of an arm; bold: how thick its lines are"""
    k = 8; o = side * k / 2; u = arm * k / 40
    im = Image.new('RGBA', (side * k, side * k), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
    for a in range(4):
        x, y = ((1, 0), (0, 1), (-1, 0), (0, -1))[a]; w = 1.7 * bold * u
        d.rectangle([o + min(x * 13, x * 40) * u - abs(y) * w, o + min(y * 13, y * 40) * u - abs(x) * w,
                     o + max(x * 13, x * 40) * u + abs(y) * w, o + max(y * 13, y * 40) * u + abs(x) * w], fill=WHITE)
        d.arc([o - 29 * u, o - 29 * u, o + 29 * u, o + 29 * u], 45 + 90 * a - 20, 45 + 90 * a + 20, fill=tone, width=round(2.6 * bold * u))
    d.ellipse([o - 3.4 * bold * u, o - 3.4 * bold * u, o + 3.4 * bold * u, o + 3.4 * bold * u], fill=WHITE)
    im = im.resize((side, side), Image.LANCZOS)
    halo = im.getchannel('A').filter(ImageFilter.GaussianBlur(side / 60)).point(lambda v: min(150, v))   # a soft dark edge, as the other icons'
    out = Image.new('RGBA', (side, side), (0, 0, 0, 0)); out.putalpha(halo); out.alpha_composite(im); return out


def sheets():
    for name, tone in (('phone.png', WHITE), ('phone_verde.png', MINT)):
        p = THEME / name; im = Image.open(p).convert('RGBA'); cx, cy = (491.5, 290.5) if name == 'phone.png' else (484, 290.5)
        im.paste((0, 0, 0, 0), (388, 194, 580, 386)); s = sight(128, 43, tone); im.paste(s, (round(cx) - 64, round(cy) - 64)); im.save(p, optimize=True); print(p.name)


def prompts():
    raw = DELTA.read_bytes(); n = struct.unpack('<I', raw[:4])[0]; head = json.loads(raw[4:4 + n]); lit = zlib.decompress(raw[4 + n:])
    if head['ops'] != [['l', 0, len(lit)]]: sys.exit('buttons.gfxdelta: not one whole literal')
    out, i, done = bytearray(), 0, []
    out += lit[:(5 + 4 * (lit[0] >> 3) + 7) // 8 + 4]; i = len(out)
    while i < len(lit):
        c = struct.unpack('<H', lit[i:i + 2])[0]; h, size = 2, c & 63
        if size == 63: h, size = 6, struct.unpack('<I', lit[i + 2:i + 6])[0]
        tag = lit[i + h:i + h + size]
        if c >> 6 == 36 and struct.unpack('<H', tag[:2])[0] in (103, 41027):
            cid, fmt, w, hh = struct.unpack('<HBHH', tag[:7]); r, g, b, a = sight(w, 44, WHITE, 1.5).split()
            r, g, b = (ImageChops.multiply(ch, a) for ch in (r, g, b))   # the format's colours carry their alpha
            tag = tag[:7] + zlib.compress(Image.merge('RGBA', (a, r, g, b)).tobytes(), 9); done.append(cid)
            out += struct.pack('<HI', 36 << 6 | 63, len(tag)) + tag
        else: out += lit[i:i + h + size]
        i += h + size
    if sorted(done) != [103, 41027] or i != len(lit): sys.exit(f'buttons.gfxdelta: pictures found {done}')
    head.update(out_len=len(out), out_crc=zlib.crc32(out), ops=[['l', 0, len(out)]]); j = json.dumps(head).encode()
    DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(bytes(out), 9)); print(DELTA.name, done)


if __name__ == '__main__':
    sheets(); prompts()
