#!/usr/bin/env python3
"""Converts your own copy of Skyrim (2011, "Legendary Edition" data) into everything OpenSK-Vita loads: the whole world,
interiors, people, animations, sound, menus and the optional extras the game mounts when present.

  convert_all.py [--data "<Skyrim>/Data"] [--out DIR] [options]      (macOS, Windows, Linux; Python 3.9 or newer)

  --data DIR         Skyrim's Data folder (default: Steam's usual folder). Opened READ ONLY.
  --out DIR          where the converted files go (default ~/OpenSK-Vita-install). Never the Data folder.
  --bin DIR          the converters (default: bin/ of a release, else build/host/tools/oskc of a checkout)
  --lang LANGUAGE    text and voice language: English, German, French, Italian, Spanish, Polish, Czech, Russian, Japanese
                     (default: the one in Data/Strings; with several, the one the game itself is set to)
  --no-extra-voices  leave out voices_generic.osk (about 840 MB: the lines of people outside the main quests)
  --threads N        converter threads (default: all cores)
  --redo A,B         run these stages again even if they finished before (--redo all = everything)
  --only A,B         run only these stages (they must have what they need from earlier stages)
  --skip A,B         leave these stages out. Only pvs is optional: --skip pvs saves about 1-2 hours, at some speed
                     in the walled cities
  --list             print the stages and exit

Every stage writes its files under a temporary name, renames them when complete and leaves a mark in DIR/.stages/,
so an interrupted run continues where it stopped. After an update the same command remakes only the stages whose
converter changed, and those that read a file which came out different. Each stage's output goes to DIR/logs/STAGE.log.
Lines starting with "@@ " are for the installer (scripts/opensk_install.py): @@ BEGIN n, @@ STAGE i n name text,
@@ SKIP name, @@ DONE name seconds, @@ FAIL name log, @@ END ok.

Needs: ffmpeg for music and voices (macOS: brew install ffmpeg; Windows: winget install Gyan.FFmpeg) and about 6 GB of
free space (5 GB at the end). Time on an Apple silicon Mac: about 5-10 minutes for everything the
game needs, then about 1-2 hours for the optional last stage (pvs; stop it any time, the rest stays complete). Nothing
it writes may be shared: it is derived from your copy of the game.
"""
import glob
import hashlib
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WINDOWS = os.name == "nt"
EXE = ".exe" if WINDOWS else ""

# ------------------------------------------------------------------------------------------------------------- stages
# pvs is optional and last: the game runs without its file (mounted when present), and it takes longer than all the
# others together, so the data is complete and can be copied while it still runs. Every other stage makes files the
# game needs as tested on HARDWARE.
STAGES = ("records scripts questai env world anims actors player meshes world2 lodblk collision navmesh chargen audio "
          "voices doors effects ui worldmap lodsnow occmesh actorlod textail relayout atsolid pvs physics").split()
OPTIONAL_STAGES = ["pvs"]
# The format of each stage's files. A stage's mark records the format it was made at; a stage made at an older format
# runs again, so an install converted by an older release gets every file the engine now needs (and the stages that
# follow from those files: lodsnow, actorlod, textail, relayout, atsolid). Raise a stage's number when its converter's output
# changes in a way the engine depends on. Since v0.2.1-beta (2026-12-17):
#   records  magic tables (effect art, shout words), weapon-blood packages   actors  gore meshes, FaceGen jaws (--lip)
#   player   combatsnd v2 (impact sets), weapon blood, 1P magic clips (v3)   meshes  weapon blood, billboards (v1.10)
#   lodblk   compacted far LOD blocks (draw distance)                        effects magicfx paks
#   ui       posed loading-screen models, HUD shadow                         audio, voices  shout words
#   physics  v3: STAT/SCOL fixed base table + DisableHavokOnLoad ref table (TESV.exe 0x004e522c) + v2 compound pieces
#   v0.4.0-beta: records v4 (REFL base-script flags, PRKE/QALX/SCRL/LVSP/HAZD/CSTY/ECZN/SPGD/ASPC/REVB/EQUP/DEBR),
#   actors v3, world/world2 v2 (terrain/water/lights), anims v2 (HKX), collision v2, occmesh v2 (terrain occluders).
#   v0.6.0-beta: records v5 (18 parity tables: relationships, factions, diseases, default objects ...), audio v3 (reverb
#   sends, sound categories, acoustic spaces). Converters changed in 0.5.0 without a new number: scripts v2 (overridden
#   methods), questai v2, physics v4 (havok-on-hit props).
#   After v0.6.0-beta: ui v3 (which harvestables are gone once picked: coin purses, hanging game), scripts v3 (scripts a
#   reference removes from its base), doors v2 (models that rest at the end of their opening with per-part collision, set
#   pieces that fall: the keep hallway, the cave bridge), records v6 (AOBJ: the AnimObjects of each clip; NPCA: where the
#   head's meshes begin), actors v4 (the AnimObjects' meshes), records v7 (NPC_: aggro radius; REFL: activate parents),
#   questai v3 (DNAV, RGNR, RGNP, TRIG).
#   records v8 (ATTA: weapons from levelled lists and outfits), actors v5 (those weapons' meshes; NPCA: inventory),
#   anims v3 (weapon & creature ambush clips).
#   records v9 (ALVL: encounter zones and level modifiers of placed actors; ATTA: shields and ammunition), actors v6
#   (those shields' meshes), anims v4 (the dwarven sphere's crossbow clips).
#   records v10 (BODY: everybody the levelled lists may give; dmdl_meshes_needed.txt), actors v7 (their faces and gear),
#   meshes v3 / collision v3 (destruction stage models), doors v4 (PCLP/PCLS, DMDL, trap parts), audio v4 / voices v3 (xWMA rate fix).
#   questai v4 (RGNP/DNAV: a locked inner door, a jail cell's gate, parts the navmesh regions).
#   questai v5: only owned "requires key" doors part them (v4's pickable dungeon gates cut MS04 off from Avanchnzel).
#   world v3 / world2 v3 / meshes v4 / collision v4 (furniture drawn from a model named *marker.nif: the forges, the
#   Skyforge, smelters, tanning racks, wall shackles; scripts/build_furniture_fix.sh patches a data folder without them).
#   env v2 (skyfx.osk: the weathers' sky models, auroras and Sovngarde's sky, and the rain / snow textures).
#   collision v5 / doors v5 / physics v5 (convex shapes: a hull of n points has at most 2n - 4 triangles; an altar had 12,444).
#   records v11, chargen v2, ui v4: every text is UTF-8, menus in the chosen language with the letters it needs.
STAGE_FORMAT = {"env": 2, "records": 11, "scripts": 3, "doors": 5, "questai": 5, "actors": 7, "player": 4, "meshes": 4, "world": 3,
                "world2": 3, "lodblk": 2, "anims": 4, "collision": 5, "effects": 4, "ui": 4, "audio": 4, "voices": 3,
                "occmesh": 2, "physics": 5, "chargen": 2}


# The files a stage reads that another stage made. When a stage runs again and one of its files comes out different, the
# stages that read it run again too, and no others. (mark_changed)
MESH_LISTS = "meshes_needed.txt worlds_meshes_needed.txt interiors_meshes_needed.txt"
INPUTS = {k: v.split() for k, v in {
    "actors": "anims.osk actors_meshes_needed.txt actors_static_needed.txt",
    "meshes": f"mesh_variants.txt {MESH_LISTS} dmdl_meshes_needed.txt textures_needed.txt worlds_textures_needed.txt "
              "interiors_textures_needed.txt env_textures_needed.txt actors_textures_referenced.txt "
              "player_textures_referenced.txt",
    "world2": "meshes.osk",
    "lodblk": MESH_LISTS,
    "collision": f"{MESH_LISTS} dmdl_meshes_needed.txt",
    "physics": MESH_LISTS,
    "navmesh": "interiors.osk worlds.osk",
    "chargen": "anims.osk",
    "voices": "records.osk actor_records.osk voices.osk",
    "doors": "mesh_variants.txt",
    "effects": "textures.osk",
    "ui": "mesh_variants.txt meshes.osk textures.osk actors.osk actors_npc.osk actors_npc_tex.osk actors_static.osk "
          "actors_static_tex.osk chargen_tex.osk",
    "worldmap": "world_tamriel.osk meshes.osk meshes_lodblk.osk",
    "lodsnow": "lodblk_needed.txt meshes.osk meshes_lodblk.osk",
    "occmesh": "meshes.osk",
    "pvs": "worlds.osk world_tamriel.osk landhide.osk navmesh.osk meshes.osk meshes_lodblk.osk",
    "actorlod": "actors.osk actors_npc.osk player_skin.osk",
}.items()}
# files a stage leaves for others besides stage_outs()
SIDE_OUTS = {k: v.split() for k, v in {
    "records": "dmdl_meshes_needed.txt",
    "env": "env_textures_needed.txt",
    "world": f"{MESH_LISTS} textures_needed.txt worlds_textures_needed.txt interiors_textures_needed.txt",
    "actors": "actors_textures_referenced.txt",
    "player": "player_textures_referenced.txt",
    "lodblk": "lodblk_needed.txt",
}.items()}
# These record where things are inside the big files, so they follow every rewrite of one, even with the same content.
LAYOUT_AFTER = {
    "textail": "world world2 meshes collision actors",
    "relayout": "world world2 meshes collision actors",
    "atsolid": "env actors player meshes lodblk effects ui relayout",
}
# The stages whose files hold the game's text or voices: only these are made again for another language.
TEXT_STAGES = "records questai world world2 chargen audio voices ui".split()


def content_id(path):
    """What a file holds, as a short text ('' when it is not there). A pak counts by its entries, not their order: the
    relayout stage moves them around."""
    try:
        with open(path, "rb") as f:
            head = f.read(64)
            total = hashlib.blake2b(digest_size=16)
            if len(head) == 64 and struct.unpack_from("<I", head)[0] == 0x504B534F:
                n, toc = struct.unpack_from("<I", head, 8)[0], struct.unpack_from("<Q", head, 16)[0]
                f.seek(toc)
                entries = [struct.unpack("<QQIIHHI", f.read(32))[:6] for _ in range(n)]  # key off size raw type flags
                ids = {}
                for e in sorted(entries, key=lambda e: e[1]):
                    f.seek(e[1])
                    ids[e[0]] = hashlib.blake2b(f.read(e[2]), digest_size=16).digest()
                for e in entries:
                    total.update(struct.pack("<QIIHH", e[0], *e[2:]) + ids[e[0]])
            else:
                total.update(head)
                for block in iter(lambda: f.read(1 << 20), b""):
                    total.update(block)
            return total.hexdigest()
    except (OSError, struct.error):
        return ""


