# nx2arm-c3 (c3eye1): adds frame 57 to the "Button" clip (sprite 75) of a Crysis 3 Libs/UI/Buttons.gfx that already carries our frames 27..56:
# the crossed eye (the cloak key's "Eye" look, gfx_vk_present.c) as the prompt icon, so the game's hint matches the touch key.
# Usage: [WHICH=eye|jump|tapswipe|fire] c3_buttons_eye.py in.gfx out.gfx [preview.png]   (eye: frame 57 on a 56-frame file; jump: frame 58, the jump key's arrows, on a 57-frame file)    (no network, Pillow only; the helpers are those of mk_buttons6.py of the gamehub repo)
import sys, struct, zlib, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import c3gfx as gfx
from PIL import Image

class BW:
    def __init__(s): s.bits = []
    def u(s, v, n): s.bits += [(v >> (n - 1 - i)) & 1 for i in range(n)]
    def sg(s, v, n): s.u(v & ((1 << n) - 1), n)
    def bytes(s):
        b = s.bits + [0] * (-len(s.bits) % 8)
        return bytes(int(''.join(map(str, b[i:i + 8])), 2) for i in range(0, len(b), 8))
def nb(*vals): return max(max(abs(v).bit_length() + 1 for v in vals), 2)
def rect(x0, x1, y0, y1):
    w = BW(); n = nb(x0, x1, y0, y1); w.u(n, 5); [w.sg(v, n) for v in (x0, x1, y0, y1)]; return w.bytes()
def matrix(sx=None, tx=0, ty=0):
    w = BW()
    if sx is None: w.u(0, 1)
    else: f = int(round(sx * 65536)); n = nb(f); w.u(1, 1); w.u(n, 5); w.sg(f, n); w.sg(f, n)
    w.u(0, 1)
    if tx or ty: n = nb(tx, ty); w.u(n, 5); w.sg(tx, n); w.sg(ty, n)
    else: w.u(0, 5)
    return w.bytes()
def cxa(r, g, b, a):
    w = BW(); w.u(0, 1); w.u(1, 1); n = nb(r, g, b, a); w.u(n, 4); [w.sg(v, n) for v in (r, g, b, a)]; return w.bytes()
def tag(code, data, long=False):
    if len(data) < 63 and not long: return struct.pack('<H', code << 6 | len(data)) + data
    return struct.pack('<HI', code << 6 | 63, len(data)) + data
