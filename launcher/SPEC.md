# The launcher's SPEC

The launcher is the ARM Linux line's front door: a desktop app whose library runs the
ported games and whose build page makes new packs from a game dump. The player sees two
tabs — **Library** and **Build** — exactly like the Android app's home.

## The shape we ship (decided 2026-11-28)

- **PySide6 (Qt) on the system python3.** The pages are `launcher/ui/`: library grid,
  build page, settings. Single instance by flock (`launcher.lock` in the config dir) —
  the DroidDeck tablet's gamescope makes a second window look like a shell around the
  first, so a second start must do nothing.
- **Package shapes: thin / full / toolchain / toolchain-full** (the build's switches
  decide). The 2026-11-28 decision to ship one thick AppImage recorded below was reversed
  after the profiles-import flow came back: the package line builds all four today, and
  [packaging/arm-linux/README.md](../packaging/arm-linux/README.md) documents them.
- **Target: a plain ARM64 Linux machine.** The DroidDeck tablet's Droidspaces container
  is one of those (a bare Linux userland) and needs no special casing: the launcher is an
  ordinary desktop app, reads and writes its XDG paths directly, and starts games with
  `exec` — no mounts, no bridges, no container awareness.
- **Level of ambition for the library: the two proven games.** Mario vs. Donkey Kong
  (0100B99019412000) and 13 Sentinels: Aegis Rim (01008D7016438000), both 60 fps on the
  v2 dma-buf host. A pack scanned from the library folder shows up; arbitrary dumps are
  the Build page's business, not the Library's.

## The directories on the player's machine (pure XDG, the host owns the data)

```
~/.config/nx2a/
    launcher.json                     # settings (language, ui scale)
    launcher.lock                     # the single-instance flock
    sources.json                      # each game's last port (title ID → source + options)
    porter/config.json                # the porter's own config (keys, firmware, …)

~/.local/share/nx2a/
    library/<title ID>/               # the pack is the truth; the library is fixed at the
                                      # XDG data directory — no setting moves it
        nx2a-data.json                # what the game is (name, version, title ID)
        icon.png                      # the library card's icon
        host/dmhost                   # the host binary THE PACK CARRIES (one-click run)
        mods/                         # the rewritten modules with fixups
        env.txt  settings.txt  run.sh # the launcher's entry, as on Android
        romfs/                        # only when the profile keeps its RomFS in the pack;
                                      # the app's mode points at the work folder instead
                                      # (env.txt DM_ROMFS) — see the rules below
        save/  save_device/           # the live save (the host's DM_SAVE default) and the
                                      # device save; the pack moves with its save
        saves/                        # the player's save backups (the manage menu's
                                      # before-import one); kept across rebuilds
    work/                             # the porter's running resources (NOT a cache):
        <title>_build/extract/<v>/RomFS/   # what a pack's DM_ROMFS usually points at
        romfs_zstd/<v>/                    # the zstd-packed copy, when the profile asks
    engine/nxnative/                  # the engine tree's writable copy (AppImage runs;
                                      # a checkout uses its own tree)
    firmware/                         # the imported firmware zip, unpacked flat

~/.local/state/nx2a/
    logs/games/<title>-<name>-<stamp>.log   # one per run, kept (run records, not data)
```

Rules the whole code holds to:

- The pack **is** the library entry: a folder copied in by hand shows on its own, a folder
  deleted by hand is gone. No index beside it.
- The pack carries its own `host/dmhost`, so **running a game depends on nothing inside
  the AppImage** — the AppImage is the factory that makes packs and the shelf that lists
  them, not a runtime the games need.
- **One thing sits outside the pack by decision**: the RomFS. It stays persistent in the
  porter work folder (`~/.local/share/nx2a/work`), and the pack's `env.txt` points at the
  real thing with `DM_ROMFS` (a profile with `romfs zstd` points at the packed folder the
  build actually produced). The library therefore has two truths: the pack's presence
  decides the list, the referenced resources decide runnability (`romfs_ready`). The work
  folder is a running resource, **not** a disposable cache.
- A build writes the pack through a `.partial` staging folder and an atomic rename into
  the library, replacing an older pack of the same game only at the end. **A failed or
  cancelled rebuild keeps the previous pack, the referenced resources, the saves and the
  settings.**
- The `DM_VK_DMABUF_ZC` (v2 zero-copy) default ships ON; `env.txt` may override, as on
  Android.
