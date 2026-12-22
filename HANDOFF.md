# Technical handoff

## State (2026-12-08, session 1; updated after wave 2)
- Repo skeleton, format contracts (shared/include/osk), runtime contracts (engine/common), CMake host+vita
  presets, no-GL guard, contract test: DONE and building (`ctest --preset host` passes, Vita configure/build OK).
- Wave 1 agents launched on branches `wave1/*` (see TASK_GRAPH.md).

## Execution mode switch (2026-12-08 16:00, user-scheduled)
ULTRA -> ECONOMY: `execution_mode: ECONOMY`, `parallel_agents: true`, `max_concurrent_agents: 2` (AGENT_CONFIG.md).
Running agents (P4) finish normally; from now on at most 2 delegated agents at once, only high-value independent tasks.
2026-12-09: the user raised the limit to 3 concurrent agents ("Parallel agents can go up to 3").

## Unattended Vita runs (2026-12-08)
`scripts/vita_auto.sh` builds, deploys over WiFi (vitacompanion FTP + command port), runs, waits, collects, imports
and decodes crashes. Setup and triggers: docs/VITA_AUTOMATION.md. Engine triggers: autoexit.txt, mute.txt,
run_done.txt (main_vita.c). The build id is now generated per build (cmake/build_id.cmake).

## Environment facts
- VitaSDK: `~/vitasdk` (gcc 15.2.0, built 2026-05-24). `VITASDK` is not exported by default; the root
  CMake falls back to `~/vitasdk`.
- Offline shader compiler: `scripts/psp2cgc.sh` → `~/vita-shader-compiler/psp2cgc.exe` under Whisky Wine
  (~1.4 s per shader). Verified compiling a trivial vertex program.
- Vita3K: `~/vita3k/Vita3K.app`; its ux0 is `~/Library/Application Support/Vita3K/Vita3K/fs/ux0`.
- Skyrim LE data: `~/Library/Application Support/Steam/steamapps/common/Skyrim/Data` (read-only).
  SE data also present (`.../Skyrim Special Edition/Data`), not targeted yet.
- Reference clones: `~/OpenSK-Vita-refs/{opensky,vitaGL}`. Prior native GXM work by the user:
  `~/vita-pbr-demo` (GXM renderer + Cg shaders), `~/MoreMem-Vita`.
- Real Vita hardware: not reachable from this session. All perf numbers so far are none / emulator only.

## Next tasks
See TASK_GRAPH.md.

## Wave 1 delegated agents (T3 delegate_task, worktree isolation, base 744a188)
| Agent | Model | Task |
|---|---|---|
| A gfx | Opus | T-A1..A3 native GXM renderer + shader pipeline + microbenchmarks |
| B1 assets | Opus | T-B1 BSA/NIF/DDS -> meshes.osk/textures.osk |
| B2 world | Opus | T-B2 ESM/cells/LAND -> world_tamriel.osk + needed-lists |
| C core | Sonnet | T-C1/C2 core + platform + memory probe |
| D world | Opus | T-D1/D2 streaming, residency, visibility |
| E visual | Opus | T-E1 Skyrim rendering study + Cg shaders + validation method |
| F game | Sonnet | T-F1 entities, player, camera, collision |
| G research | Sonnet | T-G1/G2 audits + Vita3K/CI/bench tooling |
If the session dies: each agent's worktree branch holds its commits (`git worktree list`, `git branch -a`).

## Progress log
- B2 merged: world_tamriel.osk (168 cells x0..11,y-13..0; 9955 refs; 168 terrain tiles; 668 LOD entries) in ~1 s.
- F merged: entities/collision/player/camera, host-tested.
- First reference renders with tools/oskview (host software rasteriser) from real converted data:
  `build/host/tools/osk-view --x 17500 --y -50500 --z 1400 --yaw 45 --pitch -9 --radius 3 --out riverwood_wide.png`
  → Riverwood recognisable with original meshes/textures/terrain layers (captures in OpenSK-Vita-data/captures/).
  Confirms: B1 swizzle/BC decode, quantisation, REFR matrices, terrain decode, winding (CCW) are consistent.
- B1 merged (6980 meshes/5286 textures, 0 failures; whole LE Meshes/Textures BSA parse clean). Full region
  conversion: `scripts/build_data.sh` (~3 s warm).
