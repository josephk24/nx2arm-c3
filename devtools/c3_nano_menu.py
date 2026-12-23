#!/usr/bin/env python3
"""nx2arm-c3: the menus' keys drawn as each look's keys of play: Nanosuit's squares with two corners cut (phone_verde.png), Colour's rounded ones (phone.png).
The sheets' plain / back / weapon-group cells, and the prompts' frames: 90..105 Nanosuit, 106..121 Colour (12 keys, then the weapon menu's A B X Y in their colours).
Usage: c3_nano_menu.py <the game's Libs/UI/Buttons.gfx> <phone_verde.png> <phone.png> <buttons.gfxdelta with 89 frames>; writes the theme's sheets and the port's delta."""
import sys,struct,zlib,json,math,os
os.environ['BLINK']='0'
GAME,SHEET,COLOUR,DELTA=sys.argv[1:5];R0=os.path.dirname(os.path.dirname(os.path.abspath(__file__)))+'/'; sys.path.insert(0,R0+'devtools'); import c3_buttons_recolor as R,c3gfx as gfx
import numpy as np
from PIL import Image,ImageDraw,ImageFont
FONT='/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
LET={'a':'A','b':'B','x':'X','y':'Y','l':'L','r':'R','zl':'ZL'}
MINT=((110,235,190),(10,24,24,130),(58,128,108,205))
def cap(n,held=0,R=.87,col=None):
    S=4;N=n*S;y,x=np.mgrid[0:N,0:N];x=(x+.5-N/2)/(N/2);y=(y+.5-N/2)/(N/2)
    d=np.maximum(np.maximum(abs(x),abs(y))-R,abs(x-y)*.70710678-R*1.151);w=.052 if held else .040
    e,f,h=MINT if col is None else (tuple(col),tuple(int(c*.55) for c in col)+(235,),tuple(col)+(235,))
    o=np.zeros((N,N,4));o[...,:3]=(4,12,12);o[...,3]=np.where((d>=0)&(d<.09),204*(1-np.clip(d,0,.09)/.09),0)
    o[d<0]=h if held else f;o[(d<0)&(d>-w)]=e+(255 if held or col is not None else 235,)
    return Image.fromarray(o.astype('uint8'),'RGBA').convert('RGBa').resize((n,n),Image.LANCZOS).convert('RGBA')
def art(n,name,k=1.):
    S=4;N=n*S;c=N/2;A=Image.new('L',(N,N),0);a=ImageDraw.Draw(A);m=N*k
    if name in LET:
        t=LET[name];f=ImageFont.truetype(FONT,int(m*(.34 if len(t)>1 else .50)));b=a.textbbox((0,0),t,font=f);a.text((c-(b[0]+b[2])/2,c-(b[1]+b[3])/2),t,font=f,fill=255)
    elif name=='back':
        w,h,s=m*.25,m*.19,m*.075;a.polygon([(c-w,c),(c-w*.1,c-h),(c-w*.1,c-s),(c+w,c-s),(c+w,c+s),(c-w*.1,c+s),(c-w*.1,c+h)],fill=255)
    else:
        h,w=m*.19,m*.23;p=[(0,-h),(w,h*.85),(-w,h*.85)]
        q={'up':p,'down':[(x,-y) for x,y in p],'left':[(y,x) for x,y in p],'right':[(-y,x) for x,y in p]}[name];a.polygon([(c+x,c+y) for x,y in q],fill=255)
    A=A.resize((n,n),Image.LANCZOS);o=Image.new('RGBA',(n,n),(246,252,250,0));o.putalpha(A);return o
def key(n,name,held=0,R=.87,col=None):
    o=cap(n,held,R,col);o.alpha_composite(art(n,name,R/.87));return o
