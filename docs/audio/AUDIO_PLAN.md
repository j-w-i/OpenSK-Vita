# Audio plan and status (Agent H)

Labels: **HOST** = measured on the development Mac (Apple M4 Pro), **EMULATOR** = Vita3K,
**SOURCE** = read in a document or header, not measured here. There are **no real-Vita numbers yet**.

## 1. Source data (Skyrim LE, measured on the user's install)

| Set | Files | Format | Duration |
|---|---|---|---|
| `sound/**.wav` | 4681 | PCM16; mostly 32 kHz mono (2922), also 8–44.1 kHz, some stereo | 11 221 s |
| `music/**.xwm` | 236 | xWMA (WMAv2), 48 kb/s stereo, 32/44.1/48 kHz | 15 961 s |
| `sound/voice/**.fuz` | 61 649 | FUZ = lip data + xWMA mono (about 32–48 kb/s) | – |

Band limit: music sampled across 14 tracks has 50 dB or more less energy above 11.5 kHz than
overall (HOST, ffmpeg high-pass + volumedetect); one voice line checked was 41 dB down.

## 2. Codec decision: IMA ADPCM everywhere, hardware decode not used in v1

| Option | CPU | Disk, all 236 music tracks | Setup / risk |
|---|---|---|---|
| IMA ADPCM, CPU | 1.4–1.5 ns/sample (HOST) | 358 MB at 22.05 kHz stereo | none; block-addressable, sample-exact loops, works on host |
| MP3/AAC via sceAudiodec | off the ARM cores (SOURCE) | about 255 MB at 128 kb/s (arithmetic, not built) | library/context setup, 1152/2048-sample frames, encoder delay breaks gapless loops |
| AT9 via sceAudiodec | off the ARM cores | smaller | needs Sony's encoder: not usable in this pipeline |

