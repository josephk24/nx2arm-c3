# nx2Arm — Agent Guide

> The authoritative context for AI agents in this repository; `CLAUDE.md` only points here.
> **The primary product is the Android phone app (APK); ARM Linux is a parallel second line.**
> This file defines roles, boundaries and routing. Load operational details from the owning Skill on demand; do not preload the whole platform history.

## 0. Choose the environment by task

| Task | Default environment |
|---|---|
| Android app, APK, shared core and code review | **Mac main checkout** |
| ARM Linux launcher, Linux host, container porting, AppImage and Linux on-device validation | **The tablet's Droidspaces container**: edit, build and test there; do not repeatedly sync sources from the Mac |
| DroidDeck desktop / Steam Big Picture / user-facing run validation | The tablet's **DroidDeck session tree**, which is not the Droidspaces container |
| Upstream Apple/iOS material | Engine reference only, not this product's direction |

- Droidspaces container: `ubuntu26`, a full ARM64 Ubuntu; the container checkout is `~/work/nx2androidX`.
- DroidDeck session tree: the user's desktop and Steam environment, with its own uid, SELinux labels and data paths.
- The Mac no longer runs the Linux loop of "edit a little, transfer to the tablet, verify". ADB is only for host-side evidence or UI operations that still need it.
- Library and work trees do not automatically interoperate between the two lines; absolute paths cannot be copied across.

### Load the owning Skill first

| Task | Read first |
|---|---|
| Add a game profile or change the shared core | `.claude/skills/nx2android-dev/SKILL.md` |
| Android on-device debugging, frame rates and live validation | `.claude/skills/switch-android-port/SKILL.md` |
| Droidspaces container development, builds and file transfer | `.claude/skills/droidspaces/SKILL.md` |
| DroidDeck GUI deployment / GUI port walkthrough | `.claude/skills/nx2a-tablet-gui/SKILL.md`, `.claude/skills/nx2a-tablet-port/SKILL.md` |
| DroidDeck platform pitfalls, dual uid and AppImage launch chains | `.claude/skills/droiddeck-debug/SKILL.md` |
| **Build, verify and deliver the ARM64 AppImage** | **`.claude/skills/nx2android-appimage/SKILL.md`** |
| Release | `.claude/skills/nx2android-release/SKILL.md` |
| Contribute a port (a pull request to this repository) | The matching `nx2android-case-pr` Skill |
| Give a port back upstream (optional feedback channel) / sync upstream | The matching `nx2android-upstream-pr` / `nx2android-upstream-sync` Skill |

## 1. Project identity and layout

Lineage: `shirai91/nx2android` desktop porting tool → this fork moves porting and execution into the Android app; the engine comes from `seedds/nxnative` (Apple route), forked in `nxnative/`. There is no "PC version of nx2Arm" roadmap.

