# Crysis Remastered (Crysis 1, 0100E66010ADE000)

Notes for Crysis 1 only. Crysis 3 is in `docs/c3/`. This branch (`crysis1`) starts from the Crysis 3 branch because both games use the same runtime sources. Patches for the phone and the notes in Italian: josephk24/gamehub, branch `nxbridge`, `crysis1/`.

## Rule: the two games must not affect each other
Every change of the runtime made for Crysis 1 is compiled only for it: `#if DM_GAME_PROGRAM_ID == 0x0100E66010ADE000ull`, the other branch being the code as it was. Each file must also build beside
the Crysis 3 branch's version of the others (the phone has one source tree, and a patch replaces single files). Check: preprocess the changed files with a Crysis 3 profile header before and after; the
output has to be the same (done for `gfx_vk_core.c` and `gfx_vk_exec.c` on 2026-12-18).

## State, 2026-12-18 (log of 01:25)
- The level shows: terrain, rocks, plants, far islands. 8 minutes of play, no crash, no skipped draw, about 30 fps with the game's own nx.cfg.
- That run had `patch-c1vis1`. `patch-c1vis2` holds the same two fixes, for this title only; not run on the phone yet.

## What was wrong
- **Objects and terrain appeared only from close by**: the occlusion reports. The game reads the samples-passed counter before and after each box (hundreds in a row over its 288x180 depth) and takes
  the difference. The Android host always wrote 2^20, so every difference was 0, "hidden". `gfx_vk_core.c` (completion_main) now writes a growing count: every query says "visible".
  Nothing is really counted, so the game draws more than on a Switch (2,400-6,600 draws a frame).
- **Faces culled the wrong way**: `DM_VK_FRONT=2` in env.txt (the game's front face is clockwise).
- **Quad grids over 65536 quads were cut**: `QUAD_MAX` is now 131072 (the game draws one of 81000 in its first outdoor scene).

## Settings in env.txt that go with it
`DM_VK_ORDER_KEEP=0`, `DM_VK_CB_DRAWS=0`, `DM_VK_ASYNC_PIPE=0`, `DM_VK_C2_FAST=1`, `DM_VK_MT_REPLAY=1`, `DM_VK_FRONT=2`, `DM_GPU_TURBO=1`, `DM_VK_NAN_SANITIZE=1`, `DM_C3_QVP=1`, `DM_VK_UBO_ROUND=1`,
and the Crysis 3 controls turned off (`DM_C3_HUB=0`, `DM_C3_CTX=0`, `DM_C3_HUD=0`, `DM_C3_GONE=...`). A Port writes env.txt anew: apply the patch again.

## Open
- The sea's surface from above: missing at 01:07, not checked since the occlusion fix.
- Flashes: seen at 01:04 with `DM_VK_UBO_ROUND=0`; not checked since it is on again.
- Replay costs more after about 4 minutes of play (8-10 ms, then 14-15 for the same draw count): heat is the likely cause, not measured.
- 20:9, touch controls of its own.

## Rebuilding
The app rebuilds only when the runtime is incomplete or the player asks for it. A patch forces it by deleting `files/runtimes/0100e66010ade000/libdmhost.so`; never `build.json`, which holds the RomFS
path the APK export needs. A changed offset in the log line `window builder present interval 1 (from libdmhost.so+0x...)` shows that a new runtime runs.
