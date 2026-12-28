# Per-game changes this fork applies on top of a fresh port, so that a new Port gives back the game exactly as it
# was tuned and nothing has to be patched by hand afterwards.
#
#   porter/mods/<title ID>/
#   ├── mods.json   # the operations on the extracted RomFS (below), applied right after the extraction
#   ├── env.txt     # extra env.txt rows for the game's pack (KEY=VALUE; paths may use @PACK@ and @FILES@)
#   └── <dir>/      # files a "pak_files" operation adds to or replaces in a .pak
#
# The folder carries only our own settings and files, never a copy of the game's: a text operation changes the
# values of the game's own lines in place, a pak_files operation brings files we made. Every operation is
# idempotent (a reused extraction is already changed, and changing it again changes nothing), and an operation
# whose target is missing is reported and skipped: a mod never fails a port.
#
# Operations (mods.json is a list of them):
#   {"op": "cfg", "file": "<RomFS path>", "set": {"cvar": "value", ...}}
#       a CryEngine-style "name = value" config: an existing line is rewritten, a missing one appended
#   {"op": "pak_attr", "pak": "<RomFS path>", "entry": "<path in the pak>", "line_has": ["...", ...],
#    "set_attr": {"attr": "value", ...}}
#       in every line of the entry that holds all of line_has, the XML attributes get the given values
#   {"op": "pak_files", "pak": "<RomFS path>", "dir": "<folder beside mods.json>"}
#       every file of the folder (relative path = path in the pak) is added to the pak or replaces its entry
#   {"op": "gfx_delta", "src_pak": "<RomFS path>", "src_entry": "<path>", "pak": "<RomFS path>", "entries": [...],
#    "delta": "<file beside mods.json>"}
#       a Flash file (CFX/CWS, zlib) rebuilt from the game's own copy in src_pak and our changes (the delta: the
#       ranges kept from the original and the bytes we added), written into pak under each name of entries. The
#       delta checks the original it was made against (length + CRC) and the result: a mismatch changes nothing.
#   {"op": "gfx_move", "src_pak": "<RomFS path>", "src_entry": "<path>", "pak": "<RomFS path>", "entries": [...],
#    "depths": [...], "dx": <twips>, "dy": <twips>, "scale": <factor>, "every_run": true}
#       a Flash file from the game's own copy in src_pak with the top-level PlaceObject2 at each of depths moved by
#       dx, dy (twips, 20 per pixel), written into pak under each name of entries. Every depth must be found, or
#       nothing changes. (Crysis 3: the HUD's weapon / ammo box out of the way, our own counter stands for it.) scale resizes it in place;
#       "font": {"<text field id>": [<old height>, <new height>]} (twips) changes the letters of a text field, only from the old height;
#       every_run: done at every rebuild of the runtime too, not only at the Port (derive_paks).
#   {"op": "pak_text", "src_pak": ..., "entry": ..., "pak": ..., "sub": [["<regex>", "<text>"], ...], "count": <n>, "if_file": "<name>", "newest": true, "backup_save": "<name>"}
#       done at every rebuild: a text file of the game's src_pak, with the substitutions, written into pak - only while the file if_file lies in the
#       game's mods folder (a player's own switch, not in the repository); without it an entry written before goes back to the game's text. count: how
#       many places must match, else nothing changes. With no if_file: always. newest: from the game's latest patch that has the entry, else src_pak. backup_save: before the first time, the save is copied to the app's saves/<name>.
#   {"op": "carry", "pak": "<RomFS path>"}
#       the player's own changes to the pak survive a new Port: after every Port the pak's entries are recorded
#       (<pak>.base.json, name -> CRC); before the next extraction every entry that differs from that record is
#       saved in the build folder (c3carry/), and after the extraction the saved entries go back into the pak.
#       So a pak copied in by hand once (e.g. from the original app) stays changed for good.
#   {"op": "pak_without", "pak": "<RomFS path>", "out": "<RomFS path>", "drop": ["<path in the pak>", ...]}
#       a copy of the finished pak (after the carried entries are back) without the given entries, beside it. (Crysis 3:
#       patch4_hudorig.pak, the pak without the moved HUD file, which the in-game menu's "Original ammo" row reads
#       instead of patch4.pak: nxnative/dm/host/hle_fs.c.) Made again after every Port; nothing when an entry is missing.
#   {"op": "pak_gfx_scale", "pak": "<RomFS path>", "entry": "<path>", "depths": [...], "scale": <factor>, "out": "<RomFS path>"}
#       a copy of the finished pak with that Flash entry's clips at depths resized (Crysis 3: the in-game menu's "Game hints" row; hle_fs.c reads it)
#   {"op": "pak_variants", "pak": "<RomFS path>", "entry": "<path in the pak>", "match": ["<text>", ...],
#    "variants": [{"out": "<RomFS path>", "set": {"<attribute>": "<value>", ...}}, ...]}
#       copies of the finished pak whose entry's first line holding every match text has those attributes set (Crysis 3:
#       the silent kill's maxDist / angleRange in Player_Params.xml, c3/scripts_k<m>_<deg>.pak, which hle_fs.c reads instead
#       of c3/scripts.pak as the in-game menu's two Kill rows choose).
import io
import json
import os
import re
import shutil
import zipfile
from pathlib import Path

