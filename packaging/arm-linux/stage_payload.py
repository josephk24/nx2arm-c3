#!/usr/bin/env python3
"""Stage the AppImage's payload (dist/nx2arm: toolchain/, dotnet/, cs-tools/) from public sources.

The three pieces are the phone payload's own binaries (build_appimage_frozen.py --payload takes them
as they are). A fresh checkout or a CI runner has no pre-staged payload, so this script assembles it
from the same pinned, hash-checked downloads the android-apk chain uses:

  toolchain/  build_toolchain.py (the NDK sysroot + an ARM64 LLVM) + fetch_debs.py (glslc; the glibc prefix)
  dotnet/     the .NET runtime (build_assets.py's dotnet_runtime: Microsoft's release index, SHA-512)
  cs-tools/   build_nx_extract.py (nx_extract + dmsh_xlate, dotnet publish -r linux-arm64; needs the SDK)

Idempotent: a piece that is already staged (or whose cache is filled) is not fetched or built again.

    python3 packaging/arm-linux/stage_payload.py [--out dist/nx2arm]
"""
import argparse
import importlib.util
import os
import shutil
import subprocess
import sys
import tarfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
APK = ROOT / 'packaging' / 'android-apk'
CACHE = APK / '.cache'
ASSETS = CACHE / 'assets'
# The toolchain's glibc prefix (build_appimage.py's list): the C library headers and the
# kernel headers a host build includes.
GLIBC_DEBS = ('libc6-dev', 'linux-libc-dev', 'zlib1g-dev')


def note(message: str) -> None:
    print(f'>> {message}', flush=True)


def run(cmd, **kw) -> None:
    note(' '.join(str(c) for c in cmd))
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def load(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def stage_toolchain(out: Path) -> None:
    tc = out / 'toolchain'
    if (tc / 'clang/bin/clang').is_file() and (tc / 'bin/glslc').is_file() \
            and (tc / 'glibc/usr/include/stdio.h').is_file():
        note(f'toolchain already at {tc}')
        return
    assets_tc = ASSETS / 'toolchain'
    if not (assets_tc / 'clang/bin/clang').is_file():
        debs = CACHE / 'debs'
        if not (debs / 'usr/bin/glslc').is_file():
            run([sys.executable, APK / 'fetch_debs.py', '--out', debs, 'glslc'])
        run([sys.executable, APK / 'build_toolchain.py', '--out', assets_tc, '--debs', debs])
    glibc = CACHE / 'debs-glibc'
    if not (glibc / 'usr/include/stdio.h').is_file():
        run([sys.executable, APK / 'fetch_debs.py', '--out', glibc, *GLIBC_DEBS])
    # The assembly devtools/setup_dev_env.sh makes: the compilers beside a glibc prefix.
    tc.mkdir(parents=True, exist_ok=True)
    for piece in ('clang', 'bin', 'lib'):
        if (tc / piece).exists():
            shutil.rmtree(tc / piece)
        shutil.copytree(assets_tc / piece, tc / piece, symlinks=True)
    if (tc / 'glibc').exists():
        shutil.rmtree(tc / 'glibc')
    shutil.copytree(glibc, tc / 'glibc', symlinks=True)
    # usrmerge: the prefix's own linker scripts name absolute /lib/... paths, and lld answers
    # them under the sysroot (the same fix setup_dev_env.sh makes).
    if not (tc / 'glibc/lib').exists():
        os.symlink('usr/lib', tc / 'glibc/lib')
    note(f'toolchain staged at {tc}')


def stage_dotnet(out: Path) -> None:
    dotnet = out / 'dotnet'
    if (dotnet / 'dotnet').is_file():
        note(f'dotnet already at {dotnet}')
        return
    # The apk chain keeps the runtime tarball renamed (build_assets.py copies it to dotnet.pkg);
    # only a checkout without that cache downloads it.
    pkg = ASSETS / 'dotnet.pkg'
    if not pkg.is_file():
        ASSETS.mkdir(parents=True, exist_ok=True)
        build_assets = load('nx2a_build_assets', APK / 'build_assets.py')
        pkg = build_assets.dotnet_runtime(ASSETS)['file']   # downloads + SHA-512-checks the runtime tarball
    if dotnet.exists():
        shutil.rmtree(dotnet)
    dotnet.mkdir(parents=True)
    with tarfile.open(pkg) as t:
        t.extractall(dotnet, filter='data')
    note(f'dotnet staged at {dotnet} ({pkg.name})')


def stage_cs_tools(out: Path) -> None:
    cs = out / 'cs-tools'
    if (cs / 'nx_extract/nx_extract').is_file() and (cs / 'dmsh_xlate/dmsh_xlate.dll').is_file():
        note(f'cs-tools already at {cs}')
        return
    tools = ASSETS / 'tool' / 'tools'
    if not (tools / 'nx_extract/nx_extract').is_file():
        env = dict(os.environ)
        if 'DOTNET' not in env and shutil.which('dotnet'):
            env['DOTNET'] = shutil.which('dotnet')
        run([sys.executable, APK / 'build_nx_extract.py'], env=env)
    cs.mkdir(parents=True, exist_ok=True)
    for name in ('nx_extract', 'dmsh_xlate'):
        if (cs / name).exists():
            shutil.rmtree(cs / name)
        shutil.copytree(tools / name, cs / name, symlinks=True)
    note(f'cs-tools staged at {cs}')


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--out', type=Path, default=ROOT / 'dist' / 'nx2arm')
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    stage_toolchain(a.out)
    stage_dotnet(a.out)
    stage_cs_tools(a.out)
    note(f'the payload is staged at {a.out}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
