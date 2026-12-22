#!/usr/bin/env bash
# Stage a HARDWARE benchmark run on a Vita mounted over USB (VitaShell USB mode, ux0 = the mounted volume).
#
#   scripts/stage_vita_hw.sh /Volumes/<vita> [--matrix] [--no-routes] [--paks [--voices]] [--pak NAME]...
#
#   copies build/vita/engine/app/OpenSKVita.vpk -> ux0:/OpenSKVita.vpk (install it from VitaShell)
#   writes ux0:data/opensk/route.txt (all bench/routes/*.route) unless --no-routes
#   --matrix  creates an empty ux0:data/opensk/gpu_matrix.txt (E5 GPU attribution matrix after the routes)
#   --paks    copies converted paks from $OSK_DATA (default /Users/jwalr/OpenSK-Vita-data) whose size or content differs
#             (temp name + rename; personal-use copy to the user's own device, never redistributed);
#             voices_quests.osk + voices_generic.osk (about 2.3 GB) only with --voices; --pak NAME (repeatable) always copies that pak, even at the
#             same size (T-R2 re-laid-out paks keep their size)
#   always removes bench_emulator / bench_predicted markers (they would mislabel a hardware run) and the T-P3 A/B
#   markers log_sync / gfx_gpu_timing_raw; with routes, creates gfx_gpu_timing (30) if missing
#   --full    T-WORLD whole-game data set: paks from $OSK_DATA (default ~/OpenSK-Vita-data-full) into
#             ux0:data/opensk_full/ (the slice paks in ux0:data/opensk stay untouched), writes
#             ux0:data/opensk/data_root.txt = ux0:data/opensk_full/ (the app then mounts the whole-game paks) and, with
#             routes, the whole-map routes (OSK_ROUTES_DIR default bench/routes_full). Without --full, data_root.txt is
#             removed (slice paks again). ~4 GB; voices_quests / voices_generic.osk only with --voices.
# Collect afterwards: copy ux0:data/opensk/{log.txt,bench_*,gpu_matrix*}.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# T-WORLD: route folder (default bench/routes; whole-map routes: OSK_ROUTES_DIR=bench/routes_full)
RDIR="${OSK_ROUTES_DIR:-bench/routes}"; case "$RDIR" in /*) ;; *) RDIR="$ROOT/$RDIR" ;; esac
VOL="${1:?usage: stage_vita_hw.sh /Volumes/<vita> [--matrix] [--no-routes] [--paks [--voices]]}"; shift
matrix=0 routes=1 paks=0 voices=0 force=" " full=0
while [ $# -gt 0 ]; do
  case "$1" in --matrix) matrix=1 ;; --no-routes) routes=0 ;; --paks) paks=1 ;; --voices) voices=1 ;;
    --pak) force="$force$2 "; paks=1; shift ;; --full) full=1 ;; *) echo "unknown: $1" >&2; exit 2 ;; esac
  shift
done
[ -d "$VOL/data" ] || { echo "no data/ folder on $VOL: is the Vita's ux0 mounted?" >&2; exit 2; }
VPK="$ROOT/build/vita/engine/app/OpenSKVita.vpk"
[ -f "$VPK" ] || { echo "build the VPK first: cmake --build --preset vita" >&2; exit 2; }
D="$VOL/data/opensk"
mkdir -p "$D"
PD="$D" # pak folder
if [ "$full" = 1 ]; then
  PD="$VOL/data/opensk_full"
  mkdir -p "$PD"
  echo "ux0:data/opensk_full/" > "$D/data_root.txt"
  [ -n "${OSK_ROUTES_DIR:-}" ] || RDIR="$ROOT/bench/routes_full"
else
  rm -f "$D/data_root.txt"
fi
cp "$VPK" "$VOL/OpenSKVita.vpk"
if [ "$routes" = 1 ]; then cat "$RDIR"/*.route > "$D/route.txt"; else rm -f "$D/route.txt"; fi
if [ "$matrix" = 1 ]; then : > "$D/gpu_matrix.txt"; else rm -f "$D/gpu_matrix.txt"; fi
rm -rf "$D/bench_emulator" "$D/bench_predicted"
# T-P3: route GPU timing samples on (period 30, clean method); A/B markers off (async log, clean timing)
if [ "$routes" = 1 ] && [ ! -e "$D/gfx_gpu_timing" ]; then echo 30 > "$D/gfx_gpu_timing"; fi
rm -f "$D/log_sync" "$D/gfx_gpu_timing_raw"
copied=()
if [ "$paks" = 1 ]; then
  if [ "$full" = 1 ]; then SRC="${OSK_DATA:-$HOME/OpenSK-Vita-data-full}"; else SRC="${OSK_DATA:-/Users/jwalr/OpenSK-Vita-data}"; fi
  for f in "$SRC"/*.osk; do
    b=$(basename "$f"); case "$b" in *batched*) continue ;; voices_quests.osk|voices_generic.osk) [ "$voices" = 1 ] || continue ;; esac
    a=$(stat -Lf %z "$f"); c=$(stat -f %z "$PD/$b" 2>/dev/null || echo -1)
    # same size is not same content: re-laid-out paks (textures.osk <-> textures_tail.osk) are permutations. Compare the
    # first and last MB too (the index is at the end) and always the small paks in full.
    if [ "$a" = "$c" ]; then
      same=1
      if [ "$a" -lt 16777216 ]; then cmp -s "$f" "$PD/$b" || same=0
      else
        cmp -s -n 1048576 "$f" "$PD/$b" || same=0
        [ "$same" = 1 ] && { cmp -s <(tail -c 1048576 "$f") <(tail -c 1048576 "$PD/$b") || same=0; }
      fi
      [ "$same" = 1 ] && case "$force" in *" $b "*) ;; *) continue ;; esac
    fi
    echo "copy $b ($a bytes)"
    cp -L "$f" "$PD/$b.part" || { echo "copy failed: $b (USB dropped? reconnect and re-run; finished paks are skipped)" >&2; exit 1; }
    mv "$PD/$b.part" "$PD/$b"; copied+=("$b")
  done
fi
sync
if [ ${#copied[@]} -gt 0 ]; then # read every copied pak back from the card (not from the Mac's cache)
  "$ROOT/scripts/verify_vita_card.py" "$PD" "$SRC" "${copied[@]}" || { echo "VERIFY FAILED: do not run the game on this card" >&2; exit 1; }
fi
echo "staged: build $(git -C "$ROOT" rev-parse --short HEAD), routes=$routes matrix=$matrix full=$full (paks in ${PD#$VOL/})"
df -h "$VOL" | tail -1
