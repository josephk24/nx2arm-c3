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
- Sync problems, feedback loops (FBFIX), dynamic resolution, textures, UBO data, DM_VK_MT_REPLAY, present interval (frame pacing).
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

## Main menu after leaving a level (2026-12-15, logs 193509 / 193952, videos 305357 / 305358)
- Single dark frames every 0.2-1 s. Two independent kinds: the background video goes black (only the rain-on-glass layer left), or the glass layer goes missing.
- `[c3b2t]`: both menu videos (Y 1280x720 + U/V 640x360 each, ~25 frames/s) get their copies; the copied source is not zero (2 zero samples in 1680); no clear on the video images; one image per plane.
- The menu presents at 60/s with a constant 50-51 draws, also on dark frames. `DM_VK_MT_REPLAY=0` still flashes.
- Next: log which texture the video quad samples on each present (bind of the 6 video images), to see whether a dark frame samples another texture.

## Return points for the HUD work (2026-12-17)
- Before the HUD changes of 17/12: patch-c3hudright1 (the phone's state at 09:00, same files as this branch's first commit).
- Each later patch (hudcol1, hudbar1-4, edbasso1, tab1, mappa1-3) is one commit on this branch.

## 2026-12-17 (log 102329, video 305493: dark frames every ~0.2 s at 8.9-10.0 s, then none)
- `[c3vid]`: both menu videos' Y planes (and U/V) are sampled on EVERY present, dark ones included. So the video is drawn, from its own images, whose copied data is not zero.
- With the earlier note (dark frame: CPU data identical except a fade value), the fade value is the lead: it comes from the game, so the darkening is decided CPU-side, likely from frame timing (video/fade driven by time).
- Test: patch-c3ritmo1 (no DM_PRESENT_INTERVAL=display: presents follow the game's own interval), DM_C3_FLASHLOG=1 for the gaps.
- Result (10:26): still flashing with the game's own present interval. Frame pacing (DM_PRESENT_INTERVAL) is ruled out; it had been tried before too: do not repeat.

## 2026-12-17, next test: `[c3fade]` (patch-c3fade1)
- Why: the fade value was only seen by hand, and the earlier "CPU data identical" was never tied to a measured dark frame. `DM_C3_FADELOG=1` (`gfx_vk_c3_fade.inc`) measures every
  present of a screen of up to 96 draws and, for a present darker than the ones beside it, lists only what stands out: constants (shader, register, byte, before>dark>after),
  first vertices, textures, pipeline state, constants rewritten after the replay, and when the video planes were copied.
- patch-c3fade1 is the same code with `C3_FADELOG_DEFAULT` 1, so env.txt stays as it is. Way back: patch-c3fade0 (the log off again, one file).
- From c495c72 on, `gfx_vk_present.c` needs `gfx_vk_exec.c`, `gfx_vk_exec_draws.inc`, `gfx_vk_exec_copies.inc` and `gfx_vk_c3_fade.inc` of the same branch state: a patch (HUD ones too) that
  carries `gfx_vk_present.c` to a phone without patch-c3fade1 must carry all five, or the link fails (`c3_fade_want`). Do not use patch-c3fade1-indietro: it puts older shared files back.
- How to read it: a word marked `!` on the video's draw = the value to hold constant next. "changed after the replay" only in the dark frame = a race on the constants.
  "nothing stands out" = the data is the same and the cause is on the GPU side. No flash found while the video shows some = the read-back hides them or the picture is dark later.
- Checked: syntax against the Vulkan headers, the comparison on made-up frames. NOT run on the phone yet.

## 2026-12-17, log 104426 (patch-c3fade1, main menu after leaving a level): 10 flashes measured in 3164-3226
- Kind 1 (3164, 3168, 3172, 3174, 3178, 3184, 3190, 3203): light down to 1.3-3.5, the background video black. Kind 2 (3213, 3226): a 6-8% dip.
- The video's own draw (vs e06673ee4b77da43, fs f486c0f75eb48010): the first 48 bytes of its constants, its textures, viewport and pipeline state are the SAME in the dark frame,
  and no constant changed after the replay. So the fade value is not what darkens it; the "fade" differences are bytes past the shader's data (the bound range runs on into other draws' blocks).
- In all 8 dark frames of kind 1 the background's three planes had been copied in that very present. (Weak by itself: at 30 presents/s most presents have a copy.)
- Hole in the 15/12 evidence: "the copied source is not zero" does not exclude black. Black video is luma 16, chroma 128: a fully black decoded frame has no zero byte.
- Next: patch-c3video1. Measures each plane in the game's memory (at the replay and after the GPU's work) and on the GPU, and holds back a flat plane that follows a picture
  (`DM_C3_VIDHOLD`, up to 3 copies). Game's bytes flat = the black comes from the decoder/the game's CPU side. Bytes good, GPU image black = the copy. Both good = the draw.
- Way back: patch-c3video0 (one file, both switches off). patch-c3fade0 no longer fits the other four files (link error). Not run on the phone yet.
