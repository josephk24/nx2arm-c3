#!/usr/bin/env bash
# Debug-run the launcher from the checkout: the one entry that always gets the
# environment right.
#
#   devtools/run_launcher_debug.sh [--check|--help|...]
#
# The checkout run is a development loop, and its two environment facts are pinned here
# rather than left to whoever starts it:
#
#   - The porter's Linux host build needs a toolchain. NX2A_TOOLCHAIN is pinned to the
#     AppImage payload staging at dist/nx2arm/toolchain (an explicit setting wins).
#     Without it build.py falls back to the system compiler, and gcc 15 rejects three
#     host sources the package's clang accepts -- a failure that surfaces deep inside a
#     build looking like a source bug. A missing toolchain here is a hard stop, not a
#     fallback: devtools/setup_dev_env.sh assembles it from the payload cache.
#
#   - The launcher spawns the porter as `sys.executable -m porter.phone_cli`, so the
#     python must carry both PySide6 and the porter's requirements: the checkout's
#     .venv (devtools/setup_venv.sh), never the system python.
set -euo pipefail
cd -- "$(dirname -- "$0")/.."

export NX2A_TOOLCHAIN="${NX2A_TOOLCHAIN:-$PWD/dist/nx2arm/toolchain}"
if [[ ! -f "$NX2A_TOOLCHAIN/clang/bin/clang" ]]; then
  echo "run_launcher_debug: no toolchain at $NX2A_TOOLCHAIN (clang/bin/clang is missing)" >&2
  echo "  assemble it from the payload cache: devtools/setup_dev_env.sh" >&2
  exit 1
fi
if [[ ! -x .venv/bin/python ]]; then
  echo "run_launcher_debug: no checkout venv (.venv) -- create it: devtools/setup_venv.sh" >&2
  exit 1
fi
exec .venv/bin/python -m launcher "$@"
