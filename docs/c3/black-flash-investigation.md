# Crysis 3 Remastered (C3): black flash in menus - investigation notes

Status: **open, root cause not found.** Recorded so nobody repeats the dead ends.

## Symptom
Short dark frames ("flashes") in menus and on the start screen. They show on 8 different Vulkan drivers.

## Findings
- Periodic: one dark frame every 6 presents. It is one 30-draw pass that writes the same ring image
  (3 ring images, each visited every 2nd time).
- CPU-side data of a dark frame and a good frame is identical (commands, constants, textures, UBO data);
  only a fade value differs. So the cause is GPU-side.

## Ruled out
- Sync problems, feedback loops (FBFIX), dynamic resolution, textures, UBO data.
- UBWC / sysmem: `TU_DEBUG=noubwc`, `sysmem`, and both together gave inconsistent results (one clean run was luck).
- Driver: 8 different drivers all flash.

## Not tried
- Forcing a full clear of the ring image before that pass.
- Replacing the fade value with a constant to see whether the flash follows it.

## Related HUD work (same branch)
- `DM_C3_HUDSHIFT=<vs>,<fs>,<dx>,<dy>[,<draw idx>[,<scale>]]` moves/scales the game's own minimap draw
  (`f21fbe29,3e352a32`, draw 0) by changing its viewport in `gfx_vk_exec_draws.inc`.
  Known issue: the game's HUD can flash for fractions of a second in menus while this is active.
- `DM_C3_HUD_FLAT` straight white bars beside the gear; `DM_C3_HUD_HP=1` shows the health bar (off by default).
- `DM_C3_B2TLOG` is a diagnostic present log; leave it off, it writes thousands of lines.
