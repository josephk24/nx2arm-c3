#!/usr/bin/env python3
"""nx2arm-c3 (c3armi1): the weapon in hand beside the counter of the top HUD, one picture for each kind of weapon (generic shapes of our own, told by the ammunition's name in
gfx_vk_present.c ov_c3_wkind), drawn into free cells of the phone skins' sheets (ov_c3_weapontex has the same places). Usage: c3_weapon_icons.py <repository> [preview.png | --redraw]"""
import math, sys
from PIL import Image, ImageDraw, ImageFilter
S = 6; W, H = 240, 96; CW, CH = 212, 86   # the drawing and its cell
CELLS = ((1136, 1144), (1348, 1144), (1560, 1144), (1772, 1144), (1600, 1972), (1812, 1972), (1064, 2000), (1276, 2000), (1764, 2276), (360, 2332), (1900, 318))   # the last, the grenade: 110 wide, the drawing's middle
PALE = (212, 249, 234)
def new(): m = Image.new('L', (W * S, H * S)); return m, ImageDraw.Draw(m)
def P(d, *v, f=255): d.polygon([(v[i] * S, v[i + 1] * S) for i in range(0, len(v), 2)], fill=f)
def R(d, x0, y0, x1, y1, f=255, r=0): d.rounded_rectangle((x0 * S, y0 * S, x1 * S, y1 * S), r * S, fill=f)
def C(d, x, y, r, f=255): d.ellipse(((x - r) * S, (y - r) * S, (x + r) * S, (y + r) * S), fill=f)
def L(d, x0, y0, x1, y1, w, f=255): d.line((x0 * S, y0 * S, x1 * S, y1 * S), fill=f, width=int(w * S))
def pistol():
    m,d=new(); P(d,66,24,170,24,174,28,174,42,66,42); R(d,70,45,150,51); P(d,140,42,170,42,178,52,186,84,160,84,150,56); d.arc((118*S,46*S,146*S,70*S),0,180,fill=255,width=4*S); L(d,132,50,128,62,3); L(d,156,28,156,38,2,0); L(d,161,28,161,38,2,0); L(d,166,28,166,38,2,0); P(d,72,24,72,20,77,20,77,24); return m
def smg():
    m,d=new(); R(d,60,28,160,46,r=2); R(d,34,33,62,39); R(d,30,31,42,41,r=1); P(d,140,46,158,46,166,76,148,76); P(d,96,46,114,46,112,88,94,88); d.arc((116*S,42*S,142*S,64*S),0,180,fill=255,width=4*S); L(d,160,32,204,32,4); P(d,198,30,206,30,206,58,198,58); R(d,88,20,124,26,r=2); R(d,94,24,98,30); R(d,114,24,118,30); L(d,70,33,90,33,2,0); return m
def rifle():
    m,d=new(); R(d,82,30,156,47,r=2); R(d,44,32,84,44,r=2); R(d,10,35,46,40); R(d,6,33,18,42,r=1); P(d,30,35,30,24,34,24,36,35); P(d,140,47,156,47,166,76,150,76); P(d,104,47,122,47,116,64,106,84,88,80,98,62); d.arc((120*S,42*S,144*S,64*S),0,180,fill=255,width=4*S); P(d,156,32,176,34,220,30,224,34,224,62,206,58,186,46,156,44); R(d,92,18,136,25,r=3); R(d,100,24,105,31); R(d,124,24,129,31)
    for x in (52,60,68,76): L(d,x,35,x,41,2.4,0)
    return m
def shotgun():
    m,d=new(); R(d,10,30,118,36); R(d,10,39,104,45); R(d,46,37,88,49,r=3); R(d,112,28,156,48,r=2); d.arc((126*S,42*S,150*S,64*S),0,180,fill=255,width=4*S); P(d,152,29,170,36,226,42,228,68,212,66,176,52,160,60,150,48)
    for x in (54,61,68,75,82): L(d,x,40,x,47,2,0)
    P(d,14,30,14,26,18,26,18,30); return m
def sniper():
    m,d=new(); R(d,4,37,96,41); R(d,2,34,16,44,r=1); R(d,90,33,154,47,r=2); P(d,154,34,176,38,222,34,228,36,228,60,206,58,196,50,170,48,160,66,148,66,144,47); R(d,96,15,148,24,r=3); P(d,96,13,86,11,86,28,96,26); P(d,148,15,156,13,156,26,148,24); R(d,108,23,113,34); R(d,132,23,137,34); P(d,106,47,124,47,122,62,104,62); L(d,66,41,54,70,3); L(d,70,41,80,70,3); return m
