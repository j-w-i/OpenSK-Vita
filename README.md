<div align="center">

# OpenSK-Vita

**A game engine, written from scratch for the PlayStation Vita, that plays The Elder Scrolls V: Skyrim using the data
from your own copy of the game.**

![Platform](https://img.shields.io/badge/platform-PS%20Vita-003791)
![Renderer](https://img.shields.io/badge/renderer-SceGxm-5fe3c0)
![Resolution](https://img.shields.io/badge/resolution-960%C3%97544-informational)
![Target](https://img.shields.io/badge/target-60%20fps-success)
![Release](https://img.shields.io/badge/release-1.5-brightgreen)

[Where it stands](#where-it-stands) · [What you need](#what-you-need) · [Build](#build) ·
[Convert the game](#convert-the-game) · [Run](#run) · [Layout](#where-things-are) ·
[Discord](https://discord.gg/ezXdKug9Uj) · [Sponsor](https://github.com/sponsors/j-w-i)

</div>

---

- **No game files here.** You need a legal copy of Skyrim (the 2011 game or the Special Edition). Converters on your computer
  read it, never change it, and write the files the Vita loads.
- **Vita first.** It draws with the Vita's own graphics library (SceGxm) at the full 960×544. There is no OpenGL layer and
  no emulation.
- **Skyrim's own rules.** Places, people, quests, scripts, weather, lighting and menus come from the game's data. The real
  game is the reference for how things should look.

> [!NOTE]
> This is an independent project. It isn't affiliated with or endorsed by Bethesda or Sony.

## Where it stands

Version 1.5 plays the main quest and the side quests to their ends.

| Part | Progress | Notes |
|---|---|---|
| **World** | Done | All of Skyrim, the cities and the interiors are converted and load as you walk |
| **Main quest** | Done | Our test player finishes it on a computer without help from the test, again and again |
| **Side quests** | Done | Our test player finished 357 of 360 on a computer in the last full run, ten of them with a little help ([list](docs/parity/SIDE_QUESTS.md)). They haven't all been played on a real Vita |
| **Add-ons** | Done | Dawnguard, Hearthfire and Dragonborn are converted when your Skyrim has them, and [Survival Mode](docs/survival/README.md) with the Special Edition |
| **Speed** | Partial | Goal: a steady 60 fps. The 10 test routes average 59.6 to 60 fps on a real Vita; very busy moments can still drop below that. Settings > Performance > Graphics Mode also offers Visuals (30 fps, seeing much farther) and Battery (30 fps) |
| **Menus** | Done | Skyrim's own menu files, with accents and Cyrillic letters |
| **Fighting** | Done | Blades, bows, staffs, spells, shouts and finishing moves work with the original's numbers |
| **Picture** | Partial | Bloom, depth of field and motion blur are missing. The cloud banks around the mountains cost frames and are off: Settings > Performance > Mountain Clouds |

Every speed measurement, with its raw data, is in [BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md). Only results marked
**HARDWARE** come from a real Vita.

## What you need

- A Mac (what it's developed on) or a Linux machine, with CMake 3.20 or newer, Ninja, Python 3 and a C/C++
  compiler (Clang or GCC). The converters and their tests build and run on both
- [VitaSDK](https://vitasdk.org) in `~/vitasdk`, or set `VITASDK`
- Sony's `psp2cgc` shader compiler and Wine to run it; `scripts/psp2cgc.sh` shows where they are looked for. Neither
  is included
- Skyrim: the 2011 game, the Special Edition or the Anniversary Edition ([differences](docs/INSTALL.md#special-edition)).
  The converters look in Steam's usual folder for the system (on Linux `~/.steam/steam` and the other library folders in
  `libraryfolders.vdf`) and take the 2011 game when both are there; most take `--data` for another folder
- A Vita that can run homebrew, or the Vita3K emulator

## Build

```sh
# computer: converters, tests and a windowless build of the game
cmake --preset host
cmake --build --preset host
ctest --preset host

# Vita: build/vita/engine/app/OpenSKVita.vpk
cmake --preset vita
cmake --build --preset vita
```

> [!TIP]
> `scripts/ci.sh` does all of it, and checks that nothing pulls in OpenGL.

## Convert the game

The converter takes the language your Skyrim is in: English, German, French, Italian, Spanish, Polish, Czech, Russian or Chinese
(tested with English, and with invented German and Chinese texts). If several are installed, the installer asks which one to use, and `scripts/convert_all.py --lang Polish`
selects one (English first without it). Road signs, books, maps and other pictures with writing on them come from the translation too, as loose
files or as an archive that belongs to the language or is named in Skyrim's settings. Chinese letters come from the fonts of your Skyrim; when those have none, from a font of your computer (`OSK_FONT=/path/to/font.ttf`
selects one). A Chinese translation installed over the English files is recognised as well. Changing languages rebuilds previously completed stages.
`Skyrim - VoicesExtra.bsa` is optional when it is absent from your installation.

**Just want to play?** Download a release and follow [docs/INSTALL.md](docs/INSTALL.md): the installer converts your
copy of Skyrim and copies everything to the Vita over USB.

From a checkout, the same installer runs from source (it builds the converters first):

```sh
python3 scripts/opensk_install.py            # menus: convert, copy to the Vita, check the card
python3 scripts/convert_all.py --data "<Skyrim>/Data" # everything, into ~/OpenSK-Vita-install (--help lists the options)
```

`convert_all.py` (macOS, Windows, Linux; `convert_all.sh` still works and calls it) makes every file the game loads,
in stages it can resume; `--list` shows them and `--redo NAME` makes one again. `scripts/make_release.sh` builds the
VPK and the macOS and Windows release zips; the Windows converters are cross-compiled with MinGW-w64
(`brew install mingw-w64`, toolchain file `cmake/mingw-w64-x86_64.cmake`), or built on Windows in MSYS2 UCRT64 with
`cmake --preset host` (`.github/workflows/windows.yml` does that on every push).

The older `scripts/build_data.sh` (Riverwood and Whiterun, into `~/OpenSK-Vita-data`) and `scripts/build_data_full.sh`
(the whole world, into `~/OpenSK-Vita-data-full`) still work for development.

## Run

Install the VPK and copy the converted `.osk`, `.oswf` and `.oswz` files to `ux0:data/opensk/` (the installer does
both). To keep them somewhere else, put that path in `ux0:data/opensk/data_root.txt`.

**The logo film before the title** is `intro.mp4` in the same folder, made by the converter from `Data/Video/BGS_Logo.bik` (`convert_all.py --only film`
makes it alone: H.264 Baseline, at most 960x544). The game loads while it plays; any button ends it. Without the file the game starts without it.

**Trophies** are the 76 of the PlayStation version, as the Vita's own. A homebrew's trophies need the plugin
[NoTrpDrm](https://github.com/Rinnegatamante/NoTrpDrm); without it the game runs the same and there are none. A save from before counts for what it still
shows to be earned. Their texts are there in every language the Vita can be set to (`scripts/trophy_set/`).

- **In the emulator:** `scripts/vita3k_run.sh --vpk build/vita/engine/app/OpenSKVita.vpk`
- **On a real Vita:** unattended speed tests over Wi-Fi are in [docs/VITA_AUTOMATION.md](docs/VITA_AUTOMATION.md)

<details>
<summary><b>Controls</b></summary>

<br>

| Button | Does |
|---|---|
| Left / right stick | Move / look |
| CROSS | Use, talk, open |
| CROSS (held) | Pick up a loose thing, drag a body; CROSS again lets go |
| SQUARE | Draw or put away weapons; hold to shout |
| TRIANGLE | Jump |
| CIRCLE (hold) | Sprint |
| L / R | Left hand or block / right hand |
| D-pad up / down / left / right | Favorites / sneak / first or third person / shout |
| SELECT + D-pad left / right | Quick keys for two favorites |
| D-pad left (hold) + right stick | Third-person zoom |
| SELECT | Skills, magic, items and map; hold for the inventory |
| SELECT + TRIANGLE | Wait |
| START | Journal, saving and settings |
| L + START / R + START | Quick save / quick load |

The full list is in [CONTROLS.md](CONTROLS.md).

</details>

## Where things are

| Folder | What |
|---|---|
| `engine/` | The game: `gfx` drawing, `asset` and `world` loading, `game`, `quest`, `script`, `ui`, `app` and more |
| `tools/oskc/` | The converters that turn Skyrim's files into the Vita's |
| `shared/include/osk/` | The file formats both sides agree on |
| `tests/` | Tests that run on the computer |
| `bench/` | Test routes and measured results |
| `scripts/` | Converting, running and measuring |
| `docs/` | Notes on each part |

[ARCHITECTURE.md](ARCHITECTURE.md) explains the design, and [TASK_GRAPH.md](TASK_GRAPH.md) lists the work.

## Support

OpenSK-Vita is free. If you'd like to help me spend more time on it, you can
[sponsor me on GitHub](https://github.com/sponsors/j-w-i). Clear bug reports help just as much.

## Third-party code

[meshoptimizer](https://github.com/zeux/meshoptimizer) (MIT) and [stb_truetype](https://github.com/nothings/stb) (MIT) are in
`third_party/`. The pictures of the trophies are from [game-icons.net](https://game-icons.net), made by Lorc, Delapouite, Skoll, DarkZaitzev and Willdabeast
([CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), [which is whose](scripts/trophy_set/pictures/LICENSE.txt)).

Two projects taught us a lot, though none of their code is used here: [vitaGL](https://github.com/Rinnegatamante/vitaGL)
(how the Vita's graphics chip lays out textures) and
[Community Shaders](https://github.com/doodlum/skyrim-community-shaders) (the formulas behind Skyrim's lighting). Thank you!

## License

OpenSK-Vita's own code is under the [MIT license](LICENSE). Code in `third_party/` and the trophies' pictures keep their own. The license
doesn't cover Skyrim: its files, and everything the converters make from them, belong to Bethesda. Use your own copy and
please don't share converted files.
