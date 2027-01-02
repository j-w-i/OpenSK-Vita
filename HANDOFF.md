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
- Vita app: `_newlib_heap_size_user` = 200 MiB (160 was full from the start with all three add-ons; the 25-place tour leaves 33 MB; app init failed at the platform's 16 MiB default).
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
    - Data then: ~/OpenSK-Vita-data-v12. Against v10 the card needs atsolid, magicfx, magicfx_tex, meshes, particles, particles_tex, quest_ai,
      soundscape, voices_generic and voices_quests (new): 3.1 GB to copy, 1.55 GB more on the card.
    - Known and left for 1.1: story manager gaps, faction relations of allied soldiers, brawls, perks and lockpicking details, other
      languages in the menus, the forge's high flames, effect shaders.
    - Later that day (#68 to #100, #92, and the lead's own):
      - Test of the whole main quest in a minute or two: `scripts/mq_chapters.py`, 17 chapters side by side from saves; what the test
        player could not pass by himself is listed ("carried", "triggered from afar", "past a door"). Look at each once with `OSK_REACH`
        (host/reach.h: could a person walk there). Two dead ends were hidden behind such carries: Whiterun's main gate (the guard went back
        into the city before he spoke, `q3_ref_position`) and Skuldafn (the portal's marker hangs 280 over its floor and counted as down
        in the valley, `region_at`: the marker did not lead into the temple, and the run had only ever gone through it backwards).
      - Renderer check on the computer: `scripts/`, preset host-gxm (osk-sim-gxm), engine/gfx/gxmcheck. One known finding stays: a vertex
        program may read the sun map one update late.
      - Vita, fast forward: ffwd.txt N with bot.txt mq, loadsave.txt, intro.txt (game seconds). N - 1 of N steps are not drawn
        (`osk_app_undrawn`, `osk_world_unseen`); osk-sim OSK_FFWD=N does the same.
      - Converters: meshes 6 and world2 4 (hanging cloth takes the node pose at the start of its animation: Dragonsreach's long banners;
        uv half range), navmesh 2, questai 7, doors 6.
      - The frame governor brings detail back within seconds (gov_quick.txt 0 = as before); large meshes and bodies are cut at the edge of
        the view and of the sun map's tile (mesh_runs.txt 0 = off).
      - Tails of Khajiit and Argonians play their own clips (stage `tails`, tails.osk, #102).
      - Data: ~/OpenSK-Vita-data-v15.
      - HARDWARE, 1a361000 (16:56): the whole main quest from a new game, ffwd 32: MAIN QUEST COMPLETE after 20,394 s of game in 85 minutes,
        0 forced stages, 75 travels, 5 fight assists, no crash, no error line. Skuldafn from its front door, Whiterun's gate by its guard.
        Watching it the owner saw nobody sit at the peace council: a directive now names the seat (`OskActorDirective.seat`).
      - A player wedged between things is freed (`osk_player_caught` / `osk_player_free`); "player: does not move" in the log says what holds him.
      - Spotlights indoors shine where they point (OskFrameView.light_set_dir, OSK_F_POINT_LIGHT_DIR, gfx_lightset.h osk_lamp_beam):
        slanted ones shone all round before (the Reeking Cave's white walls). The beam is the X axis of the reference's matrix; from the
        lamp's own place along it, Skyrim LE shows the round pool in the middle of the picture, and its brightness from the middle
        to the edge is ours (soft edge: a^2, sharp: a (2 - a)). Of 36 slanted ones 26 have their beam now. Left all round: the 5 wider
        than 110 degrees (15.5 -> 16.5 ms of GPU time at Helgen Keep's fire) and the 5 outdoors.
      - Open: the four red lamps of the summit's vision (MQ206LightRedRim). Alone in Skyrim LE, 001037E0 lights the snow all round up to
        its radius although its record says 52 degrees; the other three keep to their beams. With all four beams the snow here was
        nearly grey, so outdoors nothing changed. The red snow is in the original too, there with more grey mist around it.
      - For 1.1, ice in the ice caves: Skyrim lays a layer of ice over floors, walls and ledges (material object IceShader01, 0002BD1D;
        757 statics, 9,272 placed in 55 interiors, the Reeking Cave ThalmorEmbassy05 among them). `osk-snow` leaves it out on purpose:
        it takes only materials with one plain colour, and this one has its own model with textures (Dungeons\Caves\Green\IceShader.nif).
        Without it these caves show bare rock and gravel. Its angles are 90 to 120 degrees, so it also reaches upright walls.
      - For 1.1, #101 (walls change between per-pixel and per-vertex light four times quicker): no gain left to measure on the
        candidate, 18 / 22 / 16 late frames of 960 in Solitude without it, 20 / 19 / 13 with it.
      - Seats (18dba7e7): chairs and benches with NIF markers put the root at marker z - 34 (`furn_seat`, `SEAT_UP`); markers at floor
        level are no seats. HARDWARE: the peace council sits at table height.
      - Saves: `QRuntimeSave.ai_driven` keeps Game.SetPlayerAIDriven (1 off, 2 on, 0 an older save: `osk_q_scene_moves_player` decides).
        MQ101 asks for an autosave during the roll call (stage 70), where the player has a package of their own; loaded, it waited for them
        for ever. A load also hands the locked controls to the app, which kept those of the game before it. Seven saves from stage 54
        to 70, old and new, and one made with v0.6.0 play on out of Helgen.
      - Test of the saves: `scripts/mq_chapters.py --mid 40` saves every 40 s of game through the main quest (where a player could save),
        loads each and plays it to the end of its chapter. It found:
        - A load told the scripts the player had just arrived, and until then that he was nowhere. MQ301's timer (is he still at Dragonsreach?)
          sent Odahviing away, trap and all. `player_location` is now set in the load itself, before any script runs, with no arrival event.
        - Autosaves in the middle of a conversation: what an answer sets off comes after its last line, and a load does not go on talking
          (11 of 476 stood still). `osk_app_saves_frame` waits until the conversation is over.
        - Somebody a quest has walk or stand here was on their daily schedule for the frame between being loaded and the quest's directive,
          and could "go home" in it: Delphine after the dragon at Kynesgrove, loaded where no ground was, went to her inn, was loaded again,
          and so on for good (MQ106 150). `osk_actors_set_held_fn`: the schedule takes nobody away whom a quest has here. Saves made in that
          state recover.
        - Solitude's automatic door to the docks (00052551) lies at the foot of the windmill's stairs, 610 units below the landing one comes
          out on, and the way onto the market leads over it. `door_auto` also took it from the landing: who came up from the docks and walked
          on was sent straight back. An auto door now reaches from its arrival floor only when that is less than 420 units off its origin.
        - A save holds the location the quests were last told the player is in (LOCN `told`). Saved in the moment before they hear of an arrival
          (MQ302 40 at High Hrothgar's door), it is told after the load; without it the quest stood still. Saves before 1.0 lack it: silent.
        - Delphine (MQ106 150) walked to where the dragon came down; the body slides on for up to 1400 units, and its soul scene waits until
          the player is within 1024 of it. `body_moved`: who has travelled to a body goes after it. The test player goes to the body too.
        - A dragon's body gets more friction from its second second on (`OskRagdoll.grip`): with a body's 0.387 it slid down Kynesgrove's
          slope for 20 s, up to 4000 units, to where neither Delphine nor the player could get at it.
        - Dragons go through no door into an interior (`move_step`): Paarthurnax, about to greet the player (MQ301 10), followed them from the
          Throat of the World into High Hrothgar and flew about in its hall.
      - HARDWARE, 20ec3acf: picture tour, 17 speed routes (59.5 fps, 1.7% late), the start up to the race menu, a v0.6.0 save, the forge.

## 1.1: loading and dying as in Skyrim (2026-12-23)
Reported by the user: "progress stays but also doesn't" after dying. Loading in a running game was not the same as a clean load:
- The HUD's waiting quest updates, messages, hints and markers of the lost life came after the load (`qg_presentation_reset`).
- The scripts of the place the player is in (gates, levers, puzzles, map flags) got OnLoad / OnCellLoad / OnCellAttach only if
  the last load was in another place: the autosave at a door is made before that pass is through, and dying in the same place
  dropped the rest (`osk_q_ai_reset` clears `cl_cell`, and `g_fx.loaded` for the FX* scripts outdoors). In
  Bleak Falls Barrow 44 of 648 scripted things stayed asleep in 1.0 (very likely issue #28); `g_carriage` had the same fault
  for puzzles, barred doors and carts outdoors.
- Health, magicka and stamina: the saved maximum has race, equipment, blessings and diseases in it, and they were added again at
  every start (High Elf magicka 150, 200, 250) or left out when loading in a running game. The maximum is now 100 + 10 a level-up
  + what applies now (`vitals_load`). CMBT version 3 saves it without that part, so a script's or the console's permanent change
  stays; older saves are repaired on loading. `die.txt` (docs/VITA_AUTOMATION.md) dies and reloads on the Vita by itself.
- Gone at a load now: arrows and spells in flight, timed effects counted twice, looks and spells of people made at run time (their
  ids are given out again), who killed whom last, doors in mid-swing, a door a script held, an open loot request.
- Issue #28 is this fault: entering the barrow, dying and loading, 1.0 leaves its pillars and lever dead (150 s, no part of the
  puzzle answers); now they are solved by looking and CROSS, after a clean load and after dying (osk-sim script step `solve SECONDS`).
- A door right beside the player is offered only when he faces it (45 degrees to either side): after coming in or loading at a
  door the prompt "Open Skyrim" stood there wherever he looked, and CROSS took him out again (`osk_world_pick_door`).
- Real Vita, build 518db56b: 5 deaths (Helgen Keep, the horn's barrow chapter), 5 loads of the last autosave; stage, markers and
  all three bars right each time.
- Saves are named after the place ("Helgen Keep"), "Skyrim" in the wilds; it was "INTERIOR 0005DE24".

`scripts/check_reload.py SAVE...` plays each save, dies, loads it and compares with a clean load (journal, markers, values,
things, quests, references); 1.0 fails it on every save tried. `scripts/load_leaks.py` names leftover variables after a load.
With `--fast` osk-sim no longer counts loading time as script time (a minute of play was mostly a door's load).
Test player: a foe he could not reach is fought again once he is near (MQ201 stage 222 stood still, 6 of 6 loads).

## 1.1: blows, hands and bound weapons (2026-12-23)
Reported: hammering R did damage whatever the animation did; two-handed sword and a spell in the other hand at once.
- The next blow could start 0.12 s after the last one hit. It now starts when the clip's own attack window opens
  (AttackWinStart*), as in Skyrim; pressed earlier it waits for it. One-handed: 15 to 17 blows in 10 s of hammering
  (`tests/game_player_combat.c`).
- The greatsword's and battleaxe's first blows hit at 0.2 s, not 0.533: the converter counted their events from a cropped start.
  `osk_fix_swing_times` (engine/game/swing_times.h) puts them right in the loaded clip, so old data works too; people use their own values.
- Elemental Fury's speed was multiplied onto itself every frame. A bash took no time and trained the weapon's skill: it is an
  action now, hits at its own time and trains Block. Worn armour trains on the damage before armour, not after.
- One thing a hand: a spell sends the weapon in its hand away, a weapon the spell, a two-handed weapon or bow both.
- Bound Sword, Battleaxe and Bow did nothing but a message. The weapon is now in the hand that cast it (both hands: two swords),
  the bow with 100 bound arrows; it goes after its time, when put away, or when something else is taken, and the last one cast
  replaces the others (`items_bound_tick`). Saved and loaded with it in hand it is still there.
- osk-sim script steps: `mash SECONDS [buttons]`, `keep SECONDS buttons`, `spell HAND SPEL`, `equip FORM [hand]`, `hands`.

## 1.1: levers, chains, lids and drawers (2026-12-23)
Reported: Helgen's bridge lever turned block and all; pulling a chain moved nothing. It was a class of bugs.
- A Havok graph moved the whole placed model. `doors.osk` now has the moving pieces of those that keep a still part (levers, Dwemer
  button, bow trap, catapult): table `PHVC`, the piece's real way from the .hkx clip, a mesh and a collision each (`tools/oskc/prop_parts.cpp`).
  Times, sounds and events stay in `engine/world/world_prop_havok.h`; `osk_prop_havok_parts` joins the two.
- Models whose own NIF clips move only some nodes (chest lids, drawers, cupboard doors, urn tops, Whiterun's drawbridge) lost that:
  table `PNOD`. Containers now open when used and close when their screen does, with the game's sounds (`CSND`: CONT SNAM/QNAM).
- Chains that are furniture (Helgen's keep) play "Pull" when the player uses them.
- Not done: things that idle in a loop (banners, pistons), bellows, graphs without a row (oil lamp traps, dwarven sphere ports, spits), a
  chain or lever used by somebody else than the player.
- Scripted steps are the same on the simulator and the Vita now: `engine/app/app_script.h` (`script.txt` replaces `menu_script.txt`).
- Old data goes on working as before; converters run the doors stage again (format 7).

## 1.1: standing stones, word walls and what else a clip lights (2026-12-23)
Reported: a standing stone's effect does not show. Its clip moves nothing, it drives shader values (glow, opacity, texture offset) and
shows shapes; of a named clip only the nodes' movement was converted.
- `PNOD` of `doors.osk` has parts for one clip each (`OskRecPropPart.clip`): the shapes that clip lights, shows or hides, with its shader
  animation; what no clip touches is there once for all (`prop_glows`, tools/oskc/prop_parts.cpp). Their materials run on the clip's own clock
  (`osk_art_clock`), not the world's; the look before stays until the next one is loaded.
- Scripts do not name clips but events ("Dark1Wild", "PlayAnim01"), and the model's behaviour graph says which clip that is and what follows it.
  New table `PGRF`: 54 graphs, 281 bases, each as flat states {clip, sound, start, event -> state} (`tools/oskc/prop_graph.cpp`,
  `engine/app/prop_graph.h`). Sounds of a state are played (the stone's OBJGuardianStoneLPM). Back at its start a thing is as it was placed.
- Placed models rest in the clip their graph starts with, and those running beside it (`placed_clips`): the converter had guessed by
  name, so word walls stood in "Dark1" and stones in "AnimPlay". 76 models of 13120 changed (meshes stage, format 7).
- Real Vita: the stone's beam and carvings for 14.8 s, then dark; the wall's word glows, the scene darkens on the way there, the word is learnt, the
  glow fades over 19 s. Script step for tests: `go [in] WORLD-OR-CELL X Y Z H`.
- Not done: the astrolabe hub (Tower of Mzark) has six beams as machines side by side that one event starts; only the first is shown.

## 1.1: bows and staffs, carrying, field of view, dark places (2026-12-23)
- Bows, staffs: docs/combat/README.md and docs/magic/README.md. Real Vita 26b68d2c: drawing, holding, loosing and letting down in both
  views, staffs in either hand, bound bow, sword and battleaxe. Not looked at there yet: sneaking with a bow, the quiver emptying, Eagle Eye.
- Carrying (`engine/app/app_grab.inc.h`, `engine/game/pull.h`, numbers from TESV.exe and Skyrim.esm): CROSS let go within 0.2 s takes or
  searches; held, a loose thing comes up and follows the crosshair, a body is dragged by the limb he holds. More than 50 of weight: at a
  walk. Telekinesis holds its thing the same way. The pull on a body counts its whole weight, not the limb's: with that alone the
  ground's friction won. In-game scenario 14.
- Settings, display: "Field of View" 65 to 100. Until it is moved, the console's `fov` and Skyrim.ini count.
- Word walls went black: the brightness the contrast turns about is measured from the finished pictures, turned back through the grade
  (`engine/gfx/gfx_luma.h`), and a point pushed to black counted as the brightest it could have been. At the wall's contrast of 3 that is above
  the pivot itself, so the pivot rose until all was black. It counts as half now. Every place of high contrast was a little too dark for it.
- God mode makes spells free. Script steps `hold`, `near @` (the nearest person, alive or dead).
- Data for test runs: `scripts/ingame_parity_test.py --data ~/OpenSK-Vita-data-v16`; ~/OpenSK-Vita-data has no physics.osk (loose things stay put).

**Particles by the program's own rules (effects v7, ui v4; `osk/particles.h`).** Gravity is 1.6 x the file's strength, turbulence
500 x, drag works along its axis and only as far as its range, bombs push from a point, an axis or a plane with their own fall-off.
A strip leaves a point every 1/60 s and lives on after its particle. What a model's clips do to an emitter (its light, how many
are born) is in the file (`OskPsysClip`); the app says which clip a placed thing is in (`osk_particles_set_clip_query`). Models that
only do something when an animation starts them (word walls, falling towers, traps) are now in the table with the emitters a clip
starts, and are silent until then. Old files still work.
**Light added to the picture** (blend SRC_ALPHA, ONE) above 1 keeps its colour (`osk_added`): each channel used to be cut before the
alpha, so strong blue came out grey. At a word wall's contrast part of that contrast is taken from the light itself
(`inc_effect2_pal_frag.cg`), as the original grades the sum.

## 1.1: the player sits and works at stations; the menus' background (2026-12-23)
- `engine/app/app_sit.inc.h`: benches, chairs, thrones, enchanter, alchemy table, forge, grindstone, tanning rack, armour workbench,
  smelter, cooking pot, chopping block, mill lever, ore vein. The clips are the character graph's (enter, loops, exit) and move the player by their own root;
  `player_body` plays them (`osk_body_clip*`) with what they hold (`anim_props`, now in engine/anim). Weapons go away first
  (`osk_pcombat_put_away`). A seat keeps its place in a save. Bridge levers and pull chains have no hand clip in the original either.
- A thing's scripts start when the crosshair names it (`osk_quest_aimed_at`), so BlockActivation of an OnLoad holds for the first press.
- The armour workbench opened with the title "Staff Enchanter" (also in 1.0).
- Behind a menu: the original's ISMTween (000434BB): depth of field 128 to 896 units, radial blur 0.1, ramp 0.2 from 0.2 of the screen on (by ISRadialBlur's formula), brightness -0.15.
  The sharp copy lies in the depth buffer's memory: free while a menu is up, as nothing loads or stores depth then (only a partial
  render would write there; a menu's scene is far too small for one). Copy 16 ms by the GPU, softening in 6 ms slices.
  Pause, save, load, journal, settings, quit, tween, favorites and tutorial keep a sharp picture.
- In the inn people walk up and start to talk: a scripted player needs `press circle` before he can walk on.
- NPCs still use one set of clips for forge, workbench and smelter; the graph has three (hammer*, aohammer*, craftingsmelter*).

## 1.1: old or incomplete game files are named at the start; textures of moving pieces (2026-12-23)
- `engine/app/data_check.c` compares `opensk_manifest.txt` (now with a `format STAGE N` line per stage; the installer copies it last) with the
  formats this build reads and with the files' sizes, and says so in a box on the title screen. A player had 1.0 with the beta's files: the
  golden claw pillars took the press and never turned. Raise `STAGE_FORMAT` in convert_all.py and the table in data_check.c together (a test compares).
- What only a door's, a lit thing's or a set piece's own meshes wear was in no texture file (Boethiah's shrine, Meridia's statue, a Markarth door).
  `osk-doors --textures-needed` lists it and the stage now runs before `meshes`.
- `python3 scripts/check_textures.py DATA` lists every texture a model names that no file has. Ten remain; Skyrim's archives lack them too.
  Run it on a fresh conversion before a release. Current data set: ~/OpenSK-Vita-data-v18.

## 1.1: people at work, everywhere (2026-12-23)

- `kFurnBase[]` in actor.c says how each of Skyrim's furniture and idle markers is used (45 uses: forge, anvil, smelter,
  ore, spit, stools and tables, counters, rails, ledges, praying, lying, shackles ...); each use has up to five loop clips
  played as a round (`furn_loop_step`), an enter and an exit clip. The clips of a use are looked up when it is first needed.
- The forge is a round: bellows, hammer, temper, hammer, discard. Standing uses are put on the ground.
- navmesh.osk format 3: `OSK_FURNF_NO_SANDBOX` (FURN FNAM bit 1, REFR XIS2): idle people leave it alone.
- Script step `work REF [ACTOR]`: the nearest person (or that one) takes the furniture and stays; the log says which use,
  clip, position and pelvis height. All 24 kinds tried run on the Vita (`*_work_a`, `*_work_b`).

## 1.1: the sound of rooms and of speech (2026-12-23, issue #112)

- engine/audio/room.c: early reflections and an eight-line feedback delay network at 24 kHz, driven by the REVB record's own
  numbers (decay time, levels in dB, delays, high-frequency cut, diffusion). `OskAudioReverb.decay` is seconds now. The old
  single loop repeated itself every 45 ms: that was the tinny echo.
- An interior without an acoustic space is dry: Skyrim's DefaultReverb has every level at -100 dB. The invented room is gone.
- Speech: SOMDialogue3DDefault (70 to 3,000 units, 20 % of it into the room), not 150 to 4,096 with 100 %. 1,505 lines have an
  output model of their own: records.osk format 13, table 'INSO'. Sounds without data send 30 %.
- Mixer on the Vita, inn / Dragonsreach / barrow: 56 to 82 us for a buffer of 10.7 ms.

## 1.1: noises, hits from hiding, the dragons' shouts (2026-12-23)

- stealth.c: `osk_stealth_event_score` (an arrow that strikes, CreateDetectionEvent), `osk_detection_heard`, `osk_detection_struck`. An enemy
  that hears something or half sees the player goes there for 30 s (`app_detect_wonders`, `wonders_until`) and says the original's
  lines for it (NOTA, ALIL, ALTN, ALTC; LOTN, LOTC, LOIL while it has lost whom it fights).
- Searching goes along the navmesh like a chase (`chase_walk`); it used to stop at the first step or wall.
- A blow from hiding does not give the player away: the one struck looks where it came from.
- Dragons choose among the shouts they know (`cb_dragon_picks`, app.c) as they draw breath. Their breath hurts everybody in it.
  In a scene they only breathe, as staged. The choice is ours; everything else is by record.
- The player is pushed by Unrelenting Force but does not fall down yet.
- People notice each other by the same score (`app_notices`), at most 2,900 away: a fight is let go at 3,000.
- Script step `watch 1`: the camera stays on the nearest dragon.

## 1.1: water to swim in, the sun, the eye (2026-12-23)

- cellwater.osk v2, a stage of its own ("waters"): besides each cell's level every placed level water (ACTI with WNAM). The
  engine asks `osk_collision_water_height(world, pos, &z)`: the lowest surface above a point that no floor covers, else the highest below.
- Player: player.c (state, depth, breath), player_body.c (`swim_*`: treading and the four strokes, their sounds at the behaviour
  data's times). Actors: `kSwims` in actor.c, `ground_of` (deep water is where they float), `swim_step`, `fish_step`. The
  animals' clips are in anims_turn.osk (anims format 6).
- Script step `swim` logs the player's and everybody's depth and state; scenario 15 plays it all.
- Under water: `eye_water` (app.c), `osk_env_set_water` (env.c). See docs/env/WEATHER_NOTES.md.
- The sun goes its original way and is drawn from the climate's pictures. The eye's adaptation remembers light by direction
  (gfx_luma.h); docs/env/LIGHTING.md.
- Waterfalls and other palette animations are on the fast shader (gfx_matanim.h `osk_matanim_dim`): 18.95 instead of 22 ms there, same picture.
- Not done: the horse with a rider in the water, people falling in with a splash.

## 1.1: scrolls, spells for both hands (2026-12-23)

- docs/magic/README.md. `app_magic_set_item(hand, item, ench)`: a staff (its ENCH) or a scroll (0) in a hand; `OskMagicSpell.staff` says who
  pays (`OSK_MAGIC_BY_*`). Core: `start_both_hands`, `update_dual_hands` (`both_hands`). OskItemInfo.anim_type of a scroll: 1 = both hands.
- player_moves.osk has the first-person `ritualspell_*` clips (player format 5, as the staffs' clips).
- Scenario 13 plays all of it; seen on the real Vita (`*_scroll1`, `*_ritual1`).

## 1.1: spells in the hand, as the game plays them (2026-12-23)

- docs/magic/README.md, "Casting art". Data: meshes format 8, effects 8 (`convert_all.py` redoes both).
- The squares in the healing spell were overlapping flat pieces of its ribbons and light cards tilted at the camera: both gone.
- `OskDrawList.membranes` + shaders `membrane_*`: the layer an effect shader (EFSH) draws over a body, by the formula of the game's
  own programs. engine/fx/body_fx.h is its timing (alpha, pulse, colours), engine/app/app_worn.inc.h who wears which: magic hits, scripts'
  EffectShader.Play (actors only), abilities, and the enchantment of a weapon in the hand (player, people). Drawn 0.2 % nearer.
- Not done: an effect shader's particles and holes (disintegrating bodies), shaders on objects, armour enchantments, see-through ghosts
  (still dithered with the shader's colour). Compare: `~/.opensk/original/out/worn1`, `worn2`; Vita `*_worn1`, `*_worn2`.

## 1.1: hands, blocking, torches, locks, marks and moods (2026-12-23)
Every value and clip below comes from the game's own files or its program; the pictures were taken on the Vita beside the original at
the same spot.
- **Left hand** (`player_body.c`): shield, torch, second blade and spell each have their own clips for idle, block, bash and being hit
  (`XC_*`, `BASH_*`; list in `tools/oskc/lists/player_moves_1st.txt`). A torch shows with nothing drawn.
- **Flames that stand upright** (`particles.h` `OSK_PSYS_UPRIGHT`): an emitter under a billboard of mode 5 turns about its up axis only.
  The converter writes the pivot and axes as a force that is not one; `particles.c stands()` uses it at spawn and on every move.
- **Other people's torches** (`actor.c torch_step`, `app.c cb_actor_torch`, `torches_frame`): asked every 5 s. Out of doors the sum of the
  weather's *ambient* colour (Sky + 0x80, colour 3, not the sun's) below 1.2 at night (after 20, before 6), 0.6 by day; indoors the light on
  them below 40, and not in a cell with an owner. MEASURED in Riverwood at 22 h: SkyrimCloudyFF 1.11 lit, SkyrimClear 1.21 out,
  SkyrimStormRain 0.10 lit. The torch is the one in their (seeded) things. Three nearest burn, light and crackle.
- **Lockpicking** (`ui_swf_lock.c`, `lock_clips.h`, doors.osk 8): the clips of the lock, pick and lockpick files play as in the original's
  menu class: pick 400 x^3 degrees/s, lock 80 forward and 160 back, squeaks at 30 and 60 degrees, the jitter, the break of 1.7 s.
  `NifParseOptions.node_worlds` must be on, or a child node has no parent and the broken halves stay put.
- **Marks** (`impact_mark.h`, `gfx_decal.c`): what a blow, arrow or spell leaves by weapon and by what it hits (IPDS/IPCT), with size, angle
  and life; decals follow texture changes (`app_marks_textures`).
- **See-through bodies** (`lit_veil_f.cg`, `veil_depth_f.cg`): invisibility and ghosts blend over the picture; the dot pattern is gone.
- **Runes** lie on the floor or wall they were cast on; Calm, Fear, Frenzy show on people and end; messages the original never shows are gone.
- Open: metals have no environment map (`OSK_MAT_ENV_MAP` is written, only eyes draw one); BSLagBone (a torch flame drags behind a fast hand);
  first-time help boxes; `osk_actors_disarm` has no caller.

## 1.1: metals mirror their surroundings; cut-out armour in full detail (2026-12-23)

- **What mirrors:** `osk_material_shines` (mesh.h): environment map + normal map + a scale above 0. Skyrim's technique 1:
  colour += cube(reflected eye, normal) x mask x scale x the diffuse light; the mask is the env mask's red, else the normal map's alpha.
  About 130 Dwemer pieces, nearly all weapons, much armour, silver, soul gems, bottles.
- **How:** `draw_shine` (gfx_submit.c) draws those pieces' triangles once more, added, after the solid passes; see-through ones each
  right after itself. Distance limit is the original's (0.09 to 0.1 of 30000 units).
- **Cost is vertices, not pixels** (4.4 of 4.9 ms in Avanchnzel). So: `shine_vert` takes the least program that lights the piece
  (shadow / none, 0 / 2 / 4 lamps, beams or not), bodies the CPU has posed are not posed again, and pieces are cut at the view's edge.
  Now 2.1 ms at the worst place found, 0 to 0.5 ms elsewhere. App script: `gpu` measures with / without / vertices only, `shine 0|1|2`.
- **Two-sided metal with holes** (Elven weapons) used the foliage program, which fades things close to the camera: in first person they
  were invisible. **Cut-out armour and weapons** (Elven, Daedric, dragonbone) had no normal map: they are now drawn in two steps
  (`at_two`: depth with the holes, then colour at equal depth with the normal-mapped program).

## 1.1: carriages, help, quick keys (2026-12-24)

- **Every kind of action, tested on the Vita:** the list and its state are in docs/parity/ACTIONS.md.
- **Carriages** (`ingame_carriage.cpp`, scenario 19): driver and horse are in their furniture (`s_seated`, app.c; who is met for the first time
  within half a second of loading has sat there all along; who can get no nearer than 320 units climbs). An alias that is emptied does not
  send OnUnload any more (it made the carriage forget where to go). `Game.FastTravel` arrives at a map marker's own arrival spot
  (`marker_arrival`).
- **First-time help boxes and the help manual** (`ui_help.c`): the game's MESG records, shown once each per save, off in scripts (`help 1`
  turns them on). The journal's Help list was always empty before. ui.osk format 6 (tutorialmenu).
- **Controls list** in the settings is applied for real (`osk_ui_controls_apply`), texts name the player's own buttons.
- **Quick keys:** favorites menu D-pad left / right gives an item key 1 / 2, SELECT + D-pad left / right uses it; both are saved.
- **Falling out of a level** puts the player back where he last stood (`player_fell_out`).
- **Arrest:** guards stop fighting while they talk to you and after you pay.
- **Follower orders** (`app_orders.inc.h`, `ingame_orders.cpp`, scenario 20): CROSS held on a follower, or "I need you to do something". Load
  doors are walked to, not gone through. Script step `hire REF` makes somebody a follower.
- **Recharging** (ui_swf_menus.c `gem_list`): Skyrim's own list on the item card, SELECT in the inventory; teaches Enchanting. The card's `charge`
  is what the weapon has, `usedCharge` what the next hit leaves (0x86cfe0). `osk-sim --menus`: "open spend FORM TIMES" uses charge up.
- **Playable werewolf** (`app_beast.inc.h`, docs/werewolf/README.md, scenario 21).
- **Weapons that leave the hand** (scenario 22): `osk_actors_disarm` / `app_disarm`: the weapon lies on the ground, its owner fights with his
  fists until he has fetched it; who dies with it in his hand drops it. They are `OskDroppedItem`s with `from` (WITM save v3), still among their
  owner's things: taking one from either place takes it from both (`inv_fallen_sync`). People run from Fear and low confidence too, not only animals.
- **Three clocks** (`clocks_frame`, app.c): real (view, fades, HUD), the player's (his body, casting, what works on him), the world's (all else).
  Slow Time: world 0.3 / 0.2 / 0.1, reached by a tenth a frame, player 0.6. `OskMagicFrameIn.world` is the world's beside the player's.
- App script: `aim UP` keeps the view on the nearest living one while a spell or shout charges.
- **Paralysed** (`osk_actors_paralyze`): one falls as a ragdoll, lies until it is over and gets up with the game's own clips
  (`kUpClips`, `kd_behave`), as after Unrelenting Force.
- **Steps to every side** (scenario 23): the hero in third person (`kGait`, player_body.c; three sets kept, read when first needed, women
  have their own) and everybody else (`actor_gait.inc.h`) step sideways and back with the game's clips, eyes on the foe. Fighters nearer
  than 0.75 of their reach step back to it now and then (fCombatBackoff*, TESV.exe 0x7f83e0, 0x7f7380). Walking is no longer half
  blended with standing below the clip's pace, the clip is slowed instead. **Needs the animations converted again** (`anims` 7).
- **Poison** asks before it goes on the weapon. The HUD's own invented labels are gone.

## 1.1: throwing, loose weapons, explosions, languages (2026-12-24)

- **Thrown people** (`osk_actors_throw`, `cb_throw`, `cb_player_falls`): Unrelenting Force with three words throws (the ragdoll takes the speed), one word only
  staggers; the player tumbles in third person, lies, gets up. Dead people take impulses, the living stand on their feet.
- **Explosions** (`script_explode`): damage falls with 1-(d/r)^2; EXPL flags bits 2-3 say who is knocked down (1 all, 3 all but the player, 2 by the damage: more than
  fKnockdownBaseHealthThreshold % of the health), and only above fExplosionForceKnockdownMinimum. `KnockAreaEffect` staggers, it never throws.
- **Loose things**: every carried item has its rigid body (physics 6: convert_all passes osk-uirec's list of models to osk-physics); a loose or placed weapon has no
  scabbard (0x4739e0, `osk_res_set_scabbards`).
- **Shouts at a place** (Call of Valor, TARGET_LOCATION) go with a projectile; conjured people without a look of their own appear at once.
- **Words**: whatever the engine says itself is the game's own text (GMST), in the data's language: `ui_say("English")`, table `engine/ui/ui_say.inc.h` (English -> GMST
  name); below the ui `osk_say` (core/say.h). A text that is not in the table is shown as it is: add a row when a new one is written.
- **Languages**: all texts are UTF-8 from the converter on (strings_table.cpp turns the 1250/1251/1252 tables into it), `osk/utf8.h` reads them and makes capitals;
  osk-hud takes `--lang`: the menus' labels from Interface/Translate_LANG.txt, the glyphs the language needs. Data of another language made before 1.1 is
  converted again as a whole ("German 2" in .stages/language). There is only English data here: tested with an invented German (umlauts in every word) through the menus
  and all main quest chapters; Polish, Czech, Russian and Japanese are untested. No rule of the game may look at a name: the hold, what was killed, whose armour fits went
  by English names before, now by locations and keywords.

## 1.1: what magic effects ask, and what a creature's blow carries (lead/1.1-i, 2026-12-24)
- **Conditions of magic effects come from the records** (table EFCD, records format 16: reconvert records). A hand-made table
  decided before and left out every effect it did not know: Soul Trap never took, ~90 effects did nothing. The quest side's
  evaluator answers now: the subject is who the effect reaches, "target" is who cast it.
- Weapon enchantments and poisons go through the magic system (`app_magic_item_strike`, `app_magic_enchant_strike`): their
  chances, soul traps, areas and durations count; the enchanted weapons of NPCs work too.
- **SPIT flags were two bits off** (records_magic.h): line of sight of areas, resistances, absorption and dual casting went by the
  wrong flags. Which spells carry which flag proves the new values.
- **Attacks as in TESV.exe 0x815710** (`osk_combat_attack_pick`): drawn from the race's ATKD by chance, taken with that chance,
  changed by the combat style against who staggers or blocks, with recovery times and stamina. So creatures make power attacks
  (they never did). The blow that lands is that attack: its damage, stagger and **spell** (poison bites, an atronach's element, a
  giant's stomp, diseases, which went by English creature names before).
- Scenario 24 tests all this. An NPC's power attack can stagger the player: tests that aim switch the combat AI off (`tcai`).

## 1.1: a clip for each attack (lead/1.1-j, 2026-12-24)
- `shared/include/osk/anim_attacks.h`: which clip each attack event (ATKE) plays, by skeleton folder and by what the hand holds, read from the
  behaviour graphs. The converter makes them (**anims 8: reconvert animations**; mirrored clips with the game's own pairs of bones), the
  engine reads them when somebody first fights (`engine/actor/actor_attack.inc.h`).
- Clips move the attacker by their root motion up to its target, strike at each HitFrame (combinations several times) and run at the weapon's speed.
- An attack is begun from as far off as its clip carries it (reach + movement, moving ones x 0.9, overrun 128), within the strike angle x 0.67; a
  blow lands only within the strike angle (`cb_npc_begins`, `cb_in_strike`; TESV.exe 0x815710, 0x8377b0).
- Chases: who comes no nearer to a waypoint goes straight for the target for a while (2, 4, .. 8 s). `OSK_CHASE_TRACE=1` logs chases, attacks and clips.
- Scenario 25: 15 kinds fight the player; each must show its clips and land blows.

## 1.1: who warns before attacking (lead/1.1-s, 2026-12-25)
- AIDT has three radii (@8 warn, @12 warn/attack, @16 attack; byte 6 bit 0 = they count): records format 21, table `AGRO`. TESV.exe
  0x6aeaf0/0x700280 begin it, 0x715690 runs it (fWarningTimer 5 s), 0x709cf0 is the loud act. `osk_combat_threat`: from the largest ring on
  whoever is noticed and no friend is threatened, at once and every 5 s while seen. In the middle ring the fourth time is an attack (15 s);
  in the inner one at once, and at any noise the player makes (a swing, a spell) inside the middle or inner ring. Out of all rings it ends.
  Until now everybody attacked at the middle ring: giants at 750, wolves at 2000.
- A threat is ActionIdleWarn: a clip for bears, wolves, dogs, chaurus, Falmer, giants, horkers, mammoths, sabre cats, spriggans, trolls (anims
  format 9, `kWarnClips`), and for people the weapon in the hand and a TRES line ("I'm warning you. Back off!"). Who hates the player on sight
  does not warn. Actors among themselves still go by one ring, the inner one. Mudcrabs' and hags' rings are all the same: they never warn.
- Scenario 31; seen on the Vita (th_v).

## 1.1: when enemies strike and guard (lead/1.1-j, 2026-12-24)
- `engine/actor/actor_fight.inc.h`: every 0.25 s somebody in reach decides to strike, bash or guard, with the original's chances from its combat style
  (TESV.exe: strike 0x837630, bash 0x837ae0, guard 0x837900; trees 0x8144e0 and 0x7f4bf0). `cb_foe_seen` in app.c tells it each frame
  what it sees of its foe (`OskActorFoe`: staggered, guarding, swinging, reach, others near).
- Measured against the original, player standing still, hits a minute: wolf 32, bandit 34 (ours strike 45, 33). `IG_RATE=1` in scenario 25 prints ours.
- Guarding shows the clips "blockstart" and "blockhit" for the weapon or shield; axes and hammers have their own stance ("stand", "walkarms", "runarms").
- Not built: special attacks (dual power), no guard against who backs away faster than 128 u/s, power bashes, guards of creatures.
- Scenario 26 tests guards. Tests that need peace from the wildlife use `tcai`.

## 1.1: a dragon's flames at 60 fps (lead/1.1-k, 2026-12-24)
- `shared/include/osk/efsh_bake.h`: particles of effect shaders with a palette are baked by the converter (`osk-particles --shader-bakes`, effects stage 11)
  into one 1024x1024 picture per shader, 4 variants at 16 ages, plus a table of how much of each square shows. The engine draws them with the plain program.
- `engine/fx/body_emit.c`: how much may be drawn follows how late the graphics chip is (`osk_body_emit_late`, 40 % to 100 % of `OSK_EMIT_FILL`). When there is
  too much, flames get smaller (`osk_emit_smaller`, down to half) and those worth the least for each pixel are left out.
- `engine/fx/particles.c`: the light streams' ribbons skip what their falloff hides and get narrower beyond `RIBBON_ROOM` pixels.
- A dragon burning 850 units away: 60 fps, but 56 to 59 for about three seconds when flames and streams overlap. The original draws 10 to 30 times as many flame pixels.
- Script steps: `cost SECONDS` (graphics time without each layer in turn), `leave MASK` (layers left out), `pace SECONDS 0` (no graphics timing, which itself costs time).

## 1.1: abilities' scripts, vampirism, effects that end at death (lead/1.1-l, 2026-12-24)
- **Scripts on the effects of abilities and diseases start for the player** (`osk_quest_ability_effect`; before, only cast spells' did). Every
  ability the app gives or takes tells the quests (`app_on_ability_changed` -> `osk_quest_player_ability_changed`): a cure, the race, a perk,
  the console. `Actor.HasSpell` also knows what tomes, perks and the race taught (hook `player_knows`). Only the player's abilities so far.
- **Vampirism is the game's own**: Sanguinare Vampiris counts three days (VampireDiseaseEffectScript), PlayerVampireQuestScript changes the
  race, gives powers and moves on a stage a day. `engine/app/app_vampire.inc.h` only does what follows from it: the race's abilities, the eyes,
  the stage, what the sun does. A save with 1.0's own vampirism is moved over (VampireChange).
- In the original only the eyes change (the race's vampire eyes): no paler skin, no gaunt face. **Character creation 2: reconvert `chargen`**
  (`OskCgRace.vampire_eyes`). The default hero (no face made) keeps their eyes.
- Magic effects end when their target dies, unless MGEF flag 0x10000000 says otherwise; Soul Trap fills the gem by its script then.
- Effect models play their game sequence (mIdle, SpecialIdle_AreaEffect, SpecialIdle_HitEffect, AutoPlay) instead of the first one.
- Additive palette effects use a lighter shader (effect2_pal_c_sum, _ca_sum): a dragon's breath in the face costs 15.7 to 21.4 ms instead of 19.2 to 25.3.
- Messages with the game's wording: "<spell> added", "You have contracted <disease>."; the invented "All diseases cured" is gone.
- Script step `face 1|0`: a camera before the player's face. Scenario 27 plays vampirism from catching it to Falion's cure.

## 1.1: what the screen does (lead/1.1-m, 2026-12-24)

- **The blurs of the screen effects (IMAD) are drawn** (`engine/gfx/vita/gfx_post.c`, `post_f.cg`, `inc_post.cg`): a half-size copy of the finished
  picture (480x272), blurred, laid over it before the fades and the HUD; only while one plays, 60 fps with all of them on. Radial blur by
  the original's ISRadialBlur: d = centre - uv, L = |d|, f = s*(1 - 1/(1 + up*max(L - start, 0))) - s*(1 - 1/(1 + down*max(L - down_start, 0))), five taps
  along d*f/2. Blur: towards a Gaussian of 1.5 pixels by the record's amount. Double vision: two pictures side by side.
  The taps are worked out at a grid of 25x15 points (`post_copy_v.cg`), not for each pixel.
- Several at once as in 0xc9fc70: blur and double vision the strongest, the strongest radial blur with its own ramps and centre.
- **The program plays some by itself** (`engine/app/app_flash.inc.h`, all rules read in TESV.exe): GetHit (00000162, strength fGetHitPainMult 1.5) at every
  blow, about where the attacker is on the screen, and for a fall, drowning, a harmful effect at most every 1.5 s (fPainDelay); the costliest effect's
  own (MGEF DATA @132) when the player casts; an explosion's (EXPL MNAM) within its is_radius by 1 - (d/r)^2; at 20% health and less
  LowHealthImod every 2 s, 0.8 to 1.5 strong (at 10%), and the heartbeat sound (slow, from 10% fast).
- `osk_imod_trigger` starts one beside those that play, `osk_imod_op` is what scripts do. Console: `imod FORM`, `rimod FORM`.
- **Records format 17: reconvert `records`** (radial ramps and centre, EXPL imod).
- Not drawn: depth of field (21 records), motion blur (6), bloom. HAZD MNAM (dragon fire, 2 records) is not played by the original either.

## 1.1: weather, grass, lightning, scripts' spells, things from lists, places as new (lead/1.1-n, 2026-12-24)

- **Weather** (`engine/env/env.c`): how one gives way to the next, when a region rolls again, SetActive / ForceActive / ReleaseOverride and fast changes as in
  TESV.exe. Rain and snow (`gfx_weather.c`, `precip_v/f.cg`) are boxes of particles around the camera by the record's own numbers. **env format 3.**
- **Grass** (`engine/grass/grass.c`): Skyrim's planting rule (ten times the plants of before) and its light (it was two to three times too bright).
- **Blood on the screen** (`app_flash.inc.h`, `blood_*.cg`) and what is **seen through walls** (`gfx_glow_render`, `glow_*.cg`; Detect Life, Aura Whisper).
- **Lightning** (`engine/magic/magic_bolt.c`): the arcs of beams, bolts, explosions and impacts by the original's subdivision.
- **Spells scripts cast** (`Spell.Cast`, `RemoteCast`; `script_cast_from` in app.c): from a thing's ProjectileNode; traps, shrines, bosses.
- **Things placed from levelled lists** (`engine/inventory/stand_in.c`, table XLIB, exe 0x4ec5e0): a REFR with XLIB is what its list gives when its cell
  comes, for good. An empty roll is rolled again next time. GetBaseObject gives the thing. 2,702 of them; the traps' soul gems among them.
- **Places are as new after a while** (`engine/inventory/cell_reset.c`, `engine/quest/quest_reset.c`, exe 0x4cd5e0): 240 hours after the cell (or its encounter
  zone) was left, 720 when its location is cleared, never when the zone says so. Chests that fill up again, locks, plants, things that aren't
  persistent; what a quest holds or has scripts of its own does not come back. Table CZON. Save chunk 'CRST'.
- **The dead come back** by the same hours, counted from when they were last about, when their NPC_ has the flag "respawn" or a list made them
  (0x6c5660). Before, nobody ever really did: the quest side's "dead" was never taken back.
- **Cleared** (0x4b15b0): every Boss of a location dead. Tune, statistic, "Cleared" on the map (0x89eb30) and in the local map's title. Quests at one
  spot share one marker there now.
- **Records format 18, effects 12: reconvert `records`, `effects`, `env`.**
- Speed: up to 2560 shader programs (2048 was full in Whiterun: every draw looked in vain), 12 bits of the sort key for them; the cut of what is outside the
  view comes back by itself; `osk_fx_trim` (haze) only where it covers enough of the picture to be worth it, four corners at a time. Whiterun has no
  hitch now (12 before).
- Tests: scenario 1 `OSK_INGAME_ONLY=standins|anew|claw|karthspire`. Pictures on the Mac: "open cleared LOCATION".
- Left: bodies that lie dead from the start get no new things; depth of field, bloom and motion blur are not drawn.

## 1.1: scripts of single effects, layers meant to be unseen, runes, weapons changed in the hand (lead/1.1-o, 2026-12-24)

- **Every application of a magic effect has its own script object** (`osk_q_fx_object`, quest_ai.c), as in the original: one spell on two people runs its
  script twice. Storm Call now strikes everybody around, each on its own schedule. Bolts from things a script places come from the thing (`thing_matrix`).
- **Alpha 0 in a material is meant** (gfx_resource.c; some 650 effect materials): white boxes at struck people, glow layers of resting standing stones and
  word walls, flash layers of cloaks and bound weapons were drawn solid. `osk_matanim_eval` keeps what the nearest earlier state left when the present
  state has no track for a value; `gfx_sub_unseen` skips what cannot be seen at all.
- **Soft effects** (`OskResSubmeshInfo.soft`): soft billboards of effects are drawn a third of their radius nearer the eye and as much smaller, for the depth fade.
- **Runes**: the projectile's own model lies on the ground and plays its states (the ring of fire), the mark is lit like any other and its top points away from
  who cast it. No explosion when it lands.
- **Another thing in a hand that is up is taken out** (`osk_pcombat_swap`, `osk_body_set_swap`; WeapEquip.hkx): right hand: the weapon's own draw (dagger, axe, mace,
  greatsword have their own clips now, at the first draw too); left hand: Shd_Equip_1HMOut, WeapSoloEquip; spells: MRh_and_MLh_ForceEquip in that arm alone;
  conjured weapons: 1HM_BoundSwordEquip, Bow_BoundBowEquip. **Player format 8: reconvert `player`** (without it the plain one-handed draw plays).
- Tests: scenario 24 `OSK_INGAME_ONLY=storm`, scenario 13 "taken out".
- **Explosions close by** (`fx_front`, particles.c): too many pixels for the budget (`OSK_FX_BUDGET`, moved by how late the graphics chip is) used to shrink
  every sprite: a fireball was a few specks. Blended ones now keep their size and those the others hide the most are left out. A projectile that comes and
  strikes within one frame has its explosion (`OskMagicProjectile.serial`), the player's own bolts too (`bolt_strikes`).
- **Who gives way when effects fill too much** (`fx_shares`, particles.c): each batch's share goes by its opacity squared, so a frost breath's mist gives way before its ice
  crystals (they flickered out and came back). Frames that are late with hardly an effect on the screen (loading) no longer lower the budget (`osk_particles_fx_px`); they used to
  leave it at its least for over a minute after every load.
- **Fire on somebody** (EFSH particles with INVDESTALPHA, 16 shaders): the original's picture has an alpha of 0, so they add light; they were dark squares.
  The player's come off his limbs, through his own eyes from the bones of the arms (`osk_body_emit_point`), never with the hands down.
- **What a spell does where it strikes** (`combatsnd.osk` v5: `osk_strike_spell_set`, `app_magic_impact`): model, sound and mark by the impact set of its effect and what
  is hit (earth, stone, grass, snow, metal, flesh). A cone or wave looks at the ground 500 units below every 0.1 s on its way (Ice Storm, shouts). How long an
  impact's model lives: `impact_life.h` (TESV.exe 0x5f00f0). Births of particles in slow frames are spread over the frame.
- **Sprites are whole**: the fade towards a sprite's corners was invented and is gone; light ribbons take the frame of 0xab6f30 and the original's fall-off.
- **Marks** (`gfx_decal.c`, TESV.exe 0x5f1fd0): drawn by the lit programs with relief, shine, glow, shadow and lamps of their texture set (`OskCsndLook`), 30 s and one
  more to fade. A mark is square: one size from its *width* range, the height range is never read (0x7a0460). None is made where
  distance^2 <= (size + size)^2 / placement radius from another (0x45d870). Pool of 100 (uMaxDecals). Programs with the per-draw matrix take the vertices'
  scale from the mesh: `draw_decals` hands them one.
- **Hazards that impacts leave** (IPCT NAM2, `OskCsndImpact.hazard`, combatsnd v6 → `app_magic_hazard_left` → `osk_magic_place_hazard(..., OSK_HAZARD_LEFT)`): the fire under a
  Firebolt, the ice of frost spells, dragon fire, Magelight's light. TESV.exe 0x7a2560 places them, 0x796ee0 / 0x7969f0 / 0x796150 say when: one every
  `fHazardMinimumSpawnInterval`, none within `fHazardSpacingMult` of the radius of another of its kind and caster (that one does not burn on for it), and the player has at most HAZD
  limit of each (the oldest goes out; others have no limit). 0x796af0 / 0x796350: the first harm after one interval, only to foes of whoever left it whose place is within the radius.
  HAZD is read from the records (no table in code any more); its light hangs 32 above the surface (LightSpellHazard's AttachLight). `python3 ~/.opensk/tools/csnd.py IPDS` lists a set's.
- **Blending above 1** (`OSK_OUT`, inc_common.cg): Skyrim blends on a float target; an 8-bit one cut snow, frost, mist and fire that are only partly there before
  their alpha was applied. Every GFX_BLEND_ALPHA program is built with its `<name>_over_f` twin (CMakeLists.txt makes them): colour x alpha, ONE, INV_SRC_ALPHA.
- **Reconvert `player` (10) and `effects` (14).**
- Console: `pms FORM [seconds]`, `sms FORM`. Script step `pace` names each slow frame and what it waited for.
- Speed: a fireball at one's feet in the densest grass 45 to 55 fps for a second or two (the screen's blur and the flames), a dragon's breath into the face 42 to 60.

## 1.1: explosions (lead/1.1-r, 2026-12-24)

- **Whose explosion** (exe 0x660fd0, 0x661600): a spell that is not aimed and whose leading effect has an EXPL of its own sets it off where it is cast: on
  oneself at the caster, EXPL "vertical offset" x his height up (`hooks.burst`; Fire Storm, Blizzard, the big illusion spells); on contact at who is struck
  (`script_apply`; a giant's slam and stomp, the storm atronach). Projectiles have theirs.
- **What it does** (0x78fc90, 0x792e30, 0x7910d0): both of its sounds at once; lasts as long as the model's sequence `SpecialIdle_AreaEffect`, at least 3 s; one mark
  on the nearest surface that is no actor; damage behind walls only with flag 0x10. `app_on_explosion`, `explosion_strikes` in app.c.
- **Loose things** (0x790770, 0x588260; `osk_phys_gameplay_impulse`): force x 150 x the layer's factor, less below 5 kg, never by distance, at most 8000. Shouts'
  cones and projectiles by the same rule (0x78e9e0, 0x79d6d0).
- **Parts of explosion models** (`fx_art.c` throw_balls, `OSK_PSYS_BALL`, `OSK_BILLBOARD_BALL`): rigid bodies inside the model carry flames, clods, rocks,
  shards; they fly as bodies of the world do. Balls, boxes, layers 19/20 and in explosion models also 4.
- **Emitters that turn and grow** (`OSK_PSYS_DRIVE_TURN`): 68 models. Sprites over the budget are fewer and brighter by the same factor (`fx_shares`, `fx_keep`; for
  palette materials by `uModel[0].x`). Up to 8 emitters may have 256 particles (`swarm`).
- **Records format 19, effects 15: reconvert `records` and `effects`** (convert_all.py and data_check.c hold the numbers).
- Script step `explode EXPL AHEAD [UP]` sets any of them off. Tests: test_fx_particles ("explosion"), test_magic (`test_burst`), test_magic_combat_parity (records),
  test_physics, test_cast_art.
- Left: splashes and light of explosions under water; a gas trap at one's feet is a little thinner than the original's.

## 1.1: side quests merged; sleepers, talks (lead/1.1-s, 2026-12-24)

- **Side quests**: branch 1.1/side-quests merged (records 20, quest_ai 11, doors 12, waters 2; reconvert these). Its table: docs/parity/SIDE_QUESTS.md, its player:
  scripts/side_quests.py.
- **Sleeping and sitting last as long as the package** (`furn_update`; everybody rose after 20 to 60 s and said hello). A quest's sleep/sit/eat package that names
  no furniture (`OskActorDirective.rests`) takes any free one, indoors in the whole place.
- **Beds have owners** (`bed_allowed`, `osk_actors_set_member_fn`): nobody lies in a bed of somebody else's or of a faction he is not in.
- **Beds: root on the floor.** The marker lies on the mattress (37 up in every bed model, 9 in bedrolls), the sleep clips hold the pelvis 53 (21) above the root.
- **A talk ends when the other is no longer where the player is** (box or subtitle stayed for good after `go`, a load door, a scene that moves people).
- Vampires: "Feed" on a sleeper is the perk VampireFeed's own choice (box "What would you like to do?"); Vita script t_bed shows it.
- scripts/check_reload.py: roadside encounters begin by chance and are left out of the comparison (68 of 68 same).

## 1.1: finishing moves (lead/1.1-finish, 2026-12-24)

- `killmoves.osk` (stage `killmoves` of convert_all.py, format 4, 8 MB): the player's half of the paired animations as `meshes/actors/character/animations/killmoves/<name>.hkx`, the victim's
  as `meshes/actors/<folder>/animations/killmoves/2_<name>.hkx`. The victim's clip has ONE root key: where it stands seen from the attacker (x right, y ahead, z, yaw). The cameras of the CAMS
  records are in it under `anim/killcam.bin`. Without the file blows end as before.
- engine/app/app_killmove.inc.h: `km_look` (every 0.1 s: the nearest one who would die of the next normal blow; the move is chosen by the IDLE records' conditions and both clips are read ahead; a stagger
  keeps the choice), `km_begin` (when the right hand's normal blow starts: within reach, 35 units of height, a floor for him, sight, last enemy), `km_frame`, `km_kill` (the normal blow kills, so perks, skill,
  quests and crime work as ever), `km_camera` (the CPTH tree PairedKillTest: which path by the free room; the shots' slow motion runs the whole game slower).
- The player takes no damage meanwhile (`spared`), input does nothing, the HUD is hidden, the view goes back to first person at the end.
- Test aids of app scripts: `finish NAME|- [CAMERA]` (the next move, the path 0..14), `strike` (goes up to the nearest living one until a move begins). A script's `shot` works in osk-sim with OSK_SHOT_DIR.
- Checked: all 76 moves in the simulator, bandits, draugr, wolves, bear, giant, Falmer on the Vita (60 fps; 52 to 58 for about 2 s when bushes stand right before the lens). Scenario 30.
- **Through his own eyes** (2026-12-25): CPTH 1stPRandom comes right after the dragons' cameras: a player in first person stays there for 35 % of the moves (and whenever no camera has room, 1stPFailsafeCam); no slow
  motion (1stPCam). The clips are Skyrim's own (`_1stperson/animations/paired_*` and `sharedkillmoves/1stperson/*`), in the pak as `_1stperson/animations/killmoves/<name>.hkx`, asked for as `1st/killmoves/<name>`
  (`OSK_BODY_CLIP_1ST`, `OskBodyFrame.clip1`); the arms' rig plays it and the camera bone moves the view. Never for dragons, nor when he is the one who dies (those clips have only third-person bones for him).
  Script: `finish NAME 22`.
- The other way round (`kf_*`, 2026-12-24): a PERSON whose next ordinary blow would kill the player begins the same moves (the game's conditions: the attack root is everybody's, only the player needs
  the last enemy before him). `cb_npc_begins` asks `kf_wants` before an ordinary blow; the attacker plays the player's clips, the player the `2_` ones (he steps to his place within 0.2 s), the camera
  stands by the attacker. At KillActor the blow lands as every other one, the body goes limp, and after the clip the death's camera follows. Whoever kills the attacker meanwhile frees the player.
  (Fixed 2026-12-25: his place came from `osk_body_clip_root`, which is always nothing for a clip with one root key, so he stood inside the attacker: `osk_body_clip_place`.)
  The player's head stays on (no Savage Strike / Devastating Blow for them). Never while immortal, blocking a power attack, riding, sitting, swimming, in a brawl or as a werewolf.
- **Dragons** (kind KM_DRAGON, the race DragonRace only): five moves with one-handed blades, axes, greatswords and battle axes: up onto the head, or past it. The game's own choice (axe 50/50, blade half the short
  stab), the path by the clip's length (over 15 s long, under 8 s short) and the free side; cameras dragonkillcam*. Only on a dragon that lies or stands on the ground (`osk_actors_can_pair`), within +-35 units of
  height. `strike` for a dragon brings it down first. Scenario 30, and dv2 on the Vita.
- **Beside a dead dragon** (it burns, its soul goes into the player: 27 s): 60 fps through the fire; 52 to 57 for the 8 s in which the soul streams over (it was 45 to 50, the flames cut to a quarter): the bones' glow is
  13,000 triangles once more, the streams and the blur the rest. Blurs under 0.12 are not drawn (they cannot be seen and cost 5 ms); the ribbons keep how they lie, leave out points on a straight way and are made
  on three cores; a layer that is only an edge has a program of its own (`membrane_rim*`).
- No creature has a move on the player in the game's files. Not made: moves of others on each other, the 1st-person camera of 35% of them (these take another path), werewolf moves.
- Found on the way: a talk now ends when the speaker dies or attacks the player (it stayed open and held the controls); a severed head keeps its eyes, brows and hairline (look_sub 3, not 2).
- The player's own death (`dc_*` in the same file; 2026-12-24), measured in the original: the view leaves his eyes at once for one of the cameras playerdeathcam01..03 (15% the third; else more than
  250 units free ahead: the first; behind: the second; else the third), placed where his chest was, turned by his heading, looking at his chest as it falls. The body is a ragdoll from the first moment
  (`osk_body_limp`; actor/ragdoll.c moved to game/), with the killing blow's push. Half speed for 2.5 s, the save loads after 5 s of the slowed time (fPlayerDeathReloadTime): 6.25 s in all.
  The CAMS records' times (shots, slow motion) are REAL seconds, for the finishing moves too (0x7a77e0)
  Checked on the Vita beside the original's pictures (dv1), and in scenario 30. Not made: his weapon leaving his hand.
- In first person the hands on a weapon held still are below the picture's edge, as in the original (compared 2026-12-24).
- **The arrow that kills** (`ak_*` in the same file, 2026-12-25; TESV.exe 0x752960, 0x7a6ce0, CPTH RangedKills): the player looses an arrow or bolt (drawn to 0.8 at least) or a fire-and-forget missile that
  will meet somebody (`osk_arrow_meets`) and kill it, and no more than one enemy fights: always from 2500 units on, for a target of a higher level, a large or extra large race, a location's boss, one whose blow
  would kill the player, or below 5% health; else max(50, distance / 25) percent, less 20 for a shot out of hiding, less 10 for one that is no threat, less 10 below 0.3 of the player's level (fVATSRanged*).
  The camera goes with the arrow at a third of the speed (10%: projectilecam01 / base, else bulletflybycam01 / baseleft), then 4 s round the dead one; a shot that misses after all ends it. Streams (Flames) have none
  here. `base*.nif` move by a NiPathInterpolator, which osk-anim killcam now reads. Scripts: `finish - 0|1` forces it, with that camera. Scenario 32, ak2 on the Vita.
- Arrows stand in the limb they went into and go with it (`osk_actors_limb_at`): they stood in the air beside the fallen, at the capsule's edge.

## 1.1: dragons that fly home (#153)
WEDragonsFlyHomeMarker lies in Skuldafn's worldspace, which has Tamriel's coordinates. A dragon in the air whose Orbit or Travel leads to
another worldspace flies there in a straight line (`fly_away_step`, quest_ai.c); 14000 units from the player it is put at the marker and the
package ends (its end fragment disables Alduin after Helgen). Meanwhile the directive names the world it still flies in (`fly_world`): the
actors only follow orders for their own world.

## 1.1: people in the ground, and other bodies (#153, #125)
- `osk_actors_set_solid` got the player's place as soon as no known cell waited for collision, but a cell whose record was still being read
  is not known: people were taken for standing on air and dropped onto the bare land under Whiterun (`solid_about`, app.c: all nine cells
  have to be there). Who is under the floor all the same (an off-screen walk is a straight line through a hill) comes up (`dig_out`).
- Actor.SetRace on somebody else gives him that body: `osk_actors_new_body` asks the person function again, which answers with EncWerewolf01's
  look for WerewolfBeastRace (nothing else is given to people by the scripts). IdleWerewolfTransformation plays where he stands (poses
  PO_WOLF…, "SetRace" after 5.0 s). ActorBase.GetRace of a unique person gives the new race: the scripts turn him back only then.
  Test step: `casts REF SPEL` (Farkas 1a693, f8208).

## 1.1: what the memory card did not give (#143, #140)

The map without ground and clouds, and the lock picking without a lock, are what a `worldmap.osk` / `menu_lock.osk` looks
like whose index is right and whose contents are not (tried on the Vita with such files). A read that fails, or brings
something the converter did not write, is now tried again: `file_vita.c` opens the file anew up to 20 times over a second
(3 times on the game thread; a full table of open files gives up the one read longest ago), `resource.c`
`mark_failed_again` asks for the resource again later (30 frames, doubling; 12 times after a read error, 3 times after bad
contents). A file that stays bad is named on the screen (`osk_res_damaged`), and the map shows the ordinary distant ground
in place of its own. Why those players' files were bad is not known.

## 1.1: script threads in long sessions (lead/1.1-s, 2026-12-25)

An endurance run (six rounds of nine places, 44 minutes on the Vita) ended with "script: event queue full": all 64 script
threads were waiting, so no script of the game ran any more. 1.0 has this too.

- **References hear that they are gone.** `unload_step` (quest_ai.c) sends OnUnload and OnCellDetach to a reference's scripts when
  the player leaves its cell (at once) or its surroundings (3 cells; `UNLOAD_ROWS` references an update). Before, only aliases
  got them. The dust in caves, spears, spell traps, catapults and roadside fights loop until that event, so each visit left
  their threads behind. `RS_LOADED` / `RS_UNLOADED` in the reference's state (saved) say what its scripts were told last;
  things out of doors that no list brings back get their load events again from the same pass.
- **After loading a save** the place's things get their load events as before, except scripts whose thread from the save is
  still inside that very event (`osk_script_send_event_again`).
- **More than 64 threads:** the VM starts with 64 and gets further ones as they are needed, up to 384 (`stack_more`,
  `stacks_trim`); a fixed `max_stacks` in the config is still a limit. `WIDeadBodyCleanupScript` holds one for days for each
  townsperson who died.
- The log's last lines say how many threads there were ("script: N threads at the end, M at most"). Tests: scenario 1
  (`OSK_INGAME_ONLY=visits`), script_vm_test.
- The rest of that run was level: memory, and frame times in every place without new bodies in it.

## 1.1: people's own scripts; packages that look for a seat (lead/1.1-s, 2026-12-25)

- **Scripts on people begin when they appear.** `osk_quest_actor_here` (quest_ai.c, called by `looks_tick` once somebody is loaded)
  attaches the scripts of the reference, its base and its template and sends OnLoad, OnCellLoad and OnCellAttach once until he is gone.
  Before, they began when something first touched him: the ~80 ghosts of the game looked like ordinary people.
- **An ability a script gives to somebody else takes effect** (`osk_q_actor_ability`; it was the player's only): its effect scripts run,
  its shader is worn (`osk_quest_looks_changed` drains into `looks_forget`), its resistances count (`app_magic_npc_added`): ghosts
  take no frost and no poison.
- **`Find` fills a list that a later step sits, sleeps or eats at** (the Sit template: Simultaneous{Find, Sequence{Travel, Wander}}, then
  Sit). The way there was taken for the end, so nobody with one of the 129 Sit packages ever sat down (#122: Hadvar stood in
  Alvor's door for the whole talk). `find_used_by` goes from the Find to the step that reads its list, `found_by` gives that step the
  Find's place and criteria, `find_thing` resolves "one of this kind" and "the furniture this is". A free seat is looked for near
  the package's place first, then anywhere in the room (actor.c). `OSK_QUEST_TRACE=1` prints the step each package is at ("TRACE leaf").
- The test player searches the dead by activating them, and `OSK_BOT_WITH=2bf9e` takes him in by Ralof's door: that way out of Helgen
  plays to the end by itself as well.
- **Nobody is taken out of a running scene for the next one** (TESV 558300, `scene_take_actors`): `Scene.Start` waits (a run at
  phase -1, saved as such; `IsPlaying` says yes) until every actor of it is free, those marked optional aside; a scene marked
  "Interruptible" ends for it; `Scene.ForceStart` (only MQ302 uses it) ends whatever its actors are in. A scene is over when its quest
  stops (558550). The Cursed Tribe hung on this: a trigger in the longhouse starts the talk before the ritual again and again. Helgen
  plays in order now as well: Alduin comes to the tower's stairs after he broke the wall, not during it. Waits over 60 s are logged
  ("has waited"), so a scene that never ends shows.
- **What a scene does when one of its actors dies, fights or is talked to** (SCEN `DNAM` per actor, records v22, `scene_upset`): ends or
  holds still, as each says (TESV 5582c0). Vittoria's speech ended with her nowhere and kept the wedding's next scene waiting. Not
  done: "observes combat" (`OSK_SCEN_ACTOR_WATCH_*`, 200 actors), as nobody here is told apart as watching a fight.
- **"T02Ascend"** (Septimus in DA04, Fenrig and Ruki in T02): their scenes register for it when they begin; the 6 s fallback of
  `anim_update` and any other PlayIdle no longer send it, only the ascend idles (`anim_rise`, 4.7 / 4.6 s: `mt_behavior.hkx`) and the
  packages T02FenrigAscend / T02RukiAscend. Before, Septimus vanished while he mixed the blood; with the scene rule (a dead
  actor ends his scene) the box then stayed shut and the Oghma Infinium out of reach.
- **TranslateTo on people** (`OskActorRefState.glides`): position every frame, no ground under them, or they were put down again
  once a second.
- **OnUnload / OnCellDetach out of doors**: only things that were told they loaded hear it; scripts with nothing but these two
  are in `kLoadAhead` now (Moss Mother Cavern, Valtheim Towers, White River Watch, Largashbur ...). After a load door or fast travel
  they wait until the player's location is known (`osk_quest_player_place_known`, 3 s at most), as they ask for it.
- `tests/win_crash.c` takes the linked base from the file: in memory Windows has written over it, and addr2line found nothing.
- **Where somebody at a piece of furniture is** (`OskActorState.at_furniture`, `q3_ref_position`): the actor module took him there, so its
  position counts, not the quest package's. Pelagius lay in his bed while markers, GetDistance and the test player had him where he had
  stood (since people on quest packages sit and sleep, #122).
- **A spell cast again begins again** (`osk_quest_magic_effect_anew`): within its duration (10 s for one without) a second bolt or staff
  shot on the same person only prolonged the first, whose OnEffectStart never came again: The Mind of Madness hung at its fifth dream.
  Channelled spells (`app_magic_channelled`) still go on; the same effect twice in one spell is one.
- **A blow that lands just after the fight is still the fight's** (`OSK_FIGHT_OVER_S`, 3 s, `cb_forgives`): Mercer killed the last draugr a
  frame before the player's swing arrived, took it as an attack and never came to his scene at the door (Speaking With Silence).
- **`osk_quest_app_forget`**: the tables kept over a New Game (`g_keep`) are known by the address of their pak entry, so they must go
  before the paks do. Started twice in one process, another table's entry could stand at the same address: test_app_interact's rare
  crash on Windows ("scripts.osk is damaged (bindings: header)"). The game itself shuts down once, so players never met it.

## 1.1.1 (hotfix)
- **Who starts a fight** (`osk_quest_game_fights`, `quest_ai.c` `engage_check`): the quest module's own rule for the headless tests
  ("hostile and near: fights") also ran in the game, beside the stealth rules, so whole camps ran at the player through walls. In the game
  only app.c starts fights now: noticed (`app_foe_detects_player`), too near, hit, or sent by a script. Saves of 1.1 and before carry such
  fights; `osk_q_ai_after_load` drops them once (ext chunk `FGTS` marks saves written since).
- **Somebody who has just become an enemy** has to notice the player first (`osk_detected_foe_knows`); without an entry in the detection
  table he has not noticed him.
- **Traces**: the fight line in the log ends with its reason; `OSK_DETECT_TRACE=1` prints the meters, `OSK_BODY_TRACE=1` the player's blows.
- **The sword beside a spell** (`OskBodyBlow.casting`): the overhead chop (`mlh_1hm_attackforward`) belongs to a blow begun while the
  left hand casts, not to one with a spell in hand.
- **Furniture that is none** (`sit_kind`): what has the keyword FurnitureSpecial is no chair, whatever its marker looks like: chains and
  levers with "FurntiureNoPlayerAnim" are worked in first person. The converter guesses kinds by name (`classify`), and took the anvil and the
  Underforge's fountain for forges; the game puts both right by itself (`kSitBase`, `kFurnBase`), so nobody has to convert again. Nobody idles at
  chains, webs, altars and the headsman's block (`kFurnNotIdle`).
- Not in: 431 first-person clips and 817 of creatures that Skyrim has and the converter leaves out (turning and moving above all).

## 1.1.2 (lead/1.1.2, 2026-12-26)

- **Not playable** (`not_playable.inc.h`, `osk_item_shown`): what the records mark as not playable (WEAP DNAM 0x80, AMMO 0x2, ARMO BODT 0x10: the
  giant's club, draugr helmets, creature skins) is in no list, on no body and cannot be picked up. A save that holds such things loses them on loading.
- **Blade or bow** (`osk_combat_arm_pick`, app.c `cb_picks_arm`): who carries both uses what suits the distance, as TESV.exe's CombatInventory does
  (0x59a9a0, 0x7bb210: damage x speed x the style's mult, the bow twice; a blade counts a tenth beyond its reach + 256, + 384 while in hand; the bow a
  tenth nearer than 256). `app_person_arm` finds the other weapon with the same rolls as the first; `osk_actors_rearm` puts the old one away, hangs
  the new one on (`rearm`), and `osk_actors_held` has that from then on. Not less than 5 s apart. Everybody does it, not only against dragons.
- **People fight dragons** (#160): `cb_find_foe` takes a dragon that is hostile to the player (`cb_dragon_fights`) as the foe of whoever's faction is its
  enemy, up to 8500 away. In the air: archers shoot, who has no bow waits with the weapon out (tg 3). On the ground: blades, from its surface.
  The dragon goes for those who fight it while the player has not hurt it, also when it has not noticed him. Scripted watchers (Helgen) are as before.
- **Bare hands' reach** (`osk_pcombat_reach`): a WEAP reach is a factor of fCombatDistance, the race's unarmed reach (96) is units. The player's was
  taken for a factor: 13500 units, and a blow that missed struck whoever stood that way (a guard 5600 away). NPCs had it right. It broke off every
  brawl of CR04 ("resolve a dispute"), and one accepted job of the Companions blocks all their others: CR01, CR05, CR07, CR13 and CR14 with it.
- **Fights end** with the dead and the left behind: `osk_q_combat_over` ends the fight of everybody whose foe dies, far-off people too; `cb_foe_end` for
  whoever is left behind with a foe that is not the player. Else MQ305's last scene waited for them (6 of 10 seeds with the dragon fighters above).
- **Ground beside walls** (`ground_move_full`): the ground probe touched the wall first and found no ground; it slides down past it now.
- **Test player:** a job already taken from the Companions first (`sp_job_taken`); after a brawl he waits for the beaten one (`sp_beaten`).
- **Converters** (#163): Windows Security took `osk-tex.exe` and two more of 1.1.1 away while they ran. `convert_all.py` now names what is missing or
  blocked and says how to get it back (`blocked_text`). Releases are configured with `OSK_SHIP_VERSION`: version details in the Windows programs, no
  folder names of the computer they were built on. Whether the new files pass is for Microsoft's scanner to say: a wrong detection is reported at
  microsoft.com/wdsi/filesubmission.
- **Languages** (#159, #162): the README names all eight. Chinese came with 1.1.3.

## 1.1.3 (lead/1.1.3, 2026-12-26)

- **Chinese** (#162; Japanese goes the same way, untested). `osk-hud letters` (tools/oskc/letters.inc) collects every letter the converted texts use that the
  menus' small fonts lack and draws it once, at 17 and 28 px, into `letters.osk` ("OSKJ", shared/include/osk/letters.h: swizzled BC4 pages; 3769 letters are
  3 MB, on the GPU as UBC4_R111). hud.osk and the .oswf movies leave these letters out; HUD and movies ask `core/letters.c` for what their own font has not got.
  A language that needs no such file gets none (exit 3), and its data is byte for byte what it was.
- **Fonts**: `sFontConfigFile` of Skyrim_default.ini / Skyrim.ini, else fontconfig.txt, then every font of the interface files, then a font of the computer
  that converts (tools/oskc/system_font.cpp, third_party/stb; `OSK_FONT` first). No font at all: the stage says so.
- **Lines** end between two letters without a space (`osk_letter_break`), never before a closing or after an opening mark.
- **Which data is converted again**: the language mark is "Chinese 3", and "English 3" when the English files hold a Chinese translation
  (`thousands_of_letters`). English and all others keep their marks.
- **Text tables** that are mostly UTF-8 are read as UTF-8, only a broken text in them as the code page.
- **Scripts count letters, runs count bytes** (swf_text.c `t_letters`, `t_bytes`; StringLength): books in any language with letters beyond ASCII broke their
  pages in the wrong place and showed "[pagebreak]".
- **Tested** with an invented Chinese (random common characters in every text) through the menus on the Mac and in Vita3K; there is no real Chinese copy here.
  Names are typed on the on-screen keyboard with Latin and Cyrillic letters only.

## 1.5 (2026-12-31; branch lead/1.5): the add-ons, Special Edition as a source, and the reports since 1.4

**Data.** `convert_all.py --dlc auto|none`: Dawnguard (02), Hearthfire (03) and Dragonborn (04) are read when their files are there. Update.esm is 01.
Tools run by hand need `OSKC_PLUGINS="skyrim.esm,update.esm,dawnguard.esm,hearthfires.esm,dragonborn.esm"` (empty for the base game only). In raw
records an add-on's own forms have the plugin's local number (02), not the game's. Data of 1.4 still works (`data_check.c`: the second number is
the oldest format accepted). A folder for tests on the Vita: `ux0:data/opensk/data_root.txt` with the path of another data folder; saves and
settings stay in `ux0:data/opensk`.

**The original as a reference.** With all add-ons as well as without; functions are named by their address in TESV.exe 1.9.32 in the comments.

**Test player for the add-ons.** `python3 scripts/side_quests.py --dlc [--only LINE,QUEST]`, table in `docs/parity/SIDE_QUESTS_DLC.md`. The steps
no marker tells are in `engine/app/host/side_puzzle.c`. "By hand" means that he was set on his way; those need a look before a line counts as played.

**Rules that hold for the whole game now, not only for the add-ons:**

- Conditions of story events are asked about the people of the event. An alias keeps a person whose own package has nothing to say.
- Somebody whom a script has moved goes home once his day or his packages have something for him (`home_again`, `put_step` in quest_ai.c); of
  people out of sight a few take their turn each frame and all of them every game hour. There are 96 places for packages in work; turns are taken.
- People who stroll or work at a place do what the package allows (`may` flags: sit, sleep, eat, idle), and let go of the anvil when it is over.
- Whoever fights or has been beaten to his knees is, for quests too, where the fight took him (`q3_ref_position`). Everybody else with a package
  is where the quest system has him, and the body follows.
- Spells for either hand take turns between the hands. A script's spell lasts as long as its record says (`osk_q_spell_lands`), and one that
  raises the dead reaches the dead.
- Overriding packages in a fight (bosses who fly off, talk, or kneel) go before fighting; deaths that a scene shows are put off until it is over.
- Hidden objectives do not count as done; "Completed:" and "Failed:" are said once.
- A horse stays with its rider when enemies come near.
- Things that hang on machines go with them (REFR XATR). What hangs on a weapon rack is taken down as it was.
- Texts of effects are put together as the original does (`<mag>`, `<dur>`, hidden effects left out).
- Maps: Solstheim has its own; places of small worlds lie where Skyrim's map has them; the camera begins as the original's.

**Known and left for later:** finishing moves for each creature of the add-ons with each weapon; the clips of vampire coffins and of rieklings at
their furniture; crossbows on horseback; Karstaag's own spell; armour that fades in over a second is there at once; two objectives joined by "or"
are shown without the word; a few bodies (spriggan matron, Wrathman, magic anomaly) have parts in a lighter colour than the original.
- **OnLoad after loading a save** (measured in the original, DA04's lenses and the Aetherium Forge's battle): what was loaded when the game was saved
  hears no OnLoad, OnCellLoad or OnCellAttach as the save is read. Here it still does, for sounds and effects that the save does not hold, except a
  script which the event would set back (`undoes`, script_vm.c): a fixed value for a variable that has another by now, or a state it has left.
- **Claw doors** (#264): 1.4 lost the opening when the game was saved while the claw turned. Fixed since; `wprops_lock_opens` opens such a door of an
  old save. Test: scenario 1, `OSK_INGAME_ONLY=claws` (`OSK_CLAW=` for all nine doors).
- **"Near a person"** in a package is where the person is now (`osk_quest_ref_gone_to`), not where the game's files put them.
- **Heap on the Vita: 200 MB** (was 160, full from the start with all add-ons; quest data alone is 39 MB). 25 add-on places in a row leave 33 MB.

### People, quests and doors (found by replaying quests, 2027-01-01)
- **People use the idle markers** (IDLM, 7,400 placed: hoeing, sweeping, warming hands, browsing, praying, feeding chickens ...).
  Before, only animals did; a person sent to one stood there. The converter puts them with the furniture (`OSK_FURN_MARKER`,
  navmesh 4), the choice between them, seats, workplaces and a stroll is the original's (docs/actors/README.md, "Idle markers").
  Not done: arms crossed and cleaning a sword (idles laid over a pose), giants, skeevers and ash hoppers at theirs (no clips
  converted). In-game scenario 54.
- Load doors (#274): once the player is on his way through one, its script's Activate for him sends no further OnActivate and makes
  no second trip (`osk_q_door_way`; the lifts of Blackreach). In-game scenario 53 rides all three both ways.
- Someone whom a fight took under the open edge of a rock stood in it for good (Hern of Half-Moon Mill, his contract could not end):
  after 3 s off the navmesh, something overhead and walls on nearly every side, he is put on the nearest ground of it (`shut_in`).
- **Who guides somebody waits on the way.** The quest side decided it (`esc_waits`), but `d->exact` of a marker goal still sent the
  loaded person on to the marker, and once it looked again the player was so far behind that it ran. `OSK_AIPROC_ESCORT` with
  `esc_waits` is no longer `exact`; points of an earlier logical walk no longer count as "the player is ahead".
- **Doors are chosen by the whole way** (`door_cost` in quest_ai.c, `osk_sched_route_to` in schedule.c): the way to the door with stairs
  counted, what is left behind it, 1024 for a locked one and 8192 for one of "minimal use" (DOOR FNAM 0x08; new bits in the ADOR and
  DOOR rows, hence records 35 and questai 16; older data simply lacks them). It was the nearest in a straight line.
- **Nobody jogs a long way unasked**: package speed only.
- **A running quest's order goes before the day's plan** (`busy` in OskSchedHooks, `osk_quest_actor_has_task`), near or far.
- **Patrols remember their marker** (`round_id`, `round_at`, saved in KV_XSTATE): with more people than the quest AI's 96 slots a
  caravan began again at the nearest marker each time and went back and forth for good.
- To watch one person: `OSK_AI_TRACE=REF`, and `OSK_WALK_TRACE=1 OSK_TRACE_REF=REF` (speed, gait, goal).
- **A package ends only by a procedure marked for it** (`ends_itself` in quest_ai.c; FNAM 1 "success completes package", TESV.exe 005deaf0,
  006f4a70): without the mark its end is never told to scripts, whatever it has done. Selveni sat down in her web and was told free.
- **Where somebody was last seen counts in that room or world only** (`remembered_here` in actor.c; `ACTR_LEFT` in the save's rows, older
  saves go by the distance). Faralda went home and stood in the rock of the hall by her outdoor coordinates.
- **A killing of a scene that cannot start yet** (the dragon is still in the air after a load) is tried again for 15 s, then the victim dies
  as it is (`ps_try`, `PS_LATER` in app_pair.inc.h): the Elder Scroll's vision stood still for five minutes. Not saved.
- **What a quest put on somebody** lies in the bag once, also when they fight with it (`loot_fn` in people.c).
- **Enemies come through doors** after the player (#263), guards let go (#262, `lets it go` in the log, scenario 52), Raven Rock's guards arrest
  and have a jail of their own (crime chunk v3).
- `OSK_NAV_TRACE` tells why a way was not found; the search has a time limit per frame, and what is not done goes on in the next.
- `scripts/side_quests.py --all` ends all 360 side quests of the base game (13 with a hand), `--dlc --all` all of the add-ons but the four its table
  tells of. A quest that wants another first stands in AFTER or STARTS there, what the player must be able to do in SETUP.
- Before a push run the sources through gcc (`gcc-16 -w -fsyntax-only` with the flags of build/host/compile_commands.json): the Linux build is stricter.

- **Goals of which one will do** (QOBJ FNAM 0x1, 11 quests): the journal and the messages put "OR" (setting `sOr`, in the player's language)
  before the second one (`osk_quest_objective_line`, TESV.exe 0x862790). The journal lists up to 32 goals of a quest; it was 16, the
  oldest first, and Kolbjorn Barrow has 24.

### What hides what (2027-01-01)
- Activators, containers and what a quest switches count as occluders while the cell draws them at rest; a model too big for a simple
  shape hides by its 600 (300, 150) largest triangles instead of not at all (7262 of 17792 models have a shape, 6264 before).
- The oracle has to be run with `OSK_PVS=0 OSK_OCC_NEON=1 OSK_OCC_ORACLE=15`: without `OSK_OCC_NEON` it checks the old boxes. It names
  what is hidden and yet to be seen. Harmless: a camera inside a wall, two equal models in one place, a few px through a gap.
- Slow places left in the add-ons (Vita, `pace 3 0`): Forgotten Vale (2000bb5, -8855 -9120 8868) looking west 45 fps, Volkihar Keep
  (2000803, 3808 -3968 6760) looking west 45 fps (1280 draws), Soul Cairn beside a wall of mist 51 to 57 fps (see-through layers over
  the whole picture). All others of the tour hold 60.

## 1.4 (first meant as 1.3.1) (2026-12-29; branch lead/1.3.1): the speed of 1.2 back, with the picture of 1.3

- **What had made 1.3 slow** (each measured on the Vita, none of it paid for with quality):
  - *Clouds around the mountains*: up to four layers over the whole picture. The triangles whose texture is clear everywhere are left out
    (engine/asset/fx_clear.h, fx_trim.c), and banks the graphics chip counted no pixel of are only asked about now and then (engine/gfx/gfx_unseen.h).
    How long their edges are is worked out on the IO thread (engine/asset/mesh_edge.h): read back from graphics memory it held the game up 2 to 4 ms a bank.
  - *Strips along the open edges* (mesh_brim.c) were laid on every distant mountain too; now only where another piece can meet the edge.
  - *Mountains that never go out of range*: drawn in full behind hills and walls. See "What hides" below.
  - *Shapes of what is behind something* (thread "osk_shapes") were made for things the table already knew, for ten seconds after every arrival. A thread below
    all others still costs the game's thread 1 to 4 ms a frame, through the cache they share. Now those come after the others, with long rests
    (`occ_todo[1]` in resource.c).
  - *A corpse that settles* cost 2.6 ms a frame wherever it lay: ragdoll.c `find_contacts` skips what cannot touch, and out of sight or far off it takes a quarter
    of the steps (`rag_far` in actor.c).
  - *Cloud placements*: 775 records were read in every frame. Now only their spheres are, four at a time (world_clouds.c).
  - How to measure: a profile of the simulator on the Mac (`sample PID 60 1`, both versions, the same script) shows which lines grew; only then the Vita.
    Two runs of the same script do not show the same picture: people walk up and turn the camera. Compare tours, not single views.
  - *Which clouds there are* is worked out for a wider view and kept for up to 8 frames (`clouds_look` in world.c); the renderer leaves out those beyond the
    edge. A batch no longer vanishes with its first cloud (`item_outside` in gfx_submit.c). Script word `clouds 0|1`.
  - *The game's thread*: locked doors asked about for every path (`bars_for` in nav.c keeps the answer for a while), shoulders felt for by people nobody sees
    (`body_slide`), people in each other out of sight (`OskBody.unseen`: one call of four), the texture shares counted in one frame (`share_update`: over 16),
    the hiding shapes copied anew for each frame (occ_async.c). And what 1.2 paid as well: a ray through the scene for every sound in every frame
    (`voice_mix`, 7 % of the thread; the test runs are muted and never showed it), cells of the path net the game does not have looked up in every frame
    (`stream_cells`), the floor under a goal on another storey, `locate_within`, `q3_ref_position`.
  - *What hides was collected in nearly every frame* (`oa_lasts` in world.c): 1 to 1.6 ms of the game's thread in Markarth, Riften, Windhelm, though an
    answer holds for three. Now every third frame while he stands or walks straight, every second while he turns.
  - *The text of a conversation* was laid out anew in every frame, 1 ms (`keep_quad` in swf_text.c; 1.2 as well).
  - *Mist lit by a camp fire* worked out four lamps in every pixel. For one or two it is folded into the vertices (`OSK_LAMPS` in effect2_v.cg, the same
    colours), and the triangles no lamp reaches take the program without lamps (`fx_lit_split` in gfx_submit.c, `osk_fx_split`): 0.5 ms at Ustengrav.
  - *Who attacks whom* asked for an actor's factions three times (`osk_quest_actor_aggro`); the floor under people nobody sees is felt for in one frame of four.
  - Small bone palettes, shared blocks for animated materials, and the detail control's cut rule: gfx_submit.c.
- **Known cuts** (the owner's decision, for speed; the original has them):
  - *The cloud banks around the mountains* (775 see-through models the weathers list, new in 1.3.0) are not drawn, as in 1.2: `g_osk_world_clouds` in world.c.
    Settings > Performance > Mountain Clouds draws them all the same (off unless chosen).
    With everything above they still took up to 3 ms of the graphics chip and 1 to 2 ms of the render thread in wide views (Karthwasten: 26 late frames of 540
    against 5). They are only worth trying again with much cheaper pixels: the palette read is a third of it, one triangle a bank still costs half, a branch
    round the clear pixels made it slower, a formula for the palette is off by up to 25 / 255. Half of the thread's share is fx_clear.h's lists.
    The clouds of the sky itself are not part of this.
- **Before every release** (1.3.0 went out without it): the tour of 26 places on the Vita against 1.2.0's numbers, `scripts/tour.py`, with and without the
  fourth core, in Performance and in Visuals. When it says WORSE, `scripts/profile_compare.py` shows the functions that grew. Both end with 1.
- **Menus**: the map, the lock and the books share a memory of their own again (`extra_mem_mb` 48 in quality.c, resource.c); 1.3 gave it to the world,
  so the map came late and half white and locks and books not at all. `scripts/menu_load_test.py` and the script words `want` and `menu` measure how long
  each takes. #195: ui_swf_menus.c.
- **What hides**: a mesh's hiding shape is made from its own triangles as it is loaded (engine/asset/mesh_occluder.h) and is never larger than the mesh.
  The table of 1.0 knew few walls: on top of Ustengrav everything below was drawn, 16 frames a second in Visuals. The IO thread only copies the points
  (0.01 ms), the thread "osk_shapes" does the rest (0.2 ms, 5 ms at most); grass chunks are tested as well. Without a fourth core the test runs on cores
  0 to 2 below everything else (`core3.txt`: 0 = off). Check: 74 views against an exact test, 20 % of the triangles hidden where 30 % are possible.
  A tour of 26 places in Visuals has 0 to 2 late frames in nine seconds of turning, with or without the fourth core.
- **Gates and saved games** (#184): a game saved while a gate moved loaded with gate and script at odds (`load_late` in quest_ai.c: OnLoad waits until the
  script of the move is through). `trap_right_step` lets down Saarthal's bars in games saved like that. Test: scenario 35.
  The number of part sets that 1.3.0 raised for this issue had nothing to do with it.
  Confirmed with the reporter's own saved game: all of 1.3.0's shut bars open some four seconds after it loads.
- **The wind on the way to the Throat of the World** (#198) stood after Clear Skies as well: its script asks which projectile it was hit by, and no spell or
  shout said so. `OskQuestSpellRow.projectile`, `osk_quest_actor_hit_ex`; `spell_sent_out`: Clear Skies is a spell on oneself that sends another one out.
  Test: scenario 35.
- **Enemies give up** 4096 units from where they are (combat.c). **Bodies** are picked by how they lie, not by where they stood.
- **Animals at idle markers** sleep, graze and lie (`kBeastSpots` in actor.c; clips in anims_turn.osk, stage "anims" 13). The game takes data of 1.3.0
  (12) as well, animals then stand as before: a new entry of data_check.c has `since`.
- **Compass** shows places not found yet; the **local map** has its cursor.
- **Books** (#201): `getCharBoundaries` says nothing for a letter that is not there (swf_text.c). Skyrim's own page script asks for the line after the last;
  we answered with the first line, and every book got one page more, with the whole text and its [pagebreak] tags on it. All 814 books checked.
- **Things with scripts** (#208, the Ring of Hircine): such a thing is a reference in the game wherever it is. Here only what was picked up or taken out of
  something had one, so what a quest gave, was bought or made never heard that it was worn or read. `scripted_ref`, `osk_q_own_ref` (quest_world.c); saves
  of before get theirs when it is put on. And `items_changed` (app.c) tells of what is put on from the favorites or by a script. Test: scenario 21.
- **Through a door with the player** (#202, Thorald in the rock at Northwatch Keep): everybody stood 96 to the south and the west of him, at 49 of 114 doors
  behind a wall. Now they wait where he came out until floor and walls are there, then each has a place he can walk to, at his side first
  (`beside_step` in quest_ai.c, `q3_beside` in app.c). Test: scenario 20, `IG_DOORS=120` for many doors.
- **Distant land in the walled cities** (#200): a block of it is hidden where every cell of it has ground of its own that is drawn, and nowhere else
  (`lod_block_cover` in world.c). Worlds with ground in few cells (Solitude 20 of 62) lost whole blocks: 438 in 13 worlds. Test: `land_holes` in world_stream_test.
- **What moves by itself** (idle_motion.h): hawks fly their rounds (idle_hawks.inc: the path of their model, once a second), Dwemer fans and gears turn. Their
  controllers run without a sequence, and the converter stores the rest pose. Still at rest or missing: the salmon that leap (fxambwatersalmon*, skinned: never
  converted, 225 places), swaying cobwebs, the Eye of Magnus, Solitude's strings of flags. The hawks' wings do not beat (one submesh).
- **A chair one was walking to** when called away to another place: he walked to it there (`sit_forget` in app.c). Test: called_away in ingame_guild.
- **Flames of torches on the wall** counted as smoke and were the first to go when much burned (`is_flame` in particles.c).
- **The sky** is drawn before cut-out decals (light bars, hanging roots); they showed a hole in it (gfx_submit.c).
- **Rooms**: mist and beams take the cell's own directional colour unless it is lit by the sky (230 rooms, env.c); water mirrors the cube its cell names
  (XWEM, 56 rooms) by the mean colour of its sides (`k_room_mirror` in env.c, OSK_F_EFFECT_LIGHT.w).
- **People put back at their starting place**: a quest that took over somebody far away had him set out from where the editor put him, not from where his day had him
  (`from_his_day` in quest_ai.c), and one whose move was undone walked from there (actor.c, "home again"). Pavo Attius left Left Hand Mine for his house beside
  Kolskeggr and the Forsworn killed him: the quest could not be finished. Test: ingame_placed.
- **Fights that never ended**: a save made during a fight between two others kept it for good, and every scene one of them was in held still (`fights_apart` in quest_ai.c ends
  them, in old saves too). MQ302's council never began ("Take your seat") and MQ301 stopped at the trap in 1 of 4 runs. The log says now who holds a scene up. Test: ingame_placed.
- **Dragonrend** on a dragon beyond an edge brought it down on the rocks below, for good if a quest kept it from flying (MQ301, Odahviing: 3 of 8 runs). It comes down at the quest's landing
  marker, else on the player's level all round, and one stranded on another floor takes off again (`d_forced_landing`, `d_stranded` in actor.c). Test: ingame_finish.
- **Drops of blood** on the screen are drawn as fitted octagons, not whole squares (gfx_post.c): 1.1 to 0.6 ms in a fight.
- **Markers only the editor shows** ("This should not be visible", 1352 pickaxes at ore veins, and the water carriers' spots) could be used:
  579 places offered "Use This should not be visible" beside a vein. `workers_only` in quest_use.c. Check: `hidden` in world_sweep.
- **What the crosshair is on** (`osk_witems_pick`): things were picked by spheres and the nearest won, so in a heap of sacks, on a set table or a full shelf
  the neighbour was offered (1000 of the things world_sweep tried). Now the first box (the model's bounds, where it lies now) the ray goes into comes first, then what lies
  in or on that; spheres only when no box is hit. Things without a name (the plain knife and fork) are not for the player, as in the original.
- **Holes nobody can leave** (`player_trapped`, app.c): between two cliff rocks under Fort Hraggstad (-114830 113745) the test player walked about for half an
  hour. `player_held_log` frees only who cannot move a pace. Pushed about for 10 s, leapt three times, off every path, and no way out in 16 tried ones (three steps a frame): back to the
  last path he stood on (`s_trod`).
- **Scenes that begin and end every frame** (quest_scene.c): WIDragonKilledScene's end starts it again, and with somebody dead or in a fight it ended at once,
  every frame for the rest of the quest (`scene_upset_lately`: two seconds of peace first); C04JorrvaskrCommotionActorBlock is empty and repeats: it stays on.
  Each start had everybody's package chosen anew. Look for such things with a count of the log lines of `scripts/side_quests.py --all`.
- **Who is hunted keeps looking** (`cb_hunted`, app.c): an animal's prey was asked whether it had noticed only at the moment it was picked.
  Failing that a horse, a goat, a traveller stood by until it was bitten. Asked again now while the hunter is on it.
- **Where people stroll** (`pick_wander`): a spot on the navmesh needs a floor too (beside a stair the mesh reaches into the wall: Nirya in the
  Arcanaeum). Pieces of moving things that only stand in the way have no model and ask for none (`parts_in`).
- **Merchants sell where and when their faction says** (`vendor_now`, app.c; TESV.exe 0x6b9e00, 0x5e7c30, 0x6beb80): hours, place (PLVD: a cell, round a marker, round
  where he was put down, anywhere) and the faction's own conditions. Only the hours counted before, so they sold in the street and the inn, and who has two shops (a
  spouse, a fence) opened the first in the file. Who has no chest (hunters, Dravynea, Ulundil) sells out of his own pack (`OskMerchantInfo.own`), without restocking.
  Test: `merchants` in ingame_town. Not done: a shop with a chest lists the merchant's own pack and what lies about in it as well (0x43d7e0, 0x43d150).
- **`world_sweep --only talk`** speaks to everybody in the game (4 minutes; `OSK_SWEEP_HOUR=20` for the evening): no empty, double or unfilled line is left. Without a talk are
  only those whom a script (`defaultBlockActivation`), a scene or a fight keeps from it. Trainers of the College refuse who is no member: that is the original's.
- **`world_sweep --only lines`** asks everybody every question (1,278, 4 minutes) and rents every bed; **scripts/things_sweep.py** eats, drinks and wears every
  potion, food, ingredient and enchantment (771) and compares the actor values with the records. They found:
  - an enchantment's fifth effect and later ones were cut (`OSK_ITEM_EFFECTS` 8 now, `OSK_MADE_EFFECTS` 4 for what he makes himself, as saves have it): Archmage's robes,
    Diadem of the Savant, Saarthal Amulet;
  - what is harmful in food and raw ingredients did nothing (Jarrin Root). It hurts now, he can die of it;
  - HealRate / MagickaRate / StaminaRate of things eaten (Spriggan Sap) did not reach the regeneration.
- **Two potions of a kind** (inventory.c `effect_slot`, `outdone`; TESV.exe 0x664060, 0x667300): only the same thing taken again replaces itself; of those that share a keyword and a
  value the strongest counts while it lasts; soups add up. A weak potion used to replace a strong one.
- **Resistance** (`osk_magic_resist_mult`, `resisted`; 0x6e93d0, 0x59bbc0): magic's (a poison: poison's) and the one the effect names, on all effects of a spell with a hostile one, so
  slowing, fear and staggers too. 85 % at most for the player only; at 100 % nothing takes. A Nord is slowed by frost half as much.
- **scripts/foes_sweep.py** sets every kind of enemy (889) on the player, 600 units off on open ground: does it fight, hurt, come near, take a blow, die, stay on the floor. Use a
  save of a real playthrough (mq/1/MQ105.sav), not after_dragon_rising.sav (its Mirmulnir lives: it was made by skipping ahead). What still shows (15) is explained: tiny aggro
  radii, hovering or scripted ones, dragons' bodies below the probe. It found:
  - who has a ranged spell and a blade or claws kept its distance for ever (spiders, chauruses, Dwarven spiders, storm atronachs, Falmer shamans and spellswords). Now
    `osk_combat_stands_off` decides (TESV.exe 0x7be7a0, 0x7ba520, 0x837de0): scores of blade (damage x skill x speed x style) and spell (magnitude x duration x style);
    the better one alone when the other is worth < 0.1 of it, else it closes in when its target is within its own attack range + 512, or when the blade is worth 1.5 to 2.5 times
    the spell (fCombatInventoryDesiredRangeScoreMult*). A spell that reaches under 1024 never stands off. `cb_stand`, `app_magic_npc_combat`.
- **scripts/books_sweep.py** reads all 821 books (pages, skill, tomes learnt and gone); **scripts/walls_sweep.py** stands before all 43 word walls (one more word each; what still
  shows is the maze's, which has no floor where the test looks, and Bleak Falls when Fus is known). world_sweep's `take` knows books too. They found:
  - a spell tome lying in the world was opened as a book: it is taken (TESV.exe 0x4a36f0, `readable`), and a dropped book can be read where it lies;
  - what lies on a dead body (skill books in Alftand and High Gate Ruins, notes) could hardly be picked: the limbs are met 6 units early and a thing was measured at its middle.
    `OskWorldItemTarget.met` is where the ray goes into the thing itself (`items_target`).
- **The placed dead lie as the level designers left them** (ACHR XRGD, 1,097 of them): hung in cages, on racks, curled round a note. Until now each fell from the standing pose and
  covered what lay by it (Frostflow Abyss). osk-ragdoll writes `actors/ragdoll_poses.bin` into ragdoll.osk (osk/ragdoll.h; stage "anims", format 13), `rag_lay` puts the body there
  and nothing is simulated. A row = body part, place, turn; the rows are the skeleton .nif's bodies in tree order; matrix Rx(-x) Ry(-y) Rz(-z) in the parent bone, the first one in the
  reference's heading at the reference's place (TESV.exe 0x4895d0, 0x488d60). Left to fall as before: 28 thrown about, 60 in pieces (Dwarven spheres), 60 on skeletons with other
  bodies than the game's own files have (Dwarven spiders, 34 rows). A script's `tai` keeps every corpse unseen for 30 s: do not use it for pictures of them.
- **OnReset was never sent** (`osk_quest_ref_reset` had no caller; the game: 0x4cb1c0 out of TESObjectCELL::AttachReset). A place as new after 10 / 30 days gave back its things and its dead, but
  what scripts keep stayed as it was: ore veins mined out for good (561), ambushes that had been sprung (677), traps, trip wires, soul gem traps, triggers. `cell_comes` tells the cell's things and
  the people placed there (`osk_quest_people_reset`); a cell also counts as changed when somebody in it hears OnReset. Doors stand as placed again (0x44bcf0). 91 levers and gates never come back
  (REFR flag 0x40000000): stage "records" writes that for ACTI, too. Test: scenario 1 (`OSK_INGAME_ONLY=scripts`, Halldir's Cairn). OnClose is still not sent: five books, whose OnActivate does the same.
- **The page of statistics**: 25 of its lines never counted (things made, improved and mixed, bounties, murders, assaults, trespasses, jail, words and shouts, souls, training, chests, soul gems
  used ...). They do where the game counts them. "Favorite Weapon / Spell / School / Shout" don't yet (`osk_stat_used` has no caller).
- **Perks that cast a spell did nothing** (65 entries: Paralyzing Strike, Bullseye, Warmaster, Trick Shot, Disarming Bash, Hack and Slash, Limbsplitter, Dark Souls, the Falmer's poison,
  torches' and some shields' bash). The converter had the kinds of EPFT one off: 4 is an activate choice's spell, 5 a spell, 6 a text, 7 a localized one (`OSK_PERK_PARAM_*`).
  Stage "records", format 27 (1 s); with data of 1.3.0 the game runs and these perks stay without effect. "verified" in docs/parity means a unit test: these had them.
  - Nobody asked for four others: Green Thumb (`osk_pperk_harvest`), Sinderion's Serendipity (`osk_pperk_potions_made`, 0x855290), what one casts on oneself when beginning to
    sneak (Shadow Warrior, Nightingales, 0x6abae0) and when struck at (Quick Reflexes, 0x6e3d50). Dark Souls: `also_cast` is given to whom one raises (0x6ecbb0).
  - Disarming Bash was a sure thing by hand and is the record's one in two now. An ability that raises an NPC's health, magicka or stamina does (`osk_q_actor_ability`).
  - Test: in-game scenario 24 (`OSK_INGAME_ONLY=perks`).
- side_quests.py differs from run to run: which job Aela draws (CR10), a Guild member struck in a melee (TGBan, then Delvin says nothing: TGLarceny), a victim killed before it has
  told (DBTorture*). Play such ones alone with an older sim before calling them regressions.
- **scripts/spells_sweep.py** casts every tome's spell, power, scroll, shout (at three words) and staff of the game and strikes with every enchanted weapon and poison (485) at a
  bandit; **things_sweep.py** also gives every ability, blessing, disease (`--kinds B`) and perk with an ability (`K`). What a pass leaves out is tried twice more (he can
  miss), then reported. What still shows is explained: summoned thralls' own effects, wereforms, resistances of the Nord bandit, effects round the caster. They found:
  - a second shrine's blessing, cloak or mind spell stood beside the first: MGEF flag 0x100 (`OSK_MGEF_F_ONE_OF_KIND`, start_active; TESV.exe 0x664060, 0x663cc0, 0x662c90)
    dispels what other spells left with a keyword of the new effect;
  - wards gave their pool as armour on top of the armour effect they have (92 instead of 40);
  - Extra Pockets counted twice (perk and its ability), in the load and in the menu;
  - abilities that raise health, magicka or stamina did nothing (`app_magic_ability_bonus`): Highborn worked only through the race's row.
- **Benches and beds in use** (`sit_use`, `bed_barred`; 0x73aa90, 0x739a90): who only walks to it does not hold it against the player; who works at it gets up for him; a bed with
  somebody in it is refused.
- **Dragons on a porch, a roof, a bridge** counted as flying (height over the terrain), so they took off as soon as they had landed; Dragonrend on one that had seen nobody yet was
  lost in the same frame (`dragon_behave`).
- `quest_50_full` replays journals without fighting; MQ204, MQ206 and CR02 stay red there and are finished by mq_chapters.py and side_quests.py. Yngol Barrow: the side bot's own
  jump lands behind a wall; nobody falls there on foot. Viola Giordano's and the Clan Cruel-Sea's ice stain (`whicedecal01.dds`) is missing in the original's archives too.
- `scripts/side_quests.py` plays every side quest of the base game to its end (347 of 360 alone, 13 with a hand; the 25 cut ones are listed with what in the data cuts them).
- **Stairs placed larger than made** (123, up to 1.5 times) have steps higher than the 32 units he climbs; Bthardamz's workshop held him for good. What he
  climbs grows with the scale, to 38 at most, and only onto a level top of the large thing itself (`large_step_up` in player.c). Test: game_player.
- **scripts/world_sweep.py** visits 952 places with a player that walks, takes, uses and opens. Run it without a save. One process visits twelve places and what
  happened in one can follow him to the next: repeat a find alone (`--match PLACE --only CHECK`) before believing it. The mill lever of MG02 that seems to do
  nothing does the same in the original.
- **How broken a thing is** (`osk_q_destruction_stage`, `break_damage`; TESV.exe 0x448260): scripts get how many of its stages it has passed (-1: untouched),
  not the number the stage carries in its record. The pawnbroker's urn waits for 3 and heard 2, so his quest stood still.
- **A quest's item goes into a container of the same quest** (`osk_quest_container_takes`, 0x47d070), and into no other: Klimmek's supplies, the chest on High
  Hrothgar. The side-quest player stores things without the menu, so it never saw this; `quest_things` in tests/ingame_effects.cpp uses the menu.
- **Pictures in books and notes** were not drawn at all: the Dark Brotherhood's hand, every treasure map and some twenty more were empty pages. They are in
  bookpics.osk now (shared/include/osk/bookpics.h, `osk-hud bookpics`, stage "records"), read when a page shows them. The game swaps red and blue in its PNGs,
  so the converter does too. Without the file a painted letter is a big letter, as before.
- **Names in what one reads** (`spoken_of`, `global_text` in quest.c): `<Alias=…>`, the pronouns, races and dates in letters, and names of things ("Letter
  from …"). A letter keeps its names when its quest is over (`has_note`, KV_WASALIAS). `scripts/books_sweep.py` lists pages with nothing on them, pictures that
  are missing and names not filled in.
- **Who waits sitting for the player** (template ForceGreetFromSitting and two like it, 28 packages: Balgruuf, Paarthurnax, Kodlak, Astrid, guards) has its trigger as
  "*Trigger Location" and a chair for a place; the converter read neither, so they walked up from anywhere and came along through every door (a guard of
  Solitude's docks in Dragonsreach). Stage questai 12; test `left_behind()` in ingame_effects.cpp.
- **A post named by a link** (package_records.cpp, `OSK_SCHED_F_TREE`; stage records 28). A garrison is set down in rows before its gate, and packages without a
  location (AmbushPatrolLinkedRef…, DefaultMasterPackage's tree) send each to a linked reference. Such rows were dropped as "stays near", so Fort Snowhawk stood
  outside and its necromancers never sprang their ambush. The row stays now and the tree is asked at run time. With it: links are taken by their keyword, not the
  first; levelled people have the packages of their list; who names no default package list has the game's (DOBJ PLST); a package's conditions see that package's
  data before he runs it (`pkg_conds_ok`), and IsLinkedTo knows package data. 448 people more have a routine.
- **Patrols of the day** (`walk_round` in actor.c, `osk_quest_package_round`): a guard goes from marker to marker, stands at each as long as it says (XPRD, in
  AREF's `param`; stage questai 14) and begins anew after the last; with one marker only he keeps to it. He used to stroll about at the first.
- **Who keeps quiet** (PKDT's interrupt flags, `keeps_quiet`; stage questai 13): no greeting without bit 0, no idle chatter without bit 7 (TESV.exe 0x716100,
  0x6ac730). A follower's package allows no hellos; Lydia said "I've got your back" every twenty seconds.
- **On the alert** (Actor.SetAlert, 29 scripts: the Alik'r in Whiterun, the brawl in Jorrvaskr, the jarl's children with the Ebony Blade): the weapon stays in
  hand as with the package's flag (`fill_dir`; TESV.exe 0x6dc790). The state was kept, and nobody read it.
- **The picture of a save** (PR #216, THMB, 72 KB): one saved from the journal is made when that menu has just closed (`s_since_menu` in main_vita.c).
- **Live shadows** (PR #215): the modes of 30 fps (Visuals, Battery) only; Performance keeps its paced ones (`shadows_live`). Drawn anew 30 times a second
  there too, a PS Vita went from 60 fps to 45. Where the governor has to leave things out they go in every second frame
  (`live_or_not` in gfx_shadow.c): at Ustengrav 26 of 60 frames were late before. A dragon covers 4 to 9 tiles, a pass has 4: with more of them near,
  the frame of the blur has a pass as well (`mv_more`).
- **Contributions**: #205 and #211 went in with limits (what they add costs time in every frame; both are bounded now), #210 not. Compare speeds with AI off:
  with it two runs of the same build differ by more than most changes do.
- **Known small differences** (looked at next to the original): water in caves is less clear, the floor of ice caves lighter, snow gusts stronger, no shadows
  of lamps indoors, the flames of the Dwemer fire pillars thin in Performance, the mist of Markarth's abandoned house bluish, Markarth's waterfalls pinkish.

## 1.3.0 (2026-12-28; branch lead/1.2.1, began as 1.2.1)

- **People who came back for ever** (Falkreath's priest after the funeral): a script's MoveTo held for good, so whoever walked home stood at the
  old place again. `went_on` (engine/actor/actor.c) tells the quests that he has gone on with his day (`osk_quest_ref_went_on`); never while a save loads.
- **Through walls and locked doors**: ways lead round locked doors the walker may not open (`osk_nav_set_bars`, the original's PathingLockData);
  within 2500 units of the player a body has its width (`body_slide`). Quest walks still get there when there is no other way.
  Check: `scripts/npc_moves.py SCRIPT...`.
- **Scales and fur** (issue #178): a mesh can be had in a race's own skin (`osk_res_mesh_acquire_as`, `osk_res_set_skin_look`); the skins come from
  the ARMA's NAM0/NAM1 ('ASKN'), or from chargen.osk with data from before 1.3.0.
- **Data**: records 24, actors 10, anims 10, ui 8: the converter runs these stages again and nothing else.
- **The player's height** (issue #178): `OskBodyFrame.scale`, his race's height, on foot and in the saddle.
- Console: `player.setrace KhajiitRace`.
- **Followers** (#183) sneak, draw and sheathe with the player. **Looted bodies** (#179) lose what was worn or held, for good (`osk_loot_rob`, `OskDressWho.left`).
- **Casters** (#180): creatures cast with their own clips. The T-pose itself was the renderer: effect materials on a skinned mesh (32 models: flame atronach,
  spriggans, wisp mother, storm atronach's lightning, Shadowmere, ghosts, Daedric armour ...) had vertex programs that know no bones; `effect*_skin*_v`.
- **Glow maps with an alpha test**: the program without the test reads a glow map that was not bound (spriggans, flame atronachs: yellow all over); plants and
  tested statics had no program for one (45 models, Blackreach's mushrooms among them): `glow_mapped_vl`, `lit_glow_at*_f`.
  Blended materials too (16 models: Boethiah's shrine, fireflies, wisps): `glow_mapped`.
- **People who fade** (ghosts, bodies that go, people far off) keep their hair and skin colour, face paint and glow maps: `dither_own` and
  `gfx_program_veil` (gfx_program.c), `litnm_dither_*_f`, `litnm_veil_*_f`. They turned into the plain material before.
- Script words `use @` (nearest person, dead too) and `hire @` (nearest living one).
- **Every model on the Vita**: script word `models` puts each mesh of the data through the renderer and names what does not fit (bones, maps that are read and
  not bound, stand-in programs); `scripts/vita_models.py` reads the log. Run it before a release: neither the Mac nor the tests see such faults.
- **Gaps between pieces** (PR #186): a level of detail gets the strip it lacks along the mesh's open edges as it is loaded (asset/mesh_brim.c).
- **Lockpicking** (PR #185): the pick turns about the keyhole.
- **Rain** is as often as in the original; its streaks are as wide on 960 pixels as the original's on 1920 (`precip_width`). They were half a pixel.
- **Eye adaptation measures light as Skyrim does**: every opaque program writes its light into the alpha, a pass after the scene reads it
  (docs/env/LIGHTING.md section 3). An opaque program must write `OSK_LIGHT` as its alpha, and no blend may write alpha.
- **Flicker**: script word `flicker T` watches 32 x 18 blocks of the picture for light that goes up and down again; the original has 0 to 0.04 blocks a
  frame and no blinks standing still. A tour of arrival spots at night found it steady everywhere but where people or cameras move.
- **Lit beams and mist** take their lamps' light per pixel (`*_px_*`, `gfx_program_plx`) where their triangles are
  longer than 0.6 of a lamp's reach (`EFFECT_PX_EDGE`), else per vertex: beside a waterfall in Blackreach the pixels took 21 ms. A beam has no vertex for a
  thousand units, so a window's lamp at its top lit all of it (Dragonsreach seen from below was three times too bright).
- **Shares of the texture memory** (`share_update`, `share_trim` in engine/asset/resource.c): places that ask for more than there is (Whiterun: twice as
  much) were first come, first served, and hundreds of textures stayed at 16 texels for good, among them the one that all distant mountains share.
  Now every texture asks for `R.share` of its size on screen, the largest at which all fit, and what holds more is read again smaller when something
  waits. A texture's priority is the most of its users in two windows of 16 updates; what is drawn counts as in use even where nobody touches it
  (`osk_res_mesh_emit_info`): the distant blocks never were. `tex PATH` in a test script prints it all.
- **Menus as bare text** after hours of play: what a menu could not load is asked for again (`UiSwf`), so are tables, water, shadows and camera tracks
  (`osk_rec_lookup_need`).
- **Saarthal** (#184): not mended here, see 1.3.1. **Map**: travel to a place a quest marked needs that place found, as in the original.
- **The dead** lie there when a room comes into view (PR #187). **Claw doors** (PR #188): the claw goes into the keyhole, turns and is gone.
- **Weather of another world**: a region counts in the world it names and nowhere else (TESV.exe 0x7537e0; `find_region`). The parent world's region at the same
  numbers gave Shor's Hall Skyrim's snow clouds; every walled town, Blackreach and Skuldafn have regions of their own.
- **Mountains, cliffs and big buildings stay**: what has a distant version never goes out of range (TESV.exe 0xc6c980), and the range counts from Skyrim's five
  cells, not from the three drawn here (`osk_fade_range`). 5,650 pieces went out about 4250 units from their middle with their distant ones hidden; Shor's Hall was gone.
- **Distant objects belong to a cell, not to a place** (lodblk format 4): a .bto keeps its triangles in 16 parts, one per cell the *object* belongs to
  (BSSegmentedTriShape). They were sorted by where each triangle lies: 28 % (724,000 of 2.54 million) were hidden or shown with the wrong cell, e.g. the
  walls of High Hrothgar's courtyard. meshes_lodblk.osk and lodsnow.osk are made again.
- **Effects with a light source of their own** (XEMI: window beams, fog, waterfalls; 4,446 placements) take its colour and no lamps or room light at all
  (TESV.exe 0xc75700 clears Effect_Lighting; `osk_draw_emittance`). Effects without one are lit as before.
- **Clouds around the mountains** (1.3.0 only, off since 1.3.1: "Known cuts"; env 4, `env/clouds.bin`, world_clouds.c): each weather's cloud banks, drawn at any distance. docs/env/WEATHER_NOTES.md.
  They cost up to 3 ms of GPU time (all of it pixels: up to four layers over the picture); 1.3.1 leaves out what is clear in them.
- **"Loaded" comes before anything else that happens to a thing** (`osk_q_ref_load`, quest_ai.c). Load events are handed out a few an
  update, and whoever arrived inside a trigger's volume set that off first: the word wall of the Dark Brotherhood's sanctuary keeps
  itself in a variable on OnLoad and stayed dead. Now a script hears OnLoad once a visit, before the event that touches it; also when its
  thing was away as the script began (`RS_UNLOADED`), or disabled and enabled later by its parent (`RS_LOADED_OFF`).
- **A word of power is told** (`OSK_QSVC_WORD_TAUGHT`): the shout's name, the word in dragon letters and the music, as TESV.exe's message
  0x15 and hudmenu's SHOUT_UPDATE; ui format 9 (hud.osk: `$DragonFont`). Up to 1.2 the wall taught it without a sign.
- **The effects creatures have on them by ability** (`abil`, quest_ai.c): the scripts of all their abilities, of their race's too, start
  and end with them. Art that hangs on several bones is cut into its parts, "PATH.nif@k" (`nif_parts.h`, effects format 16), each on its
  bone in place of where the file has it. What scripts put on creatures is converted (records 26, actors 12).
- **Levers and other props that hide by animation** (hkVis): doors.osk format 13, so players convert this stage again.
- Script words: `parts T` (GPU ms per kind of thing), `turn YAW PITCH YAW2 PITCH2 T`, `prop REF EVENT`, `close`. Each step's log line
  ends with what the crosshair offers ("~ Search Ash Pile").
- `vita_usb.py collect --tag T` fetches what a finished run left on the card when its Mac side was cut short.
- **Conjured creatures as in the original** (line-up part `summons`, both games side by side):
  - The art of a spell calls things out as it plays (text keys `SoundPlay.`, `Imod.`, `PlaceActor` in its nif): `osk-castart`
    writes them (castart.h v2, `OskCastEvent`), `fx_art.c` tells `art_says` (app.c). So the portal has its sounds and its flash,
    and lets the creature out at `PlaceActor` (0.33 s), not at once. The same keys sound for bound weapons, wards, runes,
    invisibility's end, illusion and the frost barrier.
  - Atronachs step out with their own clip (`osk_actors_arrives`, `anims_turn.txt`: `summon.hkx`).
  - One that goes (time up, killed, banished) is dead to everybody (quests, foes, followers) but keeps standing while it
    dissolves (`summon_fade`, `osk_actors_leaves`), and nobody can search it. The lightning it goes in blazes for a second and
    fades in its last third (`VEIL_FILM_LEAVES`). Ash piles are offered with their own name and word (`osk_quest_use_verb`). The console's `kill` leaves the health as it was.
  - What an ability shows on somebody ends when he dies unless its effect says no (MGEF flag `No Death Dispel`,
    `osk_quest_abilities_died`): draugr eyes, mist, a ghost's shader.
- **See-through bodies wear the game's own effect shader** (they had a flat tint instead, the `glow` of `osk_actors_set_glow`,
  gone now): `draw_membranes` draws it right after each see-through body, so every ghost has the bright rim and the faint body
  its record gives it. `osk_actors_opacity(ref, &film)`: the film fades with the body only below an alpha of 0.1.
- **The frost atronach's ice** (shader type 11, two layers): its skinned shader draws one, so both are blended into one texture at
  conversion (`subspec.h`, `layered_path`), BC1, half the bytes of the outer layer alone. So are ice walls, glaciers and windows
  (14 pictures, `osk-effpal --layers`; `osk_layers_key`, `layers_patch` in resource.c): the shader with both layers costs 6 ms more.
- **Tints of screen effects** (IMAD) are mixed as TESV.exe does it (0xc9fb50, 0xc9fe30, 0xc9fbd0): one mean colour of the weather's tint
  and all effects', each by its amount, as strong as the strongest; the fade colour the same way; values one effect after the
  other. Up to 1.2 the effect's tint came out a third too weak and the picture too bright. Conjuring shows it best: its
  spells have the screen effect `MAGBanishImod` (3 s; the picture gets a fifth brighter, darker, brighter again). That is the
  original's and has nothing to do with eye adaptation. MEASURED against a recording of the original, frame by frame.
- **Parts that trail behind a creature** (BSLagBoneController): a wisp mother's scarves, an ice wraith's body, a witchlight, dwarven steam.
- **Forces a model switches or fades by itself** in its particles (NiPSysModifierActiveCtlr, NiPSysGravityStrengthCtlr without a sequence).
- **Light on edges** (soft, rim and back light of furs, wings, ice; the lighting shader's flags) on creatures; ice walls' back light is not done
  (it needs new variants of the static programs).
- **Scripts' PlayImpactEffect and PlayIdleWithTarget**: the impact set of the thing hit; the paired clip of two (`osk_actors_can_pair_led`,
  script word `pair A IDLE B`). A dragon is not killed by the kill of a script's abstract effect; one that must land goes for its marker (`fly_way`).
- **What lies over models by direction** (MATO; main_snow.cpp, world_snow.c): all of them now, not only snow: ice, moss, sulfur, each with its colour
  (`osk_cover_tint`). The lichen of Falmer caves (`OSK_SNOWF_GLOW`) shines, hangs from the ceilings (its projection points up: ramp_scale < 0) and is a
  pass of its own (`draw_lichen`), indoors only: whole triangles with a vertex within the angle (TESV.exe 0xb262b0), by the rock's own texture coordinates.
  Only the bright cores of its picture are left (`|glows|2.5 200`, [ESTIMATED] from pictures of the original).
- **Marks laid on the ground and walls** (osk/placed_marks.h, app_placed_marks.inc.h): 2,533 placed TXSTs (blood, burns, giants' paint, shadowmarks,
  Falmer glow). Thrown up to 1000 units along the ref's +Y (TESV.exe 0x4dd620, 0xd15470), and as there on the triangles that are seen: `osk-snow
  --geometry` (mark_shapes.cpp) cuts them out of the STATs and the land (straw and what is covered left out, 0.5 units of simplification). The game
  reads those of the place he is in (Tamriel 1.7 MB), 48 at a time in the pool of decals; the 23 without triangles are laid by rays.
- **What a place hangs before the camera** (`FXCameraAttachScript`, 785 triggers in 629 cells; RFCT flag 2): falling leaves and needles, drifting snow,
  dust, mist, embers, drips. Now the game's own particle models in the camera's frame (y ahead, z up; TESV.exe 0x665d00), app_visual.inc.h. The big
  fogs are a hundred sheets each: more than `VEIL_ROOM` pixels, and fewer are drawn, each as thick as those it stands for (`osk_particles_fx_veil`). The room
  shrinks while frames come late (`osk_particles_veil_late`).
- **What the exact eye cost**: the pass that measures the light is a GPU scene of its own and held everything up 0.8 ms a frame: now one frame in
  eight (`LIGHT_EVERY`; each while a picture fades in). The light a solid pixel writes goes into the grade's own instruction (`osk_grade`).
  Vita, 1.2.0 / with both / before: Whiterun 58 / 57 / 54 fps, Dragonsreach 58 / 58 / 55, Windhelm 59 / 57 / 51.
- **OnUnload when a thing is switched off** (`osk_q_ref_off`): the original sends it wherever a model goes (0x4e6850). Windhelm's barricades left the
  streets with the siege, the marks that close the ways there (L_NAVCUT) stayed, and nobody found a way to the gate.
- **Numbers alone say nothing about a place** (PR #190 and what was like it): every interior starts its coordinates afresh, so somebody in another building
  stands "a few feet away". Who is heard, scripts' sounds (`sound_from`), spells scripts cast and what hangs on things ask for the place first (`space_is_here`).
- Checked against the original and right as they were: an ash pile glares white; Lydia walks off when put on the tundra.

## 1.2 (lead/1.1.4, 2026-12-27)

- **Data**: records 23, ui 7, wardrobe 1 (new stage), lodblk 3; the converter runs these parts again and what depends on them (world map), nothing else.
- **Powers** (#174): each its own recovery (TESV.exe 0x6e9550, 0x6e9670), lesser ones 3 s; hours passed by waiting, sleeping and travel run everything timed down.
- **Armour, active effects, descriptions** (#167) as the original's menus give them.
- **Graphics Mode** in Settings > Display (#168): Performance (profile `m3`, 60 fps, as ever), Visuals (`visuals`, 30 fps, everything seen much farther),
  Battery (`battery` = `m3` at 30 fps). `osk_quality_mode`, `osk_app_set_quality` (world, trees, grass, people, particles, shadows) and
  `osk_gfx_set_detail` (pacing, governor, level-of-detail errors) switch in the running game; the cell table is made for the widest at the start.
  Test step `mode 0|1|2`; quality.txt or drawdist.txt on the card win over the setting.
- **Memory for Visuals**: some 130 MB of main memory were never used. The renderer's main pool takes 64 MB of it (96 instead of 32; 32 when that
  fails) and only a profile with `extra_mem_mb` counts it in the budgets (`osk_gfx_spare_mb`, `osk_res_set_budget`). Performance keeps its budgets.
- **Grass** up to 4096 units (96 squares, the nearest missing one planted first).
- **Measured** (HARDWARE, six outdoor routes): Visuals 29.95 to 30.0 fps with GPU 14 to 33 ms; the governor's model reads 3.5 to 7 ms more than the GPU takes.
- **Edge of the real land**: covered cells next to one that is not covered keep their distant land under it, deeper by the depth bias (`land_inner`); the
  sky showed through slits there in every mode.
- **Distant water** is drawn as far as the land (it was left out beyond 22 cells, and the land has no ground under it: pale holes on the world map).
- **LiveArea** art (bg0.png, startup.png, icon0.png): the version stands in the corner of bg0.png and is written by hand for each release
  (~/.opensk/livearea/label.py on the Mac that makes the releases).
- **World map**: no sun glitter on its lakes (a pale patch in the evening), its land within 4 px of the full shape.
- **Wardrobe** (#176): `wardrobe.osk` holds the third- and first-person models of everything a playable race can wear and nobody in the game wears
  (1236 of 2167); all addons of an armour that fit the race are worn.
- **Animals** (#173): walk and run speeds by movement type; prey flees from anyone within its radius until 4096 away (0x6CFED0).
- **Arrival** (#175): people start at the seat, bed or spot of the hour, the loading screen waits for their clips (`osk_actors_arriving`, at most 2.5 s),
  nobody is moved within reach of the player's eye, horses stay where they were left.
- **PR #169-#172 (Andiweli)**: cart wheels, loading screens, Ulfric's gag, distant mountains. Changed on top: the loading screen's turn is marker x screen
  (0x87BE80), not one replacing the other, with zoom on up/down; `OSK_LODBLK_PX` is 24 (the PR: 16).

## Linux host (converters)
- **`cmake --build --preset host` failed on Linux before this**: three C++ test TUs include `engine/core/jobs.h`, whose
  `#include <stdatomic.h>` g++ cannot compile at all (GCC's header is C-only before C++23, where libstdc++ took it over).
  The header already had the right predicate for its `pending` member; the include is now inside the same
  `#if` (`OSK_JOBS_NO_C_ATOMICS`). Clang never showed it, so the Mac build was green all along; `.github/workflows/linux.yml`
  is what keeps GCC working now.
- **Compound literals are not lvalues in C++**: `(const f32[3]){hp[0] + 20000.f, ...}` compiles under clang and is
  "taking address of temporary array" under g++. Only the two with a non-constant initializer (quest_test.cpp) are
  rejected; named arrays now.
- **`default:` then a declaration** (`side_bot.inc.h`): the VitaSDK's GCC 10 refuses it (C23 allows it, host GCC 11 and
  clang accept it), so the Vita build needs a `;` after the label. Every Vita TU compiles on a Linux host now; the VPK
  still needs psp2cgc and Wine to link (`osk_shader_blob`).
- **Directory order is not a conversion input**: the four places that enumerated the Data folder for `.bsa` files used
  `readdir` order, which differs between APFS and ext4, and fed `opt.archive_files` / the LOD scan in that order.
  `oska::list_dir` (sorted) replaces them, so a converted folder does not depend on the file system that made it.
- **The `Strings` folder's case**: `StringTables::load_for_plugin` resolved the file name case-insensitively but joined
  a literal `Strings`; it now takes the Data folder and goes through `read_file_nocase`, which resolves both (the seven
  call sites lost their `+ "/Strings"`). `convert_all.py`'s `has_strings` does the same. The names of the data files
  themselves are still opened as written: a Steam copy has Skyrim's own casing.
- **Measured** (2026-12-25, GCC 11.4, Ubuntu, a Steam copy on ext4): host build clean, `ctest --preset host` 178/178,
  `convert_all.py --only records,scripts,questai,env` 0 failures, records.osk 147 tables / 33.7 MB / string failures 0.
- **First full run and verification on Linux** (2026-12-25, GCC 11.4, a Steam copy on ext4, converted onto a USB ext4
  drive): all 33 stages `@@ END ok` in 1441 s, 6.4 GB, no stage failed. `check_textures.py`: 25158 models name 12725
  textures, 10 missing, and all 10 are absent from Skyrim's own 62706 archived files (the game's own dangling
  references). `test_suite.py --skyrim-data` PASS. `ctest` 174/178, nothing skipped: `stream_readiness_real`,
  `test_bleak_falls_live`, `quest_50` and `test_scol_long_session` ran here for the first time and passed.
- **Three findings the Linux run surfaced**, none of them the converter's (conversion reports no unresolved bindings:
  51308 property values, unknown receiver type 0, unresolved dynamic name 0):
  - `save_roundtrip_real`: the saved and reloaded quest blobs differ in 3 bytes of 362619, at the same three offsets on
    every run: `RefState.flags` of refs 88, 148 and 163 gain `RS_LOADED` (`1u << 17`), which is the transient "its
    scripts were told that it loaded" bit, not saved state. Everything else round trips byte for byte. Either the
    digest should mask `RS_LOADED` or the arrival after a load sets it for refs that were not loaded when saved.
  - `sync_io_real`: one 64-byte synchronous read on the game thread per route, `combat_frame` (app.c) -> `ui_say` ->
    `ui_tab` (ui_data.c:26) -> `osk_rec_lookup_open` (rec_lookup.c:71): a lazy first-use table open. Whether it falls
    before or after route start moves with timing, so it is a real T-P4 hole that a Mac can hide.
  - `quest_50_full`: 137 quests completed with no forced stage, 4 of 74 chains with a problem. Two kinds: quests that
    stall and have to be forced (MQ104 at 60 "setters: combat", MQ204, MQ206, CR02; MQ303/MQ304 not played), and
    `script error: method call on None 'isenabled' in magictrap.firetrap @61` (MG chain 5x, DA09 6x), which is not in
    the test's `ORIGINAL_TOO` list and may belong there.
- **`test_ingame_*` has never run on Linux** before the `jobs.h` fix (they all link `ingame_harness.cpp`), and the
  harness starts 2 job workers. (`test_ingame_16_horses` failed about half the time here and on the Mac: a real fault,
  mended in 1.4, `cb_hunted`: whom an animal hunts was asked only once whether it had noticed.)
- **Paths that only ever worked on one machine**: `osk-sim`, `osk-navmesh` and `env_report` defaulted to
  `/Users/jwalr/OpenSK-Vita-data/`, so every test that takes its data from a default skipped or failed elsewhere. They
  now take `$OSK_DATA`, else `OSK_DEFAULT_DATA`, and `osk-sim` appends the trailing slash `$OSK_DATA` may lack,
  because it joins paths by concatenation. (1.1.2 solved the same thing its own way, with `OSK_DEFAULT_DATA` from
  `$ENV{HOME}` at configure time; rebased onto it, these two keep only the `$OSK_DATA` override and fall back to that
  macro rather than re-deriving `$HOME`, which would have put an absolute build-machine path into a release, where the
  macro is deliberately relative.) `scripts/test_suite.py` and `scripts/ingame_parity_test.py` hardcoded the
  macOS Steam folder; both now call `convert_all.default_data()`. `tests/stream_readiness_test.py` and
  `tests/sync_io_test.py` took the folder only as `argv[4]` and ignored `$OSK_DATA`.
- `tests/sync_io_test.py` drops `OSK_SYNC_IO_TRACE` from the child environment, so the call stacks its own failure
  message tells you to ask for never appear: run `osk-sim` yourself with `OSK_ROUTE`, `OSK_STREAM_SIM=card` and the
  variable set. Not changed.

## A faster conversion (2026-12-31, branch 1.5/fast-converter)
- **Measured** on an M4 Pro (14 cores, 48 GB), lead/1.5 at 3ef88207 and this branch one after the other, every pak byte for byte
  the same (reports and logs differ in times, paths, command lines and the order of a few lines; `opensk_manifest.txt` in its date):

  | source | before: wall / CPU | after: wall / CPU |
  |---|---|---|
  | 2011 with the DLCs | 839 s / 3995 s | 165 s / 927 s |
  | 2011 without them | 754 s / 3323 s | 160 s / 772 s |
  | Special Edition | 824 s / 4073 s | 166 s / 952 s |

- **What it is made of**: voices 345 -> 55 s and audio 39 -> 33 s beside everything else (one ffmpeg run for many files, a faster ADPCM
  search), animations 25 -> 3 s (the error check of a clip stops when it can no longer fail or pass), pvs 310 -> 142 s, and stages that
  run at the same time: `WAITS` in `convert_all.py` says who waits for what, `Gate` how many programs fit (cores, half the memory).
- **The limit is pvs**: it starts after 22 s and has the graphics card to itself at 100 % until the end; all else is done after about
  90 s. Its cost is spread evenly over the passes (depth pyramids 23 %, near occluders 30 %, visibility 12 %, ...). Tried without a gain:
  drawing occluders only where something is undecided, another depth pyramid shader, more than four queues. 73-95 % of the cube faces
  still have an undecided object in sight after all occluders are drawn, so none can be left out without another result.
- **pvs is exact only as it is**: the outcome depends in single bits on where a sample's tile lies in the picture (batches of 16) and on
  `NEAR_ANGLE` 0.10. Walls stand exactly on the near plane (z = 4), so triangles are dropped only below 3.9.
- **A new reader of a file another stage writes** needs its entry in `WAITS`; `tests/convert_schedule_test.py` checks the table against
  `must_redo`, not against what the programs really open. `OSKC_JOBS` and `OSKC_MB` try a smaller computer.
- **Not measured**: a hard disk (many programs reading at once may cost it more than it gains), and a whole conversion on Windows
  (CI builds and tests there, without the game's files).

## What hides things in caves, and menus after hours (2027-01-01, lead/1.5)
- **Occlusion test on its own thread** (`world/occ_async.c`): a cave's wall is one mesh all around, so three quarters of the triangles it
  drew lay outside the picture, and 12 to 17 shapes used up what there is time for while 400 more waited. A shape now comes in parts of
  at most 40 triangles (`OskMeshOccluderPart`: ball, sum of normals), each picked by how much of the picture it takes for its triangles;
  what the last picture had behind something is passed over; what hides others is itself tested. The shapes are no longer copied (room for
  some 34 of them): `osk_res_keep_shapes` keeps them while the job runs. Hidden draws with the oracle (`/tmp/sc/oc*`): Darkfall 39 -> 57 %,
  Karthspire 24 -> 30 %, Forebears' Holdout 34 -> 38 %, the EEC's warehouse 4 -> 8 %, Frostmere 0.2 -> 0.3 of 29 %. (The Vita's run had a limit
  of 14,336 triangles, and the answers came late too often: 9,216 since, not run there again.)
- **What it is worth**: 0.15 ms of 18 a frame on the Vita (56 places in 35 small worlds). Hidden walls cost only their vertices there. What
  puts these places at 40 to 57 fps is what is seen through: Sovngarde's fog 12.9 ms (49 sheets of cloud), Apocrypha's `fxslowdustmist`
  9.2 ms (8), the mists of Frostmere and Volkihar's courtyard. Those shaders are 17 and 21 instructions; fewer pixels would show.
- **Tried without gain**: simpler shapes (the holes between them let everything through), other weights for size against triangles, a list
  of what hides what by drawing all of it first (Darkfall 55 %, but 3 ms on the Mac).
- **#275, built-in menus after 2.7 hours**: a menu needs up to 2.8 MB of the C heap in one piece. 1.4 had 160 MB and some 10 to spare; now
  200 MB with 33 to spare, and a piece of 3.4 MB is held for the menus while none is open (`ui_swf.c`, SPARE). Two runs of 3.5 hours on the
  Mac show no leak (`OSK_SOAK`); the quest system's references and strings grow and are cleared when their tables fill.

## Last fixes before 1.5, and what the test player learnt (2027-01-01, lead/1.5)
- **Digits in the name** (#276): the keyboard of the character menu has a first row `1234567890`, in Latin and Cyrillic (`ui/racemenu.c`).
- **Caught between two slopes** (`player_trapped`, `app/app.c`): the way out was only tried from where he had stood before, so a game saved
  while caught, or one who hangs there without ever touching ground (Tel Mithryn's mushrooms, 75995 23137 2303), stayed caught. Now also
  right after loading, while hanging, and the second time whatever the test for a way says. `ingame_addons.cpp`, part `wedged`.
- **Prisoners** (#277): someone locked in stays in the cell and is spoken with through the bars. `gate_of_bars` lists the doors one
  can speak through: also 00034451, 00094a5c, 00052e9d, 040337d1.
- **The add-ons' quests with the test player**: 107 of 109 come to their end; 19 of these need a hand (a console step where a person would
  look around). The two others, `BYOHHouseBanditAttack2` and `BYOHRelationshipAdoptable`, never end in the original either. Rules added to
  `k_steps` (`host/side_puzzle.c`): amount bit 32 = on coming into the cell, whatever he came for (`item`: what must stand open for it);
  bit 64 on a VISIT = a way that begins the quest, left out once it runs. Neloth's `DLC2TTR4b` needs that: it begins on entering the
  tower and fails (stage 300) if the player goes in once more before speaking with him; so says its script.
- **Special Edition on the real Vita**: seven places in Skyrim and on Solstheim, 60 fps as with the 2011 data; heap, textures and
  shapes within their limits.
- **In-game tests and road encounters**: tests that ride or save on a road clear away travellers (`nobody_else`) and wait until nobody
  speaks to the player; a thief's holdup failed them one time in ten.
- **Effects without a magnitude** (MGEF flag 0x400) count as 1 on an actor value, though their items and spells say 0 (measured in the original:
  "Vampire Claws" makes WaterWalking 1, a potion adds 1 to WaterBreathing, Dragonhide 1 to DamageResist): `osk_mgef_worth`, used wherever
  effects are read. Without it nobody walked on water: Ahzidal's Boots, the potion, the vampire lord.
- **The player as a vampire lord**: on foot onto the water he rises and does not come down over it (IDLE `VampireLordFloatOverTheWater`); he
  wears what the script puts on him (`osk_app_beast_worn`: 02011a84, after Kindred Judgment 02011a85), and a woman has a woman's body.
  The converter adds the body of a race that scripts dress the player for, in both sexes (records 36, actors 15). `ingame_addons.cpp`, part `lord`.
- **Hangs of the quest update**: `put_step` (people taken on in their day, once an hour) asked `own_day` again for each of some 5,000 alias
  packages: up to 15 ms on the Mac in one update. Once now, and at most 250 us an update. Updates over 8 ms are always in the log.
- **No card reads in play for names and people's lists**: `osk_rec_lookup_*` takes what is outside its resident range (STRP, the lists of NPC_)
  from the copy the quest system keeps anyway (`osk_rec_lookup_set_kept`). `GetItemCount` on one person was a dozen reads, 20 ms on the Vita.
- **The value store (`qs->kv`) is looked through with `osk_q_kv_next(qs, i, KIND)`**, 64 slots at a time over a byte of kind each (`kv_kind`);
  never a plain loop over `kv_cap`. `Cell.IsInterior` asks a set made at the start (`osk_q_cells_inside`), not 200,000 references (10 ms).
  `OSK_VM_SLOW=200` logs the native functions that take longer than so many us.
- **Order of quest starts**: with a slice, starts wait in a queue. One a script stands and waits for (`Quest.Start()`, `SendStoryEventAndWait`)
  goes first and gets 1 ms a frame (`job_next`); on the Vita "Vampire Lord" waited more than 30 s behind the story manager's searches.
- **An alias "from the story event"** takes what the event names, or stays empty (TESV.exe 0x570df0); it never searches the world. Hired
  thugs came after a theft that nobody owned.
- **Giving up** (weapon put away) counts only if a guard of a hold he owes fights him or is after him; only then does the ten-minute
  `fCombatYieldRetryTime` run (TESV.exe 0x73ba00). Before, putting the sword away anywhere with a bounty used it up. #278: while a guard
  talks about the bounty nobody strikes; `ingame_fines.cpp`, part `band`.
- **Who comes after the player through a door is in the save** (chunk `CHAS`, only while somebody is on the way): the autosave behind a door
  used to lose him. `ingame_doors.cpp`, `OSK_DOOR_CASE=8`.
- **Statistics**: a quest reset takes its count back (0x6a5190, status 2), so quests are counted from their flags; "Misc Objectives Completed"
  counts objectives of miscellaneous quests, each time (0x6a52f0).
- **Actor.Kill spares** whom TESV.exe 0x6aadf0 spares (`osk_q_kill_spares`): essential people, protected ones unless the player is the killer, the
  invulnerable and children. They go down and get up. `KillEssential` is the script's own function (SetEssential(false) on the unique, then Kill).
  Before that Neloth died for good in the water of Nchardak, whose trigger kills whoever touches it (blackbooks, DLC2TTR1).
- **Where people are who have a quest's package about a place** (`osk_quest_ai_about`): where they really are while loaded, not where the package began.
- **FindRandomActor / FindClosestActor** go through the actors of the space only (`find_people`): 22 ms every 5 s at Solstheim's pillars before.
- **Test player:** a quest line that "is not begun" on a save may just lack somebody he has killed himself (Deor, protected): `who REF` says "dead".
- **Vahlok's tomb** (DLC2SV01 702): the test player strikes no statue while somebody stands behind it; Tharstan did, twice in a row, and he went
  round and round ("bot: no blow at ..."). From the save made there he got on at once. Hakon's `Kill(None)` in MQ206 87 is meant to put him down only.
- **Talking to someone asleep** is right (0x5672c0: only while they lie down or get up they can't be spoken to).

## After 1.5.0 (2027-01-01, lead/1.5.2)
- **People ran everywhere**: 4,386 of 5,961 packages have the speed "run", but TESV.exe 0x6fdc30 goes by a package's speed only with its flag
  "Preferred Speed" (0x2000), and walks otherwise; whoever follows or leads runs to catch up (from twice the distance until within it), and a fight
  has its own pace. `osk_package_speed` (osk/packages.h) is the only place that decides it. Script command `gaits T` counts who walks and who runs:
  Whiterun in the evening had 2.7 walking and 5.8 running on average, now 12 and none.
- In the in-game tests whoever goes somewhere now takes two to three times as long; somebody the player talks to waits until the menu is closed.
- **Half the frame rate for who carries a letter with a name in its title** ("Letter from <Alias=Enemy>"; since 1.4.0): the bag is weighed
  several times a frame, and for its weight each thing's whole info was made, the name too, which goes through the aliases of every quest:
  10 ms a frame on the Vita. A late game of a player's in Solitude had 32 fps, now 59. `osk_items_weight` gives the weight alone and remembers
  it for all that a bag can hold (it was read anew from the records for every sort beyond D.cache's 512); names are kept until an alias, the
  bag or two seconds have gone by. Things moved by hand are found by a count per key (`moved_find`).
- **Speed is tested with a game played for long too**: in-game test 55 (`tests/ingame_grown.cpp`) fills the bag, the things taken, moved and
  put elsewhere, the containers and the quests, and measures a frame after each (instructions, so it does not depend on what else runs). A new
  game alone never shows what goes through a whole list for each thing. What a save collects from now on belongs in there as well.
- **Special Edition's HUD**: all three bars were red and never seemed to go down (Survival Mode's loss lay over them, baked in full, over the
  empty bar too), and the button beside "Talk" had twice its size (its pictures have 64 pixels, the 2011 ones 32). The converter leaves those
  clips out and goes by the height on the stage; `osk_hud_mend_art` puts a hud.osk of 1.5.0 right while it loads, so nobody has to convert
  again. The menus were compared screen by screen and are the same size. Left: for L and R the 2019 pictures say L2/R2 where the 2011 ones
  say L1/R1 (Sony's names changed places between them).
- A late save on the Vita: script step `load NAME.sav` after `vita_usb.py run --upload`; `loadsave.txt` with a file name loads only in the intro.

## 1.6 (2027-01-02, lead/1.6)
- **Chases and crowds** (#289): who stands where round an opponent is in `actor/actor_spacing.inc.h` (TESV.exe 0x7f83e0, 0x81d020); combat styles' CSME
  is read at run time; a stagger is not begun anew by the next blow (0x6bd700); a bash reaches 141. Hunters keep their shoulders out of walls by
  steps of 41. In-game test 67, one dungeon at a time with `IG_PURSUIT`.
- **newlib has a macro `quad`**: a field or variable of that name breaks the Vita build alone.
- **Ways cost as in TESV.exe 0xb61640**: road 0.01, land 1, water 4, into and out of it 5. `ROAD_DRAW` 0.5 keeps the search small. The player's
  ways and hunts keep the old weights (`osk_nav_request_marker` is the one with roads). Navmesh stage format 5 is `navroute.osk` only (about 2 minutes);
  data from format 3 on still works, with a little less road on long ways. `osk_nav_route_held`: the last exterior's road network stays loaded indoors.
- **Leaders** (0x5bf8a0, 0x71b7a0) run only when farther from the next place on the way than the player by "Run if Behind Distance". Jog is 0.65 and
  fast walk 0.15 of the way from walk to run. Hadvar goes 268 a second (original 254 to 273), Camilla 124 (122 to 124).
- MQ102 by console: stage 20 of MQ102A or MQ102B must be done, or the guide does not get the package for the road.
- **Touches** go by finger (`touch_areas.c`), on both pads, until it is lifted. `osk_menu_let_go` comes before `osk_ui_controls_apply`: the button that
  closes a menu stays out of the game.
- **Eye adaptation** glides and swings less than the original's, as the player asked (docs/env/LIGHTING.md section 1.4): `OSK_EYE_GLIDE`, the setting
  "Eye Adaptation" (`OskUiSettings.eye_swing`, default 0.35, 1 = the original). Don't put the original's full swing back as the default.
- **No pictures by default** (main_vita.c `s_shot_count`): every start took test screenshots after 2.5, 15 and 30 s, for players too, and each stopped
  the game for 0.4 s. Only `shots.txt` and capture mode take them now. A test run that wants pictures must say so.
- **Brightness** (docs/env/LIGHTING.md section 10): gamma 1.4 - 0.8 x slider over everything, by the frame's last triangle. Full-screen steps that read
  the tile memory are paid by the instruction: `c ^ gamma` itself took 1.9 ms of GPU a frame, so it is a fitted curve. Vita3K cannot read frames back.
- **The crafting menu is live** (0x84eaf0: flags 0x6488, no pause and no saving): `osk_ui_live()`, `osk_ui_pauses()`; its item is drawn by
  `osk_gfx_submit_over` / `osk_gfx_rt_over`. It goes when the furniture state ends (0x782ab0). Any hit makes the player leave furniture; the menu stays
  until they stand (seen in the original at a forge and a vein). WarehouseCrafting is no use for attack scenes there: nothing ever reaches the player.
- **Saved while digging**: the vein was still taken after loading. `sit_forget` tells the quests that nobody sits.
- **Mannequins**: `frozen` in the directive is Actor.EnableAI(false).
- **Hearthfire's planters** give ingredients that are marked "not playable" and never listed: `add_item` lets those through.
- **A perk's activation choice** runs its spell as well as its script; Dawnguard counts a werewolf's meals in that spell (#295).
- **A spell's school** is that of its costliest effect (0x409980); powers and shouts have none. Lesser powers cost their magicka, greater ones never do.
- **Silent Roll** (`app/app_roll.inc.h`): one roll per press, only while sneaking forward, sprint's stamina cost. Original, undressed: 5.8 stamina, about
  360 units with a few steps. The first-person clip is not converted.
- The Grip perk's "Drain Blood" is never offered, as in the original. Magnitudes stop at 1e9 (`MAG_MAX`). Left out on purpose (#192): walking through a
  wall with a plate, and things doubled by a follower.
- To run the original: `slot.sh real env DYLD_INSERT_LIBRARIES=... ./Skyrim`; with the variable set outside `slot.sh` it never gets its slot.
- In-game tests: 66 mannequins, 67 pursuit, 68 stations, 69 books, 70 controls, 71 the forms' perks.
- **Frame memory is used in turn by two frames**: never recognise a draw list by its address alone. Every second frame the local map's first items were
  taken for the player's hands and drawn with the screen's viewport (#283: the map twice). `gxmcheck` now reports a viewport larger than its picture.
  `in_localmap` with `in_over` is an item over the screen's own picture, and has the screen's viewport.
- **Destruction stages** have their explosions (0x449b40), which also strike the things about them (0x7928d0): oil lights oil, a struck lamp falls.
- **Pillars and rings** whose script knows a start state are put there when their cell comes in (#287: old saves lack the pose).
- **Who hangs in a web or shackles** is taken into it before the package can seat them (`seated_held`, #286).
- **`osk_draw_shuts`** marks what closes an opening (doors, gates, puzzle rings): the governor leaves it out no sooner than a wall (#291).
- Tripwires: `asset/tripwire.h`, poses made in memory while a wire is near. In-game test 62 has all of these.
- `OSK_SHOT_LOCAL=0` makes osk-sim's `shot` take the local map (osk-sim's pictures leave out the land); `OSK_HOLES_BY=8` makes `holes_sweep.py` list what
  the governor leaves out. Brittleshin Pass has a left-over second half of navmesh in empty space: a test eye there sees nothing.
- **Attack buttons** follow AttackBlockHandler (0x774cb0): the press is the swing; held for `fInitialPowerAttackDelay` 0.3 s, then every 2.0 s, a power
  attack takes over from it; a wanted block starts at `AttackWinStart` (test 81).
- **Armour without a first-person model** uses the ordinary one (0x4a1bb0); never make up a "1stperson" name (test 82).
- **`inventory/hands.c`** keeps what the other hand held while something takes both; 12 bytes 'HAND' behind WORN in the save, absent in 1.5's (test 83).
- **A sound record with the loop flag goes on until stopped**: give it an owner, or use `osk_audio_play_desc_once`. `osk_audio_loops` lists what runs (test 84).
- **Charges**: no EAMT means no charge. ENIT's cost counts only with flag 1, else it is the sum of the effects' costs (`osk_ench_cost`). A strike works
  while charge >= floor(cost) (0x6ecc90, test 85).
- **Steep ground** (0xd632e0): under 47 degrees one walks; from 47 to 78 it holds one but cannot be climbed, and there is no jump from it; steeper is a
  wall. Horses too. Speed goes along the slope (0xdb8530). Steps count up to the step height (original: 31 yes, 38 no).
- **The land one walks on has one diagonal everywhere**, the drawn land is split like a chessboard: both as in the original. What lies on the picture of
  the ground adds `osk_collision_terrain_drawn`. `osk_collision_move_slide` takes the crease that leads farthest.
- Downhill, move level and then set the body down: moving along the ground uses up the slide's few turns beside rocks.
- In the original, `setpos` alone does not load a place's objects: `cow tamriel X Y` first. Logs of its runs: ~/.opensk/original/out/col*.
- A Vita run's pictures at frames 150, 900 and 1800 stop the game for 0.4 s each: no fault of what is measured there.
- **Places** (#297): huge objects that reach up to the player are drawn for real even when their cell is outside the 3x3 (`cell_reaches`, world.c). Effects
  that rest invisible are listed in `world_prop_seen.h`. What a script turned off or on follows it, persistent or not. `scripts/shown_check.py` compares
  every placed thing with the plugins (test 63). The first ride to Solstheim is `app_ship.inc.h`; its sounds need a new conversion. `OSK_LANDINGS=FILE`
  with scenario 78 tests any list of landing places. Windhelm's market ruins could not be reproduced.
- **Speed** (real Vita, Performance, the released 1.5.1 against this): the ride to the execution 53.4 to 55.4 fps, late frames 15.9 % to about 10 %; what is left there
  is the graphics chip (about 18 ms in the last stretches). Helgen 58 to 59, from Riverwood to Whiterun 60. In-game test 72 holds down what the ride costs the CPU.
- **What a script switches names its object**: `osk_q_ref_said` or `osk_q_bump_enable_ref`; a change without one has every object of the neighbourhood judged again.
  Cells that have been read are taken in one step a frame, the closest first. People far off think in turn (`schedule.c`).
- `actorlod` is stage format 2 (a finer level for worn meshes with very many triangles); older data keeps working without it. The Vita build stops when a main shader
  grows (`scripts/check_gxp.py`).
- Tried and dropped: foliage front to back, the chip's visibility test, coarser riders (0.6 ms, but visible), joint shadow tiles. `gxmcheck` still reports an older
  `vertex-wait`.
- **A power attack's cry** comes with the swing (`cry_attack`, TESV.exe 0x7445c0), once for a blow.

## 1.7: Survival Mode (2027-01-02, docs/survival/README.md)

- The Special Edition's own plugin (`ccQDRSSE001-SurvivalMode.esl` and its archive, after the three DLCs) is converted like a DLC. Its
  scripts run as they are; what they ask the game itself for is in app_survival.inc.h. Without the plugin nothing of it shows.
- Abilities: MAX_ABILITIES is 128 now. Survival holds many at once, and the ones past the old limit were lost without a word.
- A spell cast through a quest alias goes to who the alias holds. `app_magic_timed_av`: what a timed effect adds to a value.
- Base, maximum and current values are three things: a script that lowers the maximum (cold, hunger) must not touch the base, and
  drains that only lower the current value are left alone by it (`app_magic_spare_drains`, `live_av_added`, `live_av_full`).
- Who falls out of the world is put back (`player_fell_out`).

## 1.7: what issue #307 was about (2027-01-03)

- A line said by a marker or a thing (Meridia at her statue) was heard by nobody: dialogue.c `listener_dist2` asked for an actor.
- engine/ui/name_keys is the keyboard of the race menu and of "Rename Item" (TRIANGLE at the enchanting table). It is drawn over the
  movie by `osk_ui_over_build`.
- An ENCH of type 12 (a staff's spell) is never learnt.
- Activators whose script plays a clip that moves them up (`OSK_QDO_OPENS`, `osk_q_opens`) stay as the clip left them.
- A beam whose art is a model (`k_beam[]` in app_magic.c) is scaled along y to where it ends: the model's own length is in the table.
- Arrows: TESAmmo::Clone3D (0x496250) takes the quiver away for one, and "ArrowN" and up for N. osk-mesh writes those as
  "<path>#<n>" (OSK_STACK_KEY) to picked.osk, osk-physics gives each its body, `items_stack_key` picks one.
- XRGD of a container, a static or a plant is the pose it was left in: osk-mesh --picked writes it as a mesh of its own
  ("<path>#p<hash>") and "posed/refs.tbl" says which ref has which. Poses within 8 units of the model's own are left out (books).
- What is left of ghosts begins at no size and grows over 3.3 s; here it is posed as its loop starts, at full size from the first frame.
- Test: scenario 86, and 7 for the table.
