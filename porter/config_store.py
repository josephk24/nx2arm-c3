# The build configs of the device line (the device-build-configs change): one folder per config under
# files/configs/, never the tool tree. The tool tree is written by the APK update only; everything local -
# the assistant's fixes, an imported archive - lands in one of these folders, so a change for one game has no
# path into another game's build.
#
#   configs/<tid>--<label>/
#   ├── manifest.json     # title, description, source, base code version, per-file digests, base refs
#   ├── profile/<tid>/    # the game's profile tables (per-game by construction; DM_GAMES_DIR points here)
#   └── overlay/          # full copies of the shared engine files the config patches (nxnative/... paths)
#
# A build stages a copy of the engine tree, lays the config's overlay over it, and points the profile search
# at the config's profile dir. The manifest's base_refs (the tool-side digest of each overlay path at record
# time) is what the drift check compares against after an APK update.
import hashlib
import json
import os
import re
import shutil
import tempfile
import time
from pathlib import Path

SCHEMA = 'nx2a.config.v2'
SCHEMA_V1 = 'nx2a.config.v1'
MANIFEST = 'manifest.json'
PROFILE_DIR = 'profile'
OVERLAY_DIR = 'overlay'
TID = re.compile(r'^[0-9A-Fa-f]{16}$')

# Where an overlay file may land in the build tree. nxnative/ is the engine (the usual case); porter/ is
# the pipeline itself - a config that has to patch it to build carries the full file, and the build runs
# the staged porter. Everything else is refused: tools/ and toolchain/ are SYMLINKS into the real tool
# tree in the stage (a write there would escape into it), and the rest has no place in a per-game config.
OVERLAY_ROOTS = ('nxnative/', 'porter/')


def overlay_target(rel: str):
    """The stage-relative path an overlay entry lands at, or None when it may not be carried.
    rel is the path inside overlay/ (e.g. 'nxnative/dm/android/gfx.c')."""
    if rel.startswith(OVERLAY_ROOTS):
        return rel
    return None


def configs_root() -> Path | None:
    """The configs folder (NX2A_CONFIGS, the app points it at files/configs), or None off the device."""
    given = os.environ.get('NX2A_CONFIGS', '').strip()
    return Path(given) if given else None


def tool_root() -> Path | None:
    """The main code tree (NX2A_REPO): read-only for everything but the APK update."""
    given = os.environ.get('NX2A_REPO', '').strip()
    return Path(given) if given else None


def parse_name(name: str):
    """'<tid>--<label>' -> (tid, label), or None when the name is not a config folder's."""
    tid, sep, label = name.partition('--')
    return (tid.upper(), label) if sep and TID.match(tid) and label else None


def folder_name(tid: str, label: str) -> str:
    return f'{tid.upper()}--{label}'


def migrate_manifest(man: dict) -> dict:
    """A v1 manifest read as v2: base_refs' plain digest strings become tri-state entries
    (a digest -> exact; an empty string, recorded for a file the base tree did not have -> absent).
    v2 manifests pass through untouched."""
    if man.get('schema') == SCHEMA_V1:
        refs = {}
        for rel, sha in man.get('base_refs', {}).items():
            refs[rel] = {'state': 'exact', 'digest': sha} if sha else {'state': 'absent', 'digest': ''}
        man['base_refs'] = refs
        man['schema'] = SCHEMA
    return man


