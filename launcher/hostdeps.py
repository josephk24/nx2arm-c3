"""What the machine must have that the package does not carry.

The Build tab's first card is this module's rows.  The package brings its own
compiler, glslc, the .NET runtime, the C# tools and the pipeline's Python modules
(a frozen package is self-contained there), so those are not listed: a card that
only repeats the package's own contents says nothing.  A checkout without
`NX2A_TOOLCHAIN` does get the compiler rows — there the machine is the toolchain.

The rules mirror `nxnative/dm/android/build.py --os linux`, which is the build the
player actually runs:

- SDL3's headers: the machine's `/usr/include/SDL3` first, then the toolchain
  prefix's copy (an older package or a checkout); the Linux host compiles against
  `SDL3/SDL.h`.
- SDL3's runtime: `libSDL3.so.0`, the library the built host loads to open its
  window; the package carries the headers, not the runtime.
- FFmpeg's development libraries: `pkg-config --exists libavcodec libavutil
  libswscale` — one call on purpose (Debian resolves the three together; a
  partial install makes the probe fail and the movie decoder is left out).
  Optional: without it the port uses `movie_null.c` and the game runs without its
  cutscene movies.
- Vulkan: the loader the host links and the render node the driver lives on.
  Both are the machine's by design (`packaging/arm-linux/README.md`).

No Qt, no porter import: the module is plain Python so it is tested without a
window, and the Build page only translates its keys.
"""
from __future__ import annotations

import ctypes.util
import os
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

# A port needs about twice its game files on disk; the number porter/toolchain.py's
# DISK_GB uses for the same check, kept here so this module stays importable alone.
DISK_GB = 20
SDL_INCLUDE = Path('/usr/include/SDL3')
LIB_DIRS = ('/usr/lib/aarch64-linux-gnu', '/usr/lib', '/usr/local/lib',
            '/lib/aarch64-linux-gnu', '/lib')   # the multiarch folder a bare machine's loader reads


@dataclass(frozen=True)
class Row:
    """One requirement: its key (the Build page's words), whether it is met, where it
    was found, whether a build stops without it, and the Debian/Ubuntu packages that
    install it."""

    key: str
    ok: bool
    where: str = ''
    required: bool = True
    packages: tuple[str, ...] = ()
    note: str = ''       # a language-neutral extra fact (a render node, a command)


def toolchain() -> Path | None:
    """The package's own toolchain folder, when one is in use (`NX2A_TOOLCHAIN`)."""
    raw = os.environ.get('NX2A_TOOLCHAIN', '')
    folder = Path(raw) if raw else None
    return folder if folder and folder.is_dir() else None


def bundled() -> bool:
    """Whether this run is a package that brings its compiler and glslc."""
    folder = toolchain()
    return bool(folder and (folder / 'clang/bin/clang').is_file())


def _compiler() -> str:
    folder = toolchain()
    if folder and (folder / 'clang/bin/clang').is_file():
        return str(folder / 'clang/bin/clang')
    return shutil.which('clang') or shutil.which('gcc') or ''


def _glslc() -> str:
    folder = toolchain()
    if folder and (folder / 'bin/glslc').is_file():
        return str(folder / 'bin/glslc')
    return shutil.which('glslc') or ''


def _sdl_headers() -> str:
    folder = toolchain()
    places = [SDL_INCLUDE]
    if folder:
        places.append(folder / 'glibc/usr/include/SDL3')
    for place in places:
        if (place / 'SDL.h').is_file():
            return str(place)
    return ''


def _library(name: str, soname: str) -> str:
    """A shared library by its linker name (`ctypes.util.find_library`), or by the
    soname in the folders a loader reads when the machine has no ldconfig."""
    try:
        found = ctypes.util.find_library(name)
    except Exception:      # a machine without ldconfig and gcc: ask the folders
        found = None
    if found:
        return found
    for folder in LIB_DIRS:
        candidate = Path(folder) / soname
        if candidate.exists():
            return str(candidate)
    return ''


def _ffmpeg() -> str:
    """`pkg-config`'s answer for the three libraries, as one call (see the module note)."""
    exe = shutil.which('pkg-config')
    if not exe:
        return ''
    try:
        done = subprocess.run([exe, '--exists', 'libavcodec', 'libavutil', 'libswscale'],
                              capture_output=True, timeout=20)
    except (OSError, subprocess.TimeoutExpired):
        return ''
    return exe if done.returncode == 0 else ''


def _render_nodes() -> list[str]:
    dri = Path('/dev/dri')
    return sorted(p.name for p in dri.glob('renderD*')) if dri.is_dir() else []


def _disk() -> tuple[float, str]:
    """Free gigabytes where a port writes (the home folder), and that folder."""
    where = Path.home()
    try:
        free = shutil.disk_usage(where).free / 2 ** 30
    except OSError:
        return 0.0, str(where)
    return free, str(where)


def rows() -> list[Row]:
    """Every requirement, in the order the Build card shows them."""
    out: list[Row] = []
    if not bundled():      # a package carries both; only a checkout checks the machine
        out.append(Row('cc', bool(_compiler()), _compiler(), packages=('clang',)))
        out.append(Row('glslc', bool(_glslc()), _glslc(), packages=('glslc',)))
    headers = _sdl_headers()
    out.append(Row('sdl3_headers', bool(headers), headers, packages=('libsdl3-dev',)))
    runtime = _library('SDL3', 'libSDL3.so.0')
    out.append(Row('sdl3_runtime', bool(runtime), runtime, packages=('libsdl3-0',)))
    av = _ffmpeg()
    out.append(Row('ffmpeg', bool(av), 'pkg-config' if av else '', required=False,
                   packages=('libavcodec-dev', 'libavutil-dev', 'libswscale-dev', 'pkg-config')))
    vulkan = _library('vulkan', 'libvulkan.so.1')
    nodes = _render_nodes()
    out.append(Row('vulkan', bool(vulkan) and bool(nodes),
                   ' + '.join(x for x in (vulkan, ', '.join(nodes)) if x),
                   packages=('libvulkan1',) if not vulkan else (),
                   note='' if nodes else 'no render node under /dev/dri'))
    free, where = _disk()
    out.append(Row('disk', free >= DISK_GB, f'{free:.0f} GB ({where})', required=False))
    return out


def install_command(all_rows: list[Row] | None = None) -> str:
    """The Debian/Ubuntu line that installs what the card found missing (empty when
    nothing is).  `libsdl3-dev` already pulls `libsdl3-0`, so the runtime's own
    package is left out when the headers' package is in the list; a missing Vulkan
    *driver* has no package name (the distribution's own), so it is the row's note."""
    packages: list[str] = []
    for row in all_rows if all_rows is not None else rows():
        if row.ok:
            continue
        packages.extend(p for p in row.packages if p not in packages)
    if 'libsdl3-dev' in packages and 'libsdl3-0' in packages:
        packages.remove('libsdl3-0')
    return 'sudo apt-get install -y ' + ' '.join(packages) if packages else ''