| Path | This fork's responsibility |
|---|---|
| `android/` | Gradle + Kotlin phone app, product body |
| `nxnative/dm/android/` | Android Vulkan/Horizon/input/overlay, product body |
| `nxnative/dm/games/<title ID>/` | Game profiles; `android.tsv` is the Android key |
| `porter/` | Shared port pipeline (on the phone it runs from the payload's `files/tool/`, read-only locally: a game's fixes live in `files/configs/<title ID>--<label>/` build-config folders) |
| `phone_tools/` | Small tools shipped with the phone payload (they land in the tool tree's `tools/` on the phone) |
| `launcher/` | ARM Linux graphical launcher (PySide6/Qt), calling `porter.phone_cli` rather than duplicating the pipeline |
| `nxnative/dm/linux/` | ARM Linux SDL3/Vulkan front end sharing the host core with Android |
| `nxnative/dm/menu/` | Own shared pause menu; see the corresponding openspec change for Android migration state |
| `packaging/` | APK package (`android-apk/`), ARM Linux AppImage line (`arm-linux/`), the upstream desktop app's player guide (`INSTALL.md`) |
| `nxnative/dm/ios/` and other upstream material | Upstream heritage; this fork does not develop it |

## 2. Common build and validation entry points

### Mac: Android

```sh
bash packaging/android-apk/build_apk.sh [debug|release]  # APK; downloaded payload cache is not committed
python -m porter tools --download                        # missing toolchains, about 1 GB
```

- Rebuild the host/shaders: `nxnative/dm/android/build.py`.
- The device is in `devtools/device.json`; prefer `tools/platform-tools/adb`, or `~/Library/Android/sdk/platform-tools/adb` when present.
- CI `.github/workflows/android-apk.yml` is triggered only by tags or manually; pushing a branch builds nothing.

### Tablet Droidspaces: ARM Linux

Develop directly in the container. Prefer `git pull --ff-only` to obtain pushed state; keep local edits, branches and commits in the container while the Mac continues Android work. See the `droidspaces` Skill for commands, the FUSE bridge and executable-bit pitfalls.

```sh
# Common entry inside the container
cd ~/work/nx2androidX
python3 -m unittest discover tests                  # release gates follow the owning Skill; daily work starts with relevant tests
```

If the Mac must drive the container, resolve the adb serial first and use `droidspaces ... run -- /bin/bash -c '<whole command>'`; do not hand pipes and semicolons directly to the Android shell.

### Tablet Droidspaces: AppImage

**Do not build the ARM64 AppImage on the Mac.** The PyInstaller bootloader, wheels and ELF are native aarch64, so there is no cross build. Read the `nx2android-appimage` Skill first: it covers prerequisites, thin/full variants, real FUSE validation, desktop delivery and uid/SELinux rules.

```sh
cd ~/work/nx2androidX
# Full package; omit --with-profiles for the thin distributable
.venv/bin/python packaging/arm-linux/build_appimage_frozen.py \
  --with-profiles --payload dist/nx2arm --python .venv/bin/python
```

- The old `build_appimage.py` and the frozen `build_appimage_frozen.py` chains are bounded by `packaging/arm-linux/README.md` and the Skill; do not claim universal self-containment yourself.
- The AppImage is the second release asset: `arm-linux-appimage.yml` builds it on a tag and attaches it to the same release, allowed to fail without blocking the APK (the formal artifact).
- Linux games run with the system's loader/libc/SDL3/Vulkan; the compile sysroot never enters the game's global `LD_LIBRARY_PATH`.
- The RomFS work folder is a persistent runtime resource, not a disposable cache. A failed rebuild must preserve the old pack, referenced resources, saves and settings.

## 3. Release: rules and procedure are separate

Step-by-step commands, checks and incident history are in the `nx2android-release` Skill. These are the rules to always know:

- The base version is in `porter/__init__.py`; the tag is `v<base>-alphaNN` or `v<base>`; the app's `versionName` is in `android/app/build.gradle.kts` and matches the tag without `v`.
- **Only a tag triggers a build.** Re-pushing the tag rebuilds; artifacts come from the tag's commit. `gh release create ... --verify-tag --prerelease` carries no zip.
- Every `gh` command uses `--repo zFitness/nx2androidX`; `.claude/hooks/release_guard.py` blocks invalid release operations.
- Pre-releases use GitHub pre-release. Making an alpha current requires removing the pre-release mark and may also require explicit `make_latest=true`; verify the result instead of relying on memory.
- When returning a release to draft and publishing again, explicitly keep `--prerelease=true` in both steps, or formal-release players receive the alpha.
- Release assets are the APK, the game profiles package and the ARM64 AppImage (built by `arm-linux-appimage.yml` on the same tag, non-blocking); this fork builds no desktop bundle (the desktop player is the upstream project's).
- Notes are bilingual and include `Community ports`; generate the list from `devtools/release_contributors.py` and the profile credits.
- A release tests only games it adds or fixes; new problems in older games go to later patch releases.
- The QQ announcement is optional, tolerant per group and never decides release success; netdisk publishing is triggered by a release or manually by the maintainer, not by pushing the tag. See the workflow and `devtools/netdisk/`.

## 4. Hard constraints

- **Game files and debugging artifacts live only in the main checkout's `.gamedump/<App>/`**. Use hard links for NSP/NSZ/XCI, never copies. The same rule applies to a worktree's `.gamedump`; do not port in session temp folders.
- Before deleting dumps, confirm every file has at least two hard links; ask the user before deleting a unique copy. At session end, report remaining `.gamedump` folders or directories over 1 GB and why they remain.
- `prod.keys` and game files never enter the repository or chat; print key names only.
- `tools/` (NDK, .NET, platform-tools, prod.keys) lives only in the main checkout. **Never create any link to `tools/` inside a worktree**; before deleting a worktree, remove each link itself (without `-r`), then remove the worktree.
- After merging a branch, clean the worktree and delete the merged branch with `git branch -d`.
- Prefer general core rules; game differences belong in profiles, not game branches in core code.
- Engine copies on phones/tablets are not version-controlled. Changes must land in this repository's branch; device-side fixes by subagents keep their diff in that case's `gamespec/<title ID>/files/`.
- Porting changes require on-device live evidence, screenshots or frame-rate data; compilation success is not validation.
- Commit only when asked, with the checkout's own git identity and Conventional Commits checked by `.githooks/commit-msg`.
- Do not overwrite, revert or casually commit another session's or the user's uncommitted work; read `git status` and diffs first.

## 5. Tool and token discipline

- At task start, read this file and the owning Skill only; do not preload every Skill, release log or `my-docs/` file.
- For unknown structure, send an explore Agent first; the main Agent does not repeat its repository-wide search. Changes belong to the owning Agent; a read-only explore Agent must not write files.
- Use glob/grep to locate, then read relevant sections; do not replace targeted reads with whole-repository dumps, full progress logs or huge diffs.
- For daily work, run tests covering the change first; before committing, run the full gates required by the owning Skill rather than treating full tests as the default for every small edit.
- Before building, read the existing script and arguments instead of inventing a parallel packaging chain; after on-device deployment, record the actual build identity and evidence.
- Read `my-docs/` only when historical root causes are needed, keeping their original context; guidance comes from Skills, SPEC and packaging documents.
- Replies list changed paths, tests and unverified items clearly; never present inference as fact.

## 6. Language

- All external artifacts are in English: READMEs, docs, code comments, logs, errors, commit messages and script output.
- Log lines for unimplemented or clearly wrong behavior start with `[RED] `.
- Write escapes for non-ASCII text that must match a game's own data, not the characters themselves.
- Requirements and task records are written in Chinese.

## 7. Documentation index

| Topic | Single source |
|---|---|
| Layering and directory contracts | `docs/ARCHITECTURE.md` |
| Running, testing and committing from the repository | `docs/DEVELOPMENT_GUIDE.md` |
| Game progress | `docs/PORT_CHECKLIST.md`, `docs/PORT_STATUS.md` |
| Upstream profiles and profiles package | `docs/UPSTREAM_PROFILES.md`, `porter/profiles_layer.py`, `devtools/profiles_zip.py` |
| ARM Linux player usage and shape | `launcher/README.md`, `launcher/SPEC.md` |
| ARM Linux development loop (container, checkout-run launcher) | `docs/ARM_LINUX_DEVELOPMENT.md` |
| AppImage baseline and chain boundary | `packaging/arm-linux/README.md` + the `nx2android-appimage` Skill |
| Historical investigations, including the armlinux column | `my-docs/`, not the default guide |
| Upstream Apple engine material | `nxnative/AGENTS.md`, `nxnative/docs/agents/` |

## 8. Anti-drift rules

- Change functionality and its contract documents together: when touching `launcher/`, `nxnative/dm/linux|menu/` or `packaging/arm-linux/`, update the corresponding parts of `launcher/SPEC.md`, `packaging/arm-linux/README.md` and `docs/ARCHITECTURE.md` in the same round.
- Acceptance criteria go into `openspec/changes/<change>/tasks.md`, not into AGENTS.
- AGENTS records stable conclusions only; menu progress, freshly built packages and the current Latest release are transient and belong in change/tasks or checked sources.
- Each fact is written once and linked from elsewhere with one sentence; do not duplicate it.
- "Supported/verified" requires an implementation location or build/test record. Code existing, compiling and passing on device are three different kinds of evidence.
- Use generated or checked values for volatile numbers: game counts come from `python3 docs/gen_tables.py`; versions and release state are checked from code and `gh release view`.
