#!/usr/bin/env bash
# Converts your own copy of Skyrim (2011, "Legendary Edition" data) into everything OpenSK-Vita loads: the whole world,
# interiors, people, animations, sound, menus and the optional extras the game mounts when present.
#
#   scripts/convert_all.sh [--data "<Skyrim>/Data"] [--out DIR] [options]
#
#   --data DIR         Skyrim's Data folder (default: Steam's usual Mac folder). Opened READ ONLY.
#   --out DIR          where the converted files go (default ~/OpenSK-Vita-install). Never the Data folder.
#   --bin DIR          the converters (default: bin/ of a release, else build/host/tools/oskc of a checkout)
#   --no-extra-voices  leave out voices_generic.osk (about 840 MB: the lines of people outside the main quests)
#   --threads N        converter threads (default: all cores)
#   --redo A,B         run these stages again even if they finished before (--redo all = everything)
#   --only A,B         run only these stages (they must have what they need from earlier stages)
#   --skip A,B         leave these stages out. Only pvs is optional: --skip pvs saves about 1-2 hours, at some speed
#                      in the walled cities
#   --list             print the stages and exit
#
# Every stage writes its files under a temporary name, renames them when complete and leaves a mark in DIR/.stages/,
# so an interrupted run continues where it stopped. Each stage's output goes to DIR/logs/STAGE.log.
# Lines starting with "@@ " are for the installer (scripts/opensk_install.py): @@ BEGIN n, @@ STAGE i n name text,
# @@ SKIP name, @@ DONE name seconds, @@ FAIL name log, @@ END ok.
#
# Needs: ffmpeg for music and voices (brew install ffmpeg), about 15 GB of free space during the run (about 6 GB at the
# end). Time on an Apple silicon Mac: about 5-10 minutes for everything the game needs, then about 1-2 hours for the
# optional last stage (pvs; stop it any time, the rest stays complete). Nothing it writes may be shared: it is derived
# from your copy of the game.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

DATA="${SKYRIM_DATA:-$HOME/Library/Application Support/Steam/steamapps/common/Skyrim/Data}"
OUT="${OSK_INSTALL_OUT:-$HOME/OpenSK-Vita-install}"
BIN="${OSK_BIN:-}"
EXTRA_VOICES=1
THREADS=""
REDO="" ONLY="" SKIP="" LIST=0
while [ $# -gt 0 ]; do
  case "$1" in
    --data) DATA="$2"; shift ;;
    --out) OUT="$2"; shift ;;
    --bin) BIN="$2"; shift ;;
    --no-extra-voices) EXTRA_VOICES=0 ;;
    --threads) THREADS="$2"; shift ;;
    --redo) REDO="$2"; shift ;;
    --only) ONLY="$2"; shift ;;
    --skip) SKIP="$2"; shift ;;
    --list) LIST=1 ;;
    -h|--help) awk 'NR > 1 && /^#/ { sub(/^# ?/, ""); print; next } NR > 1 { exit }' "$0"; exit 0 ;;
    *) echo "convert_all: unknown option $1 (see --help)" >&2; exit 2 ;;
  esac
  shift
done

