# khdays-vita

A native PS Vita port of *Kingdom Hearts 358/2 Days* (Nintendo DS), built from the
[khdays-decomp](https://github.com/Yokimitsuro/khdays-decomp) decompilation.

The game code is recompiled for the Vita, not emulated. The DS hardware it expects (2D and 3D
engines, sound, card, touch screen) is reimplemented on top of VitaSDK and vitaGL.

## You need

- A Vita with HENkaku/Enso and VitaShell.
- `libshacccg.suprx` in `ur0:data/`, extracted from your own console (see the vitaGL README).
- Optional: [kubridge](https://github.com/bythos14/kubridge) in `ur0:tai/` (`*KERNEL` in
  `config.txt`), for crash reports in the log. The port runs without it.
- Your own dump of the **European** cartridge. No game data is included here.

| Gamecode | Size | SHA-1 |
|---|---|---|
| `YKGP` (Europe) | 268,435,456 bytes | `6fae8f5bbe80114b4e2535260eab5f4d0fc8a844` |

Other regions (US `YKGE` included) do not work.

Modified copies of the European dump (an undub with the Japanese voices and cutscenes, a
translation) are accepted too, as long as they keep the gamecode `YKGP`: the first boot with one
says the ROM is modified, then the game runs from it. Only the data can differ, since the code
comes from the decomp; whether the replaced files work as the European ones did depends on the
modification. If anything misbehaves, try the unmodified dump first.

## Install

1. Install `khdays-vita-<version>.vpk` with VitaShell.
2. Copy your dump to `ux0:data/khdays/days.nds`.
3. Launch. The first boot checks the ROM; later boots skip it.

Save: `ux0:data/khdays/days.sav`, a raw 64 KiB EEPROM image. Raw saves from melonDS, DraStic
or No$GBA, and DeSmuME `.dsv` files, can be copied there.

Settings: `ux0:data/khdays/config.ini`, or in game with **L+R+Select**.

### Optional Steam cutscenes

Use the [Steam extractor](https://github.com/ggdrn/khdays-steam-extractor) with
your own copy of *KINGDOM HEARTS HD 1.5+2.5 ReMIX*. Copy the generated `movie/`
directory into `ux0:data/khdays/`
and restart the port. The game uses the MP4s for the matching DS movies and
mapped story events. Missing or unreadable videos fall back to the DS scene.
Press **Select** to pause or resume. **Start** skips when the scene permits.
The player uses the soundtrack embedded in each MP4.

For optional Brazilian Portuguese subtitles, copy the PC mod's matching
`hd<ID>.txt` and atlas PNG files into `ux0:data/khdays/movie/subtitles/pt-br/`.
Some mods put these files under `data/cutscenes/cinematics/subtitles/en/`.
The Vita uses the custom subtitles wherever a matching pair is available,
independently of the game's language setting.
The extractor can also generate official subtitles from the Steam collection.
Copy `subtitles/<language>/` and `subtitles/official-language.txt` together.
To customize a language, replace the matching `hd<ID>.txt` and its atlas PNG
in that language's folder.
The selected official language plays in clips without a custom PT-BR pair.

Single screen (port menu, beta): the startup cards appear one by one in the centre. The title
uses the Days LiveArea launch logo (`art_src/startup.png`) over the existing title art
(`assets/titlescreen/bg.png`), with Re:coded's menu bars and cursor. The build can read the
cursor from a local `../coded.nds`; it does not require that cartridge to run on Vita.
The picture may also be supplied as `ux0:data/khdays/menu_bg.png` (or `.jpg`) when the VPK
has no bundled background. Out of the field, a scene whose bottom screen stays black (a dialogue) shows
the top screen alone, widescreen; anything on the bottom screen brings your own layout back.
The world / mission selection shows the world over the whole display and the list beside it.
In SIMPLE and DETAIL, the Story and Mission Mode hubs share a Vita layout. Navigation is on
the left, the live character model is in the centre, and the cartridge portrait and live
stats are on the right. The selected option's help and both currencies are in the footer.
Use the D-pad or stick to navigate the hub. The game handles the buttons, sound effects and
music, and opening an option takes you to its game page.
Panels keeps the game's equipment grid and inventory. Triangle (the configured DS X button)
swaps the large status and abilities panes. While the abilities pane has focus, the game's
cursor is on the list: Up and Down scroll it, the selected ability's description is shown under
it, and Triangle or Cancel brings focus back to the equipment. The list also takes touch: tap an
ability to focus and select it, or drag along the list to scroll. The button icons in the game's
text and in the footers follow `button_icons` (PlayStation symbols or the DS's letters). The camps' Save
page and the title's Load page each present the game's three original save slots; on Load,
Triangle (the DS X button) deletes the selected save after the game's confirmation.
See the [One Screen menu documentation](docs/one-screen-menus.md) for controls, asset sources
and hardware verification status.

Partner swap (port menu, PARTNER tab, experimental): touch the partner's HUD in a story mission
to play as the partner, with its own magic and items, the stats of Roxas's weapon and his
abilities (dodge roll, glide, scan...). The weapon is prepared when the mission's actors are
set up; while the partner is not played its stats are its own, as it came into the mission. The
partner played takes the big gauge of the HUD (portrait and HP) and Roxas the small one; both
layouts are prepared with the HUD. Roxas, on the AI meanwhile, fights with the partner's weapon
stats and can be allowed to use his own items and magic (off by default). The swap is turned on
or off out of a mission only.

## Controls

| Vita | DS / port |
|---|---|
| Cross / Circle | A / B: Cross confirms, Circle cancels (Confirm button = Cross, the default) |
| Circle / Cross | A / B where the DS has them (Confirm button = Circle) |
| Triangle / Square | X / Y |
| Left stick or d-pad | D-pad |
| Right stick | Field camera; while locked on, left / right switches target |
| L / R | L / R (R can be set to toggle lock-on) |
| Front touch | Bottom screen; tap the small screen to swap screens |
| Rear touch (optional) | L / R or Select / Start |
| L+R+Select | Port menu |
| L+R+Square | Fast-forward (2x or 3x) |

Buttons are remappable in the port menu. The game's A/B/X/Y icons are drawn as the Vita's
symbols (Button icons, in the port menu's System tab), following the Confirm button setting.

Mission Mode played solo can use the story's enemy HP and damage: Mission balance = Story.

## Building

Requirements: [VitaSDK](https://vitasdk.org) with `vitaShaRK`, `libmathneon`, `kubridge`,
`taihen`, `SceShaccCgExt`, and [vitaGL](https://github.com/Rinnegatamante/vitaGL) built with
`HAVE_GLSL_SUPPORT=1`; `ninja` and Python 3.

```sh
./setup.sh                      # decomp at DECOMP_COMMIT + patches/decomp.patch -> build/decomp
python3 tools/rewrite_decomp.py
python3 configure_vita.py --with-game --rom ../days.nds && ninja
```

The VPK lands in `build/VPK/`. After pulling changes, run the same four commands again:
`setup.sh` brings `build/decomp` to the new patch by itself as long as it holds only what the
last setup applied (a tree from before 0.7.27, or one with edits of its own: remove
`build/decomp` first, or export the edits with `./export_patch.sh`). The ROM is read at configure time only for the overlay table; no
ROM bytes go into the build. Changes to the game code are made in `build/decomp` under
`PLATFORM_VITA` and exported with `./export_patch.sh`.

## Legal

This repository holds only the port's own code, tools and a patch against the decomp: no ROM,
no game assets, no Sony modules. `platform/compat/stb_image.h` is Sean Barrett's stb_image
(public domain or MIT, at the user's choice), used to read the single screen's menu picture. Kingdom Hearts is a trademark of Disney and Square Enix.
