#!/usr/bin/env python3
"""nx2arm-c3: recolours the yellow of one prompt icon inside porter/mods/<tid>/buttons.gfxdelta (the bitmap with the given
character id), without the game's own file: the picture is a literal of the delta. Usage:
c3_buttons_recolor.py list <delta> <sheet.png> | recolor <delta> <char id> <hue 0..1> <saturation factor> <Buttons.gfx> <out.gfx>
| arrow <delta> <char id> <source char id> <hue> <Buttons.gfx> <out.gfx> (the source's picture upside down, its blue in another hue)
| paste <delta> <char id> <picture.png> - <Buttons.gfx> <out.gfx>
| steady <delta> - - - <Buttons.gfx> <out.gfx> (every blinking icon, an 18-frame sprite, shown still: its first frame alone)"""
import colorsys, json, struct, sys, zlib
from PIL import Image


def load(path):
    raw = open(path, 'rb').read(); hl = struct.unpack('<I', raw[:4])[0]
    return json.loads(raw[4:4 + hl]), zlib.decompress(raw[4 + hl:])


def bitmaps(lit):
    """Every DefineBitsLossless2 tag (long form, 32 bit) whole in the literals: (tag start, end, id, w, h, ARGB bytes)."""
    i = 0; mark = struct.pack('<H', 36 << 6 | 63)
    while (i := lit.find(mark, i)) >= 0:
        L = struct.unpack('<I', lit[i + 2:i + 6])[0]; cid, fmt, w, h = struct.unpack('<HBHH', lit[i + 6:i + 13])
        if fmt == 5 and 0 < w <= 512 and 0 < h <= 512 and i + 6 + L <= len(lit):
            try: px = zlib.decompress(lit[i + 13:i + 6 + L])
            except zlib.error: i += 2; continue
            if len(px) == w * h * 4: yield i, i + 6 + L, cid, w, h, px; i += 6 + L; continue
        i += 2


