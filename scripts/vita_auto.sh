#!/usr/bin/env bash
# Unattended HARDWARE benchmark run on a real PS Vita over WiFi: build, deploy, run, wait, collect, import.
#
#   scripts/vita_auto.sh [--ip IP] [--no-build] [--no-matrix] [--no-routes] [--paks [--voices]] [--pak NAME]...
#                        [--timeout MIN] [--sound] [--allow-dirty] [--dry-run] [--file NAME=CONTENT]... [--upload FILE]... [--tag TAG]
#
# One-time Vita setup (see docs/VITA_AUTOMATION.md): vitacompanion 1.05 user plugin in ur0:tai/config.txt *main
# (FTP server on port 1337, command server on port 1338, keeps the Vita awake), WiFi on, OpenSK installed once
# from the VPK (title OSKV00001). The Vita IP is taken from --ip, $VITA_IP, or .vita_ip (git-ignored); without one
# the local /24 is scanned for port 1338 and the result is saved to .vita_ip.
#
# Paks over WiFi are limited to 64 MB per run (Vita WiFi measured 3-75 KB/s; a 340 MB upload broke). Larger sets go
# over USB with scripts/stage_vita_hw.sh (the script prints the exact command); --wifi-big overrides.
# Steps:
#   1. build the VPK (cmake --build build/vita), check_no_gl; the build id must be a clean commit (no "+") so
#      results are labelled exactly (--allow-dirty overrides)
#   2. keep the ELF of the deployed build in build/vita_deployed/<id>/ (crash dumps are symbolised against it)
#   3. kill OSKV00001, upload eboot.bin into ux0:app/OSKV00001/ (no VPK reinstall), --paks uploads changed paks
#      (changed = different size); --pak NAME (repeatable) always uploads that pak, e.g. after a same-size
#      re-layout (scripts/relayout_paks.sh, T-R2)
#   4. archive leftover results on the Vita, write the triggers: route.txt, gpu_matrix.txt, autoexit.txt, mute.txt
#   5. launch OSKV00001, then poll every 20 s: run_done.txt = finished; a new ux0:data/psp2core-*.psp2dmp = crash
#      (the engine watchdog turns a main loop stuck for 45 s into a crash dump: crashed thread osk_watchdog);
#      log.txt not growing for 5 min = hang; Vita unreachable for 2 min = offline; --timeout (default 45 min);
#      log.txt is mirrored to build/vita_deployed/<id>/live/ while it grows
#   6. download results to bench/hardware/engine_<date>_<id>[_crash|_hang]/; finished runs are imported
#      (bench_slice.sh import + gpu_matrix_report.py), crashes are symbolised (scripts/vita_core.py)
#   7. remove the triggers (a manual launch goes to the title screen again with sound), kill the app, silent macOS
#      notification
# --upload FILE (repeatable) uploads FILE into ux0:data/opensk/ under its own name (data from other folders, e.g.
#   --upload ~/OpenSK-Vita-data-hud/hud.osk); it stays on the Vita.
# --file NAME=CONTENT writes an extra trigger into ux0:data/opensk/ for this run only (A/B experiments, e.g.
#   --file lod_switch_cells.txt="5 8 32" --tag lod5832); --tag is appended to the result folder name.
# T-WORLD whole-game data (paks staged by USB: scripts/stage_vita_hw.sh --full): data_root.txt is removed before every
#   run (slice paks by default); add --file data_root.txt=ux0:data/opensk_full/ and OSK_ROUTES_DIR=bench/routes_full to
#   run on the whole-game paks.
# --quiet MIN (default 6): no contact with the Vita at all for that long after the launch, then one listing every 3 minutes.
#   2026-12-10: the Vita's storage locked up and its system software restarted several times; the first time while a file
#   was being uploaded during a run, and all FTP runs inside the Vita's system shell. Set it to the run's expected length.
# --staged: launch only what is already on the card (copied over USB): no eboot upload, no trigger changes.
# Labels: results are HARDWARE. Never edit them by hand; BENCHMARK_RESULTS entries are written from the outputs.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# T-WORLD: route folder (default bench/routes; whole-map routes: OSK_ROUTES_DIR=bench/routes_full)
RDIR="${OSK_ROUTES_DIR:-bench/routes}"; case "$RDIR" in /*) ;; *) RDIR="$ROOT/$RDIR" ;; esac
TITLE=OSKV00001
FTP_PORT=1337 CMD_PORT=1338
R=/ux0:/data/opensk
PENDING="$ROOT/build/vita_deployed/pending_triggers"
extra=() tag="" force_paks=() uploads=() wifi_big=0
ip="${VITA_IP:-}" build=1 matrix=1 routes=1 paks=0 voices=0 timeout_min=45 mute=1 allow_dirty=0 dry=0 quiet=6 staged=0 eboot=1
while [ $# -gt 0 ]; do
  case "$1" in
    --ip) ip="$2"; shift ;;
    --no-build) build=0 ;;
    --no-matrix) matrix=0 ;;
    --no-routes) routes=0 ;;
    --paks) paks=1 ;;
    --pak) force_paks+=("$2"); paks=1; shift ;;
    --upload) uploads+=("$2"); shift ;;
    --wifi-big) wifi_big=1 ;;
    --voices) voices=1 ;;
    --timeout) timeout_min="$2"; shift ;;
    --sound) mute=0 ;;
    --quiet) quiet="$2"; shift ;;
    --staged) staged=1 ;;
    --no-eboot) eboot=0 ;;
    --allow-dirty) allow_dirty=1 ;;
    --dry-run) dry=1 ;;
    --file) case "$2" in *=*) extra+=("$2") ;; *) echo "--file needs NAME=CONTENT" >&2; exit 2 ;; esac; shift ;;
    --tag) tag="_$2"; shift ;;
    -h|--help) awk 'NR>1 && !/^#/{exit} NR>1' "$0"; exit 0 ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done
log() { printf '[vita_auto %s] %s\n' "$(date +%H:%M:%S)" "$*"; }
die() { log "ERROR: $*"; notify "OpenSK Vita run failed: $*"; exit 1; }
notify() { osascript -e "display notification \"$1\" with title \"OpenSK-Vita\"" >/dev/null 2>&1 || true; }

# ---- Vita discovery / connectivity ----
cmd() { printf '%s\n' "$*" | nc -w 5 "$ip" "$CMD_PORT" 2>/dev/null || true; }
# A flaky WiFi link drops single probes (seen 2026-12-09: 1 of 5 fail at 60-230 ms RTT), so try 4 times.
cmd_ok() { local t; for t in 1 2 3 4; do nc -z -G 3 "$ip" "$CMD_PORT" >/dev/null 2>&1 && return 0; sleep 1; done; return 1; }
if [ -z "$ip" ] && [ -f "$ROOT/.vita_ip" ]; then ip=$(tr -d ' \n' < "$ROOT/.vita_ip"); fi
if [ -z "$ip" ] || ! cmd_ok; then
  [ -n "$ip" ] && log "no vitacompanion at $ip:$CMD_PORT, scanning the local network"
  me=$(ipconfig getifaddr en0 2>/dev/null || ipconfig getifaddr en1 2>/dev/null || true)
  [ -n "$me" ] || die "no local IPv4 address (WiFi off?)"
  net=${me%.*}
  ip=$( (seq 1 254 | xargs -P 64 -I{} sh -c "nc -z -G 1 $net.{} $CMD_PORT >/dev/null 2>&1 && echo $net.{}" || true) | head -1)
  [ -n "$ip" ] || die "no Vita with vitacompanion found on $net.0/24 (Vita on WiFi? plugin installed? see docs/VITA_AUTOMATION.md)"
  echo "$ip" > "$ROOT/.vita_ip"
  log "found the Vita at $ip (saved to .vita_ip)"
fi
FTP="ftp://$ip:$FTP_PORT"
# a hung FTP server (2026-12-10) accepts the connection and then says nothing: give up after 30 s without data
cf() { curl -s -S --connect-timeout 10 --speed-limit 1 --speed-time 30 --retry 2 --ftp-method nocwd "$@"; }
# one listing while the game runs: one connection, 20 s at most, no retries; fails when the Vita does not answer
poll_ls() { curl -s --connect-timeout 10 --max-time 20 --ftp-method nocwd "$FTP/$1/" 2>/dev/null; }
ls_size() { awk -v n="$1" '$9==n { print $5; exit }'; }
ftp_ls() { cf "$FTP/$1/" 2>/dev/null || true; }                       # LIST output of a Vita directory
ftp_size() { ftp_ls "$(dirname "$1")" | awk -v n="$(basename "$1")" '{ f=$9; for (i=10;i<=NF;i++) f=f" "$i; if (f==n) { print $5; exit } }'; }
ftp_get() { cf -o "$2" "$FTP/$1"; }
ftp_quote() { cf -o /dev/null "$@" "$FTP/"; }                          # -Q commands against the server root
ftp_rm_all() { local a=() f; for f in "$@"; do a+=(-Q "*DELE $R/$f"); done; ftp_quote "${a[@]}" >/dev/null 2>&1 || true; }
ftp_rm() { ftp_quote -Q "*DELE $1" >/dev/null 2>&1 || true; }
ftp_put_text() { printf '%s' "$2" | cf -T - "$FTP/$1"; }
ftp_put() { # atomic-ish: upload to .part, then replace (sceIoRename does not overwrite)
  local src="$1" dst="$2" try=1
  ftp_rm "$dst.part"
  until cf -C - -T "$src" "$FTP/$dst.part"; do    # flaky WiFi: resume (SIZE + APPE) up to 8 times
    [ $try -ge 8 ] && return 1
    log "upload interrupted, resuming ($try/8)"; try=$((try + 1)); sleep 5
  done
  [ "$(ftp_size "$dst.part")" = "$(stat -Lf %z "$src")" ] || { log "size mismatch after upload of $dst"; return 1; }
  ftp_quote -Q "*DELE $dst" -Q "RNFR $dst.part" -Q "RNTO $dst" || return 1
}

log "Vita at $ip"
[ "$dry" = 1 ] && log "dry run: no build, upload or launch" && ftp_ls "$R" | tail -5 && exit 0

# ---- 1-2: build ----
if [ "$build" = 1 ]; then
  log "building the VPK"
  cmake --build "$ROOT/build/vita" -j10 >/dev/null 2>&1 || cmake --build "$ROOT/build/vita" -j10 2>&1 | tail -20
  "$ROOT/scripts/check_no_gl.sh" >/dev/null || die "check_no_gl failed"
fi
EBOOT="$ROOT/build/vita/engine/app/eboot.bin" ELF="$ROOT/build/vita/engine/app/osk"
[ -f "$EBOOT" ] && [ -f "$ELF" ] || die "no Vita build (cmake --preset vita && cmake --build build/vita)"
id=$(sed -n 's/^#define OSK_BUILD_ID "\(.*\)"/\1/p' "$ROOT/build/vita/generated/osk_build_id.h" 2>/dev/null)
[ -n "$id" ] || die "no build id (build/vita/generated/osk_build_id.h)"
case "$id" in *+) [ "$allow_dirty" = 1 ] || die "build $id has uncommitted changes: commit first (or --allow-dirty)" ;; esac
DEP="$ROOT/build/vita_deployed/$id"
mkdir -p "$DEP" && cp "$ELF" "$EBOOT" "$DEP/"
log "build $id (ELF kept in build/vita_deployed/$id)"

if [ "$staged" = 0 ]; then
# ---- 3: deploy ----
cmd "kill $TITLE" >/dev/null; sleep 2
if [ "$eboot" = 1 ]; then # --no-eboot: the card already has this build (the size check below still runs)
  log "uploading eboot.bin"
  ftp_put "$EBOOT" "/ux0:/app/$TITLE/eboot.bin" || die "eboot upload failed"
fi
[ "$(ftp_size "/ux0:/app/$TITLE/eboot.bin")" = "$(stat -f %z "$EBOOT")" ] || die "eboot size mismatch after upload"
if [ "$paks" = 1 ]; then
  SRC="${OSK_DATA:-/Users/jwalr/OpenSK-Vita-data}"
  listing=$(ftp_ls "$R")
  todo=() todo_bytes=0
  for f in "$SRC"/*.osk; do
    b=$(basename "$f"); case "$b" in *batched*) continue ;; voices_quests.osk|voices_generic.osk) [ "$voices" = 1 ] || continue ;; esac
    a=$(stat -Lf %z "$f")
    c=$(printf '%s\n' "$listing" | awk -v n="$b" '$9==n {print $5}')
    forced=0
    for fp in ${force_paks[@]+"${force_paks[@]}"}; do [ "$fp" = "$b" ] && forced=1; done
    [ "$a" = "$c" ] && [ $forced = 0 ] && continue
    todo+=("$f"); todo_bytes=$((todo_bytes + a))
  done
  if [ "$todo_bytes" -gt $((64 * 1048576)) ] && [ "$wifi_big" = 0 ]; then
    names=""; for f in ${todo[@]+"${todo[@]}"}; do names="$names --pak $(basename "$f")"; done
    die "$((todo_bytes / 1048576)) MB of paks to upload: too slow over Vita WiFi (HARDWARE 2026-12-08: 3-75 KB/s, a 340 MB upload broke). Use USB: VitaShell USB mode, then scripts/stage_vita_hw.sh /Volumes/<vita> --no-routes$names ; or pass --wifi-big"
  fi
  for f in ${todo[@]+"${todo[@]}"}; do
    b=$(basename "$f")
    log "uploading $b ($(($(stat -Lf %z "$f") / 1048576)) MB)"
    ftp_put "$f" "$R/$b" || die "upload of $b failed"
  done
fi

for f in ${uploads[@]+"${uploads[@]}"}; do
  [ -f "$f" ] || die "--upload: $f not found"
  log "uploading $(basename "$f") ($(($(stat -Lf %z "$f") / 1024)) KB)"
  ftp_put "$f" "$R/$(basename "$f")" || die "upload of $f failed"
done

# ---- 4: device prep ----
listing=$(ftp_ls "$R")
old=$(printf '%s\n' "$listing" | awk '{print $9}' | grep -E '^(bench_.*\.(csv|json)|gpu_matrix\.csv|gpu_matrix_meta\.json|run_done\.txt)$' || true)
if [ -n "$old" ]; then
  arch="$R/old_$(date +%Y%m%d_%H%M%S)"
  log "archiving $(echo "$old" | wc -l | tr -d ' ') leftover result files to ${arch#/}"
  ftp_quote -Q "*MKD $arch" >/dev/null 2>&1 || true
  for f in $old; do ftp_quote -Q "RNFR $R/$f" -Q "RNTO $arch/$f" >/dev/null 2>&1 || true; done
fi
ftp_rm_all log.txt bench_emulator bench_predicted log_sync gfx_gpu_timing_raw autostart.txt capture.txt dialogue_demo.txt \
         autocombat.txt autoloot.txt automagic.txt autoui.txt autoracemenu.txt data_root.txt shots.txt hud_demo.txt \
         intro.txt route_shots.txt
# Triggers of an earlier run that was stopped before its cleanup (2026-12-10: a left-over route_shots.txt made a later run
# take screenshots nobody asked for)
[ -s "$PENDING" ] && ftp_rm_all $(cat "$PENDING")
: > "$PENDING"; for kv in ${extra[@]+"${extra[@]}"}; do echo "${kv%%=*}" >> "$PENDING"; done
if [ "$routes" = 1 ]; then ftp_put_text "$R/route.txt" "$(cat "$RDIR"/*.route)"; else ftp_rm "$R/route.txt"; fi
if [ "$matrix" = 1 ]; then ftp_put_text "$R/gpu_matrix.txt" ""; else ftp_rm "$R/gpu_matrix.txt"; fi
[ "$routes" = 1 ] && [ -z "$(ftp_size "$R/gfx_gpu_timing")" ] && ftp_put_text "$R/gfx_gpu_timing" "30"
ftp_put_text "$R/autoexit.txt" "1"
if [ "$mute" = 1 ]; then ftp_put_text "$R/mute.txt" "1"; else ftp_rm "$R/mute.txt"; fi
for kv in ${extra[@]+"${extra[@]}"}; do ftp_put_text "$R/${kv%%=*}" "${kv#*=}"; log "trigger ${kv%%=*} = '${kv#*=}'"; done
# These triggers finish on their own (run_done.txt); menu captures take 32 seconds after app initialization.
self_ending=0
for kv in ${extra[@]+"${extra[@]}"}; do case "${kv%%=*}" in intro.txt|autoracemenu.txt|capture.txt|menus_demo.txt|menu_script.txt) self_ending=1 ;; esac; done
if [ "$routes" != 1 ] && [ "$matrix" != 1 ] && [ "$self_ending" != 1 ]; then
  for kv in ${extra[@]+"${extra[@]}"}; do ftp_rm "$R/${kv%%=*}"; done
  die "nothing to run (--no-routes and --no-matrix without an intro.txt / autoracemenu.txt / capture.txt / menus_demo.txt trigger)"
fi
fi # staged
dumps_before=$(ftp_ls /ux0:/data | awk '{print $9}' | grep -E '^psp2core-.*\.psp2dmp$' || true)

# ---- 5: run ----
log "launching $TITLE (routes=$routes matrix=$matrix, timeout ${timeout_min} min)"
# Pauses: the shell (which hosts vitacompanion) crashed twice on 2026-12-10, once 4 s after a launch that came right behind
# a burst of FTP connections (error history C0-15008-4 / 0x808D0007, "this system will restart"; no game dump).
sleep 4
cmd "nosleep on" >/dev/null; sleep 1   # vitacompanion: no auto-standby (off by default; after 30 idle minutes the Vita
cmd "screen on" >/dev/null; sleep 1    # suspended the app ~13 s after launch: every thread frozen, no dump, 2026-12-08)
cmd "launch $TITLE" >/dev/null
t0=$(date +%s) last_size=-1 last_change=$t0 status="" offline=0
LIVE="$ROOT/build/vita_deployed/$id/live"; mkdir -p "$LIVE"; rm -f "$LIVE/log.txt"   # log mirrored while running
sleep 5
log "no contact for $quiet min"; sleep $((quiet * 60))
while :; do
  now=$(date +%s)
  # The Vita's FTP server runs inside its system shell: poll gently. Two listings per round, one at a time; no port probe.
  if ! list=$(poll_ls "$R"); then
    # WiFi drops of a few minutes happen (2026-12-09: 4 min, the run finished meanwhile on the Vita): keep waiting
    # (VITA_AUTO_OFFLINE_MIN, default 3 min, checked once a minute) and do not count the time as a hang
    offline=$((offline + 1)); last_change=$now
    [ "$offline" -gt "${VITA_AUTO_OFFLINE_MIN:-3}" ] && { status=offline; break; }
    printf '\r[vita_auto] Vita not answering (%d), waiting ' "$offline"; sleep 60; continue
  fi
  [ "$offline" -gt 0 ] && log "Vita answers again"; offline=0
  if [ -n "$(printf '%s\n' "$list" | ls_size run_done.txt)" ]; then status=done; break; fi
  if dumps=$(poll_ls /ux0:/data); then
    new_dump=$(comm -13 <(printf '%s\n' "$dumps_before" | sort) \
                        <(printf '%s\n' "$dumps" | awk '{print $9}' | grep -E '^psp2core-.*\.psp2dmp$' | sort) | head -1)
    if [ -n "$new_dump" ]; then sleep 10; status=crash; break; fi
  fi
  size=$(printf '%s\n' "$list" | ls_size log.txt); size=${size:-0}
  # log.txt is the first thing the game writes: none after 90 s = it never started (2026-12-10, system error)
  if [ "$size" = 0 ] && [ $((now - t0)) -ge 90 ]; then status=nostart; break; fi
  if [ "$size" != "$last_size" ]; then last_size=$size last_change=$now; fi
  if [ $((now - last_change)) -ge 360 ]; then status=hang; break; fi
  if [ $((now - t0)) -ge $((timeout_min * 60)) ]; then status=timeout; break; fi
  printf '\r[vita_auto] running %3d min, log %6d KB ' $(((now - t0) / 60)) $((size / 1024))
  sleep 180
done
echo
log "run ended: $status after $((($(date +%s) - t0) / 60)) min"

if [ "$status" = offline ] || [ "$status" = nostart ]; then
  # the Vita's system software may be down: no more traffic. The results stay on the card; the pending-trigger list makes
  # the next run remove this run's triggers.
  notify "OpenSK Vita run $status (build $id)"
  log "ERROR: run stopped ($status); nothing collected, look at the Vita before the next run"
  exit 1
fi

# ---- 6: collect ----
suffix=""; [ "$status" = done ] || suffix="_$status"
OUT="${VITA_AUTO_OUT:-$ROOT/bench/hardware}/engine_$(date +%Y%m%d_%H%M)_${id}${tag}${suffix}"
mkdir -p "$OUT"
# screenshots show converted game assets: they go to a folder OUTSIDE the repository (never committed)
SHOTS="${VITA_AUTO_SHOTS:-$HOME/OpenSK-Vita-shots}/$(basename "$OUT")"
for f in $(ftp_ls "$R" | awk '{print $9}' | grep -E '^(bench_.*\.(csv|json)|gpu_matrix\.csv|gpu_matrix_meta\.json|run_done\.txt|heartbeat\.txt|log\.txt|(rm_)?shot_[0-9]+\.bmp)$' || true); do
  dst="$OUT/$f"; case "$f" in *.bmp) mkdir -p "$SHOTS"; dst="$SHOTS/$f" ;; esac
  if ftp_get "$R/$f" "$dst"; then ftp_rm "$R/$f"; else log "warning: could not download $f (left on the Vita)"; fi
done
if grep -q "storage_error" "$OUT/run_done.txt" 2>/dev/null || grep -qE "pak: (TOC read failed|bad header)" "$OUT/log.txt" 2>/dev/null; then
  status=storage; log "ERROR: the Vita could not read a pak: $(grep -aE "pak: (TOC|bad header)|storage read error" "$OUT/log.txt" | head -3)"
fi
[ -d "$SHOTS" ] && log "screenshots: $SHOTS (outside the repository)"
if [ ! -f "$OUT/log.txt" ] && [ -f "$LIVE/log.txt" ]; then
  cp "$LIVE/log.txt" "$OUT/log.txt"; log "Vita unreachable at collection: kept the log mirrored during the run"
fi
if [ "$status" = crash ]; then
  ftp_get "/ux0:/data/$new_dump" "$OUT/$new_dump" || true
  python3 "$ROOT/scripts/vita_core.py" --all "$OUT/$new_dump" "$DEP/osk" > "$OUT/crash.txt" 2>&1 || true
  cat "$OUT/crash.txt"
fi
if ls "$OUT"/bench_*_summary.json >/dev/null 2>&1; then
  "$ROOT/scripts/bench_slice.sh" import "$OUT" --out "$OUT/summary" 2>&1 | sed -n '/^| route/,/^$/p'
fi
if [ -f "$OUT/gpu_matrix.csv" ]; then
  python3 "$ROOT/scripts/gpu_matrix_report.py" "$OUT" -o "$OUT/gpu_matrix_report.md" >/dev/null && log "GPU matrix report: ${OUT#$ROOT/}/gpu_matrix_report.md"
fi

# ---- 7: cleanup ----
names=(route.txt gpu_matrix.txt autoexit.txt mute.txt); for kv in ${extra[@]+"${extra[@]}"}; do names+=("${kv%%=*}"); done
ftp_rm_all "${names[@]}"
rm -f "$PENDING"
cmd "kill $TITLE" >/dev/null
log "results: ${OUT#$ROOT/} (label HARDWARE, build $id, status $status)"
notify "OpenSK Vita run $status (build $id)"
[ "$status" = done ]