MODS = Path(__file__).resolve().parent / 'mods'


def _say(msg):
    print(f'game mods: {msg}', flush=True)


def folder(tid):
    d = MODS / str(tid).upper()
    return d if d.is_dir() else None


def _rewrite_pak(pak: Path, change):
    """change(name, data) -> new bytes or None for each entry; extra entries from change.extra (name -> bytes).
    The pak is written beside itself and swapped in only when something changed; the entries keep their order,
    compression and times."""
    with zipfile.ZipFile(pak) as z:
        infos = z.infolist()
        out_entries, changed = [], False
        for i in infos:
            data = _raw_read(pak, i)   # not z.read: CryEngine paks keep backslashes in the local names
            new = change(i.filename, data)
            if new is not None and new != data:
                data, changed = new, True
            out_entries.append((i, data))
    names = {i.filename for i, _ in out_entries}
    for name, data in getattr(change, 'extra', {}).items():
        if name not in names:
            zi = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0)); zi.compress_type = zipfile.ZIP_STORED
            out_entries.append((zi, data)); changed = True
    if not changed: return False
    tmp = pak.with_name(pak.name + '.mod')
    with zipfile.ZipFile(tmp, 'w') as z:
        for i, data in out_entries:
            zi = zipfile.ZipInfo(i.filename, date_time=i.date_time); zi.compress_type = i.compress_type
            z.writestr(zi, data)
    os.replace(tmp, pak)
    return True


def _raw_read(pak: Path, info):
    """An entry's bytes from its local header on: CryEngine paks write the local names with backslashes, which
    zipfile refuses to read ('File name in directory ... and header ... differ')."""
    import struct, zlib
    with open(pak, 'rb') as f:
        f.seek(info.header_offset); h = f.read(30)
        nl, el = struct.unpack('<HH', h[26:30]); f.seek(info.header_offset + 30 + nl + el)
        d = f.read(info.compress_size)
    return zlib.decompress(d, -15) if info.compress_type == zipfile.ZIP_DEFLATED else d


def _put_entries(pak: Path, data: dict):
    """Adds or replaces whole entries of a pak (name -> bytes)."""
    lower = {k.lower(): k for k in data}
    def change(name, old):
        k = lower.get(name.lower())
        return data[k] if k else None
    with zipfile.ZipFile(pak) as z: seen = {lower[n.lower()] for n in z.namelist() if n.lower() in lower}
    change.extra = {k: v for k, v in data.items() if k not in seen}
    return _rewrite_pak(pak, change)


def _gfx_delta(romfs, op, base):
    import struct, zlib
    src, pak, dfile = romfs / op['src_pak'], romfs / op['pak'], base / op['delta']
    for f in (src, pak, dfile):
        if not f.is_file(): return f'{f.name}: not found'
    raw = dfile.read_bytes(); hl = struct.unpack('<I', raw[:4])[0]
    head = json.loads(raw[4:4 + hl]); lit = zlib.decompress(raw[4 + hl:])
    with zipfile.ZipFile(src) as z:
        info = next((i for i in z.infolist() if i.filename.replace('\\', '/').lower() == op['src_entry'].lower()), None)
    if info is None: return f'[RED] {op["src_entry"]}: not in {op["src_pak"]}'
    orig = _raw_read(src, info); body = zlib.decompress(orig[8:])
    if len(body) != head['base_len'] or zlib.crc32(body) != head['base_crc']:
        return f'[RED] {op["src_entry"]}: not the version the delta was made from, left alone'
    out = bytearray()
    for kind, a, n in head['ops']: out += body[a:a + n] if kind == 'c' else lit[a:a + n]
    if len(out) != head['out_len'] or zlib.crc32(out) != head['out_crc']: return f'[RED] {op["delta"]}: the rebuilt file does not check, left alone'
    gfx = bytes.fromhex(head['header']) + struct.pack('<I', len(out) + 8) + zlib.compress(bytes(out), 9)
    changed = _put_entries(pak, {e: gfx for e in op['entries']})
    return f'{op["pak"]}: {", ".join(op["entries"])} ' + ('rebuilt' if changed else 'already there')


