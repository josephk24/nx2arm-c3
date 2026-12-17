# Crysis 3 Remastered (C3): black flash in menus - investigation notes

Status: **solved on 2026-12-17.** Cause found in log 140616, fixed by `DM_VK_UBO_ROUND` (on by default), confirmed on the phone with patch-c3lampi1 (log 142557): no flash left in the menus, and
the player sees none in play either. The older sections are kept as they were written, so nobody
repeats the dead ends; where they say "the data is identical", only the first 48 bytes of the constants were compared, and not how many bytes the game had given.

## Cause and fix (2026-12-17, log 140616)
- The game gives some blocks of constants a smaller size than the shader reads. The vertex shader of the menus' videos gets 0x80 bytes as a rule, 0x50 once (enough: the picture was whole), and now
  and then 0x40 or 0x10. We bound exactly the size given, Vulkan stops there, the rest did not reach the shader, and that video was missing for the frame.
- 389 presents with videos were measured (`[c3vd]`: the size bound and the light). 34 had a vertex range of 0x40 or 0x10: in all 34 the light fell by what that video gives (jungle 49 of 59, glass 6,
  both 57, less while they fade in). The other 355 had the light they should, within 1.0. No exception either way. (The fragment shader's 71 ranges of 0x40 did no harm: it seems to read no further.)
- The size goes with the block of memory, not with the data: 289 of 290 addresses kept one size in the run, whatever was drawn from them (`700ae97a00` always 0x10, `700ae90900` always 0x40). So the game
  seems to take any free block and keep the size of an earlier use (inferred). That explains what looked odd: the same dark presents in every run (the blocks go round in the same order), many
  flashes after a level and hardly any before it (the level leaves many small blocks), every driver alike, and nothing odd in the calls, textures or first constants.
- Every address is on a 256-byte boundary, so the rest of those 256 bytes belongs to the block. `ubo_extent` (`gfx_vk_exec_descriptors.inc`) now binds to the end of the 256 bytes the size ends in.
  On a Switch the same data gives no flash, so its GPU must read past these sizes too (inferred, not checked on one).
- It is not about menus: any draw of the game whose constants came in such a block lost the end of them for a frame.
- Not changed: handles and addresses the CPU reads out of uniform buffers (`ubo_word`, `uniform_ready`) still stop at the size given; nothing points at them in this game.
- Tests: `tests/test_vk_ubo_extent.py` (the production code: sizes, chunk and pool ends, deferred updates, the switch off).
- patch-c3lampi1: the fix, `DM_C3_DRVTEST` off again, and `DM_C3_FADELOG` for the first 900 presents with videos only, then it costs nothing. Its line to read: `videos given short constants` must go up
  (the game still gives them) with `flashes 0`. If a flash is left, its block compares the videos' vertex constants to 0x50, the part that was cut off included: other bytes there = the game
  did not write them either, and the idea above is wrong. Way back: patch-c3lampi0 (the size as given, both logs off).
- Files that go together: `gfx_vk_c3_fade.inc` uses `ubo_extent`, so a patch that carries it must carry `gfx_vk_exec_descriptors.inc` too. patch-c3modi0 and patch-c3modi1 still fit (they leave the fix in place).
- Confirmed, so `gfx_vk_c3_drv.c`, `gfx_vk_c3_drvtest.inc` and `gfx_vk_zc_coherent.inc` (tests of dead leads) can go.

## Symptom
Short dark frames ("flashes") in menus and on the start screen. They show on 8 different Vulkan drivers.

## Findings (the first ones; the conclusion "GPU-side" was wrong)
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

## 2026-12-17, log 104906 (patch-c3video1, start screen, 12 s): the videos are right, so the DRAW fails
- 4 flashes in 252 presents: 74 and 84 (light 58 > 10: the background video missing), 125 and 199 (59 > 53: the wet glass missing). None held back by `DM_C3_VIDHOLD`.
- In every dark frame all six video planes hold the right picture in the game's memory at the replay, in the same memory once the GPU is done, and in the image on the GPU
  (mean, darkest and brightest of 576 samples equal). The "black decoded frame" idea of log 104426 is WRONG; `DM_C3_VIDHOLD` and the plane measures are removed.
- The game makes the same NVN calls in a dark frame as in its neighbours (558 / 573 / 587 calls, the difference is the video copies). Constants come from CPU writes into mapped
  pools (no UpdateUniformBuffer), not rewritten before the GPU is done.
- So one draw of about 34 fails with the same CPU-side data. Which one fails differs (video or glass); a failing text draw would be too small to count. ("At random", written here first, is WRONG: see log 111522.)

## Lead, DEAD (log 111522): the GPU may not see what is still in the CPU's caches (patch-c3cache1)
- Pools are zero-copy: one memory, cached for the CPU (this phone: 39.8 GB/s reads). `zc_flush` (clean the CPU cache before each submission) is on for Mali only; the note "coherent on Adreno"
  comes from one tablet with an Adreno 830 (probes/vkzc.c, RESEARCH.md).
- Turnip imports a dma-buf with KGSL flags 0 (Mesa tu_kgsl.c kgsl_bo_init_dmabuf): no cache mode and no IOCOHERENT asked. If the kernel then maps it non-coherent, the GPU reads what memory
  held before for any cache line not written back yet. Every driver tried here that ran the game was a Turnip, which would be why none helped. The same fault on Mali: "the screen flickers, the video worse".
- NOT proven on this phone. patch-c3cache1 measures it at start-up and says so in the log (`gfx_vk_zc_coherent.inc`):
  - `[zcc] 1.` lines the GPU read as they were BEFORE the CPU's write, as the driver imports the memory; `2.` the same imported IO-coherent; `3.` cleaned by the CPU; then `[zcc] verdict`.
  - stale in 1 and clean in 2: every pool is imported IO-coherent (no cost per frame). Stale in 2 as well: `zc_flush`. Nothing stale in 1: nothing is changed and the lead is dead.
- `[c3fade]` now also has the GPU copy each draw's constants, vertices and indices out of the game's memory right after their pass, and compares ("the GPU read OTHER bytes"); it
  records the draw's scissor, stencil, blend constants, sampler, count and index data as well. "nothing stands out" = all of that is the same: look at the rasterizer (LRZ, binning, occlusion queries) next.
- Every 150 presents a line counts presents watched, flashes, and data the GPU read differently: use it to compare runs, not the eye (one clean run has been luck before).
- Files: `gfx_vk_core.c`, `gfx_vk_zc_coherent.inc`, `gfx_vk_ioctl_hook.c` (new), `gfx_vk_c3_fade.inc`, `gfx_vk_exec_draws.inc` (includes it now), `gfx_vk_exec_passes.inc`, `gfx_vk_exec_xfb.inc`,
  `gfx_vk_present.c`; `gfx_vk_exec.c` and `gfx_vk_exec_copies.inc` are back as of bb9c12b. `gfx_vk_present.c` may travel alone in a patch again (its c3_fade_* calls are weak).
- Way back: patch-c3cache0 (two files, both defaults 0). patch-c3fade0 and patch-c3video0 do not fit any more.
- Checked here: the hook on a real library with a read-only GOT (tests/test_vk_ioctl_hook.py), the measure against a simulated kernel and GPU in 8 cases, the log on made-up frames, the
  Vulkan test suite as before. Run on the phone: log 111522, below.

## 2026-12-17, log 111522 (patch-c3cache1): the cache lead is dead, and the flashes are NOT random
- `[zcc] 1.`: the driver asks no flag, the kernel gives 0x8c140080 (IO-coherent): 0 of 8192 lines stale, 0 of 4096 after 8 ms. In the watched screens the GPU read 206,299 pieces of data
  (constants, vertices, indices): 0 were not what the game had written, 0 were written again too early. Nothing to fix there; `ZCC_DEFAULT` is 0 again.
- After a level the dark presents of two runs fall at the same offsets with the same light, though the menu opened at present 3164 in one (104426) and 1890 in the other (111522):
  `+0 +4 +8 +10 +14 +20 +26 +39 +49 +62` in both (104426 ends there), then `+91 +98 +114 +116 +121 +133 +136 +144 +147 +149` in 111522: 20 in the first 150 presents.
- The light tells which draw is lost. Once the menu has faded in: 59 all there, 53 the wet glass missing, 10 the jungle missing, 1.5 both. Before the glass starts (the first 30 presents or so) 1.5 = the jungle missing.
- So no race, no other process, no heat: those do not repeat to the present. Nothing points at an effect of the game's own either: it makes the same calls with the same data, the video planes were right (104906),
  and in flash 9 of 104426 not one word of the jungle draw's 128 bytes of constants stood out.
  Every watched present is read back with the GPU idle, so frames do not overlap either.
- The same menu has no flash at all before the level (250 presents of 104426), and the start screen has one at present 13 or none, or four in 250 (104906): what decides it seems to depend on what came before.

## Lead, DEAD (log 140616): the driver's own choice per pass (patch-c3modi1)
- What is left is state a draw's inputs do not show. Turnip keeps two: for each render pass it picks tile memory (gmem, with a binning pass that decides which draws touch which tile) or
  plain memory (sysmem) from what the same pass did before (`tu_autotune`), and it keeps a low-resolution depth (LRZ) that rejects draws. A lost draw makes the pass look lighter, the next
  choice flips back: single dark frames, the same in every run, and the old finding here (one dark frame every 6 presents, always the same ring image, every 2nd visit) would be that loop.
  Every driver tried that ran the game was a Turnip. NOT proven.
- `TU_DEBUG=sysmem` was tried before ("inconsistent results"), but judged by eye and with nothing to compare; `nolrz` never was. Now there is a measure: 20 flashes in 150 presents after a level.
- patch-c3modi1 (`DM_C3_DRVTEST`, `gfx_vk_c3_drv.c` + `gfx_vk_c3_drvtest.inc`): Turnip re-reads its flags from a file while it runs (`TU_DEBUG_FILE`, Mesa docs/drivers/freedreno.rst), so one run compares the modes:
  the game as always, loading screens in `sysmem`, the menu's first 150 presents in `sysmem,nolrz`, then 10 modes of 60 presents each, twice (dark presents are not shown meanwhile), then `sysmem,nolrz` for good.
  About a minute in the menu.
- How to read it: `[c3mode]` a line per turn (flashes, the light of each present, GPU time). Opening clean = the lead is right, and the turns say which part (gmem against gmem,nobin, nolrz, ...): then keep the
  cheapest cure, in the menu or everywhere. Opening with the same 20 = the driver's modes do not matter: compare dark and good presents in `[c3vd]` (addresses, offsets, sets, pipeline of the two videos' draws).
  `[c3drv]` = what the driver says and which switches its library knows; a driver without `TU_DEBUG_FILE` stays in `sysmem` for the whole run, the game included.