- C merged (core/platform/jobs/profiler, Vita probe; 2049 on-device checks pass in Vita3K). App SFO ATTRIBUTE2=12.
- Integration note: game settings `stick_y_down_positive` must be 0 (platform input +y = up).
- Wave 2 agents: F2 animation (HKX), B3 interiors/doors/records, B4 Havok collision + skinned meshes, H audio.
- Side project (user request 2026-12-08): Agent V builds a hardware-calibrated Vita3K fork at
  /Users/jwalr/Vita3K-hwsim (branch `hwsim`, handoff HWSIM_HANDOFF.md) + an auto-run calibration VPK
  (hwsim/calibration/, results to ux0:data/hwcal/*.json). Not an engine dependency. Engine perf tooling may
  later call its `hwsim-run` CLI; results follow bench/host/README.md JSON schema.
- Concurrency: 9 agents running (one over AGENT_CONFIG max 8, by explicit user instruction); no new engine
  agents until back under 8.
- A merged: native SceGxm renderer (3 display buffers, CDRAM/main pools, shader patcher, E-ABI programs, D3D depth),
  GXM bench. gfx links osk_shaders; SceSharedFb shim removed; no-GL guard uses a word boundary for GLES.
- W merged: env.osk (84 weathers, 6 climates) + engine/env; D-009 extended OskFrameView fed to the gfx frame block;
  app drives time of day (start 12:00, timescale 20) and weather (Riverwood: WeatherPineForest region).
- H merged: engine/audio (IMA ADPCM, SceAudio) + sounds/music/voices.osk; app mounts packs, updates listener,
  plays day/night exploration music (placeholder until H2's sequencer).
- B3, F2, B4, E2 merged. Contracts promoted to shared/include/osk: env.h, audio.h, cell_ext.h, records.h (v1.2),
  anim.h, collision.h, skin.h. OskColShape.reserved renamed ext_offset (layout unchanged, asserted).
- **First full slice run in Vita3K (EMULATOR, correctness only):** OpenSKVita.vpk streams Riverwood with real
  meshes/textures/terrain/LOD, env lighting, audio packs; 110 s without crash; window capture
  OpenSK-Vita-data/captures/vita3k_riverwood_slice_window.png. Artefacts: effect/particle/cloud meshes drawn
  opaque black (B5 flags + E3 translucent pass), no sky dome yet. Vita3K BMP framebuffer dumps come back black
  even with surface sync; use `scripts/vita3k_run.sh --window-shot N` (macOS window capture) instead.
- Vita app: `_newlib_heap_size_user` = 160 MiB (app init failed at the platform's 16 MiB default).
- Wave 3 agents (base bee2aaf): R1, B5, E3, F3, H2 (see TASK_GRAPH.md). Still running from wave 2: S (Papyrus),
  V (Vita3K hwsim, separate repo). 7 agents running.
- S merged: scripts.osk (10,015 scripts, 0 failures; VMAD 16,148 forms) + engine/script VM (module `script`); contract
  osk/script.h, OSK_ASSET_SCRIPT = 12. Natives mostly stubbed; next = quest/alias module (T-Q1).
- H2 merged: soundscape.osk (OSSC, osk/soundscape.h) + engine/audio/soundscape.c: Skyrim music types/tracks (town music
  via location keyword, [M]), region/weather ambience, 8306 emitters, footsteps (material = dirt until collision hits
  carry triangle materials). OSK_AUDIO_MAX_PAKS raised to 8. Pending: combat trigger, interior cell attach hook (R1).
- F3 merged: engine/actor (24-actor pool, skeleton+skin+anim, distance-based update rate, jobs, wander/face player),
  ACHR/NPCA/ARMA/HDPT/ACTC tables (osk/actors.h, grid key kind 2) in actor_records.osk, actors_npc.osk (2,091 skinned
  meshes). FaceGen heads need no special case (B4's offset was a dummy-bone artefact); skinned FaceGen OSKM bounds are
  NOT world-meaningful (never cull with them). Riverwood exterior: 3 guards; townsfolk need AI packages.
- Shared Vita3K ux0:data/opensk: several agents copy test paks there (world_tamriel.osk, records.osk, actor paks are
  currently copies, not symlinks). Before a lead verification run, re-link to /Users/jwalr/OpenSK-Vita-data.
- B5 merged (contract v1.3): EditorMarker/emitter shapes dropped (cause of the black rings/arrows), refraction/effect
  falloff/soft/palette/sky-layer/soft-light data kept, LOD normals kept, LOD atlas 1024, skinned-in-static NIFs baked
  (all pine trees now render), 7902 meshes / 8442 textures, actors.osk palettes resolved to OSKS bones.
  `scripts/build_data.sh` = one command (~52 s + audio), atomic publish. Vita3K after B5:
  captures/vita3k_riverwood_after_b5.png — artefacts gone, pines visible (EMULATOR).
- Tests that read the live data paks (actor_data etc.) can fail transiently while an agent republishes a pak.
- Vita3K ux0 paks re-linked to the data dir at 11:27; agents' copies kept as *.agentcopy.
- R1 merged: static collision from collision.osk (player stops at walls/doors), doors with fade + streaming hold
  (Riverwood<->Sleeping Giant Inn, WhiterunWorld<->Breezehome), interior lighting (env.osk, XCLL fallback), 4 point
  lights/frame, Bleak Falls Temple room culling (5/34 rooms visible, 1,492 refs culled). osk-sim --door-test.
  Load times HOST 0.04-1.4 s, EMULATOR 0.03-0.7 s. HUD drawn line by line (gfx debug text caps at 255 chars/call).
- Q1 merged: engine/quest (module `quest`): 1,815 quests, 334 start-game quests started at init (41 ms in Vita3K),
  159 natives, aliases (6,018/12,894 filled offline; condition fills pending), save/load; QUST/GLOB/REFL/LCTN tables
  (osk/records_quest.h, records v1.3; records.osk now 12.4 MB, osk-records keeps existing entries). MQ101 replay
  completes but 106/124 stages had to be forced (no scenes/dialogue/AI/conditions). scripts.osk must be linked in
  Vita3K ux0 (done). Vita3K capture: captures/vita3k_riverwood_quests.png.
- E3 merged: effect colour fix (root cause of black FX), exact NiAlpha blend mapping, effect falloff, refraction skip
  (purple fire), built-in sky dome + float sun disc + cloud layers, point-light program variants, GPU skinning
  (uBones[192], lit/litnm skin programs), terrain UV 24/cell, foliage wrap from param_h, state sort by program/texture
  (Riverwood: prog 41->24, tex binds 1024->~760), osk_gfx_fade, interior sky skip. Lead wiring: palette texture in
  material slot 3 (resource.c), weather cloud textures kept resident by app (OskAppFrame.sky_tex) ->
  osk_gfx_set_sky_textures in main_vita. Clouds visible in Vita3K (captures/vita3k_riverwood_clouds.png).
- **Data hazard (11:44):** an agent's full build_data.sh from an older base rewrote records.osk without quest tables.
  Regenerated from main at 11:49. Rule (sent to agents): rebase before publishing, OSK_SKIP_* for unchanged stages,
  own tables in separate paks. TODO lead: make osk-records refuse to drop table kinds present in the existing pak.
- P0 merged: engine/app/route.{c,h} (deterministic input routes, fixed 1/30 s), bench/routes (5 routes), bench_slice.sh
  {host|vita3k|hwsim|import} --compare/--update-baseline, HOST + EMULATOR baselines (EMULATOR counters bit-identical
  across runs; timings noise). Real-Vita how-to in PERFORMANCE_BASELINE.md (ux0:data/opensk/route.txt auto-run).
  OSK_BUILD_ID define added. hwsim mode blocked: V's portable data folder has no paks (PREDICTED run not taken).
- B6 merged (contract v1.4, osk/landscape.h): tree LOD billboards OSKB (Tamriel 18,164 instances), enable parents
  (OskCellEnableParent, OSK_REFF_ENABLE_PARENT), water types OSKQ (+ cell water_form_id), procedural grass OSKG.
  Runtime consumers not written yet (world tree LOD + grass, enable parents, gfx water) -> T-W2.
- F4 merged (contract osk/packages.h v1): PACK/ASCH/ADOR/ATTA tables in actor_records.osk, schedules for 731 enabled
  scheduled actors (Riverwood townsfolk outside by day, home/inn at night), low simulation for unloaded actors, location
  tracking (interiors), walk/run/turn, footstep event callback, rigid weapon/shield attachments (actors_static*.osk),
  13 creature/humanoid anim sets. App passes env hour+day to actors. build_data.sh builds actors_static*.osk.
  records.osk + actor_records.osk regenerated from main at 11:55 (74 tables).
- scripts/vita3k_run.sh --window-shot captures the first window named Vita3K: Agent V's fork may be running its own
  calibration VPK concurrently; winid now matches the window title (title id), fixed 11:58.
- O1 merged (experiment REJECTED as stated): offline per-cell static batching cuts draws 15-27% (not 2x), no texture
  bind reduction, +8 MB mesh, +3-10% tris. Kept behind OSK_BATCH=1 (overlay world_tamriel_batched.osk, OSK_REFF_BATCHED
  bit 10). Real levers per O1: terrain quadrants dominate binds (851/1059, 5 layers each) -> sort terrain by layer set;
  dedupe identical material UBs; measure per-draw cost on hardware (T-P1). Queued for the next gfx agent.
- V finished (separate repo /Users/jwalr/Vita3K-hwsim, branch hwsim @ 9c336ff9, HWSIM_HANDOFF.md). Calibration VPK
  dist/VitaHWCalibration.vpk (OSKB00001, gitignored: Sony-compiled shaders). On a Vita: install, run 15-25 min plugged
  in, copy ux0:data/hwcal/results_*.json, `hwsim/tools/hwsim-calibrate all results_X.json -o hwsim/runs/fit-X`.
  Fork binary Vita3K-hwsim, own portable folder (paks symlinked), `hwsim/tools/hwsim-run` used by bench_slice.sh hwsim.
  All CPU/syscall/GPU/storage coefficients PROVISIONAL until that run. First PREDICTED (uncalibrated) riverwood_walk:
  30 fps, GPU-bound 26.1 ms GPU vs 12.2 ms CPU, main mem peak 198.5/256 MiB, 394 storage stalls. Under hwsim the walk
  route times out before the last waypoint (stock Vita3K arrives in 16 s; same missing-asset warnings in both) ->
  investigate (T-P2).
- Q2 merged (records v1.4 proposed, osk/records_dialogue.h): CTDA conditions + aliases, story manager, timed scenes,
  dialogue topics/lines (70,866 conditions, 15,037 topics, 31,465 lines), engine/dialogue (greeting, topics, voice at
  actor), CROSS talks to actor in 200 u / 25 deg cone, Vita dialogue UI. MQ101 HOST replay: 27 natural stages (Q1: 5),
  quest completes. GetOwningQuest on scene/topic fragments fixed. records.osk republished 12:12 (82 tables, 25.4 MB).
  convert_records.sh fixed to target the live records.osk (osk-records keeps existing entries + writes atomically).
  Open requests: osk_actors_pick + player freeze in dialogue + actors consume osk_quest_ref_disabled/position (F-next);
  world player location + location-change story events + trigger volumes (W-next); audio clip duration; re-convert
  voices with generic dialogue folders.
- T-P2 launched: hwsim walk-timeout investigation, osk_prof_last_cpu_ms, gpu_alloc_failures, interior route hook,
  osk-records table-drop protection.
- U1 merged: engine/save (OSKV v1 saves, CRC per chunk, worker-thread IO, .bak fallback on Vita), engine/ui (title,
  pause, quick save + 3 slots, journal, map, settings). Lead: title screen is skipped when ux0:data/opensk/route.txt,
  autostart.txt or dialogue_demo.txt exists; scripts/vita3k_run.sh writes autostart.txt by default (--title-screen to
  see the title). Open: script VM reset in osk_quest_load, globals reset, objective alias text API, actor
  save/load, osk_gfx_rect + ',' and apostrophe glyphs, real map-marker table.
- F5 merged (osk/navmesh.h v1 proposed): navmesh.osk (198 cells, 3.8 MB), budgeted A*, furniture use (sit, sleep,
  lean, chop, tanning rack). actor.c mounts navmesh.osk itself. Open: furniture clips (~3 MB) on demand, door
  triangles, idle markers, interior static collision for actors.
- E4 merged: terrain sorted by layer set + reorder window (tex binds -18..-34%), shared material UB pool
  (gfx_matpool, UB binds -27..-38%), submit sort/draw split, sampled GPU timing (ux0:data/opensk/gfx_gpu_timing).
  Open: H3 distant-terrain LOD texture (contract change), converter fixed layer slots, route CSV ub_binds/sort/draw.
- **First real hardware data (12:29):** the user ran the calibration VPK on a Vita (FW 3.73). Raw in
  bench/hardware/, summary in HARDWARE_CONSTRAINTS.md + BENCHMARK_RESULTS.md. Old hwsim model held-out error 79.6% ->
  T-V2 refit. Engine VPK (build in scratch hw_build.txt) + all paks + route.txt (4 routes) + gfx_gpu_timing=30
  copied to the Vita's ux0:data/opensk (VPK at ux0:/OpenSKVita.vpk) for the first engine HARDWARE run (T-P1).
- W2 merged: tree LOD blocks (treelod_v, 16-cell radius), water planes with WATR material, engine/grass (radius
  1280, density LOD, 12k tri cap, OskGrassConfig), enable parents (+ quest ref disabled callback), capture mode
  (ux0:data/opensk/capture.txt, also skips the title). osk-view follows engine/env for shading. Open: 3-state quest
  ref state, cell water height in cell table, grass chunk build off the main thread, distant terrain "curtains"
  (existing terrain LOD), Riverwood river not visible.
- **First engine HARDWARE run (12:40, build 63efb34):** GPU-bound, sampled GPU frame 35-44 ms, CPU 8.5-19 ms; 30 fps
  only on the walk route. GPU pools 95.9/96 MB in the flythrough. Raw bench/hardware/engine_20261208_run1/.
  Vita still has ux0:data/opensk/route.txt (routes rerun on each launch until deleted).
- H3 (branch t3/dialogue-voice-coverage): osk_audio_clip_duration (payload header, no decode) + osk_audio_voice_state
  (PENDING/PLAYING/DONE); dialogue lines last clip + 0.3 s from voice start (text estimate fallback); voice type via
  osk_actors_traits_npc (Whiterun guards had none). voices_generic.osk (published 12:42, 840.9 MB HOST, 25,418 lines,
  74,412 s, 0 failures) = every line the slice's 267 actors / 46 voice types can speak that voices.osk lacks, selected from
  DIAL/INFO/CNDP/QUST/SCEN + ACHR/NPCA (osk-audio --slice-voices, ~1 s selection + 124 s conversion; build_data.sh stage 8,
  OSK_SKIP_VOICES_GENERIC, budget 900 MB). HOST replay: 19 Riverwood/Whiterun NPCs, every line found + clip-timed.
  EMULATOR: Hod's greeting from voices_generic.osk queued and started by the mixer 0-30 ms after the talk. Vita3K ux0 has a
  voices_generic.osk symlink.
- H3 merged: osk_audio_clip_duration / osk_audio_voice_state, clip-timed dialogue lines, osk_actors_traits_npc (voice
  type for levelled actors), voices_generic.osk (25,418 lines, 841 MB, build_data stage 8, OSK_SKIP_VOICES_GENERIC,
  budget OSK_VOICES_GENERIC_BUDGET_MB). Not copied to the user's Vita yet (size decision pending). Open: quest
  GetIsVoiceType for levelled actors.
- G1 merged: player body (1st/3rd person, iron armour, FaceGen head), engine/combat (stats, regen, damage formulas from
  Skyrim.esm GMSTs + UESP, blade sweep vs bone capsules), engine/hud (compass, bars, enemy bar, objective, YOU DIED),
  NPC stagger/death/chase/attack via actor combat hooks, osk_gfx_rect, pak mount limit 24, player_anims.osk +
  player_skin.osk (scripts/build_player_data.sh). Controls: R attack (hold = power), L block, SQUARE draw, TRIANGLE
  jump, CIRCLE sprint. Open: quest marker positions (white helmet/head, combat save and NPC armour: fixed by T-A1-ACT).
- T-P2 (branch t3/riverwood-route-timeout): riverwood_walk timeout = **route geometry vs R1 static collision**, not
  hwsim. hwsim, stock Vita3K (E4, c1e416d), host **and the 12:40 HARDWARE run** give the identical player path, stuck at
  (21531, -45478) between a
  cabbage cart and the boardwalk edge; the "arrives in 16 s" baseline was built before R1 (88e0669). No hwsim model
  change needed. Fixes: route re-authored (14 s, arrives HOST/EMULATOR/PREDICTED, 421 frames, paths within 0.3 units),
  route.c lookahead/stuck detector/arrival gate/`interior CELL` (riverwood_interior runs: 661 frames), Vita demos no
  longer inject input into routes (Q2's dialogue_demo.txt in the shared Vita3K ux0 made routes sneak),
  osk_prof_last_cpu_ms, OskResStats.gpu_alloc_failures (+ route column; flythrough hits it on 80% of frames in Vita3K:
  GPU pools full), E4 columns ub_binds/sort_us/draw_us, osk-records refuses to drop existing tables (exit 3,
  --allow-drop), `osk-sim --probe` + bench/routes/plan_walk.py for authoring walk routes. bench_slice.sh hwsim deletes
  the stale data/opensk/log.txt (hwsim-run's --done-files matched the previous run's "route: all done"; hwsim owner:
  consider ignoring done-file content older than the launch). The hardware walk route's 5 ms game zone is the wedge
  (1.65 ms running -> 5.35 ms wedged; fixed route 0.52 ms EMULATOR). **Re-stage the Vita** (VPK + `cat
  bench/routes/*.route > route.txt`, 5 routes incl. interior) for the next HARDWARE run. Baselines updated only for
  walk + interior; others drift from merges (lead re-baseline).
- T-Q3 (branch t3/quest-dialogue-integration): quest <-> world integration. Scene lines show/voice only when the speaker
  is loaded and within 1500 units of the player (scenes still advance; Vita3K: 0 heard / 26 silent from far-away town
  scenes while standing in Riverwood). osk_quest_load resets the VM (osk_script_reset) and globals to record values; the
  app.c GLOB workaround is gone; running script threads are saved (STK2) and restored, so the real-data save round trip
  is byte-identical (the test_app_save KNOWN ISSUE is now an assertion). GameHour/GameDay/GameMonth/GameYear/
  GameDaysPassed follow the env clock, script writes move it. Objective text with <Alias=...> names, objective
  targets (live/moved/placed positions, location marker outside the player's space) and HUD compass quest markers;
  the ui journal uses the quest module's QUST/STRP (2.47 MB less resident). CLOC from the player's location (OSKX
  XLCN, else soundscape OSSC) and KILL from player combat kills. Three-state ref enable (scripts can Enable initially
  disabled persistent refs in world + actors), actors honour quest Disable/MoveTo (small hook in engine/actor, A1).
  GetIsVoiceType/GetIsRace/GetIsSex use the traits NPC_. MQ101 replay counts unchanged (the replay has no player
  movement or kills). Details: docs/quest/README.md (Q3).
- T-A1-ACT (branch t3/fix-actor-rendering-save):
  - **White NPCs / player head, root cause:** their textures were never packed. build_data.sh stage 4 overwrote the
    actor texture list with the default set's 49 of 920, so 759 NPC and FaceGen textures were missing and the renderer
    bound white.
  - **Fix:** new **actors_npc_tex.osk** (108 MB), built by scripts/build_actor_tex.sh (build_data.sh stage 4b).
    **Published atomically to the data folder on 2026-12-08; re-stage the Vita** (Vita3K symlink added).
  - **New actor API:** pick, get/list/position/is_dead, set_talking, armour, save/load. app.c talk, target, combat
    capsules and the dialogue speaker use it.
  - **Dialogue:** player input frozen; the speaker stops its package, faces the player and turns its head.
  - **Save:** ACTR v1 and CMBT v1 chunks.
  - **Combat gaps:** NPC armour from outfits; creatures without a death clip collapse.
  - **Actor runtime:** interior ground re-probe on static collision; furniture clips load on first use. Actor memory
    HOST: Riverwood 7,896 -> 5,629 KB, inn 7,453 -> 4,724 KB. Update cost HOST 18-19 us Riverwood, 12 us inn.
  - **Wedged player** (HARDWARE 1.65 -> 5.35 ms game zone): the cause was the player.c blocked ground move recomputed
    every substep. A blocked-move cache plus `osk_collision_revision` takes the wedged game zone from 0.065 to
    0.007 ms on HOST, with a frame-identical path.
  - **EMULATOR** (Vita3K, muted shared config, captures/vita3k_a1_*.png in the data folder):
    - The player's iron helmet and head are textured, and seated Hilde (00035534) is textured.
    - Riverwood noon: active 15-16, visible 1-9, animated 1-4, 49-50 meshes ready, 0 pending, 0 failed.
    - Autoplay killed 4 NPCs.
  - Details: docs/actors/README.md (A1 section).
- A1 merged: root cause of white actors = build_data stage 4 overwrote the actor texture list (759 of 920 NPC textures
  never packed) -> scripts/build_actor_tex.sh + actors_npc_tex.osk (108 MB, copied to the Vita 13:40); osk_actors_pick/
  get/list/position/is_dead; dialogue freezes the player and turns the speaker; ACTR + CMBT save chunks; NPC armour
  from outfits; lazy furniture clips (-1.9..2.4 MB); player stuck-against-prop cost fixed (osk_collision_revision).
- V2 done (Vita3K-hwsim 648518a0): held-out error 10.7%; engine GPU still predicted 0.53-0.63x hardware (lower bound).
  hwsim launches always muted (run_fork.sh). Calibration VPK 0.3.0 staged on the Vita (ux0:/VitaHWCalibration_030.vpk,
  reuses ux0:data/hwcal/stream.bin).
- User rule 13:2x: emulator audio always muted (shared Vita3K config audio-volume 0, vita3k_run.sh private muted
  config, AGENT_CONFIG.md rule).
- T-E5 (branch t3/gpu-attribution-matrix): GPU attribution matrix mode. `ux0:data/opensk/gpu_matrix.txt` runs after
  route.txt: 4 fixed poses × 25 gfx debug variants (OSK_GFX_DBG_*, zero cost when off) × 2 passes, clean GPU timing,
  partial-render depth probe. Outputs gpu_matrix.csv + gpu_matrix_meta.json; `scripts/gpu_matrix_report.py` turns them
  into the attribution table.
  - `osk_gfx_audit`: 1 scene/frame, no depth load/store, 0 streamed textures without mips; textures and meshes spill
    to main memory only when CDRAM is full.
  - CDRAM pool 80 MB (fallback 72/64; `gfx_cdram_mb`); main_vita derives residency budgets from the pools (31/52/5 MB).
    Flythrough gpu_alloc_failures 705 → 0 (EMULATOR).
  - Residency fix in engine/asset/resource.c: cached meshes pinned textures, so after the routes 106-160 requests were
    stuck at every pose.
  - Vita3K end to end: routes + 200 matrix rows in one launch.
  - **Stage the Vita:** new VPK, `cat bench/routes/*.route > route.txt`, empty gpu_matrix.txt, ~15 min. Bring back
    gpu_matrix.csv/json, log.txt and bench_*; see docs/perf/E5_GPU_MATRIX.md.

- E5 merged: GPU attribution matrix (ux0:data/opensk/gpu_matrix.txt, 25 variants, gpu_matrix.csv +
  scripts/gpu_matrix_report.py), CDRAM pool 80 MB (fallback 72/64), residency budgets from pool sizes
  (osk_gfx_suggest_budgets: mesh 31 / tex 52 / terrain 5 MB; Vita3K flythrough alloc failures 705 -> 0), resource.c fix
  (cached meshes pinned textures -> stuck requests), mip audit clean. scripts/stage_vita_hw.sh stages a hardware run
  (`--matrix --paks`). Next HARDWARE run: routes (5) + matrix, ~15 min.
- User report 14:0x: streaming pop-in looks broken (objects appear white, then textured; scene fills slowly). Cause:
  refs draw once the mesh is resident, missing textures use the white fallback; FIFO-ish request order. T-S1 launched
  (draw-readiness gate / low-mip fallback, fade-in, importance-ordered requests + prefetch, throughput, counters).
- **HARDWARE run 2 (14:04-14:11, build fe290ed):** GPU matrix says vertex/geometry-bound (fragment shading 8-9.5 ms;
  statics 35-73%, vertex floor 13.5-46 ms; bridge pose 912k tris overflows the 16 MB parameter buffer). Routes 0 GPU alloc
  failures. Raw bench/hardware/engine_20261208_run2/. T-E6 steered. Vita: route.txt + gpu_matrix.txt removed.
- T-I1 (branch t3/core-item-gameplay):
  - **New module engine/inventory:** item db over the existing record paks (no new tables, no build_data/osk-records
    run). Player inventory with counts, weight and gold; starts with G1's iron set plus sword and shield. Equip drives
    the combat stats and the player_body meshes.
  - **World items:** CROSS picks up loose items. Taken refs stay hidden across cell reloads and saves.
  - **Loot:** containers resolve CONT + LVLI with a deterministic per-ref seed. Dead actors can be looted. Ownership is
    only a steal marker, and XOWN is not in the data yet.
  - **UI:** inventory screen (pause menu INVENTORY, which shifts JOURNAL/MAP/SETTINGS/QUIT down one; or SELECT hold)
    and a container transfer screen. Potions and food are usable.
  - **Save:** INVT, WITM and LOOT chunks. Quest AddItem/RemoveItem/GetItemCount use the real inventory, and pickups
    fire the AIPL story event.
  - **HOST:** pick ~1 us, activation 3-6 us, Alvor's chest 31 stacks in 52-59 us warm (up to ~1 ms cold), UI build
    max 6 us, ~202 KB static.
  - **EMULATOR:** cabbage pickup (taken item disappears), barrel transfer screen, Wolf Pelt from a dead wolf,
    inventory screen. Captures via autoloot.txt.
  - **Open:** a HARDWARE check of the first-open sync row reads.
  - Details: docs/inventory/README.md.
- T-S1 streaming readiness (branch t3/streaming-texture-readiness):
  - **Causes of the white pop-in:**
    - Refs drew as soon as their mesh was resident, and textures still streaming bound the white fallback.
    - Request order ignored whether a ref was still in view (no decay).
    - Every texture paid one ~3.3 ms card seek before any pixels.
  - **Fix:**
    - A draw gate in resource.c: a mesh is drawable only once its textures are resident or failed.
    - A 1.7 MB mip-tail sidecar `textures_tail.osk` (OSTT; 6269 tails of 16x16 or smaller, built by
      `osk-textail`, read once at init): every texture is usable at once, with no read.
    - Progressive upgrades read only the levels the projected size needs, in one contiguous read.
    - Under budget pressure, textures are downgraded back to their tail.
    - Issue order decays with frames since the last touch.
    - Small refs get an 8-frame vertex scale-in.
  - **HOST, riverwood_approach with the card storage model (OSK_STREAM_SIM=card):**

    | Metric | Before | After |
    |---|---|---|
    | Placeholder draws | 10,989 | 0 |
    | Longest incomplete streak | 13.7 s | 10.8 s |
    | Appear latency, refs >= 8 px | 129 frames | 75 frames |
    | Reads | 1,709 | 1,256 |

  - **EMULATOR:** 0 placeholder draws; window shots are clean. Excluding LOD atlases from the sidecar fixed the
    white horizon quads.
  - **Data:** the new additive pak textures_tail.osk, published to OpenSK-Vita-data. Re-run `osk-textail` after
    any texture pak rebuild; adding it as a build_data.sh stage is still open.
  - **Next:** pak locality by cell plus an IO elevator for coalescing (~28% IO estimated); HARDWARE
    time-to-complete check.
- T-M1 (branch t3/data-driven-magic-system):
  - **Records v1.5:** nine magic tables (SPEL/MGEF/ENCH/SHOU/WOOP/PROJ/LIGH/ARTO/EXPL) in records.osk, described in
    shared/include/osk/records_magic.h. records.osk in OpenSK-Vita-data was rebuilt with osk-records only, not
    build_data.
  - **New module engine/magic:**
    - cost and resist come from GMSTs;
    - casting: fire and forget and concentration;
    - delivery: self, missile, stream, beam and cone;
    - also burn, Light and the shout (words, cooldown).
    - glow-disc fx stay under a 40-draw / 30000 px² cap, and fire spells add up to 3 of the 4 frame point lights.
  - **App glue (engine/app/app_magic.c):**
    - R / L casts the spell in that hand; a SQUARE hold shouts;
    - SELECT + SQUARE opens the magic menu (SELECT hold alone stays I1's inventory);
    - NPC hits give hostility, stagger, knockback and death through combat;
    - the MAGC save chunk is round-trip tested in test_magic.
  - **HOST:** magic zone 0.3–0.8 µs per active frame, worst frame 114 µs, at most 25 draws / 200 tris.
  - **EMULATOR:** captures of Flames on a wolf, the Firebolt kill, Healing (+15 health, from the log) and the Unrelenting
    Force stagger + knockback. Magic adds 6–12 frame draws. Sounds were checked in the logs (muted).
  - **Open:** a HARDWARE pass; perks, dual casting, NPC casters and spell tomes.
  - Details: docs/magic/README.md.
- T-P3 hardware hitch attribution + interior GPU (branch t3/hardware-hitch-interior-profiler):
  - **HARDWARE run 2, analysed offline:**
    - The p99 of 100-117 ms is the `gfx_gpu_timing` sample frames (every 30th frame is serialised). Without them,
      p99 is 64.7-66.8 ms and the bridge has 0 hitches.
    - gfx_submit spikes are GPU backpressure above ~600k tris (corr with draw_us = 1.00; no stream or residency
      link). Reported to E6.
    - Log flushes block 12-16 ms (synchronous 16 KB write every 300 frames).
    - Unattributed 8-55 ms CPU spikes are synchronous card reads on the game thread: NPC_/RACE rows, item rows and
      STRP names, furniture clips (40-98 KB × 3), Papyrus class loads.
  - **Fixes:**
    - async log writer (`log_sync` = A/B);
    - record tables resident (~2.4 MB);
    - async furniture clips;
    - `osk_items_kind` ALCH reads the row only;
    - clean route GPU samples (`gfx_gpu_timing_raw` = A/B);
    - CSV write buffer.
  - **Results:** HOST game-thread sync file calls per route went from 0-100 to 0 on all 6 routes. EMULATOR shows
    `log_block_ms` 0.
  - **Instrumentation:** ~20 new route CSV columns plus a summary `hitch_attribution` block (GPU-sample flag, gfx
    waits, sceGxm draw-loop stalls, program creation, sync IO, log blocking, the missing app zones, untracked
    time).
  - **Interior:**
    - ROOMS 0/0 is correct: the inn has no room or portal markers (now logged).
    - The 30.6 ms GPU is most likely a display wait of the run-1/2 sample method. Samples taken after a drain read
      14.0 and 22.8 ms.
    - New matrix pose `riverwood_inn` (travels in and out) and variants `no_point_lights`,
      `no_point_lights_unlit`, `flat_no_blend`. EMULATOR-verified.
  - **Next HARDWARE run:** `scripts/stage_vita_hw.sh /Volumes/<vita> --matrix --paks` (all routes plus the default
    matrix, now 5 poses × 28 variants, ~20 min). Details: BENCHMARK_RESULTS.md T-P3.
  - **Open:** Papyrus `load_class` sync reads (Q3); stream pump spikes (S1); GPU backpressure > 600k tris (E6).
- T-E6 (branch t3/mesh-cache-optimization, vertex cost):
  - **meshes.osk republished** (only pak changed; old one kept as meshes.osk.pre-e6, an APFS clone). Exact weld, no
    overdraw pass, and v1.5 per-mesh LODs on 3,077 of 7,902 meshes. Size 343 → 357 MB.
  - **Runtime:** LOD by projected error (1 px, hysteresis); point-light programs per draw (only lit draws); terrain
    band index order.
  - **HOST triangles:** −14% bridge pose, −10 to −26% on other poses and routes. Visual diff at 1 px: PSNR 44-55 dB
    (osk-view); Vita3K shows no artifacts.
  - **PREDICTED bridge (HARDWARE scene):** about −11 ms of the 46 ms vertex floor. Breakdown in BENCHMARK_RESULTS.
  - **Next hardware run:** the matrix includes `pl_framewide`, `terrain_rowmajor` and `mesh_lod_off`. Also try
    `gfx_param_buffer_mb` 32 vs 16.
  - **Finding for the world owner:** a coarser .bto switch (lod_switch_cells.txt "6 12 32" / "5 8 32") draws floating
    LOD geometry. Fixed by T-LOD1; default is now {5,8,32} after the HARDWARE A/B (BENCHMARK_RESULTS).
- T-L1 (branch t3/fix-distant-lod-selection, distant LOD selection):
  - **Root cause of the floating LOD:** terrain LOD blocks (.btr, block-local vertices) were drawn with no world
    matrix, so every one landed at the world origin. osk-view adds the offset, which is why it never reproduced it.
    Fixed: LodActive.world.
  - **Also fixed:**
    - Terrain LOD blocks outside the converted grid were treated as covered, i.e. hidden (holes in all L4/L8
      distant ground).
    - New world/lod_select.h rule: blocks above L4 never overlap loaded cells, and no split into missing terrain.
    - LOD frustum boxes include the mesh AABB (mountains were culled).
  - **Tests:** test_world_lod_select (invariants), world_stream LOD matrix check.
  - **HOST:** the default gains +5 to +10% triangles (previously missing geometry). "5 8 32" is now artifact-free in
    Vita3K and gives −4.7 to −5.4% on the Riverwood routes vs the old default.
    - **Proposed new default {5,8,32}, not applied** (motion popping unverified; needs a hardware A/B).
  - **New knob:** `lod_radius_cells` (4th override value, default 0) draws LOD beyond the grid. Cost is in
    BENCHMARK_RESULTS T-L1.
  - **Open:** the animated vertical streaks in the horizon sky band are not LOD.
- T-P4 (branch t3/6e4fe98a): no game-thread file reads after init, and the stream pump spikes.
  - **Sync IO:** game-thread sync file calls over the whole run went from 36-37 (HOST walk, flythrough, interior;
    P3's CSV-only counter saw 0-1) to **0 on all 6 routes**. Holds on HOST (default and card model) and on EMULATOR
    (Vita3K, all routes in one process).
  - **Papyrus:** classes stream once quest init is done. The VM queues engine calls per object until their classes
    are resident, and stacks wait in WAIT_CLASS. Save flushes the queue, so STK2 is unchanged.
  - **Other readers now async or resident:**
    - grass (async, parked in interiors, grass IO tier);
    - water table and interior nav cell (streamed);
    - worldspace indexes (resident, door-destination worlds prefetched);
    - soundscape (preloaded);
    - magic NPC_ spell lists (streamed).
  - **Stream spikes: root cause OPEN.**
    - 51 GXM programs are prewarmed at gfx init (1.7 ms). EMULATOR shows `programs_created` 0 on every route.
    - HARDWARE run 3 shows program creation is ≤ ~1 ms each, so it does not explain 8-18 ms spikes.
    - Remaining candidates: heavy `on_cell_read` callbacks, or queue-lock waits.
  - **Guards:** ctest `sync_io_real` (~40 s) and the `test_app_world` door-trip check.
  - **Next HARDWARE run:** read the `stream: slow …` log lines (callback address, symbolise against the ELF) and the
    CSV `stream_max_cb_us` / `stream_lock_us` columns. These name the culprit.
  - Details: BENCHMARK_RESULTS.md T-P4.
- T-R2 (branch t3/pak-stream-coalescing): streaming IO on the memory card. Access-order paks plus read coalescing.
  - **Measured read pattern (HOST trace, approach, whole run):**
    - 1,826 reads, 88 MB, almost none sequential;
    - seek p50 5.4 MB; requests p50 21 KiB, 459 under 4 KiB.
  - **Re-layout:**
    - `osk-pakorder` puts payloads in world first-use order: Hilbert cells, then cell → OSKX → terrain → meshes by
      ref radius → collision + textures.
    - The format is unchanged and every payload is verified identical.
    - Paks are **republished** in ~/OpenSK-Vita-data (old ones are `*.pre-r2`): world_tamriel, world_whiterun,
      interiors, meshes, textures, collision, and textures_tail (rebuilt on the new offsets).
    - `scripts/relayout_paks.sh`; build_data.sh stage 10 (`OSK_SKIP_RELAYOUT=1`).
  - **Coalescing (stream.c, on by default):**
    - The highest-priority request leads, and neighbours in the same pak join if the gap is ≤ 64 KiB, the span ≤
      512 KiB, and the hwcal cost rule says merging is cheaper.
    - Uses a bounce buffer plus copies. Callbacks run in priority order, and cancellation works.
    - A/B file `stream_coalesce.txt` ("0" = off).
  - **HOST storage model fixed:**
    - macOS sleep overshoot made every card-model read ~1.8 ms slow. It now uses a deadline clock.
    - T-S1/T-P4 card-model numbers are not comparable with the new ones.
    - New `cardseq` model fits both hwcal series.
  - **HOST (3 runs card, 2 runs cardseq; route window):**
    - reads −27% to −38%; IO busy −10% to −45%; late requests down on every streaming route;
    - cell settle avg −21% (approach, card), −7% to −13% elsewhere; settle p50 at approach 1484 → 612 ms (card);
    - whole-run modelled IO −8% to −13% (PREDICTED; the T-S1 estimate of −28% is not reached, see
      BENCHMARK_RESULTS T-R2);
    - 0 placeholder draws, failures or alloc failures; `in_flight` kept at 16 (32/64 tested: late requests ×3-10).
  - **EMULATOR:** approach + walk correct; approach served 1325 requests in 996 reads; window shots clean.
  - **HARDWARE A/B (lead, after merging; the build must be a clean commit):**
    1. Upload the re-laid-out paks (`--paks` compares sizes only, so force them) and run with coalescing off:
       `scripts/vita_auto.sh --no-matrix --pak world_tamriel.osk --pak world_whiterun.osk --pak interiors.osk
       --pak meshes.osk --pak textures.osk --pak collision.osk --pak textures_tail.osk
       --file stream_coalesce.txt="0" --tag r2_coal_off`
    2. Same paks, coalescing on (default): `scripts/vita_auto.sh --no-matrix --no-build --tag r2_coal_on`
    3. Compare in each route's summary.json: `stream_io` (reads, coalesced_reads, io_busy_ms), `cell_settle`,
       `stream.late_requests`, `appear.big_ge8px`, `readiness.incomplete_ms_max`. The log must say
       `stream: coalescing on (gap 64 KiB, max 512 KiB)` in run 2. The old-layout reference is HARDWARE run 5
       (a4bf0af, *.pre-r2 paks).
       - For a clean layout A/B, re-upload the `*.pre-r2` paks under their normal names (~970 MB over WiFi).
    4. Optional: also look at the stream zone and `stream_max_cb_us` for the IO thread's bounce copies.
  - **Next levers:** texture upgrade reads (they read each payload's tail end, so neighbours never merge;
    a tail-first mip order would need a format change); actor paks re-layout; an offset elevator among equal
    priorities.
- T-P5 (branch t3/stream-appear-latency): pop-in latency, the time from visible to drawable.
  - **Instrumentation:**
    - Per-slot request timeline (`osk_res_timeline`). Every appear event is split into `res_queue`, `io_queue`,
      `io_read`, `pump`, `gate` and `draw`.
    - New summary blocks `appear_route` (route window) and `appear_phases`. HOST per-event CSV: `OSK_APPEAR_TRACE`.
  - **The old HARDWARE `appear` is cumulative since boot.** All routes run in one process, so approach's 45 frames
    include the boot load and the teleport burst. In motion (flythrough delta) big refs already took ~2.9 frames.
  - **HOST reproduces HARDWARE** in a one-process playlist in the HARDWARE order: same event counts. HOST runs
    ~25-35% slower because the `card` model's per-read cost is above the real card's.
  - **Cause:** request order inside saturated load bursts.
    - 92% of big-ref latency is `res_queue`.
    - The card is 100% busy, but only 16% of its time served meshes of refs on screen. Texture mip upgrades took
      46%, and off-screen prefetch took 17%.
  - **Fixes:**
    - Visible-first issue and stream order (`visible_boost` 64).
    - Texture upgrades capped at 4 in flight.
    - The scale-in runs only for refs that would pop.
  - **HOST card, 6 routes, 2 runs each:**
    - appear avg −37% to −62%; big max 75-208 → 29-76 frames;
    - approach big-ref window 2846 → 115 ms;
    - longest incomplete approach 7.0 → 3.8 s, walk 9.2 → 0.15 s, flythrough 8.8 → 0.5 s;
    - cost: `low_mip_avg` +0-25%;
    - CPU, alloc failures (0), placeholder draws (0) and texture peak unchanged.
  - **EMULATOR:** clean, 0 placeholder draws.
  - **HARDWARE A/B (lead, after merge):**
    1. `scripts/vita_auto.sh --no-matrix --file res_p5.txt="1 0" --file fade_unseen.txt="1" --tag p5_off`
    2. `scripts/vita_auto.sh --no-matrix --no-build --tag p5_on`
    3. Compare `appear_route`, `appear_phases`, `readiness.low_mip_avg` and `cpu`.
  - **Next:** other subsystems (collision, scripts, actors) own the first ~1.4 s after a cold start or teleport. The
    remaining motion pop-in is the detail-ring boundary (renderer fade).
  - Details: BENCHMARK_RESULTS.md T-P5.
- **T-O1 occlusion culling (branch t3/exterior-occlusion-culling): REJECTED as a default, opt-in.**
  - Details: BENCHMARK_RESULTS "T-O1: occlusion culling…" and INTERFACES OSKO v1.
  - HOST oracle: even perfect depth hides only 7–29% of static tris with an AABB test. The conservative offline box
    occluders cull ≤ 0.6% (0 false culls).
  - EMULATOR matches HOST (bridge −2 draws / −617 tris).
  - PREDICTED Vita CPU 1.3–2.3 ms/frame, over the 1.5 ms budget.
  - Cause: Skyrim house shells have alpha-tested roofs and windows, so no large solid interiors survive.
  - Next (if revisited): planar opaque wall polygons + terrain as occluders. The HOST upper bound at the bridge is
    11.7–15.7% exact (`OSK_OCC_PLANAR_MIN`).
  - Reproduce:
    - Table:
      `build/host/tools/oskc/osk-occluders --world ~/OpenSK-Vita-data/world_tamriel.osk --meshes
      ~/OpenSK-Vita-data/meshes.osk --data "$HOME/Library/Application Support/Steam/steamapps/common/Skyrim/Data"
      --cells 1,-14,8,-5 --out <dir>/occluders.osk` (125 s, 14 threads).
    - HOST: `OSK_OCC_ORACLE=50 OSK_OCC_VERBOSE=1 build/host/engine/app/osk-sim --data <dir with paks + occluders.osk>/
      --pose 21600 -45600 -3 20 0 12 0x81A --frames 300`.
    - Optional HARDWARE confirmation: copy the table to `~/OpenSK-Vita-data/occluders.osk` (a new file), then run
      `scripts/vita_auto.sh --pak occluders.osk --file occlusion.txt=1 --tag o1_occ`. Compare matrix `baseline` vs
      `occlusion_off`, and the route `occ_us` / `world_ms` columns.

- **T-W3 + T-LOD2 (lead, 2026-12-08): the 41 ms bridge was history-dependent.** Matrix-only (cold) runs drew the bridge
  at 28.6 ms, full runs (after the routes) at 41–43 ms: hysteresis cells (7×7 kept, 5×5 wanted) drew all their refs
  and hid their L4 object LOD. Now they stay resident but are not drawn (`draw_keep_ring` 0). HARDWARE full run:
  bridge 28.61 ms, vista route 43.05 → 34.20 ms avg. Mesh LOD default 2.0 px (−1.0 ms bridge/overlook, PSNR ≥ 42.8 dB).
  - The matrix scene used to depend on whether routes ran first; it no longer does. Compare new runs only with runs
    from 1041b0b on.
  - Remaining checks: LOD/ring transitions in motion on the Vita screen (pop at 2–3 cells when a cell leaves or
    re-enters the wanted squares; re-entry scales in).
- **T-V3 static vertex programs (branch t3/optimize-static-vertex-cost): APPLIED as default; HARDWARE A/B pending.**
  - Details: BENCHMARK_RESULTS "T-V3: cheaper static vertex programs", INTERFACES "Per-draw vertex block", SHADER_STATS.
  - The 7 static programs read a CPU-built per-draw block `uDraw` (clip rows with dequantisation folded in, lighting
    in object space).
    - Instr: lit 37→30, lod 37→29, foliage 67→55, litnm 50→34, litnm_spec 62→48, terrain 39→30, lodmsn 38→31.
  - PREDICTED GPU at the bridge ≈ −1.96 ms (HOST scene −1.36 ms × 1.436); overlook −1.34, meadow −0.87, vista −1.05.
  - PREDICTED CPU cost ≈ +0.3–0.5 ms per frame (~1031 draws).
  - HOST osk-view new vs legacy: PSNR ≥ 63.9 dB, 0 px > 8.
  - EMULATOR bridge (dynamic parts masked): 51.6 dB, 0.04% > 8.
  - A/B switch:
    - Vita file `ux0:data/opensk/gfx_vs_legacy` (any content) runs the whole session on the pre-T-V3 `*_legacy_v`
      programs.
    - gpu_matrix variant `vs_legacy`.
  - HARDWARE commands (lead, after merge):
    1. Matrix subset (fastest):
       `scripts/vita_auto.sh --no-routes --file gpu_matrix.txt="variants vs_legacy flat_half_res baseline_end" --tag tv3_matrix`
       - In `gpu_matrix_report.md`, read the `vs_legacy` saved row (legacy − T-V3 GPU ms per pose).
       - In the log, read `T-V3 per-draw block: X us per draw` (A9 CPU cost per draw).
    2. Whole-run A/B, CPU + GPU on the routes:
       `scripts/vita_auto.sh --no-matrix --file gfx_vs_legacy=1 --tag tv3_legacy`, then
       `scripts/vita_auto.sh --no-matrix --no-build --tag tv3_new`.
       - Compare `gpu_us`, `cpu` and `draw_us` / submit columns.
    3. Or the full default run (routes + full matrix, includes `vs_legacy`): `scripts/vita_auto.sh --tag tv3`.
  - If HARDWARE confirms, delete the `*_legacy_v` twins, the flag and the variant later. They are A/B-only.
  - Next levers:
    - foliage_v is still 55 instr; a per-material no-soft-light variant would be 46 (45k of the 80k bridge foliage
      transforms do not use soft light).
    - litnm_spec_v is 48.
    - lit / terrain / lodmsn are at the model knee, so further cuts there save ~nothing.
- **T-D1-DRAWS (branch t3/add-task-graph-row): per-draw GPU cost is NOT the approach lever; LOD-block mesh levels as an
  opt-in overlay pak. HARDWARE A/B pending.**
  - Details: BENCHMARK_RESULTS "T-D1-DRAWS", INTERFACES "LOD-block mesh levels + per-draw cost variants",
    docs/perf/E5_GPU_MATRIX.md (variants `draw_dup`, `draw_split`, `draw_cpu_pad`, `lodblk_lod_off`).
  - PREDICTED per-draw GPU cost 0.61 µs (hwcal tiny_uniform_per_draw slope) ≈ 1.3 ms ≈ 4% at the approach peak's
    ~2,100 draws.
  - LOD-block levels: the 99 .btr/.bto LOD-block draws carried 34% of the peak's tris at full detail.
    - `osk-mesh --lod-blocks` gives them 80% / 60% mesh LOD levels, in the overlay `meshes_lodblk.osk`.
    - HOST/EMULATOR: −34…−36k tris at the approach peak (−5.6%), −24k on the approach and bridge routes; same draws.
    - PREDICTED −0.8 ms GPU at the peak, −0.6 at the bridge.
    - Images: identical at approach/bridge; ≥ 59 dB elsewhere.
    - +2.5–3 MB resident meshes.
  - Build the overlay (never into ~/OpenSK-Vita-data):
    - `scripts/build_lodblk.sh` writes `~/OpenSK-Vita-data-td1/meshes_lodblk.osk` (92.7 MB).
    - It needs the Skyrim Data dir (read-only) and the meshes_needed lists in `$OSK_DATA_IN`; see the script header.
    - Rebuild it whenever meshes.osk is regenerated: the overlay replaces those 668 meshes, so it must match.
  - USB copy (92.7 MB is too big for Vita WiFi): VitaShell USB mode, then
    `OSK_DATA=~/OpenSK-Vita-data-td1 scripts/stage_vita_hw.sh /Volumes/<vita> --no-routes --pak meshes_lodblk.osk`.
  - Check the log for `app: mounted ux0:data/opensk/meshes_lodblk.osk (LOD block levels)`.
  - HARDWARE commands (lead, after merge):
    1. Per-draw cost + LOD-block levels in the matrix (approach peak + bridge):
       ```
       scripts/vita_auto.sh --no-routes --tag td1_matrix --file gpu_matrix.txt="$(printf 'variants baseline draw_dup draw_split draw_cpu_pad lodblk_lod_off flat_half_res baseline_end\npose approach_peak 14931 -48534 895 62 -5 12\npose riverwood_bridge 21600 -45600 -3 20 0 12')"
       ```
       - The per-draw cost works without the overlay; `lodblk_lod_off` reads 0 then.
       - In `gpu_matrix_report.md`, read the `T-D1 fixed per-draw cost` (draw_dup), `T-D1 per-draw cost incl.
         per-tile state` (draw_split), control (draw_cpu_pad) and `T-D1 LOD-block levels` lines.
       - In the log, read the `T-D1 extra draws … | split verts … shared …` lines.
       - Material if draw_split × draws > 10% of baseline GPU.
    2. Route A/B, LOD-block levels (needs the overlay on the Vita):
       `scripts/vita_auto.sh --no-matrix --file gfx_lodblk_off=1 --tag td1_lodblk_off`, then
       `scripts/vita_auto.sh --no-matrix --no-build --tag td1_lodblk_on`.
       - Compare riverwood_approach `gpu_us`, `gxm_stall_ms` and hitches at t = 6–11 s, and the `triangles`,
         `mesh_lod_tris_saved` and `mesh_resident_kb` columns.
  - If HARDWARE does not confirm it, delete `ux0:data/opensk/meshes_lodblk.osk` from the Vita: every later run mounts
    it while it is there.
  - Next lever at the approach peak is fragment cost (alpha-test `discard`: HARDWARE `no_discard` −5…−6 ms), not draw
    count.
- **T-SPIKE (branch t3/reduce-frame-hitches): frame-cost governor + sliced grass builds. HOST + EMULATOR done,
  HARDWARE A/B pending.**
  - Details: BENCHMARK_RESULTS "T-SPIKE", INTERFACES "Frame-cost governor, sliced grass builds, GXM ring knobs".
  - Attribution (HARDWARE c79ae2a): every unsampled hitch left is a GPU over-budget frame (approach gxm_stall at
    2,000–2,400 draws; flythrough / walk 50 ms vsync frames at 1,500–1,900 draws). cpu_sim / sync_io / log_write /
    program = 0 on every route.
  - Defaults now: governor ON (budget 34 ms model cost, culls/shrinks static objects 1–6 px radius, LOD ×2 max), grass
    slice 1500 µs. PREDICTED: expected late frames −52% approach, −59% flythrough, −67% walk.
  - Battery/session drift (2026-12-09 entry): compare only runs from one session, and run the control again at the end.
  - HARDWARE commands (lead, in this order, one session, Vita on the charger):
    1. Governor off (control), then on (default), then the aggressive variant, then off again:
       ```
       scripts/vita_auto.sh --no-matrix --file gfx_governor.txt=0 --tag spike_gov_off
       scripts/vita_auto.sh --no-matrix --no-build --tag spike_gov_on
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_governor.txt="34 8 3" --tag spike_gov_agg
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_governor.txt=0 --tag spike_gov_off2
       ```
       - Log: `T-SPIKE frame-cost governor on (budget 34.0 ms, radius 1.00..6.00 px, LOD x2.00 max)` (or `off`,
         `gfx_governor.txt`).
       - Compare per route: unsampled hitches and `hitch_attribution` (gxm_stall, gpu_wait), frames > 40 ms, unsampled
         p99, `gfx_wait_ms`, `gxm_stall_ms`, `draw_calls`. Also the summary `governor` block: frames_culling,
         culled_draws_avg, kept_ms vs pred_ms.
       - Expected (PREDICTED): approach late frames ~116 → ~55, flythrough ~95 → ~40, walk ~27 → ~9; bridge / vista /
         interior unchanged (0 culled).
       - Look at the approach on screen: small objects shrink/vanish only while the frame is over budget; report any
         visible popping.
    2. Grass slicing (spike_gov_on above is the sliced run):
       ```
       scripts/vita_auto.sh --no-matrix --no-build --file grass_slice.txt=0 --tag spike_grass_whole
       ```
       - Compare flythrough `grass_ms` max / p99 and `cpu_ms` max with spike_gov_on.
       - Log lines `grass: build N us in K frame(s) (step max S us, begin max B us, slice 1500 us)`. PREDICTED step max
         ≤ 3 ms sliced vs ~10 ms whole.
    3. GXM rings / parameter buffer at the approach (governor off, so the stall frames happen):
       ```
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_governor.txt=0 --file gfx_vdm_ring_kb=1024 --file gfx_vertex_ring_kb=8192 --file gfx_fragment_ring_kb=2048 --tag spike_rings_big
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_governor.txt=0 --file gfx_param_buffer_mb=32 --tag spike_pb32
       ```
       - Log `diag: rings VDM 1024 KB, vertex 8192 KB, fragment 2048 KB`.
       - Compare approach `gxm_stall_ms` / stall hitches with spike_gov_off. If the stalls do not move, they are GPU
         throughput (the governor is the fix); if they drop, make the bigger rings the default (memory: +5.9 MB main).
    4. Matrix pose check (optional; the governor is suspended during the matrix except in this variant):
       ```
       scripts/vita_auto.sh --no-routes --tag spike_matrix --file gpu_matrix.txt="$(printf 'variants baseline governor baseline_end\npose approach_peak 14931 -48534 895 62 -5 12\npose riverwood_bridge 21600 -45600 -3 20 0 12')"
       ```
       - PREDICTED approach_peak: −400 draws, scene −5 ms (HOST pose: 2,002 → 1,594 draws, model 44.9 → 39.0 ms);
         bridge unchanged.
  - If HARDWARE rejects the governor: ship with `osk_gov_defaults` budget 0 (or leave it as an opt-in file). The route
    columns and policy header stay as tooling.

- **T-WORLD (branch t3/scale-tamriel-world-data): the whole Skyrim open world, interiors and other worldspaces as a
  separate data set. HOST + EMULATOR verified; HARDWARE pending (needs a ~3.2 GB USB copy).**
  - Details: BENCHMARK_RESULTS "T-WORLD", INTERFACES "Whole-game world data", bench/routes_full/README.md.
  - Data (personal use, never committed; ~/OpenSK-Vita-data stays the slice and is never written):
    - `scripts/build_data_full.sh` writes `~/OpenSK-Vita-data-full` (≈ 25 s with warm converter caches).
      - It needs the Skyrim LE Data dir (read-only), plus ~/OpenSK-Vita-data for the region-independent paks, which
        it APFS-clones (records, scripts, actors*, anims, sounds, music, voices*, env, soundscape, player_*).
      - Stages can be skipped: `OSK_SKIP_MESHES/COLLISION/NAVMESH/CLONE/RELAYOUT=1`.
    - The T-R2 re-layout (stage 8, `relayout_paks.sh --publish`) has not been run on the full set yet. Run
      `OSK_SKIP_MESHES=1 OSK_SKIP_COLLISION=1 OSK_SKIP_NAVMESH=1 OSK_SKIP_CLONE=1 scripts/build_data_full.sh` once
      before a HARDWARE streaming comparison.
  - HOST checks:
    - `scripts/world_full_sweep.sh --jobs 4`: 21 locations, Vita budgets, card model.
    - `OSK_ROUTES_DIR=bench/routes_full OSK_BUDGETS="31 52 5" OSK_STREAM_SIM=card scripts/bench_slice.sh host --data ~/OpenSK-Vita-data-full/`.
  - USB staging: VitaShell → START → USB mode, then
    `scripts/stage_vita_hw.sh /Volumes/<vita> --full --paks --matrix`.
    - It copies the paks into `ux0:data/opensk_full/` (3.22 GB; add `--voices` for voices_generic.osk, +841 MB).
    - It writes `ux0:data/opensk/data_root.txt` and the bench/routes_full routes. The slice in ux0:data/opensk is
      untouched.
    - Check the free space on ux0 first.
    - Expect `world: opened ... (11186 cells, ...)` in log.txt. If it says 168 cells, the slice paks were mounted
      (no data_root.txt).
  - HARDWARE commands (after the USB copy; vita_auto removes data_root.txt before every run, so pass it each time):
    1. Whole-map routes (eastmarch_gallop, solitude_approach, riften_city_flyover):
       `OSK_ROUTES_DIR=bench/routes_full scripts/vita_auto.sh --no-matrix --tag tworld_routes --file data_root.txt=ux0:data/opensk_full/`
    2. Matrix at new regions:
       ```
       scripts/vita_auto.sh --no-routes --tag tworld_matrix --file data_root.txt=ux0:data/opensk_full/ --file gpu_matrix.txt="$(printf 'variants baseline flat_half_res lod_off treelod_off discard_off baseline_end\npose throat_vista 56368 -48511 36779 0 -10 12\npose solitude_ext -78244 91173 -13457 45 -3 12\npose windhelm_city 135026 35597 -12220 90 -3 12 world=1691D\npose helgen 18350 -79481 9454 0 -5 12\npose markarth_city -174024 5256 -3072 240 -3 12 world=16D71\npose riverwood_bridge 21600 -45600 -3 20 0 12')"
       ```
    3. Shared-budget A/B (repeat 1 with `--file res_shared_budget.txt=0 --tag tworld_routes_sep`). Compare
       `budget_stalls`, `placeholder draws`, cell settle and `incomplete` time on eastmarch_gallop and riften_city_flyover.
    4. Slice regression check (the shared budget is the default on the slice too): `scripts/vita_auto.sh --tag tworld_slice`
       vs the last slice run, with no data_root.txt.
    5. World-switch cache drop A/B: rerun the matrix in 2 with `--file world_keep_cache.txt=1 --tag tworld_keepcache`.
       In the log, compare `gpu_alloc_fail` and `largest free` (the gfx audit line) at windhelm_city and markarth_city.
       EMULATOR, keeping the cache: 99 failures at Windhelm city; with the drop (default): 0.
  - Read: `world: opened` (cells, index KB, open µs), `res:` budget lines, `gpu_matrix: residency` (mesh/tex/terrain
    vs budget), route summaries (cell settle, late, sync_io).
  - EMULATOR recipe (shared Vita3K ux0; remove everything afterwards):
    1. `mkdir ".../Vita3K/fs/ux0/data/opensk_full"` and symlink `~/OpenSK-Vita-data-full/*.osk` into it.
    2. Run `scripts/vita3k_run.sh --vpk build/vita/engine/app/OpenSKVita.vpk --data <dir>/gpu_matrix.txt:gpu_matrix.txt
       --data <dir>/data_root.txt:data_root.txt --data <dir>/autoexit.txt:autoexit.txt --done-marker "gpu_matrix: done"`.
    3. Delete `gpu_matrix.txt`, `data_root.txt`, `autoexit.txt` and `run_done.txt` from ux0:data/opensk, and the
       opensk_full folder.
  - Known gaps: voices_generic and actors/soundscape are the slice's whole-game converters, cloned rather than
    rebuilt. Coverage outside the slice has not been checked. More in BENCHMARK_RESULTS "T-WORLD".

- **T-V3b + T-M2 static instancing (branch t3/reduce-draw-cost): submit CPU per draw and draw count. HOST + EMULATOR
  done, HARDWARE A/B pending.**
  - Details: BENCHMARK_RESULTS "T-V3b submit CPU + T-M2 static instancing", INTERFACES "Submit CPU cuts + static
    instancing".
  - Defaults now: all T-V3b parts on (`gfx_v3b.txt` bits 1 builder, 2 block cache, 4 prefetch, 8 LOD ranges), and
    instancing on for items ≤ 256 tris.
  - PREDICTED: bridge −0.9 to −1.15 ms CPU submit (T-V3b); −1.5 to −4.4 ms model cost on the exterior routes
    (instancing; −0.5 to −2.4 ms if instanced triangles cost 2× on the GPU). HOST draws: bridge 1,140 → 789, approach
    1,326 → 811.
  - HARDWARE commands (lead, one session, Vita on the charger; compare only runs from this session):
    1. Routes, control first, then the default, then each part alone, then the control again:
       ```
       scripts/vita_auto.sh --no-matrix --file gfx_v3b.txt=0 --file gfx_inst.txt=0 --tag m2_off
       scripts/vita_auto.sh --no-matrix --no-build --tag m2_on
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_inst.txt=0 --tag m2_v3b_only
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_v3b.txt=0x3 --tag m2_v3b_noprefetch
       scripts/vita_auto.sh --no-matrix --no-build --file gfx_v3b.txt=0 --file gfx_inst.txt=0 --tag m2_off2
       ```
       - Log lines: `diag: T-V3b submit parts 0x..`, `T-M2 instancing on (max 256 tris per instance)` (or `off`,
         `gfx_inst.txt`), `programs: 51 of 51 prewarmed + 11 instanced twins`.
       - Also the selftime line `T-V3b per-draw block: build X us, cached-block copy Y us per draw (T-V3 Z; ...)`.
         PREDICTED build 0.5–1.0 µs and copy ~0.1 µs on HARDWARE; T-V3 measured 1.35.
       - Compare per route: `sort_us`, `sort_prep_us`, `draw_us`, `(sort_us + draw_us) / draw_calls`, `draw_calls`,
         `inst_draws` / `inst_items`, `blk_builds`, `gfx_wait_ms`, `gxm_stall_ms`, frame p50/p99, unsampled hitches,
         and the GPU samples (`gpu_frame_ms`).
       - Expected bridge: draw_calls 1,140 → ~790, inst_draws ~120, blk_builds ~530. CPU per draw well under the
         HARDWARE T-V3 4.4 µs (draw loop) + 2.4 µs (sort).
    2. Matrix (GPU time per pose with each part off):
       ```
       scripts/vita_auto.sh --no-routes --tag m2_matrix --file gpu_matrix.txt="$(printf 'variants baseline inst_off v3b_off baseline_end\npose approach_peak 14931 -48534 895 62 -5 12\npose riverwood_bridge 21600 -45600 -3 20 0 12\npose whiterun_vista 24500 -30500 1600 -15 -6 12')"
       ```
       - `inst_off` minus `baseline` = what instancing saves; `v3b_off` turns both T-V3b and instancing off.
       - If `inst_off` is faster on the GPU (the per-instance attributes cost more per vertex than the draws saved),
         try `--file gfx_inst.txt=64` (small meshes only), or set `GFX_INST_DEFAULT_TRIS` to 0.
    3. Look at the bridge and the approach on screen with instancing on. Nothing should differ from `gfx_inst.txt=0`
       (EMULATOR: only cloud and sway animation differed).
- **T-CHARGEN (branch t3/race-menu-character-creator): race menu / character creation. HOST + EMULATOR verified;
  HARDWARE look and timing pending.**
  - Details: BENCHMARK_RESULTS "T-CHARGEN", INTERFACES "Character creation / race menu".
  - Data (personal use, never committed; nothing in ~/OpenSK-Vita-data or ~/OpenSK-Vita-data-hud is written):
    1. `build/host/tools/oskc/osk-chargen --data "<Skyrim>/Data" --out ~/OpenSK-Vita-data-chargen` writes
       chargen.osk (26.8 MB) + chargen_tex.osk (23.5 MB), about 10 s.
    2. `build/host/tools/oskc/osk-hud bake-racemenu "<Skyrim>/Data" ~/OpenSK-Vita-data-chargen/racemenu.osk`
       writes 4.5 MB.
  - Copy all three into `ux0:data/opensk/`. Either:
    - USB (VitaShell USB mode), or
    - WiFi, 55 MB total (under the 64 MB cap, but slow):
      `--upload ~/OpenSK-Vita-data-chargen/chargen.osk --upload ~/OpenSK-Vita-data-chargen/chargen_tex.osk --upload ~/OpenSK-Vita-data-chargen/racemenu.osk`
      on the first vita_auto run below. Uploaded files stay on the Vita.
  - HARDWARE commands:
    1. Scripted tour (unattended; ~55 s; ends with run_done.txt):
       `scripts/vita_auto.sh --no-matrix --no-routes --tag chargen_tour --file autoracemenu.txt=1`
       - The tour does: races up/down (Argonian … Khajiit, Nord), female/male, preset, skin tone, weight, hair, nose
         type/height/length, eyes, Done → confirm → name "TE".
       - Results go to bench/hardware/…_chargen_tour/ and include rm_shot_NN.bmp (15 captures).
       - Read in log.txt:
         - `racemenu: art` (load);
         - `chargen: built N meshes (V verts, KB, morphs) read+morph µs, upload µs` for each rebuild (HARDWARE CPU
           morph cost);
         - `racemenu: frames … avg/max ms, layout µs` (menu frame cost);
         - `chargen: race menu closed, look TE`.
    2. Manual check, with the files copied and no trigger:
       - Title → New Game opens the menu over the world.
       - Settings → CHARACTER (RACE MENU) reopens it in game.
       - Make a look, Done, give it a name, then save and load: the look comes back (CHGN chunk).
       - Check that 3rd person shows the new head and body, and that the helmet is back on after the menu.
  - EMULATOR recipe (shared Vita3K ux0):
    1. `scripts/vita3k_run.sh --vpk build/vita/engine/app/OpenSKVita.vpk --data ~/OpenSK-Vita-data-chargen/chargen.osk --data ~/OpenSK-Vita-data-chargen/chargen_tex.osk --data ~/OpenSK-Vita-data-chargen/racemenu.osk --data <scratch>/autoracemenu.txt --seconds 300 --surface-sync --done-marker "race menu closed" --out <scratch>/emu --window-shot 22 --window-shot 42 --window-shot 62`
    2. Delete chargen.osk, chargen_tex.osk, racemenu.osk, autoracemenu.txt and rm_shot_*.bmp from ux0:data/opensk.
    - In-app BMPs are black under Vita3K; use the window shots.
  - Known gaps:
    - No system IME (the built-in keyboard is used).
    - Beast races use the human body textures; beast 1st-person hands are not converted.
    - Tints are per vertex.
    - The NAM9 sign is unverified.
    - No age or facial-hair colour.
    - Confirm and name dialogs are plain boxes.
    - The MQ101 hook (`Game.ShowRaceMenu` → `osk_app_request_race_menu(1)`) is for T-QUEST to wire.

- 2026-12-09 T-QUEST / T-NEWGAME (branch t3/quest-ai-intro-flow, not merged):
  - What was added:
    - quest AI packages, trigger volumes, vehicles (cart/horse/riders) and combat → quest events;
    - New Game plays MQ101 from stage 0: cart ride, Helgen, race menu (T-CHARGEN) via `Game.ShowRaceMenu`, execution,
      Alduin;
    - `riverwood_start.txt` keeps the old debug start: Riverwood, then the race menu at once.
  - Details: docs/quest/README.md "T-QUEST / T-NEWGAME", INTERFACES "Quest AI packages…", BENCHMARK_RESULTS
    2026-12-09 T-QUEST.
  - Results: HOST + EMULATOR only (MQ101 82 natural / 0 forced in the replay; app intro to stage 160 in osk-sim).
    No HARDWARE run yet.
  - Data (personal use, never committed; ~/OpenSK-Vita-data is not written). `<Skyrim>` =
    `~/Library/Application Support/Steam/steamapps/common/Skyrim`.
    1. `scripts/build_helgen_data.sh`
       - Uses the existing tools (osk-world, osk-mesh, osk-collision, osk-navmesh, osk-textail).
       - Converts Tamriel cells x 0..11, y −25..0 (Helgen to Whiterun) into `~/OpenSK-Vita-data-helgen`, about 5 s
         HOST.
       - Every other pak is a symlink to ~/OpenSK-Vita-data.
    2. `build/host/tools/oskc/osk-questai --data "<Skyrim>/Data" --out ~/OpenSK-Vita-data-helgen/quest_ai.osk`
       (4.4 MB, 0.5 s).
    3. Chargen paks: the T-CHARGEN steps above, then link them:
       `ln -s ~/OpenSK-Vita-data-chargen/{chargen,chargen_tex,racemenu}.osk ~/OpenSK-Vita-data-helgen/`.
       Without them, a placeholder race box is shown.
  - Staging (USB). The helgen meshes.osk (364 MB) and textures.osk (596 MB) are over the 64 MB WiFi cap.
    1. `OSK_DATA=~/OpenSK-Vita-data-helgen scripts/stage_vita_hw.sh /Volumes/<vita> --no-routes --paks`
       - Copies every changed pak, following the links: quest_ai.osk, the chargen paks, and the larger
         world_tamriel / meshes / textures / collision / navmesh / textures_tail paks.
       - The region contains the Riverwood slice, so routes still work.
       - Go back to the slice paks with the same command without `OSK_DATA`.
    2. Install the VPK it copies, from VitaShell.
  - HARDWARE commands:
    1. Unattended intro run (WiFi; deploys eboot.bin only, paks already staged):
       `scripts/vita_auto.sh --no-matrix --no-routes --tag intro --file intro.txt=600`
       - `intro.txt` boots straight into New Game.
       - The race menu is accepted after 5 s.
       - After 600 s of game time (first number in the file; frame dt is clamped to 0.1 s), the app logs
         `intro: done after …` and writes run_done.txt (`intro 1`). vita_auto then collects the results.
       - Read in bench/hardware/…_intro/log.txt:
         - `intro: frame N MQ101 stage S MQ102 stage S` every 600 frames: the stage progression. EMULATOR reached
           70 at 300 s and 82 at 420 s.
         - The HUD `quests running … script N us (peak N)` lines: quest CPU on HARDWARE. HOST was 167 µs avg,
           11.5 ms peak.
         - `chargen: race menu closed`.
         - Any `W script error`.
    2. Manual check, paks staged, no trigger file:
       - Title → New Game: the cart ride starts.
       - "Step forward" opens the race menu. After Done, the execution scene continues, then the dragon.
       - Control returns in the keep (stage 160).
       - Walk out with Ralof or Hadvar: MQ101 should complete at the Helgen exit and MQ102 start. The replay does this;
         the app has not been walked that far yet (osk-sim cannot walk).
    3. Old debug start: `riverwood_start.txt` (any content) in ux0:data/opensk.
  - HOST checks:
    - Replay: `build/host/bench/script/osk-quest-replay --data ~/OpenSK-Vita-data-helgen/ --quest 0x3372B --then 0x2BF9C --then 0x4E50D --frames 400000`.
      - Other quests: `--quest 0x<id>`, e.g. MQ103 D0800, MS13 39645, MS14 25F3E, Favor104 6FD35.
      - Read the `HOST replay Q2:` line for natural / forced.
    - Live app: `build/host/engine/app/osk-sim --data ~/OpenSK-Vita-data-helgen/ --new-game --frames 150000 --fast`.
  - EMULATOR recipe (shared ux0; restore everything afterwards):
    1. Take /tmp/osk_vita3k.lock.
    2. Point the six region paks in Vita3K's ux0:data/opensk at the helgen dir.
    3. Link quest_ai.osk and the chargen paks there.
    4. Write intro.txt (`40` for a short run).
    5. Run `scripts/vita3k_run.sh --vpk build/vita/engine/app/OpenSKVita.vpk --seconds 420 --out <scratch>/emu`.
    6. Restore the links and remove intro.txt, quest_ai.osk and the chargen links.
  - Known gaps: docs/quest/README.md "Known gaps".
    - Packages are simulated logically, with straight walks and no real AI combat.
    - Story-event quest starts can take 12.9 ms HOST in one frame; time-slicing is the next step.
    - Other quests are still mostly forced at dialogue choices and dungeon combat.
- **T-CHARS (branch t3/fix-character-rendering): character shading fixes. HOST + EMULATOR verified; HARDWARE look and
  cost pending. Not merged.**
  - Details: docs/actors/README.md "Character shading (T-CHARS)", INTERFACES "Actor shading (T-CHARS)".
  - Contracts: mesh v1.6 (FACEGEN class, SKIN/HAIR tint bytes), NPCA look row 56 -> 64 B, OskDrawItem.actor_tint,
    12 new shader programs. The new engine still runs on old paks (no tints, old programs), but the fixes need the new
    paks; old engines must not get the new actors_npc.osk (class 9).
  - Data (personal use, never committed; written only to ~/OpenSK-Vita-data-chars, nothing else touched):
    ```
    B=build/host/tools/oskc; O=~/OpenSK-Vita-data-chars; D="<Skyrim>/Data"
    OSK_DATA_OUT=$O sh scripts/convert_records.sh                     # records.osk + actor_records.osk (+ lists)
    $B/osk-skin --outdir <scratch> --data "$D" --list $O/actors_meshes_needed.txt --anims ~/OpenSK-Vita-data/anims.osk \
        --out $O/actors_npc.osk --report $O/actors_npc_report                       # 2,091 meshes, 2,360 textures
    $B/osk-tex --outdir <scratch> --data "$D" --list $O/actors_npc_textures_referenced.txt --cap hero=512 \
        --out $O/actors_npc_tex.osk --report $O/actors_npc_tex_report
    $B/osk-skin --outdir <scratch> --data "$D" --default-set --anims ~/OpenSK-Vita-data/anims.osk --out $O/actors.osk
    $B/osk-skin --outdir <scratch> --data "$D" --list tools/oskc/lists/player_meshes.txt --out $O/player_skin.osk
    $B/osk-chargen --data "$D" --out $O                                 # chargen.osk + chargen_tex.osk
    ```
    Stage over the stock ones: actor_records.osk, actors_npc.osk, actors_npc_tex.osk (173 MB, was 108 MB),
    actors.osk, player_skin.osk, and chargen.osk + chargen_tex.osk if T-CHARGEN data is staged. records.osk is not
    needed (the script also writes one; the EMULATOR runs used the stock records.osk).
  - EMULATOR recipe used: a private folder `ux0:data/opensk_chars/` (symlinks: stock paks + the paks above) selected by
    `ux0:data/opensk/data_root.txt` = `ux0:data/opensk_chars/` for the run only, route `chars_closeup` (free camera at
    NPC_ 00035533 on the Riverwood porch, 20362,-46349). The folder is left in place for the reviewer; delete it with
    `rm -r "<Vita3K fs>/ux0/data/opensk_chars"` when done.
  - HARDWARE to do: look at Riverwood NPC faces/hair in sun and shade; GPU cost of the skin programs on a crowd
    (PREDICTED fragment cost per skin pixel 7 -> 22/23 instructions, 1 -> 2/4 textures).
  - Open: skin soft/rim lighting (_sk map) and FaceGen specular, eye cubemaps, seated hand/skirt interpenetration,
    single-pixel alpha-test flecks on clothing, textures_tail for facetints.
- **T-QSPIKE (branch t3/reduce-quest-frame-spikes): quest-system frame spikes. HOST verified; HARDWARE pending. Not
  merged.**
  - Details: BENCHMARK_RESULTS.md "T-QSPIKE", docs/quest/README.md "T-QSPIKE", INTERFACES "Quest start slicing".
  - Replay worst quest frame 12.0 ms -> 0.45 ms HOST (MQ101 KILL event starting WIKill03/04/05). Story-manager and
    Quest.Start starts now fill aliases at 400 µs per update; no data change, no save-format change.
  - HARDWARE to do (intro: `ux0:data/opensk/intro.txt`): in the log, read the shutdown line `quest: updates N avg X us
    peak P us, over 1 ms N, over 2 ms N | starts deferred ...` and the `quest: update N us (scenes .., starts ..,
    AI .., scripts ..)` lines (first 32 updates over 1 ms). `quest: <EDID> start finished over N updates` shows how
    long starts take. If the starts part alone is over ~1 ms, lower the slice (`OSK_QUEST_START_SLICE` is env-only;
    on Vita change the default in engine/quest/quest_app.c).

- **T-QUEST2 (branch t3/quest-natural-progression): natural quest progression beyond MQ101. HOST + EMULATOR verified;
  HARDWARE pending. Not merged.**
  - Details: BENCHMARK_RESULTS.md "T-QUEST2", docs/quest/README.md "T-QUEST2", INTERFACES "Natural quest progression".
  - Chain MQ101 → MQ103: 0 forced stages; census of 310 quests: forced 1308 → 863. Quest CPU per-frame max < 2 ms
    HOST. One additive script save section (`TIMG`, game-time timers); older builds reject saves that contain it.
  - HARDWARE to do (paks: the Helgen set staged as in the T-NEWGAME steps; no new pak):
    1. `scripts/vita_auto.sh --no-matrix --no-routes --tag tquest2_intro --file intro.txt=600`
    2. In bench/hardware/…_tquest2_intro/log.txt, read:
       - `intro: frame N MQ101 stage S` (progression; compare with the EMULATOR run in BENCHMARK_RESULTS);
       - the shutdown line `quest: updates N avg X us peak P us, over 1 ms N, over 2 ms N | starts deferred ...`
         (PREDICTED: 2–4.5 ms for a few frames after a location change that starts several quests; ~30–70 µs
         steady);
       - the `quest: update N us (scenes, starts, AI, scripts)` lines (first 32 updates over 1 ms).
    3. If the AI part is over ~1 ms on location changes, lower the cell-load pass budget (CELL_PASS_FORMS /
       CELL_PASS_SENDS in engine/quest/quest_ai.c).
    4. Intro quality (the same run): `grep -cE "hits player|engages" log.txt` should be 0. The `actor: frame` lines
       end with `quest walks N, snaps N unseen N seen` (seen should stay 0). Look at the cart ride: riders in
       separate seats, none under the road. The cart itself is not drawn moving (known, world / renderer owner).
  - Intro defects with owners: BENCHMARK_RESULTS.md "T-QUEST2" → "Intro playback quality" (11 rows).

- **T-CHARS2 (branch t3/fix-character-skin-eyes): skin soft light + `_s` specular, eye cubemap glint, facetint mip
  tails. HOST + EMULATOR verified; HARDWARE pending. Not merged.**
  - Details, data recipe, A/B numbers and cost: docs/actors/README.md "Skin soft light, skin specular, eye glint
    (T-CHARS2)"; contract INTERFACES "Actor shading v1.8 (T-CHARS2)".
  - Data: ~/OpenSK-Vita-data-chars2 (actors_npc, actors_npc_tex, actors, player_skin, textures_tail) + T-CHARS'
    actor_records.osk. Old engines must not get these paks (class 10).
  - Remaining grey on shaded faces is lighting: cyan DALC ambient and the unapplied HDR sunlight scale (env).

- **Issue #4 (branch issue4/fx-alduin): the game's own effect models (fire, blood, spells), dragon perches, menu
  flicker, flat-lime terrain under one light, character fixes (agent branch t3/35ea20e0 merged). HOST + EMULATOR +
  HARDWARE (intro, routes_full) verified. Not merged to main.**
  - HARDWARE 2026-12-17: performance equal to main within run noise (BENCHMARK_RESULTS.md "Issue #4 branch vs main").
    Intro plays to the keep; Alduin perches on the tower, shout and knock-down as in the original; NPC hair clean.
  - Card data for this branch (install layout): ~/OpenSK-Vita-data-issue4-cvt (records, particles, particles_tex,
    magicfx, magicfx_tex, atsolid, menu_meshes, actors_npc with jaws, actorlod rebuilt for them) +
    ~/OpenSK-Vita-data-issue4-game/audio/voices.osk. All are on the Vita now.
  - Fixed in 4cb5d712: Vita3K threw skin and hair vertices of the 4-bone skinning variants (lit_skin*_b4_v, shadow, hair) into long spikes.
    Vita3K mistranslates indexed reads of the small uBones array kept in SA registers. osk_skin_rows now picks the four bone slots by compare
    instead of a dynamic index (fewer instructions overall); the palette tail past the actor's bones is zeroed. Clean in Vita3K at 200 s and 326 s.
    Hardware frame time of the new b4 shaders is not yet measured. Switch: ux0:data/opensk/gfx_skin_compact_off turns compact skinning off.
  - Seen on hardware, not from this branch: frosted shrubs at the execution block draw bright white and glittery
    (original: muted grey); the headsman's axe has no blood after the chop.
  - Effects: engine/app/fx_art.c plays the original effect NIFs (particles + mesh parts on their own material clock).
    Spells take their MGEF casting art / projectile / impact (IPDS) / explosion models; dragon breath and the
    beheading blood are the original models. New paks from the effects stage: magicfx.osk + magicfx_tex.osk
    (convert_all.py; atsolid order: after particles_tex). records.osk gains the IPDS table. atsolid.osk must be
    rebuilt for release.
  - Governor (`8365f793`): nothing within OSK_GOV_NEAR_UNITS (1500) of the camera is dropped, shrunk or coarsened
    (pop-in close to the player); hardware cost within run noise (BENCHMARK_RESULTS.md "governor near-camera").
  - A scripted dragon shout breathes fire only when it is a fire shout (app_magic_shout_is_fire, OskActorDirective
    act_fire): the tower's dunCGDragonStormCallShout and MQ101DragonUnrelentingForceShout are roars without flame,
    as in the original. HARDWARE: breath test (capture + fxtest mode 2) and Flames (autocombat + automagic flames;
    `vita_usb.py run` accepts autocombat.txt and closes the game at --timeout) render on the Vita.
  - Dragon: Helgen's scene perches (DragonPerchTower) play land / idle / roar (fire only for a fire shout) / leave; the inn jump plays
    the hole clips (land, bite, in, out, leave). OSK_DRAGON_TRACE=1 logs clips and any ground-clearance climb (none in
    a 19,490-frame host run).
  - Menus: no frame of the pixel-art menu before Skyrim's own movie starts (osk_ui_swf_draw / osk_ui_swf_has).
  - Terrain: the terrain_pl1_o shaders drew lit ground one flat lime colour when exactly one light was on it (the
    hand light while casting Flames; on main too, seen in Vita3K). Removed; terrain keeps terrain_pl4_v.
  - Open: breath and Flames cores clip to white where the original's HDR keeps them orange (additive stacking in
    LDR); a stretched skinning spike from the player's back in 3rd person (on main too; character owner); pop-in near
    the player needs a hardware measurement.
  - Second pass (2026-12-17, HOST + Vita build; not on hardware or Vita3K): the player's shout words (VoicePowers of the
    race's voice type), wounded / bleedout poses (floor markers keep their idle; general bleedout clips), weapon blood
    (the headsman's axe BloodFx after the chop; a shell on every melee weapon after a bleeding hit), and
    pf_duncgalduincshoutstrafe01p's error logged as the original script's defect (OskScriptStats.script_defects).
    Contracts: INTERFACES.md "Issue #4, second pass". Paks to rebuild: records.osk + actor_records.osk (records stage),
    voices.osk (osk-audio --only voices), actors_static.osk + actors_static_tex.osk (actors stage), then atsolid.osk
    (its offsets for actors_static moved: "atsolid.osk does not match" until rebuilt). meshes.osk only for weapons that no
    NPC carries (actors_static.osk, mounted later, wins for the rest). An older engine with the new actors_static.osk
    draws every weapon bloody.
    - Weapon blood colour (2026-12-18, HARDWARE blood_dragon): bloodedge01.dds holds masks (g = where, b = how much),
      not colour; drawn raw it was a rainbow. osk-tex bakes Skyrim's BLOOD maths for "<source>|blood" (subspec.h
      build_weapon_blood_dds) and weapon-blood materials draw alpha-blended. Paks: actors_static(_tex), meshes +
      textures (the meshes stage), menu_meshes (ui); all are STAGE_FORMAT 2 on this branch already.
    - Scabbards (issue #5): a drawn blade leaves its Scb* shapes on the sheath (e9e3d6fa; not in v0.2.0-beta, where the
      report came from). The mesh builder now keeps Scb* shapes in submeshes of their own, so a scabbard sharing the
      blade's material (Mehrunes' Razor) is left behind too; osk-uirec marks them by shape (MeshResult::sub_scabbard).
  - Deaths (branch t3/f08d7163 on physics, 2026-12-17; HOST + Vita build, Vita3K run below): ragdolls start with the
    animation's own motion and the blow, lie on the ground and stop by themselves. Helgen's prisoner loses his head
    into the crate; the clip itself (aoexecutioneechop, to 17.5 s) draws the body back and the guard's kick puts it
    down beside the block, where it goes limp (the extra kick of our own was removed 2026-12-17: it threw the body).
    - Host intro checks:
      - Lokir now pitches forward along his run (about 340 units/s) and slides about 3 m.
      - Every body's deepest point is 0.0 under the ground (old: 3-15 units).
      - Host cost per ragdoll-frame: 24-32 us for an 18-body human, 164 us for the horse unseen at 4 steps a frame
        (old ragdoll: 23-27 / 143).
    - Contracts: INTERFACES.md "Deaths like Skyrim's".
    - Paks:
      - Gore: rebuild records (actors_meshes_needed.txt), then actors_npc + actors_npc_tex.
      - Or ship actors_gore.osk + actors_gore_tex.osk: osk-skin / osk-tex over the four decapitated*_1.nif,
        30 KB + 1.1 MB. Then rebuild atsolid.osk.
      - Without them the neck shows no stump; nothing else changes.
    - The head moves only once osk_phys_step runs each frame (the physics wiring). It lands on the CrateOpen's spot
      (15581, -81535). The crate is movable clutter with no static collision: once physics.osk's bodies are loaded it
      should catch the head (not checked yet). Without them the head rolls about 80 units and stops.
  - Physics (branch physics, 2026-12-17). Contracts: INTERFACES.md "Physics: loose things move like Havok's".
    - Data: physics.osk v2 (hollow bodies of pieces). convert_all redoes any stage made at an older format
      (STAGE_FORMAT), so an install converted by v0.2.1 gets records, actors, player, meshes, lodblk, effects, ui,
      audio, voices and physics again (and lodsnow, textail, relayout, atsolid after them).
    - Everywhere it acts: the player, NPCs, falling ragdolls, arrows in flight, blasts, and moving bodies wake what
      lies in their way. Refs a script moves (the intro cart's props) follow the script and get no body.
    - Contact fixes found on Helgen's head:
      - Balls touch edges as edges: a crate wall's top, a table's edge.
      - Hollow bodies resolve every piece a corner touches.
      - A ball keeps up to three contact planes.
      - A ball is not sunk through a wall's back face.
      - A corner below a face's plane and past its edge is beside the face, not under it.
      - Tests 15-17 in tests/game_physics.c.
    - Host intro: the head drops into the crate 0.4 s after the cut and lies on its floor (15579, -81534, 8209). The
      crate does not move.
    - Host cost test: 14.3 us a step (unchanged).
    - Hardware (4465cf71, intro): the head lies in the crate; the cart ride has no awake bodies (worst physics frame
      0.23 ms, was 1.8 ms); post-cutscene average 18.76 ms (earlier runs 20.00, 19.43).
    - Ragdoll floors: a capsule is pushed up through a floor face only when it lies under it, not beside it (the beheaded
      body propped on the block's end went up onto the block).
  - Dragon animation (branch t3/a0a9674c on physics, 2026-12-17; HOST + Vita build, hardware pending). Contracts:
    INTERFACES.md "Dragon pose rate and tower shouts".
    - The fly-over "decimation" was the anim-rate LOD: Alduin counted as a human (radius 100), so he was posed every
      4-16 frames from 1000 units out. A seen dragon is now posed every frame (host actors_ms unchanged; about 1 us a
      pose on the host).
    - The tower top and scene C's wall perch used the roar clip with a flat flame along the heading. They now play
      shout_towerinhale, then shout_towerexhaleflame, aimed at the package's ShoutTarget, as the original's
      ST_Perch_Tower_Shout.
    - The hole sequence (land, bite, inhale, flame, leave) was already right and is unchanged.
    - No pak rebuild: anims.osk already has both clips.
  - Issue #16, Helgen (branch t3/21b7fe8f, 2026-12-20; HOST + Vita build, hardware pending). Contracts: INTERFACES.md
    "Helgen: props, the bear, the hallway, the bridge, black spots".
    - Paks to rebuild (STAGE_FORMAT does it): records.osk + actor_records.osk (records 6), actors_static(_tex) (actors 4),
      scripts.osk (3), doors.osk (2), then atsolid.osk. An engine with older paks runs, without the fixes that need them.
    - Checked on the host: Hadvar holds the book and the quill until stage 85; both companions sneak past the bear and say
      their lines; the hallway falls at stage 310; the bridge is up until the lever.
    - Open:
      - The other set pieces converted by the same rule were not looked at one by one.
      - A bot run with Hadvar stood still after stage 490 (90,000 frames); cause unknown.
      - `app_chargen_body` drops all of the player's head parts but the face under a helmet, eyes too.
  - Issue #18, Alduin at Helgen (branch fix/issue18-alduin, 2026-12-20; HOST + HARDWARE). Contracts: INTERFACES.md
    "Dragons a quest flies".
    - Cause: once he "engaged" the player, a dragon on a quest's path went into the on-foot combat code (since db45fbd4): he hung in
      his last pose, turned on the spot, jumped. Also: unloaded beyond 8500 units, orbit radii ignored, hovers that never ended.
    - HARDWARE engine_20261220_0952 (issue18_alduin2, Hadvar): the whole attack, 207 s, 45 pictures, `dragon_trace.py`: no glitches.
    - HARDWARE engine_20261220_1019 (issue18_ralof, 9ed40bd0): 219 s, 48 pictures, no glitches; fire on both fly-pasts (square, keep).
    - HARDWARE engine_20261220_1037 (issue18_final, 149062ae, Hadvar): the attack up to the keep's door, 183 s, 39 pictures, no
      glitches. Fire at the keep; not over the square: he fires about 10 s after stage 22, and the player was in the tower (stage
      25, which sends him to its wall) after 7 s. The story decides that, not the engine.
    - HOST: no glitches for both, and for a player who stands still (456 s). Before the fix: 8.
    - Mirmulnir (MQ104) no longer stays out of the fight on the host; not run on the Vita.
    - Fly-pasts (000D67AF, 0010158D, 000D569F) breathe fire: `next_leaf` used to skip Simultaneous{Shout, Patrol}. 000D569F (scene
      000D67A8, the tower) did not come up in any run.
    - The same in other packages (of 5961 scanned): Simultaneous{Guard, ...} used to stand guard for good (road encounters, patrols,
      Paarthurnax in MQ206), {Shout, Orbit} shouted and orbited one after the other (MQ206, MQ306). Unit test only: not seen in play.
    - Quest census, 310 quests, 4 runs before and after that change: no stage lost to it. MQ103 stage 100 and DA08 stage 10 now happen by
      themselves in MQResurrectDragon. In MS01GuardAmbushQuest the Markarth guard 00036064 now reaches his post outside the gate (he
      stayed in the barracks), so the test player no longer enters the city there and MS01IntroWorldScene starts in the other logs only.
    - Open: a dragon's Travel to the ground without a shout circles instead of landing. test_actor_data crashes now and then
      (2026-12-17, -19, -20; three different places, so memory is overwritten somewhere); four ASan runs found nothing.
  - Issue #22, enemies that ignore the player (branch fix/issue22-hostile-detection, 2026-12-20; HOST + Vita build, hardware pending).
    Contracts: INTERFACES.md "Who attacks the player".
    - Cause: an NPC_ that takes its AI data and factions from a levelled list was read as its filler record (Unaggressive, no
      faction). Also: the aggro radius counted for Unaggressive actors only, not for Aggressive ones (skeevers, giants, ...Aggro1024).
    - HOST, all 10,504 placed actors against Skyrim.esm: 1,323 wrongly ignored the player before, 0 after; none attacks who should not.
    - HOST, live: 56 kinds of those 1,323, each with the player next to it: 0 engage before, 56 after. No fights in 21 towns, inns and halls.
    - HOST, Helgen with both companions: same stages as before, within the bot's run-to-run spread.
  - Enemies without weapons (branch fix/unarmed-enemies, 2026-12-20; HOST + Vita build, hardware pending). NEEDS A RECONVERSION: records
    v8, actors v5, anims v3 (older data still runs, without the new weapons). Contracts: INTERFACES.md "What an actor fights with".
    - Cause 1: ATTA read the placed record's own inventory. Weapons that come through a levelled NPC list, an outfit or a nested item
      list were missing: 684 looks, about 2,770 placed actors (bandits, soldiers, guards, forsworn, hunters, draugr, skeletons).
    - Cause 2: only the human skeleton had weapon clips, so draugr, skeletons, falmer and giants never drew what they had.
    - HOST, all placed actors against Skyrim.esm: 0 without a weapon they should have; animals and creatures still have none.
    - HOST, live: 150 of the newly armed kinds fought with fists before, 0 after. 755 blows of draugr, skeletons, falmer and giants,
      all with the weapon in hand. Archers shoot.
    - HOST, bodies: 5,868 actors hold a weapon and each has it on the body. Empty bodies 1,771 -> 33 (horses and the like).
    - HOST, Helgen with both companions: to stage 800, no stage lost. No fights in 21 towns, inns and halls.
    - Cost: actors_static.osk 4.1 -> 6.7 MB, its textures 33 -> 48 MB, anims.osk +0.3 MB; the draugr clip set 93 -> 373 KB in memory.
  - Issue #29, "chcraftMult" for gold, "000C0404" for a reward (branch fix/issue29-item-rewards, 2026-12-20; HOST + HARDWARE).
    Contracts: INTERFACES.md "Levelled lists are never items". No pak to rebuild.
    - Cause, gold: its row was copied from memory nobody had filled, so it had the name, value and weight of whatever was there.
    - Cause, 000C0404 and 000CD9EF: they are levelled lists, and a script's AddItem put the list itself in the bag. 115 lists are named
      by scripts, 157 quest alias items are lists and 30 quests place an item from one.
    - Now: the bag, containers, quest items, PlaceAtMe and plants all roll a list at the player's level. Lists in old saves (bag,
      opened containers, dropped) become what they give, once, after the load.
    - A row that is not found reads as zeros everywhere. Both compilers' checks for unset memory over the whole engine: one more wrong
      card, an item being enchanted under a typed name showed the soul gem's numbers. Fixed.
    - HOST: all 7,790 items have the name, value and weight of Skyrim.esm (but for 8 of Update.esm and torches); all 3,075 lists at
      levels 1, 10, 25 and 50 give only named items; MQ102's reward is "Studded Imperial Armor"; pictures of the inventory.
    - HARDWARE (USB, builds 3b3c415b / e01bea60): MQ102 stage 160 says "Studded Imperial Armor Added"; the inventory lists it (25, 6, 125)
      and "Gold (250)", value 1.
    - Unattended runs (autoexit.txt) save to saves_test/ now. Their autosaves had been replacing the player's.
  - Health of everybody, shields, dwarven spheres (branch fix/enemy-stats, 2026-12-20). NEEDS A RECONVERSION: records v9, actors v6,
    anims v4 (older data still runs, without the new shields, bolts and zones). Contracts: INTERFACES.md "Level and stats of an actor".
    - Cause, health: an actor whose stats come from a levelled list had its filler record's (55), and where the record was the right one
      its health offset counted twice (a Draugr Deathlord had 1,660, not 1,000). Scripts and conditions added 50 to everybody's.
    - HOST, all 10,504 placed actors at player levels 1, 12 and 35 against a separate script that reads Skyrim.esm (zones, modifiers,
      lists, formula): the same NPC_ and the same health, level, magicka and stamina. Exception: predators whose species the converter
      already picked (a bear where the list has only wolves at level 1; 527 / 422 / 243 of them) keep their own species' stats.
      Known values: giant 591, horker 175, Shadowmere 1,637, dragon 905.
    - Shields: 615 placed actors had one in their inventory only, and went without; about 290 archers and two-handed fighters held
      their outfit's. Now one-handed fighters have one, the others none. It blocks, counts as armour and is on the body.
      As in the game, an outfit's shield (guards, Stormcloaks) is always on the arm; one that is only in the inventory (Hadvar's) is
      taken up with the weapon for a fight and goes back 4 s after it. HOST, 40 places: 19 of 19 took it up, none without a fight;
      Helgen: Hadvar has none until the fights in the keep.
    - Spheres: all 81 shoot (crossbow 35 + bolt 10) and strike (55) when the target is near.
    - HOST, live: 77 fights with bandits, draugr, falmer, skeletons, forsworn and spheres: all with the health they should have.
      No fights in 21 towns, inns and halls.
    - HOST, Helgen with both companions: stage 800. The test player can die in the keep (as before) and the quest then waits for him.
    - HARDWARE (USB, 2026-12-20, builds 4cc294bd / 131b1059, the player stands still among them; new `capture.txt ... play` and `env.txt`,
      docs/VITA_AUTOMATION.md). Every health as on the host:
      - Fort Dunstad, 17 bandits at once (35 each, chief 155): shields on the arms, archers shoot; median 19.6 ms, p99 24.7 ms.
      - Arcwind Point, 6 draugr: 16.7 ms, p99 16.7. Hillgrund's Tomb, 5 draugr: the same. Snow Veil Sanctum, 7 enemies: median 16.7,
        one frame in ten 33 ms, all of it in gfx (actors 1.9 ms in slow and fast frames alike).
      - Avanchnzel, a sphere (315 health): aims its crossbow, 45 a bolt, 55 when it strikes near.
      - Actors' memory peaks at 9.2 to 9.4 MB, 226 MB in all; no load failed.
      - Helgen from the cart into the keep with Hadvar (build 8a90a683, 22 min, the test player): pictures of Hadvar every 25 s, no
        shield until the first fight in the keep, with it in the fights, put away between them. The test player died in the torture
        room and the game loaded its save.
    - Cost: records.osk +0.1 MB, actors_static.osk 6.7 -> 6.9 MB, its textures 48 -> 52 MB.
    - The tier of the weapons and armour, and the name ("Bandit", not "Bandit Marauder"): see the next entry.
  - Who somebody from a levelled list is (branch fix/enemy-tiers, 2026-12-20; HOST + HARDWARE). Contracts: INTERFACES.md "Who somebody
    from a levelled list is".
    - Cause: the converter chose one look, weapon and name for each levelled person, at level 1. Only health and damage followed the
      level. Now the engine picks the entry per placed actor at its level (`osk_quest_person`); name, race, body, clothes, weapon,
      shield, ammunition, stats, AI, voice, spells and loot all follow from that one pick. The level an actor was met at is kept (saved).
    - Paks to rebuild (STAGE_FORMAT does it): records 10 (`BODY` table), actors 7, and what follows from them. `actorlod` is now redone
      after actors; an upgrade used to keep the old one. Old paks still work, with the old looks.
    - Overlay paks on a card (actors_npc_fix, actors_chars4, actors_made) hide the new people: remove them. atsolid and textures_tail
      must come from the same meshes.osk / textures.osk as the card's.
    - HOST, all 10,512 placed actors at levels 1, 5, 12, 35 and 50, checked by a separate script that reads Skyrim.esm: no mistake left.
      Known and right: 4 people changed by Update.esm; staffs nobody wields yet (Maramal, Wylandriah, Lu'ah Al-Skaven, a skeleton mage).
    - HOST, live: about 80 fights at levels 1 to 50, right names and tiers; 14 of 14 people the same after save and load.
    - A new actor is drawn when all its meshes are there (8 s at most); hands and boots used to float ahead of the body.
    - HARDWARE (USB, build 74c311c1): Fort Dunstad, 17 bandits: level 1 median 20.1 / p99 25.8 ms, level 50 19.7 / 24.5 (before: 19.6 /
      25.1). Snow Veil Sanctum at level 50: median 16.7, p99 33.4 (as before). Everybody met is who the host says. Actors' memory 9.3 to
      9.7 MB, 226 MB in all; no load failed.
    - Cost on the card: actors_npc 223 -> 300 MB, its textures 211 -> 246 MB; BODY 264 KB.
  - Issue #21, quest markers at a dungeon's way out (branch fix/issue21-quest-markers, 2026-12-20; HOST + Vita build, hardware pending).
    Contracts: INTERFACES.md "Quest marker routes".
    - Cause: the marker took the fewest doors. Bleak Falls Barrow's way out is one door from the Dragonstone, its entrance two. The
      search also gave up after 16 spaces (no markers at all inside Dragonsreach for most quests).
    - Pak to rebuild (STAGE_FORMAT does it): quest_ai.osk (questai 3), 1 s.
    - HOST, every quest and location ref of the game from 6 places (72,762 pairs), checked by a separate script that reads Skyrim.esm:
      where a way on foot exists, 15,330 markers were wrong before, 0 after. 5,675 have none in a new game (holding cells, doors a quest
      enables first).
    - HOST, osk-sim with MQ103 at stage 50: the world map's pin moves from the way out (0002893F) to the entrance (00015DA5).
    - Open: osk-navmesh drops 33 navmeshes with a stray vertex (Ustengrav01 and others), so actors have none there. The markers keep
      them. Not touched here.
  - Summons, death, sound indoors (branch fix/dungeon-audio-summon-death, 2026-12-20; HOST + Vita build, hardware pending). Contracts:
    INTERFACES.md "Commanded actors, see-through actors, the player's death".
    - Summons: nothing recorded whose side a conjured actor was on, so the familiar (a territorial predator by its record) attacked
      the player, and its ability (SetAlpha script + EFSH) was never run. HOST: obeys, fights skeletons (00027D1C), fades after 60 s.
    - Death: `reload_requested` was set and read by nobody. HOST: dies, 3.5 s, the save loads, alive; twice in a row.
    - EMULATOR: the familiar is see-through and blue in Riverwood; after the player's death slot 1 loads and the game goes on.
    - Sound indoors (issue #19): v0.6.0-beta's mixer clips in 560 of 561 interiors, the one since b8762cc0 in none. Here only an
      s32 overflow at full wet + early gain is gone.
    - Open: Reanimate only gives a notice (no corpse rises). EffectShader.Play and the hit shaders of spells are not drawn.
  - Task C1, gameplay values from Skyrim's data (branch t3/a0f18c4a, 2026-12-21; HOST + Vita build). Contracts: INTERFACES.md
    "Regeneration, enemy bar, autosave rules". Ground truth: Skyrim.esm/Update.esm GMSTs and RACE data, TESV.exe behaviour
    (settings, formulas), no code copied.
    - Regen, cause: the player counted as "in combat" for 10 s after any blow, given or taken (magicka x0.33, health x0.7); NPCs
      likewise; every NPC had human rates (0.7/3/5) and CombatHealthRegenMult 0.7 (Skyrim: 0 unless it has PCHealRateCombat, so
      enemies did mend mid-fight); potions/enchantments/abilities on the regen AVs never applied; Recovery multiplied; an empty
      stamina bar always waited 5 s; spell damage froze the player's health regen. Fix: one formula (`osk_av_regen_per_sec`),
      "in combat" = the state, RACE rates + ability regen for NPCs and creatures, the player's from race + magic + perks, Skyrim's
      delay rules. HOST (osk-sim, `damageav 60` each, out of combat): health +0.70/s at once, magicka +3.00/s and stamina +5.00/s
      after 0.5 s: HealRate 0.7 / MagickaRate 3 / StaminaRate 5 % of 100.
    - Death: an NPC bled out by Hack and Slash / Limbsplitter was marked dead but never fell (no DIE), so it stood at 0 health
      with its bar up. Now it falls, with the kill's bookkeeping (soul trap, kill stats, OnDeath). Enemy bar: stayed 6 s after
      every hit even on a corpse; now gone the moment its target dies, otherwise iEnemyHealthDisplayTime (2 s) / the 90 degree
      display angle, kept while the target fights the player.
    - Magic menu: every school was passed as never-hide; TESV.exe keeps only ALL, so FAVORITES, empty schools, SHOUTS, POWERS
      and ACTIVE EFFECTS now hide until there is something in them.
    - Autosave, cause: load doors never asked for one (OSK_AUTOSAVE_CELL existed, nobody used it), carriages (Game.FastTravel)
      neither, and the menu timer restarted on requests instead of on saves. Now: load doors and fast travel (map and
      Game.FastTravel, which also passes the hours now) save on arrival (bSaveOnTravel); wait / sleep as before; the menu save
      needs fAutosaveEveryXMins since the last save of any kind, no combat and health above fPlayerHealthSaveOnPauseLimit (0.25).
      HOST: test_audio_ui_save_parity pins the rules; the ingame Riverwood test logs "autosave on arrival (load door)" after
      every door. HARDWARE (USB, build a3a6f3d5, bench/hardware/engine_20261221_1754_a3a6f3d5_c1_autosave): saves into the
      rotating autosave slots work on the card (slot 66 at 96.8 s, slot 67 at 186.8 s, both OK; saves_test/). The first save of
      a session serialises for 1.1 s on the game thread (a hitch), the next 92 ms: with autosaves on every load door that first
      one is felt once per session (open, perf). Not verified on HARDWARE: loading them back. The menu script's `console load`
      is only taken while the console is open (main_vita.c), and X on the start menu at 25 s loaded nothing (run
      engine_20261221_1822_a3a6f3d5_c1_autosave_load).
    - Sweep: tests/gmst_parity_test.c reads every default of the combat, magic, crime, stealth and settings tables and compares
      with Skyrim (tests/skyrim_gmst_truth.inc, 263 names): 177 checked. Fixed fPowerAttackStaminaPenalty 1 -> 2 (Skyrim.esm;
      power attacks cost (20 + weight) x 2), fWardAngleForExplosions 120 -> 90 (45 degrees each side). Checked by hand and right:
      skill use / level-up GMSTs, bow draw times, timescale 20, respawn 240 h / 720 h, fall damage, stagger, carry and the
      leveled-actor multipliers. Console: damageav / restoreav and the regen AVs (healrate ... combathealthregenmult).
    - Paks to rebuild: none.
    - Kept on purpose: fSneakAlertMod / fSneakSleepMod stay at the exe's 0.2 / -0.2 (Skyrim.esm has 0). stealth.c scores
      detection its own way; with 0 a sneaker in heavy armour 3 m before a guard in sunlight is never seen
      (test_ai_physics_stealth_crime_parity). Making the score Skyrim's (perception factor x (1 + alert x mod + combat x
      fSneakCombatMod)) is open.
    - Open: spell casting animation glitches (charge / release / dual cast clip chains in player_body.c mag_pick_clip use
      hand-tuned speed-ups such as 1.8x): not changed here; needs the behaviour graph's clip speeds and before/after pictures.
      Pre-existing failures, the same on origin/main ceb252e2: test_ingame_2_riverwood (7), test_ingame_3_whiterun (12),
      quest_50_full. test_bleak_falls_live can fail when an NPC kills the Ansilvund draugr first (flaky, order of fights).
  - Spell animations, save hitch, saves loading back (branch t3/116582ef, 2026-12-21; HOST + HARDWARE). Ground truth:
    magicbehavior.hkx (1P and 3P) and the magic clips' own data (`osk-anim dump`), no hand-tuned speeds.
    - Spells, cause: player_body.c chained the magic clips by hand (speed-ups such as 1.8x, made-up out times, a crossfade
      that restarted on every clip change), so hands snapped between charge, ready, cast and release. Now the hands follow
      Skyrim's graph: every clip at speed 1.0, the graph's out times (PreCharge 4.333, PreAimedCon 0.2997, PreWardLoop 0.2333,
      DMag* ...), blendDefault 0.2 s smoothstep, the 2-frame 0.067 s blend PreAimedCon -> AimedConcentration, cuts where the
      graph cuts, release clips to their Equipped_Event (Release 0.833, SelfRelease 1.0, DMagAimRelease 0.967,
      DMagSelfRelease 0.8), dual cast through the Dual_CastBehavior chains, ReadyLoop for MRh_AimedReadyState. The clock is
      the magic state's own. HOST (osk-sim, OSK_AUTOMAGIC=showcase / showcase3, OSK_BODY_TRACE=1): hand jumps over 5 units a
      frame 98 -> 33 in the 1P showcase; the rest are fast motion inside the clips themselves (release thrust, ward pre ->
      loop) and, in 3P, MRh_PreAimedCon's end -> MRh_AimedConcentration's start (46 units apart in the data, covered only by
      the graph's 2-frame blend; kept). HARDWARE (build 32b538a4, ~/OpenSK-Vita-shots/engine_20261221_1950_32b538a4_spells_timeout):
      firebolt ready / release / dual poses right on the Vita.
    - NPC casting animation (actor.c mcast_*): an NPC casting a spell plays MRh_PreCharge / MRh_Release (aimed) or
      MRh_SelfPreCharge / MRh_SelfRelease (self) on the right arm, release timed so SpellFire (0.167 / 0.367 s) lands on the
      cast. HOST: binds and runs (Fellglow, with a test spell patch).
    - Save hitch, cause: not the first save. Any save finished every quest still starting on the game thread
      (osk_q_start_complete_all; CR01's alias fills: 1.1 s on the Vita, WIGreeting 92 ms). Autosaves and quick saves now
      wait until no quest is starting (osk_app_save_settled, 10 s at most), and meanwhile the starts get a loading screen's
      4 ms slice. Chunk CRC is slicing-by-8. HARDWARE (build b29a9155, intro + coc into the inn + console saves): the save
      after the arrival waited for CR01 / WITavern / WIGreeting and serialised in 20.6 ms (was 1116 ms); steady saves 20.2
      to 20.8 ms, of which the quest chunk is 19.5 ms (build 3200b342: 5.6 ms of it the chunk's CRC, 84 MB/s with
      slicing-by-8; ~14 ms the VM blob). HOST: 0.4 ms, half of it the quest chunk's CRC.
    - Saves load back: Vita loadsave.txt ("latest" or a slot, then the delay; vita_usb.py `--file "loadsave.txt=latest 20"`)
      loads by itself with osk_app_load_check on: the state is serialised again and compared with the file chunk by chunk
      ("load check:" lines). osk-sim script: `load FILE`. Found and fixed with it: a script thread saved at the end of its
      function (an empty quest fragment queued, not run) was dropped on load; cart tethers saved `settled` though a load
      clears it. HOST: 7 saves (interiors, exterior, the intro cart) load back exactly. HARDWARE (build 3200b342,
      run engine_20261221_2041_3200b342_loadsave3): the newest autosave of the run before (slot 66) loaded with QUST, INVT,
      WITM, LOOT, MAGC, SKIL, PERK, STAT, ACTR, CMBT as saved, the saved cell, 0.00 units from the saved place. (That run
      used `coc` during the intro's cart ride: the player stays on the cart while in the inn; a test artefact. Its
      `coc riverwood` did nothing.)
    - Open:
      - NPC spellcasting is not wired: nothing calls osk_actors_set_combat_spells / set_combat_style /
        set_combat_event_callback, so NPC mages (Fellglow's apprentices) fight with their hands. The casting animation
        above is ready for it. Staffs have no NPC clips yet.
      - The player's projectile leaves at the button's release (magic.c RELEASE 0.22 s), not at SpellFire_Event (0.167 s
        into Release, 0.367 s into SelfRelease).
      - CR01's alias fills cost 1.3 s of game thread on the Vita (spread now, but still work); the steady save's 19.5 ms
        quest chunk (VM instances write every variable's name) could shrink with a name table in the save format.
      - test_bleak_falls_live stays flaky (arvel / Ansilvund draugr), the same on a2628523 before these changes.

  - Task C2, visual parity: forge, eye adaptation, lights, shadows, pop-in (branch t3/1819eb83, 2026-12-21; HOST + EMULATOR +
    HARDWARE). Pictures: ~/OpenSK-Vita-shots/engine_20261221_2008_d550faa8_c2_after/cmp_k1_*.png (before | after per stop),
    c2_emulator_20261221/.
    - Forge: cell_build.cpp dropped every ref whose model name contains "marker". Furniture\BlacksmithForgeMarker.nif is the whole
      Riverwood forge, and the Whiterun forges, the Skyforge, smelters, tanning racks and shackles use *marker.nif models too. Such
      models are now drawn unless osk-mesh lists them in meshes_nonrender.txt. HARDWARE: the Riverwood forge, Warmaiden's and the
      Skyforge are drawn.
    - Paks to rebuild (STAGE_FORMAT does it): world 3, world2 3, meshes 4, collision 4. For a card whose meshes differ from the
      install, scripts/build_furniture_fix.sh builds a meshes_fix.osk overlay plus world paks in the card's own payload order
      (scripts/pak_merge.py --like). The test card got world_tamriel, worlds, interiors (its own interiors plus the 30 fixed entries)
      and meshes_fix.osk; its old copies are in ~/OpenSK-Vita-card-backup-20261221-t3-1819eb83/.
    - Eye adaptation is Skyrim's adapt pass (docs/visual/SKYRIM_RENDERING.md section 8): Avg.y and Avg.x both chase the measured
      luminance at the IMGS eye adapt speed and strength, the picture is scaled by Avg.y / Avg.x. A steady scene gets 1, so nights
      and dark rooms stay as dark as Skyrim draws them. The old model pulled every steady scene 0.92..1.18 towards a reference.
    - It was hardly adapting on the Vita: osk_gfx_screen_luma only read the newest picture once the GPU had finished it, and the game
      thread almost always asked before that (HARDWARE: one luma value for a whole 20 s walk). It now reads the picture before it
      when the newest isn't finished. With that, 32 random pixels a measurement made a still view pump (+-10%, d550faa8, seen by
      the user: 0.90..1.13 with 384 reversals in 30 s of a still view); it now reads a fixed 32 x 18 grid over the whole picture.
      HARDWARE, 4af957c2: Riverwood still 1.000, a slow 180 degree pan 0.996..1.010 (at most 0.010 a frame); Helgen Keep still and
      panning 0.997..1.003; the descent from High Hrothgar at dawn 1.000..1.096, smooth.
    - Point lights no longer pop on surfaces as the camera moves (the Helgen Keep hearth):
      - lights of a room the portal pass didn't see stay candidates at a quarter score;
      - a light entering or leaving the view ramps its slot in (OskFrameView.light_set_age) instead of switching at once;
      - the scan keeps 48 lights, not 24.
      HOST: one-frame jumps over 30% of a still draw's lamp light 32 -> 2. HARDWARE cost, Helgen Keep and Whiterun at night: +0.02 ms
      mean.
    - Periodic outdoor flicker (Throat of the World, Ivarstead): the macro sun map (mountain shadows) swapped in a new map in one
      frame after each 0.6 degree sweep, moving a ridge's shadow edge by up to 75/255 at once. It now blends over 40 frames.
      HOST, dawn descent from High Hrothgar: worst one-frame texel change 75 -> 3.
    - Alpha-tested statics (ferns, plants, moss, fences, thatch) receive sun shadows at any height, as in Skyrim; only trees don't.
    - Effects with Effect_Lighting use the weather's effect lighting colour, as Skyrim's effect PS does: the Bleak Falls light beams
      and indoor mist and smoke were drawn at a fraction of their brightness.
    - Pop-in, m3: Skyrim's fade ranges (objects 10, items 11). Clutter used to vanish at ~4900 units and items at ~3000.
    - HARDWARE, all 7 standard routes, a55993ca -> d550faa8 (m3, the card's default): frame times the same except Whiterun city,
      mean 17.63 -> 17.90 ms, CPU p50 11.1 -> 12.1 ms, frames over 16.7 ms 78 -> 103 of 1441.
    - Open, the user's call:
      - m3 detail=2 (5 x 5 full-detail cells, Skyrim's uGridsToLoad 5): HARDWARE Whiterun city 103 -> 194 slow frames, Riverwood
        approach 3 -> 56. Left at 1.
      - Grass radius 864 against Skyrim's ~5000-7000 fade: grass still appears close.
      - Sun shadows reach 2350 units against Skyrim's 8000 (Ultra); a second cascade is the cost.
    - Open: the shadow map's static layer is redrawn when the sun moves (SH_SUN_STEP) and swapped in at once, a small periodic shift
      of shadow edges. Skyrim glides it over fSunShadowUpdateTime 1 s; that needs a crossfade where shadows are received. Effects
      don't take point lights (Skyrim's PLight term).
    - Tests: ctest --preset host as on main (test_ingame_2_riverwood 7, test_ingame_3_whiterun 12, quest_50_full; test_bleak_falls_live
      flaky). check_no_gl OK, test_suite --visual-host PASS.

  - NPC mages and staves (branch t3/npc-magic, 2026-12-21; HOST + HARDWARE). Contracts: docs/magic/README.md "NPC casters
    and staves". Ground truth: Skyrim.esm (NPC_ SPLO, LVSP, CSTY, CLAS, WEAP EAMT, ENCH ENIT), TESV.exe's fCombatMagic* /
    fCombatCast* / fCombatOptimalRange* defaults, the cast clips' SpellFire events.
    - NPCs cast: spell list + template + race, leveled lists at the NPC's level, the staff in hand. The combat style picks
      attacks, streams, wards, heals, armour, cloaks and summons. The spell leaves on the clip's SpellFire event (aimed 0.167,
      self 0.367, staff 0.341 s) through engine/magic, like the player's: projectiles hit the player's capsule and other
      NPCs. NPC cost base x 0.5 x (1 - sqrt(skill x 0.005)), no cast without the magicka. Casters keep to the spell's
      optimal range and walk back from a closer enemy.
    - The player's spell leaves on the same SpellFire event, not on the button's release.
    - Staves (player and NPCs) cast the ENCH from the staff's charge (WEAP EAMT, StaffFrostbite 500), never magicka and
      never a swing. The cost per cast is the ENIT cost scaled by osk_ench_charge_drain. Enchanted weapons now hold their
      EAMT charge too; quest_app reads FSUB EAMT into a small table at boot.
    - Fixed on the way: a burning tick from an NPC's spell counted as the player's (townspeople turned on the player);
      CSTY / CLAS were only opened with people on, so ingame tests had unstyled NPCs; a loaded summon lost its owner.
    - Console `placeatme FORM [N]`; routes take `console T LINE` (bench/routes/README.md).
      bench/routes_magic/plains_mages.route puts four warlocks (00045C69) on the player.
    - HOST: ctest -L fast all pass; tests/ingame_mages.cpp (scenario 5) all pass: a warlock hits the player from 900 units
      and keeps away, no cast at 0 magicka, heal 43 -> 64, ward up, a bandit hurt 35 -> 10, StaffFrostbite charge 500 -> 471
      and the bandit 35 -> 30 with magicka unchanged. plains_mages on osk-sim: 23 casts, 16-19 spell hits, CPU mean
      0.45-0.53 ms, p95 0.67-0.75 ms. Scenarios 2 and 3 fail 7 and 12 checks, the same as on the base commit.
    - HARDWARE: HARDWARE (build 678d824a, run engine_20261221_2255_678d824a_npc_magic_mages2; plains_mages with and
      without the four warlocks, 30 s each, the empty one first because placed warlocks outlive their route): the four
      cast Oakflesh, Firebolt and Flames at the player (12 casts, 8 Firebolts, 8 hits in the route's first 16 s of
      fighting). The frame stays locked: 16.68 ms mean both ways, 0 hitches, frames over 17.5 ms 3 -> 5, no missed flips
      in the window. CPU mean 6.53 -> 8.79 ms, p95 8.11 -> 10.62: actors +1.22 ms (four more bodies' AI and animation),
      gfx submit +1.00 ms (draws 252 -> 333, triangles 122k -> 161k), combat including the NPC magic +0.29 ms (p95 0.64 ->
      1.35). The warlock base 00045C69 has no stored face (Skyrim makes it at run time), so it is shown with another
      Imperial's look, the existing fallback.
    - Open:
      - The player has no staff clips; the spell-hand clips are used.
      - Back-off has no navmesh and no backward-walk clips: on rough ground casters are often cornered and stand
        (the 2 s cornered hold is [ASSUMED]).
      - The optimal range uses fCombatOptimalRangeMid (1280); the score that blends Short / Mid / Long is not known.
      - NPCs don't cast bound weapons or light, and don't look for corpses to reanimate.
      - The FSUB EAMT read at boot goes through about 2 MB once.

  - Task visual2: sun shadow steps, lit effects, eye adaptation (branch t3/visual2, 2026-12-22; HOST + HARDWARE + Skyrim LE
    measured on the Mac). Contracts: docs/env/LIGHTING.md §1.4 (eye adaptation), §3. Decided by the user, not reopened: 3 x 3
    full-detail cells, grass 864, one shadow cascade to 2350 stay below Skyrim. Hashes 028e87f7, 3392f5c3, c2652a6f are
    the builds before the rebase onto main (the same changes as 2beaa832, 25a32159, cab087ac).
    - Eye adaptation (top priority): Skyrim's adapt pass (imagespace002 0x65da) steps the adapted pair once a frame by
      max(|d| x rate, 1/256). The rates were measured in the running game with `SetHDRParam` (TESV.exe 0x535bb0) under
      SkyrimClear (IMGS speed 45, strength 5): settle up/down 0.97/0.74 s; speed 90 0.58/0.45; speed 4.5 1.73/1.26;
      strength 50 1.73/1.25; at 30 fps 1.15/0.96 (the rate is per second, the 1/256 floor per frame). Fitted law: the
      bright side (Avg.y) moves 0.3 x speed x dt of the gap, the adapted luma (Avg.x) that / strength. Checked on SkyrimFog
      (speed 20, strength 1.5), not used in the fit: settles 0.66/0.62 s, the law predicts it to 1.9 grey levels rms
      (the old code: 35). After a cell load Skyrim shows the new place already adapted after its 0.5 s fade in.
      - engine/env/env.c: that law with the IMGS of the cell (XCIM) or the weather's time of day; the tonemap's contrast
        pivot is the adapted luma, unclamped. The clamps (pivot 0.13..0.27, luma 0.02..1.5, dt 0.25) are gone. A load
        and every fade-in frame reset it to the place's own luma.
      - HARDWARE, Vita, before 028e87f7 -> after c2652a6f (bench/routes_eye, adapted luma against time):
        Riverwood Trader -> noon after the fade: a flash 0.24 -> 0.35 with exposure up to 1.155, settling over ~0.33 s
        -> steady from the first frame, exposure 1.000 (Skyrim: steady). Into Bleak Falls Barrow: steady both. Clear
        tilt up/down 1.15/0.76 -> 1.17/0.77 s (Skyrim 0.97/0.74; the route's turn takes 0.4 s, Skyrim's was instant).
        Fog tilt 2.14/1.67 -> 1.08/0.95 s (Skyrim 0.66/0.62).
      - Interiors are a little darker with the pivot unclamped: BFB beams view mean 61 -> 56, Sleeping Giant fire pit
        75 -> 69, Dragonsreach 75 -> 69 (Skyrim at about the same spots: BFB 48, SG 50).
    - Sun shadows: the static layer took a new sun direction after 0.008 (|d|_1), moving shadow ends up to 1.6 texels at
      once every ~5.5 s. Skyrim holds 0.5 degrees and glides over 1 s (fSunUpdateThreshold, fSunShadowUpdateTime). Our
      layer takes 17..25 frames to draw, so a new one starts as soon as the last is done once the sun has moved 0.0002:
      0.058 texel at most (tests/gfx_test_shadowjitter.c). bench/routes_sun: routes with the clock running.
      HARDWARE cost, for the lead to decide (bench route whiterun_market_idle_sun_rt: the densest market view standing
      still, the clock at timescale 20 in real time, 30 s): main 9c67e982 17.00 ms mean, 34 frames over 25 ms -> the sun
      commit alone 17.51 ms, 85 (two runs each; the effect commits add nothing). Standing still the layer is now redrawn
      non-stop, and that background work runs the GPU a little past the frame there: lateness grows over ~19 frames and one
      flip drops. Moving, or with the clock stopped (all standard routes), nothing changes. Steps (worst shadow move in the
      host model, market mean / frames over 25 ms): 0.0002 0.06 texel 17.53 / 87; 0.001 0.24 texel 17.56 / 90; 0.002 0.43
      texel 17.44 / 78; 0.004 0.82 texel 17.09 / 43 (two runs); old 0.008 1.57 texels 17.00 / 34.
      OSK_SHADOW_SUN_STEP (gfx_shadow_math.h) is the one knob; kept at 0.0002, 0.004 is the cheap middle.
    - Effects lit by lamps: Effect_Lighting effects, particles and spell effects take the draw's four point lights per
      vertex, 1 - saturate(d^2/r^2), no N.L, by LightingInfluence (Skyrim's effect PS), skipping lights that cast shadows
      (BFB's sun spot clipped its beams to luma 253, the game shows 151). The palette alpha is the palette's alone and the
      view falloff a smoothstep (shaders001 0x8217a, 0xc942). bench/routes_fx: sg_firepit, bfb_hall; capture tour
      bench/capture_tours/v2_fx.txt.
    - Particle fill budget rises from 11500 to ptc_px_max (120000) while frames flip on time and drops on a late flip.
    - HARDWARE, all 7 standard routes, C2 bebbac40 -> eye adaptation 3392f5c3: within noise (whiterun_city 17.91 ->
      17.88 ms, 100 -> 101 frames over 25 ms; the rest 16.68..16.75). sg_firepit 16.68 both; bfb_hall 20.30 -> 19.73 ms
      (312 -> 263 frames over 25 ms).
    - Pictures: ~/OpenSK-Vita-shots/engine_20261221_2213_028e87f7_v2_new_fx_tour2 (before the eye change) and
      engine_20261221_2321_3392f5c3_v2_eye_tour (after).
    - Open:
      - The Sleeping Giant fire pit sits at the GPU's edge, so the budget stays 11.5k..13.5k px: flames, still no smoke.
      - Bleak Falls' light pools need interior shadow-casting lights; bfb_hall is fill bound at 19.7 ms.
      - High Hrothgar's exterior not checked; the Helgen tour stop looks at a pillar.
      - The host's eye estimate (osk_env_adapt_view, no screen to measure) keeps its calibrated constants.
      - test_bleak_falls_live still fails now and then (Ansilvund combat 2), as on main.
    - Tests: ctest -L fast 116/117 (test_bleak_falls_live, above); env_test's eye adaptation: settles up 0.85 s, down
      0.85 s at 60 fps, up 1.10 s at 30 fps for speed 45 / strength 5, strength 50 slower, a reset snaps.

  - Task C5, late main quest visual parity (branch t3/6896c539, 2026-12-22; HOST + HARDWARE + Skyrim LE on the Mac).
    Places: Sky Haven Temple, Alftand (both halls), Tower of Mzark, Hall of Valor, Skuldafn (temples, exterior),
    Throat of the World, High Hrothgar courtyard, Dragonsreach porch, Sovngarde, Blackreach. Capture tour
    bench/capture_tours/c5_late_mq.txt (20 stops); Skyrim frames ~/OpenSK-Vita-shots/c5_skyrim_ref_20261222 from
    scripts/skyrim_ref.py (boots Skyrim.app into a cell, types console lines, records, cuts frames; audio off).
    - Effect lighting outdoors takes the imagespace sunlight scale and the sun's HDR knee (env.c finish_light), as the
      sun does. MEASURED in Skyrim (Sovngarde, `shp ... sun 1`): the MQSovngardeFog mist 125,149,205 -> 75,94,100,
      the statues nearly unchanged. The mist was drawn at a third of its brightness.
    - Show-sky interiors (CELL DATA 0x80) take the weather of their XCCM region and draw the sky pass behind the room
      (OskFrameView.sky_mode OSK_SKY_INDOORS): the Hall of Valor's windows showed the cream fog colour.
    - No-sky worldspaces (WRLD DATA 0x20: Blackreach, AlftandWorld, Labyrinthian, Brinewater Grotto) draw no sky and
      clear to the far fog, as interiors (osk_world_flags, OSK_SKY_NONE): Blackreach showed a grey dome (sky colours
      black + sky scale 0.35) where Skyrim shows the teal fog.
    - Precipitation follows the weather's SPGD (records:SPGD): type, gravity, size, box, density relative to the
      overcast records the constants were drawn for, never past 480 quads. BlackreachSnow floats, SovngardeClear's
      stardust (flagged pleasant) appears, SnowParticlesLite (Skuldafn) is a third as dense; the overcast rain and
      snow are unchanged.
    - Tour poses: exterior stops use absolute Z (a ~Z stop snaps before collision streams in on the Vita).
    - HARDWARE, tour means (grey 0..255; Skyrim / 6ba9a71d / ee4d2d86, the last with main's #40 too): Sovngarde mist
      93 / 41 / 78, Sovngarde arrival 68 / 56 / 73, Sovngarde hall 57 / 42 / 52, Hall of Valor 91 / 76 / 84,
      Throat of the World 86 / 99 / 94, Blackreach fungus 42 / 34 / 29 (the sky now fog-teal; the rest below),
      porch 76 / 11 / 78 and Skuldafn exterior 54 / 23 / 52 (pose fix). Pictures:
      ~/OpenSK-Vita-shots/engine_20261222_0046_6ba9a71d_c5_base_tour, engine_20261222_0158_ee4d2d86_c5_sky_tour.
    - HARDWARE, all 7 standard routes, 6ba9a71d -> ee4d2d86: no change (whiterun_city 17.92 -> 17.85 ms, 101 -> 97
      frames over 25 ms; the rest 16.68..16.77 both). Tour stops in show-sky rooms the same (Hall of Valor 30.2 ->
      30.4 ms, Sky Haven hall 29.5 -> 29.3 ms).
    - Open:
      - Sovngarde's sky: the weather MODL (meshes/sky/sovngardesky.nif, the stars and aurora; also every aurora
        weather) is not converted; the Vita shows SovngardeDark's day dome and clouds.
      - Alftand's ice walls are multi-layer parallax (shader type 11: inner layer tex6 IceCaveWall02, tint tex7): only
        the pale outer layer is drawn. Needs a material slot, a shader variant and a mesh pak rebuild.
      - Blackreach is still flatter than Skyrim (fungus 29 vs 42): the giant mushrooms' light pools and glow.
      - High Hrothgar courtyard: a white seam along the decal strip of RockPileL03Snow_HeavySN (shape :8, alpha
        tested, vertex alpha 0.08..1, SnowRocks01 swap); cause not found (depth bias -2/-4 suspected).
      - Interior mist: Skuldafn temple 37 (Skyrim) vs 50, Animonculory steam white where Skyrim's is green. Skyrim's
        indoor Effect_Lighting colour is probably not 1; not measured.
      - SPGD textures (FXRaindrops, FXSnowSoftSub, IceShards01) are in no pak: rain draws streaks, the rest dots.
    - Tests: ctest -L fast 116/117 (test_bleak_falls_live, flaky as on main: other stages each run, passes alone).

  - Perf Phase 1: merged intro (t3/e1e5dcb0) + world/MQ (t3/47d47d01) perf branches onto main (branch t3/2ab291bd, 2026-12-21;
    HOST + HARDWARE).
    - Combined shadowed omni litnm_pl2/spec_pl1 PA<=16 packing (OSK_PL2_PACKFOG) with zero-sun interior twins (OSK_NO_SUN),
      exp2 specular trim, IO-thread occluder builds, inst_max_tris 2048, quest AI scan slicing, async armor streaming, and
      decoupled draw_culled. Preserved all C2 visual fixes on main (eye adaptation, lamp-pop, sun-map blend, foliage shadows,
      Skyrim fade ranges).
    - Visual regression caught & fixed (ae9d5205): restored normalize(n) for OSK_SPEC (dropping it dimmed stone/wood specular
      highlights by ~5% on sky_haven_wall/dragonsreach_hall); verified 100% static-geometry specular parity on Vita hardware
      (5x diff composites pitch black, SSIM 0.986-0.987 vs main bebbac40) and 8/8 PASS (PSNR 99.0 dB) on visual_test.py --mode host.
    - Merge fix (a7a4ea8c): restored draw_culled ragdoll throttling in actor.c after d54107d9 decoupled draw_culled from visible.
    - HARDWARE (960x544 m3, T-RT ON, main bebbac40 vs merged ae9d5205 / live intro 205761ce vs a7a4ea8c):
      - riverwood_approach:            avg 16.77 -> 16.72 ms, p99 21.67 -> 20.09, 1%-low 25.28 -> 24.34, >16.7ms 615 -> 526/1321, cpu 10.37 -> 8.46
      - riverwood_bridge_idle:         avg 16.68 -> 16.68 ms, p99 17.20 -> 17.04, 1%-low 17.82 -> 17.58, >16.7ms 817 -> 649/1801, cpu 10.62 -> 9.33
      - riverwood_interior:            avg 16.68 -> 16.68 ms, p99 16.85 -> 16.84, 1%-low 17.18 -> 17.27, >16.7ms 229 -> 237/947,  cpu 5.50 -> 5.01
      - riverwood_walk:                avg 16.74 -> 16.76 ms, p99 20.23 -> 19.05, 1%-low 25.65 -> 25.87, >16.7ms 387 -> 345/866,  cpu 9.71 -> 7.59
      - riverwood_whiterun_flythrough: avg 16.76 -> 16.75 ms, p99 21.46 -> 20.35, 1%-low 26.21 -> 23.99, >16.7ms 753 -> 696/1621, cpu 11.34 -> 9.44
      - whiterun_city:                 avg 17.86 -> 17.05 ms, p99 33.69 -> 33.25, 1%-low 34.65 -> 33.61, >16.7ms 740 -> 633/1441 (>25ms 100 -> 31), cpu 12.29 -> 10.76
      - whiterun_plains_vista:         avg 16.68 -> 16.68 ms, p99 17.13 -> 16.83, 1%-low 17.63 -> 16.97, >16.7ms 468 -> 388/1201, cpu 5.82 -> 5.09
      - helgen_post_cutscene:          avg 16.88 -> 16.73 ms, p99 24.80 -> 19.20, 1%-low 33.20 -> 23.31, >16.7ms 751 -> 621/1681 (>25ms 17 -> 5), cpu 9.65 -> 7.90
      - helgen_keep_escape:            avg 17.41 -> 17.25 ms, p99 33.38 -> 33.37, 1%-low 34.49 -> 33.79, >16.7ms 485 -> 462/1561 (>25ms 66 -> 53), cpu 7.82 -> 6.94
      - MQ101 live intro cutscene:     avg 17.34 -> 17.29 ms, p95 18.68 -> 17.90, p99 33.32 -> 33.31, 1%-low 33.76 -> 33.49, >16.7ms 9041 -> 7896/18689, >25ms 716 -> 676, max 58.5 -> 36.4
      - MQ101 live intro post:         avg 17.06 -> 16.94 ms, p95 17.56 -> 17.07, p99 33.20 -> 33.20, 1%-low 36.49 -> 33.94, >16.7ms 8562 -> 7453/18924, >25ms 382 -> 291, max 149.8 -> 110.1
      - 11-pose GPU matrix (baseline): karthspire_camp 33.38 -> 26.90 ms (-6.48), blue_palace_hall 31.13 -> 26.93 (-4.20),
        sovngarde_valley 19.28 -> 15.07 (-4.21), solitude_plaza 20.09 -> 17.06 (-3.03), high_hrothgar_hall 24.18 -> 22.00 (-2.18),
        whiterun_overlook 25.14 -> 23.06 (-2.08), bleak_falls_hall 19.36 -> 17.73 (-1.63), dragonsreach_hall 18.25 -> 16.64 (-1.61).

  - Perf Phase 2: hotspot elimination across CPU, IO, shaders, shadows, and streaming, merged with origin/main (#39, #40, #41)
    (branch t3/2ab291bd, 2026-12-22; HOST + HARDWARE, build e0cac0bc).
    - Key changes (3e50fefe..15966a1b; 0 visual reductions, 960x544 m3, 3x3 cells, grass 864, shadow 2350):
      - IO & streaming: pinned IO thread to Core 2 so it never preempts render thread (3e50fefe); offloaded btr/skin scan,
        skin VB copy, lodsnow/atsolid patching to IO thread; staged large mesh hooks; exact reverse-dep texture rebind and
        stalled texture upgrade cooldown + smoothed downgrades; deferred cell_ready/parse_cell to pre-sync world update.
      - Shaders & GPU: 2-wide USSE2 SIMD point-light pairs (half2/float2); object-space omni point lights via uDraw + uPL
        (FMA layout); packed fog into nosh/nosun litnm PL shaders; half2 osk_shadow_box; binary-search shader blob lookup;
        cached terrain_program; skipped unused non-fast_frag prewarm twins (2008/2048 programs, 0 lazy creations).
      - World, allocator, shadows, script: O(1) segregated GfxRange free lists; incremental enable evaluation; O(1) cell_ready
        item/record lookups; dropped redundant sunmap rebuilds on cell load/unload; paced shadow tile bursts (SH_LIT_A_FRAME=1,
        SH_RAW_DRAWS=10/SH_RAW_TRIS=3000, incremental mover_scene 2 slots); script VM deadline check after native calls.
      - Merged origin/main #39 (NPC mages), #40 (visual2: eye adaptation, SH_SUN_STEP=0.004, Effect_Lighting point lights +
        effect2_add_pl_v / particle2_add_pl_v twins, dynamic particle fill budget), #41 (C5 late MQ visual parity); fixed
        missing <cmath> in tests/asset_resource_test.cpp for Windows CI.
    - HARDWARE (960x544 m3, T-RT ON, origin/main bebbac40 vs e0cac0bc; total >25ms misses 198 -> 20 / 12,439 frames, -90%):
      - riverwood_approach:            avg 16.77 -> 16.70 ms, p99 21.67 -> 17.42, 1%-low 25.28 -> 18.77, >16.7ms 615 -> 547/1321 (>25ms 5 -> 1), cpu 10.37 -> 7.45
      - riverwood_bridge_idle:         avg 16.68 -> 16.68 ms, p99 17.20 -> 16.97, 1%-low 17.82 -> 17.34, >16.7ms 817 -> 590/1801 (>25ms 0 -> 0), cpu 10.62 -> 9.37
      - riverwood_interior:            avg 16.68 -> 16.68 ms, p99 16.85 -> 16.80, 1%-low 17.18 -> 16.88, >16.7ms 229 -> 232/947  (>25ms 0 -> 0), cpu 5.50 -> 5.11
      - riverwood_walk:                avg 16.74 -> 16.72 ms, p99 20.23 -> 17.17, 1%-low 25.65 -> 20.99, >16.7ms 387 -> 320/865  (>25ms 3 -> 2), cpu 9.71 -> 7.45
      - riverwood_whiterun_flythrough: avg 16.76 -> 16.72 ms, p99 21.46 -> 17.52, 1%-low 26.21 -> 21.39, >16.7ms 753 -> 642/1621 (>25ms 7 -> 4), cpu 11.34 -> 7.78
      - whiterun_city:                 avg 17.86 -> 16.72 ms, p99 33.69 -> 17.44, 1%-low 34.65 -> 21.32, >16.7ms 740 -> 504/1441 (>25ms 100 -> 3), cpu 12.29 -> 9.57
      - whiterun_plains_vista:         avg 16.68 -> 16.68 ms, p99 17.13 -> 16.81, 1%-low 17.63 -> 16.83, >16.7ms 468 -> 382/1201 (>25ms 0 -> 0), cpu 5.82 -> 4.79
      - helgen_post_cutscene:          avg 16.88 -> 16.68 ms, p99 24.80 -> 17.29, 1%-low 33.20 -> 17.66, >16.7ms 751 -> 650/1681 (>25ms 17 -> 0), cpu 9.65 -> 7.55
      - helgen_keep_escape:            avg 17.41 -> 16.79 ms, p99 33.38 -> 17.12, 1%-low 34.49 -> 27.56, >16.7ms 485 -> 415/1561 (>25ms 66 -> 10), cpu 7.82 -> 6.39
      - MQ101 live intro cutscene:     avg 17.34 -> 17.02 ms, p95 18.68 -> 16.90, p99 33.32 -> 33.30, 1%-low 33.76 -> 33.43, >16.7ms 9041/18689 -> 7639/18971, >25ms 716 -> 386 (-46%), max 58.5 -> 35.1
      - MQ101 live intro post:         avg 17.06 -> 16.76 ms, p95 17.56 -> 16.90, p99 33.20 -> 17.30, 1%-low 36.49 -> 25.22, >16.7ms 8562/18924 -> 7764/19853, >25ms 382 -> 88 (-77%), max 149.8 -> 105.8
      - 6-pose GPU matrix (baseline, governor OFF, main bebbac40 -> e0cac0bc): riverwood_village 18.59 -> 15.95 ms (-2.64),
        whiterun_overlook 25.14 -> 21.61 (-3.54), solitude_plaza 20.09 -> 16.09 (-4.00), sky_haven_wall 19.13 -> 15.63 (-3.50),
        blue_palace_hall 31.13 -> 23.88 (-7.25), dragonsreach_hall 18.25 -> 14.02 (-4.23).
    - Visual & test parity: pre-PR#40 shader parity verified on Vita hardware (p2_opt10_vis6 vs bebbac40: RGB mean diff 0.0..0.4
      across all 6 poses); post-merge inherits PR #40/#41 visual parity identically. HOST: ctest -L fast 117/117 PASS,
      visual_test.py --mode host 8/8 PASS (PSNR 99.0 dB), check_no_gl OK, quest_50 / stream_readiness_real / sync_io_real /
      test_ingame_1_barrow / test_ingame_4_lines / test_ingame_5_mages PASS; Windows CI build-and-test + installer PASS.

  - Task C6, late main quest visual parity, part 2: C5's open items (branch t3/cad45a32, 2026-12-22; HOST + HARDWARE +
    Skyrim LE on the Mac). Each against Skyrim (scripts/skyrim_ref.py) and on the Vita; capture tour
    bench/capture_tours/c6_sky.txt (Sovngarde, aurora night, Skuldafn, Blackreach spores, Riverwood snow and storm).
    - Weather sky models (WTHR MODL): skyfx.osk (env stage v2: osk-sky --statics, osk-mesh on its list, merged with the
      textures; osk/sky.h sky/statics.bin) holds the 16 aurora weathers' models and Sovngarde's sky
      (sovngardesky.nif: its stars and aurora). Drawn after the clouds at the far plane, unfogged, untinted; an
      "always show" weather (DATA 0x10, Sovngarde) day and night, the others at night only. MEASURED in Skyrim: no
      aurora at 19:00, 19:30 or 05:00, full from 20:00 to 04:30 (ramps 19.5..20.0, 4.5..5.0). HARDWARE: aurora night
      41,34,22 vs Skyrim 45,41,28; Sovngarde sky mean 98 vs Skyrim 82 (its fog/sky row 101 vs 112).
    - Indoor effect lighting (no show sky) is the cell's directional colour, was 1 (env.c). MEASURED, Skuldafn temple
      mist (two samples): Skyrim 67,62,54 / 81,74,63, C5 123,115,104 / 129,120,105, C6 80,76,65 / 80,74,62. The
      Animonculory steam is green as in Skyrim (top 3 %: Skyrim 214,233,189, C6 203,230,192).
    - Precipitation: the SPGD textures are in skyfx.osk; flakes draw a cell of the sub-texture grid, turning
      (precip_tex_v/f), in Skyrim's box (SnowParticlesMed 740, was 1400) centred 0.35 boxes ahead of the eye, at most
      960 flakes (rain 480), lit by the effect lighting row (Blackreach's spores teal, were black). Rain keeps the
      plain streak: FXRaindrops' one-texel streaks would cost ~14x the fill. HARDWARE GPU matrix, Riverwood in
      SkyrimOvercastSnow: 21.56 -> 21.67 ms (main -> C6; clear weather 21.42).
    - Tour means (grey; Skyrim / C5 ee4d2d86 / C6): Alftand Animonculory 66.6 / 67.8 / 61.2, Skuldafn temple 36.8 /
      49.9 / 42.8, Skuldafn temple 2 25.6 / 27.8 / 26.6, High Hrothgar courtyard 87.2 / 87.6 / 87.6.
    - Multi-layer parallax (shader type 11: ice cave walls, glaciers, frozen ground, Windhelm / Riften windows; 501
      shapes, all with SLSF2 bit 24): implemented, OPT-IN. mesh.h v1.11 OSK_MAT_LAYER_PARALLAX (layout unchanged;
      osk-mesh --layer-parallax), litnm_spec(_pl2)_mlp(_nosh)_f (formula: Community Shaders' reconstruction, view
      vector from the specular half vector), game file ux0:data/opensk/gfx_mlp_on; scripts/build_mlp_fix.sh patches a
      data folder or card (220 models, 303 materials, 2 new inner textures). Not on by default because HARDWARE GPU
      matrix, Alftand (cell 152C3): ruins 16.04 -> 21.71 ms, wall 14.61 -> 20.63 ms, and it looked further from
      Skyrim: mean Skyrim 46,76,86, off 44,71,79, on 37,61,68 (left wall 55,96,113 / 52,92,105 / 40,73,86), with a
      straight edge where two shapes meet. IceCaveWall01's alpha is 0..8, so the darker inner IceCaveWall02 fills the
      wall. Skyrim's bright speckle there is probably its env map (ShinyDull_e x normal-map gloss), which statics
      don't draw. Without gfx_mlp_on the walls draw as before (outer layer); converted data is unchanged.
    - High Hrothgar courtyard seam (C5 suspected the RockPileL03Snow_HeavySN decal): it is the terrain. HARDWARE debug
      flags: skipping blended draws, LOD, alpha-tested draws (the decal) or normal maps, or no discard, leaves it; skip terrain (0x2) takes it away
      with the ground; unlit (0x2000), one terrain layer (0x10000, now on terrain2..4 too) or shadow_quality 0 remove
      it. So: a thin sun-lit band along the terrain crest in the real-time sun shadow (the slope below is shadowed;
      without shadows all of it is lit white). C5's Skyrim frame is from another camera height; a matched Skyrim frame
      is needed before calling it wrong. Not changed.
    - Blackreach (pose 9607 8076 1186 yaw 185, world 1EE62): mean Skyrim 8,55,54, Vita 4,41,41; grey percentiles
      p10/25/50/75/90/99 Skyrim 7/10/31/71/87/125, Vita 6/8/24/54/58/71. Hue matches since C5 (teal fog). Missing:
      the lit ground in front (green-yellow cobbles, the mushrooms' light pools), the bright caps and their bloom haze
      (BlackreachImagespace bloom threshold 0.3 scale 2; the engine has no bloom), more fog on the far obelisk. Not
      changed.
    - HARDWARE, all 7 standard routes, 4e009f58 -> C6 (avg ms, hitches): riverwood_approach 16.73 -> 16.75 (3 -> 3),
      bridge_idle 16.68 -> 16.68, interior 16.68 -> 16.68, walk 16.76 -> 16.76 (4 -> 4), riverwood_whiterun_flythrough
      16.75 -> 16.75 (5 -> 5), whiterun_city 17.92 -> 17.89 (106 -> 100), whiterun_plains_vista 16.68 -> 16.68.
      Same memory card data both runs (the card's meshes_fix.osk; skyfx.osk mounted only by C6). After merging main
      (#38, perf): main 729af8af -> 13d7176d, every route within 0.01 ms (16.68..16.73 ms both, whiterun_city 16.73
      both, 4 -> 4 hitches; riverwood_approach 1 -> 2).
    - Tools: osk-nifdump prints multi-layer parallax parameters.
    - Open:
      - Snow is still about a third as dense as Skyrim's near the camera (Riverwood, SkyrimOvercastSnow).
      - Sovngarde's sky a little brighter than Skyrim's (98 vs 82).
      - Multi-layer parallax: too dark and too costly as drawn (above); env maps on statics (ice sparkle) missing.
      - Blackreach light pools and bloom; High Hrothgar seam needs a matched Skyrim frame (above).
      - Alftand Animonculory mean 61 vs Skyrim 67 (C5 68): darker than before; not investigated (the steam's colour
        now matches; Skuldafn's mist moved from 50 to 43 against Skyrim's 37).
    - Tests: ctest -L fast 116/117 (test_bleak_falls_live, flaky as on main).

- **Release candidate for 1.0, lead/rc2 (2026-12-22).** Merges the open PRs from #50 on into lead/1.0's state, plus the lead's own fixes:
    - Static collision: a piece the 6 MB heap has no hole for gets a block of its own (`SCOL_OWN_MAX` 4 MB in all). Before, Sky Haven
      Temple and Solitude could load without a floor after hours of play: the arrival ran into the 20 s limit. `OSK_SCOL_KB` shrinks the
      heap on the computer to test it.
    - Test player: takes the main quest's own lines first; leaves alone a bystander who cannot die (Tonilia, Vex) and a door that only
      opens from the other side.
    - Magic menu: summoned creatures are among the active effects.
    - HOST, four full main quest runs from Helgen to MQ305 (74ca06b2): all complete, 0 forced stages,
      16,949 to 18,324 s of game time. Fast tests 122 of 122.
    - Data: ~/OpenSK-Vita-data-v12. Against v10 the card needs atsolid, magicfx, magicfx_tex, meshes, particles, particles_tex, quest_ai,
      soundscape, voices_generic and voices_quests (new): 3.1 GB to copy, 1.55 GB more on the card.
    - Known and left for 1.1: story manager gaps, faction relations of allied soldiers, brawls, perks and lockpicking details, other
      languages in the menus, the forge's high flames, effect shaders.