def _swf_move(body: bytes, depths, dx, dy, scale=1.0):
    """The SWF body (after the 8-byte header, uncompressed) with the top-level PlaceObject2 at depths moved
    and, with scale, resized about their own origin (their scale times this)."""
    import struct
    class R:
        def __init__(s, b, pos): s.b = b; s.p = pos * 8
        def u(s, n):
            v = 0
            for _ in range(n): v = (v << 1) | ((s.b[s.p >> 3] >> (7 - (s.p & 7))) & 1); s.p += 1
            return v
        def sg(s, n): v = s.u(n); return v - (1 << n) if n and v & (1 << (n - 1)) else v
    def nbits(*vals):
        n = 1
        for v in vals:
            while not (-(1 << (n - 1)) <= v < (1 << (n - 1))): n += 1
        return n
    def matrix(t, i):
        r = R(t, i); sc = ro = None
        if r.u(1): n = r.u(5); sc = (r.sg(n), r.sg(n))
        if r.u(1): n = r.u(5); ro = (r.sg(n), r.sg(n))
        n = r.u(5); tx, ty = r.sg(n) + dx, r.sg(n) + dy; end = (r.p + 7) >> 3
        if scale != 1.0: sc = tuple(round(v * scale) for v in (sc or (65536, 65536))); ro = tuple(round(v * scale) for v in ro) if ro else None
        bits = []
        def put(v, n): bits.extend((v >> (n - 1 - k)) & 1 for k in range(n))
        for pair in (sc, ro):
            put(1 if pair else 0, 1)
            if pair: n = nbits(*pair); put(n, 5); put(pair[0] & ((1 << n) - 1), n); put(pair[1] & ((1 << n) - 1), n)
        n = nbits(tx, ty); put(n, 5); put(tx & ((1 << n) - 1), n); put(ty & ((1 << n) - 1), n)
        bits += [0] * (-len(bits) % 8)
        return bytes(int(''.join(map(str, bits[k:k + 8])), 2) for k in range(0, len(bits), 8)), end
    nb = body[0] >> 3; pos = (5 + 4 * nb + 7) // 8 + 4; out = bytearray(body[:pos]); moved = set()
    while pos < len(body):
        h = struct.unpack('<H', body[pos:pos + 2])[0]; code, L = h >> 6, h & 63; long_ = L == 63; p = pos + 2
        if long_: L = struct.unpack('<I', body[p:p + 4])[0]; p += 4
        t = body[p:p + L]; pos = p + L
        if code == 26 and len(t) >= 3 and t[0] & 4 and struct.unpack('<H', t[1:3])[0] in depths:
            i = 3 + (2 if t[0] & 2 else 0); m, end = matrix(t, i); t = t[:i] + m + t[end:]; moved.add(struct.unpack('<H', t[1:3])[0])
        L2 = len(t)
        out += struct.pack('<H', (code << 6) | 63) + struct.pack('<I', L2) if (long_ or L2 >= 63) else struct.pack('<H', (code << 6) | L2)
        out += t
        if code == 0: break
    return bytes(out), moved


def _swf_font(body: bytes, fonts):
    """The SWF body with the letter height (twips) of the DefineEditText fields in fonts ({id: [old, new]}) changed. A field whose
    height is not the old one is left alone. Returns the body and the ids changed."""
    import struct
    pos = (5 + 4 * (body[0] >> 3) + 7) // 8 + 4; out = bytearray(body); done = set()
    while pos + 2 <= len(body):
        h, = struct.unpack('<H', body[pos:pos + 2]); code, L = h >> 6, h & 63; pos += 2
        if L == 63: L, = struct.unpack('<I', body[pos:pos + 4]); pos += 4
        if code == 0: break
        if code == 37:
            cid, = struct.unpack('<H', body[pos:pos + 2]); want = fonts.get(str(cid))
            at = pos + 2 + (5 + 4 * (body[pos + 2] >> 3) + 7) // 8; f0, f1 = body[at], body[at + 1]
            if want and f0 & 1 and not f1 & 0x80:   # HasFont, no font class: flags (2), font id (2), height (2)
                if struct.unpack('<H', body[at + 4:at + 6])[0] == want[0]: out[at + 4:at + 6] = struct.pack('<H', want[1]); done.add(str(cid))
        pos += L
    return bytes(out), done


