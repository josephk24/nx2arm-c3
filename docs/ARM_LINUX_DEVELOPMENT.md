# ARM Linux development

The day-to-day loop for the ARM Linux line (the launcher, the Linux host, the packs). The
line is developed inside the tablet's Droidspaces container (`ubuntu26`, checkout
`~/work/nx2androidX`) — AGENTS.md §0 owns the routing, the droidspaces skill owns container
operations. Checked 2026-11-29 in that container.

## Run the launcher from the checkout

```sh
devtools/setup_dev_env.sh                # once per checkout: the .venv + the toolchain staging
devtools/run_launcher_debug.sh           # the window, shown maximized
devtools/run_launcher_debug.sh --check   # no window: the effective data dir, porter, Steam, Qt
```

The debug script is the one entry. It pins `NX2A_TOOLCHAIN` to the payload staging at
`dist/nx2arm/toolchain` (an explicit setting wins; a missing toolchain is a hard
stop, not a silent fallback to the system compiler — `setup_dev_env.sh` assembles it
from the android-apk payload cache) and starts the checkout's `.venv` python. What the
machine needs beyond that (the container has it):

- **The checkout's `.venv` python, not the system python3** (the debug script enforces
  this). The launcher spawns the porter as `sys.executable -m porter.phone_cli`, so the
  Build tab needs the porter's Python modules (`lz4`, `capstone`, … —
  `requirements.txt`) in the same interpreter that runs the window. The system python3
  carries only PySide6 (6.10.2): the window opens, but picking a game file fails with
  `No module named 'lz4'`. The `.venv` (PySide6 6.12.0) has the full requirements
  installed. (zstd needs no package on Python 3.14: the porter falls back to the stdlib
  `compression.zstd`.)
- **A display.** The container is given the tablet's Wayland socket
  (`WAYLAND_DISPLAY=wayland-0`), so the window appears on the tablet's desktop like any
  native app's.

Edits under `launcher/` take effect on the next start — no AppImage rebuild for UI work.
Build the AppImage only when delivering for test (the nx2android-appimage skill; never on
the Mac).

## Caveats that bite

- **`-m launcher` needs the checkout as the working directory.** Python resolves the
  package from the cwd, so from anywhere else the same command fails with
  `/usr/bin/python3: No module named launcher`. Either `cd ~/work/nx2androidX` first, or
  run from anywhere with
  `PYTHONPATH=~/work/nx2androidX ~/work/nx2androidX/.venv/bin/python -m launcher`.
- **Single instance.** A flock at `~/.config/nx2a/launcher.lock`; while another launcher
  (e.g. the installed AppImage) runs, `python3 -m launcher` prints "the launcher is
  already running" and exits 0. Quit the other one first.
- **Checkout-run and AppImage-run share the data.** Same `~/.config/nx2a/launcher.json`,
  same library and work folder — whatever Settings says. Keep them at the XDG defaults
  `~/.local/share/nx2a/{library,work}`: the container's former `/opt/nx2a-data` override
  was retired on 2026-11-29, after builds run in the adb root tree (the droiddeck-debug
  skill §14) had left the whole tree root-owned and a session-user build died on
  `PermissionError` in the extract stage (`rmtree` of the root-owned `tools/nx_extract`).
  The `work/` folder holds the games' RomFS: a running resource, not a disposable cache
  ([launcher/SPEC.md](../launcher/SPEC.md) owns the rules).
- **The porter is the checkout's.** `runner.porter_root` tries `NX2A_PORTER_DIR`, then
  the checkout next to the launcher, and takes the first that holds
  `porter/phone_cli.py` — so a checkout-run launcher ports with the code being edited.
  `--check` prints the effective one.
- **Games do not depend on the launcher process.** Run execs the pack's own `run.sh` (cwd
  and `DM_ROOT` on the pack), so killing the launcher mid-game does not kill the game, and
  UI debugging never touches packs. The Build page is the part that writes — the
  `.partial` staging, the atomic move into the library, `work/` — take care debugging it
  against packs in use.
- **Silent deaths on the tablet are SIGSYS.** A seccomp violation kills without a message;
  `launcher/__main__.py` installs a handler that dumps the Python stack to stderr before
  dying. Run from a terminal to see it.

## Tests

```sh
python3 -m unittest tests.test_launcher_ui        # the touched area first
python3 -m unittest discover tests                # before committing
```

The launcher suite is `tests/test_launcher_*.py` (ui, runner, library, settings, steam,
scale, launch, packaging, firmware).

## The shape and the user view

- [launcher/README.md](../launcher/README.md) — what the launcher is and does, for the
  player.
- [launcher/SPEC.md](../launcher/SPEC.md) — the decided shape: the two entries and run
  modes, the directories, the rules.
- [packaging/arm-linux/README.md](../packaging/arm-linux/README.md) — the AppImage line
  (thin / full / toolchain / toolchain-full), the delivery shape; built in the container,
  never on the Mac.
