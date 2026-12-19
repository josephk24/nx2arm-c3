# nx2arm-c3 (c3styles1): appends one more set of the prompt icons (frames 27..52's pictures, from another skin atlas) to the "Button" clip of Buttons.gfx,
# so one Buttons.gfx carries all the icon styles (coloured = frames 27..52, green = 61..86, white = 87..112; loader.c c3_icon_for picks the set).
# Derived from mk_buttons6.py (crysis2/layout/ui of josephk24/gamehub). Usage: IDB=41000 c3_buttons_styles.py in.gfx atlas.png out.gfx [preview.png] [theme.tsv]
# (patch-c3wm2) = mk_buttons3.py + frames 49..52: the weapon menu's group colours (mk_wm_icons2.py markers, the same for every weapon) beside the menu's groups instead of the game's letters
# Adds frames 27..29 to the "Button" clip (sprite 75) of Crysis 3's Libs/UI/Buttons.gfx: our touch pad's NANOVISIONE / MENU ARMA / GRANATA icons,
# blinking (18-frame loop: 11 full, 6 dim, 1 empty). Usage: mk_buttons.py in.gfx atlas.png out.gfx [preview.png]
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

src, atlas, dst = sys.argv[1:4]
sig, ver, body = gfx.load(src)
tl = gfx.tags(body)
A = Image.open(atlas).convert('RGBA')
theme = sys.argv[5] if len(sys.argv) > 5 else atlas.rsplit('/', 1)[0] + '/theme.tsv'
rows = [l.rstrip('\n').split('\t') for l in open(theme) if l.startswith('sprite\tphone\t')]
def sprite(ctl, sub, st):
    r = [x for x in rows if x[2] == ctl and x[3] == sub and x[4] == st]
    if not r: print("missing", ctl, "-> empty"); im = Image.new("RGBA", (128, 128), (0, 0, 0, 0)); im.putpixel((64, 64), (0, 0, 0, 10)); return im
    x, y, w, h = map(int, r[-1][5:9]); return A.crop((x, y, x + w, y + h))   # the last layer: the icon (the first is the key cap)
def drop_label(c):
    # the pad sprites carry their letter above the icon (A, ZL, R3 ...): a first band of rows, then empty rows, then the icon. Keep the icon only
    al = c.getchannel('A'); W, H = c.size; on = [any(al.getpixel((x, y)) > 24 for x in range(W)) for y in range(H)]
    bands = []; y = 0
    while y < H:
        if on[y]:
            y0 = y
            while y < H and on[y]: y += 1
            bands.append((y0, y))
        else: y += 1
    if len(bands) >= 2:   # the tallest band is the icon: everything above it (letter, its ticks) goes
        top = max(bands, key=lambda b: b[1] - b[0])[0]
        if top > 0: c = c.copy(); c.paste((0, 0, 0, 0), (0, 0, W, top))
    return c
def despeckle(c):
    # leftovers of the letter (the ticks around ZL, a dot by L): drop blobs much smaller than the biggest one
    al = c.getchannel('A'); W, H = c.size; m = [[al.getpixel((x, y)) > 24 for x in range(W)] for y in range(H)]
    seen = [[0] * W for _ in range(H)]; comps = []
    for y in range(H):
        for x in range(W):
            if m[y][x] and not seen[y][x]:
                st = [(x, y)]; seen[y][x] = 1; px = []
                while st:
                    a, b = st.pop(); px.append((a, b))
                    for dx in (-2, -1, 0, 1, 2):
                        for dy in (-2, -1, 0, 1, 2):
                            u, v = a + dx, b + dy
                            if 0 <= u < W and 0 <= v < H and m[v][u] and not seen[v][u]: seen[v][u] = 1; st.append((u, v))
                comps.append(px)
    if len(comps) < 2: return c
    big = max(len(p) for p in comps); c = c.copy()
    for p in comps:
        if len(p) < big * 0.04:
            for a, b in p: c.putpixel((a, b), (0, 0, 0, 0))
    return c
def square(c, k=1.08):
    bb = c.getchannel('A').point(lambda v: 255 if v > 8 else 0).getbbox()
    cx0, cy0 = (bb[0] + bb[2]) / 2, (bb[1] + bb[3]) / 2; s = max(bb[2] - bb[0], bb[3] - bb[1]) * k
    out = Image.new('RGBA', (int(s) + 2, int(s) + 2), (0, 0, 0, 0)); out.alpha_composite(c, (int(s / 2 - cx0) + 1, int(s / 2 - cy0) + 1))
    return out.resize((128, 128), Image.LANCZOS)
# frames 27.. in this order (loader.c c3_icon_for uses the same numbers)
SPEC = [('nightvis', '-', 'idle'), ('weaponmenu', '-', 'idle'), ('grenade', '-', 'idle'),                          # 27 28 29
        ('a', '-', 'idle'), ('b', '-', 'idle'), ('x', '-', 'idle'), ('y', '-', 'idle'),                              # 30 31 32 33
        ('l', '-', 'idle'), ('r', '-', 'idle'), ('zl', '-', 'idle'), ('zr', '-', 'idle'),                            # 34 35 36 37
        ('ls', '-', 'idle'), ('rs', '-', 'idle'), ('plus', '-', 'idle'), ('minus', '-', 'idle'),                     # 38 39 40 41
        ('dpad', 'up', 'idle'), ('dpad', 'down', 'idle'), ('dpad', 'left', 'idle'), ('dpad', 'right', 'idle'),       # 42 43 44 45
        ('c3use', '-', 'held'), ('c3take', '-', 'held'), ('c3hack', '-', 'held'),                                 # 46 47 48 (c3pop2: VIOLA)
        ('c3m_scope', '-', 'idle'), ('c3m_barrel', '-', 'idle'), ('c3m_bottom', '-', 'idle'), ('c3m_ammo', '-', 'idle')]   # 49 50 51 52 (c3wm2: the groups' colours)
