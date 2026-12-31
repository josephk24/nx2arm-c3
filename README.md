# Crysis 3 Remastered for Android (nx2Arm C3)

**A native Android port of Crysis 3 Remastered (Nintendo Switch version), built on [nx2Arm](docs/README_nx2arm.md).**
Not an emulator: the game's own arm64 code runs on the phone, the Switch's system services are stood in
for by a host, and its NVN graphics are replayed on Vulkan. Porting happens on the phone, no computer needed.

> **Version 1.1.** Tested on one phone only: Xiaomi 12, Android 15 (HyperOS), around 30 fps with the settings it ships with.
> Other phones may crash, run slower or look wrong. Reports are welcome (see [Feedback](#feedback)).

## What you need

This repository and its releases contain **no game files and no keys**. You bring your own:

- **Two game files, from your own copy, in the same folder** (`.nsp`, `.nsz` or `.xci`):
  1. the base game, Crysis 3 Remastered, with `[0100CD3010AE2000]` in its name: this is the one to choose in the app;
  2. **update 1.3.0, required**, with `[0100CD3010AE2800]` in its name. Without it PORT stops.
- Your own `prod.keys`. A Switch firmware zip is optional.
- An Android phone with Vulkan and enough free storage: about 12 GB with `.nsp` files, about 23 GB with `.nsz` (they are unpacked first).

## Install and play

1. Download `Crysis3-C3-<version>.apk` from the [latest release](../../releases/latest) and install it.
2. In the app, pick `prod.keys`, the base game file and the firmware (optional). Wait for the one-time environment setup.
3. Press **PORT** and keep the app open: about 7 minutes on the test phone (Snapdragon 8 Gen 1). Afterwards the game runs without the original
   files: you can move them to a computer to free the space, and bring them back only to port again.
4. Press **PLAY**. All settings (layout, graphics, controls) are in the game's own menu: tap the key with three lines at the top.
   The gear on the app's start page has them too, each one explained.

**The language page at the first start**: press **A**, wait about 5 seconds, press **A** again. If nothing moves, press **Send log**
and open an [issue](../../issues) with it. Then download `crysis3-clean-save.zip` from the [1.0.0 release](../../releases/tag/v1.0.0), load it
with **Import saves** and press PLAY: the game starts in English, at the beginning of level 1. It replaces the saves on your phone, so use
it only if you have none.

Updating the app later: the app checks this repository's latest release and tells you when a newer one exists.
A new APK installs over the old one. Updating in place kept the port, the saves and the settings on the test phone; export your saves first all the same.

## Screenshot

Taken on the test phone (game in Italian): an alien weapon in hand, its way out on the Y key.

![Crysis 3 Remastered with the touch gamepad, an alien weapon in hand in the flooded streets](docs/c3/img/gameplay.jpg)

## What is in this fork

- A touch gamepad laid out for Crysis 3. The game's on-screen hints show the same icons as the keys, and the key a hint asks for blinks.
- The Nanosuit look for keys and hints, and several looks for the health and energy bars at the top.
- A pad editor for the game pad and for the menu pads.
- Helpers for touch. Automatic armour is on at the start; turn on the others if you want them: quick arrow choice, aim locked with a tap, slow motion in the weapon menu, a wider silent kill.
- Physical controllers: connect one and the touch keys go away by themselves, disconnect it and they come back.
- Saves export and import.
- **Export APK** (beta) on the start page: installs your ported game as an app of its own on this phone, through Android's Wireless debugging (Wi-Fi on, USB cable out) or the free [Shizuku](https://shizuku.rikka.app/) app. Your saves do not go with it: use Export save and Import save in the game's menu. The screen's shape can be changed in its own menu (GRAPHICS tab, *Screen shape*, from the next start). It holds your game's files: do not share it.
- Everything else comes from nx2Arm and nx2android (the porting pipeline, the Horizon host, the Vulkan backend).

## Playing with the touch gamepad

- **Key with three lines, top centre** (a tab with our Tab HUD): opens the menu. The **+** (pause) and the **suit menu** are in its row.
- **Aim**: hold the aim key. Prefer a tap on, a tap off? Turn on *Aim: lock with a tap* in the ASSIST tab.
- **Fire with the bow**: hold to draw, let go to shoot. To put the arrow back, press the melee key while it is drawn.
- **Hand**: appears near the fire key when there is something to use, pick up or grab.
- **Silent kill**: cloaked and behind an enemy, the melee key blinks: press it.
- **Bow key**: takes the bow. With *Bow: quick arrow choice* on (ASSIST tab), hold it and slide a little towards a dot to change the arrow (with the bow in hand it changes at once, a small circle goes through all four): green normal (up), blue electric (right), red explosive (down), orange air burst (left).
- **Explosives key**: picks grenades, C4 or the JAW in turn.
- **Night vision and weapon menu** have their own keys, one tap each.
- **In the weapon menu** each key says what it changes: SIGHT, BARREL, UNDER (what is under the barrel), AMMO, and for the bow ARROWS and POWER (how hard it is drawn). Tap it to change that part, the big arrow to go back to the game.

### Moving the keys

Menu, GAME tab, **Edit layout**.

- The arrows (or a swipe over the name) change the pad: game, menus, weapon menu, suit menu.
- Drag a key to move it. Pinch, or use **-** and **+**, to resize it. With no key chosen, **-** and **+** resize them all.
- **Undo** takes back one change at a time. **Reset** gives the starting layout again. Nothing is kept until **Save**.
- The menu key, the + and the suit key are part of the HUD and stay where they are.

### The minimap at the top

HUD tab, *Minimap place*: High. The minimap goes to the top left corner, always in the same place and of the same size, whatever the game's own
**Safe Area** and the picture's shape (20:9, 16:9 or 16:10). A tap on it opens the visor, whose picture
stands right under the map.
The messages the game shows in that corner (the tutorial's box, the video calls, the panel of the alien weapons) go right under it, so nothing covers it.
A key of yours that would lie on it moves beside it while you play, and so does the FPS counter.
With the visor open, the upper part of the map can leave the screen.

The picture is from beta08: the map is in the same place in 1.0, the keys look different now.

![The minimap at the top, with the keys of beta08](docs/c3/img/minimap-high.jpg)

## Options

Tap the key with three lines. Changes apply at once, except the rows marked *restart*: close the game and open it again.

### GAME

| Option | What it does | Start |
|---|---|---|
| Edit layout | The pad editor | |
| Opacity | How see-through the keys are | 80% |
| Run distance | How far you push the left stick before the run starts: 1, 1.5, 2, 2.5 or 3 (higher: later) | 2 |
| Look sensitivity | How fast the finger turns the view, 1 to 100 (50: normal, 100: twice as fast) | 50 |
| Aim sensitivity | The same while you aim | 50 |
| Motion aiming | Aim by moving the phone (gyroscope). To turn it off use this row, not Crysis 3's own options: in a vehicle your finger looks around through the game's gyroscope option, and would stop working | On |
| Gyro sensitivity | How fast moving the phone turns the view, 1 to 100; only with Motion aiming on | 50 |
| Gyro aim sensitivity | The same while you aim | 50 |
| Rumble | The game's vibration | On |
| Touch feedback | A short tap of vibration on each press | On |
| Export save / Import save | Copies your saves out, or back in | |

### GRAPHICS

| Option | What it does | Start |
|---|---|---|
| Show FPS, watts, battery temp. | A counter in a corner | Off |
| Profile | 30, 40 or 60 fps. 30 is the tested one; the others heat the phone more and drop in heavy places | 30 |
| Dynamic resolution | Lowers the resolution when the scene is heavy | Off |
| GPU turbo | Keeps the graphics chip at full speed: fewer drops, more heat | On |
| Mode | Handheld or docked. Docked is heavier | Handheld |
| Super resolution | Sharpens the enlarged picture, costs little | On |
| Sharpness | How much Super resolution sharpens, 0 to 100% | 25% |

### ASSIST

| Option | What it does | Start |
|---|---|---|
| Aim: lock with a tap | On: tap to aim. Off: hold to aim | Off |
| Bow: aim off after the shot | Leaves the aim by itself after an arrow. The row is there only with "Aim: lock with a tap" on | Off |
| Bow: quick arrow choice | Hold the bow key and slide to an arrow. The dots on the key show which arrows you have | Off |
| Automatic armour | Turns the armour on when you are hit | On |
| Slow motion in the weapon menu | Slows the game 2x, 5x or 10x while the weapon menu is open. The edges of the screen, the sound and the view tell it. Not with a controller | Off |
| Silent kill button | Original: the melee key. Hand pop-up: a hand by the fire key | Original (melee key) |
| Silent kill difficulty (*restart*) | How close you must be, and from which side. Original (2 m, 140): the game's own, from behind. Easy (3 m, 240): from beside too. Very easy (3 m, 360): from every side | Original (2 m, 140) |

If you update, your own choices stay as they are.

### HUD

| Option | What it does | Start |
|---|---|---|
| HUD | Tab, Bars or Arcs: ours, with the ammo count in the centre. Original: the game's own (when the row says *restart*, from the next start) | Original |
| Minimap place | High: the minimap in the top left corner, always in the same place. There a tap on the map opens the visor | Original |
| Action cross | Groups some keys in one cross | No |
| Use button | Pop-up: the hand comes only when there is something to take or use. Fixed: always in its place, dimmed, and it lights up then | Pop-up |
| Written hints (*restart*) | The game's help sentences. The keys to press blink always, with Off too | On |

## Tips

- If the game seems stuck (a loading screen, a message, after dying), try pressing **Y**: in many cases it moves things on.
- The films can be skipped, the opening one too.
- Play with the phone cool and unplugged. On the charger one test ran at about 24 fps, and at 30 again once cool.

## Known limits

- One tested phone. No performance promises on other devices.
- The vehicles' touch gamepad is tried in one mission only. If you load a save already in a vehicle it does not appear: get out and in again.
- Some heavy places drop to about 25 fps.
- Some touch areas are still being tuned.
- The changes made for controllers in 1.1 have been tried very little.
- Crysis 1 and 2 are not in this build. For Crysis 1 there is a [build pack](build-packs/README.md) for the original nx2Arm.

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
