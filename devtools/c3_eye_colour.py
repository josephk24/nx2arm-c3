#!/usr/bin/env python3
"""nx2arm-c3 (c3occhio7): the Colour look's cloak prompt, the touch key's crossed eye in its light blue, as frame 138 of the "Button" clip (sprite 75) in
porter/mods/0100CD3010AE2000/buttons.gfxdelta (frame 57, the white one, stays the Nanosuit look's; loader.c c3_icon_for). The delta holds our whole file as one literal: no
game file is needed. Usage: c3_eye_colour.py <buttons.gfxdelta> [preview.png]"""
import json, os, struct, sys, zlib
D = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, D)
os.environ['BLINK'] = '0'   # still, as the other prompts of play
import c3_buttons_recolor as R, c3_car_prompts as C, c3_eye_icon as E, c3gfx as gfx
from PIL import Image

RGB, ID, FIRST = (110, 215, 255), 43161, 137

if __name__ == '__main__':
    p = sys.argv[1]; head, old = R.load(p); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'; H = C.H
    used = {struct.unpack('<H', old[a:a + 2])[0] for c, a, _ in gfx.tags(old) if c in (2, 22, 36, 39, 83)}; assert not {ID, ID + 1, ID + 2} & used, 'done already'
    im = E.eye(128, 128); px = im.load()
    for y in range(128):
        for x in range(128): r, g, b, a = px[x, y]; px[x, y] = tuple(v * c // 255 for v, c in zip((r, g, b), RGB)) + (a,)
    new = H['lossless2'](ID, im) + H['shape'](ID + 1, ID, 1250, 128) + H['blink_sprite'](ID + 2, ID + 1)
    pos = (5 + 4 * (old[0] >> 3) + 7) // 8 + 4; out = bytearray(old[:pos]); hit = 0
    while pos < len(old):
        a = pos; w, = struct.unpack_from('<H', old, pos); pos += 2; code, L = w >> 6, w & 63
        if L == 63: L, = struct.unpack_from('<I', old, pos); pos += 4
        if code == 39 and old[pos:pos + 2] == struct.pack('<H', 75):
            fc, = struct.unpack_from('<H', old, pos + 2); assert fc == FIRST, fc; sub = list(gfx.tags(old, pos + 4)); inner = old[pos + 4:sub[-1][1] - 2]
            inner += H['tag'](28, struct.pack('<H', 1)) + H['tag'](12, b'\x07\x00') + H['po2'](0x36, 1, ID + 2, H['matrix'](), ratio=fc, name='Icon') + H['tag'](1, b'')
            out += new + H['tag'](39, struct.pack('<HH', 75, fc + 1) + inner + H['tag'](0, b''), True); hit += 1
        else: out += old[a:pos + L]
        pos += L
        if code == 0: break
    out = bytes(out); assert hit == 1; t = list(gfx.tags(out)); assert t[-1][0] == 0 and t[-1][1] + t[-1][2] == len(out)
    head['ops'] = [['l', 0, len(out)]]; head['out_len'] = len(out); head['out_crc'] = zlib.crc32(out); j = json.dumps(head).encode()
    open(p, 'wb').write(struct.pack('<I', len(j)) + j + zlib.compress(out, 9)); print('frames', FIRST, '->', FIRST + 1, 'bytes', len(old), '->', len(out))
    if len(sys.argv) > 2: o = Image.new('RGBA', (136, 136), (58, 72, 74, 255)); o.alpha_composite(im, (4, 4)); o.save(sys.argv[2])