def _gfx_move(romfs, op):
    import struct, zlib
    src, pak = romfs / op['src_pak'], romfs / op['pak']
    for f in (src, pak):
        if not f.is_file(): return f'{f.name}: not found'
    with zipfile.ZipFile(src) as z:
        info = next((i for i in z.infolist() if i.filename.replace('\\', '/').lower() == op['src_entry'].lower()), None)
    if info is None: return f'[RED] {op["src_entry"]}: not in {op["src_pak"]}'
    orig = _raw_read(src, info)
    if orig[:3] not in (b'CFX', b'CWS'): return f'[RED] {op["src_entry"]}: not a compressed Flash file, left alone'
    body, moved = _swf_move(zlib.decompress(orig[8:]), set(op['depths']), int(op.get('dx', 0)), int(op.get('dy', 0)), float(op.get('scale', 1)))
    if moved != set(op['depths']): return f'[RED] {op["src_entry"]}: depths {sorted(set(op["depths"]) - moved)} not found, left alone'
    if op.get('font'):
        body, done = _swf_font(body, op['font'])
        if done != set(op['font']): return f'[RED] {op["src_entry"]}: text fields {sorted(set(op["font"]) - done)} not as expected, left alone'
    gfx = orig[:4] + struct.pack('<I', len(body) + 8) + zlib.compress(body, 9)
    changed = _put_entries(pak, {e: gfx for e in op['entries']})
    return f'{op["pak"]}: {", ".join(op["entries"])} ' + ('moved' if changed else 'already there')


def _pak_text(tid, romfs: Path, op, base):
    import re, shutil
    src, pak = romfs / op['src_pak'], romfs / op['pak']
    for f in (src, pak):
        if not f.is_file(): return f'{f.name}: not found'
    on = 'if_file' not in op or (base / op['if_file']).is_file(); want = op['entry'].lower()
    def find(p):
        with zipfile.ZipFile(p) as z: return next((i for i in z.infolist() if i.filename.replace('\\', '/').lower() == want), None)
    if not on and not find(pak): return None   # off, and never written: nothing to do or say
    if op.get('newest'):   # one of the game's own patches may hold a later copy (patch4*.pak: ours and what is made from it)
        src = next((f for f in sorted(pak.parent.glob('patch*.pak'), reverse=True) if not f.name.lower().startswith(pak.stem.lower()) and find(f)), src)
    info = find(src)
    if info is None: return f'[RED] {op["entry"]}: not in {op["src_pak"]}'
    text = _raw_read(src, info).decode('utf-8')
    if on:
        n = 0
        for a, b in op['sub']: text, k = re.subn(a, b, text); n += k
        if n != op['count']: return f'[RED] {op["entry"]}: {n} places in place of {op["count"]}, left alone'
        if op.get('backup_save'):   # RomFS is <files>/work/<build>/extract/<version>/RomFS
            files = romfs.parents[4]; s, d = files / 'save' / str(tid).upper(), files / 'saves' / op['backup_save']
            if s.is_dir() and not d.exists():
                try: shutil.copytree(s, d); _say(f'the save copied to saves/{d.name}')
                except Exception as e: return f'[RED] the save could not be copied ({e}): {op["entry"]} left alone'
    changed = _put_entries(pak, {op['entry']: text.encode('utf-8')})
    return f'{op["pak"]}: {op["entry"]} ' + (('changed' if on else 'back to the game\'s') if changed else 'already there')


def _cfg(romfs, op):
    p = romfs / op['file']
    if not p.is_file(): return f'{op["file"]}: not found'
    text = p.read_bytes().decode('utf-8', errors='replace'); lines = text.splitlines(); done = set()
    for n, line in enumerate(lines):
        m = re.match(r'\s*([A-Za-z0-9_]+)\s*=', line)
        if m and m.group(1) in op['set']:
            lines[n] = f'{m.group(1)} = {op["set"][m.group(1)]}'; done.add(m.group(1))
    missing = [k for k in op['set'] if k not in done]
    if missing: lines += ['', '; ---- nx2arm-c3 ----'] + [f'{k} = {op["set"][k]}' for k in missing]
    nl = '\r\n' if '\r\n' in text else '\n'   # the game's own line ends
    new = nl.join(lines) + nl
    if new != text: p.write_bytes(new.encode('utf-8'))
    return f'{op["file"]}: {len(op["set"])} values'