def image(w, h, px):
    out = bytearray()
    for k in range(0, len(px), 4):
        a, r, g, b = px[k:k + 4]; out += bytes(min(255, c * 255 // a) if a else 0 for c in (r, g, b)) + bytes([a])
    return Image.frombytes('RGBA', (w, h), bytes(out))


def recolour(im, hue, sat):
    """Yellow (hue 0.08..0.2, saturated) to another hue; the rest as it is. The skin's sheet is recoloured with the same rule."""
    o = im.copy(); p = o.load()
    for y in range(o.height):
        for x in range(o.width):
            r, g, b, a = p[x, y]; h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
            if a and s > 0.35 and 0.08 < h < 0.2: p[x, y] = tuple(int(c * 255) for c in colorsys.hsv_to_rgb(hue, min(1, s * sat), v)) + (a,)
    return o


def arrow_down(im, hue):
    """The jump's blue chevrons turned down, in another hue: the crouch. The skin's sheet is made with the same rule."""
    o = im.transpose(Image.FLIP_TOP_BOTTOM); p = o.load()
    for y in range(o.height):
        for x in range(o.width):
            r, g, b, a = p[x, y]; h, s, v = colorsys.rgb_to_hsv(r / 255, g / 255, b / 255)
            if a and s > 0.2 and 0.5 < h < 0.75: p[x, y] = tuple(int(c * 255) for c in colorsys.hsv_to_rgb(hue, min(1, s * 0.95), v)) + (a,)
    return o


def splice(head, lit, s, e, new):
    """The literals' bytes s..e replaced; the ops and the length follow (the checksum is written at the end)."""
    grow = len(new) - (e - s); ops = []; hit = 0
    for kind, o, n in head['ops']:
        if kind != 'c':
            if o <= s and e <= o + n: n += grow; hit += 1
            elif o >= e: o += grow
            elif o < e and s < o + n: raise SystemExit('the piece is split over two literals')
        ops.append([kind, o, n])
    assert hit == 1, 'the piece is not in one literal'
    head['ops'] = ops; head['out_len'] += grow; head['out_crc'] = 0
    return head, lit[:s] + new + lit[e:]


def still_one(head, lit):
    """The first blinking icon sprite in the literals: PlaceObject2 of a shape at depth 1, ShowFrame x 11, ... 18 frames."""
    i = 0
    while (i := lit.find(b'\x12\x00', i)) >= 0:   # the frame count 18, after the tag's head and the character id
        for hl in (2, 6):
            s = i - 2 - hl
            if s < 0: continue
            h, = struct.unpack_from('<H', lit, s); L = h & 63
            if h >> 6 != 39 or (L == 63) != (hl == 6): continue
            if L == 63: L, = struct.unpack_from('<I', lit, s + 2)
            b = lit[s + hl:s + hl + L]; po, = struct.unpack_from('<H', b, 4); n = po & 63
            if po >> 6 != 26 or b[6:9] != b'\x06\x01\x00' or b[6 + n:8 + n] != b'\x40\x00' or b[-2:] != b'\x00\x00': continue
            nb = b[:2] + b'\x01\x00' + b[4:8 + n] + b'\x00\x00'
            return splice(head, lit, s, s + hl + L, struct.pack('<H', 39 << 6 | len(nb)) + nb)
        i += 1
    return None


def main(a):
    head, lit = load(a[2])
    if a[1] == 'list':
        found = list(bitmaps(lit)); W = Image.new('RGBA', (10 * 140, (len(found) + 9) // 10 * 140), (60, 70, 60, 255))
        for n, (_, _, cid, w, h, px) in enumerate(found):
            print(n, cid, w, h); W.alpha_composite(image(w, h, px).resize((128, 128)), (n % 10 * 140 + 6, n // 10 * 140 + 6))
        W.save(a[3]); return
    if a[1] == 'steady':
        n = 0
        while (r := still_one(head, lit)): head, lit = r; n += 1
        print(n, 'sprites made still'); return head, lit
    cid = int(a[3])
    s, e, _, w, h, px = next(t for t in bitmaps(lit) if t[2] == cid)
    q = bytearray()
    if a[1] == 'arrow':
        _, _, _, w, h, px = next(t for t in bitmaps(lit) if t[2] == int(a[4])); im = arrow_down(image(w, h, px), float(a[5])).tobytes()
    elif a[1] == 'paste': im = Image.open(a[4]).convert('RGBA').resize((w, h)).tobytes()
    else: im = recolour(image(w, h, px), float(a[4]), float(a[5])).tobytes()
    for k in range(0, len(im), 4): r, g, b, al = im[k:k + 4]; q += bytes((al, r * al // 255, g * al // 255, b * al // 255))
    d = struct.pack('<HBHH', cid, 5, w, h) + zlib.compress(bytes(q), 9)
    return splice(head, lit, s, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)


if __name__ == '__main__':
    r = main(sys.argv)
    if r:   # the checksum needs the whole file: the game's body, given by its rebuilt copy (argv 6 = the current Buttons.gfx, argv 7 = the new one to write)
        head, lit2 = r; old_head, old_lit = load(sys.argv[2]); cur = open(sys.argv[6], 'rb').read(); body = zlib.decompress(cur[8:])
        assert len(body) == old_head['out_len'] and zlib.crc32(body) == old_head['out_crc'], 'not the file this delta makes'
        out = bytearray(); at = 0
        for (k0, o0, n0), (k1, o1, n1) in zip(old_head['ops'], head['ops']):
            out += body[at:at + n0] if k0 == 'c' else lit2[o1:o1 + n1]; at += n0
        assert len(out) == head['out_len']; head['out_crc'] = zlib.crc32(out); j = json.dumps(head).encode()
        open(sys.argv[2], 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(lit2, 9))
        open(sys.argv[7], 'wb').write(cur[:4] + struct.pack('<I', len(out) + 8) + zlib.compress(bytes(out), 9)); print('done', len(body), '->', len(out))