def merge_paks(out, paks):
    """One OSKP pak (shared/include/osk/pak.h) with the entries of `paks`; on a key in more than one the later wins.
    Payloads are copied as they are, 64-byte aligned, the TOC sorted by key (as scripts/pak_merge.py)."""
    merged, build = {}, 0
    for path in paks:
        with open(path, "rb") as f:
            blob = f.read()
        magic, _, _, n, _, toc, names_off, names_size, b = struct.unpack_from("<IHHIIQQQI", blob, 0)
        if magic != 0x504B534F:
            raise SystemExit(f"{path}: not an OSKP pak")
        build ^= b
        names = blob[names_off:names_off + names_size] if names_off else b""
        for i in range(n):
            key, off, size, raw, typ, fl, noff = struct.unpack_from("<QQIIHHI", blob, toc + i * 32)
            name = names[noff:names.index(b"\0", noff)] if noff != 0xFFFFFFFF and names else b""
            merged[key] = (blob[off:off + size], raw, typ, fl, name)
    keys = sorted(merged)
    body, off, toc, names = bytearray(), 64, [], bytearray(b"\0")
    for k in keys:
        data, raw, typ, fl, name = merged[k]
        pad = (-off) % 64
        body += b"\0" * pad
        off += pad
        noff = 0xFFFFFFFF
        if name:
            noff = len(names)
            names += name + b"\0"
        toc.append(struct.pack("<QQIIHHI", k, off, len(data), raw, typ, fl, noff))
        body += data
        off += len(data)
    pad = (-off) % 64
    body += b"\0" * pad
    off += pad
    toc = b"".join(toc)
    hdr = struct.pack("<IHHIIQQQI", 0x504B534F, 1, 64, len(keys), 0, off, off + len(toc), len(names), build)
    with open(out, "wb") as f:
        f.write(hdr + b"\0" * (64 - len(hdr)) + body + toc + names)


# About how much each stage writes (MB, the English game), for the check before a run starts.
STAGE_MB = {"records": 40, "scripts": 15, "env": 15, "world": 500, "anims": 80, "actors": 620, "meshes": 1500, "world2": 500,
            "lodblk": 230, "collision": 90, "navmesh": 140, "chargen": 70, "audio": 750, "voices": 900, "doors": 25, "effects": 30,
            "ui": 130, "worldmap": 10, "actorlod": 20, "relayout": 800}


def read_mark(mark):
    """What a stage's mark says: {"format": "4", "language": "German"} ({} when it predates both); None without one."""
    try:
        with open(mark, encoding="utf-8", errors="replace") as f:
            words = [line.split(None, 1) for line in f]
    except OSError:
        return None
    return {w[0]: w[1].strip() for w in words if len(w) == 2 and w[0] in ("format", "language")}


def why_stale(out, s, lang="", extra_voices=True):
    """Why stage s of the output folder has to run ('' when its files are there and up to date)."""
    m = read_mark(os.path.join(out, ".stages", s + ".done"))
    if m is None:
        return "not made yet"
    try:
        made = int(m.get("format", "1"))
    except ValueError:
        made = 1
    if made < STAGE_FORMAT.get(s, 1):
        return "made by an older version"
    if lang and s in TEXT_STAGES and m.get("language", lang).lower() != lang.lower():
        return f"made for {m['language']}"
    for f in stage_outs(s, extra_voices):
        p = os.path.join(out, f)
        if not (os.path.isfile(p) and os.path.getsize(p) > 0):
            return f"{f} is missing"
    return ""


def stages_to_update(out, extra_voices=True):
    """The stages the game needs that an update of OpenSK-Vita (or a lost file) makes necessary again."""
    return [s for s in STAGES if s not in OPTIONAL_STAGES and why_stale(out, s, "", extra_voices)]


STAGE_DESC = {
    "records": "Game records: items, people, factions, dialogue",
    "scripts": "Papyrus scripts",
    "questai": "Quest AI: packages, scenes, triggers",
    "env": "Weather, sky, stars and room lighting",
    "world": "The world, every worldspace and interior (first pass)",
    "anims": "Animations, skeletons, ragdolls",
    "actors": "People, creatures and what they carry",
    "player": "The player: first person, arrows, combat sounds",
    "meshes": "Models and textures of the world (longest stage)",
    "world2": "The world again, with the real model bounds",
    "lodblk": "Distant land and objects",
    "collision": "Collision",
    "physics": "Rigid bodies of the loose things (physics)",
    "navmesh": "Navigation meshes",
    "chargen": "Character creation",
    "audio": "Sounds, music, main-quest voices (needs ffmpeg)",
    "voices": "Everyone else's voices (needs ffmpeg)",
    "doors": "Doors that swing",
    "effects": "Snow, particles, glow, effect colours",
    "ui": "HUD and menus from the game's interface files",
    "worldmap": "World map",
    "lodsnow": "Snow on distant objects",
    "occmesh": "Occluders",
    "pvs": "Precomputed visibility of the walled cities",
    "actorlod": "Lower-detail levels of people",
    "textail": "Small texture fallbacks",
    "relayout": "Reorder the big files for faster loading",
    "atsolid": "Leaves and grass that can be drawn solid",
}
UI_MOVIES = ("bartermenu book bookmenu containermenu craftingmenu dialoguemenu favoritesmenu giftmenu hudmenu "
             "inventorymenu levelupmenu loadingmenu lockpickingmenu magicmenu map messagebox quest_journal "
             "sleepwaitmenu startmenu statsmenu titles trainingmenu tweenmenu").split()
WORLD_OUTS = "mesh_variants.txt world_tamriel.osk worlds.osk interiors.osk landhide.osk cellwater.osk lights.osk".split()
CONVERTERS = """osk-records osk-script osk-questai osk-env osk-sky osk-tex osk-world osk-anim osk-ragdoll osk-skin osk-mesh
osk-combatsnd osk-collision osk-physics osk-navmesh osk-navroute osk-chargen osk-audio osk-soundscape osk-doors osk-emittance
osk-snow osk-effpal osk-particles osk-hud osk-oswz osk-skillsky osk-map osk-uirec osk-worldmap osk-lodsnow osk-occmesh
osk-pvs osk-actorlod osk-textail osk-pakorder osk-bsa""".split()
# The paks the game mounts after textures.osk that hold meshes or textures, in its mount order (engine/app/app.c, then
# engine/actor/actor.c and the player's paks); the last one that has a key wins, so the game draws, say, the elven sword
# from actors_static.osk with actors_static_tex.osk, not the copies in meshes.osk and textures.osk. Keep in step with the
# engine: a mesh scanned from another copy than the game's is ignored at runtime ("atsolid.osk does not match").
ATSOLID_LATE = """menu_meshes menu_textures menu_lock menu_lock_tex menu_books menu_books_tex menu_notes menu_notes_tex
  stars_tex particles_tex magicfx magicfx_tex actors actors_npc actors_npc_tex actors_static actors_static_tex arrows player_skin""".split()


def stage_outs(s, extra_voices=True):
    """the files stage s must leave behind"""
    if s in ("world", "world2"):
        return list(WORLD_OUTS)
    if s == "voices":
        return ["voices_generic.osk"] if extra_voices else []
    if s == "ui":
        o = ("hud.osk menus.osk racemenu.osk skillsky.osk map.osk ui_records.osk menu_meshes.osk menu_textures.osk "
             "menu_lock.osk menu_lock_tex.osk menu_books.osk menu_books_tex.osk menu_notes.osk menu_notes_tex.osk "
             "menu_particles.osk").split()
        for m in UI_MOVIES:
            o += [m + ".oswf", m + ".oswz"]
        return o
    return {
        "records": "records.osk actor_records.osk actors_meshes_needed.txt actors_static_needed.txt",
        "scripts": "scripts.osk",
        "questai": "quest_ai.osk",
        "env": "env.osk roomenv.osk sky.osk stars.osk stars_tex.osk skyfx.osk env_textures_needed.txt",
        "anims": "anims.osk anims_turn.osk ragdoll.osk fpcam.osk",
        "actors": "actors.osk actors_npc.osk actors_npc_tex.osk actors_static.osk actors_static_tex.osk",
        "player": "player_anims.osk player_skin.osk player_moves.osk arrows.osk combatsnd.osk",
        "meshes": "meshes.osk textures.osk",
        "lodblk": "meshes_lodblk.osk",
        "collision": "collision.osk",
        "physics": "physics.osk",
        "navmesh": "navmesh.osk navroute.osk",
        "chargen": "chargen.osk chargen_tex.osk",
        "audio": "sounds.osk music.osk voices.osk soundscape.osk",
        "doors": "doors.osk",
        "effects": "emittance.osk snow.osk snow_tex.osk effpal.osk particles.osk particles_tex.osk magicfx.osk magicfx_tex.osk",
        "worldmap": "worldmap.osk",
        "lodsnow": "lodsnow.osk",
        "occmesh": "occmesh.osk",
        "pvs": "pvs.osk",
        "actorlod": "actorlod.osk",
        "textail": "textures_tail.osk",
        "relayout": "textures_tail.osk",
        "atsolid": "atsolid.osk",
    }[s].split()


# ------------------------------------------------------------------------------------------------------------- paths
def tool_path(p):
    """A path as the converters get it: forward slashes on Windows too (they join paths with '/')."""
    return p.replace("\\", "/") if WINDOWS else p


