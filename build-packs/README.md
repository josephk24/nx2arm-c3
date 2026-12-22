# Build packs

Packs for the original [nx2Arm](https://github.com/zFitness/nx2androidX) app, not for the Crysis 3 app of this repository. No game files or keys are
included: you need your own game, `prod.keys` and firmware.

## Crysis Remastered (Crysis 1)

[Download the pack](https://github.com/josephk24/nx2arm-c3/raw/main/build-packs/Crysis-Remastered-1.8.0-build-pack.zip) (less than 1 MB). Do not unzip it.

You need the game with **update 1.8.0**. Played on one phone only: Xiaomi 12 (Snapdragon 8 Gen 1, Android 15), nx2Arm 0.5.0-alpha01, about 30 fps.

1. In nx2Arm open Builds and tap **Import build pack...**, then choose the zip.
2. For Crysis Remastered open **Choose the build pack**, select the imported one (its name is 导入 and the date) and press **OK**. With "Built-in (main)" the pack is not used.
3. Press **PORT**, wait, then **PLAY**.

Good to know:

- **The first launch may have problems.** Close the game and start it again.
- **Black screen when a level starts?** Exit, **select the pack again** (step 2: the choice goes back to
  "Built-in (main)"), press **PORT**, then PLAY. Some shaders are found only while playing: each new
  port adds them. You may need to do this again in later levels.
- The app may say that the pack fits another version (0.4.1). It was played on 0.5.0-alpha01 all the same.
- The picture is made for 20:9 screens. For 16:9, set `DM_C1_WIDE=0` and `DM_VK_STRETCH=0` in the game's `env.txt`.
- It uses nx2Arm's standard touch keys. A gamepad is the best way to play.

Based on nx2Arm and nx2android. Some of the graphics fixes come from the Kingdom Come: Deliverance port (mdrehanmehndi/KCD).
