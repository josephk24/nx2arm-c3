# The ARM64 Linux AppImage entry (packaging/arm-linux). With no arguments it is the
# launcher; otherwise it is the Python the pipeline runs its parts with, since a
# package has no python.exe:
#   nx2arm -m porter.phone_cli ...   the port process the launcher starts
#   nx2arm <script.py> ...           engine tools run as `python <script.py>`
#
# Frozen semantics differ from the desktop bundle (packaging/nx2android.py): the
# launcher (not the desktop GUI) is the default, and the bundled toolchain is put on
# PATH/env before any work so the port pipeline and engine builds find it.
import multiprocessing
import multiprocessing.spawn
import os
import runpy
import sys
from pathlib import Path


def _pkg_root() -> Path:
    """Where the package lives: the executable's directory when frozen, else the repo root."""
    if getattr(sys, 'frozen', False):
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parent.parent


def _setup_toolchain(pkg: Path) -> None:
    """Point the pipeline at the bundled toolchain (no-op for pieces that are absent)."""
    toolchain = pkg / 'toolchain'
    dotnet = pkg / 'dotnet'
    nx_extract = pkg / 'cs-tools' / 'nx_extract'
    dmsh_xlate = pkg / 'cs-tools' / 'dmsh_xlate'

    if toolchain.is_dir():
        os.environ['NX2A_TOOLCHAIN'] = str(toolchain)
        clang_bin = toolchain / 'clang' / 'bin'
        tc_bin = toolchain / 'bin'
        parts = [str(p) for p in (clang_bin, tc_bin) if p.is_dir()]
        if parts:
            os.environ['PATH'] = os.pathsep.join(parts + [os.environ.get('PATH', '')])
    if dotnet.is_dir():
        os.environ['DOTNET_ROOT'] = str(dotnet)
        os.environ['PATH'] = str(dotnet) + os.pathsep + os.environ.get('PATH', '')
    if nx_extract.exists():
        os.environ['NX2A_NX_EXTRACT'] = str(nx_extract)
    if dmsh_xlate.exists():
        os.environ['NX2A_DMSH_XLATE'] = str(dmsh_xlate)


def _prepare_engine(pkg: Path) -> None:
    """Make the engine tree writable and point the pipeline at it."""
    try:
        from launcher import appimage, settings
        appimage.prepare(pkg, settings.DATA_DIR)
    except Exception as error:
        # Never block startup on a best-effort copy; the launcher reports real errors.
        print(f'nx2Arm: engine prepare skipped: {error}', file=sys.stderr)


def main() -> int:
    multiprocessing.freeze_support()   # a pool worker (shader_split.py) starts here
    # Frozen Windows programs do not send pool workers the main script's path
    # (multiprocessing.spawn WINEXE); without this a worker cannot find the tool's
    # functions. Harmless on Linux and keeps the semantics aligned with the bundle.
    multiprocessing.spawn.WINEXE = False

    a = sys.argv[1:]
    if getattr(sys, 'frozen', False):
        pkg = _pkg_root()
        _setup_toolchain(pkg)
        _prepare_engine(pkg)

    if a[:1] == ['-m'] and len(a) > 1:
        sys.argv = [a[1]] + a[2:]
        runpy.run_module(a[1], run_name='__main__', alter_sys=True)
        return 0
    if a and a[0].endswith('.py'):
        sys.argv = a
        script = os.path.abspath(a[0])
        sys.path.insert(0, os.path.dirname(script))   # as python does: the script's folder first
        runpy.run_path(script, run_name='__main__')
        return 0

    from launcher.__main__ import main as launcher_main
    return int(launcher_main(sys.argv))


if __name__ == '__main__':
    sys.exit(main())
