#!/usr/bin/env python3
"""nx2arm-c3: the in-game menu's smooth letters. Writes nxnative/dm/android/ui_font.h: every glyph as a small signed distance field (64 levels, one printable
character a pixel), so one set draws at any size and weight. Usage: c3_ui_font.py <Roboto variable .ttf> <out.h>   (Roboto: SIL Open Font License, ui_font.LICENSE)"""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont
from scipy import ndimage

EM, UP, PAD, REACH = 36, 8, 4, 4.0   # pixels an em, oversampling, the margin round a glyph, the distance the 64 levels span each way
TEXT = ''.join(map(chr, range(32, 127))) + 'àèéìòùÀÈÉÌÒÙ‹›'


def main(ttf, out):
    f = ImageFont.truetype(ttf, EM * UP); f.set_variation_by_axes([500, 100])
    asc = -f.getbbox('H', anchor='ls')[1] / UP
    data, rows = [], []
    for ch in sorted(TEXT):
        x0, y0, x1, y1 = f.getbbox(ch, anchor='ls'); adv = f.getlength(ch) / UP
        if x1 <= x0: rows.append((ord(ch), 0, 0, 0, 0, 0, adv)); continue
        l, t = int(np.floor(x0 / UP)) - PAD, int(np.floor(y0 / UP)) - PAD; w, h = int(np.ceil(x1 / UP)) + PAD - l, int(np.ceil(y1 / UP)) + PAD - t
        im = Image.new('L', (w * UP, h * UP)); ImageDraw.Draw(im).text((-l * UP, -t * UP), ch, font=f, fill=255, anchor='ls')
        a = np.asarray(im) > 127; d = (ndimage.distance_transform_edt(a) - ndimage.distance_transform_edt(~a)) / UP
        d = d.reshape(h, UP, w, UP).mean((1, 3)); q = np.clip(np.round((d / REACH + 1) * 31.5), 0, 63).astype(int)
        rows.append((ord(ch), sum(map(len, data)), w, h, l, t, adv)); data.append(''.join(chr(48 + v + (v >= 44)) for v in q.ravel()))
    s = ''.join(data)
    with open(out, 'w', encoding='utf-8') as o:
        o.write('// Written by devtools/c3_ui_font.py from Roboto Medium (SIL Open Font License 1.1, ui_font.LICENSE): do not edit.\n'
                '// A distance field a glyph: level = ((c - 48) - (c > 92)), 0..63, the edge at 31.5, UI_REACH pixels each way.\n#pragma once\n'
                f'#define UI_CAP {asc:.3f}f\n#define UI_REACH {REACH}f\n'
                'typedef struct { unsigned short code; int at; unsigned char w, h; signed char l, t; float adv; } ui_glyph;   // l, t: the box from the pen on the base line\n'
                f'static const ui_glyph UI_GLYPHS[{len(rows)}] = {{\n')
        for r in rows: o.write('    {%d, %d, %d, %d, %d, %d, %.3ff},\n' % r)
        o.write('};\nstatic const char UI_SDF[] =\n' + '\n'.join(f'    "{s[i:i + 150]}"' for i in range(0, len(s), 150)) + ';\n')
    print(len(rows), 'glyphs', len(s), 'bytes')


main(*sys.argv[1:3])
