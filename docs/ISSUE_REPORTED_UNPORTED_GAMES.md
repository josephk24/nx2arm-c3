# Playable games not in the ported list (27 total: 15 community tests + 12 issues)

The ported list = [PORT_CHECKLIST.md](PORT_CHECKLIST.md) (98 / 205 ported, 2026-12-02).
None of the games below are in it. Sources: `community test` (maintainer-provided build
tests), `zF #n` (zFitness/nx2androidX issues), `upstream #n` (shirai91/nx2android issues).

| Game | Title ID | Version | Build | Runs | Source | Notes |
|---|---|---|---|---|---|---|
| Cat Quest III | 010088501B8F2000 | Chinese | build OK | OK | community test | |
| Dead Cells | 0100646009FBE000 | Chinese | build OK | OK | community test | |
| Tale of Immortal | 0100FB701C48C000 | Chinese | build OK | OK | community test | |
| Terraria | 010024B00F9D0000 | Chinese, 4.54 | build OK | OK | community test | |
| Bayonetta 3 | 01004A4010FEA000 | Chinese | build OK | texture errors | community test | water texture broken; heavy frame drops on some effects |
| Bayonetta 1 | 010076F0049A2000 | Chinese | build OK | OK | community test | |
| Ship of Fools | 010076901806C000 | Chinese | build OK | OK | community test | |
| Hungry Shark World | — | single version | build OK | OK | community test | high power draw |
| Against the Storm | 010062F01F2CC000 | Chinese | build OK | OK | community test | |
| Persona 5 Tactica | 010090901941E000 | Chinese | build OK | OK | community test | on crash, add `DM_VK_ZEROCOPY_LAZY=2` to env.txt |
| Back to the Dawn | 010016E025E60000 | Chinese | build OK | OK | community test | same workaround |
| RAIDOU Remastered: The Mystery of the Soulless Army | 01001E001AD98000 | Chinese | build OK | OK | community test | same workaround |
| Cult of the Lamb | 01002E7016C46000 | Chinese | build OK | OK | community test | |
| sanmalu unlimited 3 | 0100417007F78000 | English | build OK | OK | community test | inferred to be Danmaku Unlimited 3, unconfirmed |
| Romancing SaGa 2: Revenge of the Seven (HK) | 0100B3701E718000 | HK Chinese | build OK | OK | community test | hangs on character-name entry; import an emulator save to skip it |
| Duel Princess | 0100EDD016562000 | 1.0.0 | — | playable, stable 60 fps | zF #187 | |
| High On Life | 0100C1101EE5A000 | 1.0.5 | — | playable, stable 30 fps | zF #200 | |
| Chrono Ark Deluxe Edition | 010048F0251E6000 | 1.0.7 | — | playable | zF #186 | some textures missing; no character art in battle |
| One Piece: Pirate Warriors 4 | 010089C00DA6A000 | 1.8.0 | — | playable | zF #21 | experimental build |
| Star Ocean: The Second Story R | 0100C5601A2E2000 | — | — | playable | zF #130 | playable after the case fix for the boot crash and save-screen font |
| Persona 5 Royal (Asian) | 01004B10157F2000 | — | — | playable | zF #168 #199 | battle scene still draws partly black |
| Sky Force Reloaded | 01006FE005B6E000 | 1.1.1 | — | playable | zF #165 | case fixed the box-drawn text and the language setting |
| Splatoon 3 | 0100C2500FC20000 | 12.0.0 | — | playable | zF #167 | plaza around 25 fps |
| Minecraft Dungeons | 01006C100EC08000 | — | — | playable | zF #173 #174, upstream #425 | streamed voice still muffled |
| Suikoden I&II HD | 01004BD017080000 | — | — | playable | upstream #71 | needs the nx2android-f1 fork's fixes |
| Mario Kart World (Switch 2) | 0400C3F00006E000 | 1.8.0 | — | playable, races 23–27 fps | upstream #153 | private fork |
| Disgaea 5 | — | — | — | playable | upstream #425 | needs a local audren:u change |

Notes:
- Already in the list, not counted here: FINAL FANTASY TACTICS - The Ivalice Chronicles,
  DRAGON QUEST VII Reimagined (both `[x]` experimental), and Romancing SaGa 2's ported
  release `010045301B86C000`.
- `DM_VK_ZEROCOPY_LAZY=2` works around crashes on three unrelated games; the env row is in
  no profile yet and needs a root-cause pass.
- Issue rows reflect the issue authors' own reports, not reproduced in this repo.
