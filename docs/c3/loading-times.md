# Crysis 3 Remastered (C3): loading times - investigation notes

Status: **open.** A level takes about 30 s to load.

- The game marks a load: `nn::oe::SetPerformanceConfiguration` 0x20003 at its start, 0x92220008 at its end. Measured between the two on 2026-12-17: 30.1, 30.1, 30.1, 30.2, 30.2, 30.2, 30.3, 30.3 s in
  8 loads; 33.7 (with 2.2 s in our menu) and 35.6 s in two others. The run with the GPU 2.7 times slower and a slower CPU (log 143325) took 30.1 s too.
- So it does not follow the phone's speed (the older note "the game's CPU work" is wrong): a fixed wait, or work done once a frame at 30 frames a second (30 s = about 900 frames).
- Y (`skip_loadingscreen`, an on-hold action) does not shorten it: log 233933, 30.3 s. The log shows one press at the start only; the player says holding it later did nothing.
- patch-c3carica1: `DM_C3_LOADFAST` (frames paced at 60 while a level loads) and the `[c3load]` log. Half the time = the work goes by frames. Still 30 s = a timed wait: the threads' waits in the log.
  Way back: patch-c3carica0.
