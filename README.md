# Crysis 3 Remastered for Android (nx2Arm C3)

**A native Android port of Crysis 3 Remastered (Nintendo Switch version), built on [nx2Arm](docs/README_nx2arm.md).**
Not an emulator: the game's own arm64 code runs on the phone, the Switch's system services are stood in
for by a host, and its NVN graphics are replayed on Vulkan. Porting happens on the phone, no computer needed.

> **Beta.** Tested on one phone only: Xiaomi 12, Android 15 (HyperOS), around 30 fps with the settings it ships with.
> Other phones may crash, run slower or look wrong. Reports are welcome (see [Feedback](#feedback)).

## What you need

This repository and its releases contain **no game files and no keys**. You bring your own:

- Your own dump of the game: an `.nsp`, `.nsz` or `.xci` of Crysis 3 Remastered (title ID `0100CD3010AE2000`).
- Your own `prod.keys` and a Switch firmware zip (the app's setup screen asks for both).
- An Android phone with Vulkan and enough free storage for the game plus the port.

## Install and play

1. Download `Crysis3-C3-<version>.apk` from the [latest release](../../releases/latest) and install it.
2. In the app, pick `prod.keys`, the game file and the firmware. Wait for the one-time environment setup.
3. Press **PORT**. It builds the game on the device, which takes a while.
4. Press **PLAY**. All settings (layout, graphics, controls) are in the game's own menu: tap the gear at the top.

Updating the app later: the app checks this repository's latest release and tells you when a newer one exists.
A new APK signed with the same key installs over the old one (every release uses the same key); the beta APK was not yet tested with an in-place update that keeps the port.

## What is in this fork

- A touch gamepad laid out for Crysis 3, with the game's on-screen button prompts matching the keys.
- Direct look (beta): turns the camera straight from your finger on the screen. It needs a bit of movement to find the game's camera in memory; until then, or if it fails, the phone's gyroscope does the aiming. Turn it on in the CRYSIS tab.
- Saves export and import, and a 30 fps starting setting.
- Everything else comes from nx2Arm and nx2android (the porting pipeline, the Horizon host, the Vulkan backend).

## Tip

If the game seems stuck (a loading screen, a message, after dying), try pressing **Y**: in many cases it moves things on.

## Known limits

- Beta, one tested phone. No performance promises on other devices.
- No dedicated gamepad layout for vehicles yet (you play on the normal one). Tested up to level 4 only.
- Direct look (beta) may stop following the finger in some places, and in rare cases the game crashes while it looks for the view: turn it off in the CRYSIS tab of the in-game menu.
- The aim lock (tap to lock) can release by itself when a reload finishes.
- With jump and crouch as separate keys, the crouch key reacts like a swipe instead of a plain press.
- Hint blinking and some touch areas are still being tuned.
- The intro/story videos play as in the original game; skipping them is not implemented.
- The game is in English. An Italian text option exists in the code but is off by default.
- Crysis 1 and 2 are not in this build.

## Feedback

Open an [issue](../../issues). In the app press **Send log** and attach the zip it makes: it contains the app's
logs, your settings file and any screenshots the game saved. It never includes your keys or game files. Say which phone and Android version you use.

## Legal

- Not affiliated with Crytek, Electronic Arts or Nintendo. Crysis is a trademark of its owners.
- You must own the game and dump the files and keys from your own console. Do not share them.
- The code is free software under **GPL-3.0-or-later** (see [LICENSE](LICENSE), [NOTICE.md](NOTICE.md) and
  [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)).

## Credits

Built on [nx2Arm / nx2android](https://github.com/zFitness/nx2Arm) (the phone porting app), [shirai91/nx2android](https://github.com/shirai91/nx2android)
(the desktop porting tool it comes from) and [seedds/nxnative](https://github.com/seedds/nxnative) (the engine).
The Crysis 3 profile, gamepad, theme and fixes in this repository are by josephk24 with AI assistance.
