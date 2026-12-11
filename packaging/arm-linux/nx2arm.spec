# PyInstaller spec for the ARM64 Linux AppImage launcher variant.
# One folder, one executable (packaging/arm-linux/nx2arm.py) that is both the
# launcher and the Python the pipeline runs the engine's tools with. The engine tools
# themselves are not frozen (they run from nxnative/ beside the executable), so the
# bundle carries the whole standard library and the modules the porter/tools import.
import sys
from pathlib import Path

from PyInstaller.utils.hooks import collect_all, collect_submodules

ROOT = Path(SPECPATH).parent.parent
NOT_STDLIB = {
    'tkinter', 'turtle', 'turtledemo', 'idlelib', 'test', 'lib2to3', 'ensurepip',
    'venv', 'pydoc_data', 'antigravity', 'this', '__phello__',
}
hidden = collect_submodules('porter') + collect_submodules('launcher')
for m in sorted(sys.stdlib_module_names - NOT_STDLIB):
    if m.startswith('_') and m not in ('__future__',):
        hidden.append(m)
        continue
    hidden += collect_submodules(
        m, filter=lambda n: not any(p in NOT_STDLIB or p in ('tests', 'test') for p in n.split('.'))
    ) or [m]

datas, binaries = [], []
for pkg in ('capstone', 'lz4', 'PIL', 'yaml', 'fontTools', 'Crypto') + (('backports.zstd',) if sys.version_info < (3, 14) else ()):
    d, b, h = collect_all(pkg)
    datas += d
    binaries += b
    hidden += h

# The launcher's icon. Keep it optional so a build does not fail on a missing asset.
icon = ROOT / 'packaging/arm-linux/icon.png'
if icon.is_file():
    datas.append((str(icon), 'gui'))

a = Analysis(
    [str(ROOT / 'packaging/arm-linux/nx2arm.py')],
    pathex=[str(ROOT)],
    binaries=binaries,
    datas=datas,
    hiddenimports=hidden,
    excludes=sorted(NOT_STDLIB - {'test'}),
    noarchive=False,
)
pyz = PYZ(a.pure)
exe = EXE(
    pyz,
    a.scripts,
    # u: unbuffered so progress lines stream; X utf8: engine tools write tables with
    # open() and no encoding argument.
    [('u', None, 'OPTION'), ('X utf8', None, 'OPTION')],
    exclude_binaries=True,
    name='nx2arm',
    console=True,
    upx=False,
)
coll = COLLECT(exe, a.binaries, a.datas, name='nx2arm', upx=False)