# ------------------------------------------------------------------------------------------------------------- stages
# pvs is optional and last: the game runs without its file (mounted when present), and it takes longer than all the
# others together, so the data is complete and can be copied while it still runs. Every other stage makes files the
# game needs as tested on HARDWARE.
STAGES="records scripts questai env world anims actors player meshes world2 lodblk collision navmesh chargen audio voices
doors effects ui worldmap lodsnow occmesh actorlod textail relayout atsolid pvs"
OPTIONAL_STAGES="pvs"
STAGES=$(echo $STAGES)
# stage_desc NAME / stage_outs NAME: what it is, which files it must leave behind
stage_desc() {
  case "$1" in
    records) echo "Game records: items, people, factions, dialogue" ;;
    scripts) echo "Papyrus scripts" ;;
    questai) echo "Quest AI: packages, scenes, triggers" ;;
    env) echo "Weather, sky, stars and room lighting" ;;
    world) echo "The world, every worldspace and interior (first pass)" ;;
    anims) echo "Animations, skeletons, ragdolls" ;;
    actors) echo "People, creatures and what they carry" ;;
    player) echo "The player: first person, arrows, combat sounds" ;;
    meshes) echo "Models and textures of the world (longest stage)" ;;
    world2) echo "The world again, with the real model bounds" ;;
    lodblk) echo "Distant land and objects" ;;
    collision) echo "Collision" ;;
    navmesh) echo "Navigation meshes" ;;
    chargen) echo "Character creation" ;;
    audio) echo "Sounds, music, main-quest voices (needs ffmpeg)" ;;
    voices) echo "Everyone else's voices (needs ffmpeg)" ;;
    doors) echo "Doors that swing" ;;
    effects) echo "Snow, particles, glow, effect colours" ;;
    ui) echo "HUD and menus from the game's interface files" ;;
    worldmap) echo "World map" ;;
    lodsnow) echo "Snow on distant objects" ;;
    occmesh) echo "Occluders" ;;
    pvs) echo "Precomputed visibility of the walled cities" ;;
    actorlod) echo "Lower-detail levels of people" ;;
    textail) echo "Small texture fallbacks" ;;
    relayout) echo "Reorder the big files for faster loading" ;;
    atsolid) echo "Leaves and grass that can be drawn solid" ;;
  esac
}
UI_MOVIES="bartermenu book bookmenu containermenu craftingmenu dialoguemenu favoritesmenu giftmenu hudmenu inventorymenu
levelupmenu loadingmenu lockpickingmenu magicmenu map messagebox quest_journal sleepwaitmenu startmenu statsmenu titles
trainingmenu tweenmenu"
UI_MOVIES=$(echo $UI_MOVIES)
stage_outs() {
  case "$1" in
    records) echo "records.osk actor_records.osk actors_meshes_needed.txt actors_static_needed.txt" ;;
    scripts) echo "scripts.osk" ;;
    questai) echo "quest_ai.osk" ;;
    env) echo "env.osk roomenv.osk sky.osk stars.osk stars_tex.osk env_textures_needed.txt" ;;
    world|world2) echo "mesh_variants.txt world_tamriel.osk worlds.osk interiors.osk landhide.osk cellwater.osk lights.osk" ;;
    anims) echo "anims.osk anims_turn.osk ragdoll.osk fpcam.osk" ;;
    actors) echo "actors.osk actors_npc.osk actors_npc_tex.osk actors_static.osk actors_static_tex.osk" ;;
    player) echo "player_anims.osk player_skin.osk player_moves.osk arrows.osk combatsnd.osk" ;;
    meshes) echo "meshes.osk textures.osk" ;;
    lodblk) echo "meshes_lodblk.osk" ;;
    collision) echo "collision.osk" ;;
    navmesh) echo "navmesh.osk navroute.osk" ;;
    chargen) echo "chargen.osk chargen_tex.osk" ;;
    audio) echo "sounds.osk music.osk voices.osk soundscape.osk" ;;
    voices) [ "$EXTRA_VOICES" = 1 ] && echo "voices_generic.osk" || echo "" ;;
    doors) echo "doors.osk" ;;
    effects) echo "emittance.osk snow.osk snow_tex.osk effpal.osk particles.osk particles_tex.osk" ;;
    ui) local m o="hud.osk menus.osk racemenu.osk skillsky.osk map.osk ui_records.osk menu_meshes.osk menu_textures.osk"
        o="$o menu_lock.osk menu_lock_tex.osk menu_books.osk menu_books_tex.osk menu_notes.osk menu_notes_tex.osk"
        o="$o menu_particles.osk"
        for m in $UI_MOVIES; do o="$o $m.oswf $m.oswz"; done
        echo "$o" ;;
    worldmap) echo "worldmap.osk" ;;
    lodsnow) echo "lodsnow.osk" ;;
    occmesh) echo "occmesh.osk" ;;
    pvs) echo "pvs.osk" ;;
    actorlod) echo "actorlod.osk" ;;
    textail) echo "textures_tail.osk" ;;
    relayout) echo "textures_tail.osk" ;;
    atsolid) echo "atsolid.osk" ;;
  esac
}
if [ "$LIST" = 1 ]; then
  for s in $STAGES; do printf '%-10s %s\n' "$s" "$(stage_desc "$s")"; done
  exit 0
fi

# ------------------------------------------------------------------------------------------------------------- checks
die() { echo "convert_all: $*" >&2; echo "@@ END fail"; exit 1; }
DATA="${DATA%/}"
[ -f "$DATA/Skyrim.esm" ] || die "no Skyrim.esm in \"$DATA\": point --data at Skyrim's Data folder"
for f in Update.esm "Skyrim - Meshes.bsa" "Skyrim - Textures.bsa" "Skyrim - Animations.bsa" "Skyrim - Interface.bsa" \
         "Skyrim - Misc.bsa" "Skyrim - Sounds.bsa" "Skyrim - Voices.bsa" Update.bsa; do
  [ -f "$DATA/$f" ] || die "\"$DATA\" has no \"$f\". OpenSK-Vita needs Skyrim (2011) with its original archives."
done
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd -P)"
[ "$OUT" != "$(cd "$DATA" && pwd -P)" ] || die "the output folder must not be the Data folder"
case "$OUT/" in "$(cd "$DATA" && pwd -P)/"*) die "the output folder must not be inside the Data folder" ;; esac

if [ -z "$BIN" ]; then
  if [ -x "$ROOT/bin/osk-mesh" ]; then BIN="$ROOT/bin"
  else
    BIN="$ROOT/build/host/tools/oskc"
    if [ -f "$ROOT/CMakePresets.json" ]; then
      echo "convert_all: building the converters (cmake --preset host)"
      (cd "$ROOT" && cmake --preset host >/dev/null && cmake --build --preset host >/dev/null) ||
        die "building the converters failed: run 'cmake --build --preset host' to see why"
    fi
  fi
fi
BIN="${BIN%/}"
VIEW="$BIN/osk-view"; [ -x "$VIEW" ] || VIEW="$(dirname "$BIN")/osk-view"
for t in osk-records osk-script osk-questai osk-env osk-sky osk-tex osk-world osk-anim osk-ragdoll osk-skin osk-mesh \
         osk-combatsnd osk-collision osk-navmesh osk-navroute osk-chargen osk-audio osk-soundscape osk-doors osk-emittance \
         osk-snow osk-effpal osk-particles osk-hud osk-oswz osk-skillsky osk-map osk-uirec osk-worldmap osk-lodsnow \
         osk-occmesh osk-pvs osk-actorlod osk-textail osk-pakorder osk-bsa; do
  [ -x "$BIN/$t" ] || die "converter $BIN/$t is missing"
