#!/bin/sh
# One-command offline conversion of everything the vertical slice uses (owner: lead; B5 2026-12-08).
# Reads the user's Skyrim LE install read-only; writes paks to $OSK_DATA_OUT (default ~/OpenSK-Vita-data).
#
# Every pak is written under a temporary name and renamed into place when complete (other agents and Vita3K read
# the paks concurrently). Skip slow stages with OSK_SKIP_AUDIO=1, OSK_SKIP_ANIM=1, OSK_SKIP_COLLISION=1,
# OSK_SKIP_RECORDS=1, OSK_SKIP_ENV=1, OSK_SKIP_ACTORS=1, OSK_SKIP_NAVMESH=1, OSK_SKIP_VOICES_GENERIC=1,
# OSK_SKIP_RELAYOUT=1 (stage 10, T-R2 access-order layout of world/interiors/meshes/textures/collision paks). Only publish
# paks whose converter you changed (and only from a branch that is up to date with main): a stage run from an older converter overwrites newer shared data.
# The world passes also write the v1.4 landscape payloads (tree LOD, water, grass; tools/oskc/B6_FORMAT_NOTES.md) and
# list the tree LOD atlas, water noise textures and grass meshes for stage 5.
#
# Order matters:
#  1. world passes (Tamriel region, interiors, WhiterunWorld): cells + the *_meshes_needed / *_textures_needed lists
#  2. env.osk (+ env_textures_needed.txt: sky / cloud textures)
#  3. anims.osk (OSKS skeletons; osk-skin binds palettes to them)
#  4. actors.osk (skinned NPC body / head / armour / clothes; + actors_textures_referenced.txt)
#     4b. actors_npc_tex.osk (A1, scripts/build_actor_tex.sh): every texture actors_npc.osk references
#  5. meshes.osk + textures.osk from all lists + sky meshes (+ meshes_nonrender.txt)
#  6. world passes again: reference spheres from the real mesh bounds, editor-only meshes become markers
#  7. collision.osk, records.osk, audio
#  8. voices_quests.osk + voices_generic.osk (H3): every voice line somebody in the game can speak that voices.osk lacks, selected from the
#     records v1.4 dialogue tables + actor tables (needs records.osk, actor_records.osk, voices.osk from earlier stages);
#     budget OSK_VOICES_GENERIC_BUDGET_MB (default 0 = none; the whole game is about 2.3 GB), no lip payloads. Report: voices_generic.osk_report.txt
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
# default: the shared data dir (also from git worktrees, whose parent is not the project parent)
if [ -n "${OSK_DATA_OUT:-}" ]; then OUT="$OSK_DATA_OUT"
elif [ -d "$HOME/OpenSK-Vita-data" ]; then OUT="$HOME/OpenSK-Vita-data"
else OUT="$(cd "$ROOT/.." && pwd)/OpenSK-Vita-data"; fi
DATA="${SKYRIM_DATA:-$HOME/Library/Application Support/Steam/steamapps/common/Skyrim/Data}"
B="$ROOT/build/host/tools/oskc"
export OSK_DATA_OUT="$OUT" SKYRIM_DATA="$DATA"
cmake --preset host >/dev/null && cmake --build --preset host >/dev/null
mkdir -p "$OUT"
T0=$(date +%s)
stage() { echo "== [$(( $(date +%s) - T0 ))s] $*"; }
# publish NAME: move $OUT/NAME.tmp over $OUT/NAME (atomic rename on the same filesystem)
publish() { mv -f "$OUT/$1.tmp" "$OUT/$1"; }

world_passes() {
  sh "$ROOT/scripts/convert_world.sh" >/dev/null
  sh "$ROOT/scripts/convert_interiors.sh" >/dev/null
  sh "$ROOT/scripts/convert_whiterun.sh" >/dev/null
}

stage "1/7 world passes (lists)"
world_passes