def _pak_attr(romfs, op):
    pak = romfs / op['pak']
    if not pak.is_file(): return f'{op["pak"]}: not found'
    hits = [0]

    def change(name, data):
        if name != op['entry']: return None
        text = data.decode('utf-8', errors='surrogateescape'); out = []
        for line in text.split('\n'):
            if all(h in line for h in op['line_has']):
                hits[0] += 1
                for a, v in op['set_attr'].items(): line = re.sub(rf'\b{re.escape(a)}="[^"]*"', f'{a}="{v}"', line)
            out.append(line)
        return '\n'.join(out).encode('utf-8', errors='surrogateescape')
    changed = _rewrite_pak(pak, change)
    return f'{op["pak"]}:{op["entry"]}: {hits[0]} lines' + (' changed' if changed else ' already set') if hits[0] else f'[RED] {op["pak"]}:{op["entry"]}: no matching line'


def set_silent_kill(tid, romfs: Path, dist: str, angle: str):
    """The silent kill's distance (metres) and angle (degrees) of the game's mods.json 'pak_attr' operation,
    written again with the player's choice into the extracted RomFS. Returns the report line; never raises."""
    d = folder(tid)
    if not d or not (d / 'mods.json').is_file(): return '[RED] silent kill: no mods.json'
    try:
        ops = [o for o in json.loads((d / 'mods.json').read_text(encoding='utf-8')) if o.get('op') == 'pak_attr' and 'maxDist' in o.get('set_attr', {})]
        if not ops: return '[RED] silent kill: no matching operation in mods.json'
        op = dict(ops[0]); op['set_attr'] = {'maxDist': str(dist), 'angleRange': str(angle)}
        return _pak_attr(Path(romfs), op)
    except Exception as e: return f'[RED] silent kill: {e}'


def _pak_files(romfs, op, base):
    pak, src = romfs / op['pak'], base / op['dir']
    if not src.is_dir(): return f'{op["dir"]}: no files yet, skipped'
    if not pak.is_file(): return f'{op["pak"]}: not found'
    files = {f.relative_to(src).as_posix(): f.read_bytes() for f in sorted(src.rglob('*')) if f.is_file()}
    lower = {k.lower(): k for k in files}

    def change(name, data):
        k = lower.get(name.lower())
        return files[k] if k else None
    seen = set()
    with zipfile.ZipFile(pak) as z: seen = {lower[n.lower()] for n in z.namelist() if n.lower() in lower}
    change.extra = {k: v for k, v in files.items() if k not in seen}
    changed = _rewrite_pak(pak, change)
    return f'{op["pak"]}: {len(files)} files' + (' written' if changed else ' already there')


def apply_romfs(tid, romfs: Path):
    """The RomFS operations of the game's mods.json, after the extraction. Never raises."""
    d = folder(tid)
    if not d or not (d / 'mods.json').is_file(): return
    try: ops = json.loads((d / 'mods.json').read_text(encoding='utf-8'))
    except Exception as e: _say(f'[RED] mods.json: {e}'); return
    for op in ops:
        try:
            kind = op.get('op')
            if kind == 'cfg': r = _cfg(romfs, op)
            elif kind == 'pak_attr': r = _pak_attr(romfs, op)
            elif kind == 'pak_files': r = _pak_files(romfs, op, d)
            elif kind == 'gfx_delta': r = _gfx_delta(romfs, op, d)
            elif kind == 'gfx_move': r = _gfx_move(romfs, op)
            elif kind in ('carry', 'pack_replace', 'pack_copy', 'pak_without', 'pak_variants', 'pak_text'): continue
            else: r = f'[RED] unknown operation {kind!r}'
        except Exception as e: r = f'[RED] {op.get("op")}: {e}'
        _say(r)


def env_rows(tid, pack: Path, files: Path | None = None):
    """The extra env.txt rows of the game's pack, placeholders filled."""
    d = folder(tid)
    if not d or not (d / 'env.txt').is_file(): return []
    files = files or pack.parent.parent
    rows = []
    for line in (d / 'env.txt').read_text(encoding='utf-8').splitlines():
        line = line.strip()
        if not line or line.startswith('#') or '=' not in line: continue
        rows.append(line.replace('@PACK@', str(pack)).replace('@FILES@', str(files)))
    return rows


def _carry_ops(tid):
    d = folder(tid)
    if not d or not (d / 'mods.json').is_file(): return []
    try: return [op for op in json.loads((d / 'mods.json').read_text(encoding='utf-8')) if op.get('op') == 'carry']
    except Exception: return []


