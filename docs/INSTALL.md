# Installing OpenSK-Vita

OpenSK-Vita is a game engine for the PlayStation Vita that plays The Elder Scrolls V: Skyrim from the data of your own
copy of the game. This package holds the engine (`OpenSKVita.vpk`) and the tools that convert your copy of Skyrim into
the files the Vita loads. **It contains no game data.** The converted files are made from your copy of the game: they
are for your own use and must never be shared.

> [!NOTE]
> This is an independent project, not affiliated with or endorsed by Bethesda or Sony. It is work in progress: it
> can't be played from start to end yet. See "What works" below.

## What you need

| | |
|---|---|
| A PS Vita | that runs homebrew (HENkaku, h-encore or Enso) with [VitaShell](https://github.com/TheOfficialFloW/VitaShell) |
| Memory card | about **7 GB free**, or **9 GB** with the add-ons (2 GB less without the extra voices: then most people outside Riverwood and Whiterun are silent) |
| A computer | a **Mac** (macOS 12 or newer, Apple silicon or Intel) or a **Windows PC** (Windows 10 or 11, 64-bit), with about **17 GB free** while converting, 20 GB with the add-ons (7 to 9 GB after) |
| Skyrim | installed with Steam: the **2011** game (with or without its DLCs, or the Legendary Edition), the **Special Edition** or the Anniversary Edition ([what to know](#special-edition)) |
| ffmpeg | for Skyrim's music, voices and the logo film before the title. Mac: `brew install ffmpeg` ([Homebrew](https://brew.sh)). Windows: the installer offers to install it (`winget install Gyan.FFmpeg`) |
| Python 3 | Mac: comes with the Xcode command line tools (`xcode-select --install`). Windows: included in the download |
| A USB cable | to copy the files to the Vita |

Linux is not packaged yet; from a checkout the same tools build and run there with GCC or Clang (see the README).
ffmpeg comes from the distribution (`apt install ffmpeg`), and the installer finds a Vita mounted under
`/media/<you>` or `/run/media/<you>`.

## Install

1. Unzip `OpenSK-Vita-<version>-macos.zip` (Mac) or `OpenSK-Vita-<version>-windows.zip` (Windows: right-click it,
   **Extract All…**).
2. Start the installer.
   - **Mac:** double-click **Install OpenSK-Vita.command**. If macOS refuses ("unidentified developer"), right-click
     it, choose **Open**, then **Open** again. Or, in Terminal, in that folder: `sh opensk-install`.
   - **Windows:** double-click **Install OpenSK-Vita.bat**. If Windows shows "Windows protected your PC", choose
     **More info**, then **Run anyway** (the programs are not signed). If your antivirus takes a file out of `bin\`, see
     [Windows Security names a converter](#windows-security-names-a-converter).
3. The installer's first screen shows what is ready (✔, on Windows √) and what is missing (✘, on Windows ×), and
   suggests the next step.

   ```
    OpenSK-Vita installer                                              0.1.0 (abc1234)
    Status
    ✔ Skyrim data   /Users/you/Library/Application Support/Steam/steamapps/common/Skyrim/Data
    ✔ ffmpeg        /opt/homebrew/bin/ffmpeg
    ✔ Language      English
    ✔ Converters    /Users/you/Downloads/OpenSK-Vita-0.1.0/bin
    ✘ Converted     not converted yet (/Users/you/OpenSK-Vita-install)
    ✔ Game (VPK)    /Users/you/Downloads/OpenSK-Vita-0.1.0/OpenSKVita.vpk
    ✘ Vita          not connected: VitaShell, press SELECT, choose ux0: (USB cable)

    Next: convert the game (4).
   ```

4. **Convert the game** (menu 4). The installer finds Skyrim in Steam's libraries; if it is somewhere else, choose
   it with menu 2 (you can drag the folder from Finder or File Explorer into the window). If your copy of Skyrim holds
   more than one language, the installer asks once which one the game shall have; Settings changes it later, and
   the parts with texts in them are then converted again. On Windows, if ffmpeg is
   missing, Convert offers to install it with winget. Converting reads your Skyrim files and never changes them.
   It takes a few minutes: 3 on an M4 Pro Mac, more on older computers. Several parts run at the same time, on all
   processor cores. The walled cities' precomputed visibility ends last and is optional (Settings: City visibility;
   the game runs without it, a little slower in the cities). It is computed on the graphics card; without one that
   has Vulkan it takes an hour or more. Press `q` to stop; choosing Convert again continues where it stopped. Once
   only the visibility is left you can stop and copy to the Vita, and let it finish another time.
5. **Connect the Vita**: open VitaShell, press **SELECT**, choose **ux0:** and plug the USB cable into the computer.
   The Vita's memory card shows up in Finder (Mac) or as a drive such as `E:` in File Explorer (Windows).
6. **Copy to the Vita** (menu 5). The VPK goes to `ux0:OpenSKVita.vpk`, the converted files (about 6.5 GB) to
   `ux0:data/opensk/`. Files that are already there and the same are skipped. Every copied file is read back from
   the card and compared, so a bad copy is found before you start the game.
7. In VitaShell press **CIRCLE** to leave USB mode. Go to `ux0:`, select `OpenSKVita.vpk`, press **CROSS** and
   install it. Afterwards you can delete the `.vpk`; it is only the installer package.
8. Close VitaShell (hold the PS button, close it: an app suspended in the background slows the game down) and start
   **OpenSK Vita** from the LiveArea.

## Updating

Unzip the new release and start its installer. It remembers your settings (`~/.opensk/installer.json`; on Windows
`C:\Users\<you>\.opensk\installer.json`).

- **Convert** again (menu 4). The first screen calls the converted files "outdated" when the new release needs newer
  ones, and Copy waits for them. Only the outdated parts and what depends on them are made again.
- **Copy to the Vita**: only files that changed are copied. If the game is already installed, the installer offers to
  replace the installed program directly, so you don't need to install the VPK again. The picture and the version on the
  LiveArea stay the old ones then: the Vita keeps its own copy of them and renews it only when `OpenSKVita.vpk` is installed.
  Which version really runs is written on the title screen and in the game under **START > System**.
- **Remove test and old files** (menu 7) afterwards: it finds data files an older release made that the new one no
  longer does (the game would still load them).

Your saves (`ux0:data/opensk/saves/`) are never touched.

## Without the menu

Every step also runs as a command (`sh opensk-install --help`; on Windows `opensk-install.bat --help` in a terminal
in that folder):

```sh
sh opensk-install status                     # what is ready and what is missing
sh opensk-install convert --data "/path/to/Skyrim/Data" [--lang German] [--no-pvs] [--no-extra-voices]
sh opensk-install copy [--vita "/Volumes/PS Vita"] [--update-eboot]     # Windows: --vita E:
sh opensk-install verify                     # read everything back from the Vita and compare
sh opensk-install clean                      # remove test switch files and old data files from the Vita (asks first)
```

The conversion itself is `scripts/convert_all.py` (`--help` lists its options and stages); its logs are in
`<output folder>/logs/`.

## Windows Security names a converter

Windows Security has taken converters of some releases away as `Trojan:Win32/Wacatac.H!ml`. The `!ml` means that a computer
model guessed it from the look of the file, not that a known virus was found: the converters are new programs without a paid
signature that few people have run so far. Don't take our word for it:

1. Download only from [the releases page](https://github.com/j-w-i/OpenSK-Vita/releases), and check that you have the file
   we published. In PowerShell, in the folder with the download:

   ```powershell
   Get-FileHash .\OpenSK-Vita-<version>-windows.zip
   ```

   The result must be the line for that file in `OpenSK-Vita-<version>.sha256` on the same page (capital or small letters
   don't matter). `SHA256SUMS` in the unzipped folder lists every single file in the same way. **If a sum differs, delete the
   download and don't run it.**
2. If they are the same and you want to go on, restore the file in **Windows Security > Virus & threat protection > Protection
   history** and convert again; the installer names the file that is missing. Leave the protection itself switched on.
3. You can have Microsoft look at the file: <https://www.microsoft.com/wdsi/filesubmission>, "Submit a file for malware
   analysis" as a home customer, "Incorrectly detected". That also helps everybody after you.

You can also build the converters yourself from the source: the README says how. They read your Skyrim folder, write the
output folder, need no administrator rights and don't use the network.

## Dawnguard, Hearthfire and Dragonborn

The installer converts the add-ons it finds in your Skyrim's Data folder and lists them under **Add-ons** on its first screen.
There is nothing to choose, and the game plays the same without them.

- A saved game made without the add-ons goes on with them: they begin in it as they do in Skyrim. A saved game made with an
  add-on needs it from then on.
- Bought them later? Install them in Steam, then convert and copy again.
- `--dlc none` leaves them out.

## Special Edition

The installer finds the Special Edition by itself. When both editions are installed it takes the 2011 one; Skyrim Data folder
(menu 2) changes that. On the Vita it is the same game either way:

- You get the 2011 game's look: its weather, light and picture sizes, and about as much grass. The Special Edition's god rays
  and its sharper pictures are not used.
- A few plants, rocks and everyday things keep the shapes Bethesda gave them in the Special Edition.
- The menus are the Special Edition's own. They name the buttons as a PlayStation 4 does (OPTIONS is START), and the system
  menu has two more rows: Quicksave, and Installed Content, which stays grey.
- Dawnguard, Hearthfire and Dragonborn are always part of it (`--dlc none` leaves them out).
- Survival Mode comes along when its two files (`ccQDRSSE001-SurvivalMode.esl` and `.bsa`) are in the Data folder: Skyrim
  downloads them once, from Creations in its main menu. In the game it is off until you turn it on: START, System, Settings,
  Gameplay, Survival Mode.
- The Creation Club's other additions are left out, also those of the Anniversary Edition. Mods are not supported.
- It has the texts of nine languages but only the voices of the one Steam installed. The installer asks which texts you want.
- Going from one edition to the other converts everything again.

## If something goes wrong

| Problem | What to do |
|---|---|
| "no Skyrim.esm here" | Choose Skyrim's **Data** folder: the one with `Skyrim.esm` and the `Skyrim - *.bsa` files. |
| "missing Skyrim - Textures3.bsa ..." | Steam hasn't finished downloading, or a file is gone: in Steam, Skyrim > Properties > Installed Files > Verify. |
| "ffmpeg not found" | Mac: `brew install ffmpeg`. Windows: choose Convert and let it install ffmpeg, or `winget install Gyan.FFmpeg`. Then press `r` in the installer. |
| A conversion stage failed | The message names its log (`<output folder>/logs/<stage>.log`). Convert again to retry from that stage. |
| No Vita found | VitaShell must be in USB mode (SELECT, ux0:). The card appears in Finder, or as a drive in File Explorer. If the installer does not see it, type its path when asked (for example `/Volumes/PS Vita` or `E:`). |
| "not enough space on the Vita" | Free space on the memory card, or turn off Extra voices (Settings) and convert again. |
| A file "did not copy correctly" | Reconnect the cable and copy again; only the bad files are copied. Don't start the game before the check passes. |
| The game says its files were made by an older version, are not finished or are missing | Convert with this version's installer (only what changed is converted again), then copy to the Vita. If you copy by hand, copy `opensk_manifest.txt` as well: the game checks its files against that list. Your saves are kept. |
| The game says "app init failed" | The converted files are not where the game looks. Run "Check the copy on the Vita" (menu 6). The game reads `ux0:data/opensk/`, or the folder named in `ux0:data/opensk/data_root.txt`. |
| The game starts in a test or benchmark mode | Run "Remove test and old files from the Vita" (menu 7). |
| The game stops on a black screen | Close every other app (hold PS) and start it again. If it repeats, the log is `ux0:data/opensk/log.txt`. |

## What works

The whole map, the cities and the interiors load as you walk. The main quest, Skyrim's own menus, and fighting with
blades, bows, staffs, spells and shouts work. Many other quests haven't been tested yet. Skyrim in German, French, Italian,
Spanish, Polish, Czech, Russian, Japanese or Chinese is converted too, but we could only test English. Most places hold 60 fps on a Vita; High Hrothgar, Solitude and a few dungeons still
drop frames.

## Feedback

Tests don't cover the whole game, so you may find problems. Please report them as a
[GitHub issue](https://github.com/j-w-i/OpenSK-Vita/issues) with:

- what happened and what you expected, and where in the game (the place, the quest, what you were doing);
- `ux0:data/opensk/log.txt` from the Vita (copy it over USB with VitaShell);
- your Vita model, and the release version (the installer's title line, or `VERSION` in its folder).

Never attach converted game files (`.osk`, `.oswf`, `.oswz`, `intro.mp4`): they are made from Skyrim's data.

## Controls

| Button | Does |
|---|---|
| Left / right stick | Move / look |
| CROSS | Use, talk, open |
| CROSS (held) | Pick up a loose thing, drag a body; CROSS again lets go |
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
| Touchscreen, rear pad | Nothing, until you give their halves an action in START > System > Controls |

The full list is in `CONTROLS.md`.

## License

OpenSK-Vita's own code is under the MIT license (`LICENSE`). It doesn't cover Skyrim: its files, and everything the
converters make from them, belong to Bethesda. Please never share converted files.

## Third-party code

[meshoptimizer](https://github.com/zeux/meshoptimizer) (MIT, `licenses/meshoptimizer.md`) is built into the converters.
The Windows download also carries [Python](https://www.python.org) (`licenses/python.txt`),
[windows-curses](https://github.com/zephyrproject-rtos/windows-curses) (`licenses/windows-curses.txt`) and, built into
the converters, [zlib](https://zlib.net) and the MinGW-w64 runtime (`licenses/zlib-and-mingw.txt`).