if [ "${OSK_SKIP_ENV:-0}" != 1 ]; then
  stage "2/7 env"
  "$B/osk-env" --data "$DATA" --out "$OUT/env.osk.tmp" >/dev/null
  publish env.osk
  # T-SKY: clouds.nif cloud-layer geometry (osk/sky.h) + sky_report.txt (coverage per weather)
  "$B/osk-sky" --data "$DATA" --outdir "$OUT" --out "$OUT/sky.osk.tmp" --env "$OUT/env.osk" >/dev/null
  publish sky.osk
  # stars and moons (osk/sky.h): the stars.nif dome + the star and moon textures
  "$B/osk-sky" --stars --data "$DATA" --outdir "$OUT" --out "$OUT/stars.osk.tmp" >/dev/null
  publish stars.osk
  "$B/osk-tex" --data "$DATA" --list "$OUT/stars_textures.txt" --outdir "$OUT" --out "$OUT/stars_tex.osk.tmp" \
    --report "$OUT/stars_tex_report" >/dev/null
  publish stars_tex.osk
fi

if [ "${OSK_SKIP_ANIM:-0}" != 1 ]; then
  stage "3/7 anims"
  "$B/osk-anim" convert "$DATA/Skyrim - Animations.bsa" "$OUT/anims.osk.tmp" "$OUT/anims_report.md" >/dev/null
  publish anims.osk
fi

if [ "${OSK_SKIP_ACTORS:-0}" != 1 ]; then
  stage "4/7 actors (skinned)"
  "$B/osk-skin" --outdir "$OUT" --data "$DATA" --default-set --anims "$OUT/anims.osk" --out "$OUT/actors.osk.tmp" >/dev/null
  publish actors.osk
  # A1: textures of the skinned NPC meshes (actors_npc.osk). Without them NPCs render white (T-A1 root cause): stage 4's
  # actors_textures_referenced.txt only lists the 49 textures of the default set above.
  stage "4b/7 actor NPC textures (actors_npc_tex.osk)"
  sh "$ROOT/scripts/build_actor_tex.sh" >/dev/null
fi

stage "5/7 meshes + textures"
LISTS=""
for l in meshes_needed.txt interiors_meshes_needed.txt whiterunworld_meshes_needed.txt; do
  [ -f "$OUT/$l" ] && LISTS="$LISTS --list $OUT/$l"
done
TLISTS=""
for l in textures_needed.txt interiors_textures_needed.txt whiterunworld_textures_needed.txt env_textures_needed.txt \
         actors_textures_referenced.txt; do
  [ -f "$OUT/$l" ] && TLISTS="$TLISTS --tex-list $OUT/$l"
done
# shellcheck disable=SC2086
"$B/osk-mesh" --outdir "$OUT" --data "$DATA" $LISTS \
  --prefix meshes/architecture/whiterun --prefix meshes/landscape --prefix meshes/clutter \
  --prefix meshes/plants --prefix meshes/terrain/tamriel --prefix meshes/sky \
  --out "$OUT/meshes.osk.tmp" --textures --tex-out "$OUT/textures.osk.tmp" $TLISTS
publish meshes.osk
publish textures.osk

stage "6/7 world passes (real bounds, editor-only meshes -> markers)"
world_passes

# O1 static batching overlay (osk/world.h v1.4; BENCHMARK_RESULTS.md 2026-12-08 O1). Opt-in: the app mounts
# world_tamriel_batched.osk after world_tamriel.osk whenever it exists, so it must always match the world pak it was
# built from. Without OSK_BATCH=1 a previous overlay is removed (it would shadow the freshly converted cells).
if [ "${OSK_BATCH:-0}" = 1 ]; then
  stage "6b/7 static batches (osk-batch --overlay)"
  "$B/osk-batch" --world "$OUT/world_tamriel.osk" --meshes "$OUT/meshes.osk" --data "$DATA" --overlay \
    --out "$OUT/world_tamriel_batched.osk" --report "$OUT/world_tamriel_batch_report.txt" >/dev/null # temp + rename itself
else
  rm -f "$OUT/world_tamriel_batched.osk"
fi

