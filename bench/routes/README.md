# Benchmark routes

Scripted runs through the real slice. `engine/app/route.c` plays them back in both executables
(osk-sim and OpenSKVita.vpk) and writes per-frame results. Run them with `scripts/bench_slice.sh`.
On a real Vita, see "Benchmarking on a real Vita" in PERFORMANCE_BASELINE.md.

| Route | Mode | Recorded | What it stresses |
|---|---|---|---|
| `riverwood_bridge_idle` | walk | 30 s | Noise floor: default spawn by the Riverwood bridge, no input |
| `riverwood_walk` | walk | 14 s | Running (370 u/s) along Riverwood's main street to the north exit: detail cells, static collision, footsteps (re-authored for collision, T-P2) |
| `riverwood_whiterun_flythrough` | free | 27 s | Streaming: ~50,000 units at ~2000 u/s, about 600 units above the road to Whiterun |
| `whiterun_plains_vista` | free | 20 s | LOD: pan over the Whiterun plains from 1200 units above the ridge |
| `riverwood_interior` | walk | 22 s | Interior (Sleeping Giant Inn, CELL 0x133C6): travel in through the loading state, walk the main hall: point lights, rooms, collision |
| `whiterun_city` | free | 24 s | City density in another worldspace (WhiterunWorld, `world` travel): gate → Plains District market → Wind District → toward Dragonsreach, then a look back over the city; HOST 400–1000 draws, 340–590k tris |
| `riverwood_approach` | free | 22 s | Streaming readiness (T-S1): fly in from the west at ~1000 u/s, descend into Riverwood, turn and hold; pair with OSK_STREAM_SIM=card (host) / stream_sim.txt (Vita) for card-like IO. Readiness columns: refs_placeholder (must be 0), refs_wait_tex, scene_complete, incomplete_ms |

## File format

Plain text, one directive per line, `#` starts a comment. A file can hold several routes, each
starting with `route NAME`; they run one after another. On the Vita, `ux0:data/opensk/route.txt` is
such a file (`cat bench/routes/*.route > route.txt`).

```
route NAME            # [A-Za-z0-9_-]; names the output files
mode walk|free        # walk: the player runs the path with collision; free: debug camera, no collision
dt 0.0333333          # fixed simulation step (default 1/30); 0 = use the real frame time
warmup 6              # seconds at the start pose before recording starts (streaming settles)
hour 12               # game hour at the start; held for the whole route unless "time_lock off"
time_lock on|off      # default on
weather 0x0000081A    # force a weather (WTHR form id, hex); omit for the climate's choice. The sky transitions
                      # from the previous weather (Skyrim sw); "weather 0x0000081A instant" switches at once (fw)
duration 30           # recorded seconds (default: time of the last waypoint)
requires FEATURE      # skip the route unless the build supports FEATURE (route.c has_feature: "interior")
interior 0x000133C6   # play inside this interior CELL (osk_app_travel, like a door); waypoints are cell-local and
                      # the first waypoint's Z is the floor (no terrain to snap to). The next exterior route
                      # travels back out and snaps to the ground.
lookahead 80          # walk: carrot distance (units) ahead of the path projection (default 80)
stuck 3               # walk: end the route early when the player gains < 32 units in this many seconds
                      # (default 3; 0 = never); logged as "walk blocked at X Y" + summary tracking.blocked
console T LINE        # a console line T seconds into the warm-up (at most 4), e.g. "console 6 player.placeatme
                      # 00045C69 4": four fire warlocks 200 units in front of where the player looks
                      # (bench/routes_magic/plains_mages.route)
wp T X Y Z YAW PITCH  # waypoint at T seconds; Z = number or "ground"; YAW = degrees clockwise
                      # from north, or "path" (face the direction of travel); PITCH in degrees
```

### Playback

The route only produces controller input (sticks, buttons); it never moves the camera directly, so it
exercises the same code as a player. Input is computed from the previous frame's camera and player
position, inverting the stick response curves in `game/settings.c` defaults.

- **free**: the camera reaches the waypoint pose of the next frame exactly up to stick and button
  limits (horizontal moves are continuous; vertical L/R moves are on/off, so expect up to ~50 units of
  error at high speed; `track_err` column). In `path` mode the pitch follows the flight path plus the
  waypoint pitch as an offset. Before recording, the player is teleported to the first waypoint,
  stands for 1 s, then the free camera flies to the start pose and waits until `warmup` has passed.