- **Touch-first interaction rules** (the tablet is the target machine): a page tab switches
  on the press (a finger's release often never arrives), a card's selection frame is the
  card's own height, and a Steam shortcut is written even while Steam runs — on the tablet
  the desktop keeps Steam alive, so refusing would mean never being able to add a game; the
  player is told it appears at Steam's next start (Steam reads `shortcuts.vdf` when it
  quits/starts).
- **Machine-level vs per-game settings, the Android app's split**: the firmware (one zip,
  optional) lives on the Settings page, unpacked flat into `DATA_DIR/firmware/` and handed
  to the porter through its own config's `firmware` key — the Build page only shows where
  it stands. The game's language is not a build option: the pack lists the game's languages
  (`languages.txt`) and the library's manage menu writes the pick into the pack's `env.txt`
  (`DM_LANG`, `launcher/packenv.py`), effective from the next run. A game with no profile
  gets the experimental port ticked for the player, with the reason on the card.
- **The build options mirror the Android build page's own**: 60 fps, touch, the
  experimental port and the low-memory mode (`--low-mem`: the shader translation runs with
  at most two workers — slower, but a machine low on memory is not killed mid-build). The
  low-memory mode and the experimental port each get a row of their own (four checks on
  one row crowd it); every option is remembered with the port and goes back on the form
  for a re-port.
- **The Build page's first card is the machine's side of a build**:
  `launcher/hostdeps.py` lists only what the package does not carry — SDL3's development
  headers and runtime, Vulkan's loader and render node, optionally FFmpeg's (cutscene
  movies); a checkout without `NX2A_TOOLCHAIN` also asks for a compiler and `glslc`,
  because there the machine is the toolchain. Each missing row says where it stands and
  one button copies the install command; a missing optional row degrades a feature and
  never disables Start — the pipeline is the authority and says why in the log. The
  installation table is the root README's “Building a game on the ARM64 launcher”.
- **The library's menus are choice sheets, never QMenus**: a QMenu is an xdg_popup on
  Wayland and gamescope's xdg_popup support kills the process, so the manage menu is a
  modal ChoiceDialog (a dim mask over the window, a centered glass
  card, the choices as rows). The manage sheet's language row shows the current language
  and opens a language sheet of its own (a nested ChoiceDialog — no popup, no inline
  list), the pick written at once; the settings dialog is frameless with our own title
  row and the window bar's drawn close control, and its interface-language picker is the
  same kind of sheet (no QComboBox either — its dropdown is an xdg_popup too).
- **The window's own chrome is minimize and close only**: it opens maximized (DroidDeck's
  compositor scales a screen-sized window, text with it) and its size is not the user's
  to change — no maximize control, no resize grips, no double-click maximize.
- **The manage menu's runtime rebuild runs in place** (no jump to the Build page): the
  porter runs on the Build page's machinery off-screen while the card shows a walking-dots
  busy state and Run waits; a toast (auto-closing, never modal) carries the end — a cancel
  the player did themselves stays quiet. The rebuild uses the profile the pack itself
  carries; there is no profile fingerprint check and no drift question.
- **The manage menu's re-port only fills the form**: the remembered source file and the
  last port's options go back on the Build page and the player is taken there — nothing
  starts by itself. A pack with no remembered source, or one whose source file is gone,
  stays in the library with a toast that says why.
- **The manage menu's log export bundles the game's run logs** (the per-run files under
  `~/.local/state/nx2a/logs/games/`) into one zip in a folder the player picks — a single
  file travels well (a chat, an issue). A game with no logs gets a message instead.
