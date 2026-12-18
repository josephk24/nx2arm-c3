# Crysis 3 Remastered (C3): loading times - investigation notes

Status: **fixed for the main cause: 30.2 s -> 19.8 s** (log 005722, 2026-12-18; `DM_X18_NATIVE`). Much of the time went into the stand-ins for register x18 that our own rewriter adds (log 235145).

- The game marks a load: `nn::oe::SetPerformanceConfiguration` 0x20003 at its start, 0x92220008 at its end. Measured between the two on 2026-12-17: 30.1-30.3 s in 8 loads, 33.7 (with 2.2 s in our
  menu) and 35.6 s in two others.
- WRONG leads of that day: "a fixed wait" (because the time hardly changes) and "Y skips the rest" (log 233933: it does not).
- Log 234432 (patch-c3carica1), second by second: 1-5 s the main thread at 81-92% of a core, 6-10 s it goes up and down (26-98%), 11-26 s `RenderLoadingThread` at 86-98% of a core with about 50 MB/s read,
  27-30 s the end. 938 MB in all. The reads themselves take about 0.1 s of each second: not the storage.
- The frame pace plays no part: asked for 60, the loading screen still ran at 30 (908 frames). `DM_C3_LOADFAST` is gone again.

## Log 235145 (patch-c3carica2): our x18 stubs
- The core is not the problem: both busy threads already run on the fastest one (cpu7, 2841 MHz, nice -10), and three seconds in six kept there made no difference (50-58 MB/s either way). Kernel time is 1-5%.
- 640 samples of the thread that prepares the level's graphics (11-26 s): about 60% at `main+0x3673e00`-`+0x3674c00`. The log gives main's patch area as `patch_off 0x3610000`, so that is not the game's code:
  it is the rewriter's stubs (`tools/patch_nso.py`). About 25% more is at `main+0x1237700`-`+0x123bd00`, the game's code they stand in for (stubs lie in the order of their sites: inferred, main was not read here).
  The main thread spends about 15% of its samples there too.
- Why so slow: each instruction that names x18 becomes a jump to about 11 instructions (`site_plain`: save two registers, find the thread's slot, load x18, the instruction, store it, restore, jump back).
  In a tight loop (unpacking data, a guess) that is most of the work.
- main has 14,656 rewritten places, the SDK 11,864, so play may lose CPU time the same way. Not measured.
- Ways out, cheapest first: (1) when the module is loaded on Android, shorten the stubs: the slot's offset is known then, so the key page's adrp + ldr + add can go, and two sites in a row with the same two spare
  registers can pass x18 on without storing it; (2) in the rewriter, give x18 another register where a function has one free; (3) leave x18 in the code on Android, where the kernel keeps it, and hand
  the host's own x18 (Android's shadow call stack) back at every way into host code. (3) gains the most and risks the most. (2) and (3) need main rewritten, that is a new Port.
- Way back from the measuring patch: patch-c3carica0.

## patch-c3x18 (2026-12-18): x18 in x18 again
- Way (3), but without a new Port: `android/x18_native.h` recognises each stub as the loader maps the module, takes the original instruction out of it and puts it back in the game's code. What cannot be
  understood keeps its stub, which then works on the real x18 too. A module with a stub in an unknown form stays as it was.
- Why the host's x18 needs no handing back: the host is built with `-ffixed-x18` and so is every library for Android; only code with a shadow call stack uses it (`str x30, [x18], #8`). The loaded libraries are
  searched for that push and its pop before the choice, and again a minute later. If one has them, x18 stays in the slot and the plain stubs get 8 words in place of 11 (way 1, without passing x18 on).
  Across a call the game expects nothing of x18, so what a function of the host finds or leaves there does not matter.
- Tested here: the stubs come from the rewriter's own functions and every site gets its instruction back (`tests/test_x18_native.py`; `test_back` also with 300,000 random instructions). NOT tested here: arm64 code
  cannot run in this workspace, and main was not at hand.
- What to look for in the log: `[x18] libraries: ...`, `[x18] main: N of M places run the game's own instruction again`, then the `[c3load]` total (30.2 s before) and where its samples are.
- Way back: patch-c3x18no (the same file with `X18_NATIVE_DEFAULT 0`), or `DM_X18_NATIVE=0` in env.txt.
- First run on the phone (log of 2026-12-18, 00:25): the patch works: 0 libraries with a shadow call stack (386 looked at, 370 ms), all 26,255 places put back in main, sdk and nro0, the level loads and plays, no crash.
  **The time says nothing yet:** 35.8 s (the first load 6.4 s in place of 2.6-3.0), but the phone had fewer than 8 cores online ("prewarm ... on 2 threads", 3 in every log before) and copied memory at
  18 GB/s in place of 42-45. Why is not in the log (heat or a low battery, a guess). `[c3load]` was off as well. To be measured again with all cores on, with patch-c3carica2.
- **Log 005722 (phone charged, 8 cores, patch-c3x18 + patch-c3carica2): 19.8 s** for the same 938 MB, one load. The thread that prepares the level's graphics reads 126-148 MB/s in place of 50-58 and is done in
  about 7 s in place of 15. No crash, and still no shadow call stack a minute on.
- What is left: that thread still works mostly at `main+0x123af00` (the game's own unpacking, presumably); the main thread 45.8% in a libc sleep or wait, 13.6% reading the clock. Not looked into. Whether play gained CPU time is not measured.
- patch-c3carica3 (2026-12-18): `[c3load]` no longer keeps threads on the fastest cores (it changed nothing) and says, for each second, where the main thread and the busiest other one were and which of the
  game's functions called them there: to tell waiting from work in the 19.8 s left. Seconds 15-16 of log 005722 are one busy main thread without a read, 4 and 18-19 almost no work at all.
- 2026-12-18: the two Crysis games share this source tree on the phone, and a change for one must not reach the other (the player's rule). x18 in place, the rounded uniform buffers (`DM_VK_UBO_ROUND`) and the
  loading log are now on by default only for title 0100CD3010AE2000. Patches force a build by deleting `libdmhost.so`, no longer `build.json`, which holds the RomFS path the APK export needs.
