#!/usr/bin/env python3
"""nx2arm-c3: the "go on" sign of the skip key (themes/crysis3/phone_verde.png, 1336, 3211, 124: devtools/c3_menu_symbols.py) as a prompt, in place of the game's Y in "press Y to skip": frame 112 of the "Button"
clip, no longer used (picture 42251 of porter/mods/0100CD3010AE2000/buttons.gfxdelta; loader.c c3_icon_for). Usage: c3_go_prompt.py"""
import json, struct, zlib
from PIL import Image
import c3_buttons_recolor as R
from c3_chevron_icon import SHEET, DELTA

g = Image.open(SHEET).convert('RGBA').crop((1336, 3211, 1460, 3335)); g = g.crop(g.getbbox()); f = 116 / max(g.size); g = g.convert('RGBa').resize((round(g.width * f), round(g.height * f)), Image.LANCZOS).convert('RGBA')
head, lit = R.load(str(DELTA)); assert len(head['ops']) == 1 and head['ops'][0][0] != 'c', 'not one literal'
i, e, _, w, h, _ = next(t for t in R.bitmaps(lit) if t[2] == 42251); im = Image.new('RGBA', (w, h)); im.paste(g, ((w - g.width) // 2, (h - g.height) // 2)); q = bytearray(); t = im.tobytes()
for k in range(0, len(t), 4): r, gr, b, v = t[k:k + 4]; q += bytes((v, r * v // 255, gr * v // 255, b * v // 255))
d = struct.pack('<HBHH', 42251, 5, w, h) + zlib.compress(bytes(q), 9); head, lit = R.splice(head, lit, i, e, struct.pack('<HI', 36 << 6 | 63, len(d)) + d)
assert len(lit) == head['out_len']; head['out_crc'] = zlib.crc32(lit); j = json.dumps(head).encode(); DELTA.write_bytes(struct.pack('<I', len(j)) + j + zlib.compress(lit, 9))