done
[ -x "$VIEW" ] || die "osk-view is missing (looked in $BIN and $(dirname "$BIN"))"
LISTS="${OSK_LISTS:-}"
[ -n "$LISTS" ] || { [ -d "$ROOT/tools/oskc/lists" ] && LISTS="$ROOT/tools/oskc/lists" || LISTS="$ROOT/lists"; }
[ -f "$LISTS/player_meshes.txt" ] || die "converter lists missing ($LISTS/player_meshes.txt)"

FFMPEG="${FFMPEG:-}"
if [ -z "$FFMPEG" ]; then
  for c in "$ROOT/bin/ffmpeg" "$(command -v ffmpeg 2>/dev/null || true)" /opt/homebrew/bin/ffmpeg /usr/local/bin/ffmpeg; do
    [ -n "$c" ] && [ -x "$c" ] && { FFMPEG="$c"; break; }
  done
fi
TH=(); [ -n "$THREADS" ] && TH=(--threads "$THREADS")
[ -n "$THREADS" ] || THREADS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

fsize() { wc -c < "$1" | tr -d ' '; }
contains() { case ",$1," in *",$2,"*) return 0 ;; *) return 1 ;; esac; }
want_stage() { ! contains "$SKIP" "$1" && { [ -z "$ONLY" ] || contains "$ONLY" "$1"; }; }
needs_ffmpeg=0
for s in audio voices; do want_stage "$s" && needs_ffmpeg=1; done
if [ "$needs_ffmpeg" = 1 ] && [ -z "$FFMPEG" ]; then
  die "ffmpeg not found; it decodes Skyrim's music and voices. Install it (brew install ffmpeg) or set FFMPEG=/path"
fi
free_gb=$(df -Pk "$OUT" | awk 'NR==2 {printf "%d", $4 / 1048576}')
if [ "$free_gb" -lt 15 ]; then
  echo "convert_all: warning: only $free_gb GB free on the output disk; a full run needs about 15 GB" >&2
fi

mkdir -p "$OUT/.stages" "$OUT/logs" "$OUT/.work"
W="$OUT/.work"
T0=$(date +%s)

# ------------------------------------------------------------------------------------------------------------- helpers
# run CMD...: run a converter; on failure say which one and stop the stage
run() { echo "+ $*"; "$@" || { rc=$?; echo "convert_all: failed ($rc): $*"; exit $rc; }; }
# publish NAME: OUT/NAME.tmp -> OUT/NAME
publish() { [ -s "$OUT/$1.tmp" ] || { echo "convert_all: $1.tmp was not written"; exit 1; }; mv -f "$OUT/$1.tmp" "$OUT/$1"; }
# lists NAME...: "--list OUT/NAME" for each list that exists (prefix with LISTFLAG=--tex-list for texture lists)
mesh_lists() { local l; for l in meshes_needed.txt worlds_meshes_needed.txt interiors_meshes_needed.txt; do
  [ -f "$OUT/$l" ] && printf '%s\n%s\n' "${1:---list}" "$OUT/$l"; done; return 0; }
scratch() { rm -rf "$W/$1"; mkdir -p "$W/$1"; echo "$W/$1"; }
read_args() { ARGS=(); local a; while IFS= read -r a; do ARGS+=("$a"); done; }

