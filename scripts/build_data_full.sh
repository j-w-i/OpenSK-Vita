#!/bin/sh
# T-WORLD: the WHOLE game world for the Vita, written to a SEPARATE data folder (default ~/OpenSK-Vita-data-full).
# NEVER point this at ~/OpenSK-Vita-data: the lead's Vita runs and the tests use the slice paks there (the script
# refuses that folder).
#
#   scripts/build_data_full.sh            all stages (~10-20 min HOST, see BENCHMARK_RESULTS.md T-WORLD)
#   OSK_FULL_OUT=/path scripts/build_data_full.sh
#   OSK_SKIP_MESHES=1 / OSK_SKIP_COLLISION=1 / OSK_SKIP_NAVMESH=1 / OSK_SKIP_CLONE=1 / OSK_SKIP_RELAYOUT=1  skip stages
#
# Stages (each pak is written as NAME.tmp and renamed into place):
#  1. world passes, lists only: world_tamriel.osk (whole Tamriel: osk-world --whole), worlds.osk (every other exterior
#     worldspace with cells: city worlds, Blackreach, Sovngarde, ...; test/FX worlds excluded; payloads already in
#     world_tamriel.osk skipped), interiors.osk (osk-world --all-interiors, door links to every converted cell)
#  2. meshes.osk + textures.osk from every list (+ sky, LOD terrain, grass meshes)
#  3. world passes again with meshes.osk (real reference spheres, editor-only meshes -> markers)
#  4. collision.osk for every placed mesh
#  5. navmesh.osk for every worldspace + every interior
#  6. textures_tail.osk
#  7. the whole-game paks that do not depend on the region (records, scripts, env, anims, actors, audio, player) are
#     APFS-cloned (cp -c: copy-on-write, independent files) from the slice folder ~/OpenSK-Vita-data, read only.
#  8. access-order layout (osk-pakorder) of the streamed paks (scripts/relayout_paks.sh on this folder)
# Reads the Skyrim LE install read-only.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OSK_FULL_OUT:-$HOME/OpenSK-Vita-data-full}"
SLICE="${OSK_SLICE_DATA:-$HOME/OpenSK-Vita-data}"
case "$(cd "$(dirname "$OUT")" 2>/dev/null && pwd)/$(basename "$OUT")" in
  "$(cd "$SLICE" 2>/dev/null && pwd)") echo "build_data_full: refusing to write into the slice folder $SLICE" >&2; exit 2 ;;
esac
DATA="${SKYRIM_DATA:-$HOME/Library/Application Support/Steam/steamapps/common/Skyrim/Data}"
B="$ROOT/build/host/tools/oskc"
export OSK_DATA_OUT="$OUT" SKYRIM_DATA="$DATA"
cmake --preset host >/dev/null && cmake --build --preset host >/dev/null
mkdir -p "$OUT"
T0=$(date +%s)
stage() { echo "== [$(( $(date +%s) - T0 ))s] $*"; }
publish() { mv -f "$OUT/$1.tmp" "$OUT/$1"; }
# test / FX worldspaces (no player access): CWTestHold, CWSiegeTestWorld, FXLightWorldSpace
EXCL="CWTestHold,CWSiegeTestWorld,FXLightWorldSpace,Tamriel"

world_passes() {
  "$B/osk-world" --data "$DATA" --world Tamriel --whole --out "$OUT/world_tamriel.osk.tmp" > "$OUT/log_world_tamriel.txt"
  publish world_tamriel.osk
  "$B/osk-world" --data "$DATA" --all-worlds --exclude-worlds "$EXCL" --exclude-pak "$OUT/world_tamriel.osk" \
    --out "$OUT/worlds.osk.tmp" > "$OUT/log_worlds.txt"
  publish worlds.osk
  # interiors: exit 3 = some requested cell not found (never with --all-interiors)
  "$B/osk-world" --data "$DATA" --all-interiors --out "$OUT/interiors.osk.tmp" > "$OUT/log_interiors.txt"
  publish interiors.osk
  # quadrants whose land the game does not draw (the walled cities' ground is meshes)
  "$B/osk-world" --data "$DATA" --land-hide "$OUT/landhide.osk.tmp" >> "$OUT/log_worlds.txt"
  publish landhide.osk
  "$B/osk-world" --cell-water "$OUT/cellwater.osk.tmp" --paks "$OUT/worlds.osk,$OUT/world_tamriel.osk" >> "$OUT/log_worlds.txt"
  publish cellwater.osk
  "$B/osk-world" --data "$DATA" --lights "$OUT/lights.osk.tmp" >> "$OUT/log_worlds.txt"
  publish lights.osk
}