def carry_save(tid, work: Path):
    """Before the extraction: the entries of each carried pak that differ from its record go to work/c3carry/. Never raises."""
    for op in _carry_ops(tid):
        for romfs in sorted(work.glob('extract/*/RomFS')):
            pak = romfs / op['pak']; base = pak.with_name(pak.name + '.base.json')
            if not (pak.is_file() and base.is_file()): continue
            try:
                rec = json.loads(base.read_text(encoding='utf-8')); out = work / 'c3carry' / op['pak']; n = 0
                with zipfile.ZipFile(pak) as z:
                    for i in z.infolist():
                        if rec.get(i.filename) != i.CRC:
                            f = out / i.filename; f.parent.mkdir(parents=True, exist_ok=True); f.write_bytes(_raw_read(pak, i)); n += 1
                _say(f'{op["pak"]}: {n} changed entries kept for the new extraction' if n else f'{op["pak"]}: no changes of yours to keep')
            except Exception as e: _say(f'[RED] carry {op["pak"]}: {e}')


def carry_restore(tid, work: Path, romfs: Path):
    """After the extraction and the mods: record each carried pak, then put the kept entries back. Never raises."""
    for op in _carry_ops(tid):
        pak = romfs / op['pak']
        if not pak.is_file(): continue
        try:
            with zipfile.ZipFile(pak) as z: rec = {i.filename: i.CRC for i in z.infolist()}
            pak.with_name(pak.name + '.base.json').write_text(json.dumps(rec), encoding='utf-8')
            r = _pak_files(romfs, {'pak': op['pak'], 'dir': op['pak']}, work / 'c3carry')
            if (work / 'c3carry' / op['pak']).is_dir(): _say(f'kept changes: {r}')
        except Exception as e: _say(f'[RED] carry {op["pak"]}: {e}')


def derive_paks(tid, romfs: Path):
    """After carry_restore: the pak_without copies, from the finished paks. Never raises.

    First the prompt icons (gfx_delta) and the moves marked "every_run" (the hint's size): this runs at every rebuild of the
    runtime too, so an app update or a patch that brings new ones needs no new Port. Nothing is written when they are there."""
    d = folder(tid)
    if not d or not (d / 'mods.json').is_file(): return
    try: deltas = [op for op in json.loads((d / 'mods.json').read_text(encoding='utf-8')) if op.get('op') == 'gfx_delta' or (op.get('op') == 'gfx_move' and op.get('every_run'))]
    except Exception: return
    for op in deltas:
        try: _say(_gfx_delta(romfs, op, d) if op['op'] == 'gfx_delta' else _gfx_move(romfs, op))
        except Exception as e: _say(f'[RED] {op["op"]}: {e}')
    try:
        for op in json.loads((d / 'mods.json').read_text(encoding='utf-8')):
            if op.get('op') == 'pak_text' and (m := _pak_text(tid, romfs, op, d)): _say(m)
    except Exception as e: _say(f'[RED] pak_text: {e}')
    try: ops = [op for op in json.loads((d / 'mods.json').read_text(encoding='utf-8')) if op.get('op') in ('pak_without', 'pak_variants', 'pak_gfx_scale')]
    except Exception: return
    for op in ops:
        if op.get('op') == 'pak_gfx_scale':
            try:
                if m := _pak_gfx_scale(romfs, op): _say(m)
            except Exception as e: _say(f'[RED] pak_gfx_scale {op.get("out")}: {e}')
            continue
        if op.get('op') == 'pak_variants':
            try: _pak_variants(romfs, op)
            except Exception as e: _say(f'[RED] pak_variants {op.get("pak")}: {e}')
            continue
        try:
            src, out = romfs / op['pak'], romfs / op['out']; drop = {x.replace('\\', '/').lower() for x in op['drop']}
            if not src.is_file(): _say(f'{op["pak"]}: not found, no {op["out"]}'); continue
            if out.is_file() and out.stat().st_mtime >= src.stat().st_mtime: continue   # made from this pak already
            with zipfile.ZipFile(src) as z: infos = z.infolist()
            keep = [i for i in infos if i.filename.replace('\\', '/').lower() not in drop]
            if len(keep) == len(infos): _say(f'[RED] {op["out"]}: {", ".join(op["drop"])} not in {op["pak"]}, not made'); continue
            tmp = out.with_name(out.name + '.mod')
            with zipfile.ZipFile(tmp, 'w') as z:
                for i in keep:
                    zi = zipfile.ZipInfo(i.filename, date_time=i.date_time); zi.compress_type = i.compress_type
                    z.writestr(zi, _raw_read(src, i))
            os.replace(tmp, out)
            _say(f'{op["out"]}: {op["pak"]} without {", ".join(op["drop"])} ({len(keep)} entries)')
        except Exception as e: _say(f'[RED] pak_without {op.get("out")}: {e}')


