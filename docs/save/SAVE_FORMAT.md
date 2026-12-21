# Save games and menus (engine/save, engine/ui) — U1

## File format "OSKV" v1 (engine/save/save.h)
Little endian. `OskSaveHeader` (128 B) then chunks.

| Header field | Meaning |
|---|---|
| magic `OSKV`, version 1, header_size 128 | format gate (other versions: `OSK_ERR_UNSUPPORTED`) |
| file_size, chunk_count | whole image; torn files fail the size check |
| build_hash | git hash prefix at configure time (informational only) |
| timestamp, playtime_ms | wall clock (s since 1970), unpaused play time |
| world_form, interior_cell, pos, game_hour, game_day, label[48], save_index | slot list summary; newest `save_index` = Continue |
| flags bits 24..31 | `OSK_SAVE_REVISION`: what the chunks hold. Raise it when an older build would read a chunk wrongly; a build refuses a save with a higher revision (`OSK_ERR_UNSUPPORTED`) and leaves the running game alone |
| header_crc | CRC32 of the header with this field = 0 |

Chunk = `OskSaveChunk {fourcc, version, size, crc}` + payload zero-padded to 4 B. `crc` = CRC32 over
fourcc/version/size then the payload; padding must be zero, so a single flipped byte anywhere in the file is
rejected (unit test flips every byte). Unknown chunks are skipped.