def steam_libraries():
    """Steam library folders (steamapps' parents), the main one first."""
    roots = []
    if WINDOWS:
        try:
            import winreg
            for hive, key, name in ((winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam", "SteamPath"),
                                    (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
                                    (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\Valve\Steam", "InstallPath")):
                try:
                    with winreg.OpenKey(hive, key) as k:
                        roots.append(os.path.normpath(winreg.QueryValueEx(k, name)[0]))
                except OSError:
                    pass
        except ImportError:
            pass
        for env in ("ProgramFiles(x86)", "ProgramFiles"):
            if os.environ.get(env):
                roots.append(os.path.join(os.environ[env], "Steam"))
    elif sys.platform == "darwin":
        roots.append(os.path.expanduser("~/Library/Application Support/Steam"))
    else:
        roots += [os.path.expanduser(p) for p in ("~/.steam/steam", "~/.local/share/Steam",
                                                    "~/.var/app/com.valvesoftware.Steam/.local/share/Steam")]
    out = []
    for r in roots:
        if r not in out:
            out.append(r)
        try:
            with open(os.path.join(r, "steamapps", "libraryfolders.vdf"), encoding="utf-8", errors="replace") as f:
                for m in re.finditer(r'"path"\s+"([^"]+)"', f.read()):
                    p = os.path.normpath(m.group(1).replace("\\\\", "\\"))
                    if p not in out:
                        out.append(p)
        except OSError:
            pass
    return out


def skyrim_data_candidates():
    return [os.path.join(lib, "steamapps", "common", "Skyrim", "Data") for lib in steam_libraries()]


GAME_ARCHIVES = ("Skyrim - Meshes.bsa", "Skyrim - Textures.bsa", "Skyrim - Animations.bsa", "Skyrim - Interface.bsa",
                 "Skyrim - Misc.bsa", "Skyrim - Sounds.bsa", "Update.bsa")
REPAIR = ("let Steam repair it: right-click Skyrim in the library, Properties, Installed Files, "
          "Verify integrity of game files")


def game_file(data, name):
    """The path of a file in the Data folder as the disk spells it ("skyrim - meshes.bsa" on Linux), '' without one."""
    p = os.path.join(data, name)
    if os.path.isfile(p):
        return p
    try:
        return next((os.path.join(data, n) for n in sorted(os.listdir(data))
                     if n.lower() == name.lower() and os.path.isfile(os.path.join(data, n))), "")
    except OSError:
        return ""


def voice_archives(data):
    """"Skyrim - Voices.bsa", or in some installs one named for its language ("Skyrim - Voices_de0.bsa")"""
    try:
        return sorted(os.path.join(data, n) for n in os.listdir(data)
                      if re.fullmatch(r"skyrim - voices([ _-].*)?\.bsa", n.lower()))
    except OSError:
        return []


def check_game(data):
    """What keeps this Data folder from being converted, and what to do about it; '' when nothing does."""
    if not os.path.isdir(data):
        return f'the folder "{data}" does not exist'
    if not game_file(data, "Skyrim.esm"):
        if os.path.isdir(os.path.join(data, "Data")) and game_file(os.path.join(data, "Data"), "Skyrim.esm"):
            return f'choose the Data folder inside it: "{os.path.join(data, "Data")}"'
        return f'no Skyrim.esm in "{data}": this is not Skyrim\'s Data folder'
    if any(os.path.isfile(os.path.join(data, *d, "SkyrimSE.exe")) for d in ((), ("..",))) or \
            game_file(data, "Skyrim - Meshes0.bsa"):
        return "this is Skyrim Special Edition; OpenSK-Vita needs the 2011 game (Steam: The Elder Scrolls V: Skyrim)"
    missing = [n for n in ("Update.esm",) + GAME_ARCHIVES if not game_file(data, n)]
    voices = voice_archives(data)
    if not voices:
        missing.append("Skyrim - Voices.bsa")
    if missing:
        names = ", ".join(f'"{n}"' for n in missing)
        return f'"{data}" has no {names}. OpenSK-Vita needs Skyrim (2011) with its original archives; {REPAIR}'
    for p in [game_file(data, "Skyrim.esm"), game_file(data, "Update.esm")] + \
            [game_file(data, n) for n in GAME_ARCHIVES] + voices:
        try:
            with open(p, "rb") as f:
                head = f.read(8)
        except OSError as e:
            return f'cannot read "{p}": {e.strerror or e}'
        good = head[:4] == b"TES4" if p.lower().endswith(".esm") else head[:4] == b"BSA\0"
        if not good:
            return f'"{p}" is damaged or not finished downloading; {REPAIR}'
        if head[:4] == b"BSA\0" and struct.unpack_from("<I", head, 4)[0] not in (103, 104):
            return f'"{p}" is not from Skyrim (2011) (another game\'s or edition\'s archive); {REPAIR}'
    return ""


def archive_names(path):
    """The file names in a .bsa (lower case, without folders); empty when it cannot be read."""
    try:
        with open(path, "rb") as f:
            magic, _, start, _, folders, files, folder_names, names, _ = struct.unpack("<4s8I", f.read(36))
            if magic != b"BSA\0":
                return set()
            f.seek(start + folders * 17 + folder_names + files * 16)
            return {n.decode("cp1252", "replace").lower() for n in f.read(names).split(b"\0") if n}
    except (OSError, struct.error):
        return set()


def default_data():
    if os.environ.get("SKYRIM_DATA"):
        return os.environ["SKYRIM_DATA"]
    cands = skyrim_data_candidates()
    for c in cands:
        if game_file(c, "Skyrim.esm"):
            return c
    return cands[0] if cands else ""


def ffmpeg_candidates():
    c = [os.path.join(ROOT, "bin", "ffmpeg" + EXE), shutil.which("ffmpeg")]
    if WINDOWS:
        local = os.environ.get("LOCALAPPDATA", "")
        if local:
            c.append(os.path.join(local, "Microsoft", "WinGet", "Links", "ffmpeg.exe"))
            c += sorted(glob.glob(os.path.join(local, "Microsoft", "WinGet", "Packages", "*FFmpeg*", "*", "bin",
                                               "ffmpeg.exe")), reverse=True)
        c += [os.path.expanduser(r"~\scoop\shims\ffmpeg.exe"), r"C:\ProgramData\chocolatey\bin\ffmpeg.exe",
              r"C:\ffmpeg\bin\ffmpeg.exe"]
    else:
        c += ["/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg", "/usr/bin/ffmpeg"]
    return c


def find_ffmpeg():
    if os.environ.get("FFMPEG"):
        return os.environ["FFMPEG"]
    for c in ffmpeg_candidates():
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            return c
    return ""


def replace(src, dst):
    """os.replace; on Windows a file just written can be held for a moment by a virus scanner or the search indexer
    (a sharing violation), so try again for a few seconds"""
    tries = 40 if WINDOWS else 1
    for i in range(tries):
        try:
            os.replace(src, dst)
            return
        except PermissionError:
            if i == tries - 1:
                raise
            time.sleep(0.25)


def same_path(a, b):
    return os.path.normcase(os.path.realpath(a)) == os.path.normcase(os.path.realpath(b))


# ------------------------------------------------------------------------------------------------------------- the run
class StageFail(Exception):
    def __init__(self, rc):
        super().__init__(rc)
        self.rc = rc


class Converter:
    def __init__(self, a):
        self.data, self.out, self.bin, self.lists = a["data"], a["out"], a["bin"], a["lists"]
        self.view, self.ffmpeg, self.lang = a["view"], a["ffmpeg"], a["lang"]
        self.extra_voices = a["extra_voices"]
        self.th = ["--threads", a["threads"]] if a["threads"] else []
        self.w = self.out + "/.work"
        self.log = None
        self.peak = 0  # the most memory a converter used, bytes

    # helpers -----------------------------------------------------------------------------------------------------
    def echo(self, text):
        self.log.write(text + "\n")
        self.log.flush()

    def t(self, name):
        """a converter's path"""
        return self.bin + "/" + name + EXE

    def o(self, name):
        return self.out + "/" + name

    def game(self, name):
        """a file of the game, as the disk spells it"""
        return game_file(self.data, name) or self.data + "/" + name

    def call(self, args, stdout=None):
        """run a program, its output in the stage log (or stdout to a file); returns its exit code"""
        args = [tool_path(str(a)) for a in args]  # glob/os.path add backslashes on Windows
        self.echo("+ " + " ".join(args))
        t = time.time()
        try:
            p = subprocess.Popen(args, stdout=stdout or self.log, stderr=self.log)
        except OSError as e:
            self.echo(f"convert_all: cannot run {args[0]}: {e}")
            return 127
        try:
            memory = ""
            if hasattr(os, "wait4"):
                _, state, use = os.wait4(p.pid, 0)
                p.returncode = os.waitstatus_to_exitcode(state)
                peak = use.ru_maxrss // (1 if sys.platform == "darwin" else 1 / 1024)
                self.peak = max(self.peak, peak)
                memory = f", {peak / (1 << 20):.0f} MB of memory"
            rc = p.wait()
        except BaseException:  # stopped: the converter must not go on writing on its own
            p.kill()
            p.wait()
            raise
        self.echo(f"({time.time() - t:.1f} s{memory})")
        return rc

    def run(self, *args, stdout=None):
        """run a converter; on failure say which one and stop the stage"""
        args = [tool_path(str(a)) for a in args]
        rc = self.call(args, stdout)
        if rc != 0:
            self.echo(f"convert_all: failed ({rc}): {' '.join(args)}")
            raise StageFail(rc)

    def run_tee(self, path, *args):
        """run a converter, its output both in the log and in a file"""
        args = [tool_path(str(a)) for a in args]  # glob/os.path add backslashes on Windows
        self.echo("+ " + " ".join(args))
        try:
            p = subprocess.Popen(args, stdout=subprocess.PIPE, stderr=self.log)
        except OSError as e:
            self.echo(f"convert_all: cannot run {args[0]}: {e}")
            raise StageFail(127)
        self.log.flush()
        with open(path, "wb") as f:
            for chunk in iter(lambda: p.stdout.read(65536), b""):
                f.write(chunk)
                self.log.buffer.write(chunk)
                self.log.buffer.flush()
        rc = p.wait()
        if rc != 0:
            self.echo(f"convert_all: failed ({rc}): {' '.join(args)}")
            raise StageFail(rc)

    def publish(self, name):
        """OUT/NAME.tmp -> OUT/NAME"""
        tmp = self.o(name + ".tmp")
        if not (os.path.isfile(tmp) and os.path.getsize(tmp) > 0):
            self.echo(f"convert_all: {name}.tmp was not written")
            raise StageFail(1)
        replace(tmp, self.o(name))

    def mesh_lists(self, flag="--list", dmdl=False):
        args = []
        # dmdl: the models destroyed things turn into (records), drawn and solid but not loose
        for name in ("meshes_needed.txt", "worlds_meshes_needed.txt", "interiors_meshes_needed.txt") + \
                (("dmdl_meshes_needed.txt",) if dmdl else ()):
            if os.path.isfile(self.o(name)):
                args += [flag, self.o(name)]
        return args

    def scratch(self, name):
        d = self.w + "/" + name
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d, exist_ok=True)
        return d

    def rmtree(self, d):
        shutil.rmtree(d, ignore_errors=True)

    @staticmethod
    def read_lines(path):
        with open(path, encoding="utf-8", errors="surrogateescape", newline="") as f:
            return [line.rstrip("\r\n") for line in f]

    @staticmethod
    def write_lines(path, lines):
        with open(path, "w", encoding="utf-8", errors="surrogateescape", newline="\n") as f:
            for line in lines:
                f.write(line + "\n")

    # the stages --------------------------------------------------------------------------------------------------
    def stage_records(self):
        # records.osk + actor_records.osk (+ actors_meshes_needed.txt, actors_static_needed.txt): a full rewrite
        self.run(self.t("osk-records"), "--lang", self.lang, "--data", self.data, "--out", self.o("records.osk"),
                 "--no-keep-existing", "--allow-drop")

    def stage_scripts(self):
        self.run(self.t("osk-script"), "convert", "--data", self.data, "--out", self.o("scripts.osk.tmp"))
        self.publish("scripts.osk")
        if os.path.isfile(self.o("scripts.osk.tmp_report.txt")):
            replace(self.o("scripts.osk.tmp_report.txt"), self.o("scripts_report.txt"))

    def stage_questai(self):
        self.run(self.t("osk-questai"), "--lang", self.lang, "--data", self.data, "--out", self.o("quest_ai.osk"))

    def stage_env(self):
        D, O = self.data, self.out
        self.run(self.t("osk-env"), "--data", D, "--out", self.o("env.osk.tmp"))
        self.publish("env.osk")
        self.run(self.t("osk-env"), "--data", D, "--rooms", self.o("roomenv.osk.tmp"))
        self.publish("roomenv.osk")
        self.run(self.t("osk-sky"), "--data", D, "--outdir", O, "--out", self.o("sky.osk.tmp"), "--env",
                 self.o("env.osk"))
        self.publish("sky.osk")
        self.run(self.t("osk-sky"), "--stars", "--data", D, "--outdir", O, "--out", self.o("stars.osk.tmp"))
        self.publish("stars.osk")
        self.run(self.t("osk-tex"), "--data", D, "--list", self.o("stars_textures.txt"), "--outdir", O, "--out",
                 self.o("stars_tex.osk.tmp"), "--report", self.o("stars_tex_report"))
        self.publish("stars_tex.osk")
        # skyfx.osk: the weathers' sky models (WTHR MODL: auroras, Sovngarde's sky) with their textures, the table of
        # which weather shows which, and the precipitation records' textures; in a folder of its own, as osk-mesh
        # writes its side files (meshes_nonrender.txt ...) next to its output
        X = self.scratch("skyfx")
        self.run(self.t("osk-sky"), "--statics", "--data", D, "--outdir", X, "--out", os.path.join(X, "skyfx_table.osk"))
        self.run(self.t("osk-mesh"), "--data", D, "--outdir", X, "--list", os.path.join(X, "skyfx_meshes.txt"),
                 "--out", os.path.join(X, "skyfx_meshes.osk"), "--report", os.path.join(X, "skyfx_mesh_report"),
                 "--textures", "--tex-out", os.path.join(X, "skyfx_tex.osk"), "--tex-list",
                 os.path.join(X, "skyfx_textures.txt"))
        merge_paks(self.o("skyfx.osk.tmp"), [os.path.join(X, n) for n in ("skyfx_table.osk", "skyfx_meshes.osk",
                                                                             "skyfx_tex.osk")])
        self.publish("skyfx.osk")
        self.rmtree(X)

    def world_passes(self):
        # the whole map: Tamriel, every other exterior worldspace (test / FX worlds left out), every interior, and three
        # side tables. Run twice: the second pass reads meshes.osk from OUT for the real reference bounds.
        W, L, D = self.t("osk-world"), self.lang, self.data
        self.run(W, "--lang", L, "--data", D, "--mesh-variants", self.o("mesh_variants.txt"))
        self.run(W, "--lang", L, "--data", D, "--world", "Tamriel", "--whole", "--out", self.o("world_tamriel.osk.tmp"))
        self.publish("world_tamriel.osk")
        self.run_tee(self.o("logs/worlds_list.txt"), W, "--lang", L, "--data", D, "--all-worlds", "--exclude-worlds",
                     "CWTestHold,CWSiegeTestWorld,FXLightWorldSpace,Tamriel", "--exclude-pak",
                     self.o("world_tamriel.osk"), "--out", self.o("worlds.osk.tmp"))
        self.publish("worlds.osk")
        # exit 3 = a requested cell not found (never with --all-interiors)
        self.run(W, "--lang", L, "--data", D, "--all-interiors", "--out", self.o("interiors.osk.tmp"))
        self.publish("interiors.osk")
        self.run(W, "--lang", L, "--data", D, "--land-hide", self.o("landhide.osk.tmp"))
        self.publish("landhide.osk")
        self.run(W, "--cell-water", self.o("cellwater.osk.tmp"), "--paks",
                 self.o("worlds.osk") + "," + self.o("world_tamriel.osk"))
        self.publish("cellwater.osk")
        self.run(W, "--lang", L, "--data", D, "--lights", self.o("lights.osk.tmp"))
        self.publish("lights.osk")

    def stage_world(self):
        self.world_passes()

    def stage_world2(self):
        if not os.path.isfile(self.o("meshes.osk")):
            self.echo("meshes.osk missing: run the meshes stage first")
            raise StageFail(1)
        self.world_passes()

    def stage_anims(self):
        A = self.game("Skyrim - Animations.bsa")
        # the built-in list: every humanoid, beast-race and creature set (the beast skeletons extend the human one from
        # the meshes archive)
        self.run(self.t("osk-anim"), "convert", A, self.o("anims.osk.tmp"), self.o("anims_report.md"), "--meshes",
                 self.game("Skyrim - Meshes.bsa"))
        self.publish("anims.osk")
        self.run(self.t("osk-anim"), "convert", A, self.o("anims_turn.osk.tmp"), self.o("logs/anims_turn_report.md"),
                 self.lists + "/anims_turn.txt")
        self.publish("anims_turn.osk")
        self.run(self.t("osk-ragdoll"), "--data", self.data, "--out", self.o("ragdoll.osk.tmp"))
        self.publish("ragdoll.osk")
        self.run(self.t("osk-anim"), "fpcam", A, self.o("fpcam.osk.tmp"))
        self.publish("fpcam.osk")

    def stage_actors(self):
        D = self.data
        # the default set (bodies, heads the game builds on the fly); its textures go into textures.osk (meshes stage)
        S = self.scratch("actors")
        self.run(self.t("osk-skin"), "--outdir", S, "--data", D, "--default-set", "--anims", self.o("anims.osk"),
                 "--out", self.o("actors.osk.tmp"), "--report", self.o("actors_report"), *self.th)
        self.publish("actors.osk")
        shutil.copyfile(S + "/actors_textures_referenced.txt", self.o("actors_textures_referenced.txt"))
        # every skinned mesh the actor records use: people, the outfits they wear, creatures, people only scripts
        # create. osk-skin exits 1 for the few static NIFs in the list (they are drawn from actors_static.osk)
        S = self.scratch("actors_npc")
        self.echo("+ osk-skin actors_meshes_needed.txt")
        rc = self.call([self.t("osk-skin"), "--outdir", S, "--data", D, "--list", self.o("actors_meshes_needed.txt"),
                        "--anims", self.o("anims.osk"), "--out", self.o("actors_npc.osk.tmp"), "--report",
                        self.o("actors_npc_report"), "--lip"] + self.th)  # issue 4: FaceGen jaws for lip sync
        if rc != 0:
            self.echo(f"(osk-skin exit {rc}: static NIFs skipped)")
        self.publish("actors_npc.osk")
        shutil.copyfile(S + "/actors_textures_referenced.txt", self.o("actors_npc_textures_referenced.txt"))
        # their textures, people's capped at 512 (they rarely cover more than ~300 px of the 960x544 screen)
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list", self.o("actors_npc_textures_referenced.txt"),
                 "--cap", "hero=512", "--out", self.o("actors_npc_tex.osk.tmp"), "--report",
                 self.o("actors_npc_tex_report"), *self.th)
        self.publish("actors_npc_tex.osk")
        # weapons and shields people carry
        S = self.scratch("actors_static")
        self.run(self.t("osk-mesh"), "--outdir", S, "--data", D, "--list", self.o("actors_static_needed.txt"),
                 "--out", self.o("actors_static.osk.tmp"), "--textures", "--tex-out", self.o("actors_static_tex.osk.tmp"),
                 *self.th)
        self.publish("actors_static.osk")
        self.publish("actors_static_tex.osk")
        for d in ("actors", "actors_npc", "actors_static"):
            self.rmtree(self.w + "/" + d)

    def stage_player(self):
        D, A = self.data, self.game("Skyrim - Animations.bsa")
        S = self.scratch("player")
        self.run(self.t("osk-anim"), "convert", A, self.o("player_anims.osk.tmp"), self.o("player_anims_report.md"),
                 self.lists + "/player_anims_1st.txt")
        self.run(self.t("osk-anim"), "convert", A, self.o("player_moves.osk.tmp"), S + "/moves_report.md",
                 self.lists + "/player_moves_1st.txt")
        self.run(self.t("osk-skin"), "--outdir", S, "--data", D, "--list", self.lists + "/player_meshes.txt", "--out",
                 self.o("player_skin.osk.tmp"), "--report", self.o("player_skin_report"))
        shutil.copyfile(S + "/actors_textures_referenced.txt", self.o("player_textures_referenced.txt"))
        self.run(self.t("osk-mesh"), "--outdir", S, "--data", D, "--list", self.lists + "/player_arrows.txt", "--out",
                 self.o("arrows.osk.tmp"))
        try:
            with open(S + "/textures_referenced.txt", "rb") as src, \
                    open(self.o("player_textures_referenced.txt"), "ab") as dst:
                shutil.copyfileobj(src, dst)
        except OSError:
            pass
        self.run(self.t("osk-combatsnd"), "--data", D, "--out", self.o("combatsnd.osk"))
        for n in ("player_anims.osk", "player_moves.osk", "player_skin.osk", "arrows.osk"):
            self.publish(n)
        self.rmtree(S)

    def stage_meshes(self):
        T = []
        for name in ("textures_needed.txt", "worlds_textures_needed.txt", "interiors_textures_needed.txt",
                     "env_textures_needed.txt", "actors_textures_referenced.txt", "player_textures_referenced.txt"):
            if os.path.isfile(self.o(name)):
                T += ["--tex-list", self.o(name)]
        self.run(self.t("osk-mesh"), "--outdir", self.out, "--data", self.data, "--variants",
                 self.o("mesh_variants.txt"), *self.mesh_lists(dmdl=True), "--prefix", "meshes/sky", "--prefix",
                 "meshes/landscape/grass", "--out", self.o("meshes.osk.tmp"), "--textures", "--tex-out",
                 self.o("textures.osk.tmp"), *T, *self.th)
        self.publish("meshes.osk")
        self.publish("textures.osk")

    def stage_lodblk(self):
        # the distant LOD blocks (.btr terrain, .bto objects) once more with per-mesh detail levels: an overlay the game
        # mounts after meshes.osk
        S = self.scratch("lodblk")
        need = set()
        for path in glob.glob(glob.escape(self.out) + "/*meshes_needed.txt"):
            need.update(line for line in self.read_lines(path) if re.search(r"\.bt[ro]$", line))
        self.write_lines(self.o("lodblk_needed.txt"), sorted(need))
        self.run(self.t("osk-mesh"), "--outdir", S, "--data", self.data, "--list", self.o("lodblk_needed.txt"),
                 "--lod-blocks", "--out", self.o("meshes_lodblk.osk.tmp"), *self.th)
        self.publish("meshes_lodblk.osk")
        self.rmtree(S)

    def stage_collision(self):
        self.run(self.t("osk-collision"), "--outdir", self.out, "--data", self.data, *self.mesh_lists(dmdl=True), "--out",
                 self.o("collision.osk.tmp"), *self.th)
        self.publish("collision.osk")

    def stage_physics(self):
        self.run(self.t("osk-physics"), "--data", self.data, *self.mesh_lists(), "--out", self.o("physics.osk.tmp"), *self.th)
        self.publish("physics.osk")

    def stage_navmesh(self):
        WA = ["--world", "Tamriel:-128:127:-128:127"]
        try:
            for line in self.read_lines(self.o("logs/worlds_list.txt")):
                if re.search(r"^world .* x\[", line):
                    WA += ["--world", line.split()[1] + ":-128:127:-128:127"]
        except OSError:
            pass
        if len(WA) <= 2:
            self.echo("no worldspaces found in logs/worlds_list.txt: run the world stage again")
            raise StageFail(1)
        self.run(self.t("osk-navmesh"), "--data", self.data, "--interiors-pak", self.o("interiors.osk"), *WA, "--out",
                 self.o("navmesh.osk.tmp"))
        self.publish("navmesh.osk")
        self.run(self.t("osk-navroute"), self.o("navmesh.osk"), self.o("navroute.osk.tmp"))
        self.publish("navroute.osk")

    def stage_chargen(self):
        S = self.scratch("chargen")
        self.run(self.t("osk-chargen"), "--lang", self.lang, "--data", self.data, "--out", S, "--anims",
                 self.o("anims.osk"), *self.th)
        replace(S + "/chargen.osk", self.o("chargen.osk"))
        replace(S + "/chargen_tex.osk", self.o("chargen_tex.osk"))
        self.rmtree(S)

    def stage_audio(self):
        S = self.scratch("audio")
        # sounds, music, and the voices of the Helgen / Riverwood / Whiterun quests
        self.run(self.t("osk-audio"), "--data", self.data, "--out", S, "--lang", self.lang, "--ffmpeg",
                 self.ffmpeg)
        for name in sorted(os.listdir(S)):
            replace(S + "/" + name, self.o(name))
        self.run(self.t("osk-soundscape"), "--data", self.data, "--out", self.out, "--music", self.o("music.osk"))
        self.rmtree(S)

    def stage_voices(self):
        if not self.extra_voices:
            try:
                os.remove(self.o("voices_generic.osk"))
            except OSError:
                pass
            self.echo("left out (--no-extra-voices)")
            return
        # every other line the actors can speak, minus voices.osk; writes voices_generic.osk.tmp and renames it itself
        self.run(self.t("osk-audio"), "--data", self.data, "--out", self.out, "--slice-voices", "--records",
                 self.o("records.osk"), "--actor-records", self.o("actor_records.osk"), "--exclude-pak",
                 self.o("voices.osk"), "--budget-mb", "900", "--lang", self.lang, "--ffmpeg", self.ffmpeg)

    def stage_doors(self):
        self.run(self.t("osk-doors"), "--data", self.data, "--variants", self.o("mesh_variants.txt"), "--out",
                 self.o("doors.osk.tmp"))
        self.publish("doors.osk")

    def stage_effects(self):
        S, D = self.scratch("effects"), self.data
        self.run(self.t("osk-emittance"), "--data", D, "--out", self.o("emittance.osk.tmp"))
        self.publish("emittance.osk")
        self.run(self.t("osk-snow"), "--data", D, "--out", self.o("snow.osk.tmp"))
        self.publish("snow.osk")
        self.write_lines(S + "/snow_tex.txt", ["textures/effects/projectednoise.dds"])
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list", S + "/snow_tex.txt", "--out",
                 self.o("snow_tex.osk.tmp"))
        self.publish("snow_tex.osk")
        self.run(self.t("osk-effpal"), "--data", D, "--out", self.o("effpal.osk.tmp"))
        self.publish("effpal.osk")
        # the effect models the game starts itself (engine/app/app.c FXM_*): dragon fire breath, its impact and burning
        # ground, blood sprays; and every magic effect's art (--magic-art: hand, projectile, impact, explosion models,
        # engine/app/app_magic.c) (issue #4)
        fx = ["magic/magdragonfire01.nif", "magic/magdragonfrost01.nif", "effects/impacteffects/fxdragonfireimpact.nif", "effects/fxfire01new.nif",
              "effects/impacteffects/bloodsprayimpact01.nif", "effects/impacteffects/bloodsprayalduinimpact.nif",
              "effects/impacteffects/bloodspraylargeimpact01.nif", "effects/bloodspraydecap01.nif"]
        self.run(self.t("osk-particles"), "--data", D, "--out", self.o("particles.osk.tmp"), "--magic-art",
                 S + "/magic_models.txt", *[a for m in fx for a in ("--mesh", m)])
        self.publish("particles.osk")
        if not os.path.isfile(self.o("particles_textures_needed.txt")):
            self.echo("osk-particles wrote no texture list")
            raise StageFail(1)
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list", self.o("particles_textures_needed.txt"),
                 "--out", self.o("particles_tex.osk.tmp"), *self.th)
        self.publish("particles_tex.osk")
        # the mesh parts of those models (glow cones, fireball cores, hand glows) and the textures no other pak has
        self.write_lines(S + "/magicfx.txt", self.read_lines(S + "/magic_models.txt") + ["meshes/" + m for m in fx])
        M = S + "/magicfx"
        os.makedirs(M, exist_ok=True)
        self.run(self.t("osk-mesh"), "--outdir", M, "--data", D, "--list", S + "/magicfx.txt", "--out",
                 self.o("magicfx.osk.tmp"), *self.th)
        with open(M + "/tex_new.raw", "wb") as f:
            self.run(sys.executable, "-I", "-X", "utf8", ROOT + "/scripts/pak_missing.py", M + "/textures_referenced.txt",
                     self.o("textures.osk"), self.o("particles_tex.osk"), stdout=f)
        self.write_lines(M + "/tex_new.txt", self.read_lines(M + "/tex_new.raw"))  # LF ends (Windows prints CRLF)
        self.run(self.t("osk-tex"), "--outdir", M, "--data", D, "--list", M + "/tex_new.txt", "--out",
                 self.o("magicfx_tex.osk.tmp"), *self.th)
        self.publish("magicfx.osk")
        self.publish("magicfx_tex.osk")
        self.rmtree(S)

    def stage_ui(self):
        S, D, L = self.scratch("ui"), self.data, ["--lang", self.lang]
        # the baked HUD, system menus and race menu, and the game's own menu movies (packed: the game reads NAME.oswz
        # first)
        self.run(self.t("osk-hud"), "bake", D, self.o("hud.osk.tmp"), *L)
        self.publish("hud.osk")
        self.run(self.t("osk-hud"), "bake-menus", D, self.o("menus.osk.tmp"), *L)
        self.publish("menus.osk")
        self.run(self.t("osk-hud"), "bake-racemenu", D, self.o("racemenu.osk.tmp"), *L)
        self.publish("racemenu.osk")
        # the movies are interface/NAME.swf or interface/exported/NAME.gfx, in the archive or as loose files (those win)
        with open(S + "/bsa_interface.txt", "wb") as f:
            self.run(self.t("osk-bsa"), "list", "--prefix", "interface/", self.game("Skyrim - Interface.bsa"),
                     self.game("Update.bsa"), stdout=f)
        movies = [line.split()[-1].lower() for line in self.read_lines(S + "/bsa_interface.txt") if line.split()]
        for loose in [os.path.join(D, n) for n in os.listdir(D) if n.lower() == "interface"]:
            for dirpath, _, files in os.walk(loose):
                rel = os.path.relpath(dirpath, D).replace("\\", "/")
                movies += [(rel + "/" + n).lower() for n in files]
        self.write_lines(S + "/movies.txt", movies)
        movies = set(movies)
        for m in UI_MOVIES:
            mv = next((c for c in (m + ".swf", "exported/" + m + ".gfx", m + ".gfx", "exported/" + m + ".swf")
                       if "interface/" + c in movies), "")
            if not mv:
                self.echo(f"interface movie {m} not found in Skyrim - Interface.bsa")
                raise StageFail(1)
            # a book's text can switch to the game's other book fonts: bake them at the sizes the pages show them
            fonts = []
            if m == "book":
                fonts = ["$SkyrimBooks=18,34", "$HandwrittenFont=18,30", "$DaedricFont=18,34", "$DragonFont=18,34",
                         "$DwemerFont=18", "$FalmerFont=18", "$MageScriptFont=18", "$SkyrimBooks_UnreadableFont=18"]
            self.run(self.t("osk-hud"), "swf", D, mv, S + "/" + m + ".oswf", *L, *fonts)
        self.run(self.t("osk-oswz"), S, *sorted(glob.glob(glob.escape(S) + "/*.oswf")))
        for m in UI_MOVIES:
            for ext in (".oswf", ".oswz"):
                replace(S + "/" + m + ext, self.o(m + ext))
        self.run(self.t("osk-skillsky"), "--data", D, "--out", self.o("skillsky.osk.tmp"))
        self.publish("skillsky.osk")
        self.run(self.t("osk-map"), "--lang", self.lang, "--data", D, "--out", self.o("map.osk.tmp"))
        self.publish("map.osk")
        # what the menus read from the plugins, and the models only they show (items in the inventory, spells, loading
        # screens), with their textures
        with open(S + "/uirec.txt", "wb") as f:
            self.run(self.t("osk-uirec"), "--lang", self.lang, "--data", D, "--out", self.o("ui_records.osk.tmp"),
                     "--have", ",".join(self.o(p) for p in ("meshes.osk", "actors_static.osk", "actors.osk",
                                                            "actors_npc.osk")),
                     "--missing", S + "/menu_missing.txt", stdout=f)
        self.publish("ui_records.osk")
        books = [line[5:] if line.startswith("book ") else line
                 for line in self.read_lines(S + "/uirec.txt") if line.split()[:1] == ["book"]]
        self.write_lines(S + "/books_all.txt", books)
        self.write_lines(S + "/notes.txt", [b for b in books if "/note" in b])
        self.write_lines(S + "/books.txt", [b for b in books if "/note" not in b])
        # loading-screen models are posed through their nodes; their skinned parts keep a standing bind pose (issue 4)
        self.write_lines(S + "/screens.txt", [line[7:] for line in self.read_lines(S + "/uirec.txt")
                                              if line.startswith("screen ")])
        self.write_lines(S + "/lock.txt", ["meshes/interface/lockpicking/lockpick01.nif",
                                           "meshes/interface/lockpicking/lockpicklock01.nif",
                                           "meshes/interface/lockpicking/lockpickshiv01.nif"])
        self.menu_pak("menu_meshes.osk", "menu_textures.osk", S + "/menu_missing.txt", "--node-pose-list",
                      S + "/screens.txt", only_new=True)
        self.menu_pak("menu_lock.osk", "menu_lock_tex.osk", S + "/lock.txt")
        # books and notes as they lie open (the end of their opening animation)
        self.menu_pak("menu_books.osk", "menu_books_tex.osk", S + "/books.txt", "--pose",
                      "meshes/clutter/books/book01/character assets/skeleton.hkx",
                      "meshes/clutter/books/book01/animations/bookopen.hkx")
        self.menu_pak("menu_notes.osk", "menu_notes_tex.osk", S + "/notes.txt", "--pose",
                      "meshes/clutter/books/note01/character assets/skeleton.hkx",
                      "meshes/clutter/books/note01/animations/noteopen.hkx")
        # particle systems of the models the menus show (the magic menu's spell art)
        self.run(self.t("osk-particles"), "--data", D, "--menu", S + "/menu_missing.txt", "--out",
                 S + "/menu_particles.osk")
        replace(S + "/menu_particles.osk", self.o("menu_particles.osk"))
        self.rmtree(S)

    def menu_pak(self, meshes, textures, lst, *opts, only_new=False):
        """the models of a menu list and their textures; only_new leaves out the textures the game already has in its
        other texture paks"""
        mo, to = self.o(meshes), self.o(textures)
        d = self.scratch("ui_" + meshes)
        if only_new:
            self.run(self.t("osk-mesh"), "--outdir", d, "--data", self.data, "--variants", self.o("mesh_variants.txt"),
                     "--list", lst, "--out", mo + ".tmp", *opts, *self.th)
            with open(d + "/tex_new.raw", "wb") as f:
                self.run(sys.executable, "-I", "-X", "utf8", ROOT + "/scripts/pak_missing.py",
                         d + "/textures_referenced.txt", self.o("textures.osk"), self.o("actors_npc_tex.osk"),
                         self.o("actors_static_tex.osk"), self.o("chargen_tex.osk"), stdout=f)
            self.write_lines(d + "/tex_new.txt", self.read_lines(d + "/tex_new.raw"))  # LF ends (Windows prints CRLF)
            self.run(self.t("osk-tex"), "--outdir", d, "--data", self.data, "--list", d + "/tex_new.txt", "--out",
                     to + ".tmp", *self.th)
        else:
            self.run(self.t("osk-mesh"), "--outdir", d, "--data", self.data, "--variants", self.o("mesh_variants.txt"),
                     "--list", lst, "--out", mo + ".tmp", "--textures", "--tex-out", to + ".tmp", *opts, *self.th)
        replace(mo + ".tmp", mo)
        replace(to + ".tmp", to)
        self.rmtree(d)

    def stage_worldmap(self):
        self.run(self.t("osk-worldmap"), "--data", self.data, "--paks", self.out, "--out", self.o("worldmap.osk.tmp"))
        self.publish("worldmap.osk")

    def stage_lodsnow(self):
        lst = self.w + "/lodsnow_list.txt"
        self.write_lines(lst, [line for line in self.read_lines(self.o("lodblk_needed.txt")) if line.endswith(".bto")])
        self.run(self.t("osk-lodsnow"), "--list", lst, "--pak", self.o("meshes.osk"), "--pak",
                 self.o("meshes_lodblk.osk"), "--data", self.data, "--out", self.o("lodsnow.osk.tmp"))
        self.publish("lodsnow.osk")

    def stage_occmesh(self):
        # The occluder table the Vita's 4th core tests against (loaded whole into memory at start). It covers the area
        # it was measured on, HARDWARE: Helgen to Riverwood and Whiterun (Tamriel 0..11 x -25..0) and the city of
        # Whiterun, 800 KB. A table for the whole map is 7 MB of memory and has never run on a Vita.
        S = self.scratch("occmesh")
        W, L, D = self.t("osk-world"), self.lang, self.data
        self.run(W, "--lang", L, "--data", D, "--world", "Tamriel", "--min-x", "0", "--max-x", "11", "--min-y", "-25",
                 "--max-y", "0", "--mesh-pak", self.o("meshes.osk"), "--out", S + "/world_tamriel.osk")
        self.run(W, "--lang", L, "--data", D, "--world", "WhiterunWorld", "--min-x", "4", "--max-x", "7", "--min-y",
                 "-3", "--max-y", "0", "--mesh-pak", self.o("meshes.osk"), "--out", S + "/world_whiterun.osk")
        self.run(self.t("osk-occmesh"), "--world", S + "/world_tamriel.osk", "--world", S + "/world_whiterun.osk",
                 "--meshes", self.o("meshes.osk"), "--max-tris", "48", "--out", self.o("occmesh.osk.tmp"))
        self.publish("occmesh.osk")
        self.rmtree(S)

    def stage_pvs(self):
        # the walled cities, one at a time (resumable), then one table
        # Whiterun, Windhelm, Riften, Markarth, Solitude (OSK_PVS_WORLDS overrides: world form ids, comma separated)
        S = self.w + "/pvs"
        os.makedirs(S, exist_ok=True)
        M = []
        for w in os.environ.get("OSK_PVS_WORLDS", "0x1A26F,0x1691D,0x16BB4,0x16D71,0x37EDF").split(","):
            w = w.strip()
            if not w:
                continue
            part = S + "/" + w + ".osk"
            # osk-pvs writes OUT.tmp and renames it when complete
            if not (os.path.isfile(part) and os.path.getsize(part) > 0):
                self.run(self.t("osk-pvs"), "--data", self.out + "/", "--world", w, "--out", part, *self.th)
            M += ["--merge", part]
        self.run(self.t("osk-pvs"), *M, "--out", self.o("pvs.osk.tmp"))
        self.publish("pvs.osk")
        self.rmtree(S)

    def stage_actorlod(self):
        self.run(self.t("osk-actorlod"), "--out", self.o("actorlod.osk.tmp"), *self.th, self.o("actors.osk"),
                 self.o("actors_npc.osk"), self.o("player_skin.osk"))
        self.publish("actorlod.osk")

    def stage_textail(self):
        self.run(self.t("osk-textail"), "--out", self.o("textures_tail.osk"), self.o("actors_static_tex.osk"),
                 self.o("actors_npc_tex.osk"), self.o("textures.osk"))

    def stage_relayout(self):
        # world first-use order of the streamed paks (the memory card pays ~3 ms per scattered read); payloads verified
        # equal, then the tail table, which records offsets, is rebuilt (atsolid.osk, the other one, is the next stage)
        S = self.scratch("relayout")
        self.run(self.t("osk-pakorder"), "order", "--data", self.out + "/", "--out", S + "/pak_order.txt")
        for p in ("world_tamriel.osk", "interiors.osk", "meshes.osk", "textures.osk", "collision.osk"):
            self.run(self.t("osk-pakorder"), "apply", self.o(p), S + "/pak_order.txt", S + "/" + p)
            self.run(self.t("osk-pakorder"), "verify", self.o(p), S + "/" + p)
            replace(S + "/" + p, self.o(p))
        self.stage_textail()
        self.rmtree(S)

    def stage_atsolid(self):
        # alpha-tested materials whose texture alpha never fails the test (drawn as opaque); records mesh offsets
        L = []
        for p in ATSOLID_LATE:
            f = self.o(p + ".osk")
            if os.path.isfile(f) and os.path.getsize(f) > 0:
                L += ["--pak", f]
        try:
            os.remove(self.o("atsolid.osk"))
        except OSError:
            pass
        self.run(self.view, "--data", self.out, "--mesh-overlay", self.o("meshes_lodblk.osk"), *L, "--atsolid-scan",
                 self.o("atsolid.osk.tmp"))
        self.publish("atsolid.osk")


