---
name: nx2android-appimage
description: How to build the ARM64 Linux AppImage of the launcher from this checkout on the DroidDeck tablet (the PyInstaller + type2-runtime chain, packaging/arm-linux/build_appimage_frozen.py), verify it, and put it on the DroidDeck desktop with the file ownership and SELinux label the app needs. Use whenever a new AppImage has to be built, rebuilt after a code change, made thick (with game profiles) or thin (the distributable), delivered to the tablet for testing, or when a package built here does not port, has no porter, or shows an empty library. The packaging source of truth is packaging/arm-linux/README.md; the desktop delivery rules are the droiddeck-debug skill's.
---

# The ARM64 Linux AppImage: build on the tablet, deliver to its desktop

The launcher's package has two chains in `packaging/arm-linux/`. This skill is the **frozen**
one — PyInstaller onedir with the pinned type2 runtime behind it — because that is what the
2026-11-29 packages are and what a player runs:

| | old chain, `build_appimage.py` | frozen chain, `build_appimage_frozen.py` |
|---|---|---|
| program | the system's `python3` runs a repository tree | one PyInstaller onedir executable |
| AppDir | `usr/` is the repo root | flat: the executable, `_internal/`, and the pieces beside it |
| compression | gzip | zstd (the profiles are 601M) |
| needs on the player's machine | python 3.14 + PySide6 | nothing but glibc, a display and a Vulkan driver |

**It cannot be cross built.** The PyInstaller bootloader, the wheels and the ELF are
aarch64 Linux's own, so the build runs **on the tablet**, in the Droidspaces container
(`ubuntu26`), and the artifact is then handed to the **DroidDeck desktop** — a different
place, with a different owner (see step 4).

## 0. The three facts that break a build

Each one is a failure that actually happened:

- **`--python` must not be resolved.** `.venv/bin/python` is a symlink to
  `/usr/bin/python3.14`; following it leaves the venv's site-packages behind and the build
  dies on `No module named PyInstaller`.
- **`porter/` must be on disk** even though the frozen program already bundles it. The
  launcher decides whether this package can port at all by looking for
  `<package>/porter/phone_cli.py` (`launcher/runner.py` `porter_root`); without it
  `--check` says `porter: (not found)` and the Build page is dead.
