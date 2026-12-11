#!/usr/bin/env bash
# Set up the checkout's development environment for the ARM Linux line: the venv, and
# the toolchain the launcher's debug runs build hosts with.
#
#   devtools/setup_dev_env.sh
#
# Idempotent. The toolchain (dist/nx2arm/toolchain: clang + glslc + the glibc
# prefix) is assembled from the android-apk payload cache -- the same pieces the
# AppImage build stages from. When the cache itself is incomplete the script does not
# reimplement the fetch: it prints the existing scripts that fill the cache and stops.
set -euo pipefail
cd -- "$(dirname -- "$0")/.."

# 1. The venv (setup_venv.sh is idempotent).
if [[ ! -x .venv/bin/python ]]; then
  bash devtools/setup_venv.sh
fi

# 2. The toolchain.
TC=dist/nx2arm/toolchain
if [[ -f "$TC/clang/bin/clang" && -f "$TC/bin/glslc" && -f "$TC/glibc/usr/include/stdio.h" ]]; then
  echo "setup_dev_env: the toolchain is already at $TC"
  echo "  debug-run the launcher: devtools/run_launcher_debug.sh"
  exit 0
fi

ASSETS=packaging/android-apk/.cache/assets/toolchain
GLIBC=packaging/android-apk/.cache/debs-glibc
missing=()
[[ -f "$ASSETS/clang/bin/clang" ]] || missing+=("$ASSETS/clang/bin/clang")
[[ -f "$ASSETS/bin/glslc" ]] || missing+=("$ASSETS/bin/glslc")
[[ -f "$GLIBC/usr/include/stdio.h" ]] || missing+=("$GLIBC/usr/include/stdio.h")
if ((${#missing[@]})); then
  echo "setup_dev_env: the payload cache is incomplete:" >&2
  printf '  missing: %s\n' "${missing[@]}" >&2
  echo "  fill it with the existing android-apk chain, then re-run this script:" >&2
  echo "    python3 packaging/android-apk/build_toolchain.py --out packaging/android-apk/.cache/assets/toolchain" >&2
  echo "    python3 packaging/android-apk/fetch_debs.py --out packaging/android-apk/.cache/debs-glibc <packages>" >&2
  exit 1
fi

mkdir -p "$TC"
cp -a "$ASSETS/clang" "$ASSETS/bin" "$ASSETS/lib" "$TC/"
rm -rf "$TC/glibc"
cp -a "$GLIBC" "$TC/glibc"
# usrmerge: the prefix's own linker scripts name absolute /lib/... paths, and lld
# answers them under the sysroot (the same fix stage_toolchain makes).
[[ -e "$TC/glibc/lib" ]] || ln -s usr/lib "$TC/glibc/lib"

echo "setup_dev_env: the toolchain is assembled at $TC"
echo "  debug-run the launcher: devtools/run_launcher_debug.sh"
