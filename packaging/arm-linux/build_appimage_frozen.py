#!/usr/bin/env python3
"""The ARM64 Linux package, frozen: PyInstaller onedir + the pinned type2 runtime.

This is the chain the migration described in README.md moves the package onto: one
frozen program (packaging/arm-linux/nx2arm.py, its spec beside it) instead of a
repository tree run by the system's python3. It must run **on ARM64 Linux** -- there is
no cross build; the PyInstaller bootloader and the wheels are this machine's.

    python packaging/arm-linux/build_appimage_frozen.py --with-profiles \
        --payload dist/nx2arm --python .venv/bin/python

The package carries, beside the frozen program:

  nxnative/     the engine, from this checkout (Thin: the profile tools only, the game
                profiles are imported from the release's profiles pack)
  phone_tools/  the payload's small tools, from this checkout
  toolchain/    the phone payload's clang + glibc prefix  --payload
  dotnet/       the .NET runtime                            --payload
  cs-tools/     the prebuilt C# tools (nx_extract, ...)     --payload

The three payload pieces are not built by this repository: they are the same binaries
the phone app ships, so they are taken from a package that already has them -- either an
already-staged AppDir or a finished .AppImage, which is extracted for the purpose.

The artifact is the pinned type2 runtime with a zstd SquashFS behind it: the runtime
cannot read xz, and zstd keeps the profiles (601M of engine data) to a quarter of the
size gzip gives.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import select
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(HERE))
import fetch   # noqa: E402  the pinned runtime (and its SHA-256)

# The repository is the package's usr/ in the old chain; the frozen chain carries only
# what the program reads at run time, so the parts that are other platforms' go.
ENGINE_SKIP = ('dm/ios', 'dm/android/apk', 'dm/android/out')   # upstream's Apple line and build outputs
PAYLOAD_PIECES = ('toolchain', 'dotnet', 'cs-tools')           # the phone payload's binaries
EXCLUDE = shutil.ignore_patterns('__pycache__', '*.pyc', '*.pyo')
PINNED_PYTHON = '3.14'   # the line's Python (the README's ABI note): the package freezes this interpreter

APPRUN = """#!/bin/sh
# The package's own entry: the frozen program beside this script is both the launcher and
# the Python the pipeline runs its parts with (a package has no system python to spare).
HERE="$(dirname "$(readlink -f "$0")")"
exec "$HERE/nx2arm" "$@"
"""


def note(message: str) -> None:
    print(f'>> {message}', flush=True)


def describe() -> str:
    """The version this build is: the nearest tag plus commits since it, or the version file."""
    try:
        return subprocess.run(['git', '-C', str(ROOT), 'describe', '--tags', '--long', '--dirty', '--always'],
                              capture_output=True, text=True, check=True).stdout.strip()
    except (subprocess.CalledProcessError, OSError):
        sys.path.insert(0, str(ROOT))
        from porter import __version__ as version
        return version


def freeze(python: Path, work: Path) -> Path:
    """PyInstaller, from the committed spec: one folder, one executable."""
    probe = subprocess.run([str(python), '-c', 'import PyInstaller; print(PyInstaller.__version__)'],
                           capture_output=True, text=True)
    if probe.returncode:
        sys.exit(f'{python} has no PyInstaller: install it there (pip install pyinstaller), '
                 f'or pass --python with the interpreter that has it')
    note(f'pyinstaller {probe.stdout.strip()} ({python})')
    dist, build = work / 'dist', work / 'build'
    subprocess.run([str(python), '-m', 'PyInstaller', '--noconfirm', '--clean',
                    '--distpath', str(dist), '--workpath', str(build),
                    str(HERE / 'nx2arm.spec')], check=True)
    frozen = dist / 'nx2arm'
    if not (frozen / 'nx2arm').is_file():
        sys.exit(f'pyinstaller produced no executable in {frozen}')
    return frozen


def stage_engine(appdir: Path, with_profiles: bool) -> None:
    """The engine tree and the pipeline source, as this checkout has them. Thin: the
    profile *tools* only.

    porter/ is on disk although the frozen program already bundles it: the launcher looks
    for `porter/phone_cli.py` beside itself to decide whether this package can port at all
    (launcher/runner.py porter_root), and says "not found" without it."""
    note(f'checkout: nxnative, porter, phone_tools ({"with" if with_profiles else "without"} the profiles)')
    shutil.copytree(ROOT / 'porter', appdir / 'porter', symlinks=True, ignore=EXCLUDE)
    shutil.copytree(ROOT / 'nxnative', appdir / 'nxnative', symlinks=True, ignore=EXCLUDE)
    for rel in ENGINE_SKIP:
        shutil.rmtree(appdir / 'nxnative' / rel, ignore_errors=True)
    if not with_profiles:
        games = appdir / 'nxnative' / 'dm' / 'games'
        for entry in games.iterdir():      # keep *.py (game.py and friends), drop the profiles' folders
            if entry.is_dir():
                shutil.rmtree(entry, ignore_errors=True)
    shutil.copytree(ROOT / 'phone_tools', appdir / 'phone_tools', symlinks=True, ignore=EXCLUDE)


def payload_source(path: Path, work: Path) -> Path:
    """Where the three payload pieces come from: an AppDir, or a finished AppImage."""
    if path.is_dir():
        return path
    note(f'extracting the payload from {path.name}')
    extract = work / 'payload'
    extract.mkdir()
    subprocess.run([str(path), '--appimage-extract'], cwd=extract, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return extract / 'squashfs-root'


def stage_payload(appdir: Path, source: Path) -> None:
    for piece in PAYLOAD_PIECES:
        if not (source / piece).is_dir():
            sys.exit(f'{source} has no {piece}/: point --payload at a package that carries it')
        note(f'{piece} from {source}')
        shutil.copytree(source / piece, appdir / piece, symlinks=True, ignore=EXCLUDE)


def stage_entry(appdir: Path, version: str) -> None:
    """What makes the folder an AppDir: the entry, the version, the menu entry, the icon."""
    apprun = appdir / 'AppRun'
    apprun.write_text(APPRUN)
    apprun.chmod(0o755)
    (appdir / 'VERSION').write_text(version + '\n')
    shutil.copy2(HERE / 'nx2Arm.desktop', appdir / 'nx2Arm.desktop')
    icon = ROOT / 'packaging/arm-linux' / 'icon.png'
    if icon.is_file():
        shutil.copy2(icon, appdir / 'nx2Arm.png')
        link = appdir / '.DirIcon'
        if not link.exists():
            link.symlink_to('nx2Arm.png')


def squash(appdir: Path, out: Path, runtime: Path, work: Path) -> None:
    """The AppImage: the SquashFS image with the pinned runtime in front of it."""
    if not shutil.which('mksquashfs'):
        sys.exit('mksquashfs not found (Debian: apt install squashfs-tools)')
    image = work / 'squashfs.img'
    note('squashfs (zstd)')
    subprocess.run(['mksquashfs', str(appdir), str(image), '-comp', 'zstd', '-root-owned',
                    '-noappend', '-no-xattrs', '-quiet'], check=True)
    part = out.with_suffix(out.suffix + '.part')
    with part.open('wb') as target:
        target.write(runtime.read_bytes())
        with image.open('rb') as body:
            shutil.copyfileobj(body, target)
    with part.open('r+b') as handle:      # the runtime's own type-2 marker
        handle.seek(8)
        handle.write(b'AI\x02')
    part.chmod(0o755)
    part.replace(out)


def verify(out: Path, runtime: Path, with_profiles: bool) -> None:
    """The package must mount itself, and carry what it claims."""
    with out.open('rb') as handle:
        if handle.read(4) != b'\x7fELF':
            sys.exit(f'{out} is not an ELF')
        handle.seek(8)
        if handle.read(3) != b'AI\x02':
            sys.exit(f'{out} has no type-2 marker at offset 8')
        handle.seek(runtime.stat().st_size)
        if handle.read(4) != b'hsqs':
            sys.exit(f'{out} has no squashfs image behind the runtime')
    note('self-mount')
    process = subprocess.Popen([str(out), '--appimage-mount'], stdout=subprocess.PIPE,
                               stderr=subprocess.DEVNULL, text=True)
    try:
        mount = ''
        deadline = time.time() + 60
        while time.time() < deadline:
            ready, _, _ = select.select([process.stdout], [], [], 0.25)
            if ready:
                mount = process.stdout.readline().strip()
                if mount and Path(mount).is_dir():
                    break
            elif process.poll() is not None:
                break
        if not (mount and Path(mount).is_dir()):
            sys.exit('the package did not mount itself (a runtime/FUSE problem)')
        root = Path(mount)
        games = root / 'nxnative' / 'dm' / 'games'
        profiles = sum(1 for p in games.iterdir() if p.is_dir()) if games.is_dir() else 0
        toolchain = sorted(p.name for p in (root / 'toolchain').iterdir()) if (root / 'toolchain').is_dir() else []
        print(f'   mounted at {mount}')
        print(f'   profiles: {profiles}   toolchain: {",".join(toolchain) or "(none)"}')
        for piece in ('nx2arm', '_internal', 'nxnative', 'phone_tools'):
            if not (root / piece).exists():
                sys.exit(f'   {piece} is missing from the package')
        if with_profiles and profiles == 0:
            sys.exit('   this is the with-profiles package but it carries no profiles')
        if not with_profiles and profiles:
            sys.exit(f'   this is the thin package but it carries {profiles} profiles')
    finally:
        process.terminate()
        process.wait(timeout=30)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open('rb') as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b''):
            digest.update(chunk)
    return digest.hexdigest()


def manifest(out: Path, runtime: Path, version: str, with_profiles: bool, payload: Path, python: str) -> Path:
    status = subprocess.run(['git', '-C', str(ROOT), 'status', '--porcelain'],
                            capture_output=True, text=True).stdout
    record = {
        'appimage': out.name,
        'size': out.stat().st_size,
        'sha256': sha256(out),
        'version': version,
        'python': python,
        'variant': 'with-profiles' if with_profiles else 'thin (the profiles are imported separately)',
        'runtime': {'path': str(runtime), 'bytes': runtime.stat().st_size, 'sha256': sha256(runtime)},
        'squashfs': 'zstd',
        'payload': str(payload),
        'git': {'head': subprocess.run(['git', '-C', str(ROOT), 'rev-parse', 'HEAD'],
                                       capture_output=True, text=True).stdout.strip(),
                'status': status.strip()},
    }
    path = out.with_suffix('.manifest.json')
    path.write_text(json.dumps(record, indent=2, ensure_ascii=False) + '\n')
    return path


def main() -> int:
    parser = argparse.ArgumentParser(description='build the frozen ARM64 Linux package')
    parser.add_argument('--with-profiles', action='store_true',
                        help='carry nxnative/dm/games (the full package) instead of the thin one')
    parser.add_argument('--payload', type=Path, required=True,
                        help='an AppDir or an AppImage that already has toolchain/, dotnet/ and cs-tools/')
    parser.add_argument('--python', type=Path, default=Path(sys.executable),
                        help='the python PyInstaller runs with (default: this one)')
    parser.add_argument('--out', type=Path, default=ROOT / 'dist', help='where the AppImage is written')
    parser.add_argument('--label', default='', help='append -<label> to the file name (a candidate build)')
    a = parser.parse_args()

    if os.uname().machine != 'aarch64':
        sys.exit('this build is aarch64 only: it must run on the ARM64 Linux machine the package targets')
    # The package freezes the --python interpreter, so its version is the package's Python: a
    # mismatch is a build error here, not a behavior difference on the player's machine.
    pyver = subprocess.run([str(a.python), '-c', 'import sys; print("%d.%d" % sys.version_info[:2])'],
                           capture_output=True, text=True).stdout.strip()
    if pyver != PINNED_PYTHON:
        sys.exit(f'the AppImage freezes the --python interpreter, and this line pins Python {PINNED_PYTHON}: '
                 f'{a.python} is {pyver or "not runnable"}')
    payload = a.payload.resolve()
    if not payload.exists():
        sys.exit(f'{payload} does not exist')
    runtime = fetch.runtime()

    version = describe()
    name = f'nx2arm-{version}-linux-arm64' + ('-with-profiles' if a.with_profiles else '')
    if a.label:
        name += f'-{a.label}'
    out = a.out.resolve() / f'{name}.AppImage'
    a.out.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix='nx2a-appimage-') as tmp:
        work = Path(tmp)
        # Not resolve(): a venv's bin/python is a symlink to the base interpreter, and
        # following it leaves the venv's site-packages behind (PyInstaller included).
        appdir = freeze(Path(os.path.abspath(a.python.expanduser())), work)
        note(f'staged program: {appdir}')
        stage_engine(appdir, a.with_profiles)
        stage_payload(appdir, payload_source(payload, work))
        stage_entry(appdir, version)
        squash(appdir, out, runtime, work)

    note(f'built {out} ({out.stat().st_size / 1e6:.0f}M)')
    verify(out, runtime, a.with_profiles)
    recorded = manifest(out, runtime, version, a.with_profiles, payload, pyver)
    note(f'manifest {recorded}')
    print(json.dumps({'appimage': str(out), 'size': out.stat().st_size}, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