def read_manifest(folder: Path) -> dict:
    try:
        man = json.loads((Path(folder) / MANIFEST).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return {}
    if man.get('schema') not in (SCHEMA, SCHEMA_V1):
        return {}
    return migrate_manifest(man)


def write_manifest(folder: Path, man: dict):
    folder = Path(folder)
    pending = folder / (MANIFEST + '.part')
    pending.write_text(json.dumps(man, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    os.replace(pending, folder / MANIFEST)


def _sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open('rb') as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def content_files(folder: Path) -> dict:
    """{path inside the config: sha256} over profile/ and overlay/ - the config's content, nothing else."""
    folder = Path(folder)
    out = {}
    for part in (PROFILE_DIR, OVERLAY_DIR):
        base = folder / part
        if not base.is_dir():
            continue
        for p in sorted(base.rglob('*')):
            if p.is_file():
                out[f'{part}/{p.relative_to(base).as_posix()}'] = _sha256(p)
    return out


def digest_of(files: dict) -> str:
    """The config's fingerprint: one sha256 over the sorted (path, digest) pairs."""
    h = hashlib.sha256()
    for path in sorted(files):
        h.update(path.encode()); h.update(b'\0'); h.update(files[path].encode()); h.update(b'\0')
    return h.hexdigest()


def config_digest(folder: Path) -> str:
    """The fingerprint of what the folder holds right now (not what the manifest recorded)."""
    return digest_of(content_files(folder))


def new_config(root: Path, tid: str, *, title: str, source: str, description: str = '',
               base_version: str = '', label: str = '', name_en: str = '', name_zh: str = '') -> Path:
    """A fresh config folder <tid>--<label> (the label defaults to the current time) with its manifest."""
    if not TID.match(tid):
        raise ValueError(f'not a title ID: {tid!r}')
    label = label or time.strftime('%Y%m%d-%H%M%S')
    folder = Path(root) / folder_name(tid, label)
    n = 2
    while folder.exists():   # two configs in the same second: tell them apart
        folder = Path(root) / folder_name(tid, f'{label}-{n}')
        n += 1
    (folder / PROFILE_DIR / tid.upper()).mkdir(parents=True)
    (folder / OVERLAY_DIR).mkdir(parents=True)
    now = time.strftime('%Y-%m-%dT%H:%M:%S')
    write_manifest(folder, {'schema': SCHEMA, 'game': tid.upper(), 'title': title, 'description': description,
                            'name_en': name_en, 'name_zh': name_zh,
                            'source': source, 'base_code_version': base_version,
                            'created_at': now, 'updated_at': now, 'files': {}, 'base_refs': {}})
    return folder


def record_files(folder: Path, tool: Path = None, base_version: str = '', keep_base: bool = False) -> dict:
    """Refresh the manifest after the config's content changed: the per-file digests, the base refs of the
    overlay paths and the update time. Each base ref is tri-state: exact (the base tree's digest at record
    time - the drift check compares against it), absent (the base tree has no such file: an overlay-added
    file, never drift), unknown (no baseline to compare - an old package without orig; informational only).
    keep_base=True keeps every existing entry untouched (an ingest wrote the true orig baselines; recomputing
    them from the current tree would mask the drift the check exists to catch)."""
    folder = Path(folder)
    man = read_manifest(folder)
    if not man:
        raise ValueError(f'{folder} holds no {SCHEMA} manifest')
    files = content_files(folder)
    man['files'] = files
    old = man.get('base_refs', {})
    refs = {}
    for rel in files:
        if not rel.startswith(OVERLAY_DIR + '/'):
            continue
        inner = rel[len(OVERLAY_DIR) + 1:]
        prev = old.get(inner)
        if keep_base and prev:
            refs[inner] = prev
            continue
        target = (Path(tool) / inner) if tool else None
        if target and target.is_file():
            refs[inner] = {'state': 'exact', 'digest': _sha256(target)}
        elif tool:
            refs[inner] = {'state': 'absent', 'digest': ''}
        else:
            refs[inner] = prev or {'state': 'unknown', 'digest': ''}
    man['base_refs'] = refs
    if base_version:
        man['base_code_version'] = base_version
    man['updated_at'] = time.strftime('%Y-%m-%dT%H:%M:%S')
    write_manifest(folder, man)
    return man


def touches_porter(folder: Path) -> bool:
    """The config patches the porter itself (overlay files under porter/). Such a build runs the staged
    porter, not the APK's - the UI says so, and both build paths re-exec into the stage for it."""
    return any(rel.startswith(OVERLAY_DIR + '/porter/')
               for rel in content_files(folder))


def list_configs(root: Path, tid: str) -> list:
    """The game's configs, newest first: [{folder, name, title, description, digest, porter}]."""
    root = Path(root)
    out = []
    if not root.is_dir():
        return out
    for d in sorted(root.iterdir(), reverse=True):   # the name ends in a timestamp: reverse = newest first
        parsed = parse_name(d.name)
        if not d.is_dir() or not parsed or parsed[0] != tid.upper():
            continue
        man = read_manifest(d)
        out.append({'folder': d, 'name': d.name, 'title': man.get('title', d.name),
                    'description': man.get('description', ''), 'digest': digest_of(man.get('files', {})),
                    'porter': touches_porter(d)})
    return out


def drift(folder: Path, tool: Path) -> list:
    """The overlay paths whose tool-tree file changed since the config recorded its exact base ref (an APK
    update): the config may no longer fit the code. An exact baseline drifts when the tree's file is gone
    or its digest changed. An absent baseline (an overlay-added file - legal, the build globs sources up)
    drifts only when the tree has since gained a file at the same path: the overlay now shadows a real
    tree file. Unknown (no baseline, see unknown_bases) never drifts. Profile-only configs never drift."""
    man = read_manifest(folder)
    out = []
    for rel, ref in man.get('base_refs', {}).items():
        state = ref.get('state')
        target = Path(tool) / rel
        if state == 'exact':
            if not target.is_file() or _sha256(target) != ref.get('digest', ''):
                out.append(rel)
        elif state == 'absent' and target.is_file():
            out.append(rel)
    return out


def drift_deleted(folder: Path, tool: Path) -> list:
    """The drift subset whose tool-tree file is GONE (an exact baseline, the file deleted since the
    config recorded it): staging such a config lays the overlay file back into the tree - a zombie the
    new code deleted on purpose. The rebuild refuses these by default (phone_cli), the rest of the
    drift stays a warning."""
    man = read_manifest(folder)
    out = []
    for rel, ref in man.get('base_refs', {}).items():
        if ref.get('state') != 'exact':
            continue
        if not (Path(tool) / rel).is_file():
            out.append(rel)
    return out


def unknown_bases(folder: Path) -> list:
    """The overlay paths with no baseline to compare (old packages without orig): informational only,
    never part of the drift alerts."""
    man = read_manifest(folder)
    return [rel for rel, ref in man.get('base_refs', {}).items() if ref.get('state') == 'unknown']


def stage_for_build(folder: Path, tool: Path, staging_parent: Path) -> Path:
    """A build tree with the config applied: a copy of the code (nxnative/ with the config's overlay laid over
    it, plus porter/ so a pipeline re-exec runs from the stage) with the heavy read-only prebuilts (tools/,
    toolchain/) linked beside it. The tool tree itself is never touched. Full copies for the code, no hard
    links: the build writes into the tree, and a hard link would pass the writes through into the tool tree.
    The caller removes the staging folder when the build is done."""
    folder, tool = Path(folder), Path(tool)
    stage = Path(tempfile.mkdtemp(prefix='nx2a-build-', dir=staging_parent))
    # docs/ is not a build input (and is absent from the payload's tool tree already); dm/ios and dm/linux
    # are the other platforms' front ends, which an Android build never compiles. Matched by exact
    # position, not by name: a 'linux' folder deeper in the tree (a game's own, say) is build input.
    names_only = shutil.ignore_patterns('__pycache__', '.nx2a-imported')
    nx_root = tool / 'nxnative'

    def nx_ignore(dir, names):
        out = set(names_only(dir, names))
        rel = Path(dir).relative_to(nx_root).as_posix() if Path(dir) != nx_root else '.'
        if rel == '.':
            out |= {n for n in names if n == 'docs'}
        elif rel == 'dm':
            out |= {n for n in names if n in ('ios', 'linux')}
        return out

    shutil.copytree(nx_root, stage / 'nxnative', ignore=nx_ignore)
    if (tool / 'porter').is_dir():
        shutil.copytree(tool / 'porter', stage / 'porter', ignore=names_only)
    for name in ('tools', 'toolchain'):   # the prebuilt tools and the compiler: read-only for the build
        src = tool / name
        if not src.is_dir():
            continue
        try:
            os.symlink(src, stage / name)
        except OSError:
            shutil.copytree(src, stage / name, ignore=names_only)
    for rel in content_files(folder):
        if not rel.startswith(OVERLAY_DIR + '/'):
            continue
        inner = rel[len(OVERLAY_DIR) + 1:]
        target = overlay_target(inner)
        if target is None:
            raise ValueError(f'the overlay path may not be carried (only {" / ".join(OVERLAY_ROOTS)}): {inner}')
        src = folder / rel
        dst = stage / target
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
    return stage