stage "1/8 world passes (lists)"
# texture-swapped models (MODS alternate textures): the world passes below pick the file up from the out folder
"$B/osk-world" --data "$DATA" --mesh-variants "$OUT/mesh_variants.txt" | tail -1
world_passes
tail -1 "$OUT/log_world_tamriel.txt"; tail -1 "$OUT/log_worlds.txt"; tail -1 "$OUT/log_interiors.txt"

if [ "${OSK_SKIP_MESHES:-0}" != 1 ]; then
  stage "2/8 meshes + textures (all lists)"
  [ -f "$OUT/env_textures_needed.txt" ] || cp "$SLICE/env_textures_needed.txt" "$OUT/" 2>/dev/null || true
  LISTS=""
  for l in meshes_needed.txt worlds_meshes_needed.txt interiors_meshes_needed.txt; do
    [ -f "$OUT/$l" ] && LISTS="$LISTS --list $OUT/$l"
  done
  TLISTS=""
  for l in textures_needed.txt worlds_textures_needed.txt interiors_textures_needed.txt env_textures_needed.txt; do
    [ -f "$OUT/$l" ] && TLISTS="$TLISTS --tex-list $OUT/$l"
  done
  # shellcheck disable=SC2086
  "$B/osk-mesh" --outdir "$OUT" --data "$DATA" --variants "$OUT/mesh_variants.txt" $LISTS --prefix meshes/sky --prefix meshes/landscape/grass \
    --out "$OUT/meshes.osk.tmp" --textures --tex-out "$OUT/textures.osk.tmp" $TLISTS > "$OUT/log_meshes.txt" 2>&1
  publish meshes.osk
  publish textures.osk
  tail -3 "$OUT/log_meshes.txt"
fi

stage "3/8 world passes (real bounds, editor-only meshes -> markers)"
world_passes

LISTS=""
for l in meshes_needed.txt worlds_meshes_needed.txt interiors_meshes_needed.txt; do
  [ -f "$OUT/$l" ] && LISTS="$LISTS --list $OUT/$l"
done
if [ "${OSK_SKIP_COLLISION:-0}" != 1 ]; then
  stage "4/8 collision (every placed mesh)"
  # shellcheck disable=SC2086
  "$B/osk-collision" --outdir "$OUT" --data "$DATA" $LISTS --out "$OUT/collision.osk.tmp" > "$OUT/log_collision.txt" 2>&1
  publish collision.osk
  tail -2 "$OUT/log_collision.txt"
fi

if [ "${OSK_SKIP_NAVMESH:-0}" != 1 ]; then
  stage "5/8 navmesh (every worldspace + interior)"
  WARGS="--world Tamriel:-128:127:-128:127"
  for w in $(awk '/^world .* x\[/{print $2}' "$OUT/log_worlds.txt"); do WARGS="$WARGS --world $w:-128:127:-128:127"; done
  # shellcheck disable=SC2086
  "$B/osk-navmesh" --data "$DATA" --interiors-pak "$OUT/interiors.osk" $WARGS --out "$OUT/navmesh.osk.tmp" > "$OUT/log_navmesh.txt" 2>&1
  publish navmesh.osk
  tail -2 "$OUT/log_navmesh.txt"
fi

if [ "${OSK_SKIP_CLONE:-0}" != 1 ]; then
  stage "7/8 region-independent paks: APFS clones from $SLICE (read only)"
  for p in records.osk scripts.osk env.osk anims.osk actors.osk actors_npc.osk actors_npc_tex.osk actors_static.osk \
           actors_static_tex.osk actor_records.osk sounds.osk music.osk voices.osk voices_quests.osk voices_generic.osk soundscape.osk \
           player_anims.osk player_skin.osk; do
    if [ -f "$SLICE/$p" ]; then rm -f "$OUT/$p"; cp -c "$SLICE/$p" "$OUT/$p" 2>/dev/null || cp "$SLICE/$p" "$OUT/$p"; fi
  done
fi

stage "6/8 texture tails"
TAILIN=""
for p in actors_static_tex.osk actors_npc_tex.osk; do [ -f "$OUT/$p" ] && TAILIN="$TAILIN $OUT/$p"; done
# shellcheck disable=SC2086
"$B/osk-textail" --out "$OUT/textures_tail.osk" $TAILIN "$OUT/textures.osk" >/dev/null

if [ "${OSK_SKIP_RELAYOUT:-0}" != 1 ]; then
  stage "8/8 access-order layout (relayout_paks.sh --data $OUT)"
  OSK_DATA_OUT= "$ROOT/scripts/relayout_paks.sh" --data "$OUT/" --no-build --publish > "$OUT/log_relayout.txt" 2>&1 || {
    echo "build_data_full: relayout failed (see $OUT/log_relayout.txt); paks stay in conversion order" >&2; }
  rm -f "$OUT"/*.pre-r2
fi
stage "done"
ls -la "$OUT"/*.osk
du -sh "$OUT"