def heavy():
    m,d=new(); R(d,82,26,162,52,r=3); R(d,8,30,84,34); R(d,8,37,84,41); R(d,8,44,84,48); R(d,20,27,26,51); R(d,52,27,58,51); R(d,4,28,12,50,r=2); C(d,118,64,20); C(d,118,64,9,0); C(d,118,64,4); P(d,150,52,166,52,174,82,158,82); R(d,162,30,206,40,r=2); P(d,200,26,212,26,216,60,204,60); d.arc((96*S,8*S,140*S,40*S),180,360,fill=255,width=5*S); return m
def rockets():
    m,d=new(); R(d,34,26,206,48,r=2); P(d,34,22,18,18,18,56,34,52); P(d,206,24,224,18,224,56,206,50); P(d,88,48,102,48,108,78,94,78); P(d,132,48,146,48,152,74,138,74); R(d,104,12,130,22,r=2); R(d,112,21,120,27); L(d,48,32,48,42,2.4,0); L(d,192,32,192,42,2.4,0); L(d,60,37,180,37,2,0); return m
def launcher():
    m,d=new(); R(d,28,28,104,46,r=3); R(d,22,25,34,49,r=2); C(d,122,42,22); 
    for a in range(6): C(d,122+12*math.cos(a*math.pi/3),42+12*math.sin(a*math.pi/3),4.4,0)
    R(d,140,30,166,48,r=2); P(d,152,48,168,48,178,78,162,78); L(d,166,34,204,34,5); P(d,198,30,208,30,212,60,202,60); R(d,60,46,78,66,r=3); R(d,108,10,136,17,r=2); return m
def charge():
    m,d=new(); R(d,60,34,126,84,r=5)
    for x in (82,104): L(d,x,34,x,84,3,0)
    R(d,56,50,130,62,r=2); R(d,80,44,106,68,r=3,f=0); R(d,83,47,103,65,r=2); C(d,93,56,5,0); R(d,152,36,176,86,r=5); R(d,157,24,171,33,r=2); C(d,164,50,6,0); L(d,157,66,171,66,2.4,0); L(d,157,73,171,73,2.4,0); L(d,174,36,186,12,3); 
    for r in (12,20): d.arc(((186-r)*S,(12-r)*S,(186+r)*S,(12+r)*S),-35,60,fill=255,width=3*S)
    return m
def alien():
    m,d=new(); P(d,16,40,60,24,120,18,176,26,214,40,196,54,150,56,96,54,40,50); P(d,130,54,152,54,162,82,146,84); P(d,70,54,96,56,92,70,60,80); P(d,176,26,226,16,214,40); 
    P(d,40,40,76,31,120,28,112,35,70,42,f=0); C(d,140,38,8,0); C(d,140,38,4); L(d,156,34,186,38,3,0); return m
def grenade():
    m, d = new(); C(d, 116, 56, 27); R(d, 104, 18, 128, 34, r=2); P(d, 126, 18, 146, 22, 156, 54, 150, 56, 140, 32, 126, 30); d.arc((82 * S, 12 * S, 104 * S, 34 * S), 0, 360, fill=255, width=4 * S)
    for x in (103, 116, 129): L(d, x, 32, x, 82, 2.6, 0)
    for y in (45, 57, 69): L(d, 88, y, 144, y, 2.6, 0)
    return m
KINDS = (pistol, smg, rifle, shotgun, sniper, heavy, rockets, launcher, charge, alien, grenade)
def icon(m, c=PALE):
    w, h = CW - 12, round((CW - 12) * H / W); k = Image.new('L', (CW, CH)); k.paste(m.resize((w, h), Image.LANCZOS), (6, (CH - h) // 2)); o = Image.new('RGBA', (CW, CH))
    e = k.filter(ImageFilter.MaxFilter(5)).filter(ImageFilter.GaussianBlur(1.8)); o.putalpha(e.point(lambda v: int(v * .85))); f = Image.new('RGBA', (CW, CH), c + (255,)); f.putalpha(k); o.alpha_composite(f); return o
if __name__ == '__main__':
    pics = [icon(k()) for k in KINDS]; pics[-1] = pics[-1].crop((51, 0, 161, CH))
    for f in ('phone.png', 'phone_verde.png'):
        p = f'{sys.argv[1]}/nxnative/dm/android/themes/crysis3/{f}'; im = Image.open(p); assert im.mode == 'RGBA' and im.width == 2048 and im.height >= 2644
        for c, (x, y) in zip(pics, CELLS):
            old = im.crop((x, y, x + c.width, y + c.height)); assert old.getbbox() is None or '--redraw' in sys.argv or old.tobytes() == c.tobytes(), f'{f}: {x}, {y} is taken'; im.paste(c, (x, y))
        im.save(p, optimize=True)
    if len(sys.argv) > 2 and sys.argv[2] != '--redraw':
        s = Image.new('RGBA', (4 * CW, 3 * CH), (58, 72, 76, 255))
        for i, c in enumerate(pics): s.alpha_composite(c, (i % 4 * CW, i // 4 * CH))
        s.save(sys.argv[2])
