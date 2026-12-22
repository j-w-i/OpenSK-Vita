# Quest runtime (Agent Q1)

Skyrim quest logic runs on the real data: quests, stages, objectives, aliases, globals and the CENSUS priority‑1
natives are backed by records.osk tables. Stage fragments run on the Papyrus VM (engine/script).

```
Skyrim.esm + Update.esm ── osk-records ──► records.osk: QUST GLOB REFL LCTN (+ NPC_ FACT FDIR STRP from B3)
scripts.osk (S) ───────────────────────────────────────────────────────┐
engine/quest: quest state, aliases, globals, ref/value stores, 159 natives ──► osk_script_run_fragment / VM
engine/app: quest_step() = osk_quest_init at load, osk_quest_update(dt, player, 1500 us) per frame, HUD line
```

## Files
| Path | What |
|---|---|
| `shared/include/osk/records_quest.h` | **Proposed format**: QUST / GLOB / REFL / LCTN rows and list entry layouts |
| `tools/oskc/quest_records.{h,cpp}` | Converter (called from `rec::convert_records` through a small sink; 21 lines added there) |
| `tools/oskc/main_records.cpp` | Atomic write (temp file + rename). Keeps entries of the existing records.osk that it does not produce (`--no-keep-existing` turns that off) |
| `engine/quest/quest.h` | API: `osk_quest_sys_*` (instance over tables + VM) and the app singleton `osk_quest_init/update/hud_text/shutdown` |
| `engine/quest/quest.c` | Quest state, alias fill, globals, reference + key/value stores, VM hooks, save/load |
| `engine/quest/quest_natives.c` | Natives (bind table at the end of the file) |
| `engine/app/app_script_placed.inc.h` | Draws and offers what quests and scripts put into the world (created aliases, PlaceAtMe, things moved to another place), at most 48 near the player, items first. Models: table PLCM in magicfx.osk (`tools/oskc/placed_models.cpp`, effects stage); without it nothing of this happens |
| `engine/quest/quest_app.c` | Loads records/scripts paks, creates the VM (4 MB) and the system, demand-loads classes |
| `bench/script/` | `osk-quest-replay` (host) and `osk_script_bench.vpk` (title OSKQ00001): MQ101 replay + stage storm |
| `tests/quest_test.cpp` | Synthetic ESM + synthetic PEX through converter, VM, quest module, natives, save/load |

Module line (added in this branch): `osk_add_module(quest    DEPS osk_core osk_script osk_asset)`.

## Formats (records.osk, proposed)
- **QUST** (64 B rows, 1,815 quests): name, editor id, DNAM flags/priority/type, ENAM event, and lists: stages
  `{index, flags, log_first, log_count}`, logs `{stage, QSDT flags, CNAM text in STRL, NAM0}`, objectives
  `{index, flags, NNAM text, target_first, target_count}`, targets `{alias, flags}`, aliases (16 u32, see
  `OskRecQuestAlias`), QTGL globals. Totals: 5,227 stages, 5,302 log entries, 1,452 objectives, 12,894 aliases.
- **Alias fill** is classified by the converter and resolved where it can be done statically: 6,018 of 12,894.
  | fill | aliases | resolved offline |
  |---|---|---|
  | forced reference (ALFR) | 2,687 | 2,687 |
  | unique actor (ALUA → its single ACHR; LCUN fallback) | 2,903 | 2,880 |
  | location alias + location ref type (ALFA + ALRT → LCTN LCSR) | 2,036 | 228 (others resolve at runtime once the location alias is filled) |
  | external alias (ALEQ/ALEA) | 83 | 60 |
  | specific location (ALFL) | 162 | 162 |
  | created reference (ALCO) | 629 | 0 (runtime: placeholder ref created at the "create at" alias) |
  | from story event (ALFE) | 294 | 0 |
  | location of a ref alias | 48 | 1 |
  | conditions / find matching | 4,052 | 0 (needs the condition evaluator, not done) |
  The 72 "unresolved" ALFR targets in records_report.txt are all `0x14` (PlayerRef, which is not an ESM record).