- **The manage menu's save export and import speak the Android app's package**: a zip of
  the live save (`save/`, plus `save_device/` when the game mounts one) under one folder
  named after the package, so a save travels between the phone and the Linux machine
  unchanged (the format is the Android app's `SaveBackup`). An import refuses a package
  whose name carries another game's title ID, backs the current save up into the pack's
  `saves/` (`<stamp>-before-import.zip`), and swaps the new tree in with
  stage-and-rollback. Both wait for the game to stop: the host commits the save
  periodically, and a tree copied mid-commit is not a save.
- **Deleting the game data removes the pack and the game's work folder**
  (`work/<title ID>_build/`: the RomFS extraction the pack's `DM_ROMFS` points at, the
  packed RomFS copies, the shader work) — the confirm dialog says so, and the remembered
  port source and the run logs stay. Removing from the library (the rename-away) touches
  neither the pack's files nor the work folder.

## The two entries (decided 2026-11-29; the run-mode switch removed 2026-11-29)

A game is started through one of two small scripts the launcher writes into the pack's
folder. Both end in the same line — `DM_ROOT="$dir" exec "$exe" "$dir/mods"` — so the data
root, the modules folder and the executable check exist exactly once and the two entries
cannot drift apart.

| Entry | Script | Used by | Environment |
|---|---|---|---|
| **ordinary** | `run.sh` | the launcher's Run, the system app menu | No video driver pinned — SDL picks Wayland or X11 after the desktop; the gamepad comes through SDL; `WAYLAND_DISPLAY` and the gamescope WSI switches are left alone. |
| **gamescope** | `run-gamescope.sh` | a Steam shortcut | `SDL_VIDEODRIVER=x11`, `XDG_SESSION_TYPE=x11`, `WAYLAND_DISPLAY` cleared — the shape a gamescope session (Steam Big Picture, DroidDeck's run mode) gives games. Then it execs `run.sh`. |

The **FROG WSI fallback lives only in the gamescope entry**: when gamescope's own
`ENABLE_GAMESCOPE_WSI` marker says the FROG layer is active for this client, the entry
sets `DISABLE_GAMESCOPE_WSI=1` (the display-timing path crashes FROG — the investigation
is in `my-docs/armlinux/10-frog-wsi-恢复.md`). The entry never sets `ENABLE_GAMESCOPE_WSI`
itself; the session's own state decides. The ordinary entry never touches these switches.

The launcher's Run always uses the ordinary entry — there is no run-mode switch (the
per-game direct / DroidDeck choice was removed when DroidDeck's own AppImage install flow
gave the games their gamepad: a game that should join a session is started from there or
from its Steam shortcut, not from the launcher). Run, the Steam shortcut and the app menu
each land on one of the two entries — there is no third behavior.

## The four steps (each anchored on: MvDK runs with one click)

| Step | What | Done when |
|---|---|---|
| 1 | The two proven packs land in `~/.local/share/nx2a/library/` (copied from the container's `/opt/nx2a-data/library/`), `runner.py` runs `run.sh` with cwd and `DM_ROOT` on the pack | The launcher's Run puts MvDK on screen at its 60/52 fps baseline |
| 2 | Desktop entries and Steam shortcuts (existing `steam.py`/appmenu code) onto the new layout | A desktop icon starts the game; the game appears in Steam's library |
| 3 | The Build page drives the porter pipeline (dump in → seven stages with times and log → staging → into the library) | A pack built by the launcher runs the game it was built from |
| 4 | `build_appimage.py` thick package proven from zero on the tablet and a bare Linux machine | A fresh machine installs the AppImage, builds and runs MvDK with no step outside it |

## What exists and what is new

Existing, reused: `ui/` (five pages), `runner.py`, `library.py`, `settings.py`,
`steam.py`, `appimage.py`, the single-instance lock, `packaging/arm-linux/build_appimage.py`.

New: `buildjob.py` (the pipeline driver for the Build page: process handle, stage events,
staging-then-move, cancel). Everything else is adjustment to the layout above and the
usual Qt polish of the library grid.

## Out of scope (deliberately)

- The thin AppImage and the profiles-import settings flow — decided against, then
  re-decided: the thin package and the profiles import are back (the shipped shapes are
  thin / full / toolchain / toolchain-full, see
  [packaging/arm-linux/README.md](../packaging/arm-linux/README.md)). The original
  "one thick AppImage" decision below is kept as the record of 2026-11-28's intent; the
  package README is the authority for what is built today.
- FUSE bridging of any kind — the launcher reads host paths directly.
- Container lifecycle management — if the player's machine happens to run its Linux
  inside Droidspaces, that is the machine's business, not the launcher's.
- Window management experiments (maximize/drag-resize): games run fullscreen, as on
  Android.

## Where the line stands (checked 2026-11-28; the day-by-day truth is the change's tasks)

- **Runs the two proven games** (MvDK, 13 Sentinels, 60 fps, Droidspaces container,
  v2 dma-buf host). Other games are unverified.
- The **shared pause menu** (`nxnative/dm/menu/`, ImGui) is on Linux only in its first
  phase — two tabs, the FPS switch, resume and quit, device-tested (build
  B20261128T060816Z-798e6ad3); the panel migration, the settings store's finishing work and
  the Android migration are open (`openspec/changes/imgui-overlay-menu`). The Android app
  keeps its existing menu until that change lands.
- The **virtual on-screen gamepad on Linux is not verified**.
- The **AppImage's packaging migration** (native PyInstaller + appimagetool chain) is in
  progress in a parallel session; the current shipped shape is what
  [packaging/arm-linux/README.md](../packaging/arm-linux/README.md) documents.