CAPS=[Image.open(COLOUR).convert('RGBA').crop((x,y,x+184,y+184)) for x,y in ((700,1620),(746,2092))]   # Colour's own key cap, at rest and pressed
def rcap(n,held=0,R=.87,col=None,solid=0):
    if col is None:
        m=int(round(n*R/.87));c=CAPS[1 if held else 0].resize((m,m),Image.LANCZOS);o=Image.new('RGBA',(n,n));o.alpha_composite(c,((n-m)//2,)*2);return o
    S=4;N=n*S;o=Image.new('RGBA',(N,N),(4,12,12,0));d=ImageDraw.Draw(o);a,b,q=N*.055,N*.945,N*.135
    d.rounded_rectangle((a-N*.01,a,b+N*.01,b+N*.03),q,fill=(4,12,12,150))
    d.rounded_rectangle((a,a,b,b),q,fill=tuple(col)+(255,) if solid else tuple(int(c*.45) for c in col)+(240,),outline=(255,255,255,255) if solid else tuple(col)+(255,),width=int(N*.034))
    return o.convert('RGBa').resize((n,n),Image.LANCZOS).convert('RGBA')
def rkey(n,name,held=0,R=.87,col=None):
    o=rcap(n,held,R,col);o.alpha_composite(art(n,name,R/.87));return o
T=R0+'nxnative/dm/android/themes/crysis3/'
def sheet(src,out,colour):
    im=Image.open(src).convert('RGBA');done={}
    for l in open(T+'theme.tsv',encoding='utf-8'):
        p=l.rstrip('\n').split('\t')
        if p[0]!='sprite' or p[1]!='phone':continue
        c,way,st=p[2:5];x,y,w,h=map(int,p[5:9])
        if c=='c3back' and st in('idle','held'):nm=('back',st=='held',.87)
        elif st in('plain','plainheld') and (c in LET or c.startswith('dpad')):nm=(c if c in LET else way if c=='dpad' else c[5:],st=='plainheld',.87 if c in LET else .78)
        elif c.startswith('c3g_') and st=='idle':nm=(c,0,.87)
        else:continue
        if done.setdefault((x,y),nm)!=nm:raise SystemExit((c,st,'shared cell'))
        if nm[0].startswith('c3g_'):
            cl=im.crop((x,y,x+w,y+h));a=np.asarray(cl).astype(float);wh=a[...,:3].min(-1)*a[...,3]/255
            z=np.asarray(cl).reshape(-1,4);sat=(z[:,:3].max(1).astype(int)-z[:,:3].min(1)>90)&(z[:,3]>240);col=tuple(int(v) for v in np.median(z[sat][:,:3],0))
            m=Image.new('L',(w,h));q=.365;cx,cy=w/2,h/2
            ImageDraw.Draw(m).polygon([(cx-w*q,cy),(cx-w*q/2,cy-h*.335),(cx+w*q/2,cy-h*.335),(cx+w*q,cy),(cx+w*q/2,cy+h*.335),(cx-w*q/2,cy+h*.335)],fill=255)
            lo=min(col);g=np.zeros((h,w,4),np.uint8);g[...,:3]=(246,252,250);g[...,3]=(np.clip((wh-lo-25)/(225-lo),0,1)*np.asarray(m)).astype(np.uint8)
            k=(rcap(w,0,.87,col,1) if colour else cap(w,0,.87,col));k.alpha_composite(Image.fromarray(g))
        else:k=(rkey if colour else key)(w,*nm[:2],R=nm[2])
        im.paste(k,(x,y))
    im.save(T+out);print(out,len(done),'cells')
sheet(SHEET,'phone_verde.png',0);sheet(COLOUR,'phone.png',1)
src=open(R0+'devtools/c3_buttons_eye.py').read();H={'__file__':R0+'devtools/c3_buttons_eye.py'};exec(src[:src.index('from PIL import ImageFilter')],H)
base=zlib.decompress(open(GAME,'rb').read()[8:])
def build(h,l):return b''.join(base[a:a+n] if k=='c' else l[a:a+n] for k,a,n in h['ops'])
head,lit=R.load(DELTA);old=build(head,lit);assert zlib.crc32(old)==head['out_crc']
bf={x[2]:R.image(*x[3:]) for x in R.bitmaps(old)}
def ring(i):   # the coloured letters' own colour
    z=np.asarray(bf[i].convert('RGBA')).reshape(-1,4);s=(z[:,3]>240)&(z[:,:3].max(1)>200)&(z[:,:3].max(1).astype(int)-z[:,:3].min(1)>90);return tuple(int(v) for v in np.median(z[s][:,:3],0))
names=['a','b','x','y','l','r','zl','up','down','left','right','back']
pics=[f for k in (key,rkey) for f in [k(128,n) for n in names]+[k(128,n,0,.87,ring(i)) for n,i in zip('abxy',(154,157,160,163))]]
sp=[(42031+10*k,p) for k,p in enumerate(pics)]
used={struct.unpack('<H',old[p:p+2])[0] for c,p,L in gfx.tags(old) if c in(2,22,36,39,83)};assert not {i+k for i,_ in sp for k in(0,1,2)}&used
adds=b''.join(H['lossless2'](i,p)+H['shape'](i+1,i,1250,p.width)+H['blink_sprite'](i+2,i+1) for i,p in sp)
pos=(5+4*(old[0]>>3)+7)//8+4;out=bytearray(old[:pos]);hit=0
while pos<len(old):
    h0=pos;hw=struct.unpack('<H',old[pos:pos+2])[0];pos+=2;code,L=hw>>6,hw&63
    if L==63:L=struct.unpack('<I',old[pos:pos+4])[0];pos+=4
    t=old[pos:pos+L]
    if code==39 and struct.unpack('<H',t[:2])[0]==75:
        fc=struct.unpack('<H',t[2:4])[0];assert fc==89;sub=list(gfx.tags(old,pos+4));inner=old[pos+4:sub[-1][1]-2]
        for k,(i,_) in enumerate(sp):inner+=H['tag'](28,struct.pack('<H',1))+H['tag'](12,b'\x07\x00')+H['po2'](0x36,1,i+2,H['matrix'](),ratio=fc+k,name='Icon')+H['tag'](1,b'')
        out+=adds+H['tag'](39,struct.pack('<HH',75,fc+len(sp))+inner+H['tag'](0,b''),True);hit+=1
    else:out+=old[h0:pos+L]
    pos+=L
    if code==0:break
out=bytes(out);assert hit==1 and len(head['ops'])==1 and head['ops'][0][0]=='l'
head['ops']=[['l',0,len(out)]];head['out_len']=len(out);head['out_crc']=zlib.crc32(out);j=json.dumps(head).encode()
D=R0+'porter/mods/0100CD3010AE2000/buttons.gfxdelta';open(D,'wb').write(struct.pack('<I',len(j))+j+zlib.compress(out,9))
o=build(*R.load(D));assert o==out;b2={x[2]:x[5] for x in R.bitmaps(o)};b1={x[2]:x[5] for x in R.bitmaps(old)};assert all(b2[k]==v for k,v in b1.items())
for c,p,L in gfx.tags(o):
    if c==39 and struct.unpack('<H',o[p:p+2])[0]==75:print('frames',sum(x[0]==1 for x in gfx.tags(o,p+4)),[gfx.po2(o[a:a+n])['char'] for q,a,n in gfx.tags(o,p+4) if q==26][-17:])