# ------------------------------------------------------------------------------------------------------------- main
def say(*lines):
    for line in lines:
        print(line, flush=True)


def die(msg):
    print("convert_all: " + msg, file=sys.stderr, flush=True)
    say("@@ END fail")
    sys.exit(1)


def write_text(path, text):
    """the whole file or nothing: under a temporary name, then renamed"""
    with open(path + ".tmp", "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    replace(path + ".tmp", path)


def remove(path):
    try:
        os.remove(path)
    except OSError:
        pass


LOCKS = []  # held until the process ends


def lock_folder(path):
    """Keeps a second conversion out of this folder as long as this one runs; False when one is there."""
    f = open(path, "a+")
    try:
        if WINDOWS:
            import msvcrt
            f.seek(0)
            msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
        else:
            import fcntl
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError as e:
        if isinstance(e, BlockingIOError) or (WINDOWS and e.errno == 13):  # taken
            f.close()
            return False  # any other error: a disk without locks
    LOCKS.append(f)
    return True


def check_space(out, stages, extra_voices):
    """Stops before a run that would fill the disk. A stage's new files are written beside the old ones."""
    need = grow = 0
    for s in stages:
        old = sum(os.path.getsize(p) for p in (os.path.join(out, f) for f in stage_outs(s, extra_voices))
                  if os.path.isfile(p))
        mb = STAGE_MB.get(s, 5) if s != "voices" or extra_voices else 0
        need = max(need, grow + (mb << 20))
        if s not in ("world2", "relayout"):  # these replace files that are counted already
            grow += max(0, (mb << 20) - old)
    need = max(need, grow) + (300 << 20)
    free = shutil.disk_usage(out).free
    if stages and free < need:
        die(f"the disk of {out} has {free / (1 << 30):.1f} GB free; this needs {need / (1 << 30):.1f} GB. Free some space "
            "or choose a folder on another disk with --out")


def what_to_do(rc, log_path, out):
    """One sentence for the player about a failed stage."""
    try:
        with open(log_path, encoding="utf-8", errors="replace") as f:
            log = f.read()[-200000:]
    except OSError:
        log = ""
    if shutil.disk_usage(out).free < 200 << 20 or "No space left" in log:
        return "the disk is full. Free some space and run the same command again; the finished stages are kept"
    if rc in (-9, 137, -1073741801) or "bad_alloc" in log:
        return ("the computer ran out of memory. Close other programs and run the same command again, with --threads 2 if "
                "it happens again; the finished stages are kept")
    if "cannot run" in log or rc in (126, 127):
        return ("a converter could not be started. Unpack the whole release again and let your virus scanner allow it; "
                "then run the same command again")
    return ("run the same command again; the finished stages are kept. If it stops here again, " + REPAIR +
            f", and if that does not help, report it with the log {log_path}")


def csv_set(s):
    return {x for x in (s or "").split(",") if x}


# The languages Skyrim (2011) was sold in, as its string tables name them; English first (preferred when several are there).
LANGUAGES = ("English", "German", "French", "Italian", "Spanish", "Polish", "Czech", "Russian", "Japanese")


def loose_languages(data):
    """The languages with a Skyrim string table in Data/Strings."""
    try:
        folder = next(os.path.join(data, n) for n in sorted(os.listdir(data)) if n.lower() == "strings")
        names = {n.lower() for n in os.listdir(folder) if os.path.isfile(os.path.join(folder, n))}
    except (OSError, StopIteration):
        return []
    known = {x.lower(): x for x in LANGUAGES}
    got = [m.group(1) for m in (re.fullmatch(r"skyrim_(.+)\.strings", n) for n in names) if m]
    return [x for x in LANGUAGES if x.lower() in got] + sorted(x for x in got if x not in known)


def archive_languages(data):
    """The languages whose tables are inside Skyrim - Interface.bsa (it carries several, whatever language was bought)."""
    names = archive_names(game_file(data, "Skyrim - Interface.bsa"))
    return [x for x in LANGUAGES if f"skyrim_{x.lower()}.strings" in names]


def game_language(data):
    """The language the game itself is set to: sLanguage in Skyrim_default.ini beside the Data folder ('' if unknown)."""
    try:
        folder = os.path.dirname(os.path.realpath(data))
        with open(game_file(folder, "Skyrim_default.ini"), encoding="utf-8", errors="replace") as f:
            m = re.search(r"^\s*sLanguage\s*=\s*(\w+)", f.read(), re.M | re.I)
        return next((x for x in LANGUAGES if m and x.lower() == m.group(1).lower()), "")
    except OSError:
        return ""


def choose_language(data, wanted=""):
    """(language, note, problem): the string tables to convert with."""
    loose = loose_languages(data)
    if wanted:
        every = loose + [x for x in archive_languages(data) if x not in loose]
        lang = next((x for x in every if x.lower() == wanted.lower()), "")
        if lang:
            return lang, "", ""
        return "", "", (f'this Skyrim has no {wanted} text (no Skyrim_{wanted}.STRINGS in "{os.path.join(data, "Strings")}"). '
                        f"It has: {', '.join(every) or 'none'}. To change it: Steam, right-click Skyrim, Properties, "
                        "Language; wait for the download, then convert again")
    own = game_language(data)
    if len(loose) == 1:
        return loose[0], "", ""
    if loose:
        lang = own if own in loose else "English" if "English" in loose else ""
        if not lang:
            return "", "", f"Skyrim's text is there in {' and '.join(loose)}; choose one with --lang LANGUAGE"
        other = next(x for x in loose if x != lang)
        return lang, f"{' and '.join(loose)} text found; using {lang} (--lang {other} selects {other})", ""
    packed = archive_languages(data)
    if own in packed:
        return own, "", ""
    if len(packed) == 1:
        return packed[0], "", ""
    if packed:
        return "", "", f"Skyrim's text is there in {' and '.join(packed)}; choose one with --lang LANGUAGE"
    return "", "", f'no Skyrim text (Skyrim_LANGUAGE.STRINGS) in "{os.path.join(data, "Strings")}"; {REPAIR}'


def build_id(bin_dir):
    try:
        with open(os.path.join(bin_dir, "BUILD_ID")) as f:
            return f.read().strip()
    except OSError:
        pass
    try:
        return subprocess.check_output(["git", "-C", ROOT, "rev-parse", "--short", "HEAD"], text=True,
                                       stderr=subprocess.DEVNULL).strip()
    except (OSError, subprocess.CalledProcessError):
        return "unknown"


def parse_args(argv):
    a = {"data": None, "out": os.environ.get("OSK_INSTALL_OUT") or os.path.join(os.path.expanduser("~"),
                                                                                 "OpenSK-Vita-install"),
         "bin": os.environ.get("OSK_BIN", ""), "extra_voices": True, "threads": "", "lang": "", "redo": "", "only": "",
         "skip": "", "list": False}
    i = 0
    takes = {"--data": "data", "--out": "out", "--bin": "bin", "--lang": "lang", "--threads": "threads",
             "--redo": "redo", "--only": "only", "--skip": "skip"}
    while i < len(argv):
        x = argv[i]
        if x in takes:
            if i + 1 >= len(argv):
                print(f"convert_all: {x} needs a value (see --help)", file=sys.stderr)
                sys.exit(2)
            a[takes[x]] = argv[i + 1]
            i += 1
        elif x == "--no-extra-voices":
            a["extra_voices"] = False
        elif x == "--list":
            a["list"] = True
        elif x in ("-h", "--help"):
            print(__doc__.strip())
            sys.exit(0)
        else:
            print(f"convert_all: unknown option {x} (see --help)", file=sys.stderr)
            sys.exit(2)
        i += 1
    return a


def main(argv):
    a = parse_args(argv)
    if a["list"]:
        for s in STAGES:
            print(f"{s:<10} {STAGE_DESC[s]}")
        return 0

    # --------------------------------------------------------------------------------------------------------- checks
    data = (a["data"] or default_data()).rstrip("/\\") or "/"
    if not data or data == "/":
        die("Skyrim was not found on this computer: install it with Steam, or name its Data folder with --data")
    problem = check_game(data)
    if problem:
        die(problem + ("" if a["data"] else " (or name another Data folder with --data)"))
    lang, note, problem = choose_language(data, a["lang"])
    if problem:
        die(problem)
    if note:
        print("convert_all: " + note, file=sys.stderr, flush=True)
    out = a["out"]
    try:
        os.makedirs(out, exist_ok=True)
        with open(os.path.join(out, ".write_test"), "w"):
            pass
        os.remove(os.path.join(out, ".write_test"))
    except OSError as e:
        die(f'cannot write to the output folder "{out}" ({e.strerror or e}): choose another one with --out')
    out = os.path.realpath(out)
    real_data = os.path.realpath(data)
    if same_path(out, real_data):
        die("the output folder must not be the Data folder")
    if os.path.normcase(out + os.sep).startswith(os.path.normcase(real_data.rstrip(os.sep) + os.sep)):
        die("the output folder must not be inside the Data folder")

    bin_dir = a["bin"]
    if not bin_dir:
        if os.path.isfile(os.path.join(ROOT, "bin", "osk-mesh" + EXE)):
            bin_dir = os.path.join(ROOT, "bin")
        else:
            bin_dir = os.path.join(ROOT, "build", "host", "tools", "oskc")
            if os.path.isfile(os.path.join(ROOT, "CMakePresets.json")):
                say("convert_all: building the converters (cmake --preset host)")
                for cmd in (["cmake", "--preset", "host"], ["cmake", "--build", "--preset", "host"]):
                    try:
                        rc = subprocess.call(cmd, cwd=ROOT, stdout=subprocess.DEVNULL)
                    except OSError:
                        rc = 127
                    if rc != 0:
                        die("building the converters failed: run 'cmake --build --preset host' to see why")
    bin_dir = bin_dir.rstrip("/\\")
    view = os.path.join(bin_dir, "osk-view" + EXE)
    if not os.path.isfile(view):
        view = os.path.join(os.path.dirname(bin_dir), "osk-view" + EXE)
    for t in CONVERTERS:
        p = os.path.join(bin_dir, t + EXE)
        if not (os.path.isfile(p) and os.access(p, os.X_OK)):
            die(f"converter {p} is missing: unpack the whole release again (a virus scanner can remove programs)")
    if not os.path.isfile(view):
        die(f"osk-view is missing (looked in {bin_dir} and {os.path.dirname(bin_dir)})")
    lists = os.environ.get("OSK_LISTS", "")
    if not lists:
        lists = os.path.join(ROOT, "tools", "oskc", "lists")
        if not os.path.isdir(lists):
            lists = os.path.join(ROOT, "lists")
    if not os.path.isfile(os.path.join(lists, "player_meshes.txt")):
        die(f"converter lists missing ({os.path.join(lists, 'player_meshes.txt')})")

    ffmpeg = find_ffmpeg()
    skip, only, redo = csv_set(a["skip"]), csv_set(a["only"]), csv_set(a["redo"])

    def want_stage(s):
        return s not in skip and (not only or s in only)

    if any(want_stage(s) for s in ("audio", "voices")) and not ffmpeg:
        how = ("winget install Gyan.FFmpeg" if WINDOWS else "brew install ffmpeg" if sys.platform == "darwin" else
               "with your package manager, for example: sudo apt install ffmpeg")
        die(f"ffmpeg not found; it decodes Skyrim's music and voices. Install it ({how}) or set FFMPEG=/path")
    stages_dir = os.path.join(out, ".stages")
    for d in (stages_dir, os.path.join(out, "logs"), os.path.join(out, ".work")):
        os.makedirs(d, exist_ok=True)
    if not lock_folder(os.path.join(stages_dir, "lock")):
        die(f'another conversion is running in "{out}": wait for it, or stop it first')
    # A mark without a language is from a version that kept one for the whole folder (before that: always English).
    try:
        with open(os.path.join(stages_dir, "language"), encoding="utf-8", errors="replace") as f:
            previous_lang = f.read().strip() or "English"
    except OSError:
        previous_lang = "English"
    for s in TEXT_STAGES:
        mark = os.path.join(stages_dir, s + ".done")
        m = read_mark(mark)
        if m is not None and "language" not in m:
            with open(mark, "a", encoding="utf-8", newline="\n") as f:
                f.write(f"language {previous_lang}\n")
    if previous_lang.lower() != lang.lower():
        say(f"convert_all: language changed from {previous_lang} to {lang}; the stages with text or voices will be rebuilt")
    write_text(os.path.join(stages_dir, "language"), lang + "\n")
    # what a run that was cut off left half written
    for f in {f for s in STAGES for f in stage_outs(s)}:
        remove(os.path.join(out, f + ".tmp"))
    t0 = time.time()

    conv = Converter({"data": tool_path(data), "out": tool_path(out), "bin": tool_path(bin_dir),
                      "lists": tool_path(lists), "view": view, "ffmpeg": ffmpeg, "lang": lang,
                      "extra_voices": a["extra_voices"], "threads": a["threads"]})
    esm_bytes = os.path.getsize(os.path.join(data, "Skyrim.esm"))
    converters_id = build_id(bin_dir)

    extra = a["extra_voices"]

    def mark_of(s):
        return os.path.join(stages_dir, s + ".done")

    def stale(s):
        return why_stale(out, s, lang, extra)

    def write_manifest():
        # what the finished stages made, by which converters, from which game files; "complete yes" once every stage
        # but the optional ones is done. The installer copies exactly what it lists. Rewritten after every stage, so it
        # always matches the files (a run stopped in the optional last stage leaves a complete, copyable set).
        ready = {s for s in STAGES if not stale(s)}
        complete = all(s in ready for s in STAGES if s not in OPTIONAL_STAGES)
        files = {f: os.path.getsize(os.path.join(out, f)) for s in ready for f in stage_outs(s, extra)
                 if f.endswith((".osk", ".oswf", ".oswz"))}
        lines = ["# OpenSK-Vita converted data. Derived from your copy of Skyrim: for your own use, never share it.",
                 "made " + time.strftime("%Y-%m-%d %H:%M:%S"), "converters " + converters_id,
                 f"skyrim_esm_bytes {esm_bytes}", "complete " + ("yes" if complete else "no")]
        write_text(os.path.join(out, "opensk_manifest.txt"),
                   "\n".join(lines + [f"file {f} {files[f]}" for f in sorted(files)]) + "\n")

    # What a stage's files held before it ran again: kept until it is finished, so a run cut off in between still knows
    # which later stages have to follow.
    def was_of(s):
        return os.path.join(stages_dir, s + ".was")

    def read_by_others(s):
        """the files of stage s that other stages read; the world's own files come out of its second pass"""
        used = {f for t in INPUTS for f in INPUTS[t]}
        return [f for f in stage_outs(s, extra) + SIDE_OUTS.get(s, []) if f in used and
                not (s == "world" and f.endswith(".osk")) and not (s == "world2" and f.endswith(".txt"))]

    def unmark(s):
        """stage s has to run (again)"""
        if os.path.isfile(mark_of(s)):
            write_text(was_of(s), "".join(f"{f} {content_id(os.path.join(out, f))}\n" for f in read_by_others(s)))
            remove(mark_of(s))

    def changed_by(s):
        """the files of stage s that are not what they were; all of them when that is not known"""
        try:
            with open(was_of(s), encoding="utf-8") as f:
                was = dict(line.rstrip("\n").split(" ", 1) for line in f)
        except (OSError, ValueError):
            was = {}
        return {f for f in read_by_others(s) if not was.get(f) or was[f] != content_id(os.path.join(out, f))}

    n = sum(1 for s in STAGES if want_stage(s))
    say(f"convert_all: Skyrim data  {data}", f"convert_all: output       {out}", f"convert_all: language     {lang}",
        f"convert_all: converters   {bin_dir}", f"convert_all: ffmpeg       {ffmpeg or '(not found)'}", f"@@ BEGIN {n}")
    todo = {s: stale(s) or ("asked for" if "all" in redo or s in redo else "") for s in STAGES if want_stage(s)}
    old = [s for s in todo if todo[s] and os.path.isfile(mark_of(s))]
    if old and "all" not in redo:
        say(f"convert_all: {len(todo) - sum(1 for s in todo if todo[s])} of {n} stages are up to date; again: " +
            ", ".join(f"{s} ({todo[s]})" for s in old))
    check_space(out, [s for s in todo if todo[s]], extra)
    write_manifest()
    i = 0
    for s in STAGES:
        if not want_stage(s):
            continue
        i += 1
        say(f"@@ STAGE {i} {n} {s} {STAGE_DESC[s]}")
        outs = stage_outs(s, extra)
        if not ("all" in redo or s in redo or stale(s)):
            say(f"@@ SKIP {s}")
            continue
        for x in ("world", "world2") if s == "world" else (s,):  # the second pass always follows the first
            unmark(x)
        for t in LAYOUT_AFTER:
            if s in LAYOUT_AFTER[t].split():
                unmark(t)
        log_path = os.path.join(out, "logs", s + ".log")
        t = time.time()
        conv.peak = 0
        say(f"== [{int(t - t0)}s] {i}/{n} {s}: {STAGE_DESC[s]}")
        rc = 0
        with open(log_path, "w", encoding="utf-8", errors="replace", newline="\n") as log:
            conv.log = log
            try:
                getattr(conv, "stage_" + s)()
            except StageFail as e:
                rc = e.rc or 1
            except OSError as e:
                log.write(f"convert_all: {e}\n")
                rc = 1
            if rc == 0:
                for f in outs:
                    p = os.path.join(out, f)
                    if not (os.path.isfile(p) and os.path.getsize(p) > 0):
                        log.write(f"convert_all: stage {s} finished but {f} is missing\n")
                        rc = 1
            conv.log = None
        if rc != 0:
            print(f"convert_all: stage '{s}' failed. Last lines of {log_path}:", file=sys.stderr)
            try:
                with open(log_path, encoding="utf-8", errors="replace") as f:
                    sys.stderr.write("".join(f.readlines()[-25:]))
            except OSError:
                pass
            print("convert_all: " + what_to_do(rc, log_path, out), file=sys.stderr, flush=True)
            say(f"@@ FAIL {s} {log_path}", "@@ END fail")
            return 1
        # what the stages that read these files made from the old ones is out of date
        changed = changed_by(s)
        for x in STAGES:
            if x != s and changed & set(INPUTS.get(x, [])):
                unmark(x)
        write_text(mark_of(s), f"{time.strftime('%Y-%m-%d %H:%M:%S')}\nformat {STAGE_FORMAT.get(s, 1)}\n" +
                   (f"language {lang}\n" if s in TEXT_STAGES else ""))
        remove(was_of(s))
        write_manifest()
        peak = f", at most {conv.peak / (1 << 30):.1f} GB of memory" if conv.peak else ""
        say(f"@@ DONE {s} {int(time.time() - t)}", f"   {int(time.time() - t)} s{peak}")
    if not only:
        shutil.rmtree(os.path.join(out, ".work"), ignore_errors=True)

    write_manifest()
    total = 0
    for dirpath, _, files in os.walk(out):
        for f in files:
            try:
                total += os.path.getsize(os.path.join(dirpath, f))
            except OSError:
                pass
    say(f"== [{int(time.time() - t0)}s] done: {total / (1 << 30):.1f}G in {out}", "@@ END ok")
    return 0


def stopped(*_):
    raise KeyboardInterrupt


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, stopped)  # stop the running converter too, as with Ctrl-C
    try:
        sys.exit(main(sys.argv[1:]))
    except KeyboardInterrupt:
        say("@@ END fail")
        sys.exit(130)
