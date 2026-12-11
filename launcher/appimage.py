"""Running inside an AppImage.

The package is mounted read-only, and the pipeline writes beside its sources (the host
build, the .NET tools), so the engine tree is copied to the player's own folder once per
package and the pipeline is pointed at that copy.  The game profiles are not copied: they
are read only, so the copy links to them where the package has them.
"""
from __future__ import annotations

import os
import shutil
from pathlib import Path

ENV_ENGINE = 'NX2A_NXNATIVE'      # the engine tree the pipeline may write in
PROFILES = 'dm/games'              # the profiles, inside the engine tree


def inside_appimage() -> bool:
    """Whether this launcher runs from an AppImage (a read-only mount)."""
    return bool(os.environ.get('APPIMAGE'))


ENV_GAMESCOPE = 'GAMESCOPE_WAYLAND_DISPLAY'   # the nested display a gamescope container gives its windows


def wants_frame() -> bool:
    """Whether the window draws its own title bar.

    A machine may run every AppImage inside a gamescope container (the DroidDeck
    tablet does): the container hands the window its single frame, and an own
    decoration on top of it is the second title bar the player sees.  There the
    maximize fills the nested display, which is the whole visible screen.  On an
    ordinary desktop nothing frames the window, so it keeps its own decoration.
    """
    return not bool(os.environ.get(ENV_GAMESCOPE))


def _source(repo: Path) -> Path:
    return repo / 'nxnative'


def _stamp(repo: Path) -> str:
    """The engine copy's freshness key: the package's own identity -- its VERSION and the
    AppImage file's size and mtime, the same key porter/paths.py's engine_copy uses.

    The source directory's stat is NOT the key: a directory's mtime moves only when its
    direct children do, so it stayed frozen across builds (an edit inside dm/menu is not
    nxnative/'s direct child) and the copy was never refreshed -- every AppImage-built
    host since 2026-11-28 carried that day's engine.  When the key cannot be computed the
    copy is refreshed anyway: a stale engine is worse than a recopy."""
    try:
        version = (repo / 'VERSION').read_text(encoding='utf-8').strip()
        image = Path(os.environ.get('APPIMAGE', '')).stat()
        return f'{version}\n{image.st_size}\n{image.st_mtime_ns}\n'
    except OSError:
        return f'no-stamp-{os.getpid()}'   # matches no stored KEY: refresh


def prepare(repo: Path, user_dir: Path) -> str | None:
    """Make the engine tree writable and point the pipeline at it.

    Returns the copy's path, or None when there is nothing to do (a normal checkout).
    """
    if not inside_appimage():
        return None
    source = _source(repo)
    if not source.is_dir():
        return None
    target = user_dir / 'engine' / 'nxnative'
    key = target.parent / 'KEY'
    stamp = _stamp(repo)
    if not (key.is_file() and key.read_text(encoding='utf-8') == stamp):
        partial = target.parent.with_name(f'engine.{os.getpid()}.partial')
        shutil.rmtree(partial, ignore_errors=True)
        partial.mkdir(parents=True, exist_ok=True)
        shutil.copytree(source, partial / 'nxnative', symlinks=True,
                        ignore=shutil.ignore_patterns('__pycache__'))
        # The profiles are read only: the copy links to the ones in the package.
        profiles = partial / 'nxnative' / PROFILES
        if profiles.is_dir():
            shutil.rmtree(profiles)
            (partial / 'nxnative' / PROFILES).symlink_to(source / PROFILES)
        shutil.rmtree(target.parent, ignore_errors=True)
        partial.rename(target.parent)
        key.write_text(stamp, encoding='utf-8')
    else:
        # The package is mounted at a new path every run: the link has to follow it.
        profiles = target / PROFILES
        if profiles.is_symlink():
            profiles.unlink()
            profiles.symlink_to(source / PROFILES)
    os.environ[ENV_ENGINE] = str(target)
    return str(target)
