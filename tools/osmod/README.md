# OpenSK-Vita mod loader

This branch adds a startup menu for locally approved OSMOD2 mesh and texture packs. It builds on [OpenSK-Vita 1.5.1](https://github.com/j-w-i/OpenSK-Vita/tree/99e76d343fd583979134c55f9ccd9fced1811fb2). The catalogue starts empty. Without a listed package on the device, startup continues as usual.

## Reviewing the code

| Component | What to check |
| --- | --- |
| [Package reader](../../engine/app/vita/osmod.c) | Looks up approved IDs, checks dependencies and conflicts, and saves selections |
| [Startup picker](../../engine/app/vita/package_menu.inc.h) | Uses the built-in font before the game interface loads |
| [Asset validation](../../engine/app/vita/dynamic_data.inc.h) and [stream reader](../../engine/app/vita/scan_io.inc.h) | Check indexes, mesh and texture headers, byte ranges and payload checksums |
| [Application startup](../../engine/app/app.c) and [archive search](../../engine/asset/pak.c) | Mount selected packages before streaming and keep their assets ahead of base archives, even when the latter load later |
| [Preview merge](../../engine/app/vita/mod_tails.inc.h) | Adds optional low-resolution texture previews at startup |

## Running the host tests

Run these commands from the repository root on Linux or WSL with Python 3.9+ and GCC. The second run uses the address and undefined behaviour sanitizers.

```sh
python3 -B tools/osmod/tests/run.py
python3 -B tools/osmod/tests/run.py --sanitize
```

The tests generate temporary packages, simulate menu input and check the engine's archive reader. They cover missing and unlisted files, cancellation, saved preferences, dependencies, duplicate IDs, invalid checksums, conflicts, preview merging, the 32-package limit, asset priority and unmounting. They require no game data.

## Trying a package on Vita

Build this branch with the upstream VitaSDK setup and Vita preset. It uses the upstream application ID. Back up your app and saves or use a test installation.

1. Choose a trusted OSMOD2 mesh or texture package. Kind 1 holds regular assets. Kind 6 adds a preview table. The filename stem must match the package ID.
2. Run the following command from the repository root with your own file path. Include all packages to approve on the same command line.

   ```sh
   python3 -B tools/osmod/approve.py /path/to/Forest.osmod > approved.txt
   ```

3. After the command succeeds, copy `approved.txt` and the listed files to `ux0:data/opensk/mods/`. Leave the base archives in place.
4. Launch normally. Use **Up/Down** to select, **X** to toggle and **Start** to check and apply. **Circle** cancels verification or skips the picker for this launch. Automated launches that skip the title also skip the picker.

The menu displays approved package IDs. The loader saves selections in `ux0:data/opensk/osmod-review.ini`. Remove the approval list to restore normal startup. Regenerate the list if you change a package.

## Limits

- An approval line contains an ID, a space and eight hexadecimal digits. The CRC32 covers the 324-byte metadata and the first 60 footer bytes, including the payload checksum. Checksums detect accidental changes. Only approve packages whose contents you trust.
- The loader accepts up to 32 packages. Each can have up to 4,096 assets, 128 MiB of payload, two dependencies and two declared conflicts. Metadata flags must be zero. Preview tables have a 2 MiB limit per package and an 8 MiB total limit.
- Unresolved dependencies, conflicts, overlapping asset keys, cancellation or failed verification keep the selection from loading. Keep files unchanged during play.
- Rendering, startup time and memory use still need testing on a real Vita. Compatibility with later upstream revisions remains unverified.