- **GLOB** (8 B, 667): FLTV value, FNAM type, constant flag (record flag 0x40).
- **REFL** (64 B, 55,828): script-relevant references (persistent REFR, all ACHR, REFR with VMAD, alias/location
  refs): base, interior cell or world, position/rotation (radians), scale, flags (persistent, initially disabled,
  actor), enable parent (XESP), persistent location (XLCN, falling back to the interior cell's XLCN), linked refs (XLKR).
- **LCTN** (40 B, 638): name, parent, world marker, keywords, location-ref-type refs (LCSR/ACSR), unique actors (LCUN/ACUN).
- Size: records.osk 6.6 → 12.4 MB (REFL 4.0 MB, STRL +0.13 MB journal text, QUST 1.2 MB). The runtime loads
  QUST GLOB REFL LCTN FDIR NPC_ FACT STRP (10.9 MB), not STRL.

## Runtime semantics (v1)
- **Start** (`Quest.Start`, `SetStage` on a stopped quest, start game): fill aliases (static resolution, then
  external / location-ref-type / location-of-alias / created refs at runtime), attach the quest's VMAD scripts
  (quest + alias scripts), queue `OnInit` for the quest and its alias instances, set the start-up stage.
  Run-once quests do not restart.
- **Start game**: every start-game-enabled quest without an ENAM story event (334 vanilla quests). MQ101 is *not*
  start-game enabled in the data (flags 0x100 run once). The new game starts it explicitly (`new_game_quest`).
  The engine-side new-game trigger is an assumption, not taken from data. Queued OnInit events are dispatched
  between quest starts so the VM's event queue cannot overflow.
- **SetStage**: unknown stage → false; done stage → false unless ALLOW_REPEATED_STAGES; marks done, current stage =
  last set, applies the first log entry's complete/fail flags (log conditions are not evaluated), runs the stage
  fragment, shut-down stage stops the quest.
- **Stop**: sets the shut-down stage if not done yet, clears alias fills. Script instances stay.
- **Objectives**: displayed/completed/failed bits; completing shows; HUD shows the most recently displayed open
  objective (falls back to the highest-priority running quest), `<Alias=Name>` tokens replaced by the filled
  NPC's or location's name.
- **References**: `RefState` hash (default 4096 slots): enable state (explicit or initial, enable parent with the
  opposite flag, 8 levels), moved position (MoveTo/SetPosition/SetAngle), activation blocked, lock, open,
  dead, deleted, dynamic refs (PlaceAtMe and created aliases: form ids 0xFF000000+). `Is3DLoaded` is true when
  the ref is enabled and within `detail_radius` cells of the player in the same world (or in the player's interior).
  Refs not in REFL (non-persistent) count as loaded.
- **Values**: one key/value hash (8192 slots) for actor values (by FNV hash of the name; defaults from NPC_ DNAM
  health/magicka/stamina + 50 and AIDT), faction ranks (override, else NPC_ SNAM), relationship ranks, faction
  reactions (override, else FACT XNAM), location keyword data, location cleared, inventory count deltas.
- **Scenes**: `instant_scenes` (default on). `Scene.Start` runs the scene's begin fragment, phase begin/end fragments
  in phase order and its end fragment at once (no dialogue or AI yet). `IsPlaying` is false.
- **Presentation**: Debug.Notification/MessageBox, Message.Show/ShowAsHelpMessage, FadeOutGame, Sound.Play,
  MusicType.Add/Remove, ImageSpaceModifier, Weather, ShakeCamera/Controller, title sequence, HUD cart mode,
  effect shaders, PlayAnimation/PlayIdle (return true at once): no-ops, logged once per kind, with an
  `OskQuestHooks` table (`message`, `fade`, `sound`, `music`, `imagespace`, `weather`, `camera_shake`,
  `player_moved`, `objective`, `stage`) for UI/audio/gfx.
- **VM hooks**: `form_is_a` (Actor = REFL actor flag / player / NPC_ base of dynamic refs; ObjectReference = REFL or
  dynamic; unknown forms pass), `attach_on_demand` (attaches the base object's + the reference's VMAD scripts once).
- **Save/load** (`osk_quest_save/load`, magic `OSQS` v1): touched quests by form id (flags, stage, stages done by
  index, objective states, alias fills by alias id), globals that changed, ref states, key/values, game time, then
  the VM blob (`osk_script_save`). Quest data is matched by form id/stage index, so a save survives re-conversion.
  The VM limitation applies: suspended script stacks are not restored.

## Measurements
All numbers are labelled. Vita3K runs show correctness only. Nothing here was measured on a real Vita.

**MQ101 Helgen replay** (`osk-quest-replay --verbose --save-check`): 60 Hz frames, 1.5 ms budget, 334
start-game quests running in the background, `Is3DLoaded` forced true. The quest's stage is forced to the next
defined stage after 240 frames without progress.
- Stages done 111/124, final stage 1000, quest completed. **The scripts set 5 stages themselves: 0 (start-up),
  10, 70, 250 and 1000 (set by stage 900's fragment).** The replay forced 106 stages. Helgen moves forward through scenes with
  dialogue, AI packages, combat, trigger volumes and the player, and none of these are simulated yet.
- MQ101 frames: 2,548 instructions, 787 native calls, 0 VM errors, 7 instant scenes, 4 objectives shown,
  save 277 KB, load ok.
- **HOST** per-frame cost: avg 0.3 µs, p99 1 µs, max 27 µs. The 1.5 ms budget was never reached. Peak 499
  instructions in one frame. 7.4 M instr/s over the frames that ran code. These runs are tiny, so per-call overhead
  dominates.
- **HOST** init: 334 start-game quests, 523 classes loaded, 794 instances: 2.4 ms with warm files (the app run
  showed 22 ms). VM heap 97 KB.
- **EMULATOR (Vita3K)**: the same VPK ran all three passes with results identical to the host run (111/124,
  5 by script, 0 errors, save/load ok; storm instruction and error counts identical). Timings are emulator time and
  are not quoted.

**Stage storm** (`--storm N`): every stage fragment of the first N quests with fragments, in ascending order,
unbudgeted, real natives.
- **HOST**: all 849 quests: 4,088 stages set, 555,290 instructions, 51,971 native calls, **27.9 M instr/s**, plus
  1,097 VM runtime errors. Most of these errors are None receivers from the 4,052 aliases filled by conditions,
  which this engine does not evaluate yet. 100 quests: 13.5–14.5 M instr/s.
- **Real Vita**: not measured. Run `osk_script_bench.vpk` on hardware (data in `ux0:data/opensk/script_bench/`).
  The `SCRIPT_BENCH` lines in `ux0:data/opensk/script_bench_log.txt` give the device figure.

Run in Vita3K:
```
scripts/vita3k_run.sh --vpk build/vita/bench/script/osk_script_bench.vpk \
  --data ~/OpenSK-Vita-data/records.osk:script_bench/records.osk --data ~/OpenSK-Vita-data/scripts.osk:script_bench/scripts.osk \
  --log script_bench_log.txt --done-marker SCRIPT_BENCH_DONE --seconds 300
```

## Q2: conditions, story manager, scenes, dialogue (2026-12-08)
Contract: `shared/include/osk/records_dialogue.h` (PROPOSED, records v1.4). New tables in records.osk:
'CNDP' (condition pool, 32 B OskRecCond), 'QCND' (per quest: dialogue/event conditions, condition aliases with a
fill hint, log and target condition blocks), 'DIAL', 'INFO' (responses, voice "plugin:stem", choices), 'SCEN'
(phases, actions), 'SMND' (story manager nodes), 'VTYP', and the 'STRD' string pool. Converter:
tools/oskc/dialogue_records.cpp (called from records_convert.cpp), with a census of CTDA functions in records_report.txt.

- **Conditions** (engine/quest/quest_cond.c): OR binds to the next condition, groups are AND-ed. Run-on subject,
  target, reference, alias, event data, quest alias. Globals as values. About 30 functions are simulated (GetIsID,
  GetStage(Done), GetInFaction, GetIsVoiceType, GetIsAliasRef, GetVMQuestVariable, GetGlobalValue, keyword and location
  functions, IsSceneActionComplete, GetEventData, ...). Functions with world state we don't simulate return 0. Unknown
  functions pass (`cond_unknown_pass`), except in strict mode, used for dialogue and scene line selection.
- **Condition aliases** are filled at quest start: event data first, then LCTN (locations) or REFL (refs) with a
  prefilter from the hint (base form, keyword, location, actor). Disabled, dead and already-used refs are skipped, and
  "closest" is honoured.
- **Story manager** (quest_story.c): `osk_quest_story_event()` walks SMEN, then its children in sibling order, checks
  node conditions, and starts quests whose QCND event conditions pass. `Keyword.SendStoryEvent(AndWait)` sends SCPT;
  dialogue sends ADIA. The app does not send CLOC/KILL yet (needs world location and combat).
- **Scenes** (quest_scene.c): timed phases. Dialogue actions pick an INFO and run its BEGIN/END fragments with
  akSpeakerRef. A line lasts as long as the `scene_line` hook says, else 0.5 s + 0.07 s/char. Phase completion
  conditions are checked, and a phase timeout (20 s default) is counted. Scenes flagged "begin on quest start" start
  automatically. `GetOwningQuest()` on scene and INFO fragments now returns the owning quest (it returned self before,
  which turned every fragment SetStage into a no-op).
- **Dialogue** (engine/dialogue/): `osk_dialogue_begin(ref)` sends ADIA and picks the best HELO greeting (quest
  priority, then DIAL priority), falling back to IDLE. `update()` takes D-pad/CROSS/CIRCLE input. Topic choices come
  from TCLT links, else from the top-level branch list. Voice is played positionally (OSK_SCAT_VOICE) from voices.osk
  as `sound/voice/<plugin>/<voicetype>/<stem>_<n>.fuz`. App: CROSS with no door target talks to the actor within
  200 units inside a 25° cone. main_vita.c draws the speaker, the wrapped line and the choice list, or a scene subtitle.
  Opt-in demo: ux0:data/opensk/dialogue_demo.txt holding an ACHR id in hex starts a talk at frame 600 and auto-advances.

Measurements (HOST, osk-quest-replay MQ101 on the real data):

| run | stages | natural (strict) | forced |
|---|---|---|---|
| Q1 baseline | 111/124 | 5 | 106 |
| Q2 default (timed scenes, 20 s phase timeout) | 89/124, completed | 27 (2) | 62 |
| Q2 `--instant-scenes` | 104/124 | 27 | 77 |

"Strict" counts stages reached before the first forced stage or scene phase timeout. Remaining MQ101 stages wait on
AI packages, trigger volumes and combat.

Other HOST numbers:
- osk-records total time: 0.4-0.8 s.
- Dialogue init: 0.45 ms. begin (greeting pick): 0.3-0.7 ms. Topic list: up to 0.4 ms.
- Condition alias fill: up to 2.8 ms per alias.

Demos (HOST): `osk-quest-replay --talk "Lucan Valerius"` starts MS13 at stage 10 ("Retrieve the Golden Claw")
through the INFO fragment. `--talk Alvor` shows the Riverwood greeting and forge topics, with voices found in
voices.osk.

EMULATOR: Vita3K ran the main VPK with the demo on Alvor (00013482). The lines render on screen and the run has no new
crash markers. Results are in build/vita3k_results/q2_dialogue (not committed). Voice playback was not checked there.

## Q3: quest <-> world integration (2026-12-08)
Branch t3/quest-dialogue-integration. New file engine/quest/quest_world.c; the APIs are listed in INTERFACES.md (Q3).

1. **Scene lines need a listener in range.** The `scene_line` hook (engine/dialogue) shows the subtitle and plays the
   voice only when the speaker is loaded (`actor_position` answers, in the app the actor pool) and is within
   `scene_hearing_radius` (1500 units) of the listener that the app sets each frame (`osk_dialogue_set_listener`: the
   player position, world, interior cell). Without `actor_position`, the quest ref position has to be in the same
   world/cell. The hook still returns the line duration, so scenes advance at the same pace everywhere. 1500 is our own
   choice: Skyrim.esm has no subtitle distance GMST (the nearest ones, fAIInDialogueModeWithPlayerDistance and
   fAISocialRadiusToTriggerConversation, are both 500).
2. **Quest load resets the VM and globals.** `osk_quest_load` clears scenes, sets every global back to its GLOB record
   value (saves hold only the changed ones), calls `osk_script_reset`, then restores. The app.c GLOB workaround
   (`save_reset_globals`) is gone. Running script threads are now saved as 'STK2' and restored (latent waits resume
   as timed waits, engine-latent calls complete with their default result), so a save made while a fragment waits no
   longer loses that thread. test_app_save asserts that the VM blob is identical after the round trip and that no
   thread was dropped.
   **Clock:** GameHour, GameDaysPassed, GameDay, GameMonth and GameYear (Skyrim.esm 0x35..0x3A) follow the env clock.
   Env day 0 maps to the GameDay/GameMonth/GameYear record date (17 Last Seed 4E 201); GameDaysPassed = env days. Once the game drives the
   clock, the quest system's own `game_days` stops advancing. A script write to GameHour or GameDaysPassed moves the
   env clock (`osk_env_set_time`).
3. **Objectives.** `osk_quest_objective_text` substitutes the filled alias names. `osk_quest_objective_targets` follows
   QSTA targets, runs their QCND target conditions and resolves each target: the game's live actor position first
   (world fns), then the moved or placed position, then REFL. A target outside the player's world or cell points at the
   next door on the way there, or without one at its location's MNAM marker (`approx = 1`). Disabled and deleted targets are skipped, dead ones are kept.
   `osk_quest_active_targets` lists the HUD quest first. The HUD compass shows the targets in the player's space
   (refreshed every 30 frames). The ui journal uses the quest module's QUST/STRP tables and objective text, which saves
   2,469,440 B resident (the QUST + STRP payload sizes in the live records.osk).
4. **Story events from the world.** The app checks the player's location every 10 frames, outside transitions. The
   location is the cell's OSKX XLCN, or the soundscape OSSC table for exterior cells without ext data. It is passed to
   `osk_quest_player_changed_location` (CLOC + `set_player_location`). Player combat kills call
   `osk_quest_actor_killed` (KILL story event). Script `Kill()` marks the actor dead and sends OnDeath, but sends no KILL
   event.
5. **Three-state enable.** `osk_quest_ref_enable_state` returns default, enabled or disabled. World: an explicit state
   wins over the initial flag and enable parents, and persistent refs that start disabled are parsed as renderable when
   a state source is installed (masked until enabled). Actors (A1's module, small hook): placements that start
   disabled spawn once a script enables them. Disabled or moved-away actors are released (checked every 15 frames).
   MoveTo inside the current location teleports the actor and resets its home and path.
6. **Traits.** GetIsVoiceType, GetIsRace and GetIsSex (and the dialogue speaker filters) use the traits NPC_ from the
   world fns (app: `osk_actors_traits_npc`; replay: ACHR -> NPCA from actor_records.osk). The fallback is the REFL base
   NPC_ plus its TPLT "use traits" chain.

Measurements (HOST, osk-quest-replay MQ101; records.osk from 12:12, not regenerated):

| run | stages | natural (strict) | forced | scenes / lines / phase timeouts |
|---|---|---|---|---|
| before (f5de356) default | 89/124, completed | 27 (2) | 62 | 14/14, 106, 35 |
| Q3 default | 89/124, completed | 27 (2) | 62 | 14/14, 106, 35 |
| before `--instant-scenes` | 104/124 | 27 (2) | 77 | (instant count not recorded) |
| Q3 `--instant-scenes` | 104/124, completed | 27 (2) | 77 | 0 timed; 7 instant |

The counts did not change, as expected:
- The replay neither moves a player nor kills anything, so no CLOC or KILL events fire.
- It sets no listener, so every scene line counts as heard (106 heard, 0 silent).
- The traits function does not change any MQ101 condition result: 23,300,499 conditions evaluated, 1,782,687 unknown,
  identical before and after.
- The save check is unchanged at 279,089 B. The replay saves with no live thread.

Talks are identical to the baseline apart from the new hearing line:
- Hod: voice type 00013ae6, greeting INFO 00016cf8 voiced from voices_generic, MS14 stage 1.
- Alvor: 11 lines, all voiced and clip-timed.

`--verbose` now prints marker targets. After MQ101: "CW00B obj 2: ref 0001b131 at (135075 38414 -12260) world 0001691d
(location marker)".

Real-data save round trip (HOST, `osk-sim --save-test` / ctest save_roundtrip_real):
- Before: KNOWN ISSUE, VM blob 210053 -> 209964 B after load, because one thread waiting in
  companionshousekeepingscript.setupcompanions was dropped.
- Q3: identical (210205 B, 737 instances, 1 thread restored, 0 dropped).

EMULATOR (Vita3K, correctness only; two 150 s autostart runs at the Riverwood spawn, results in the session scratchpad,
not committed):
- No new crash markers: the 3 boot `handle_access_violation` lines are the known ones.
- Runs reach frame 4201.
- `quest: player location 00000000 -> 00013163: CLOC event started 6 quests` (CRHoldExpansion, WIChangeLocation01-04/08).
- Scene lines from the Morthal/Riften/Ivarstead/MG01/MS08 scenes: 0 heard, 26 silent at 95 s. The scenes still finish.
- Quest clock: 0.521 days at 95 s, matching the env time (12.5 h).
- No compass quest marker: a new game has no displayed objective with a target.

Tests (HOST):
- quest_test: three-state enable, ref_moved, actor_killed, traits voice type, clock calendar and script writes, load
  resetting globals and the VM, objective text and targets (live, placed, other world, active).
- dialogue_test: hearing far / near / other world / interior / not loaded.
- script_vm_test: STK2 restore of a waiting thread and a budget-paused thread, identical re-save, osk_script_reset.
- world_enable_test (new): world enable masks with default / enabled / disabled answers.
- test_app_save: VM equality assertion.
- No actor-module test: the actor tests need the real paks. The actor hook is exercised only by the app.

## T-QUEST / T-NEWGAME: AI packages, triggers, vehicles, New Game (2026-12-09)

Data: `quest_ai.osk` from `osk-questai --data <Skyrim Data> --out <data>/quest_ai.osk` (0.5 s HOST, 4.4 MB; format
`shared/include/osk/records_ai.h`). Optional: without it, packages and trigger volumes are off, as before.

| Table | Contents (current Skyrim.esm + Update.esm) |
|---|---|
| PKAI | 5961 packages with their procedure trees resolved through the template chain (21288 leaves, 89635 inputs) |
| AICN | 32317 conditions (package, procedure and leaf conditions) in the OskRecCond layout |
| QAPK | alias packages: 365 quests, 4125 entries |
| SCAP | scene action packages: 560 scenes, 2987 entries |
| NPKG | NPC_ package lists (4032 NPCs) |
| TRIG | 3356 trigger volumes (box / sphere) with ref and base scripts |
| DOOR | 1722 teleport doors (both ends) |
| AREF | 13835 refs the procedures use (idle markers, furniture, markers) |
| HRSE | 35 horse bases (ride-horse flag) |
| QAFC | alias factions (ALFC): 140 quests, 1215 entries |

Runtime (`engine/quest/quest_ai.c`, called from `osk_quest_sys_update`):
- Tracked actors (up to 96): actors that fill an alias with packages, actors of a running scene's package action,
  and the player while AI-driven.
  - Stack: scene package action > alias packages (quest priority, then list order) > the NPC's own packages.
  - Conditions and schedules are re-evaluated every 0.5 s, at most 16 actors per update (EvaluatePackage: at once).
  - Procedures: travel, patrol, escort, follow(-to), sit, sleep, use idle marker, activate, acquire, hold, wait,
    guard, sandbox, wander, force greet, use weapon/magic. Movement is logical (straight line at package speed,
    door hops through DOOR). Live positions win when the game reports one.
  - Events: OnPackageStart / End / Change and the PF fragments.
- Trigger volumes every 0.1 s on a grid: OnTriggerEnter/Leave (TriggerActor, faction filters via ALFC).
- Script events sent to the ref's scripts and to the alias scripts of every running quest holding the ref:
  - activation (OnActivate, OnOpen), OnHit, OnCombatStateChanged, OnDeath / Kill();
  - first-touch OnLoad, emulated animation events (OnAnimationEvent).
- Natives:
  - Actor.StartCombat / StopCombat / GetCombatTarget;
  - Enable/DisablePlayerControls, SetPlayerAIDriven, ForceFirst/ThirdPerson (`player_controls` hook);
  - Game.ShowRaceMenu (`race_menu` hook);
  - Actor.SetVehicle and ObjectReference.TetherToHorse.
- Vehicles: a tethered cart keeps its offset to the horse and turns with the horse's heading. Riders keep their seat
  offset and are not stepped by packages. `ExitCartEnd` releases a rider. The player's seat is
  `osk_quest_player_vehicle`, which the game places the player on every frame.
- Player MoveTo: the `player_moved` hook teleports (same space) or travels (other space). The quest keeps the target
  as the player position until the game reports a position within 512 units (at most 900 updates), so fragments right
  after the MoveTo (MQ101 SetVehicle) see the new position.
- Condition alias fill cost (story-event quest starts):
  - conditions that need an actor skip non-actor rows;
  - the aliases of one start with identical "closest" conditions share one scan (32 nearest candidates);
  - an AND condition that ignores the subject (GetGlobalValue, GetStage...) is checked once;
  - HasRefType uses a sorted (ref, type) index in the quest arena (9931 pairs, 79 KB).
  - ALFC alias factions apply to actors only (markers used to pass GetInFaction).

App side (`engine/app/app.c`, T-NEWGAME):
- `osk_app_new_game(intro)`: quests and dialogue start from scratch, then MQ101 starts at stage 0 (intro = 1).
- Hooks:
  - player_moved: teleport or travel.
  - player_controls: masks pad input and switches the camera.
  - race_menu: `osk_app_request_race_menu(1)` (T-CHARGEN menu; MQ101 continues when the platform reports the close);
    without chargen.osk, a placeholder (D-pad race, CROSS).
  - message / fade: log only.
- Positions: actors tracked by the quest AI belong to the quest. `q3_ref_position` reports none for them. The actor
  module walks loaded ones to their quest position (navmesh path, `osk_actors_set_directive`), teleports when more
  than 512 units off, and spawns quest-moved actors in the current location (`osk_actors_set_visitors`).
- Vita: New Game → `osk_app_new_game(1)`. `ux0:data/opensk/riverwood_start.txt` keeps the old Riverwood start (and
  opens the race menu at once). `intro.txt` boots straight into the intro and accepts the race menu after 5 s.
  After the number of seconds in the file (default 600) it writes run_done.txt, so vita_auto runs end on their own.
- osk-sim: `--new-game` (stand still) and `--race-accept S`.

HOST replay (osk-quest-replay, simulated player; `--then` chains quests):
- MQ101 runs from stage 0 to 1000 with 82 natural stages, 0 forced, 9 scene phase timeouts.
- The chain MQ101 → MQ102A → MQ102 ends in Riverwood. MQ102A: 4 natural / 9 forced; MQ102: 3 natural / 14 forced.
  They wait on Hadvar's escort chatter triggers, which a straight-line walk misses (see Known gaps).

Live app, HOST (`osk-sim --data ~/OpenSK-Vita-data-helgen/ --new-game --fast`):
- MQ101 plays 0 → 160 with nothing forced: the cart ride, Helgen, the race menu, the execution scene and the
  dragon attack.
- At 160 the player gets movement back ("follow Hadvar/Ralof"). osk-sim stands still, so it stops there; a player
  (or the replay bot) carries it to 1000.

EMULATOR (Vita3K, muted, Helgen paks linked for the run): the cart ride through the forest, then Helgen with the
captain's "Get these prisoners out of the carts" line; MQ101 0 → 70 in a 300 s run (emulator speed, not a
measurement).

## T-QSPIKE: quest frame spikes (2026-12-09)

Measurements: BENCHMARK_RESULTS.md "T-QSPIKE". Replay worst quest frame 12.0 ms -> 0.45 ms HOST.

- Starts (quest.c): `osk_q_start_deferred` (story manager) and `osk_q_start_script` (Quest.Start) mark the quest
  RUNNING | STARTING and queue a `QStartJob` (max 16; when full, or with `start_slice_us` 0, the start is synchronous).
  Node selection, event consumption, max_quests and run-once are decided immediately, as before. `osk_q_start_jobs_run`
  runs the queue in order within the update's budget, at the event and again at the start of each update. A job fills
  aliases in order with a resumable scan (`osk_q2_fill_alias_step`, deadline checked every 16 candidates, at least one
  candidate per call), then attaches scripts, sends OnInit, starts start-with-quest scenes and sets the startup stage.
  Waiting threads (SendStoryEventAndWait, Quest.Start) resume with true when their jobs are done.
- Synchronous flush: SetStage, Start, Stop, GetAlias, OnDeath to an alias of the quest, and save.
- Fills (quest_cond.c): candidates come from (1) the (type, ref) range when the conditions contain an AND-level
  `HasRefType == 1` on the subject, (2) the actor rows when a non-actor cannot pass (three-valued evaluation), else (3)
  all REFL rows. All three run in form-id order, so "first match" picks the same ref.
- AI (quest_ai.c): triggers are checked round-robin (player + 96 slots, each every 0.1 s); the 1 s alias scan sends its
  load events over the next 8 updates.
- Logs: `quest: <EDID> start finished over N updates (alias fills X us)`; quest_app logs `quest: update N us (scenes,
  starts, AI, scripts)` for the first 32 updates over 1 ms and a shutdown summary `quest: updates N avg X us peak P us,
  over 1 ms N, over 2 ms N | starts deferred ...`.

## T-QUEST2: natural progression beyond MQ101 (2026-12-09)

Measurements: BENCHMARK_RESULTS.md "T-QUEST2". Chain MQ101 → MQ102A → MQ102 → MQ103: 0 forced stages (before 0 / 9 /
5 / 6). Census of 310 quests: forced stages 1308 → 863, completed with nothing forced 2 → 16.

- Game-time timers (script_vm.c): RegisterFor(Single)UpdateGameTime / UnregisterForUpdateGameTime. The quest system
  pushes its clock (game_days × 24) into the VM every update; `osk_quest_wait(hours)` moves it (Wait / Sleep). Saved
  in a `TIMG` section.
- Blocking dialogue branches (dialogue.c): when a conversation starts, a valid line from a blocking branch's start
  topic (DLBR flag 0x2, CUST) is taken before the greeting. These carry the quest follow-ups (Hadvar / Ralof after
  Helgen, Alvor and Gerdur in MQ102, Lucan in MS13, Aranea in DA01).
- Interior cell load (quest_ai.c `cell_pass_step`): entering an interior walks the bindings for scripted refs in
  that cell, 1024 forms / 6 events per update. Refs not attached yet get an on-demand attach (OnLoad + OnCellLoad);
  attached refs get OnCellLoad + OnLoad; OnCellAttach for both.
- Items (quest_world.c `osk_quest_item_taken`): OnContainerChanged to the taken ref and its aliases (the ref then counts
  as disabled), OnItemRemoved to the container, OnItemAdded to player aliases with an inventory event filter, then
  AIPL.
- Locations: Actor.OnLocationChange on the player's scripts (quest_story.c); `osk_q_ref_location` follows NPCs that
  walked through the `location` world fn; IsInLocation.
- Logical walkers follow the navmesh when the game provides a `path` world fn (the HOST replay does; the app's
  actor module walks loaded actors itself).
- Replay player model (bench/script/replay.c):
  - on a stall it talks to the quest's actors and picks answers that lead to the next stage's setter INFOs (BFS over
    TCLT choices, depth 4);
  - it works on a quest it depends on, then uses setters: walks into a trigger, activates, takes an item, visits a
    location;
  - it waits game time for a pending timer;
  - only then does it force the stage.
  Setters come from `bench/script/setters.c` (static SetStage sites with their cause and alias).
- Census: `python3 bench/script/quest_census.py --replay build/host/bench/script/osk-quest-replay --data <helgen>/
  --out <dir>` (about 1 minute with 6 jobs).

## T-QUEST3: story-manager starts, FormLists, quest-giver dialogue (2026-12-09)

Measurements: BENCHMARK_RESULTS.md "T-QUEST3". Census of 310 quests: forced stages 862 → 781, completed with nothing
forced 16 → 19. Chain MQ101 → MQ102A → MQ102 → MQ103: still 0 forced.

- GetEventData (quest_cond.c): param 1 = member in the high u16 ('L2', 'R1', 'K1', 'V1', ... byte order as ALFD) and
  test in the low u16 (0 GetIsID, also the ref's base; 1 IsInList; 2 value; 3 HasKeyword on LCTN / NPC keywords).
  Unknown tests are false.
- Story manager (quest_story.c): a quest node starts one quest per event, or up to MNAM with "num quests to run"
  (quest flag 0x4). Node flag 0x1 "random" tries from a random quest on. Quest flag 0x1 "do all before repeating"
  skips quests that already ran (QS_STARTED) while one has not.
- FormLists: converter table `FLST` (OskRecFlst, LNAM entries resolved; records_dialogue.h). Runtime:
  - `osk_q_form_in_list`: nested lists to depth 4, AddForm additions, and a ref's base;
  - IsInList; GetItemCount / GetIsVoiceType that take a list;
  - FormList natives: HasForm, GetSize, GetAt, Find, AddForm, RemoveAddedForm, Revert. Additions are stored in KV_FLSTHAS /
    KV_FLSTIDX, which are part of the saved KV store;
  - inventory event filters that name a list (quest_world.c `inv_filter_pass`).
- HasSameEditorLocAsRefAlias / IsInSameCurrentLocAsRefAlias / IsInSameCurrentLocAsRef: each location climbs to its
  first ancestor with the keyword parameter (a city and its inn compare as the same city).
- Fragments (script_vm.c `run_fragment`): a fragment of a form with VMAD scripts that are not attached yet attaches them
  with their properties first. Before, TIF / SF / PF fragments ran with every property None.
- Dialogue (dialogue.c): unheard scene lines take no clip-header read (`osk_audio_clip_duration_cached`).
- Replay:
  - Quests that only a CLOC story-manager node starts are started the game's way: the bot goes to the node chain's
    location (GetEventData L2 == LCTN) and sends the location change. `OSK_REPLAY_DIRECT_START=1` gives the old direct
    start.
  - The bot answers the first choice of a blocking branch from the speaker it talks to; `OSK_NO_BLOCK_ANSWER=1` turns
    this off.
  - Walking counts as busy only while it makes progress (3,600 frames without getting closer → not busy).
  - `OSK_DIAG=1` prints why a dialogue setter at the stage to force is not available (conditions of its INFOs).

## T-QUEST4: containers, starts-dead actors, rumours, walking to the speaker (2026-12-09)

HOST only. Data: `~/OpenSK-Vita-data-quest4/records.osk` (REFL keeps the ACHR "starts dead" flag 0x200); the other
paks are links to the quest3 / main data. Measurements: BENCHMARK_RESULTS.md "T-QUEST4".

- **Reference containers.** An object reference knows which container holds it (KV_INCONT):
  - set by AddItem / RemoveItem of the ref, by the player taking it, and by "create In" alias fills (ALCA flag
    0x8000: the alias item is created in the inventory of the alias it names);
  - AddItem / RemoveItem on None changes nothing;
  - GetInContainer (CTDA 624) is implemented;
  - GetItemCount of an object ref asks "is it in this container";
  - a ref in a container reports the container's position;
  - the objective marker goes on the container. An item in the player's inventory has no marker.
- **Starts dead.** ACHR flag 0x200 is honoured by IsDead, GetDead, the AI and alias fills. Resurrect clears it
  (RS_ALIVE_SET). A hash set of the 1,151 starts-dead refs keeps osk_q_ref_dead cheap (one bit test for most actors).
- **Rumours.** The RUMO top-level topics (20 in Skyrim.esm) are offered as one choice, "Heard any rumors lately?".
  Each time it is a different rumour, preferring one not yet heard. Rumour and pointer quests start from it.
- **Replay bot:**
  - Quest items in containers:
    - from a body or a chest, the bot loots the item;
    - a hostile, unnamed or levelled carrier is fought first (abstract combat);
    - so is a neutral carrier that is one of the quest's own aliases and is not essential or protected (DA06's giant,
      MS13's Arvel).
  - After a kill, the bot loots straight away. A fight is not a stall.
  - Lines without a fixed speaker are asked of the OR'd GetIsID actors, else of the 4 nearest actors the line is
    available from.
  - Walking to the speaker: before a talk, the bot walks to a far speaker (a quest alias, same space, 600–4096 units)
    and passes through pending set-stage triggers on the way. Farther speakers are still talked to remotely.
  - Walk progress also counts reaching a navmesh waypoint (dungeon corridors lead away from the goal). Going through
    a door restarts the walk budget.
  - The objective-arrival activation only uses refs in the bot's space. Before, a bot at a marker door activated the
    objective's ref behind it: FreeformHeartwoodMill found Leifnarr's body from inside the mill.
- **Debug:**
  - `OSK_TOPIC_FIND=word` (with --talk);
  - `OSK_REPLAY_PRESET=5,10` sets stages after the start;
  - `OSK_EXT_CELL_PASS=1` is the exterior cell-load experiment;
  - `OSK_EXT_CELL_TRACE`;
  - `OSK_STALL_DEBUG` shows the stall state when a stage is forced;
  - `OSK_QUEST_TRACE` logs Quest.SetStage callers and alias activations;
  - `osk-script dumpall --data <dir> <out>` disassembles every script (derived data: keep it out of the repo).

## T-QUEST5: natural main-quest progression, words of power, shouts (2026-12-09)

HOST only. Data: `~/OpenSK-Vita-data-quest5/` holds links only. It has no new paks: records.osk comes from the skills
data, and navmesh.osk is the full-world navmesh, which the replay bot uses on HOST. Measurements: BENCHMARK_RESULTS.md
"T-QUEST5".

Engine (these also block a real player):
- **Words of power, spells, voice slot.** Kept in the quest KV store, so they are saved:
  - KV_WORD (word: OSK_QWORD_LEARNED / OSK_QWORD_UNLOCKED);
  - KV_SPELL (actor, spell);
  - KV_EQUIP (actor's voice slot).
- **Natives:**
  - TeachWord / UnlockWord / IsWordUnlocked;
  - AddSpell / RemoveSpell / HasSpell;
  - AddShout / RemoveShout / EquipShout / GetEquippedShout / IsEquipped (the voice slot only);
  - Spell.Cast (sends OnSpellCast on the source);
  - GetActorValuePercentage;
  - GetFlyingState (0) / SetAllowFlying;
  - Cell.IsInterior, GetWorldSpace, GetNthLinkedRef;
  - Math.Abs / Floor / Ceiling / Sqrt / Pow.
- **ModObjectiveGlobal** mods the global. When the target is reached it completes the objective; otherwise it shows
  the objective again. It returns whether the target was reached (MQ105's phantom count).
- **Magic events from the app** (OskMagicHooks.cast / effect, AppMagicInit on_cast / on_effect / on_equip_shout /
  shout_words):
  - OnSpellCast on the caster (release, first concentration frame, shout);
  - OnMagicEffectApply(caster, effect) on the target and its aliases;
  - OnObjectEquipped when the player equips a shout.
  
  The words of the equipped shout follow the quest's unlocked words. With no quest data it is the full shout, as
  before. With 0 words the shout does nothing.
- **Reference scripts get OnInit** when they first attach. DragonActorScript used to stay in the empty state, so a
  dragon's OnDeath (soul absorb) never ran. An actor base with the "use script" template flag runs its template's
  scripts (Mirmulnir uses the dragon template).
  - Side effect: defaultOnEnter triggers count their targets in OnInit. DA07intro's stage-7 trigger used to fire on the
    first target; it now needs Silus, Madena and the player inside, as in the game.
- **Activate(akActivator, abDefaultProcessingOnly = true)** runs the default processing only, without OnActivate.
  Before, DefaultNoFollowDoorScript and Activate called each other forever (DA16 / DBSideContract: 2.6 billion
  instructions).
- **Door graph.** osk_quest_door_route goes through up to 8 door hops (BFS over spaces, cached). The quest's logical
  walkers keep one hop, because multi-hop walking made MQ302's scene phases time out.
- **Hostility:** alias factions and template flags count, and engaged actors fight (osk_quest_actor_combat_state).

Replay bot only:
- **Shouts.** The bot equips the first shout it knows and shouts at a stall, before setter interaction: each shout
  at most 6 times per stage, at the running quests' alias actors within 1500 units.
- **Doors.** It picks the door by navmesh path cost (`osk_navpath_length`). MQ105 now takes High Hrothgar's front
  doors and crosses the Einarth trigger.
- **`--walk-speakers`.** It walks to every speaker, at any distance, through doors. The chain uses it; the census
  does not (frame cap).
- **Chains.** `--then` takes up to 24 segments. `quest_census.py --chain EDID,...` runs the whole main quest and
  writes a per-quest table.
- **Setter lookahead.** It uses setters of the next 3 undone stages in another space, and any setter in its own space.
- **Debug:**
  - `OSK_NATIVE_TOP=1` logs the 8 most-called natives;
  - `OSK_ALIASES`;
  - `OSK_REPLAY_WATCH=<form>`.

## T-QUEST6: the whole main quest in the app, the remaining shouts, skill-use XP (2026-12-09)

HOST only. Data: `~/OpenSK-Vita-data-quest6/` holds links only (to the chars4 / skills / quest3 / earlier paks).
There are no new paks and no converter change: the magic-effect keyword and summon indexes are built at quest init
from the MGEF / SPEL / SHOU tables already in records.osk. Measurements: BENCHMARK_RESULTS.md "T-QUEST6".

Engine (these also block a real player):
- **OnLoad when a loaded ref is enabled.** Enable() on a ref whose cell is loaded now sends OnLoad, as the 3D appears.
  MQ106 stage 20 (the Sleeping Giant's 0003fb03) is set by that OnLoad, and was forced before.
- **Magic-effect keywords.** HasKeyword on a MagicEffect / Spell reads a compact index (quest.h OskQuestFormKw:
  519 effects / spells, 680 keywords), built from records.osk at init; the MGEF / SPEL / SHOU tables (~1 MB) are
  then freed. Actor.HasMagicEffect / HasMagicEffectWithKeyword and the HasMagicEffect condition use the effects
  applied in the last 10 s (32 slots). MQ106 dragonHitByShout (HasKeyword MagicShout) now works.
- **Package casts conjure.** A Shout / UseMagic package whose spell or shout has a Summon Creature effect places its
  NPC_ next to the target (`osk_quest_actor_cast`, 25 summoning spells / shouts, one living conjured actor per
  caster). MQ105 stage 90: the Greybeards conjure the phantoms, the player shouts at them, and OnMagicEffectApply,
  IncrementPushTargetCount and ModObjectiveGlobal finish the stage without forcing. PlaceActorAtMe is bound.
- **Script class table 4096** (was the VM default 1024; 96 KB on the Vita). Classes are never unloaded and the main
  quest alone passed 1024 during MQ301, so the MQ304 / MQ305 scripts never loaded and those stages were forced.
- **Levelled templates.** A template chain that ends on a levelled list (Sahloknir: MQ106Dragon → lvlDragon →
  LCharDragonAny) stopped on an NPC_ with no factions and AI data aggression 0, so the dragon never fought.
  `osk_q_actor_npc_part` falls back to the NPC_ the game resolved for the ref (world fns actor_traits_npc: the app's
  levelled pick, the converter's LVLN pick in the replay) for factions, actor values and hostility. MQ106 150 / 155
  (kill Sahloknir, absorb the soul) are natural.
- **Locks.** ObjectReference.Lock / SetLockLevel state is queryable (`osk_quest_ref_lock`) and the player can open it
  (`osk_quest_ref_set_locked`).
- **Items used from the inventory.** `osk_quest_item_equipped` sends OnObjectEquipped to the actor and OnEquipped /
  OnRead to the item's reference (KV_INCONT). The app's inventory calls it when a book is read (ui book hook).
  MQ206 20 is set this way (ElderScrollScript.OnEquipped), once the player carries the scroll.

App:
- **Shouts.** Every main-quest shout is in the shout menu once the player knows a word of it (quest state; without
  quest data only Unrelenting Force, as before). The magic module casts the shout's spell with its cooldown; the app
  adds each shout's own effect:
  - Whirlwind Sprint: a dash along the aim (2400 units/s for 0.30 / 0.50 / 0.75 s by words, [ASSUMED] distances);
    collision still slides / stops it, and a teleport ends it.
  - Dragonrend: dragons within 4096 units in a ~60° cone are forced to land where they are and cannot take off for
    15 / 18 / 22 s (the MGEF durations), through the T-CHARS4 dragon behaviour (`osk_actors_dragon_rend`).
  - Clear Skies: the region's most likely clear weather is forced for 25 / 40 / 60 s, then released unless something
    else forced another weather meanwhile.
  - All shouts also reach quest-only conjured actors in front of the player (the MQ105 phantoms), and the quest gets
    OnMagicEffectApply for every effect of the shout's spell, conditioned ones included.
- **Skill-use XP.** `osk_skills_action` turns an action into skill XP with Skyrim's base values (GMSTs from records,
  Update.esm overrides included), then the AVSK use mult / offset:
  - lockpicking: fSkillUsageLockPick* 2 / 3 / 5 / 8 / 13 by lock level, 0.25 per broken pick; locked doors in the
    app are picked when activated (level > 100 = key only; a door with no script lock level is Adept [ASSUMED]);
  - sneak: 30 per sneak attack (a hit while sneaking, undetected, on a target not yet fighting; the attack itself
    keeps the existing damage), 0.625 per second unseen;
  - archery: the hit's damage, like melee;
  - smithing tempering (fTemperingSkillUseMult 1), alchemy (potion value), enchanting / disenchanting / recharging,
    barter (gold value; Speech).
  - Smithing-create and enchant base values have no GMST; the caller passes them. Speech persuasion already came from
    FavorDialogueScript → Game.AdvanceSkill.
- Door and container activation reach the ref's quest scripts (OnActivate / alias scripts).

Replay bot only:
- **Frontier stage.** GetStage only moves up, so when another quest set a stage ahead of time (MQ301 sets MQ302 310
  before the council), the quest's own stages looked done and the replay forced the next ones, skipping MQ302 300,
  whose fragment gives the player the controls back. The bot now works from the quest's own highest stage, if it is
  past the stages set in order before the jump (a SetStage below the current stage, such as Odahviing's MQ303 50 at
  stage 120, is not a frontier).
- With player movement disabled (the MQ302 council), the bot no longer walks to a speaker: after 5 s it talks from
  where it is.
- It uses quest items from its inventory (books / scrolls whose ref script has OnEquipped / OnRead) and fights the
  objective's own target from 4096 units (Sahloknir on the burial mound the navmesh path does not climb).
- `OSK_BOT_TRACE` prints the player's vehicle.

## T-QUEST7: the main quest with no forced stages (2026-12-10)

HOST only; no emulator or hardware run. The MQ101 → MQ305 replay chain forces **0** stages (T-QUEST6: 18).
Measurements: BENCHMARK_RESULTS.md "T-QUEST7".
Data: `~/OpenSK-Vita-data-quest7/` is links to quest6 plus a **new records.osk**, which the engine needs: tables XLOC
and XAPR, a larger REFL, and INFO with the legacy flags. Without it the engine still runs, with the old behaviour for
MQ106 75, MQ201 240, MQ204 110 and MQ205 / MQ206 / MQ301.

Engine, app and converter (these block a real player too):
- **Update timers are per object** (script_vm.c). RegisterForUpdate from one script now sends OnUpdate to every
  script on that object. MQ106 160, MQ302 320 / 340.
- **Exterior locations (XLOC).** A cell row per exterior cell with a location, and a row per world (cell 0x7fff) for
  the fallback (`osk_quest_exterior_location`). GetCurrentLocation, IsInLocation and CLOC events now work outdoors.
  MQ106 75, MQ301.
- **OnLocationChange on NPC aliases** when the actor moves between locations (`loc_step`). MQ203 30, so MQ202.
- **Scene phases that wait for a quest stage** (only GetStage / GetStageDone / GetVMQuestVariable) time out after
  300 s, not 20 s. MQ203 300.
- **Activate parents (XAPR).** Activating a ref activates the refs that name it as their XAPD parent, with the delay
  (queue of 32). Tower of Mzark, MQ205 100 / MQ206 20.
- **Condition 630 GetVMScriptVariable**; IsEssential uses the script flags; GetPlayerTeammate.
- **Animation event registrations** (96) are reused when full: dead senders first, then the one delivered longest
  ago. Before, a full table dropped new ones without a word, so the Clear Skies words never reached their triggers.
  MQ204 110.
- **Enable() on a loaded ref that never had a script instance** now attaches its scripts (OnInit, OnLoad). MQ204 110.
- **Shouts hit scripted objects** (`osk_quest_shout_objects`): OnHit with the shout's spell on enabled, scripted,
  non-actor refs in range and in a ~60° cone (at most 32). The MQ204 and Sovngarde fog reacts only to this. The
  converter adds the shout-trigger refs to REFL.
- **ActiveMagicEffect scripts**: OnEffectStart / OnEffectFinish, GetTargetActor, GetCasterActor. One instance per
  MGEF, and the finish always comes after 10 s [ASSUMED]. MQ301 (Call Dragon).
- **Essentials bleed out**: in the app an essential actor goes down and gets up instead of dying (Alduin in MQ206).
- **Legacy INFO flags** are converted (goodbye / say-once lived in the old field). MQ201 240.
- **App shout list**: Fire Breath and Call Dragon were missing from the voice slot. Fire Breath burns dragons up to
  1500 units away in the cone [ASSUMED range].
- Natives bound: ActorBase SetEssential / SetProtected / SetInvulnerable / GetRace; Actor GetRace / IsEssential /
  IsBleedingOut / SetPlayerTeammate / IsPlayerTeammate; Cell.IsAttached; ActiveMagicEffect GetTargetActor /
  GetCasterActor. Still unbound and only for presentation: TranslateTo, SetMotionType, Say, PlayImpactEffect,
  KnockAreaEffect, PushActorAway, SetOutfit, animated-object references, SetSittingRotation, stat counters.

Replay bot only (the player's skill, not the engine):
- dependencies between quests may be nested, and a stage may have setters in several quests (MQ204 / MQ205, MQ301);
- it waits 900 frames after an activation (8 times per stage; doors do not count);
- Tower of Mzark solver; uses the least-used shout first; shouts where an objective has no target, or at an invisible
  wall; leads Odahviing under the trap; walks into the set-stage trigger next to a speaker who is still disabled;
- "beats" essentials instead of killing them; leaves actors alone that a script disabled;
- walk cap × 3 with --walk-speakers; tries the other answer when a stage is set by dialogue only (MQ301 230).

## T-QUEST8: the faction questlines (2026-12-10)

HOST only; no emulator or hardware run. Measurements: BENCHMARK_RESULTS.md "T-QUEST8".
Data: `~/OpenSK-Vita-data-quest8/` is links plus a **new quest_ai.osk** (build/host/tools/oskc/osk-questai). It is the
only new file the Vita needs. Every new table is optional: with the old quest_ai.osk the engine runs without the
features marked [data].

Engine, app and converter (these block a real player too), by effect:
- **"Stop quest on end" scenes end their quest** (SCEN flag 0x2, read as "stop on quest end" before). About 720 of the
  game's quests hold one scene each: a talk between two townspeople, a warning, the distress at a killing. They never
  ended, so hundreds were running after a few hours, kept their actors (a blocking greeting that never went away) and
  filled the AI slots. With it: **hours until reset** of story-manager quests (SMQN RNAM, 'SMHR') [data], so the same
  talk does not start again at once.
- **A story event starts only a quest it fits** (`osk_q2_event_fits`): the required "from event" alias, a reference or
  a location, has to pass its own conditions. A sparring match's crowd event used to start the innkeeper's walk to a
  rented room; the war's fort quest took Fort Hraggstad before its bandits were dead. Conditions
  GetLocAliasRefTypeDeadCount / AliveCount (600 / 601).
- **A scene does not start while its quest is stopped**, and "stop quest on end" waits for the scene's end fragment (a
  SetStage in it started the quest, and the scene, over and over).
- **An object that activates itself** does not hear it in a state without OnActivate (`osk_script_send_event_handled`).
  defaultButtonSCRIPT sits on many levers and buttons. It used the whole script budget, every frame, from the first
  press on (the Companions chain: 739 → 15 µs a frame, HOST).
- **A thread that loops without waiting** (64 backward jumps) goes on in the next frame (`LOOP_CAP`, script_vm.c). Only
  with a frame budget. It logs "loops without waiting" once per function.
- **A quest that runs again starts over**: stages, objectives, script variables. Scripts of stopped quests attach on
  demand (the Companions' story quests start each other). The aliases of a stopped quest outlive its last fragments.
- **Dialogue**: "invisible continue" lines, choices without text, walk-away answers, the end fragment settles before
  the next line is chosen, a topic that goes on with itself says each line once.
- **Location.IsChild** was the wrong way round, so IsInLocation was true only for the very same location.
- **Aliases**: ref-type aliases of one quest get distinct refs; "force into" aliases (ALFI); Player as a unique actor;
  GetRefTypeAliveCount / DeadCount; trigger volumes a quest alias names send their events to the alias's scripts (TRIG
  has 93 more rows) [data].
- **AI**: package conditions with script variables ('AIST') [data], force greets wait at their place until the player is
  near, followers walk behind their leader and come through doors, the actors near the player and those who follow the
  player get the package slots first; 32 scene slots.
- **Events**: OnSit / OnGetUp and sleep ('FURN') [data], OnTrigger while inside, OnEquipped / OnRead on alias scripts,
  OnDying, OnCellAttach, items taken, moved and given, the load events of a ref moved into a loaded cell. Taking an item
  and using a body activates it first.
- **Magic**: spells land on scripted objects and actors (hit, ward, effect), staffs; HasSpell, GetEquipped, ghosts.
- **Objects that break** ('DEST': OnDestructionStageChanged, DamageObject) and **talking activators** ('ACTV': shrines, the
  Night Mother, the Whispering Lady) [data]. In the app: levers, altars, scripted furniture and talking activators can
  be used, and a swing hits what breaks.
- **Other**: race keywords ('RAKW') [data]; an actor's own scripts come before its template's; None counts as 0 next to
  a number; an actor that casts on itself is not in combat; perks by script; bribes and threats [ASSUMED: a bribe costs
  50 + 10 x level gold; a threat works with Speech 50 or at the other one's level].

Replay bot only (the player's skill): it walks to speakers, hunts, loots, picks locks, sits, sleeps, waits (up to eight
times a stage), wears, casts, places and gives items where a script or a line asks for it; works on another open quest
of the line when the target has no way on; cells load around it as in the app. New: `OSK_REPLAY_LEVEL=N` (player level),
`OSK_REPLAY_WATCH=<ref>`, `OSK_DIAG=1` (why a stage's lines are not offered), `OSK_REPLAY_ASSUME_LOADED=1` (old loading).

What still blocks a player in the app (the replay does these through the quest module):
- no sleep / wait menu (osk_quest_sleep / osk_quest_wait exist); no pickpocketing and no putting items into containers
  (osk_quest_item_given exists); spell tomes do not teach spells;
- message boxes have no buttons: the script always gets the first one (DA11 70 needs the second; MESG is not converted);
- "activate" perks (feeding, cannibalism, taking blood with the essence extractor: DA04 50) do not exist;
- no followers outside quests (DA02 needs one to sacrifice);
- what breaks is whole again after a load; exterior cell-load events are still off (OSK_EXT_CELL_PASS).

## Known gaps
- T-QUEST: escorts and follow packages walk straight lines in the quest's logical simulation (no navmesh outside the
  app's actor module), so road trigger volumes that the real path crosses can be missed. That is why MQ102A/MQ102
  still force stages (FriendTravelChatter triggers). In the app, loaded actors use the navmesh; unloaded ones do not.
- Combat is abstract in the replay (hits + kill after a few seconds). The app sends OnHit for the player's hits on NPCs
  and OnCombatStateChanged when an NPC engages or drops the player; NPC-vs-NPC combat and hits on the player are not
  reported. StopCombat does not calm an app combatant that is already hostile.
- Story events sent: CLOC, KILL (player kills and script Kill()), SCPT, ADIA. Other event types are not sent.
- (T-QSPIKE) Story-manager and Quest.Start starts finish over several updates (400 µs per update). Until then the
  quest is RUNNING with partly filled aliases, before OnInit and its startup stage. Alias flag 0x20 "In Loaded Area" is
  not honoured.
- osk-sim cannot walk: the live intro stops where MQ101 gives the player control (stage 160).
- Vehicles: the cart has no wheels/animation of its own (it is moved as a ref); seat offsets come from the positions
  at SetVehicle time.
- (H3) The voices of the whole game that voices.osk lacks are in voices_quests.osk and voices_generic.osk (see docs/audio/AUDIO_PLAN.md section 8);
  line timing uses the clip length (osk_audio_clip_duration) with the text estimate as fallback.
- Dialogue does not freeze the player or turn the actor. (Q3: GetIsVoiceType/GetIsRace/GetIsSex use the traits NPC_.)
- Quest markers: the way over the doors (`quest_route.c`, issue #21; INTERFACES.md "Quest marker routes"). A target no
  door leads to points at its location's world marker, or is not shown without one. The compass shows only targets in the player's space. Markers on
  the local map are not drawn yet.
- Actor hook: quest state is polled every 15 frames. MoveTo into another location releases the actor; it reappears
  when the player gets there. Actor positions are not in the save beyond the quest's moved state.
- Inventory is a count store. AddItem does not create real items and RemoveAllItems is unbound (default handler).
- Class payloads are read with synchronous pak reads when first used (at init, 523 classes for the start-game
  quests). Later first uses can cause a small hitch on Vita.
- (T-QUEST2) The replay talks to quest actors remotely, without walking to them. Long conversations work, but a
  scene that the game starts near the speaker can be missed. MQ105: after Arngeir's blocking branch, the Einarth
  teaching scene (0002F5BE) does not start; base reached it through a forced stage. Not root-caused yet.
- (T-QUEST2) No collision in the replay: the bot walks past the MS13 claw door puzzle (stage 50 is skipped, which the
  game allows). The golden claw is a world ref the bot takes.
- (T-QUEST2) HasLOS = same space and within 4096 units (no geometry). (T-QUEST3: FormList inventory filters are
  resolved.)
- (T-QUEST2) Exterior cells get no cell-load pass (only interiors the player enters). Exterior refs still get the
  alias load events.
  T-QUEST3 tried a 5 × 5 exterior grid pass (OnCellLoad / OnLoad / OnCellAttach for scripted refs that come into the
  area). It made the census worse (forced 782 → 797: DA03, MS03, CR08, FreeformHeartwoodMill) and was not kept. Needs
  a per-ref look at why those OnLoad handlers set the quests back before another try.
- (T-QUEST3: now 115 quests / 330 stages; what is left mostly depends on other quests' state (GetVMQuestVariable,
  e.g. DarkBrotherhood FirstSet_var for the contracts), College / faction membership (MGR02), player level
  (GetLevel >= 10, Actor.GetLevel unbound in 237 runs), items, or condition functions 264 / 624 / 638 / 654 / 655 that
  are not implemented.)
- (T-QUEST2) Quest-giver dialogue at stage 0 is the largest census blocker (124 quests): the topics usually need the
  story-manager start event data (aliases, location) that a direct start in the replay does not have. Radiant
  quests started directly can stop themselves: BQScript stops BQ01–04 when the player is not in the unfilled
  Alias_Location, which is the game's own logic.
- (T-QUEST2) MQ102A ends at stage 200 without the completed flag on the natural path (the flag is set on MQ102's
  quickstart path). MQ103 stage 100 has no setter. FavorJobsBeggars has no stages.
- (T-QUEST2) Older builds reject a save that contains the `TIMG` section (written only while game-time timers are
  pending).
- (T-QUEST2, intro) The prisoner carts are not drawn moving: the world module draws a ref at its cell placement, and a
  quest-moved non-actor ref has no drawn transform (world / renderer owner). Riders now sit on seats that follow the
  cart's logical position (seat slots, cart height from the horse's path), in the standing idle pose (no sitting clip).
- (T-QUEST2, intro) Unbound natives the intro uses: SetOutfit, EquipItem, UnequipItem, RemoveAllItems,
  SetHeadTracking, Add / RemoveDependentAnimatedObjectReference, Game.SetSittingRotation, ActorBase.GetRace
  (prisoner outfits and gear, head tracking). No dragon animation set in the data, so Alduin is absent.
- (T-QUEST3, fixed T-QUEST4) MGRAppOnmund01 completes again with nothing forced. DA07intro is at 0 forced.
- (T-QUEST4) MQ105 Einarth teaching scene (0002F5BE). Stage 20 (trigger 000649bc, just inside High Hrothgar's front
  doors) starts the scene, and it never fires in the census. Two causes:
  - The census starts MQ105 cold. In the game, MQ104B sets stages 5 and 10. `OSK_REPLAY_PRESET=5,10` gives stage 15,
    but still no stage 20.
  - The objective marker uses the back door (000877d1 → next to Arngeir). door_marker picks the door whose far side
    is nearest the target, and with player-to-door distance added it still wins. Only the real mountain path (front
    doors 000877d2 / d3) passes the trigger, and that needs exterior navmesh path cost in door_marker.
  - MQ105 stage 50 needs the player to shout (Unrelenting Force on the Greybeards), which the bot cannot do.
- (T-QUEST4) Walking to the speaker covers the same space up to 4096 units. Walking to every speaker (any distance)
  took 131–518 s of game time per trip. That forced 738 → 650 only because about 30 quests ran out of frames (the
  census cap), so it is not used. A fast-travel model would be needed.
- (T-QUEST4) Exterior cell-load events: `OSK_EXT_CELL_PASS=1` sends OnCellLoad / OnLoad / OnCellAttach to own-script
  refs entering the 5 x 5 grid. The census is still worse (738 → 748), so the pass stays off. Causes found:
  - It removed replay shortcuts. FreeformHeartwoodMill's "natural" stage 30 was the bot activating the corpse from
    inside the mill; that shortcut is now gone in the default build too.
  - Exterior OnLoad scripts the engine does not support change world state. DA03: 796k instructions and 58 VM errors
    instead of 3.7k and 1, and the shrine scene 0001CDBD no longer starts after stage 150.
  - Retry once more exterior natives / script state are supported. Census noise: MQ302 once ran to the frame cap
    under 6 parallel jobs (time-sliced starts); alone it completes.
- (T-QUEST4) Dialogue blockers left (about 100 quests) are mostly game prerequisites:
  - other quests' VM variables (DarkBrotherhood contracts, DialogueRiften pDia*, MGR);
  - faction, skill, items or relationship;
  - quest dialogue conditions (College membership, MQ stage, skill ≥ 90).
  GetBribeSuccess / GetIntimidateSuccess / IsInFriendStateWithPlayer (654 / 655 / 638) are not implemented. They
  gate on gold, level and favours.
- (T-QUEST3) Story-manager quest nodes: XNAM (max concurrent quests) is not honoured; the converter stores XNAM / MNAM
  in one field, and XNAM is 0 in every Skyrim.esm SMQN.
- (T-QUEST5, fixed T-QUEST6) MQ105 stage 90: the Greybeards summon phantoms (UseMagic packages with summon spells) that the player
  shouts at. Summons and UseMagic spell inputs are not modelled (not in quest_ai.osk), so stage 90 is forced. The
  shout path (85 by equipping, OnMagicEffectApply on a phantom alias, ModObjectiveGlobal) is in place.
- (T-QUEST5, fixed T-QUEST6) MQ106 dragonHitByShout checks HasKeyword(MagicShout) on a magic effect. form_keywords does not read MGEF
  keywords yet.
- (T-QUEST5, fixed T-QUEST6 / T-QUEST7) The app loads only Unrelenting Force. Whirlwind Sprint and Dragonrend are known to the quest state
  (EquipShout / TeachWord), but the app cannot cast them. MQ206 180 (Dragonrend3Effect) is not set in the chain:
  it goes 140 → 200.
- (T-QUEST5, fixed T-QUEST6 / T-QUEST7) Main-quest chain: MQ301 waits on MQ302 (Season Unending), so its stages are forced through the
  dependency. The bot does not reach Sovngarde (MQ304 / MQ305 force almost every stage in the chain; the cold census
  forces 3 / 2). MQ106 stage 20 (activate 0003fb03 at the Sleeping Giant) is activated but not set.
- (T-QUEST5) The quest KV key packs kind << 60 in 64 bits, so kinds 16–20 share key space with kinds 0–4:
  FLSTIDX / INCONT (T-QUEST3/4) and WORD / SPELL / EQUIP (T-QUEST5). This only collides when the same (a, b) form pair
  is used in both kinds, and no such pair is known: a word or spell id is never an actor or faction pair. Not changed,
  because saves store the raw keys.
- (T-QUEST5) WE01 scene 0001DD0A ends and restarts every frame (also in base).
- (T-QUEST7) Activate parents send script events only. The moved gate / lens has no collision or animation, and the
  XAPD flag "parent activate only" is ignored.
- (T-QUEST7) Any shout opens the MQ204 / Sovngarde fog (the game's script does not filter the hit). The fog closes
  again at once on screen, because the 3-word spell id does not match the script's property; the stage is still set.
- (T-QUEST7) Magic effect scripts: one instance per MGEF, a fixed 10 s duration. Two targets at once share it.
- (T-QUEST7) The replay has no collision or combat movement, so 0 forced means every stage is reachable through the
  quest scripts. It does not prove that each place can be walked to. The app's world pak covers Tamriel x 0..11,
  y -25..0 and not WhiterunDragonsreachWorld, so the MQ301 trap cannot be played on the device yet.
- (T-QUEST7) The census still forces 641 stages in 310 cold-started quests (MQ family 109): those quests start without
  the earlier quests' state. MQ201Malborn: the bot asks each topic at most three times and uses them up too early.