LABELED = ('a', 'b', 'x', 'y', 'l', 'r', 'zl', 'zr', 'ls', 'rs', 'c3use', 'c3take')
import os
from PIL import ImageFilter
HALO = float(os.environ.get('HALO', '1'))   # (c3prompt2) a dark soft shadow around each icon, as the prompt's letters have their dark outline: icons stand out on light backgrounds
def halo(im, content=100):
    # the icon shrunk to `content` px in the 128 canvas (room for the shadow), the shadow = its shape grown 4 px and blurred, black at 75%
    small = im.resize((content, content), Image.LANCZOS); out = Image.new('RGBA', (128, 128), (0, 0, 0, 0)); o = (128 - content) // 2
    a = Image.new('L', (128, 128), 0); a.paste(small.getchannel('A'), (o, o))
    sh = a.filter(ImageFilter.MaxFilter(9)).filter(ImageFilter.GaussianBlur(4)).point(lambda v: int(v * 0.75))
    out.paste((0, 0, 0, 255), (0, 0, 128, 128), sh); out.alpha_composite(small, (o, o)); return out
icons = [square(despeckle(drop_label(sprite(*sp)) if sp[0] in LABELED else sprite(*sp)), 1.7 if sp[0] == 'plus' else 1.08) for sp in SPEC]
if HALO: icons = [halo(im) for im in icons]
IDB = int(os.environ.get('IDB', '41000'))   # first free character id of this set (ours stop at 165, the eye/jump/fire icons use 40001..40033)
PX = 128; SIDE = int(os.environ.get('SIDE', '1250'))   # (c3prompt2) 1250 twips, the icon itself 100/128 of it = 980 (+40% on the d-pad glyphs' 700)
new = b''; frames = []
for k, im in enumerate(icons):
    bid, sid, wid = IDB + k * 3, IDB + 1 + k * 3, IDB + 2 + k * 3
    new += lossless2(bid, im) + shape(sid, bid, SIDE, PX) + blink_sprite(wid, sid); frames.append(wid)
def tags_h(b, pos):
    r = []
    while pos < len(b):
        h0 = pos; hw = struct.unpack('<H', b[pos:pos + 2])[0]; pos += 2; code, L = hw >> 6, hw & 63
        if L == 63: L = struct.unpack('<I', b[pos:pos + 4])[0]; pos += 4
        r.append((code, h0, pos, L)); pos += L
        if code == 0: break
    return r
out = bytearray(); pos = gfx.rect(body, 0)[1] + 4; out += body[:pos]
for code, h0, p, L in tags_h(body, pos):
    raw = body[h0:p + L]
    if code == 39 and struct.unpack('<H', body[p:p + 2])[0] == 75:
        sub = gfx.tags(body, p + 4); fc = struct.unpack('<H', body[p + 2:p + 4])[0]
        inner = body[p + 4:sub[-1][1] - 2]   # everything before the sprite's End
        for k, wid in enumerate(frames):
            inner += tag(28, struct.pack('<H', 1)) + tag(12, b'\x07\x00') + po2(0x36, 1, wid, matrix(), ratio=fc + k, name='Icon') + tag(1, b'')
        inner += tag(0, b'')
        out += new + tag(39, struct.pack('<HH', 75, fc + len(frames)) + inner, True)
        print('sprite 75: %d -> %d frames' % (fc, fc + len(frames)))
    else: out += raw
body2 = bytes(out)
open(dst, 'wb').write(b'CFX' + bytes([ver]) + struct.pack('<I', 8 + len(body2)) + zlib.compress(body2, 9))
# check: parse it back
s2, v2, b2 = gfx.load(dst); t2 = gfx.tags(b2)
assert t2[-1][0] == 0 and t2[-1][1] + t2[-1][2] == len(b2), 'trailing data'
for code, p, L in t2:
    if code == 39 and struct.unpack('<H', b2[p:p + 2])[0] == 75:
        st = gfx.tags(b2, p + 4); assert st[-1][0] == 0 and st[-1][1] + st[-1][2] == p + L, 'sprite 75 length'
        print('frames', sum(1 for x in st if x[0] == 1))
print('wrote', dst, len(body), '->', len(body2))
if len(sys.argv) > 4:
    R = (len(icons) + 6) // 7
    pv = Image.new('RGBA', (7 * 140, 2 * R * 140), (30, 30, 30, 255)); pv.paste((205, 212, 218, 255), (0, R * 140, 7 * 140, 2 * R * 140))   # dark and light backgrounds
    for half in (0, R):
        for k, im in enumerate(icons): pv.alpha_composite(im, (6 + (k % 7) * 140, 6 + (k // 7 + half) * 140))
    pv.save(sys.argv[4])