if [ "${OSK_SKIP_COLLISION:-0}" != 1 ]; then
  stage "7/7 collision"
  # shellcheck disable=SC2086
  "$B/osk-collision" --outdir "$OUT" --data "$DATA" $LISTS --prefix meshes/architecture/whiterun \
    --prefix meshes/landscape --out "$OUT/collision.osk.tmp" >/dev/null
  publish collision.osk
fi
if [ "${OSK_SKIP_RECORDS:-0}" != 1 ]; then
  stage "7/7 records"
  sh "$ROOT/scripts/convert_records.sh" >/dev/null
fi
if [ "${OSK_SKIP_ACTORS:-0}" != 1 ] && [ -f "$OUT/actors_static_needed.txt" ]; then
  stage "7/7 actor static attachments (weapons / shields, F4)"
  SCRATCH="$OUT/.actors_static.scratch"; mkdir -p "$SCRATCH"   # osk-mesh writes textures_referenced.txt to --outdir
  "$B/osk-mesh" --outdir "$SCRATCH" --data "$DATA" --list "$OUT/actors_static_needed.txt" \
    --out "$OUT/actors_static.osk.tmp" --textures --tex-out "$OUT/actors_static_tex.osk.tmp" >/dev/null
  publish actors_static.osk
  publish actors_static_tex.osk
  rm -rf "$SCRATCH"
fi
if [ "${OSK_SKIP_NAVMESH:-0}" != 1 ]; then
  stage "7/7 navmesh + furniture markers (F5, ~1 s)"
  # region worlds + interiors.osk cells + interiors reachable through their doors; reads furniture NIF markers
  "$B/osk-navmesh" --data "$DATA" --interiors-pak "$OUT/interiors.osk" --out "$OUT/navmesh.osk.tmp" >/dev/null
  publish navmesh.osk
fi
if [ "${OSK_SKIP_AUDIO:-0}" != 1 ]; then
  stage "7/7 audio (~30 s)"
  rm -rf "$OUT/.audio.tmp"
  "$B/osk-audio" --data "$DATA" --out "$OUT/.audio.tmp" >/dev/null
  for f in "$OUT"/.audio.tmp/*; do mv -f "$f" "$OUT/"; done
  rmdir "$OUT/.audio.tmp"
  stage "7/7 soundscape"
  "$B/osk-soundscape" --data "$DATA" --out "$OUT" --music "$OUT/music.osk" >/dev/null # writes temp + rename itself
fi
if [ "${OSK_SKIP_VOICES_GENERIC:-0}" != 1 ]; then
  stage "8/8 everyone's voices (voices_quests.osk + voices_generic.osk, ~5 min)"
  # osk-audio writes .tmp files and renames them into place itself; voices.osk is only read
  "$B/osk-audio" --data "$DATA" --out "$OUT" --slice-voices --records "$OUT/records.osk" \
    --actor-records "$OUT/actor_records.osk" --exclude-pak "$OUT/voices.osk" --quest-pak voices_quests.osk \
    --budget-mb "${OSK_VOICES_GENERIC_BUDGET_MB:-0}" >/dev/null
fi
# textures_tail.osk (S1): smallest mips of every texture pak, must follow any texture pak rebuild (stale entries are
# ignored at runtime, so a missed rebuild only loses the no-white fallback for the changed textures)
stage "9/9 texture tails (textures_tail.osk, S1)"
"$B/osk-textail" --out "$OUT/textures_tail.osk" "$OUT/actors_static_tex.osk" "$OUT/actors_npc_tex.osk" "$OUT/textures.osk" >/dev/null
# T-R2: world first-use pak order (osk-pakorder) for the streamed paks + textures_tail.osk rebuilt on the new offsets,
# so the stream thread can coalesce reads. Format unchanged; payloads verified identical. Skip: OSK_SKIP_RELAYOUT=1.
if [ "${OSK_SKIP_RELAYOUT:-0}" != 1 ]; then
  stage "10/10 access-order pak layout (scripts/relayout_paks.sh, R2)"
  OSK_DATA_OUT= OSK_DATA_DIR="$OUT/" "$ROOT/scripts/relayout_paks.sh" --no-build --publish >/dev/null
fi
stage "done"
ls -la "$OUT"/*.osk
