<div align="center">

# OpenSK-Vita

**A game engine, written from scratch for the PlayStation Vita, that plays The Elder Scrolls V: Skyrim using the data
from your own copy of the game.**

![Platform](https://img.shields.io/badge/platform-PS%20Vita-003791)
![Renderer](https://img.shields.io/badge/renderer-SceGxm-5fe3c0)
![Resolution](https://img.shields.io/badge/resolution-960%C3%97544-informational)
![Target](https://img.shields.io/badge/target-60%20fps-success)
![Status](https://img.shields.io/badge/status-work%20in%20progress-orange)

[Where it stands](#where-it-stands) · [What you need](#what-you-need) · [Build](#build) ·
[Convert the game](#convert-the-game) · [Run](#run) · [Layout](#where-things-are) ·
[Discord](https://discord.gg/ezXdKug9Uj) · [Sponsor](https://github.com/sponsors/j-w-i)

</div>

---

- **No game files here.** You need a legal copy of Skyrim (the 2011 version). Converters on your computer read it, never
  change it, and write the files the Vita loads.
- **Vita first.** It draws with the Vita's own graphics library (SceGxm) at the full 960×544. There is no OpenGL layer and
  no emulation.
- **Skyrim's own rules.** Places, people, quests, scripts, weather, lighting and menus come from the game's data. The real
  game is the reference for how things should look.

> [!NOTE]
> This is an independent project. It isn't affiliated with or endorsed by Bethesda or Sony.

## Where it stands

The main quest can be played from Helgen to its end. Much around it works too, but not every quest and rule of the
original has been checked yet.

| Part | Progress | Notes |
|---|---|---|
| **World** | Done | All of Skyrim, the cities and the interiors are converted and load as you walk |
| **Main quest** | Done | Our test player finishes it on a computer without help from the test, again and again |
| **Other quests** | Partial | The first half of the Dark Brotherhood and some side quests have been played. Most of the Thieves Guild, the Civil War and the Daedric quests haven't been tested |
| **Speed** | Partial | Goal: a steady 60 fps. Most test routes hold it on a real Vita; High Hrothgar, Solitude and a few dungeons still drop frames |
| **Menus** | Done | Skyrim's own menu files, in English. Accents and other alphabets still come out wrong |
| **Fighting** | Partial | Blades, bows, staffs, spells and shouts work with the original's numbers; brawls and some perks don't yet |

Every speed measurement, with its raw data, is in [BENCHMARK_RESULTS.md](BENCHMARK_RESULTS.md). Only results marked
**HARDWARE** come from a real Vita.

## What you need

- A Mac (what it's developed on) with CMake 3.20 or newer, Ninja, Python 3 and a C/C++ compiler
- [VitaSDK](https://vitasdk.org) in `~/vitasdk`, or set `VITASDK`
- Sony's `psp2cgc` shader compiler and Wine to run it; `scripts/psp2cgc.sh` shows where they are looked for. Neither
  is included
- Skyrim (2011). The converters look in Steam's usual Mac folder; most take `--data` for another one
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

The converter detects English or German game text automatically. If both are installed, it uses English; run
`scripts/convert_all.py --lang German` to select German. Changing languages rebuilds previously completed stages.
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

- **In the emulator:** `scripts/vita3k_run.sh --vpk build/vita/engine/app/OpenSKVita.vpk`
- **On a real Vita:** unattended speed tests over Wi-Fi are in [docs/VITA_AUTOMATION.md](docs/VITA_AUTOMATION.md)

<details>
<summary><b>Controls</b></summary>

<br>

| Button | Does |
|---|---|
| Left / right stick | Move / look |
| CROSS | Use, talk, open |
| SQUARE | Draw or put away weapons; hold to shout |
| TRIANGLE | Jump |
| CIRCLE (hold) | Sprint |
| L / R | Left hand or block / right hand |
| D-pad up / down / left | Favorites / sneak / first or third person |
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

[meshoptimizer](https://github.com/zeux/meshoptimizer) (MIT) is in `third_party/`.