# ------------------------------------------------------------------------------------------------------------- the stages
stage_records() {
  # records.osk + actor_records.osk (+ actors_meshes_needed.txt, actors_static_needed.txt): a full rewrite
  run "$BIN/osk-records" --data "$DATA" --out "$OUT/records.osk" --no-keep-existing --allow-drop
}
stage_scripts() {
  run "$BIN/osk-script" convert --data "$DATA" --out "$OUT/scripts.osk.tmp"
  publish scripts.osk
  [ -f "$OUT/scripts.osk.tmp_report.txt" ] && mv -f "$OUT/scripts.osk.tmp_report.txt" "$OUT/scripts_report.txt"; return 0
}
stage_questai() { run "$BIN/osk-questai" --data "$DATA" --out "$OUT/quest_ai.osk"; }
stage_env() {
  run "$BIN/osk-env" --data "$DATA" --out "$OUT/env.osk.tmp"; publish env.osk
  run "$BIN/osk-env" --data "$DATA" --rooms "$OUT/roomenv.osk.tmp"; publish roomenv.osk
  run "$BIN/osk-sky" --data "$DATA" --outdir "$OUT" --out "$OUT/sky.osk.tmp" --env "$OUT/env.osk"; publish sky.osk
  run "$BIN/osk-sky" --stars --data "$DATA" --outdir "$OUT" --out "$OUT/stars.osk.tmp"; publish stars.osk
  run "$BIN/osk-tex" --data "$DATA" --list "$OUT/stars_textures.txt" --outdir "$OUT" --out "$OUT/stars_tex.osk.tmp" \
    --report "$OUT/stars_tex_report"
  publish stars_tex.osk
}
# the whole map: Tamriel, every other exterior worldspace (test / FX worlds left out), every interior, and three side
# tables. Run twice: the second pass reads meshes.osk from OUT for the real reference bounds.
world_passes() {
  run "$BIN/osk-world" --data "$DATA" --mesh-variants "$OUT/mesh_variants.txt"
  run "$BIN/osk-world" --data "$DATA" --world Tamriel --whole --out "$OUT/world_tamriel.osk.tmp"
  publish world_tamriel.osk
  run "$BIN/osk-world" --data "$DATA" --all-worlds --exclude-worlds "CWTestHold,CWSiegeTestWorld,FXLightWorldSpace,Tamriel" \
    --exclude-pak "$OUT/world_tamriel.osk" --out "$OUT/worlds.osk.tmp" | tee "$OUT/logs/worlds_list.txt"
  publish worlds.osk
  # exit 3 = a requested cell not found (never with --all-interiors)
  run "$BIN/osk-world" --data "$DATA" --all-interiors --out "$OUT/interiors.osk.tmp"
  publish interiors.osk
  run "$BIN/osk-world" --data "$DATA" --land-hide "$OUT/landhide.osk.tmp"; publish landhide.osk
  run "$BIN/osk-world" --cell-water "$OUT/cellwater.osk.tmp" --paks "$OUT/worlds.osk,$OUT/world_tamriel.osk"
  publish cellwater.osk
  run "$BIN/osk-world" --data "$DATA" --lights "$OUT/lights.osk.tmp"; publish lights.osk
}
stage_world() { world_passes; }
stage_world2() { [ -f "$OUT/meshes.osk" ] || { echo "meshes.osk missing: run the meshes stage first"; exit 1; }; world_passes; }
stage_anims() {
  local A="$DATA/Skyrim - Animations.bsa"
  # the built-in list: every humanoid, beast-race and creature set (the beast skeletons extend the human one from the
  # meshes archive)
  run "$BIN/osk-anim" convert "$A" "$OUT/anims.osk.tmp" "$OUT/anims_report.md" --meshes "$DATA/Skyrim - Meshes.bsa"
  publish anims.osk
  run "$BIN/osk-anim" convert "$A" "$OUT/anims_turn.osk.tmp" "$OUT/logs/anims_turn_report.md" "$LISTS/anims_turn.txt"
  publish anims_turn.osk
  run "$BIN/osk-ragdoll" --data "$DATA" --out "$OUT/ragdoll.osk.tmp"; publish ragdoll.osk
  run "$BIN/osk-anim" fpcam "$A" "$OUT/fpcam.osk.tmp"; publish fpcam.osk
}
stage_actors() {
  local S
  # the default set (bodies, heads the game builds on the fly); its textures go into textures.osk (meshes stage)
  S=$(scratch actors)
  run "$BIN/osk-skin" --outdir "$S" --data "$DATA" --default-set --anims "$OUT/anims.osk" --out "$OUT/actors.osk.tmp" \
    --report "$OUT/actors_report" ${TH[@]+"${TH[@]}"}
  publish actors.osk
  cp "$S/actors_textures_referenced.txt" "$OUT/actors_textures_referenced.txt"
  # every skinned mesh the actor records use: people, the outfits they wear, creatures, people only scripts create.
  # osk-skin exits 1 for the few static NIFs in the list (they are drawn from actors_static.osk)
  S=$(scratch actors_npc)
  echo "+ osk-skin actors_meshes_needed.txt"
  "$BIN/osk-skin" --outdir "$S" --data "$DATA" --list "$OUT/actors_meshes_needed.txt" --anims "$OUT/anims.osk" \
    --out "$OUT/actors_npc.osk.tmp" --report "$OUT/actors_npc_report" ${TH[@]+"${TH[@]}"} || echo "(osk-skin exit $?: static NIFs skipped)"
  publish actors_npc.osk
  cp "$S/actors_textures_referenced.txt" "$OUT/actors_npc_textures_referenced.txt"
  # their textures, people's capped at 512 (they rarely cover more than ~300 px of the 960x544 screen)
  run "$BIN/osk-tex" --outdir "$S" --data "$DATA" --list "$OUT/actors_npc_textures_referenced.txt" --cap hero=512 \
    --out "$OUT/actors_npc_tex.osk.tmp" --report "$OUT/actors_npc_tex_report" ${TH[@]+"${TH[@]}"}
  publish actors_npc_tex.osk
  # weapons and shields people carry
  S=$(scratch actors_static)
  run "$BIN/osk-mesh" --outdir "$S" --data "$DATA" --list "$OUT/actors_static_needed.txt" \
    --out "$OUT/actors_static.osk.tmp" --textures --tex-out "$OUT/actors_static_tex.osk.tmp" ${TH[@]+"${TH[@]}"}
  publish actors_static.osk; publish actors_static_tex.osk
  rm -rf "$W/actors" "$W/actors_npc" "$W/actors_static"
}
stage_player() {
  local S A="$DATA/Skyrim - Animations.bsa"
  S=$(scratch player)
  run "$BIN/osk-anim" convert "$A" "$OUT/player_anims.osk.tmp" "$OUT/player_anims_report.md" "$LISTS/player_anims_1st.txt"
  run "$BIN/osk-anim" convert "$A" "$OUT/player_moves.osk.tmp" "$S/moves_report.md" "$LISTS/player_moves_1st.txt"
  run "$BIN/osk-skin" --outdir "$S" --data "$DATA" --list "$LISTS/player_meshes.txt" --out "$OUT/player_skin.osk.tmp" \
    --report "$OUT/player_skin_report"
  cp "$S/actors_textures_referenced.txt" "$OUT/player_textures_referenced.txt"
  run "$BIN/osk-mesh" --outdir "$S" --data "$DATA" --list "$LISTS/player_arrows.txt" --out "$OUT/arrows.osk.tmp"
  cat "$S/textures_referenced.txt" >> "$OUT/player_textures_referenced.txt" 2>/dev/null || true
  run "$BIN/osk-combatsnd" --data "$DATA" --out "$OUT/combatsnd.osk"
  publish player_anims.osk; publish player_moves.osk; publish player_skin.osk; publish arrows.osk
  rm -rf "$S"
}
stage_meshes() {
  local l T=()
  read_args < <(mesh_lists --list)
  for l in textures_needed.txt worlds_textures_needed.txt interiors_textures_needed.txt env_textures_needed.txt \
           actors_textures_referenced.txt player_textures_referenced.txt; do
    [ -f "$OUT/$l" ] && T+=(--tex-list "$OUT/$l")
  done
  run "$BIN/osk-mesh" --outdir "$OUT" --data "$DATA" --variants "$OUT/mesh_variants.txt" ${ARGS[@]+"${ARGS[@]}"} \
    --prefix meshes/sky --prefix meshes/landscape/grass --out "$OUT/meshes.osk.tmp" \
    --textures --tex-out "$OUT/textures.osk.tmp" ${T[@]+"${T[@]}"} ${TH[@]+"${TH[@]}"}
  publish meshes.osk; publish textures.osk
}
stage_lodblk() {
  # the distant LOD blocks (.btr terrain, .bto objects) once more with per-mesh detail levels: an overlay the game mounts
  # after meshes.osk
  local S; S=$(scratch lodblk)
  cat "$OUT"/*meshes_needed.txt | grep -E '\.bt[ro]$' | LC_ALL=C sort -u > "$OUT/lodblk_needed.txt"
  run "$BIN/osk-mesh" --outdir "$S" --data "$DATA" --list "$OUT/lodblk_needed.txt" --lod-blocks \
    --out "$OUT/meshes_lodblk.osk.tmp" ${TH[@]+"${TH[@]}"}
  publish meshes_lodblk.osk
  rm -rf "$S"
}
stage_collision() {
  read_args < <(mesh_lists --list)
  run "$BIN/osk-collision" --outdir "$OUT" --data "$DATA" ${ARGS[@]+"${ARGS[@]}"} --out "$OUT/collision.osk.tmp" \
    ${TH[@]+"${TH[@]}"}
  publish collision.osk
}
stage_navmesh() {
  local w WA=(--world "Tamriel:-128:127:-128:127")
  for w in $(awk '/^world .* x\[/{print $2}' "$OUT/logs/worlds_list.txt" 2>/dev/null); do WA+=(--world "$w:-128:127:-128:127"); done
  [ ${#WA[@]} -gt 2 ] || { echo "no worldspaces found in logs/worlds_list.txt: run the world stage again"; exit 1; }
  run "$BIN/osk-navmesh" --data "$DATA" --interiors-pak "$OUT/interiors.osk" "${WA[@]}" --out "$OUT/navmesh.osk.tmp"
  publish navmesh.osk
  run "$BIN/osk-navroute" "$OUT/navmesh.osk" "$OUT/navroute.osk.tmp"; publish navroute.osk
}
stage_chargen() {
  local S; S=$(scratch chargen)
  run "$BIN/osk-chargen" --data "$DATA" --out "$S" --anims "$OUT/anims.osk" ${TH[@]+"${TH[@]}"}
  mv -f "$S/chargen.osk" "$OUT/chargen.osk"; mv -f "$S/chargen_tex.osk" "$OUT/chargen_tex.osk"
  rm -rf "$S"
}
stage_audio() {
  local S f; S=$(scratch audio)
  # sounds, music, and the voices of the Helgen / Riverwood / Whiterun quests
  run "$BIN/osk-audio" --data "$DATA" --out "$S" --ffmpeg "$FFMPEG"
  for f in "$S"/*; do mv -f "$f" "$OUT/"; done
  run "$BIN/osk-soundscape" --data "$DATA" --out "$OUT" --music "$OUT/music.osk"
  rm -rf "$S"
}
stage_voices() {
  if [ "$EXTRA_VOICES" != 1 ]; then rm -f "$OUT/voices_generic.osk"; echo "left out (--no-extra-voices)"; return 0; fi
  # every other line the actors can speak, minus voices.osk; writes voices_generic.osk.tmp and renames it itself
  run "$BIN/osk-audio" --data "$DATA" --out "$OUT" --slice-voices --records "$OUT/records.osk" \
    --actor-records "$OUT/actor_records.osk" --exclude-pak "$OUT/voices.osk" --budget-mb 900 --ffmpeg "$FFMPEG"
}
stage_doors() {
  run "$BIN/osk-doors" --data "$DATA" --variants "$OUT/mesh_variants.txt" --out "$OUT/doors.osk.tmp"; publish doors.osk
}
stage_effects() {
  local S; S=$(scratch effects)
  run "$BIN/osk-emittance" --data "$DATA" --out "$OUT/emittance.osk.tmp"; publish emittance.osk
  run "$BIN/osk-snow" --data "$DATA" --out "$OUT/snow.osk.tmp"; publish snow.osk
  echo "textures/effects/projectednoise.dds" > "$S/snow_tex.txt"
  run "$BIN/osk-tex" --outdir "$S" --data "$DATA" --list "$S/snow_tex.txt" --out "$OUT/snow_tex.osk.tmp"; publish snow_tex.osk
  run "$BIN/osk-effpal" --data "$DATA" --out "$OUT/effpal.osk.tmp"; publish effpal.osk
  run "$BIN/osk-particles" --data "$DATA" --out "$OUT/particles.osk.tmp"; publish particles.osk
  [ -f "$OUT/particles_textures_needed.txt" ] || { echo "osk-particles wrote no texture list"; exit 1; }
  run "$BIN/osk-tex" --outdir "$S" --data "$DATA" --list "$OUT/particles_textures_needed.txt" \
    --out "$OUT/particles_tex.osk.tmp" ${TH[@]+"${TH[@]}"}
  publish particles_tex.osk
  rm -rf "$S"
}
stage_ui() {
  local S m
  S=$(scratch ui)
  # the baked HUD, system menus and race menu, and the game's own menu movies (packed: the game reads NAME.oswz first)
  run "$BIN/osk-hud" bake "$DATA" "$OUT/hud.osk.tmp"; publish hud.osk
  run "$BIN/osk-hud" bake-menus "$DATA" "$OUT/menus.osk.tmp"; publish menus.osk
  run "$BIN/osk-hud" bake-racemenu "$DATA" "$OUT/racemenu.osk.tmp"; publish racemenu.osk
  # the movies are interface/NAME.swf or interface/exported/NAME.gfx, in the archive or as loose files (those win)
  "$BIN/osk-bsa" list --prefix interface/ "$DATA/Skyrim - Interface.bsa" "$DATA/Update.bsa" | awk '{print tolower($NF)}' \
    > "$S/movies.txt"
  [ -d "$DATA/Interface" ] && (cd "$DATA" && find Interface -type f) | tr 'A-Z' 'a-z' >> "$S/movies.txt"
  for m in $UI_MOVIES; do
    local mv="" c
    for c in "$m.swf" "exported/$m.gfx" "$m.gfx" "exported/$m.swf"; do
      grep -qxF "interface/$c" "$S/movies.txt" && { mv="$c"; break; }
    done
    [ -n "$mv" ] || { echo "interface movie $m not found in Skyrim - Interface.bsa"; exit 1; }
    # a book's text can switch to the game's other book fonts: bake them at the sizes the pages show them
    local fonts=()
    [ "$m" = book ] && fonts=('$SkyrimBooks=18,34' '$HandwrittenFont=18,30' '$DaedricFont=18,34' '$DragonFont=18,34'
                              '$DwemerFont=18' '$FalmerFont=18' '$MageScriptFont=18' '$SkyrimBooks_UnreadableFont=18')
    run "$BIN/osk-hud" swf "$DATA" "$mv" "$S/$m.oswf" ${fonts[@]+"${fonts[@]}"}
  done
  run "$BIN/osk-oswz" "$S" "$S"/*.oswf
  for m in $UI_MOVIES; do mv -f "$S/$m.oswf" "$S/$m.oswz" "$OUT/"; done
  run "$BIN/osk-skillsky" --data "$DATA" --out "$OUT/skillsky.osk.tmp"; publish skillsky.osk
  run "$BIN/osk-map" --data "$DATA" --out "$OUT/map.osk.tmp"; publish map.osk
  # what the menus read from the plugins, and the models only they show (items in the inventory, spells, loading
  # screens), with their textures
  run "$BIN/osk-uirec" --data "$DATA" --out "$OUT/ui_records.osk.tmp" \
    --have "$OUT/meshes.osk,$OUT/actors_static.osk,$OUT/actors.osk,$OUT/actors_npc.osk" --missing "$S/menu_missing.txt" \
    > "$S/uirec.txt"
  publish ui_records.osk
  awk '$1 == "book" { sub(/^book /, ""); print }' "$S/uirec.txt" > "$S/books_all.txt"
  grep '/note' "$S/books_all.txt" > "$S/notes.txt" || true
  grep -v '/note' "$S/books_all.txt" > "$S/books.txt" || true
  printf '%s\n' meshes/interface/lockpicking/lockpick01.nif meshes/interface/lockpicking/lockpicklock01.nif \
    meshes/interface/lockpicking/lockpickshiv01.nif > "$S/lock.txt"
  # menu_pak OUT_MESHES OUT_TEXTURES LIST [only-new] [osk-mesh options...]: the models and their textures; only-new
  # leaves out the textures the game already has in its other texture paks
  menu_pak() {
    local mo="$OUT/$1" to="$OUT/$2" list="$3" d only=0; shift 3
    [ "${1:-}" = only-new ] && { only=1; shift; }
    d=$(scratch "ui_${mo##*/}")
    if [ $only = 1 ]; then
      run "$BIN/osk-mesh" --outdir "$d" --data "$DATA" --variants "$OUT/mesh_variants.txt" --list "$list" --out "$mo.tmp" \
        "$@" ${TH[@]+"${TH[@]}"}
      run python3 -I "$ROOT/scripts/pak_missing.py" "$d/textures_referenced.txt" "$OUT/textures.osk" "$OUT/actors_npc_tex.osk" \
        "$OUT/actors_static_tex.osk" "$OUT/chargen_tex.osk" > "$d/tex_new.txt"
      run "$BIN/osk-tex" --outdir "$d" --data "$DATA" --list "$d/tex_new.txt" --out "$to.tmp" ${TH[@]+"${TH[@]}"}
    else
      run "$BIN/osk-mesh" --outdir "$d" --data "$DATA" --variants "$OUT/mesh_variants.txt" --list "$list" --out "$mo.tmp" \
        --textures --tex-out "$to.tmp" "$@" ${TH[@]+"${TH[@]}"}
    fi
    mv -f "$mo.tmp" "$mo"; mv -f "$to.tmp" "$to"; rm -rf "$d"
  }
  local A="$DATA/Skyrim - Animations.bsa"
  menu_pak menu_meshes.osk menu_textures.osk "$S/menu_missing.txt" only-new
  menu_pak menu_lock.osk menu_lock_tex.osk "$S/lock.txt"
  # books and notes as they lie open (the end of their opening animation)
  menu_pak menu_books.osk menu_books_tex.osk "$S/books.txt" --pose "meshes/clutter/books/book01/character assets/skeleton.hkx" \
    "meshes/clutter/books/book01/animations/bookopen.hkx"
  menu_pak menu_notes.osk menu_notes_tex.osk "$S/notes.txt" --pose "meshes/clutter/books/note01/character assets/skeleton.hkx" \
    "meshes/clutter/books/note01/animations/noteopen.hkx"
  # particle systems of the models the menus show (the magic menu's spell art)
  run "$BIN/osk-particles" --data "$DATA" --menu "$S/menu_missing.txt" --out "$S/menu_particles.osk"
  mv -f "$S/menu_particles.osk" "$OUT/menu_particles.osk"
  rm -rf "$S"
}
stage_worldmap() { run "$BIN/osk-worldmap" --data "$DATA" --paks "$OUT" --out "$OUT/worldmap.osk.tmp"; publish worldmap.osk; }
stage_lodsnow() {
  grep -E '\.bto$' "$OUT/lodblk_needed.txt" > "$W/lodsnow_list.txt"
  run "$BIN/osk-lodsnow" --list "$W/lodsnow_list.txt" --pak "$OUT/meshes.osk" --pak "$OUT/meshes_lodblk.osk" --data "$DATA" \
    --out "$OUT/lodsnow.osk.tmp"
  publish lodsnow.osk
}
stage_occmesh() {
  # The occluder table the Vita's 4th core tests against (loaded whole into memory at start). It covers the area it was
  # measured on, HARDWARE: Helgen to Riverwood and Whiterun (Tamriel 0..11 x -25..0) and the city of Whiterun, 800 KB. A table for
  # the whole map is 7 MB of memory and has never run on a Vita.
  local S; S=$(scratch occmesh)
  run "$BIN/osk-world" --data "$DATA" --world Tamriel --min-x 0 --max-x 11 --min-y -25 --max-y 0 \
    --mesh-pak "$OUT/meshes.osk" --out "$S/world_tamriel.osk"
  run "$BIN/osk-world" --data "$DATA" --world WhiterunWorld --min-x 4 --max-x 7 --min-y -3 --max-y 0 \
    --mesh-pak "$OUT/meshes.osk" --out "$S/world_whiterun.osk"
  run "$BIN/osk-occmesh" --world "$S/world_tamriel.osk" --world "$S/world_whiterun.osk" --meshes "$OUT/meshes.osk" \
    --max-tris 48 --out "$OUT/occmesh.osk.tmp"
  publish occmesh.osk
  rm -rf "$S"
}
stage_pvs() {
  # the walled cities, one at a time (resumable), then one table
  # Whiterun, Windhelm, Riften, Markarth, Solitude (OSK_PVS_WORLDS overrides: world form ids, comma separated)
  local S w M=(); S="$W/pvs"; mkdir -p "$S"
  for w in $(echo "${OSK_PVS_WORLDS:-0x1A26F,0x1691D,0x16BB4,0x16D71,0x37EDF}" | tr ',' ' '); do
    # osk-pvs writes OUT.tmp and renames it when complete
    [ -s "$S/$w.osk" ] || run "$BIN/osk-pvs" --data "$OUT/" --world "$w" --out "$S/$w.osk" ${TH[@]+"${TH[@]}"}
    M+=(--merge "$S/$w.osk")
  done
  run "$BIN/osk-pvs" "${M[@]}" --out "$OUT/pvs.osk.tmp"
  publish pvs.osk
  rm -rf "$S"
}
stage_actorlod() {
  run "$BIN/osk-actorlod" --out "$OUT/actorlod.osk.tmp" ${TH[@]+"${TH[@]}"} \
    "$OUT/actors.osk" "$OUT/actors_npc.osk" "$OUT/player_skin.osk"
  publish actorlod.osk
}
stage_textail() {
  run "$BIN/osk-textail" --out "$OUT/textures_tail.osk" "$OUT/actors_static_tex.osk" "$OUT/actors_npc_tex.osk" "$OUT/textures.osk"
}
stage_relayout() {
  # world first-use order of the streamed paks (the memory card pays ~3 ms per scattered read); payloads verified equal,
  # then the tail table, which records offsets, is rebuilt (atsolid.osk, the other one, is the next stage)
  local S p; S=$(scratch relayout)
  run "$BIN/osk-pakorder" order --data "$OUT/" --out "$S/pak_order.txt"
  for p in world_tamriel.osk interiors.osk meshes.osk textures.osk collision.osk; do
    run "$BIN/osk-pakorder" apply "$OUT/$p" "$S/pak_order.txt" "$S/$p"
    run "$BIN/osk-pakorder" verify "$OUT/$p" "$S/$p"
    mv -f "$S/$p" "$OUT/$p"
  done
  stage_textail
  rm -rf "$S"
}
# The paks the game mounts after textures.osk that hold meshes or textures, in its mount order (engine/app/app.c, then
# engine/actor/actor.c and the player's paks); the last one that has a key wins, so the game draws, say, the elven sword
# from actors_static.osk with actors_static_tex.osk, not the copies in meshes.osk and textures.osk. Keep in step with the
# engine: a mesh scanned from another copy than the game's is ignored at runtime ("atsolid.osk does not match").
ATSOLID_LATE="menu_meshes menu_textures menu_lock menu_lock_tex menu_books menu_books_tex menu_notes menu_notes_tex
  stars_tex particles_tex actors actors_npc actors_npc_tex actors_static actors_static_tex arrows player_skin"
