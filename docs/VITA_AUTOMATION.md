# Unattended Vita hardware runs

`scripts/vita_auto.sh` runs a HARDWARE benchmark on the real Vita over WiFi with nobody at the console:

1. Builds the VPK, keeps the ELF in `build/vita_deployed/<build id>/` for crash decoding.
2. Uploads `eboot.bin` into the installed app (`ux0:app/OSKV00001/`). With `--paks`, also uploads changed paks.
3. Writes the triggers: `route.txt`, `gpu_matrix.txt`, `autoexit.txt`, `mute.txt`. Then it launches the app.
4. Polls every 20 s:
   - `run_done.txt` means finished.
   - A new `ux0:data/psp2core-*.psp2dmp` means a crash.
   - A log that hasn't grown for 5 min means a hang.
5. Downloads everything to `bench/hardware/engine_<date>_<build>[_crash|_hang]/`.
   - Finished runs are imported (route table plus `gpu_matrix_report.md`).
   - Crash dumps are decoded with `scripts/vita_core.py` into `crash.txt`: thread, file:line, stack.
6. Removes the triggers, so a manual launch shows the title screen with sound. Kills the app and shows a silent
   macOS notification.

```
scripts/vita_auto.sh                 # build + routes + GPU matrix (~25 min)
scripts/vita_auto.sh --no-matrix     # routes only (~6 min)
scripts/vita_auto.sh --paks          # also upload changed paks (WiFi: large paks take minutes)
scripts/vita_auto.sh --pak meshes.osk  # always upload this pak (--paks compares sizes only: a same-size
                                       # re-layout, T-R2 relayout_paks.sh, would be skipped)
```

The build must be a clean commit. The build id comes from `cmake/build_id.cmake`; a "+" suffix means uncommitted
changes, and the script refuses such builds unless `--allow-dirty` is passed. This keeps HARDWARE results labelled
exactly.

## Large paks: use USB

On 2026-12-08 the Vita's WiFi link measured 3–75 KB/s by FTP (20% packet loss, ~1.8 s ping), and a 340 MB
upload broke. `vita_auto.sh` uploads at most 64 MB of paks per run and prints the USB command for anything larger:

1. Put VitaShell in USB mode.
2. Run `scripts/stage_vita_hw.sh /Volumes/<vita> --no-routes --pak meshes.osk ...`. `--pak` copies even when the
   size is unchanged; T-R2 re-laid-out paks keep their size.
3. Exit USB mode.
4. Run `scripts/vita_auto.sh` (only `eboot.bin` goes over WiFi).

Moving the Vita closer to the router helps everything: results downloads and polling too.

## One-time Vita setup (about 2 minutes)

