#!/usr/bin/env python3
"""nx2arm-c3 (c3auto): the vehicle's keys as prompt pictures, 16 frames after the last of the "Button" clip (sprite 75) in porter/mods/0100CD3010AE2000/buttons.gfxdelta:
122..129 the Colour look, 130..137 Nanosuit's (loader.c c3_icon_for), drawn from nxnative/dm/android/c3_car_icons.h, the table of the touch keys.
The delta holds our whole file as one literal: no game file is needed. Usage: c3_car_prompts.py <buttons.gfxdelta> [preview.png]"""
import ast, json, os, re, struct, sys, zlib
D = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, D)
import c3_buttons_recolor as R, c3gfx as gfx
from PIL import Image, ImageDraw, ImageFilter

eye = open(os.path.join(D, 'c3_buttons_eye.py'), encoding='utf-8').read(); H = {'struct': struct, 'zlib': zlib, 'os': os}   # its tag writers alone (the script itself runs on a file)
for n in ast.parse(eye).body:
    if isinstance(n, (ast.ClassDef, ast.FunctionDef)) and n.name in ('BW', 'nb', 'rect', 'matrix', 'cxa', 'tag', 'lossless2', 'shape', 'po2', 'blink_sprite'): exec(ast.get_source_segment(eye, n), H)
S, N, FIRST = 6, 184, 121


def icon(shape, rgb, size=128, zoom=1.12):
    im = Image.new('L', (N * S, N * S)); d = ImageDraw.Draw(im); X = lambda x, y: ((92 + x) * S, (92 + y) * S)
    for p in shape.split(';'):
        t, v = p[0], [float(q) for q in re.findall(r'-?[\d.]+', p[1:])]; box = lambda x, y, r: X(x - r, y - r) + X(x + r, y + r)
        if t == 'P': d.polygon([X(*v[i:i + 2]) for i in range(0, len(v), 2)], fill=255)
        elif t == 'S':
            d.line(X(*v[:2]) + X(*v[2:4]), fill=255, width=round(2 * v[4] * S))
            for q in (v[:2], v[2:4]): d.ellipse(box(*q, v[4]), fill=255)
        elif t == 'C': d.ellipse(box(*v), fill=255)
        elif t == 'R': d.ellipse(box(v[0], v[1], v[2] + v[3]), outline=255, width=round(2 * v[3] * S))
        elif t == 'A':
            for a in (-42, 138): d.arc(box(0, 0, v[0] + v[1]), a, a + 84, fill=255, width=round(2 * v[1] * S))
        elif t == 'B': d.rounded_rectangle(X(v[0] - v[2], v[1] - v[3]) + X(v[0] + v[2], v[1] + v[3]), v[4] * S, fill=255)
        else: raise SystemExit('unknown shape ' + t)
    o = Image.new('RGBA', im.size); o.putalpha(im.filter(ImageFilter.GaussianBlur(4 * S)).point(lambda a: int(a * 0.9))); c = Image.new('RGBA', im.size, rgb + (0,)); c.putalpha(im); o.alpha_composite(c)
    m = N * S * (1 - 1 / zoom) / 2; return o.convert('RGBa').resize((size, size), Image.LANCZOS, (m, m, N * S - m, N * S - m)).convert('RGBA')


if __name__ == '__main__':
    h = open(os.path.join(D, '../nxnative/dm/android/c3_car_icons.h'), encoding='utf-8').read()
    rows = re.findall(r'\{"(nx_\w+)", "[^"]*", "[^"]*", "([^"]*)", \{(\d+), (\d+), (\d+)\}\}', h); assert len(rows) == 8, len(rows)
    pics = [icon(s, (int(r), int(g), int(b))) for _, s, r, g, b in rows] + [icon(s, (255, 255, 255)) for _, s, *_ in rows]; ids = [43001 + 10 * k for k in range(16)]
    p = sys.argv[1]; head, old = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
    used = {struct.unpack('<H', old[a:a + 2])[0] for c, a, _ in gfx.tags(old) if c in (2, 22, 36, 39, 83)}; assert not {i + k for i in ids for k in range(3)} & used, 'done already'
    new = b''.join(H['lossless2'](i, q) + H['shape'](i + 1, i, 1250, 128) + H['blink_sprite'](i + 2, i + 1) for i, q in zip(ids, pics))
    pos = (5 + 4 * (old[0] >> 3) + 7) // 8 + 4; out = bytearray(old[:pos]); hit = 0
    while pos < len(old):
        a = pos; w, = struct.unpack_from('<H', old, pos); pos += 2; code, L = w >> 6, w & 63
        if L == 63: L, = struct.unpack_from('<I', old, pos); pos += 4
        if code == 39 and old[pos:pos + 2] == struct.pack('<H', 75):
            fc, = struct.unpack_from('<H', old, pos + 2); assert fc == FIRST, fc; sub = list(gfx.tags(old, pos + 4)); inner = old[pos + 4:sub[-1][1] - 2]
            for k, i in enumerate(ids): inner += H['tag'](28, struct.pack('<H', 1)) + H['tag'](12, b'\x07\x00') + H['po2'](0x36, 1, i + 2, H['matrix'](), ratio=fc + k, name='Icon') + H['tag'](1, b'')
            out += new + H['tag'](39, struct.pack('<HH', 75, fc + 16) + inner + H['tag'](0, b''), True); hit += 1
        else: out += old[a:pos + L]
        pos += L
        if code == 0: break
    out = bytes(out); assert hit == 1; t = list(gfx.tags(out)); assert t[-1][0] == 0 and t[-1][1] + t[-1][2] == len(out)
    head['ops'] = [['l', 0, len(out)]]; head['out_len'] = len(out); head['out_crc'] = zlib.crc32(out); j = json.dumps(head).encode()
    open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(out, 9)); print('frames', FIRST, '->', FIRST + 16, 'bytes', len(old), '->', len(out))
    if len(sys.argv) > 2:
        o = Image.new('RGBA', (8 * 136, 272), (58, 72, 74, 255))
        for k, q in enumerate(pics): o.alpha_composite(q, (k % 8 * 136 + 4, k // 8 * 136 + 4))
        o.save(sys.argv[2])
