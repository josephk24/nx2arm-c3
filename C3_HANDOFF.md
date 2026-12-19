# C3 handoff (2026-12-19)

Read this first in a new chat. The user speaks Italian; answer in Italian, short, one step at a time,
wait for his "fatto". Patches go as downloadable zip cards; every patch has a way-back patch; graphic
changes get an example image first.

## State
- App: nx2Arm C3 (com.nx.arm.c3), "C3 0.1 alpha". Repo josephk24/nx2arm-c3 (private), branch
  `c3-hud-map-flash-2026-12-17`, commit 665f1d8 = all beta defaults below.
- Test APK: draft release `c3-test-build`, asset `nx2arm-c3-test.apk` (a branch build puts it there;
  the Actions artifact upload fails on the 500 MB quota, which does not matter). Build: Actions
  "Android app", workflow_dispatch on the branch. Download with the REST asset API (gh release
  download uses GraphQL and is refused here).
- The user is on a Xiaomi 12 (Adreno 730, Turnip). Crysis 3 Remastered 0100CD3010AE2000.

## Beta defaults (in code, commit 665f1d8)
- Everything unfinished off. Aim toggle (ZL) off. Fire and sprint on. Motion aim on.
- Gyro: in-phone-frame (DM_C3_GYRO_LOCAL default on), no return to centre (DM_C3_GYRO_RET 0.0).
  User said "sembra apposto"; seated/lying/drift over minutes not yet confirmed.
- Wheel removed (DM_C3_WHEEL=1 brings it back). Cross off (DM_C3_CROSS=1 on). Up key always stays.
- Top HUDs off (c3top 4). Minimap + ammo at the bottom, no option. Map key = binocular only.
- Row "+ gear -" at top centre (DM_C3_PM). Blink of +/-/gear only in game, stops when a menu opens,
  no cooldown. Small "Y" badge on the Y key (DM_C3_LETTERS=0 hides it).
- English only; Italian chip and ADVANCED (Crysis 1) only with settings.txt `italian=1` / `advanced=1`.
- In-game menu reduced (OVM_TAB_ITEMS in overlay_layout.h; hidden rows kept in code).

## Open, in order
1. User installs the test APK (over the old one), checks the factory layout on a clean setup and
   sends a screenshot. Known problem: after editor "Reset" the binocular (dpad_up) and ammo icon sit
   in the middle of the screen. Phone factory positions: nxnative/dm/android/overlay_default.tsv
   (`phone dpad_up 1.0 0.41`, `phone ruota ...`). Decide positions from his screenshot, not by guess.
2. Possibly: editor Reset asks for confirmation / resets only the selected key (proposed, not decided).
3. Icons: coloured vs previous ones - undecided; ship the previous ones unless he says otherwise.
4. Fallback he mentioned: release only with plain gamepad + touch/icon changes; if the gyro still
   misbehaves, ship it off by default marked beta.
5. Beta01 ("C3 0.1 beta01"): only when he says ok. Bilingual notes, repo public (GPL v3), delete the
   draft c3-test-build. Reddit commenters are waiting for a link.

## Later
Direct finger camera, haptics, bow hand pop-up, aim toggle stale latch, letters for ZL/ZR/L/R.

## New request (2026-12-19 16:32): back to the old key look
The user wants the keys as in his screenshot of 16 Dec 01:05 (he will send it again): every key a
see-through mint outline icon in a thin square frame (binocular and eye top left, silhouette, crosshair,
wheel key right with a small badge, TAP/SWIPE jump chevrons, bullet fire key, reload at the bottom),
no coloured fills (no purple cloak, red crouch, green shield), top arcs HUD green/blue.
Not found yet: theme files (themes/crysis3, overlay_default.tsv) did not change after 12-13, so the
change is in the drawing code (gfx_vk_present.c). Candidates: 2a9841b (coloured cross icons),
b364de2 (crossed eye), 64c572e, 497bd7d (own looks for cloak/jump/fire). Find the commit that added
the colours, put the old look back behind an env switch (default = old look), example image first.

## Wanted after beta: one icon source
The user does not want to change an icon twice. Today the on-screen keys come from the theme
(themes/crysis3 sprites + gfx_vk_present.c) and the game's prompts from Buttons.gfx frames
(porter/mods/0100CD3010AE2000/buttons.gfxdelta, loader.c c3_icon_for). Make the prompts take their
icon from the same source as the keys (or generate the gfxdelta from the theme sprites), so one change
updates both.