def lossless2(cid, im):
    im = im.convert('RGBA'); px = bytearray()
    for r, g, b, a in (im.get_flattened_data() if hasattr(im, 'get_flattened_data') else im.getdata()): px += bytes((a, r * a // 255, g * a // 255, b * a // 255))   # ARGB, premultiplied
    return tag(36, struct.pack('<HBHH', cid, 5, im.width, im.height) + zlib.compress(bytes(px), 9), True)
def shape(cid, bid, side, px):
    h = side // 2
    d = struct.pack('<H', cid) + rect(-h, h, -h, h)
    d += bytes([1, 0x41]) + struct.pack('<H', bid) + matrix(side / px, -h, -h)   # one clipped smoothed bitmap fill, scale = twips per bitmap pixel
    d += bytes([0])                                                                 # no line styles
    w = BW(); w.u(1, 4); w.u(0, 4)                                                  # NumFillBits 1, NumLineBits 0
    w.u(0, 1); w.u(0, 1); w.u(0, 1); w.u(1, 1); w.u(0, 1); w.u(1, 1)               # style change: fill style 1 + move to
    n = nb(-h); w.u(n, 5); w.sg(-h, n); w.sg(-h, n); w.u(1, 1)
    for dx, dy in ((side, 0), (0, side), (-side, 0), (0, -side)):                 # clockwise (y down): fill 1 = inside
        n = nb(dx, dy); w.u(1, 1); w.u(1, 1); w.u(n - 2, 4); w.u(1, 1); w.sg(dx, n); w.sg(dy, n)
    w.u(0, 6)                                                                       # end of shape
    return tag(2, d + w.bytes(), True)
def po2(flags, depth, char=None, mtx=b'', cx=b'', ratio=None, name=None):
    d = bytes([flags]) + struct.pack('<H', depth)
    if char is not None: d += struct.pack('<H', char)
    d += mtx + cx
    if ratio is not None: d += struct.pack('<H', ratio)
    if name: d += name.encode() + b'\0'
    return tag(26, d)
def blink_sprite(cid, sh):
    if os.environ.get('BLINK', '1') == '0':   # (c3prompt3) still icon: one frame
        return tag(39, struct.pack('<HH', cid, 1) + po2(0x06, 1, sh, matrix()) + tag(1, b'') + tag(0, b''), True)
    t = po2(0x06, 1, sh, matrix()) + tag(1, b'') * 11
    t += tag(28, struct.pack('<H', 1)) + po2(0x0e, 1, sh, matrix(), cxa(256, 256, 256, 72)) + tag(1, b'') * 6
    t += tag(28, struct.pack('<H', 1)) + tag(1, b'') + tag(0, b'')
    return tag(39, struct.pack('<HH', cid, 18) + t, True)

from PIL import ImageFilter, ImageDraw, ImageFont
import math
def eye_icon(S=4):
    # the key's look (gfx_vk_present.c): a white ring, an almond eye, an iris ring and a dot, a bar across; drawn big and reduced
    N = 128 * S; im = Image.new('RGBA', (N, N), (0, 0, 0, 0)); d = ImageDraw.Draw(im); c = N / 2; r = N * 0.46; lw = max(2, int(N * 0.052)); white = (255, 255, 255, 255)
    d.ellipse([c - r, c - r, c + r, c + r], outline=white, width=lw)
    ex, eh, n = r * 0.74, r * 0.50, 28
    top = [(c - ex + 2 * ex * i / n, c - eh * (1 - (2 * i / n - 1) ** 2)) for i in range(n + 1)]
    d.line(top, fill=white, width=lw, joint='curve'); d.line([(x, 2 * c - y) for x, y in top], fill=white, width=lw, joint='curve')
    d.ellipse([c - r * .30, c - r * .30, c + r * .30, c + r * .30], outline=white, width=lw)
    d.ellipse([c - r * .12, c - r * .12, c + r * .12, c + r * .12], fill=white)
    d.line([(c - r * .60, c + r * .62), (c + r * .60, c - r * .62)], fill=white, width=int(lw * 1.2))
    return im.resize((128, 128), Image.LANCZOS)
def halo(im, content=100):   # as mk_buttons6.py: a dark soft shadow round the icon
    small = im.resize((content, content), Image.LANCZOS); out = Image.new('RGBA', (128, 128), (0, 0, 0, 0)); o = (128 - content) // 2
    a = Image.new('L', (128, 128), 0); a.paste(small.getchannel('A'), (o, o))
    sh = a.filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.GaussianBlur(4)).point(lambda v: int(v * 0.75))
    out.paste((0, 0, 0, 255), (0, 0, 128, 128), sh); out.alpha_composite(small, (o, o)); return out
src, dst = sys.argv[1:3]
sig, ver, body = gfx.load(src)
def jump_icon(S=4):
    # the jump key's look (gfx_vk_present.c): a dot, chevrons up in mint (jump), chevrons down in amber (crouch), the nearest the brightest
    N = 128 * S; im = Image.new('RGBA', (N, N), (0, 0, 0, 0)); d = ImageDraw.Draw(im); c = N / 2; lw = int(N * 0.05); hw, hh, st, y0 = N * 0.22, N * 0.10, N * 0.17, N * 0.15
    mint, amber = (140, 255, 200, 255), (255, 176, 40, 255)
    d.ellipse([c - N * .045, c - N * .045, c + N * .045, c + N * .045], fill=(255, 255, 255, 255))
    for k in range(2):
        a = int(255 * (1 - 0.25 * k)); yu, yd = c - y0 - k * st, c + y0 + k * st
        d.line([(c - hw, yu), (c, yu - hh), (c + hw, yu)], fill=mint[:3] + (a,), width=lw, joint='curve')
        d.line([(c - hw, yd), (c, yd + hh), (c + hw, yd)], fill=amber[:3] + (a,), width=lw, joint='curve')
    return im.resize((128, 128), Image.LANCZOS)
def tapswipe_icon(S=4):
    # the jump key's old look: TAP, two chevrons up (mint), a thin line, one chevron down (blue), SWIPE
    N = 128 * S; im = Image.new('RGBA', (N, N), (0, 0, 0, 0)); d = ImageDraw.Draw(im); c = N / 2; lw = int(N * 0.05); hw, hh = N * 0.205, N * 0.10
    mint, blue = (130, 225, 200, 255), (80, 170, 215, 255)
    f = ImageFont.truetype('/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', int(N * 0.12))
    d.text((c, N * 0.09), 'TAP', font=f, fill=(255, 255, 255, 255), anchor='mm'); d.text((c, N * 0.91), 'SWIPE', font=f, fill=(255, 255, 255, 255), anchor='mm')
    for k in range(2):
        y = N * (0.25 + 0.13 * k); d.line([(c - hw, y + hh), (c, y), (c + hw, y + hh)], fill=mint, width=lw, joint='curve')
    d.line([(c - hw, N * 0.55), (c + hw, N * 0.55)], fill=(140, 255, 200, 120), width=max(2, lw // 3))
    y = N * 0.64; d.line([(c - hw, y), (c, y + hh), (c + hw, y)], fill=blue, width=lw, joint='curve')
    return im.resize((128, 128), Image.LANCZOS)
def fire_icon(S=4):
    # the fire key's look with a gun (gfx_vk_present.c, DM_BTN_ZR): a white ring and a white bullet (case, then the tip in two steps)
    N = 128 * S; im = Image.new('RGBA', (N, N), (0, 0, 0, 0)); d = ImageDraw.Draw(im); c = N / 2; R = N * 0.46; w = (255, 255, 255, 255)
    d.ellipse([c - R * .92, c - R * .92, c + R * .92, c + R * .92], outline=w, width=max(2, int(R * 0.09)))
    bw = R * 0.13
    d.rectangle([c - bw, c - R * .08, c + bw, c + R * .42], fill=w)
    d.polygon([(c - bw, c - R * .08), (c - bw, c - R * .20), (c - bw * .6, c - R * .36), (c, c - R * .48), (c + bw * .6, c - R * .36), (c + bw, c - R * .20), (c + bw, c - R * .08)], fill=w)   # the pointed tip
    return im.resize((128, 128), Image.LANCZOS)
WHICH = os.environ.get('WHICH', 'eye'); NEED = {'eye': 56, 'jump': 57, 'tapswipe': 58, 'fire': 59}[WHICH]
icon = halo({'eye': eye_icon, 'jump': jump_icon, 'tapswipe': tapswipe_icon, 'fire': fire_icon}[WHICH]())
BID, SID, WID = {'eye': (40001, 40002, 40003), 'jump': (40011, 40012, 40013), 'tapswipe': (40021, 40022, 40023), 'fire': (40031, 40032, 40033)}[WHICH]   # unused character ids (ours stop at 165)
SIDE = int(os.environ.get('SIDE', '1250'))
used = {struct.unpack('<H', body[p:p + 2])[0] for code, p, L in gfx.tags(body) if code in (2, 22, 36, 39, 83, 69, 77, 1000)}
assert not ({BID, SID, WID} & used), 'ids in use'
new = lossless2(BID, icon) + shape(SID, BID, SIDE, 128) + blink_sprite(WID, SID)
def tags_h(b, pos):
    r = []
    while pos < len(b):
        h0 = pos; hw = struct.unpack('<H', b[pos:pos + 2])[0]; pos += 2; code, L = hw >> 6, hw & 63
        if L == 63: L = struct.unpack('<I', b[pos:pos + 4])[0]; pos += 4
        r.append((code, h0, pos, L)); pos += L
        if code == 0: break
    return r
out = bytearray(); pos = gfx.rect(body, 0)[1] + 4; out += body[:pos]; done = 0
for code, h0, p, L in tags_h(body, pos):
    raw = body[h0:p + L]
    if code == 39 and struct.unpack('<H', body[p:p + 2])[0] == 75:
        sub = gfx.tags(body, p + 4); fc = struct.unpack('<H', body[p + 2:p + 4])[0]
        assert fc == NEED, 'expected %d frames, got %d' % (NEED, fc)
        inner = body[p + 4:sub[-1][1] - 2]
        inner += tag(28, struct.pack('<H', 1)) + tag(12, b'\x07\x00') + po2(0x36, 1, WID, matrix(), ratio=fc, name='Icon') + tag(1, b'') + tag(0, b'')
        out += new + tag(39, struct.pack('<HH', 75, fc + 1) + inner, True); done = 1
        print('sprite 75: %d -> %d frames' % (fc, fc + 1))
    else: out += raw
assert done
body2 = bytes(out)
open(dst, 'wb').write(b'CFX' + bytes([ver]) + struct.pack('<I', 8 + len(body2)) + zlib.compress(body2, 9))
s2, v2, b2 = gfx.load(dst); t2 = gfx.tags(b2)
assert t2[-1][0] == 0 and t2[-1][1] + t2[-1][2] == len(b2), 'trailing data'
for code, p, L in t2:
    if code == 39 and struct.unpack('<H', b2[p:p + 2])[0] == 75:
        st = gfx.tags(b2, p + 4); assert st[-1][0] == 0 and st[-1][1] + st[-1][2] == p + L, 'sprite 75 length'; print('frames', sum(1 for x in st if x[0] == 1))
print('wrote', dst, len(body), '->', len(body2))
if len(sys.argv) > 3:
    pv = Image.new('RGBA', (300, 150), (30, 30, 30, 255)); pv.paste((205, 212, 218, 255), (150, 0, 300, 150)); pv.alpha_composite(icon, (11, 11)); pv.alpha_composite(icon, (161, 11)); pv.save(sys.argv[3])
