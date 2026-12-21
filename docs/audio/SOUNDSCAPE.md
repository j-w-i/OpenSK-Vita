# Soundscape (Agent H2)

Labels: **[D]** checked against the user's Skyrim.esm/Update.esm, **[M]** engine model (not verified against
the PC game), **HOST** = measured on the development Mac (Apple M4 Pro), **EMULATOR** = Vita3K. No real-Vita numbers.

## Pipeline

```
osk-soundscape --data "<Skyrim>/Data" [--out ~/OpenSK-Vita-data] [--music music.osk]
  -> soundscape.osk (one OSSC payload, key OSK_SSC_KEY) + soundscape_report.txt     (0.13-0.5 s HOST)
```
Runtime: `engine/audio/soundscape.{h,c}` (part of the audio module, main thread). App call site:
`osk_soundscape_update()` in `engine/app/app.c` `audio_frame()`; the first call mounts `soundscape.osk`
through the audio pak mount (4th of `OSK_AUDIO_MAX_PAKS`) and reads the table into the audio heap (about 800 KB).

Format: `shared/include/osk/soundscape.h` (v1 with the extension blocks OSX1: rooms, water, categories; OSX2: cue points
and finales, music of whole worlds). A table without OSX2 still loads: no finales, one world default.

## Converted data (full run, HOST)

| Item | Count |
|---|---|
| music types (MUSC) / tracks (MUST) | 50 / 258 (9 ANAM files not in music.osk: dread tests, lute, Night05b) |
| tracks chosen by the opponent (GetIsCreatureType dragon on the target) | flags DRAGON / NO_DRAGON |
| worlds / with music of their own (WRLD ZNAM) | 37 / 27 |
| regions with RDAT type 7 (sound) data / RDSA entries | 60 / 687 |
| WTHR SNAM weather sounds | 30 |
| cells (all exterior cells with music, regions, sounds or a location, and interiors) | 8611 (708 with music, 7 of them by location) |
| positional emitters | 14447 |
| footstep rows (Havok material CRC -> walk/run/sneak SNDR) | 39 (3 materials fall back to dirt) |

## Record facts used [D]

- MUSC: `FNAM` flags (0x01 plays one selection, 0x02 abrupt, 0x04 cycle tracks, 0x08 keep order, 0x20 ducks),
  `PNAM` u16 priority + u16 ducking (1/100 dB), `WNAM` f32 fade, `TNAM` MUST list. Exploration types list
  silent tracks (`_MUSExploreSILENT30` ...) between real ones: that is where Skyrim's pauses come from.
- MUST: `CNAM` 0x6ED7E048 single, 0xA1A9C4D5 silent, 0x23F678C3 palette; `FLTV` duration, `DNAM` fade-out,
  `ANAM` path (".wav" in the record, ".xwm" in the BSA), `SNAM` palette children (zeros skipped), `CTDA`.
- Time conditions are CTDA function 18 (GetCurrentTime): day `>= 8 AND <= 18`, night `>= 22 OR <= 5`, town day
  `<= 22 AND >= 5`. Op byte: compare = op >> 5 (0 ==, 1 !=, 2 >, 3 >=, 4 <, 5 <=), bit 0 = OR. OR binds tighter
  than AND. Flattened offline to 48 half-hour bits.
- REGN: `RDAT` {u32 type, u8 override, u8 priority}; type 7 = sound: `RDMO` music type, `RDSA` 12-byte entries
  {sound, flags (1 pleasant, 2 cloudy, 4 rainy, 8 snowy), f32 chance}.
- CELL: `XCLR` region list, `XCMO` music type, `XLCN` location. Riverwood's exterior cells have **no** XCMO;
  their XLCN is RiverwoodLocation (keyword LocTypeTown). MUSTownTest (day/night town tracks) is the XCMO of 80
  cells. WeatherFalkreath/region 0002A72D carry `RDMO MUSExploreForestPine`.
- WTHR `SNAM` {sound, u32 type 0 default / 1 precipitation / 2 wind / 3 thunder}.
- Footsteps: FSTS `XCNT` (walk, run, sprint, sneak, swim counts) + `DATA` FSTP list; FSTP `DATA` IPDS, `ANAM`
  tag; IPDS `PNAM` {MATT, IPCT}; IPCT `SNAM` sound; MATT `PNAM` parent (fallback chain). Set used:
  FSTArmorLightFootstepSet (00021486). Havok material CRC -> MATT editor id uses the NifSkope
  SkyrimHavokMaterial names; all 31 CRCs present in collision.osk are covered.

## Runtime models

