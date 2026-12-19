import sys, zlib, struct
TAGN = {0:'End',1:'ShowFrame',2:'DefineShape',4:'PlaceObject',6:'DefineBits',9:'SetBackgroundColor',10:'DefineFont',11:'DefineText',12:'DoAction',13:'DefineFontInfo',20:'DefineBitsLossless',21:'DefineBitsJPEG2',22:'DefineShape2',26:'PlaceObject2',28:'RemoveObject2',32:'DefineShape3',33:'DefineText2',35:'DefineBitsJPEG3',36:'DefineBitsLossless2',37:'DefineEditText',39:'DefineSprite',43:'FrameLabel',48:'DefineFont2',56:'ExportAssets',57:'ImportAssets',59:'DoInitAction',62:'DefineFontInfo2',69:'FileAttributes',70:'PlaceObject3',71:'ImportAssets2',73:'DefineFontAlignZones',74:'CSMTextSettings',75:'DefineFont3',76:'SymbolClass',77:'Metadata',78:'DefineScalingGrid',82:'DoABC',83:'DefineShape4',86:'DefineSceneAndFrameLabelData',88:'DefineFontName',1000:'GFX_ExporterInfo',1001:'GFX_DefineExternalImage',1002:'GFX_FontTextureInfo',1003:'GFX_DefineExternalGradient',1004:'GFX_DefineGradientMap',1005:'GFX_DefineCompactedFont',1006:'GFX_DefineExternalSound',1007:'GFX_DefineExternalStreamSound',1008:'GFX_DefineSubImage',1009:'GFX_DefineExternalImage2'}
def load(p):
    d = open(p,'rb').read()
    sig = d[:3]; ver = d[3]; ln = struct.unpack('<I', d[4:8])[0]
    body = zlib.decompress(d[8:]) if sig in (b'CFX', b'CWS') else d[8:]
    return sig, ver, body
def tags(body, pos=None):
    if pos is None:
        nb = body[0] >> 3; rb = (5 + 4*nb + 7)//8; pos = rb + 4
    out = []
    while pos < len(body):
        h = struct.unpack('<H', body[pos:pos+2])[0]; pos += 2
        code = h >> 6; L = h & 63
        if L == 63: L = struct.unpack('<I', body[pos:pos+4])[0]; pos += 4
        out.append((code, pos, L)); pos += L
        if code == 0: break
    return out
def cstr(b, i):
    j = b.index(0, i); return b[i:j].decode('latin1'), j+1
if __name__ == '__main__':
    sig, ver, body = load(sys.argv[1]); print(sig, ver, len(body))
    def dump(tl, ind=''):
        for code, p, L in tl:
            nm = TAGN.get(code, str(code)); extra = ''
            t = body[p:p+L]
            if code in (43,): extra = cstr(t,0)[0]
            if code in (56,):
                n = struct.unpack('<H', t[:2])[0]; i = 2; ex = []
                for _ in range(n):
                    cid = struct.unpack('<H', t[i:i+2])[0]; s, i = cstr(t, i+2); ex.append(f'{cid}:{s}')
                extra = ' '.join(ex)
            if code in (57,71):
                url, i = cstr(t,0); extra = url
            if code in (1001,1009):
                extra = t[:40].hex() + ' ' + repr(t)
            if code in (12,59,82): extra = f'{L} bytes'
            if code == 39:
                sid, fc = struct.unpack('<HH', t[:4]); print(f'{ind}DefineSprite id {sid} frames {fc}')
                sub = tags(body, p+4); dump([x for x in sub if x[0] not in (1,)], ind+'  '); continue
            if code in (2,22,32,83,20,36,21,35,6,37,10,48,75,1005): extra = f'id {struct.unpack("<H", t[:2])[0]} len {L}'
            if code == 37:
                pass
            print(f'{ind}{nm} {extra}'[:300])
    dump([x for x in tags(body) if x[0] != 1])

class Bits:
    def __init__(s, b, pos=0): s.b=b; s.p=pos*8
    def u(s,n):
        v=0
        for _ in range(n):
            v=(v<<1)|((s.b[s.p>>3]>>(7-(s.p&7)))&1); s.p+=1
        return v
    def sg(s,n):
        v=s.u(n); return v-(1<<n) if n and v&(1<<(n-1)) else v
    def align(s): s.p=(s.p+7)&~7
    def byte(s): return s.p>>3
def rect(b, pos):
    bs=Bits(b,pos); n=bs.u(5); r=[bs.sg(n) for _ in range(4)]; bs.align(); return r, bs.byte()
def matrix(b,pos):
    bs=Bits(b,pos); sx=sy=1.0; r0=r1=0.0
    if bs.u(1): n=bs.u(5); sx=bs.sg(n)/65536; sy=bs.sg(n)/65536
    if bs.u(1): n=bs.u(5); r0=bs.sg(n)/65536; r1=bs.sg(n)/65536
    n=bs.u(5); tx=bs.sg(n); ty=bs.sg(n); bs.align()
    return (sx,sy,r0,r1,tx,ty), bs.byte()
def po2(t):
    fl=t[0]; depth=struct.unpack('<H',t[1:3])[0]; i=3; r={'depth':depth,'flags':fl}
    if fl&2: r['char']=struct.unpack('<H',t[i:i+2])[0]; i+=2
    if fl&4: r['m'],i=matrix(t,i)
    if fl&8: r['cx']=t[i:i+12].hex(); 
    return r