The tool is [vitacompanion](https://github.com/devnoname120/vitacompanion) 1.05 (MIT, user plugin only).
- It runs an FTP server on port 1337 and a command server on port 1338 (launch / kill / reboot / screen).
- It keeps the Vita from sleeping by default.
- sha256 of the 1.05 `vitacompanion.suprx`: `be37ada2d77a02ef6b7b3f13457c00152c4d27f9c062b6c6fea18177739c00a8`.
  It was copied to `ux0:data/vitacompanion/vitacompanion.suprx`.

Steps:
1. In VitaShell, open `ur0:tai/config.txt` (press X on it, then the text editor). Add this line directly under the
   `*main` line, then save:
   ```
   ux0:data/vitacompanion/vitacompanion.suprx
   ```
   Do not create `ux0:tai/config.txt`. taiHEN would use it instead of `ur0:tai/config.txt` and drop the existing
   plugins.
2. Reboot the Vita.
3. Connect the Vita to the same WiFi network as the Mac.
4. Optional: Settings → System → Power Save Settings → standby off (the shortest choice is 30 min). vita_auto sends
   vitacompanion `nosleep on` + `screen on` before every launch, and the engine power-ticks at boot, every 60 frames
   and (unattended runs) from its heartbeat thread. Without that, after 30 idle minutes the Vita suspended the app
   about 13 s after launch: every thread frozen, no crash dump, log and heartbeat.txt stop (2026-12-08).
5. OpenSK-Vita must be installed once from the VPK (title OSKV00001). After that only `eboot.bin` is replaced.

Known failure (2026-12-09 09:38): `launch OSKV00001` answered "Launched." but the app was not running seconds later
(`kill` answered "cannot kill the app"), no log.txt even with `log_sync`, no crash dump, the user saw a black screen.
The last known-good eboot (bc90a18, which ran routes at 08:20) failed the same way, so the cause was the Vita's state,
not the build. vita_auto reports it as `hang` with an empty result folder. Look at the screen (a system dialog?) and
power-cycle the Vita by hand; do not use vitacompanion `reboot` unattended (a non-Ensō unit loses the plugin).
Again at 10:12 on build 3c431ee, after the user closed the stuck app: the log stayed at 0 KB and the run ended "offline"
(WiFi dropped for 2 min, the Vita answered again a minute later). The Vita's ux0 now has apps and data installed between
08:50 and 09:40 the same morning (Vita clock 11 h behind): OMWV00001 + ux0:data/openmw, SPRMRWRLD + ux0:data/smworld,
ADRINSTAL (Adrenaline installer), Easy_Plugins, AutoBoot, and a crash dump of PSP title NPEZ00104. Likely cause: another
application (Adrenaline / a PSP title / AutoBoot target) holds the foreground, so launching OSKV00001 opens a system
"close the other application?" dialog nobody answers. Not closed remotely (vitacompanion `destroy` would end someone
else's app). Fix by hand: close the other app on the Vita, check AutoBoot is not set, then rerun vita_auto.
**Close every other application before HARDWARE benchmarks (2026-12-09).** From 12:31 to 14:25 every run was
0.7–2.9 ms slower on the GPU than at 11:28 (riverwood_interior 17.4–17.7 vs 14.8 ms). The same old build rerun was
equally slow, and the clocks read back at maximum (444/222/222/166), so it was neither code nor clocks. After the user
closed VitaShell (it had been opened for USB staging and was suspended in the background), the vita2 run at 14:44 was
back to 14.8 ms. A suspended application costs GPU time and memory bandwidth. Compare only runs taken with the same
set of background apps, and compare A/B runs only within one session.

NEVER send vitacompanion `destroy` (close all applications): tried once at 10:40 to clear the suspected foreground
app, the command did not return and the Vita powered off (the user restarted it by hand).

Undo: delete the line from `ur0:tai/config.txt` and reboot. If a plugin ever stops the shell from starting, boot
while holding L (Ensō / HENkaku safe boot skips plugins). Then remove the line.

The Mac finds the Vita by scanning the local /24 for port 1338 and saves the address in `.vita_ip` (git-ignored).
`--ip` or `$VITA_IP` overrides it.

## Engine triggers (ux0:data/opensk/)

| file | effect |
|---|---|
| `route.txt` | benchmark routes (also skips the title screen) |
| `gpu_matrix.txt` | GPU attribution matrix after the routes |
| `route_seq.txt` | with `route.txt`: `DIV FIRST COUNT [ROUTE]`: every frame from FIRST on, COUNT of them, at 1/DIV size (2 or 4) while the game keeps its speed, of route number ROUTE (0 = the first; without it, of every route) → `seq_<route>.raw`. `scripts/seq_flicker.py` finds light that jumps in it. `4 0 300 0` takes 5 s and 39 MB |
| `autoexit.txt` | exit the app when every requested benchmark has finished. Such a run saves to `saves_test/` and neither sees nor touches the player's saves |
| `die.txt` | "N K", with `intro.txt` and `bot.txt`: the test player plays N seconds, dies, the last save loads by itself, a picture (`shot_80NN.bmp`) 4 s after the arrival; K times. "die:" lines in the log give place, health and markers before and after |
| `mute.txt` | master volume 0, so the Vita speaker stays silent during walk-away runs |
| `bot.txt` | with `intro.txt`: a test player follows the quest markers. `1` with Hadvar, `2` with Ralof; `2 X Y RANGE SECONDS` also waits at that place for so long |
| `ffwd.txt` | with `bot.txt`: `N` steps of 1/30 s of game for every picture (2 to 32), so a main-quest run takes a fraction of its time. Shows whether the game gets through on the Vita, says nothing about speed |
| `script.txt` | a scripted player: the same steps as the simulator's `OSK_SIM_SCRIPT` (`engine/app/app_script.h`), one a line: `use REF`, `press down+cross`, `wait 2`, `console setstage 4E50D 160`, `shot` (`shot_7000.bmp`, `shot_7001.bmp` ..). "script:" lines in the log tell what each step found. The run ends after it |
| | Measuring in a script: `pace T 0` gives frames, late frames and what a slow one was made of for T seconds; `pace T` with the graphics chip's times stalls every sixth frame by itself. `cost T` and `parts T` say what the picture is made of, `mem` how much memory is left. `mode N` and `brightness V` (0 to 1, 0.5 = as it is) set what the settings menu sets |
| `data_root.txt` | another folder for the converted files, e.g. `ux0:data/opensk_dlc/`; the saves stay where they are |
| `watch.txt` | with `intro.txt`: `REF [SECONDS]` (hex reference id, default 5 s). Every so many seconds, and when the actor lands or shouts, the view goes to it for 45 frames, a picture is saved (`shot_<frame>.bmp`) and a `watch:` line logged. The camera leaves the player for a place with a clear view; every other picture is through the player's eyes when he can see it |
| `capture.txt` | `X Y Z YAW PITCH HOUR [WEATHER] [cell=HEX \| world=HEX] [play]` (degrees, yaw 0 = north): goes there, pictures at the frames in `shots.txt`, ends after the last one. Without `play` the camera is pinned and the HUD is off; with `play` the player stands at that place and the game goes on, so the enemies there fight |
| `env.txt` | one `NAME=VALUE` per line: the switches the host tests set as environment variables, e.g. `OSK_FIGHT_TRACE=1`, `OSK_PEOPLE_LOG=1` (who every levelled person turned out to be), `OSK_CONSOLE_RUN=player.setlevel 30;...` (console commands at the start) |
| `dragon_trace.txt` | logs what dragons do (`OSK_DRAGON_TRACE` on the host); `scripts/dragon_trace.py LOG` reports hangs, spins, jumps and disappearances |
| `run_done.txt` | written by the engine at completion (build id, status, seconds) |

## Crash dumps

`scripts/vita_core.py DUMP ELF` rebases addresses using the module segments in the dump. The loader puts the text
at 0x81009000, not the ELF's 0x81000000. The output is the crashed thread, its stop reason, PC/LR as file:line,
registers that point at module data symbols, and probable return addresses from the stack. It needs the ELF of the
build that ran, which `vita_auto.sh` keeps per build id.

## Over the cable (OSK link, 2026-12-11; not yet run on a Vita)

`scripts/vita_auto.sh` (Wi-Fi, vitacompanion) is out of use: vitacompanion is switched off on the Vita since 2026-12-11 and
stays off unless the user agrees. `scripts/vita_usb.py` does the same over the USB cable, without a boot plugin:

- `tools/usblink` builds two modules: `osk_link_k.skprx` (makes content manager mode let go of the USB port) and
  `osk_link.suprx` (in the system shell: the firmware's USB serial port, commands to open / close the game and move files).
- They are loaded by the game at its start, only when `ux0:data/opensk/link/on.txt` exists (`engine/app/vita/usblink.c`),
  so no tai config changes. They last until the Vita restarts, stay after the game closes, and hold no power lock; the
  Mac asks for "no sleep" for the length of a run only. `on.txt` is renamed to `tried.txt` while loading, so a load that
  brings the Vita down is not tried again.
- While the link is on, content manager mode does not start. VitaShell's USB drive mode and the link want the same port:
  switch the link off first (`vita_usb.py off`). If VitaShell takes it while the link holds it, the firmware keeps it:
  every start after that fails with `port not started 0x80243002` in `link.log`, through game restarts, and only a
  restart of the Vita gives it back (measured 2026-12-29).

Unattended stretches: `vita_usb.py awake HOURS` keeps the Vita out of automatic standby for that long (the link power-ticks
every 5 s). The end time is kept in `~/.opensk/vita_awake_until` (shared by all checkouts and worktrees), and `vita_usb.py run` keeps to it instead of handing the
Vita back to standby when a run ends. It lasts until the link stops (`off`, or a Vita restart); `awake 0` ends it.

Set-up: Vita in USB drive mode, `vita_usb.py install`, eject, open the game once with the cable in. Then
`vita_usb.py status`, and for example `vita_usb.py run --eboot --routes bench/routes_full --tag NAME`. After a restart of the
Vita, opening the game once brings the link back. Not possible from the Mac: waking a sleeping Vita, closing an error
message of the system (unknown whether an open one stops the next launch).

On Linux the system's own driver does not take the port: `cdc_acm` refuses the Vita's descriptor, so no `/dev/ttyACM*`
appears (adding the id with `new_id` does not bind it either). `vita_usb.py` then goes through libusb, which wants
`python3-usb` and read-write access to the device; one udev rule gives it:

```
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="054c", TAG+="uaccess"' | sudo tee /etc/udev/rules.d/70-psvita.rules
sudo udevadm control --reload
```

`uaccess` gives the device to whoever is logged in, which keeps the tool running as the user: under `sudo` its lock and
`vita_awake_until` would go to root's home, and the one-Vita-at-a-time lock would stop holding.

The link's own log on the Vita: `ux0:data/opensk/link/link.log`; the game's log has a `usb link:` line with the load results.
Only `ux0:data/opensk...` (not the saves), `ux0:app/OSKV00001/` and crash dumps can be written. Nothing touches the memory
card while the game runs.