- **walk**: the player follows the polyline (waypoint Z ignored) at walk (< 200 u/s scheduled), run
  or sprint (> 435 u/s) pace. Collision makes the exact timing impossible, so the route ends at
  `duration` once the last waypoint is reached (timeout 1.5 x duration + 10 s, logged), or early when
  the stuck detector fires. **Static collision (R1) is real:** every walk segment must be passable for a
  24-unit capsule with margin, and corners must not hide props (the carrot cuts corners by up to
  `lookahead`). The old riverwood_walk line hit a cabbage cart + boardwalk edge and wedged (T-P2,
  BENCHMARK_RESULTS.md). Author walk routes from a collision probe and check them on the host first
  (`OSK_ROUTE=file osk-sim`, same player path as Vita3K/hwsim):
  `osk-sim --probe X0 Y0 X1 Y1 STEP [--probe-interior CELL] | grep '^MAP' > map.txt`, then
  `bench/routes/plan_walk.py map.txt --speed 370 X,Y X,Y ...` (riverwood_walk = probe
  `20500 -45750 23900 -41500 40`, points `21300,-45440 22600,-44550 23620,-41820`; the interior route =
  probe `-1400 -1400 1400 1000 50 --probe-interior 133C6`, `--speed 80 --z 0`).
- **warm-up**: sim time (`warmup` x `dt`), then additionally until the app reports no loading transition
  and no collision-active cell waiting for payloads (at most 30 s more, logged), so slow storage (hwsim, a
  memory card) cannot start a route with the player frozen or without walls. Routes are deterministic in
  sim time; host, Vita3K and hwsim produce the same player path (max 0.3 units apart, CSV rounding).
- **demos**: the Vita main's opt-in demos (`autoui.txt`, `dialogue_demo.txt`) do not inject input while
  a route runs (they did before T-P2: the Q2 dialogue demo pressed DOWN = sneak during the routes).
- With a fixed `dt` the frame count of a free route is exactly `duration / dt`. Streaming and IO are
  still real-time, so what is resident at a given frame can vary between runs.

## Output (per route)

`bench_<route>_frames.csv` and `bench_<route>_summary.json`, written to `$OSK_ROUTE_OUT` (host) or
`ux0:data/opensk/` (Vita). `scripts/bench_slice.sh` moves them to `<out>/<route>/frames.csv`,
`summary.json` and adds `meta.json` (build, machine, label).

CSV columns (one row per recorded frame; `bench/host/bench_compare.py` reads `*_ms` as zones):

| Column | Meaning |
|---|---|
| `frame_ms` | frame-to-frame time (profiler; includes vsync wait on the Vita, 30 Hz sleep pacing on the host) |
| `cpu_ms` | Vita: `frame_sim` zone + `OskRenderStats.cpu_submit_ms` (excludes the vsync wait inside the `gfx` zone); host: `osk_prof_last_cpu_ms()` (= osk_app_frame) |
| `stream_ms` .. `audio_ms` | app zones (`env` is inside `game`) |
| `gfx_ms`, `gfx_submit_ms` | Vita: whole gfx zone (begin/submit/end, may include waiting), `OskRenderStats.cpu_submit_ms` |
| `draw_calls`, `triangles`, `program_changes`, `texture_changes` | Vita: `OskRenderStats`; host: world draw items (no GPU stats) |
| `visible_objects`, `refs_pending`, `cells_queued` | world: visible refs, visible refs waiting for meshes (pop-in), detail cells waiting |
| `mesh/tex/terrain_resident_kb`, `gpu_mem_used_kb`, `mem_main_used_kb` | residency per type, GPU pools (Vita), tagged main memory |
| `stream_read_kb`, `stream_queue` | KiB read this frame, requests queued + in flight |
| `stream_stalls` | stream requests that completed this frame **late: >= 256 ms after the request (~8 frames at 30 Hz)** |
| `cell_heap_stalls`, `budget_stalls`, `res_failures` | world cell heap full, residency issue blocked by budget or GPU heap, resources failed |
| `alloc_failures` | `cell_heap_stalls` + 1 if the draw list overflowed + `gpu_alloc_failures` |
| `gpu_alloc_failures` | renderer heap allocations that failed although the residency budget allowed them (OskResStats, T-P2) |
| `gpu_us` | GPU frame time from notifications (Vita, 0 if unknown; meaningless in Vita3K) |
| `ub_binds`, `sort_us`, `draw_us` | Vita: OskGfxExtraStats material UB rebinds, submit key build + sort, draw loop (E4; timings meaningless in Vita3K) |
| `cam_x/y/z`, `track_err` | pose and distance from the scheduled path (not metrics; ignored by the compare tool) |

The JSON follows the profiler summary schema in `bench/host/README.md` (`window`, `zones`,
`counters`) plus `label`, `platform`, `route`, `cpu` (avg/p50/p95/p99/1%/0.1% low of `cpu_ms`),
`window.p50_ms`, `window.low01_ms` (0.1% low), `stream.late_requests`, `alloc_failures`,
`resident_peak_kb`, `mem_tags_kb`, `tracking`. Statistics use the profiler's definitions.

## Labels

Set automatically on the device: `HOST` (osk-sim), `EMULATOR` (Vita3K: `scripts/bench_slice.sh`
copies a `bench_emulator` marker file), `PREDICTED` (hwsim fork: `bench_predicted` marker),
`HARDWARE` (a Vita with `ur0:tai/config.txt` or `ux0:tai/config.txt`, i.e. taiHEN), else
`UNVERIFIED`. `bench_slice.sh` also forces the label of the target it ran. Never delete the marker
logic to make emulator numbers look like hardware.
