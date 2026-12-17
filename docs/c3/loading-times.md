# Crysis 3 Remastered (C3): loading times - investigation notes

Status: **open.** A level takes about 30 s to load. It is work of one thread at a time, not a wait (log 234432).

- The game marks a load: `nn::oe::SetPerformanceConfiguration` 0x20003 at its start, 0x92220008 at its end. Measured between the two on 2026-12-17: 30.1-30.3 s in 8 loads, 33.7 (with 2.2 s in our
  menu) and 35.6 s in two others.
- WRONG leads of that day: "a fixed wait" (because the time hardly changes) and "Y skips the rest" (log 233933: it does not).
- Log 234432 (patch-c3carica1), second by second: 1-5 s the main thread at 81-92% of a core, 6-10 s it goes up and down (26-98%), 11-26 s `RenderLoadingThread` at 86-98% of a core with about 50 MB/s read,
  27-30 s the end. 938 MB in all. The reads themselves take about 0.1 s of each second: not the storage.
- The frame pace plays no part: asked for 60, the loading screen still ran at 30 (908 frames). `DM_C3_LOADFAST` is gone again.
- Open: what that thread does (unpacking, or work of ours beneath it), and whether it runs on a slow core. patch-c3carica2 (`DM_C3_LOADLOG`) logs its cores, their clock, user and kernel time, where its
  time goes, and keeps it to the fastest cores three seconds in six to compare the MB/s. Way back: patch-c3carica0.