- Way back: patch-c3modi0 (two files, both switches off).
- Checked here: the turns against a made-up driver that watches the file, in 5 cases (gmem at fault, every gmem frame lost, modes without effect, a driver that does not listen); the Vulkan test suite as before. NOT run on the phone yet.

## 2026-12-17, log 140616 (patch-c3modi1): the driver lead is dead, the cause is in `[c3vd]`
- Flashes in N presents. Start screen, `sysmem,nolrz`: 1 in 150, at present 13 as always. The menu after the level opened in `sysmem,nolrz` too: 17 in 150. Then 60 presents each: gmem 7, sysmem 12, gmem,nobin 7,
  nolrz 9, gmem,nolrz 9, sysmem,flushall,syncdraw 3, gmem,flushall,syncdraw 7, the driver's own choice with our bind and descriptor caches off 8. No mode cures it, so tile memory, binning, LRZ, missing
  synchronisation and our caches are out. (The player left before the last mode and the second round.)
- The test had a flaw: `TU_DEBUG` held `sysmem` from the start, and the driver says that such a flag cannot be changed later, so the "gmem" turns ran in sysmem as well. It does not save the lead (the flashes
  were there in sysmem), but for another test of this kind: no runtime flag in `TU_DEBUG`, only in the file.
- The dark presents after the level, a third time: first at 1653, then all 20 offsets of 111522 (`+0 +4 +8 +10 +14 +20 +26 +39 +49 +62 +91 +98 +114 +116 +121 +133 +136 +144 +147 +149`), in another mode of the driver.
  Three more (+27 +50 +103) used a block given as 0x10 bytes, and three (+37 +44 +45) a short block for the glass while it faded in, too faint for the old count.

## 2026-12-17, log 142557 (patch-c3lampi1): confirmed
- 0 flashes: 81 presents of the start screen and about 200 of the menu after a level (it opened at present 1629), where every run before had 20 in the first 150.
- The game still gave short vertex constants, 12 times in the first 150 presents watched, and the picture was whole each time: the part that was cut off does hold the right data.
- The three `[c3black]` lines at 1629-1631 are the menu fading in (light 1.8, 3.9, 5.5), not flashes.
- In play nothing is measured (the log watches screens of few draws): that the flashes are gone there too is what the player saw.
