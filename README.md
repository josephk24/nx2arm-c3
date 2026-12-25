# Crysis 3 Remastered for Android (nx2Arm C3)

**A native Android port of Crysis 3 Remastered (Nintendo Switch version), built on [nx2Arm](docs/README_nx2arm.md).**
Not an emulator: the game's own arm64 code runs on the phone, the Switch's system services are stood in
for by a host, and its NVN graphics are replayed on Vulkan. Porting happens on the phone, no computer needed.

> **Beta.** Tested on one phone only: Xiaomi 12, Android 15 (HyperOS), around 30 fps with the settings it ships with.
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
4. Press **PLAY**. All settings (layout, graphics, controls) are in the game's own menu: tap the gear at the top.
   From beta08 the gear on the app's start page has them too, each one explained.

Updating the app later: the app checks this repository's latest release and tells you when a newer one exists.
A new APK installs over the old one. Updating in place kept the port, the saves and the settings on the test phone; export your saves first all the same.

## Screenshot

Taken on the test phone with beta04.

![Crysis 3 Remastered with the touch gamepad, colour icons, top HUD set to Tab](docs/c3/img/gameplay.jpg)

## What is in this fork

- A touch gamepad laid out for Crysis 3. The game's on-screen hints show the same icons as the keys, and the key a hint asks for blinks.
- Two icon styles, Colour and Nanosuit, and several looks for the health and energy bars at the top.
- A pad editor for the game pad and for the menu pads.
- Helpers for touch: automatic armour, and if you want them: aim locked with a tap, slow motion in the weapon menu, a wider silent kill.
- Physical controllers: connect one and the touch keys go away by themselves, disconnect it and they come back.
- Saves export and import.
- Everything else comes from nx2Arm and nx2android (the porting pipeline, the Horizon host, the Vulkan backend).

## Playing with the touch gamepad

- **Gear, top centre**: opens the menu. The **+** (pause) and the **suit menu** are in its row.
- **Aim**: hold the aim key. Prefer a tap on, a tap off? Turn on *Aim: lock with a tap* in the CRYSIS tab.
- **Fire with the bow**: hold to draw, let go to shoot. To put the arrow back, press the melee key while it is drawn.
- **Hand**: appears near the fire key when there is something to use, pick up or grab.
- **Silent kill**: cloaked and behind an enemy, the melee key blinks: press it.
- **Explosives key**: picks grenades, C4 or the JAW in turn.
- **Night vision and weapon menu** have their own keys, one tap each.

### Moving the keys

Menu, GAME tab, **Edit layout**.

- The arrows (or a swipe over the name) change the pad: game, menus, weapon menu, suit menu.
- Drag a key to move it. Pinch, or use **-** and **+**, to resize it. With no key chosen, **-** and **+** resize them all.
- **Undo** takes back one change at a time. **Reset** gives the starting layout again. Nothing is kept until **Save**.
- The gear, the + and the suit key are part of the HUD and stay where they are.

### The minimap at the top (beta)

HUD tab, *Minimap place*: High. The game draws the map inside its own Safe Area, so with another border the map can be cut on the left
and the visor key can sit off it. In that case open **Safe Area** in the game's own options and bring the side borders in, a little at a time,
until the whole map shows and the visor key sits on its corner. With the picture shape at 16:9 or 16:10 (bars at the sides) the visor key does not sit on the map's corner:
turn off *Visor on the minimap* there. The game shows no number; on the test phone it looks like this:

![The game's Safe Area screen as set on the test phone](docs/c3/img/safe-area.jpg)

![The minimap at the top with the visor key on its corner, Nanosuit icons](docs/c3/img/minimap-high.jpg)

## Options

Tap the gear. Changes apply at once, except the rows marked *restart*: close the game and open it again.

### GAME

| Option | What it does | Start |
|---|---|---|
| Edit layout | The pad editor | |
| Opacity | How see-through the keys are | 80% |
| Run distance | How far you push the left stick before the run starts: 1, 1.5, 2, 2.5 or 3 (higher: later) | 2 |
| Show FPS, watts, battery temp. | A counter in a corner | Off |
| Motion aiming | Aim by moving the phone (gyroscope). To turn it off use this row, not Crysis 3's own options: looking around with your finger uses the game's gyroscope too, and would stop working | On |
| Rumble | The game's vibration | On |
| Touch feedback | A short tap of vibration on each press | On |
| Export save / Import save | Copies your saves out, or back in | |

### GRAPHICS

| Option | What it does | Start |
|---|---|---|
| Profile | 30, 40 or 60 fps. 30 is the tested one; the others heat the phone more and drop in heavy places | 30 |
| Dynamic resolution | Lowers the resolution when the scene is heavy | Off |
| Mode | Handheld or docked. Docked is heavier | Handheld |
| Super resolution | Sharpens the enlarged picture, costs little | On |
| GPU turbo | Keeps the graphics chip at full speed: fewer drops, more heat | On |

### CRYSIS

| Option | What it does | Start |
|---|---|---|
| Use button | The hand appears only when needed, or is always there | Pop-up |
| Automatic armour | Turns the armour on when you are hit | On |
| Aim: lock with a tap | On: tap to aim. Off: hold to aim | Off |
| Bow: aim off after the shot | Leaves the aim by itself after an arrow. Only with "Aim: lock with a tap" on | On |
| Slow motion in the weapon menu | Slows the game 2x to 10x while the weapon menu is open | Original (off) |
| Jump / crouch | Two keys, or one key: swipe it up to jump, down to crouch (two pictures: arrows or swipe) | Two keys |
| Icons (*restart*) | Colour, or Nanosuit (white pictures on green keys). The menu's colour follows it | Nanosuit |
| Direct look (beta) | The finger turns the camera directly instead of through the gyroscope. See the known limits | Off |
| Kill distance (*restart*) | How close you must be for a silent kill: 2 m (the game's own) or 3 m | Original (2 m) |
| Kill angle (*restart*) | From which side it works: 140 (the game's own), 180, 240 or 360 degrees | Original (140) |

With the game's own values (2 m, 140) the silent kill shows only when you are very close and behind the enemy. If you want it easier, choose 3 m and 360. A port made before beta09 keeps 5x, 3 m and 360.

### HUD

| Option | What it does | Start |
|---|---|---|
| Top HUD | Health and energy at the top: Tab, Bars, Bars + health, Arcs, or Off | Tab |
| Ammo in the centre | Our ammo counter in the middle, instead of the game's box | Yes |
| Action cross | Groups some keys in one cross | No |
| Cloak key | Its picture: the crossed eye or the classic one | Eye |
| Minimap place, visor and size | Moves the minimap to the top (beta). There a tap on the map opens the visor, and you choose its size | Original |
| Silent kill button | On the melee key, or on the Use button's hand | Melee key |
| Original ammo (*restart*) | Shows the game's own ammo box | No |

## Tips

- If the game seems stuck (a loading screen, a message, after dying), try pressing **Y**: in many cases it moves things on.
- The films can be skipped, the opening one too.
- Play with the phone cool and unplugged. On the charger one test ran at about 24 fps, and at 30 again once cool.

## Known limits

- Beta, one tested phone. No performance promises on other devices.
- The vehicles' touch gamepad (beta08) is new and tried in one mission only. If you load a save already in a vehicle it does not appear: get out and in again.
- Direct look (beta) is off at the start and still being worked on. It needs a few seconds to find the view: look left and right with your finger, then let go for a moment. When the game runs slowly, or after you leave the app and come back, it can take much longer or make the game stutter. Until it is found the gyroscope does the aiming. If it bothers you, turn it off.
- Some heavy places drop to about 25 fps.
- Some touch areas are still being tuned.
- With a controller the game's hints keep the smaller size made for the touch pad, and two small arrows show when you can grab someone.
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