def _pak_gfx_scale(romfs: Path, op):
    """A copy of the finished pak with one Flash entry's clips resized (Crysis 3: the written hints, too small to see)."""
    import struct, zlib
    src, out = romfs / op['pak'], romfs / op['out']; want = op['entry'].lower()
    if not src.is_file(): return f'{op["pak"]}: not found, no {op["out"]}'
    if out.is_file() and out.stat().st_mtime >= src.stat().st_mtime: return None   # made from this pak already
    with zipfile.ZipFile(src) as z: infos = z.infolist()
    ent = next((i for i in infos if i.filename.replace('\\', '/').lower() == want), None)
    if ent is None: return f'[RED] {op["out"]}: {op["entry"]} not in {op["pak"]}, not made'
    gfx = _raw_read(src, ent); body, moved = _swf_move(zlib.decompress(gfx[8:]), set(op['depths']), 0, 0, float(op['scale']))
    if gfx[:3] not in (b'CFX', b'CWS') or moved != set(op['depths']): return f'[RED] {op["entry"]}: not as expected, {op["out"]} not made'
    data = gfx[:4] + struct.pack('<I', len(body) + 8) + zlib.compress(body, 9); tmp = out.with_name(out.name + '.mod')
    with zipfile.ZipFile(tmp, 'w') as z:
        for i in infos:
            zi = zipfile.ZipInfo(i.filename, date_time=i.date_time); zi.compress_type = i.compress_type
            z.writestr(zi, data if i is ent else _raw_read(src, i))
    os.replace(tmp, out)
    return f'{op["out"]}: {op["pak"]} with {op["entry"]} at {op["scale"]}'


def _pak_variants(romfs: Path, op):
    import re
    src = romfs / op['pak']
    if not src.is_file(): _say(f'{op["pak"]}: not found, no variants'); return
    with zipfile.ZipFile(src) as z: infos = z.infolist()
    want = op['entry'].replace('\\', '/').lower()
    ent = next((i for i in infos if i.filename.replace('\\', '/').lower() == want), None)
    if not ent: _say(f'[RED] {op["pak"]}: no {op["entry"]}, no variants'); return
    text = _raw_read(src, ent).decode('latin-1'); lines = text.split('\n')
    k = next((n for n, l in enumerate(lines) if all(m in l for m in op['match'])), -1)
    if k < 0: _say(f'[RED] {op["entry"]}: the line is not there, no variants'); return
    raw = {i.filename: None for i in infos}; made = 0
    for v in op['variants']:
        if (romfs / v['out']).is_file() and (romfs / v['out']).stat().st_mtime >= src.stat().st_mtime: continue   # made from this pak already
        made += 1
        line = lines[k]
        for a, val in v['set'].items(): line = re.sub(r'\b' + re.escape(a) + r'="[^"]*"', f'{a}="{val}"', line)
        data = '\n'.join(lines[:k] + [line] + lines[k + 1:]).encode('latin-1')
        out = romfs / v['out']; tmp = out.with_name(out.name + '.mod')
        with zipfile.ZipFile(tmp, 'w') as z:
            for i in infos:
                zi = zipfile.ZipInfo(i.filename, date_time=i.date_time); zi.compress_type = i.compress_type
                z.writestr(zi, data if i is ent else (raw[i.filename] if raw[i.filename] is not None else _raw_read(src, i)))
        os.replace(tmp, out)
    if made: _say(f'{op["pak"]}: {made} variants of {op["entry"]} ({", ".join(v["out"].rsplit("/", 1)[-1] for v in op["variants"])})')


def pack_settings(tid, pack: Path):
    """The game's gamepad (settings.txt beside mods.json) into a pack whose gamepad was never arranged by the
    player (no ui= rows): a fresh Port starts with our layout, a player's own layout is never replaced."""
    d = folder(tid)
    if not d or not (d / 'settings.txt').is_file(): return
    try:
        cur = pack / 'settings.txt'
        if cur.is_file() and any(l.startswith('ui=') for l in cur.read_text(encoding='utf-8', errors='replace').splitlines()): return
        shutil.copyfile(d / 'settings.txt', cur); _say('settings.txt: our gamepad layout')
    except Exception as e: _say(f'[RED] settings.txt: {e}')


