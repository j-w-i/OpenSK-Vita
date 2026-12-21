#!/usr/bin/env bash
# C2: the furniture drawn from a model named "*marker.nif" (the forges, the Skyforge, smelters, tanning racks, wall
# shackles) without a whole reconversion. A reconversion (convert_all.py, STAGE_FORMAT world/world2/meshes 3/3/4) does the
# same by itself; this is for a data folder or a memory card that should keep its big meshes.osk and textures.osk.
#
# Writes into OUT (never into the data folder):
#   meshes_fix.osk         the models whose name says "marker" but which have shapes that are drawn, and the textures of
#                          theirs that BASE's textures.osk lacks (the game mounts meshes_fix.osk after meshes.osk)
#   meshes_fix_nonrender.txt   the ones whose every shape is editor-only (their refs stay markers)
#   world_tamriel.osk worlds.osk interiors.osk   the world, with those refs drawn, laid out as BASE's are
# Then copy the four .osk files over the card's (back the card's copies up first).
#
#   OSK_FIX_OUT=~/somewhere scripts/build_furniture_fix.sh [BASE=~/OpenSK-Vita-data]
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DATA="${SKYRIM_DATA:-$HOME/Library/Application Support/Steam/steamapps/common/Skyrim/Data}"
BASE="${1:-${OSK_DATA_DIR:-$HOME/OpenSK-Vita-data}}"
OUT="${OSK_FIX_OUT:?set OSK_FIX_OUT to a new output dir}"
OUT="${OUT%/}"
B="$ROOT/build/host/tools/oskc"
mkdir -p "$OUT"
[ "$(cd "$BASE" && pwd -P)" != "$(cd "$OUT" && pwd -P)" ] || { echo "refusing: output = base data dir" >&2; exit 2; }
cmake --build "$ROOT/build/host" --target osk-world osk-mesh osk-tex >/dev/null
W="$OUT/.fix.scratch"; rm -rf "$W"; mkdir -p "$W/mesh" "$W/tex"

# 1. every placed model with "marker" in its file name that is not under markers/ or editor/ and not marker*.nif
"$B/osk-world" --lang English --data "$DATA" --world Tamriel --whole --out "$W/probe.osk" >/dev/null
"$B/osk-world" --lang English --data "$DATA" --all-worlds --exclude-worlds CWTestHold,CWSiegeTestWorld,FXLightWorldSpace,Tamriel \
  --out "$W/probe2.osk" >/dev/null
"$B/osk-world" --lang English --data "$DATA" --all-interiors --out "$W/probe3.osk" >/dev/null
cat "$W"/*meshes_needed.txt | grep -i 'marker[^/]*\.nif$' | grep -v -E '/markers/|^meshes/editor/|/x?marker[^/]*\.nif$' |
  sort -u >"$W/all.txt"
python3 "$ROOT/scripts/pak_missing.py" "$W/all.txt" "$BASE/meshes.osk" >"$W/list.txt" # those BASE has are drawn already
echo "models named marker: $(wc -l <"$W/all.txt"), not in $BASE/meshes.osk: $(wc -l <"$W/list.txt")"

# 2. their meshes (osk-mesh lists the editor-only ones in meshes_nonrender.txt), the textures BASE lacks
"$B/osk-mesh" --outdir "$W/mesh" --data "$DATA" --list "$W/list.txt" --out "$W/mesh/meshes.osk" >/dev/null
python3 "$ROOT/scripts/pak_missing.py" "$W/mesh/textures_referenced.txt" "$BASE/textures.osk" "$BASE/menu_textures.osk" >"$W/tex.txt"
python3 "$ROOT/scripts/pak_merge.py" "$OUT/meshes_fix.osk" "$W/mesh/meshes.osk" \
  $( [ -s "$W/tex.txt" ] && "$B/osk-tex" --outdir "$W/tex" --data "$DATA" --list "$W/tex.txt" --out "$W/tex/tex.osk" >/dev/null && echo "$W/tex/tex.osk" )
cp "$W/mesh/meshes_nonrender.txt" "$OUT/meshes_fix_nonrender.txt"

# 3. the world with the bounds of BASE's meshes and the new ones (each pak's folder gives its meshes_nonrender.txt)
cp "$OUT/meshes_fix.osk" "$W/mesh/meshes_fix.osk"
MP="$BASE/meshes.osk,$W/mesh/meshes_fix.osk"
cp "$BASE/mesh_variants.txt" "$OUT/" 2>/dev/null || true
"$B/osk-world" --lang English --data "$DATA" --mesh-pak "$MP" --world Tamriel --whole --out "$OUT/world_tamriel.osk" >/dev/null
"$B/osk-world" --lang English --data "$DATA" --mesh-pak "$MP" --all-worlds --exclude-worlds \
  CWTestHold,CWSiegeTestWorld,FXLightWorldSpace,Tamriel --exclude-pak "$OUT/world_tamriel.osk" --out "$OUT/worlds.osk" >/dev/null
"$B/osk-world" --lang English --data "$DATA" --mesh-pak "$MP" --all-interiors --out "$OUT/interiors.osk" >/dev/null
# 4. in the payload order of BASE's (relayout_paks.sh, T-R2: the stream thread coalesces reads in first-use order)
for p in world_tamriel worlds interiors; do
  [ -f "$BASE/$p.osk" ] || continue
  python3 "$ROOT/scripts/pak_merge.py" --like "$BASE/$p.osk" "$W/$p.osk" "$OUT/$p.osk" >/dev/null && mv "$W/$p.osk" "$OUT/$p.osk"
done
rm -rf "$W" "$OUT"/*meshes_needed.txt "$OUT"/*textures_needed.txt "$OUT"/*_report.txt "$OUT"/*_refs.csv "$OUT/mesh_variants.txt" \
  2>/dev/null || true
ls -la "$OUT"