| Chunk | Writer | Content |
|---|---|---|
| `PLYR` v1 | app | feet pos, heading, camera yaw/pitch/zoom/mode, free-camera pos, sneaking |
| `LOCN` v1 | app | exterior world, interior cell (0 = exterior) |
| `ENVT` v1 | app | env clock (double hour, day), timescale, weather seed/slot, current/previous weather (form ids), transition, forced, cloud scroll |
| `QUST` v1 | app | `osk_quest_save` blob: quests/stages/objectives/aliases, changed globals, ref + value stores, script VM blob. Blob version 3: a reference state is a u16 mask of its non-zero words and those words. VM blob version 2: a string that was written before is `FFFFh, u32 place`; an instance whose class was written before has bit 15 in its variable count, then the u32 place of that instance's variables, then only the values. A save after the main quest: 1.1 MB (2.0 before). Older versions load |
| `MAPD` v1 | ui | discovered map locations (LCTN form ids) |
| `ACTR` v1 | actor (`osk_actors_save`) | `OSAC` magic, version 1, dead_count, pos_count; `u32 dead[dead_count]` (dead actor refs); `pos_count` x 28 B `{ref, world, cell, pos[3], heading}` for loaded actors (a dead one at the spot it fell, a seated one at the furniture's approach point) and remembered unloaded ones that moved away from their placement. Then, for the living people with a day of their own who were loaded, a trailer `{'ASCH', count, f32 hour}` + the same 28 B rows: the load puts them where they stood instead of where their day has them. Saves without it load as before |
| `CMBT` v1 | app (G1 combat) | `SaveCombat` 76 B: player health/magicka/stamina current + base, weapon form, 5 armour forms (informational: the iron set is fixed), weapon_drawn, dead (always restored as 0), hits dealt/taken, kills, combatant_count, combatant_size; then combatant_count raw `OskCombatant` (skipped when combatant_size differs from the build's struct; restored with IN_COMBAT cleared) |
| `INVT` v1 | app (I1, `osk_inv_save`) | `OSIN` magic, version 1, stack_count n (<= 256), effect_count m (<= 8); n x 12 B `OskInvStack {u32 form, s32 count, u16 flags (1 equipped, 2 quest, 4 stolen), u8 kind, u8 pad}` (the player inventory, equipped flags included); m x 16 B active consumable effects `{u32 av (0 health, 1 magicka, 2 stamina), f32 per_second, f32 seconds_left, f32 instant}`. On load kinds are refreshed from this build's tables and counts <= 0 become 1. A save without `INVT` gets the starting inventory (G1 iron set + sword + shield) |
| `WITM` v2 | app (I1, `osk_witems_save`) | `OSWI` magic, version 1, taken_count t (<= 16384), dropped_count d (<= 1024); `u32 taken[t]` (picked-up item REFR form ids, strictly ascending; a non-ascending list is rejected); d x 32 B `OskDroppedItem {u32 form, s32 count, f32 pos[3], u32 world, u32 cell, u16 flags, u16 used}` (piles the player dropped; world/cell = current space, interior cell or 0); then `u32 n` + n x `{u32 pile, OskItemExtra}` for piles with extra data |
| `LOOT` v1 | app (I1, `osk_loot_save`) | `OSLT` magic, version 1, container_count c (<= 2048); c x `{u32 ref, u32 base, u32 kind (0 container, 1 corpse, 2 pile), u32 stack_count s}` + s x 12 B `OskInvStack`: only containers/corpses the player changed; untouched ones re-resolve from their CONT/NPC_ + LVLI records with the per-ref seed, so they are not stored. The whole blob is validated before anything is applied |
| `MAGC` v2 | app (M1 magic, `app_magic.c`) | `OskMagicSave` (engine/magic/magic.h): version, equipped[2], shout/words/cooldown, light state, known spells, active effect rows, plus trailing `OskMagicSavedSource source[]` block (caster, cost, magnitude, keywords, need/deny flags per active effect). Load: `osk_magic_save_parse` validates version, counts, AV indices, finite/bounded floats, and accepts older saves ending before `source` (zero-filled). A save without `MAGC` loads the starting loadout (sword and shield, shout ready) |
| `PHYS` v2 | app (`app_phys_save`) | things that no longer lie at their placement: `PhysHead {moved, moved_size, motion, pad}`, `PhysMoved {ref, cell, flags, world[12]}` each (flag: it was still falling, it gets an awake body once the player is near), then `PhysMotion {ref, dynamic}` for things a script made movable or fixed. Not written when there is nothing to keep |
| `THMB` | — | reserved for a thumbnail (not written) |
| `SETT` v1 | ui | settings (own file `settings.oss`) |

Mid-door saves store the destination. Actors (T-A1): `ACTR` restores dead refs and moved/fallen positions; on load
every actor despawns and respawns from its placement or saved position, schedules re-evaluate, furniture use and
combat targets reset (combatant hostility comes from `CMBT`). A save without `ACTR` revives everyone.
Items (T-I1): taken refs stay hidden (engine/world ref-state callback), changed containers and corpses keep their
contents, and dropped piles come back in their space. Equipment is re-applied to combat stats and body meshes on the
next frame. Typical sizes: INVT 16 + 12 B per stack, WITM 16 + 4 B per taken ref, LOOT 12 + 16 B + 12 B per stack
for each changed container (see docs/inventory/README.md).

## Files and threads
- Vita `ux0:data/opensk/saves/{quicksave,slot1..3,settings}.oss`; osk-sim: any directory (`--save-test DIR`).
- Writes: `<path>.tmp`, synced, read back and compared (one retry), then replaced. Host: `rename(2)` (atomic). Vita:
  `sceIoRename` cannot replace, so `osk_save_replace_steps` moves the old save to `.bak`, `.tmp` to the path, then deletes
  `.bak`; a good `.bak` is kept when the main file is damaged. Readers and the slot list take the first whole one of path,
  `.tmp`, `.bak`, so the power can go at any step. Whatever fails, the save that was there stays.
- Results a player hears about: `OSK_ERR_NOMEM` the card is full, `OSK_ERR_UNSUPPORTED` made by a newer version.
- Loading first walks the whole quest and script blob without changing anything (`osk_quest_save_check`); a save that
  fails there leaves the running game as it was.
- All file IO runs on the `osk_save_io` worker thread (one job at a time, polled by the game thread). The game
  thread only serialises (bounded) and applies.

## Timings (real Riverwood data, 240 KB image)
| | HOST (Mac, osk-sim) | EMULATOR (Vita3K) |
|---|---|---|
| serialise on game thread | 0.6-0.7 ms | 4.5-5.7 ms |
| worker write (tmp + rename) | 0.8-1.2 ms | 3.0-3.9 ms |
| worker read + full validation | 0.5 ms | 0.7-1.4 ms |
| load_state (parse + quest restore) | 1.4 ms | 6.4-8.5 ms |
Emulator numbers are correctness context only (no real-Vita measurement). Serialisation is ~4.6 ms (Vita3K), i.e.
it fits inside a 33 ms frame but is not free; if real hardware is slower, split the quest/VM blob over frames.

## Pause
`osk_app_pause(1)`: no input reaches player/camera/doors, simulation dt = 0 (env clock + weather, actors, door
fades), quest/script step skipped; streaming, visibility and rendering continue. Play time accumulates only unpaused.

## Menus (engine/ui)
Title (Continue / New Game / Load / Settings), pause (Resume, Quick Save, Save, Load, Inventory, Journal, Map,
Settings, Quit to title), save/load slot lists, journal, map, settings (time scale, HUD, invert Y, music volume). Rendering = gfx debug
text only: panels are lines of spaces (each debug-text call draws a 50 % black backing box, one quad per row),
selection bars are rows of glyph 127 (solid cell). Records for journal/map are streamed on the IO thread
(QUST/STRP kept, LCTN+REFL reduced to 301 Tamriel/Whiterun location markers, 9-10 ms in Vita3K).

Controls (Vita): START pause; SELECT tap tween menu; SELECT+L free camera; SELECT hold (0.35 s) inventory (I1); SELECT+START HUD; L+START quick save; R+START quick load;
D-pad/CROSS/CIRCLE in menus; map: D-pad pan, L/R zoom, SQUARE centre, TRIANGLE show undiscovered.

Opt-in menu tour for emulator captures: `ux0:data/opensk/autoui.txt` (first number = seconds per screen).
Captures: OpenSK-Vita-data/captures/u1_vita3k_*.png.

## Tests
`test_save` (format, corruption, files, .bak, worker, UI navigation/drawing/settings), `test_app_save` (synthetic
paks: exterior + interior round trip, pause, corrupt image rejected; I1: inventory / taken ref / changed container
survive, later changes do not), `save_roundtrip_real` (osk-sim --save-test on the real paks; skipped without them;
I1: takes a loose item and empties a container before saving, perturbs them, compares INVT/WITM/LOOT CRCs after the
load), `test_inventory` (blob round trips and corrupt input for INVT/WITM/LOOT). `test_magic` (M1): `MAGC` round trip through the save container (fill, write,
CRC parse, restore into a fresh runtime, fill again = identical bytes) plus rejection of bad versions, counts,
non-finite times and a flipped payload byte; `save_roundtrip_real` carries the chunk (7 chunks on the real paks).