def pack_theme(tid, pack: Path, theme: Path):
    """The gamepad's pictures of this version into a pack ported by an older one (its overlay/ is written at the Port only).
    For our games alone; the player's layout and settings are in settings.txt, which this does not touch."""
    there = pack / 'overlay'
    if not folder(tid) or not (there / 'theme.tsv').is_file() or not (theme / 'theme.tsv').is_file(): return None
    new = [f for f in sorted(theme.iterdir()) if f.suffix in ('.tsv', '.png')
           and not ((there / f.name).is_file() and (there / f.name).read_bytes() == f.read_bytes())]
    for f in sorted(new, key=lambda f: f.suffix == '.tsv'):   # the table last: it names places in the pictures
        tmp = there / (f.name + '.new'); shutil.copyfile(f, tmp); os.replace(tmp, there / f.name)
    return f'gamepad pictures updated: {", ".join(f.name for f in new)}' if new else None


def pack_env(tid, pack: Path):
    """Our env.txt rows into the pack's env.txt (a row of ours replaces the pack's row of the same name). They go in
    after datapack.build, which checks its rows against nxnative/dm/settings.tsv, a list that does not name the
    game's own switches."""
    rows = env_rows(tid, pack)
    if not rows: return
    try:
        env = pack / 'env.txt'; keys = {r.split('=', 1)[0] for r in rows}
        old = env.read_text(encoding='utf-8').splitlines() if env.is_file() else []
        keep = [l for l in old if l.split('=', 1)[0].strip() not in keys]
        env.write_text('\n'.join(keep + rows) + '\n', encoding='utf-8')
        _say(f'env.txt: {len(rows)} rows of ours')
    except Exception as e: _say(f'[RED] env.txt: {e}')


def profile(tid):
    """Our game.tsv for a game with no profile in dm/games (the provisional profile the Port would otherwise guess), or None."""
    d = folder(tid)
    return d / 'game.tsv' if d and (d / 'game.tsv').is_file() else None


def pack_apply(tid, pack: Path):
    """The pack operations of mods.json, after the pack is built:
    {"op": "pack_replace", "file": "<path in the pack>", "from": "<hex>", "to": "<hex>"} replaces every occurrence
    (same length; e.g. the 16:9 float in the rewritten main). Never raises."""
    d = folder(tid)
    if not d or not (d / 'mods.json').is_file(): return
    try: ops = [o for o in json.loads((d / 'mods.json').read_text(encoding='utf-8')) if o.get('op') in ('pack_replace', 'pack_copy')]
    except Exception as e: _say(f'[RED] mods.json: {e}'); return
    for op in ops:
        try:
            if op['op'] == 'pack_copy':   # {"op": "pack_copy", "src": "<file beside mods.json>", "dst": "<path in the pack>"}
                shutil.copyfile(d / op['src'], pack / op['dst']); _say(f'{op["dst"]}: copied into the pack'); continue
            f = pack / op['file']; a, b = bytes.fromhex(op['from']), bytes.fromhex(op['to'])
            if not f.is_file(): _say(f'{op["file"]}: not in the pack'); continue
            if len(a) != len(b): _say(f'[RED] {op["file"]}: from and to differ in length'); continue
            data = f.read_bytes(); n = data.count(a)
            if n:
                tmp = f.with_name(f.name + '.mod'); tmp.write_bytes(data.replace(a, b)); os.replace(tmp, f)   # a new file: the pack's copy may be a link to the build folder's
            _say(f'{op["file"]}: {n} replaced' if n else f'{op["file"]}: already done ({data.count(b)} found)')
        except Exception as e: _say(f'[RED] {op.get("file")}: {e}')


def seed_captures(tid, work: Path, pack: Path | None = None):
    """The shaders the game compiled at run time into the build folder's captured_shaders (shader_split.py reads it) before the shader
    stage: those the APK carries (captured_shaders/ beside mods.json) and those the runtime saved in the game's pack
    on this phone since the last Port (a phone port has no adb pull). So a re-Port takes them in by itself."""
    d = folder(tid)
    srcs = [p for p in ((d / 'captured_shaders') if d else None, (pack / 'captured_shaders') if pack else None) if p and p.is_dir()]
    if not srcs: return
    try:
        dst = work / 'captured_shaders'; dst.mkdir(parents=True, exist_ok=True); n = 0
        for src in srcs:
            for f in src.glob('*.bin'):
                t = dst / f.name
                if not t.is_file(): shutil.copyfile(f, t); n += 1
        _say(f'captured shaders: {n} new ({len(list(dst.glob("*.bin")))} in the build folder)')
    except Exception as e: _say(f'[RED] captured shaders: {e}')