* Feasibility of hardware decode: libvitaSAS documents Codec Engine decoding of ATRAC9 and AAC in
  all application modes and MP3 in game applications
  (<https://github.com/GrapheneCt/libvitaSAS>, SOURCE). ElevenMPV, by contrast, decodes MP3 in
  software with libmpg123 (<https://github.com/joel16/ElevenMPV>, SOURCE). API:
  `psp2/audiodec.h` in VitaSDK.
* EMULATOR: `sceAudiodecInitLibrary(MP3)` and `sceAudiodecCreateDecoder` returned 0 from the test
  app. `sceSysmoduleLoadModule(SCE_SYSMODULE_AUDIOCODEC)` returned 0x805A1000 in Vita3K. No frames
  were decoded, so this says nothing about real hardware.
* Why not now: the CPU it would save is small (one 22.05 kHz stereo stream is 44 100 samples/s of
  ADPCM, about 0.06 ms of HOST core per second; even at a pessimistic 30x slower A9 that is
  around 0.2 % of one core; the 30x is an assumption, not a measurement). The gain would be disk
  space (about 100 MB), paid for with a second decode path that cannot be tested without hardware.
  `OSK_SOUND_MP3` is reserved in the format if card space becomes the constraint.

Policy: short sounds are held in memory as ADPCM; anything over 192 KiB, and all music, streams.

## 3. Conversion policy (`osk-audio`)

| Class | Max rate | Channels | Why |
|---|---|---|---|
| SFX / ambience | 32 kHz | mono if any referencing SNDR is positional (or unreferenced and not amb/ui/mus), else as source | 32 kHz is the dominant source rate, so most files are not resampled; positional sources must be mono to pan |
| Music | 22.05 kHz | as source (stereo) | source is band-limited below 11 kHz (see 1); halves size and decode cost |
| Voices | 22.05 kHz | mono | same; speech |

Never upsampled. `--sfx-rate/--music-rate/--voice-rate` override. The encoder is a width-4 trellis:
about +1 dB SNR over the greedy encoder on a 1264-SFX / 153-music / 666-voice subset; width 8 adds
only about 0.3 dB (HOST).

Voice selection: INFO → DIAL → quest editor id, default prefixes `DialogueRiverwood`,
`DialogueWhiterun`, `MQ101`, `MQ102`, `MQ103`, `FreeformRiverwood` (`--voice-quest`,
`--voice-prefix`, `--all-voices` change it). The shout words (`VoicePowers` lines) of the dragon and draugr voice
types (`crdragonvoice`, `cruniquealduin`, `cruniqueodahviing`, `cruniquepaarthurnax`, `crdraugrvoice`: 278 files,
+5.4 MB) are always taken; the engine speaks them with `osk_dialogue_shout_begin/_release` (issue #4). Generic NPC dialogue is **not** included by default in voices.osk; every other line is in voices_quests.osk and voices_generic.osk (section 8).

```
osk-audio --data "<Skyrim>/Data" --out ~/OpenSK-Vita-data
```

### Full run (HOST, 33 s wall)

| Pack | Content | Source | Output | SNR vs resampled PCM |
|---|---|---|---|---|
| `sounds.osk` | 4681 sounds (437 looping) + descriptor bank | 856.6 MB | 188.4 MB | 27.2 dB |
| `music.osk` | 236 tracks | 96.9 MB | 357.6 MB | 34.7 dB |
| `voices.osk` | 2751 lines + 2746 lip payloads (16.8 MB) | 76.6 MB | 135.4 MB + lip | 25.5 dB |

0 failures. 21 files referenced by SNDR records are not in the archives and are left out of the bank.

## 4. Formats

`shared/include/osk/audio.h` (proposal for `shared/include/osk/audio.h`): `OskSoundHeader` (48 B) +
256-byte-per-channel ADPCM blocks (504 frames, each independently decodable); descriptor bank from
SNDR/SOPM/SNCT/SOUN (2453 descriptors, 997 SOUN aliases, 136 KB) with attenuation distances and
5-point curve, variance, priority, loop and 3D flags.

## 5. Runtime (`engine/audio`)

* Mixer thread: 48 kHz stereo `sceAudioOut` MAIN port, 512-frame grain (multiple of 64; the
  Skyrim-Vita port hit 0x80260006 with 480), two buffers, paced only by the blocking write. A failed
  write closes and reopens the port after 50 ms, so suspend/resume cannot spin. Suspend/resume
  itself is **untested**. Priority high, core 2.
* IO thread (low priority): resident loads and stream refills through `platform/file.h`.
* 32 voices, 6 streams (4 x 16 KiB each: about 2.9 s of 22.05 kHz stereo), 6 MiB `OSK_MEM_AUDIO` block
  holding everything; LRU eviction of idle resident sounds. About 1 MiB used with all three packs
  mounted and nothing cached (EMULATOR).
* No allocation, locking, logging or IO in the mixer; main thread talks to it through an SPSC queue.
* 3D: gain from the SOPM curve between min and max distance, constant-power pan from the listener's
  right axis, centred inside 128 units. No Doppler, occlusion or reverb.
* Streams are not stolen: with all stream slots busy a new streamed sound is refused.

## 6. Cost measurements

HOST (`build/host/tests/audio_bench`, Apple M4 Pro; relative values only):

| Item | Time |
|---|---|
| 32 mono 32 kHz voices, 512-frame grain | 26–31 µs (0.24–0.29 % of a core) |
| 14 mono + 2 stereo streams | 14–16 µs |
| 1 stereo stream | 1.4–1.7 µs |
| IMA decode | 1.4–1.5 ns/sample |
| 32→48 kHz linear resample, 512 frames | about 230 ns |

NEON: with auto-vectorisation off, the intrinsics are about 2.3x (gain-ramped accumulate) and 5.5x
(saturate/interleave) faster than scalar C. With clang's auto-vectoriser on, the plain C is *faster*
than the intrinsics on this host. They are kept because `arm-vita-eabi-gcc -O2` emits no NEON for
the scalar versions (checked by disassembly). Resample and ADPCM decode are scalar: both need
table or gather access that NEON does not offer. Re-measure on hardware.

EMULATOR (`bench/audio/results/vita3k_EMULATOR.log`): music, ambience, orbiting 3D loop, voice,
crossfade and 32-voice stress ran with 0 underruns and 0 device errors; average mix 47–293 µs per
10.7 ms grain. Not a performance figure.

End-to-end check (HOST, `audio_render` against ffmpeg's decode of the original): zero lag; music
28 dB SNR; four SFX 13–27 dB. Nobody has listened to the output yet:
`~/OpenSK-Vita-data/captures/audio_demo.wav` is there for that.

## 7. Known limits

* Linear interpolation at playback is as large an error source as ADPCM on bright sounds (about
  19–24 dB against a sinc resample). A 4-point interpolator is the fix if audible.
* No MUSC/MUST music logic, no REGN ambience selection, no cell acoustics, no footstep/impact
  (FSTP/IPDS) mapping. The runtime takes a key or a SNDR/SOUN form id.
* The SNDR priority byte is passed through as "higher survives"; that direction is unverified.
* SNDR conditions (CTDA) and alternates (SNAM) are ignored; category volumes from SNCT are not
  applied.
* The pack TOC is held resident, 16 B/entry (`OskAudioEntry`: key, offset / 64, size), read from the 32 B/entry of the
  file in pieces of 512. The whole game (all packs, about 69,500 entries) takes 1.11 MB of the 6 MB audio heap.
* `engine/audio` has its own small pak mount; move to `engine/asset` once that exists.

## 8. Voice coverage and clip timing (Agent H3)

**The whole game (2026-12-22).** `osk-audio --slice-voices` takes every line somebody in the game can say; the slice below
is what `--slice-location` still gives. Until then the selection started from Riverwood and Whiterun, and 31,330 of the
60,392 files it could reach were missing: 47 % of the main quest's, 95 % of the College's, 93 % of the Thieves Guild's, 94 %
of the Dark Brotherhood's, about 90 % of what people say in the other holds. Those people moved on without a sound.

* actors: every ACHR; every NPC_, placed or not (scripts, aliases and lists bring them); and a nameless speaker for each voice
  type no person has (Azura, the Augur of Dunlain, the Night Mother speak out of talking activators).
* conditions: as below, but a condition on a place never rules a line out, and GetIsID / GetIsReference on something that is no
  person or not placed "may pass". A file must be in the archives before its conditions are looked at.
* 60,576 of 61,649 files (Skyrim - Voices.bsa, VoicesExtra.bsa) are taken. Of the 1,073 others 564 belong to no INFO
  any more and 509 were recorded in a voice whose people the line's conditions exclude.
* two packs (`--quest-pak`): voices_quests.osk (main quest, then every other quest) and voices_generic.osk (greetings, guards,
  favours, creatures). One pack would be 2.3 GB; the USB link (tools/usblink) sends files of less than 2 GB.
* no budget by default. `--budget-mb` drops general talk first, the main quest last.
* measured (HOST, Apple M4 Pro): 56,750 files, 0 failed, 58.8 h of audio, 1,357.5 MB source. voices_quests.osk 23,956 files,
  1,267.1 MB (SNR 26.0 dB); voices_generic.osk 32,794 files, 1,120.8 MB (25.7 dB). 1,332 s wall on a machine loaded with other
  builds; not measured on an idle one (the slice's 25,418 files took 124 s there).
* check: in-game scenario 11 (tests/ingame_voices.cpp) speaks to eight people from the quest lines and holds.

The rest of this section is the slice of 2026-12-08.


**Hypothesis.** Q2 found generic NPC lines missing because voices.osk only holds a few quests' folders. Choosing files
from the dialogue tables (who is placed in the slice, their voice types, what each INFO's conditions allow) instead of
folder globs would cover what the slice's actors can say, at a size that fits on a memory card.

**Implementation.** `osk-audio --slice-voices` (tools/oskc/voice_select.{h,cpp}) reads records.osk + actor_records.osk:
* slice actors: ACHRs in Tamriel grid x 3..6, y -13..-9 (Riverwood) and all of WhiterunWorld, plus ACHRs in the interior
  cells that hold a unique/location-ref actor of RiverwoodLocation / WhiterunLocation or a child location (32 cells),
  plus those actors. Voice type = the actor module's resolution (ACHR.npc -> NPCA.traits_npc -> VTCK).
* lines: each voiced INFO, per slice voice type, kept unless its speaker-static conditions are definitely false for
  every slice actor of that type. Evaluated: GetIsID, GetIsReference, GetIsSex, GetIsRace, GetIsVoiceType (VTYP only;
  form lists count as "may pass"), GetInCurrentLoc / GetIsEditorLocation (false outside the slice location tree),
  GetInWorldspace, GetIsAliasRef against aliases with a fixed fill (forced ref / unique actor / external), INFO ANAM
  speaker, the owning quest's dialogue conditions, and for scene topics the scene actions' actor aliases. Everything else
  "may pass", so the set is a superset of what the runtime can choose.
* paths use the runtime recipe of `osk_dialogue_voice_key`; files missing from the archives and keys already in
  voices.osk are skipped. Same codec / rate as voices.osk (IMA ADPCM, 22.05 kHz mono). Lip payloads are left out (no
  lip-sync consumer yet; `--lip` keeps them). Written as voices_generic.osk.tmp and renamed.
* priority order for `--budget-mb`: lines of start-game quests, then story-manager quests, then script-started quests.

**Measurement (HOST, Apple M4 Pro, 2026-12-08, records.osk 12:12 / actor_records.osk current):**

| Step | Count |
|---|---|
| slice actors | 267 refs, 46 voice types (1 actor without a voice type) |
| voiced INFOs / speakable by a slice voice type | 27 905 / 8 444 |
| candidate files / in the archives / already in voices.osk / converted | 182 107 / 27 497 / 2 079 / 25 418 |
| source FUZ | 495.2 MB (start-game quests 303.4, story manager 121.1, other 70.6) |
| converted | 25 418 files, 0 failed, 74 412 s of audio, **837.8 MB ADPCM** (SNR 25.7 dB), 124 s wall |
| lip payloads (only with `--lip`) | 25 384, 99.5 MB |
| voices_generic.osk on disk (no lip) | **840.9 MB** |

Selection alone takes about 1 s. Before the alias/scene filters the same selection gave 30 342 files / 631 MB source;
expanding levelled actors to every possible NPC_ (not what the runtime does) gave 30 651.

**Decision.** Keep the full selection: budget default 900 MB (`OSK_VOICES_GENERIC_BUDGET_MB`), which the selection
fits. A tighter card budget drops from the tail: 600 MB keeps all start-game quest lines (about 513 MB, estimated
from the 1.69 output/source ratio, not measured) plus part of the story-manager lines. Lowering the voice rate would
be the next lever (16 kHz is about 0.73x) but changes quality; not done.

**Runtime.** `osk_audio_clip_duration(key)` reads num_frames / sample_rate from the 48-byte payload header (resident
cache or one pread, cached). `osk_audio_voice_state(v)`: PENDING / PLAYING / DONE. Dialogue lines last
clip + 0.3 s from the moment the voice starts playing. HOST replay (`osk-quest-replay --talk <name>`) prints each line's
pak, clip and line length: Alvor, Orgnar, Hulda, Whiterun Guard, Hod, Sigrid, Dorthe, Frodnar, Embry, Hilde, Sven,
Gerdur, Ysolda, Belethor, Adrianne Avenicci, Heimskr, Brenuin, Delphine, Faendal: every line found (voices.osk or
voices_generic.osk), every line timed by its clip. Before H3: Orgnar 2 / Hulda 5 lines missing, Whiterun guards had no
voice type at all.