Music (`engine/audio/music.{h,c}`, checked against the original's own rules [D])
- What a place wants: cell XCMO; else its location's NAM1, up through the parent locations (resolved by the converter);
  indoors that is all; outdoors else the highest-priority region with RDMO; else the world's ZNAM. Tamriel's is
  `_NONE`: silence where no region has music.
- Wanted types are a list by priority (lower number first, the newest first among equals): the place, MUSCombat while
  the player fights, what scripts add (`MusicType.Add/Remove`, saved in the `MUSC` chunk), and the game's own events
  (`engine/app/app_sound.c`: places found, words of power, a new level, the skills menu, death).
- A type that ducks starts at once and lowers the one under it by its PNAM over 6 s; that one plays on and comes back over
  8 s. Others replace it: a track without cue points fades out over its type's WNAM under the new one; a combat track
  goes on to its next cue point (FNAM), then its finale (BNAM, 3 s in, 6 s out); a palette ends in silence for the rest
  of its FLTV.
- Combat tracks are chosen by the opponent: dragon or not. MUSCombatBoss and MUSCombatCivilWar come from scripts only.
- Tracks: "cycle" goes round a shuffled list ("keep order": unshuffled), others pick at random, not the same twice; the
  next one follows without a gap (pauses are silent tracks in the list); "plays one" leaves the list after one.
  Usable = the hour fits and the file exists. A palette plays up to three layers at once, each from its own list (SNAM,
  split at the empty entries), and starts over after FLTV.
- Menus stop the game but not its sound: music and fades run on real time.

Ambience
- Regions of the listener's cell (XCLR). RDSA entries filtered by the weather class bits (from the env weather
  flags, pleasant if none) and the SNDR's GetCurrentTime mask.
- Looping descriptors = continuous beds (fade 2.5 s in/out, max 12). Non-looping entries roll `chance` once
  every 4 s [M] and play 600-1800 units around the listener (3D) or flat.
- Weather: looping SNAM sounds of the current weather at `transition` and of the previous one at
  `1 - transition`; precipitation scaled by rain/snow, wind by 0.4 + 0.6 wind speed [M]. Thunder and other
  non-looping weather sounds: Poisson rolls, rate = thunder x (0.03 + 0.2 frequency) per second [M].

Emitters
- Cells within +-1 grid of the listener (exteriors), or the interior cell. Range = descriptor max distance
  (1024 for non-3D). Nearest 12 kept; looping descriptors loop, one-shots repeat every 4-12 s [M]. Initially
  disabled refs are skipped (enable state is not simulated). Scan every 0.25 s.

Footsteps
- Grounded player with horizontal speed > 20 u/s; stride = 40 + 0.2 x speed units [M]; sneak / run (> 260 u/s
  or sprinting) / walk; landing (vz < -150) plays a run step. Material = `ground_material` CRC from the caller,
  0 = MaterialDirt row. The app passes 0 today (instance collision is not loaded in the app and
  `OskRayHit` carries no triangle); `osk_soundscape_colshape_material()` resolves a CRC from an OSKH part +
  triangle once the probe reports them.

## Measurements

HOST, `build/host/tests/soundscape_render` (Riverwood, scripted walk, synchronous mixer, 800-frame calls):

| Scene | Mixer avg / peak per 800 frames | Voices max | Soundscape update avg / peak |
|---|---|---|---|
| baseline (old placeholder: one looping track), 900 s | 2.0 / 41 us | 1 | - |
| day, clear, 120 s walk | 7.8 / 27 us | 6 | 0.4 / 82 us |
| night, SkyrimStormRain, 120 s | 9.6 / 43 us | 8 | 0.3 / 47 us |
| evening -> night, 900 s | 8.1 / 33 us | 7 | 0.3 / 60 us |

The soundscape adds about 6-8 us of HOST mixer time per 16.7 ms of audio (0.04 % of a core). The update peak is
the first frame (pak mount + table read). Renders: `~/OpenSK-Vita-data/captures/soundscape_riverwood_*.wav`
(derived audio, not committed). Day render: mean -28.7 dB, max -10.7 dB; storm: mean -22.2 dB, max -4.2 dB.
The 900 s run shows MUSTownDay05 -> MUSTownDay01 -> MUSTownDay02 and the switch to MUSExploreNight01 after 22:00.

EMULATOR (Vita3K, `scripts/vita3k_run.sh`, full app at the Riverwood spawn, player idle, 141 s, correctness only):
soundscape.osk mounted as the 4th audio pak, table loaded (50 types, 258 tracks, 842 cells, 8306 emitters),
music `MUSTownTest / MUSTownDay05` at 12:00, 2 region beds, 12 region one-shots, 3-5 voices, 1-2 streams,
0 underruns. Logged update peak 3.4-4.3 ms and mixer peak 2.7-3.3 ms are emulator figures (the update peak
includes the first-frame table read); no emitter within range of the spawn point, no footsteps (idle).

## Known limits
- SNDR conditions other than time are not looked at.
- Footstep set is fixed (light armour); the player's equipped ARMA `SNDD` set is not resolved.