stage_atsolid() {
  # alpha-tested materials whose texture alpha never fails the test (drawn as opaque); records mesh offsets
  local p L=()
  for p in $ATSOLID_LATE; do [ -s "$OUT/$p.osk" ] && L+=(--pak "$OUT/$p.osk"); done
  rm -f "$OUT/atsolid.osk"
  run "$VIEW" --data "$OUT" --mesh-overlay "$OUT/meshes_lodblk.osk" ${L[@]+"${L[@]}"} --atsolid-scan "$OUT/atsolid.osk.tmp"
  publish atsolid.osk
}

# ------------------------------------------------------------------------------------------------------------- runner
# manifest: what the finished stages made, by which converters, from which game files; "complete yes" once every stage
# but the optional ones is done. The installer copies exactly what it lists. Rewritten after every stage, so it always
# matches the files (a run stopped in the optional last stage leaves a complete, copyable set).
write_manifest() {
  local s f complete=yes
  for s in $STAGES; do
    contains "$OPTIONAL_STAGES" "$s" || [ -f "$OUT/.stages/$s.done" ] || complete=no
  done
  {
    echo "# OpenSK-Vita converted data. Derived from your copy of Skyrim: for your own use, never share it."
    echo "made $(date '+%Y-%m-%d %H:%M:%S')"
    echo "converters $(cat "$BIN/BUILD_ID" 2>/dev/null || git -C "$ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
    echo "skyrim_esm_bytes $(fsize "$DATA/Skyrim.esm")"
    echo "complete $complete"
    for s in $STAGES; do [ -f "$OUT/.stages/$s.done" ] || continue; for f in $(stage_outs "$s"); do
      case "$f" in *.osk|*.oswf|*.oswz) echo "file $f $(fsize "$OUT/$f")" ;; esac
    done; done | LC_ALL=C sort -u -k2,2
  } > "$OUT/opensk_manifest.txt.tmp"
  mv -f "$OUT/opensk_manifest.txt.tmp" "$OUT/opensk_manifest.txt"
}
n=0; for s in $STAGES; do want_stage "$s" && n=$((n + 1)); done
echo "convert_all: Skyrim data  $DATA"
echo "convert_all: output       $OUT"
echo "convert_all: converters   $BIN"
echo "convert_all: ffmpeg       ${FFMPEG:-(not found)}"
echo "@@ BEGIN $n"
i=0
RAN=","
for s in $STAGES; do
  want_stage "$s" || continue
  # the tail table and the access-order layout record offsets in the big paks: redo them when one was rewritten
  case "$s" in textail|relayout)
    for d in world world2 meshes collision actors lodblk; do contains "$RAN" "$d" && REDO="$REDO,$s"; done ;;
  esac
  # the alpha table records where each mesh is in the paks the game reads it from
  if [ "$s" = atsolid ]; then
    for d in env actors player meshes lodblk effects ui relayout; do contains "$RAN" "$d" && REDO="$REDO,$s"; done
  fi
  i=$((i + 1))
  echo "@@ STAGE $i $n $s $(stage_desc "$s")"
  mark="$OUT/.stages/$s.done"
  redo=0; { contains "$REDO" all || contains "$REDO" "$s"; } && redo=1
  if [ "$redo" = 0 ] && [ -f "$mark" ]; then
    ok=1; for f in $(stage_outs "$s"); do [ -s "$OUT/$f" ] || ok=0; done
    if [ "$ok" = 1 ]; then echo "@@ SKIP $s"; continue; fi
  fi
  rm -f "$mark"
  log="$OUT/logs/$s.log"
  t=$(date +%s)
  echo "== [$((t - T0))s] $i/$n $s: $(stage_desc "$s")"
  set +e
  ( set -e; "stage_$s" ) > "$log" 2>&1
  rc=$?
  set -e
  if [ $rc = 0 ]; then
    for f in $(stage_outs "$s"); do
      [ -s "$OUT/$f" ] || { echo "convert_all: stage $s finished but $f is missing" >> "$log"; rc=1; }
    done
  fi
  if [ $rc != 0 ]; then
    echo "convert_all: stage '$s' failed. Last lines of $log:" >&2
    tail -25 "$log" >&2
    echo "@@ FAIL $s $log"
    echo "@@ END fail"
    exit 1
  fi
  date '+%Y-%m-%d %H:%M:%S' > "$mark"
  RAN="$RAN$s,"
  write_manifest
  echo "@@ DONE $s $(( $(date +%s) - t ))"
done
[ -n "$ONLY" ] || rm -rf "$W"

write_manifest
echo "== [$(( $(date +%s) - T0 ))s] done: $(du -sh "$OUT" | cut -f1) in $OUT"
echo "@@ END ok"
