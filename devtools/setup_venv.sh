#!/usr/bin/env bash
# Create the checkout's development venv (.venv): everything the launcher, the porter and
# the AppImage build need, in one command.
#
#   bash devtools/setup_venv.sh
#
# The launcher spawns the porter as `sys.executable -m porter.phone_cli`, so the python
# that runs the launcher must also carry the porter's modules (requirements.txt). A venv
# keeps that off the system python (Debian/Ubuntu's is externally managed, PEP 668) and
# is what the AppImage chain builds with (packaging/arm-linux/README.md). Safe to re-run:
# an existing .venv is reused and the installs are idempotent.
set -euo pipefail
cd -- "$(dirname -- "$0")/.."

python=${PYTHON:-python3}
"$python" -c 'import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)' || {
  echo "setup_venv: Python 3.11 or later is needed (found: $("$python" -V 2>&1))" >&2; exit 1; }

if [[ ! -x .venv/bin/python ]]; then
  "$python" -m venv .venv || {
    echo "setup_venv: python3 -m venv failed — on Debian/Ubuntu: apt install python3-venv" >&2; exit 1; }
fi

.venv/bin/python -m pip install --upgrade pip
.venv/bin/python -m pip install -r requirements.txt
# the AppImage chain (packaging/arm-linux/build_appimage_frozen.py) builds with this venv
.venv/bin/python -m pip install pyinstaller

echo
echo "ready. Run the launcher with:"
echo "  .venv/bin/python -m launcher --check"
echo "  .venv/bin/python -m launcher"