- **`__file__` is inside `_internal/` when frozen**, so the package root cannot be
  `__file__.parent.parent`. `launcher/settings.py` `PACKAGE_ROOT` handles both cases
  (`sys.frozen` → the executable's folder). The engine copy, the profiles and the porter
  are all found through it.

Two more, about the compiler inside the package: the host build prefers the package's own
clang (`nxnative/dm/android/build.py`, `NX2A_TOOLCHAIN`), and `host/hle_table.c` is left
out of the Linux build — see commit `cbe11d4c` for why.

## 1. Prerequisites on the tablet, once

```bash
adb devices                                    # the serial changes: wireless, USB, after a reconnect
adb -s <serial> shell '/data/local/Droidspaces/bin/droidspaces --name=ubuntu26 --user=zfitness run -- \
  bash -lc "cd ~/work/nx2androidX && python3 -VV && .venv/bin/python -m PyInstaller --version"'
```

- the checkout at `~/work/nx2androidX`, on the branch whose code should ship;
- a venv with PyInstaller (`~/work/nx2androidX/.venv`, python 3.14.4, PyInstaller 6.22.3;
  `bash devtools/setup_venv.sh` creates it);
- `mksquashfs` (`~/local/bin`, squashfs-tools: zstd support is required);
- the runtime cached at `packaging/arm-linux/.cache/runtime-aarch64` (936456 bytes,
  type2-runtime 20251108 — the script downloads it if it is missing);
- **a payload source**: an already-staged AppDir or a finished AppImage that carries
  `toolchain/`, `dotnet/` and `cs-tools/`. On the tablet that is `dist/nx2android/`. These
  three are the phone payload's own binaries and are not built by this repository.
  `python3 packaging/arm-linux/stage_payload.py` assembles them from public, hash-checked
  downloads (a fresh checkout, or CI: `arm-linux-appimage.yml` builds the package on every
  tag and attaches it to the release, non-blocking).

## 2. Get the code onto the tablet

The container reaches GitHub **directly** (no proxy — the ninja proxy is off and unset):

```bash
# the token is not on the tablet: fetch and merge, but push from the Mac
git -C ~/work/nx2androidX pull --ff-only
```

When the changes are only on the Mac, push the files over adb instead (the container cannot
see `/sdcard` under the same path — it does see `/storage/emulated/0`):

```bash
adb -s <serial> push launcher/settings.py /sdcard/Download/settings.py
adb -s <serial> shell '/data/local/Droidspaces/bin/droidspaces --name=ubuntu26 --user=zfitness run -- \
  bash -lc "cd ~/work/nx2androidX && cp /storage/emulated/0/Download/settings.py launcher/settings.py"'
```

## 3. Build

```bash
adb -s <serial> shell '/data/local/Droidspaces/bin/droidspaces --name=ubuntu26 --user=zfitness run -- \
  bash -lc "cd ~/work/nx2androidX && \
  .venv/bin/python packaging/arm-linux/build_appimage_frozen.py \
    --with-profiles --payload dist/nx2android --python .venv/bin/python"'
```

- `--with-profiles` = the **thick** package (the 201 profiles, ~383M) — for playing here.
  Without it the build is the **thin** distributable (~300M): the profiles' folders are
  dropped, the profile tools stay, and the player imports the release's profiles pack.
- `--label <name>` adds a suffix for a candidate; `--out` writes somewhere else than `dist/`.
- The name is `<version>` + `git describe --tags --long` (+ `-dirty` when tracked files are
  modified) + `-linux-arm64[-with-profiles]`. A `-dirty` name is honest, not a bug: commit
  and rebuild to get a clean one.
- PyInstaller takes ~30s, the engine copy and SquashFS 2–3 minutes; the script verifies by
  **mounting the artifact** (`--appimage-mount`) and checking the profiles count, the
  toolchain and the required pieces. A thin package that carries profiles, or a thick one
  that does not, fails the build.

## 4. Deliver to the DroidDeck desktop

Three places, do not mix them up:

| place | path | who reads it |
|---|---|---|
| the container's desktop | `/home/zfitness/Desktop` | the container session |
| the Android side | `/sdcard/Download` (`noexec`!) | nothing runs from here |
| **the DroidDeck desktop** | `/data/data/com.droiddeck.launcher/files/linuxfs/root/Desktop` | the app's own desktop (uid **10284**) |

`/sdcard` is fuse mounted **noexec** — a binary there cannot run. And the desktop's owner is
not root: the app's processes are **10284:10284** with the label
`u:object_r:app_data_file:s0:c28,c257,c512,c768`. A file adb pushed lands `0:0` with `s0`
and the desktop will not launch it. Copy, then fix owner, label and mode:

```bash
T=<serial>; B=nx2android-<version>-linux-arm64-with-profiles.AppImage
L=/data/data/com.droiddeck.launcher/files/linuxfs

# 1. the container puts it where the Android side can read it
adb -s $T shell '/data/local/Droidspaces/bin/droidspaces --name=ubuntu26 --user=zfitness run -- \
  bash -lc "cd ~/work/nx2androidX/dist && cp -f '"$B"' /storage/emulated/0/Download/ && sync"'

# 2. copy, then put it back in the app's world
adb -s $T shell "set -e; D='$L/root/Desktop'; \
  cp -f /sdcard/Download/$B \$D/$B; \
  chown 10284:10284 \$D/$B; \
  chcon u:object_r:app_data_file:s0:c28,c257,c512,c768 \$D/$B; \
  chmod 755 \$D/$B; \
  ls -lnZ \$D | tail -5; sha256sum \$D/$B"

# 3. the copy must hash like the artifact that was verified
```

Delete the superseded packages on that desktop in the same pass — two or three
same-version files with different names is confusing, and `/data` is usually at 80%+.

## 5. Sanity checks before telling anyone it works

```bash
# what the package has: the porter must be found, Qt must load
D=<the desktop path> ; adb -s $T shell "$D/$B --check"
#   porter:   /tmp/.mount_nx2andXXXXXX     <- anything else means it cannot port
#   qt:       6.12.0 (PySide6 6.12.0)

# the package mounts itself (FUSE, not --appimage-extract)
```

Mount from the **container**, not from the Android shell: an adb shell has no
`fusermount` (`Error: No suitable fusermount binary found on the $PATH`). The desktop
session does have one, which is why the player's double-click works.

To prove the port path end to end, build the host out of the package's own engine copy —
the player's route — with `NX2A_TOOLCHAIN=<mount>/toolchain`: 204 sources, 0 failed, a
`dmhost` linked by clang 18.0.2, asking this machine's glibc version.

## 6. Known state of the tablet (2026-11-29)

- Old mounts pile up in `/tmp/.mount_nx2and*` (each holds ~1.5G while its process lives).
  `pgrep -af appimage` and unmount what nothing is using.
- The desktop may be hijacked into the DroidDeck import chain (nested gamescope, double
  title bar) depending on how an AppImage is opened; the direct chain is `unsquashfs` +
  the native `AppRun`. See the droiddeck-debug skill for the launch chains.
