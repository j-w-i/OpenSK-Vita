#!/usr/bin/env python3
"""Converts your own copy of Skyrim (2011, "Legendary Edition" data) into everything OpenSK-Vita loads: the whole world,
interiors, people, animations, sound, menus and the optional extras the game mounts when present.

  convert_all.py [--data "<Skyrim>/Data"] [--out DIR] [options]      (macOS, Windows, Linux; Python 3.9 or newer)

  --data DIR         Skyrim's Data folder (default: Steam's usual folder). Opened READ ONLY.
  --out DIR          where the converted files go (default ~/OpenSK-Vita-install). Never the Data folder.
  --bin DIR          the converters (default: bin/ of a release, else build/host/tools/oskc of a checkout)
  --lang LANGUAGE    text and voice language: English, German, French, Italian, Spanish, Polish, Czech, Russian, Chinese (Japanese: untested)
                     (detected from Data/Strings; English when it is there too)
  --no-extra-voices  leave out voices_quests.osk and voices_generic.osk (about 2.3 GB: every voice line but those of the first main quests,
                     Riverwood and Whiterun's quests; people elsewhere are then silent)
  --threads N        converter threads (default: all cores)
  --redo A,B         run these stages again even if they finished before (--redo all = everything)
  --only A,B         run only these stages (they must have what they need from earlier stages)
  --skip A,B         leave these stages out. Only film and pvs are optional: without film there is no logo film before the
                     title, --skip pvs saves about 1-2 hours, at some speed in the walled cities
  --list             print the stages and exit

Every stage writes its files under a temporary name, renames them when complete and leaves a mark in DIR/.stages/,
so an interrupted run continues where it stopped. Each stage's output goes to DIR/logs/STAGE.log.
Lines starting with "@@ " are for the installer (scripts/opensk_install.py): @@ BEGIN n, @@ STAGE i n name text,
@@ SKIP name, @@ DONE name seconds, @@ FAIL name log, @@ END ok.

Needs: ffmpeg for music, voices and the logo film (macOS: brew install ffmpeg; Windows: winget install Gyan.FFmpeg), about 17 GB of
free space during the run (about 7 GB at the end). Time on an Apple silicon Mac: about 10-15 minutes for everything the
game needs, then about 1-2 hours for the optional last stage (pvs; stop it any time, the rest stays complete). Nothing
it writes may be shared: it is derived from your copy of the game.
"""
import glob
import os
import re
import shutil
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
# film is optional too: the game starts without intro.mp4, and a Skyrim without its Video folder has none to give.
STAGES = ("records scripts questai env world anims horses werewolf killmoves tails actors player doors meshes world2 waters lodblk collision navmesh chargen wardrobe audio "
          "voices effects ui worldmap lodsnow occmesh actorlod textail relayout atsolid film pvs physics").split()
OPTIONAL_STAGES = ["film", "pvs"]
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
#   meshes v3 / collision v3 (destruction stage models), doors v4 (PCLP/PCLS, DMDL, trap parts), audio v4 / voices v3 (xWMA rate fix),
#   audio v5 (soundscape.osk: every world's cells, not only Whiterun's surroundings).
#   questai v4 (RGNP/DNAV: a locked inner door, a jail cell's gate, parts the navmesh regions).
#   questai v5: only owned "requires key" doors part them (v4's pickable dungeon gates cut MS04 off from Avanchnzel).
#   world v3 / world2 v3 / meshes v4 / collision v4 (furniture drawn from a model named *marker.nif: the forges, the
#   Skyforge, smelters, tanning racks, wall shackles; scripts/build_furniture_fix.sh patches a data folder without them).
#   env v3: the rain's textures too.
#   env v2 (skyfx.osk: the weathers' sky models, auroras and Sovngarde's sky, and the rain / snow textures).
#   questai v6 (TRIG: volumes the crosshair goes through; MS13ArvelShout02Trigger was offered in Bleak Falls Barrow).
#   collision v5 / doors v5 / physics v5 (convex shapes: a hull of n points has at most 2n - 4 triangles; an altar had 12,444).
#   voices v4 (the whole game: every line somebody can say, not only the people around Riverwood and Whiterun;
#   voices_quests.osk is new).
#   occmesh v3 (made from the meshes and cells above: its converter is the same, its file is not).
#   meshes v5 / effects v5 (a forge at rest: glowing coals and a steady trickle of sparks).
#   effects v6 (magicfx.osk: the table and the missing models of what scripts and quests place).
#   questai v7 (DNAV: doors for minimal use; markers led to Ustengrav's hidden back door).
#   doors v6 (up to 16 moving parts: Blackreach's entrances under Raldbthar and Mzinchaleft had 13 and never opened).
#   tails: a new stage (tails.osk, 1.2 MB: the beast races' tail clips).
#   horses: a new stage (horses.osk: the horse's gaits and jumps, the rider's clips, getting on and off, fighting from the
#   saddle).  tails v2 (the riders' tails).
#   player v5 (bows.osk: bows that bend; player_moves.osk: the first-person clips of staffs, of a bow while sneaking and of
#   striking with it, and of a spell for both hands).
#   records v11 / actors v8 (the staffs people hold, ATTA, and their models in actors_static.osk).
#   anims v5 (anims_turn.osk: the dragon priests' casting clips).
#   anims v6 (anims_turn.osk: the animals' swimming clips).
#   anims v7 (anims_turn.osk: steps to every side and back, getting up from the ground).
#   anims v8 (every attack's own clip, those made with the other side turned about: osk/anim_attacks.h).
#   navmesh v2 (33 meshes with a corner no triangle uses were left out, the whole of Ustengrav's first level among them).
#   navmesh v3 (furniture idle people leave alone, FNAM and XIS2).
#   questai v8 (DNAV: hatches in a ceiling nobody gets up to; the marker into Riften's jail led through the lake).
#   questai v9 (TRKW: the keyword a trigger volume asks for: the player's alone, a Companion's).
#   questai v10 (ACTV without the editor's markers: the crosshair found an invisible "Trap Linker").
#   questai v11 (NCUT: the boxes that cut people's ways, the rubble in Windhelm's streets under siege).
#   questai v12 (PKAI: the places of those who wait sitting before they greet; a guard came along through every door instead).
#   questai v13 (PKAI: whether he greets the player or talks to himself meanwhile; followers do not greet).
#   doors v8 (PHVC: skins that a model's clips bend, with what one bumps into on its own way: the Eldergleam's roots never made way).
#   doors v11 (what a clip moves that only stands in the way: Vaermina's statue faded and still shut the door behind it).
#   meshes v7 (what a behaviour graph drives stands in the clip its graph starts with: word walls, standing stones).
#   records v12 (WEAP: how loud a weapon is, VNAM: who sneaks and strikes with a loud one is heard).
#   records v13 (INSO: how far a line carries and how much of it the room echoes, for the 1,500 lines with an output model
#   of their own).
#   records v14 / actors v9 (what is worn in textures of its own, ARMA MO2S and MO3S: horses' coats, the guards of each hold,
#   mages' robes, clothes in other colours; actors_variants.txt lists them).
#   effects v7, ui v4 (particles: the forces, trails and flipbooks as the game reckons them, and what a model's clips do to them).
#   meshes v8 (billboards turn the way the game's do: the node's Z to the camera, not the side the shapes are thinnest on).
#   effects v8 (magicfx.osk: what a spell holds in the hand, state by state; particles.osk: what else a clip drives).
#   player v7 (first person with a shield or a torch in the left hand), doors v8 (LKCL: the lockpicking menu's own movements), ui v5
#   (the Skeleton Key in the lock), ui v6 (tutorialmenu: the boxes that explain a thing the first time).
#   effects v10 (magicfx.osk, particles.osk: the art of VisualEffects, Alduin's skeleton, what scripts make a body's model do).
#   effects v11 (magicfx_tex.osk: the flames of effect shaders with their palettes looked up, osk/efsh_bake.h).
#   werewolf: a new stage (werewolf.osk, 3 MB: the clips of the player as a werewolf, and of the change).
#   killmoves: a new stage (killmoves.osk, 5 MB: the finishing moves, both fighters' clips and the cameras).
#   killmoves v3 (the cameras that go with an arrow and circle whom it struck).
#   killmoves v4 (the finishing moves as they are seen through his own eyes).
#   killmoves v6 (the pairs that scripts ask for: the cut wrist of the blood ritual, the wolf spirit let out).
#   physics v6 (everything somebody can carry has its rigid body, not only what the world places: dropped steel swords hung in
#   the air).
#   records v16 (EFCD: the conditions of every magic effect: Soul Trap, chances to paralyse, traps by the player's level).
#   records v17 (IMAD: ramps and middle of the radial blur).
#   records v18 (XLIB: placed things that stand in for one from a levelled list).
#   records v19 (FSUB: the keywords of furniture; the smiths' lessons ask at which bench a thing was made. PRKE: a choice's fragment.
#   XLRT: what kind of place a marker says it is itself; two of three roadside encounters found no centre and never began).
#   player v8 (the first person takes out daggers, axes, maces, greatswords and conjured weapons each its way), v9 and effects v13 (combatsnd v4:
#   what spells and explosions do to every material, seen and heard; those models).
#   player v10 and effects v14 (combatsnd v5 and the textures of marks: relief, shine and glow of frost, burns, blood and runes).
#   records v19 and effects v15 (the models of all explosions, with what they throw about, and how long they last).
#   records v20 (both of the above in one).
#   records v21 (AGRO: how near one may come to a creature or a guarded camp before it threatens, and before it attacks) and anims v9
#   (anims_turn.osk: the clips they threaten with).
#   records v22 (SCEN: what a scene does when one of its actors dies, fights or is talked to).
#   records v23 and ui v7 (MGEF: the art of an effect in the menu; ITDS: what artifacts say of themselves; ARMA: first person).
#   records v24 and actors v10 (whom spells summon and lists give later on: storm atronachs, the flaming familiar, spriggan matrons),
#   anims v10 (the clips creatures cast with, osk/anim_casts.h) and ui v8 (map.osk: how near one has to come to a place to find it).
#   doors v13 (parts that Skyrim hides come and go: the claw in a puzzle door, masks on their busts, the lexicons, fired bolts ..;
#   the lens of the Tower of Mzark, the armillary of Mzulft and the wall of Saarthal move by their own graphs; what hangs on a
#   moving part goes with it, as the handles of levers and the strings of bow traps).
#   wardrobe: a new stage (wardrobe.osk, wardrobe_tex.osk, 63 MB: the clothes and armour none of the game's people has on, and
#   sleeves and gauntlets as they are seen in first person: worn by the player they were not there, or bare arms).
#   records v25 (BODY: also those who are always dressed alike: Lydia given armour, a named one lying robbed) and actors v11 (the wispmother's body is no shield: she was not to be seen).
#   records v26 and actors v12 (what scripts put on creatures: mist, smoke, a burnt-out flame atronach) and effects v16 (the art of
#   VisualEffects that hangs on several bones, part by part: the steam of Dwarven machines, ice wraiths, spriggans, eyes that glow).
#   anims v11 (how atronachs step out of their portal) and effects v17 (what the art of spells calls out as it plays: its sounds, and
#   when the portal lets the conjured one out).
#   actors v13 (the frost atronach's ice: both layers of its material in one texture, tools/oskc/subspec.h).
#   effects v21 (snow.osk: ice, moss, sulfur and the lichen of Falmer caves on what lies there; snow_tex.osk: that lichen, and ice walls,
#   glaciers and windows with both layers of their material).
#   anims v13 (anims_turn.osk: how bears, sabre cats and dogs lie, cows graze and Falmer squat; the storm atronach steps out of its portal).
#   records v27 (PRKE: the spells of perks: Paralyzing Strike, Bullseye, the bleeding of axes, Falmer poison .. were read as text and did nothing).
#   records v28 (whether a placed door, chest or lever comes back with its place; the pictures of books; who keeps his post).
#   doors v14 (the domes of the Oculory, rings and hub of the Tower of Mzark, the fire pillars of Irkngthand and hinge triggers: each
#   stood still, and the Oculory's armillary had two lights too many) and effects v22 (particles.osk: those pillars' flames go round
#   with the ring they come out of).
STAGE_FORMAT = {"env": 4, "records": 28, "scripts": 3, "doors": 14, "questai": 14, "actors": 13, "player": 11, "chargen": 2, "meshes": 8, "world": 3,
                "world2": 4, "lodblk": 4, "anims": 13, "collision": 5, "effects": 22, "ui": 9, "audio": 5, "voices": 4,
                "occmesh": 3, "physics": 6, "navmesh": 3, "tails": 2, "waters": 2, "killmoves": 6}


def merge_paks(out, paks):
    """One OSKP pak (shared/include/osk/pak.h) with the entries of `paks`; on a key in more than one the later wins.
    Payloads are copied as they are, 64-byte aligned, the TOC sorted by key (as scripts/pak_merge.py)."""
    import struct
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


def stage_format_done(mark):
    """The format the stage's mark records (1 when it predates formats)."""
    try:
        with open(mark, encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("format "):
                    return int(line.split()[1])
    except (OSError, ValueError):
        pass
    return 1


def outdated_stages(out):
    """The stages the game needs whose files in OUT are from an older format, or that left no mark there."""
    marks = {s: os.path.join(out, ".stages", s + ".done") for s in STAGES if s not in OPTIONAL_STAGES}
    return [s for s, m in marks.items() if not os.path.isfile(m) or stage_format_done(m) < STAGE_FORMAT.get(s, 1)]


STAGE_DESC = {
    "records": "Game records: items, people, factions, dialogue",
    "scripts": "Papyrus scripts",
    "questai": "Quest AI: packages, scenes, triggers",
    "env": "Weather, sky, stars and room lighting",
    "world": "The world, every worldspace and interior (first pass)",
    "anims": "Animations, skeletons, ragdolls",
    "horses": "Riding: horses and riders",
    "werewolf": "The player as a werewolf",
    "killmoves": "Finishing moves",
    "tails": "The tails of Khajiit and Argonians",
    "actors": "People, creatures and what they carry",
    "player": "The player: first person, arrows, combat sounds",
    "meshes": "Models and textures of the world (longest stage)",
    "world2": "The world again, with the real model bounds",
    "waters": "Rivers, lakes and ponds to swim in",
    "lodblk": "Distant land and objects",
    "collision": "Collision",
    "physics": "Rigid bodies of the loose things (physics)",
    "navmesh": "Navigation meshes",
    "chargen": "Character creation",
    "wardrobe": "Clothes and armour to put on",
    "audio": "Sounds, music, the first quests' voices (needs ffmpeg)",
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
    "film": "The logo film before the title (needs ffmpeg)",
}
UI_MOVIES = ("bartermenu book bookmenu containermenu craftingmenu dialoguemenu favoritesmenu giftmenu hudmenu "
             "inventorymenu levelupmenu loadingmenu lockpickingmenu magicmenu map messagebox quest_journal "
             "sleepwaitmenu startmenu statsmenu titles trainingmenu tutorialmenu tweenmenu").split()
WORLD_OUTS = "mesh_variants.txt world_tamriel.osk worlds.osk interiors.osk landhide.osk lights.osk".split()
CONVERTERS = """osk-records osk-script osk-questai osk-env osk-sky osk-tex osk-world osk-anim osk-ragdoll osk-skin osk-mesh
osk-combatsnd osk-collision osk-physics osk-navmesh osk-navroute osk-chargen osk-audio osk-soundscape osk-doors osk-emittance
osk-snow osk-effpal osk-particles osk-castart osk-bodyfx osk-hud osk-oswz osk-skillsky osk-map osk-uirec osk-worldmap osk-lodsnow osk-occmesh
osk-pvs osk-actorlod osk-textail osk-pakorder osk-bsa""".split()
# The paks the game mounts after textures.osk that hold meshes or textures, in its mount order (engine/app/app.c, then
# engine/actor/actor.c and the player's paks); the last one that has a key wins, so the game draws, say, the elven sword
# from actors_static.osk with actors_static_tex.osk, not the copies in meshes.osk and textures.osk. Keep in step with the
# engine: a mesh scanned from another copy than the game's is ignored at runtime ("atsolid.osk does not match").
ATSOLID_LATE = """menu_meshes menu_textures menu_lock menu_lock_tex menu_books menu_books_tex menu_notes menu_notes_tex
  stars_tex particles_tex magicfx magicfx_tex actors actors_npc actors_npc_tex actors_static actors_static_tex wardrobe wardrobe_tex arrows player_skin""".split()


def stage_outs(s, extra_voices=True):
    """the files stage s must leave behind"""
    if s in ("world", "world2"):
        return list(WORLD_OUTS)
    if s == "voices":
        return ["voices_quests.osk", "voices_generic.osk"] if extra_voices else []
    if s == "film":  # intro.mp4, when there is a film to make it of
        return []
    if s == "ui":
        o = ("hud.osk menus.osk racemenu.osk skillsky.osk map.osk ui_records.osk menu_meshes.osk menu_textures.osk "
             "menu_lock.osk menu_lock_tex.osk menu_books.osk menu_books_tex.osk menu_notes.osk menu_notes_tex.osk "
             "menu_particles.osk").split()
        for m in UI_MOVIES:
            o += [m + ".oswf", m + ".oswz"]
        return o
    return {
        "records": "records.osk actor_records.osk bookpics.osk actors_meshes_needed.txt actors_static_needed.txt actors_variants.txt wardrobe_needed.txt",
        "scripts": "scripts.osk",
        "questai": "quest_ai.osk",
        "env": "env.osk roomenv.osk sky.osk stars.osk stars_tex.osk skyfx.osk env_textures_needed.txt",
        "anims": "anims.osk anims_turn.osk ragdoll.osk fpcam.osk",
        "horses": "horses.osk",
        "werewolf": "werewolf.osk",
        "killmoves": "killmoves.osk",
        "tails": "tails.osk",
        "actors": "actors.osk actors_npc.osk actors_npc_tex.osk actors_static.osk actors_static_tex.osk",
        "player": "player_anims.osk player_skin.osk player_moves.osk arrows.osk bows.osk combatsnd.osk",
        "meshes": "meshes.osk textures.osk",
        "waters": "cellwater.osk",
        "lodblk": "meshes_lodblk.osk",
        "collision": "collision.osk",
        "physics": "physics.osk",
        "navmesh": "navmesh.osk navroute.osk",
        "chargen": "chargen.osk chargen_tex.osk",
        "wardrobe": "wardrobe.osk wardrobe_tex.osk",
        "audio": "sounds.osk music.osk voices.osk soundscape.osk",
        "doors": "doors.osk doors_textures_needed.txt",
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


def has_voices(data):
    """Skyrim's voices: "Skyrim - Voices.bsa", or an archive named for its language ("Skyrim - Voices_de0.bsa")."""
    return any(re.fullmatch(r"skyrim - voices([ _-].*)?\.bsa", n.lower()) for n in os.listdir(data))


def default_data():
    if os.environ.get("SKYRIM_DATA"):
        return os.environ["SKYRIM_DATA"]
    cands = skyrim_data_candidates()
    for c in cands:
        if os.path.isfile(os.path.join(c, "Skyrim.esm")):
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


def blocked_text(names):
    """what to do about converters that are gone or that the system does not let start"""
    many = len(names) > 1
    what = f"{', '.join(names)} {'are' if many else 'is'} missing from the bin folder or blocked"
    if not WINDOWS:
        return f"{what}. Unpack the download again."
    return (f"{what}.\n"
            f"Most likely Windows Security (or another antivirus) took {'them' if many else 'it'}: it is wary of programs that are not signed.\n"
            "  1. Open Windows Security > Virus & threat protection > Protection history.\n"
            f"  2. Find {names[0]} there, then Actions > Restore (or Allow on device).\n"
            f"  3. If it is not listed, unpack {'those files' if many else 'that file'} from the download again.\n"
            "  4. Convert again: it goes on where it stopped.\n"
            "Only allow files from github.com/j-w-i/OpenSK-Vita/releases; SHA256SUMS in the download lists what each one must be.")


class Converter:
    def __init__(self, a):
        self.data, self.out, self.bin, self.lists = a["data"], a["out"], a["bin"], a["lists"]
        self.view, self.ffmpeg, self.lang = a["view"], a["ffmpeg"], a["lang"]
        self.extra_voices = a["extra_voices"]
        self.th = ["--threads", a["threads"]] if a["threads"] else []
        self.w = self.out + "/.work"
        self.log = None
        self.blocked = set()  # programs the system did not start

    # helpers -----------------------------------------------------------------------------------------------------
    def echo(self, text):
        self.log.write(text + "\n")
        self.log.flush()

    def t(self, name):
        """a converter's path"""
        return self.bin + "/" + name + EXE

    def o(self, name):
        return self.out + "/" + name

    def call(self, args, stdout=None):
        """run a program, its output in the stage log (or stdout to a file); returns its exit code"""
        args = [tool_path(str(a)) for a in args]  # glob/os.path add backslashes on Windows
        self.echo("+ " + " ".join(args))
        try:
            return subprocess.call(args, stdout=stdout or self.log, stderr=self.log)
        except OSError as e:
            self.cannot_run(args[0], e)
            return 127

    def cannot_run(self, path, e):
        self.echo(f"convert_all: cannot run {path}: {e}")
        # gone, access denied, "the file contains a virus or potentially unwanted software"
        if isinstance(e, (FileNotFoundError, PermissionError)) or getattr(e, "winerror", 0) in (5, 225, 226):
            self.blocked.add(os.path.basename(path))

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
            self.cannot_run(args[0], e)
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
        # the pictures in the books and notes (treasure maps, painted letters)
        self.run(self.t("osk-hud"), "bookpics", self.data, self.o("bookpics.osk.tmp"))
        self.publish("bookpics.osk")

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
        X = os.path.join(O, "skyfx")
        os.makedirs(X, exist_ok=True)
        self.run(self.t("osk-sky"), "--statics", "--data", D, "--outdir", X, "--out", os.path.join(X, "skyfx_table.osk"))
        self.run(self.t("osk-mesh"), "--data", D, "--outdir", X, "--list", os.path.join(X, "skyfx_meshes.txt"),
                 "--out", os.path.join(X, "skyfx_meshes.osk"), "--report", os.path.join(X, "skyfx_mesh_report"),
                 "--textures", "--tex-out", os.path.join(X, "skyfx_tex.osk"), "--tex-list",
                 os.path.join(X, "skyfx_textures.txt"))
        merge_paks(self.o("skyfx.osk.tmp"), [os.path.join(X, n) for n in ("skyfx_table.osk", "skyfx_meshes.osk",
                                                                             "skyfx_tex.osk")])
        self.publish("skyfx.osk")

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
        self.run(W, "--lang", L, "--data", D, "--lights", self.o("lights.osk.tmp"))
        self.publish("lights.osk")

    def stage_world(self):
        self.world_passes()

    def stage_world2(self):
        if not os.path.isfile(self.o("meshes.osk")):
            self.echo("meshes.osk missing: run the meshes stage first")
            raise StageFail(1)
        self.world_passes()

    def stage_waters(self): # (a stage of its own: an install from before the placed waters makes only this file)
        self.run(self.t("osk-world"), "--cell-water", self.o("cellwater.osk.tmp"), "--paks",
                 ",".join(self.o(p) for p in ("worlds.osk", "world_tamriel.osk", "interiors.osk")),
                 "--variants", self.o("mesh_variants.txt"), "--mesh-pak", self.o("meshes.osk"))
        self.publish("cellwater.osk")

    def stage_anims(self):
        A = self.data + "/Skyrim - Animations.bsa"
        # the built-in list: every humanoid, beast-race and creature set (the beast skeletons extend the human one from
        # the meshes archive)
        self.run(self.t("osk-anim"), "convert", A, self.o("anims.osk.tmp"), self.o("anims_report.md"), "--meshes",
                 self.data + "/Skyrim - Meshes.bsa")
        self.publish("anims.osk")
        self.run(self.t("osk-anim"), "convert", A, self.o("anims_turn.osk.tmp"), self.o("logs/anims_turn_report.md"),
                 self.lists + "/anims_turn.txt", "--meshes", self.data + "/Skyrim - Meshes.bsa") # (its skeletons are the same ones)
        self.publish("anims_turn.osk")
        self.run(self.t("osk-ragdoll"), "--data", self.data, "--out", self.o("ragdoll.osk.tmp"))
        self.publish("ragdoll.osk")
        self.run(self.t("osk-anim"), "fpcam", A, self.o("fpcam.osk.tmp"))
        self.publish("fpcam.osk")

    def stage_horses(self): # (a stage of its own: an install that lacks only this file makes only this file)
        A, S = self.data + "/Skyrim - Animations.bsa", self.scratch("horses")
        self.run(self.t("osk-anim"), "convert", A, S + "/ride.osk", self.o("logs/horses_report.md"), self.lists + "/horses.txt")
        self.run(self.t("osk-anim"), "convert", self.data + "/Update.bsa", S + "/fight.osk", self.o("logs/horses_fight_report.md"),
                 self.lists + "/horses_fight.txt", "--base", A)
        merge_paks(self.o("horses.osk.tmp"), [S + "/ride.osk", S + "/fight.osk"])
        self.publish("horses.osk")
        self.rmtree(S)

    def stage_werewolf(self): # (a stage of its own: an install that lacks only this file makes only this file)
        S = self.scratch("werewolf")
        self.run(self.t("osk-anim"), "convert", self.data + "/Skyrim - Animations.bsa", S + "/clips.osk",
                 self.o("logs/werewolf_report.md"), self.lists + "/werewolf.txt")
        # the fur that comes through while he changes, with its material's animation
        self.run(self.t("osk-skin"), "--outdir", S, "--data", self.data, "--anims", self.o("anims.osk"), "--matanim", "--out", S + "/fur.osk",
                 "meshes/effects/fxwerewolftransitionskin.nif")
        merge_paks(self.o("werewolf.osk.tmp"), [S + "/clips.osk", S + "/fur.osk"])
        self.publish("werewolf.osk")
        self.rmtree(S)

    def stage_killmoves(self): # (a stage of its own: an install that lacks only this file makes only this file)
        S = self.scratch("killmoves")
        self.run(self.t("osk-anim"), "convert", self.data + "/Skyrim - Animations.bsa", S + "/clips.osk",
                 self.o("logs/killmoves_report.md"), self.lists + "/killmoves.txt", "--meshes", self.data + "/Skyrim - Meshes.bsa")
        cams = [a + b for a in ("playeractioncam01", "playeractioncam02", "playerfacecam01") for b in "rl"]
        cams += [s + c for s in "rl" for c in ("sidecam01", "sidecam02", "sidebackcam01", "sidebackcam02")]
        cams += ["killcam_frontsidecloseup", "killcam_frontsidefara", "killcam_leftsidecloseupa", "killcam_leftsidefara",
                 "killcam_rightsidefara", "killcam_1hmkillmoveshortb"]
        cams += ["dragonkillcam" + a + "01" + b for a in "abcd" for b in "rl"] + ["killcam_dragonrodeostab"]
        cams += ["playerdeathcam01", "playerdeathcam02", "playerdeathcam03"] # (the player's own death)
        cams += ["projectilecam01", "bulletflybycam01", "base", "baseleft"] # (an arrow's flight, and whom it struck)
        self.run(self.t("osk-anim"), "killcam", self.data + "/Skyrim - Meshes.bsa", S + "/cams.osk", *cams)
        merge_paks(self.o("killmoves.osk.tmp"), [S + "/clips.osk", S + "/cams.osk"])
        self.publish("killmoves.osk")
        self.rmtree(S)

    def stage_tails(self): # (a stage of its own: an install that lacks only this file makes only this file)
        self.run(self.t("osk-anim"), "tails", self.data + "/Skyrim - Animations.bsa", self.o("tails.osk.tmp"), self.o("anims.osk"),
                 self.o("anims_turn.osk"), self.o("horses.osk"))
        self.publish("tails.osk")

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
                        "--variants", self.o("actors_variants.txt"),
                        "--anims", self.o("anims.osk"), "--out", self.o("actors_npc.osk.tmp"), "--report",
                        self.o("actors_npc_report"), "--lip"] + self.th)  # issue 4: FaceGen jaws for lip sync
        if rc != 0:
            self.echo(f"(osk-skin exit {rc}: static NIFs skipped)")
        self.publish("actors_npc.osk")
        shutil.copyfile(S + "/actors_textures_referenced.txt", self.o("actors_npc_textures_referenced.txt"))
        # and those no model names: the races' own skins ('ASKN': the Afflicted's sores, Astrid's burns)
        if os.path.isfile(self.o("actors_skin_textures.txt")):
            with open(self.o("actors_npc_textures_referenced.txt")) as f:
                have = f.read().splitlines()
            with open(self.o("actors_skin_textures.txt")) as f:
                more = [x for x in f.read().splitlines() if x and x not in set(have)]
            with open(self.o("actors_npc_textures_referenced.txt"), "a") as f:
                f.write("".join(x + "\n" for x in more))
        # their textures, people's capped at 512 (they rarely cover more than ~300 px of the 960x544 screen)
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list", self.o("actors_npc_textures_referenced.txt"),
                 "--cap", "hero=512", "--out", self.o("actors_npc_tex.osk.tmp"), "--report",
                 self.o("actors_npc_tex_report"), *self.th)
        self.publish("actors_npc_tex.osk")
        # weapons and shields people carry
        S = self.scratch("actors_static")
        self.run(self.t("osk-mesh"), "--outdir", S, "--data", D, "--list", self.o("actors_static_needed.txt"),
                 "--variants", self.o("actors_variants.txt"),
                 "--out", self.o("actors_static.osk.tmp"), "--textures", "--tex-out", self.o("actors_static_tex.osk.tmp"),
                 *self.th)
        self.publish("actors_static.osk")
        self.publish("actors_static_tex.osk")
        for d in ("actors", "actors_npc", "actors_static"):
            self.rmtree(self.w + "/" + d)

    def stage_player(self):
        D, A = self.data, self.data + "/Skyrim - Animations.bsa"
        S = self.scratch("player")
        self.run(self.t("osk-anim"), "convert", A, self.o("player_anims.osk.tmp"), self.o("player_anims_report.md"),
                 self.lists + "/player_anims_1st.txt")
        self.run(self.t("osk-anim"), "convert", A, self.o("player_moves.osk.tmp"), S + "/moves_report.md",
                 self.lists + "/player_moves_1st.txt")
        self.run(self.t("osk-skin"), "--outdir", S, "--data", D, "--list", self.lists + "/player_meshes.txt", "--out",
                 self.o("player_skin.osk.tmp"), "--report", self.o("player_skin_report"))
        shutil.copyfile(S + "/actors_textures_referenced.txt", self.o("player_textures_referenced.txt"))
        self.run(self.t("osk-mesh"), "--outdir", S, "--data", D, "--list", self.lists + "/player_arrows.txt", "--out",
                 S + "/arrows.osk")
        # quivers whose arrows run out (the same models as in meshes.osk, their arrows apart)
        self.run(self.t("osk-mesh"), "--outdir", S + "/quivers", "--data", D, "--list", self.lists + "/player_quivers.txt",
                 "--quivers", "--out", S + "/quivers.osk")
        merge_paks(self.o("arrows.osk.tmp"), [S + "/arrows.osk", S + "/quivers.osk"])
        # bows that bend: their skeletons and clips, and the bows skinned (textures: those of the rigid ones)
        self.run(self.t("osk-anim"), "convert", A, S + "/bow_anims.osk", S + "/bows_report.md", self.lists + "/player_bows_anims.txt")
        self.run(self.t("osk-skin"), "--outdir", S + "/bows", "--data", D, "--list", self.lists + "/player_bows.txt", "--bows", "--out",
                 S + "/bow_skins.osk")
        merge_paks(self.o("bows.osk.tmp"), [S + "/bow_anims.osk", S + "/bow_skins.osk"])
        try:
            with open(S + "/textures_referenced.txt", "rb") as src, \
                    open(self.o("player_textures_referenced.txt"), "ab") as dst:
                shutil.copyfileobj(src, dst)
        except OSError:
            pass
        self.run(self.t("osk-combatsnd"), "--data", D, "--out", self.o("combatsnd.osk"))
        for n in ("player_anims.osk", "player_moves.osk", "player_skin.osk", "arrows.osk", "bows.osk"):
            self.publish(n)
        self.rmtree(S)

    def stage_meshes(self):
        T = []
        for name in ("textures_needed.txt", "worlds_textures_needed.txt", "interiors_textures_needed.txt",
                     "env_textures_needed.txt", "actors_textures_referenced.txt", "player_textures_referenced.txt",
                     "doors_textures_needed.txt"):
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
        S = self.scratch("physics")
        self.run(self.t("osk-uirec"), "--lang", self.lang, "--data", self.data, "--out", S + "/ui.osk", "--models", S + "/items.txt")
        self.run(self.t("osk-physics"), "--data", self.data, *self.mesh_lists(), "--list", S + "/items.txt", "--out",
                 self.o("physics.osk.tmp"), *self.th)
        self.rmtree(S)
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

    def stage_wardrobe(self): # (a stage of its own, after the paks it completes)
        S, D = self.scratch("wardrobe"), self.data

        def without(name, wanted, *paks): # those of the list `wanted` that no pak has
            with open(S + "/raw", "wb") as f:
                self.run(sys.executable, "-I", "-X", "utf8", ROOT + "/scripts/pak_missing.py", wanted, *[self.o(p) for p in paks], stdout=f)
            self.write_lines(S + "/" + name, self.read_lines(S + "/raw"))  # LF ends (Windows prints CRLF)
            return S + "/" + name
        self.echo("+ osk-skin wardrobe_needed.txt")
        rc = self.call([self.t("osk-skin"), "--outdir", S, "--data", D, "--list",
                        without("list.txt", self.o("wardrobe_needed.txt"), "actors.osk", "actors_npc.osk", "player_skin.osk", "chargen.osk"),
                        "--variants", self.o("actors_variants.txt"), "--anims", self.o("anims.osk"), "--out",
                        self.o("wardrobe.osk.tmp"), "--report", S + "/report"] + self.th)
        if rc != 0:
            self.echo(f"(osk-skin exit {rc}: models without a skin skipped)")
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list",
                 without("tex.txt", S + "/actors_textures_referenced.txt", "textures.osk", "actors_npc_tex.osk", "actors_static_tex.osk",
                         "chargen_tex.osk"), "--cap", "hero=512", "--out", self.o("wardrobe_tex.osk.tmp"), *self.th)
        self.publish("wardrobe.osk")
        self.publish("wardrobe_tex.osk")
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
            for f in ("voices_quests.osk", "voices_generic.osk"):
                try:
                    os.remove(self.o(f))
                except OSError:
                    pass
            self.echo("left out (--no-extra-voices)")
            return
        # every other line somebody in the game can speak, minus voices.osk (no budget: all of them): the quests'
        # and everything else, each below the 2 GB a file may have on its way to the card; writes .tmp files and renames them
        self.run(self.t("osk-audio"), "--data", self.data, "--out", self.out, "--slice-voices", "--records",
                 self.o("records.osk"), "--actor-records", self.o("actor_records.osk"), "--exclude-pak",
                 self.o("voices.osk"), "--quest-pak", "voices_quests.osk", "--lang", self.lang, "--ffmpeg", self.ffmpeg)

    def stage_film(self):
        # Skyrim's logo film as the Vita's own player takes it: engine/app/vita/boot_film.c
        tmp, out = self.o("intro.mp4.tmp"), self.o("intro.mp4")
        bik = self.data
        for name in ("video", "bgs_logo.bik"):  # on Linux the case of the names matters
            bik = next((bik + "/" + n for n in (sorted(os.listdir(bik)) if os.path.isdir(bik) else []) if n.lower() == name), "")
            if not bik:
                self.echo("no Video/BGS_Logo.bik in the Data folder: the game starts without the film")
                return
        rc = self.call([self.ffmpeg, "-v", "error", "-nostdin", "-y", "-i", bik, "-map", "0:v:0", "-map", "0:a:0?",
                        "-vf", "scale=960:544:force_original_aspect_ratio=decrease,pad=960:544:(ow-iw)/2:(oh-ih)/2",
                        "-c:v", "libx264", "-profile:v", "baseline", "-level", "3.1", "-refs", "1", "-pix_fmt", "yuv420p", "-crf", "18",
                        "-c:a", "aac", "-b:a", "128k", "-ar", "48000", "-ac", "2", "-movflags", "+faststart", "-f", "mp4", tmp])
        if rc == 0 and os.path.isfile(tmp) and os.path.getsize(tmp) > 0:
            replace(tmp, out)
            return
        if os.path.isfile(tmp):
            os.remove(tmp)
        say("convert_all: ffmpeg could not make the logo film (logs/film.log says why); the game starts without it")

    def stage_doors(self):
        self.run(self.t("osk-doors"), "--data", self.data, "--variants", self.o("mesh_variants.txt"), "--out",
                 self.o("doors.osk.tmp"), "--textures-needed", self.o("doors_textures_needed.txt"))
        self.publish("doors.osk")

    def stage_effects(self):
        S, D = self.scratch("effects"), self.data
        self.run(self.t("osk-emittance"), "--data", D, "--out", self.o("emittance.osk.tmp"))
        self.publish("emittance.osk")
        self.run(self.t("osk-snow"), "--data", D, "--out", self.o("snow.osk.tmp"), "--marks-textures", S + "/marks_tex.txt",
                 *[x for f in ("meshes.osk", "world_tamriel.osk", "worlds.osk", "interiors.osk") if os.path.exists(self.o(f)) for x in ("--geometry", self.o(f))])
        self.publish("snow.osk")
        self.run(self.t("osk-effpal"), "--data", D, "--out", self.o("effpal.osk.tmp"), "--layers", S + "/layers.txt")
        self.publish("effpal.osk")
        # (and the blood on the screen: engine/app/app_flash.inc.h; the lichen of Falmer caves: osk/snow.h OSK_SNOW_GLOW_TEX; ice
        # walls, glaciers and windows with both their layers: tools/oskc/subspec.h)
        with open(S + "/layers.txt", encoding="utf-8") as f:
            layered = f.read().split("\n")[:-1]
        self.write_lines(S + "/snow_tex.txt", ["textures/effects/projectednoise.dds", "textures/blood/screenbloodalpha01opt.dds",
                                               "textures/blood/screenbloodcolor01opt.dds",
                                               "textures/clutter/falmerglow01.dds|glows|2.5 200"] + layered + self.read_lines(S + "/marks_tex.txt"))
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list", S + "/snow_tex.txt", "--out",
                 self.o("snow_tex.osk.tmp"))
        self.publish("snow_tex.osk")
        # the effect models the game starts itself (engine/app/app.c FXM_*): dragon fire breath, its impact and burning
        # ground, blood sprays; and every magic effect's art (--magic-art: hand, projectile, impact, explosion models,
        # engine/app/app_magic.c) (issue #4)
        fx = ["magic/magdragonfire01.nif", "magic/magdragonfrost01.nif", "effects/impacteffects/fxdragonfireimpact.nif", "effects/fxfire01new.nif",
              "effects/impacteffects/bloodsprayimpact01.nif", "effects/impacteffects/bloodsprayalduinimpact.nif",
              "effects/impacteffects/bloodspraylargeimpact01.nif", "effects/bloodspraydecap01.nif"]
        self.run(self.t("osk-particles"), "--data", D, "--out", self.o("particles.osk.tmp"), "--magic-art",
                 S + "/magic_models.txt", "--shader-textures", S + "/shader_tex.txt", "--shader-bakes", S + "/shader_bakes.osk", "--placed", S + "/placed_models.txt", S + "/placed.osk", *[a for m in fx for a in ("--mesh", m)])
        self.publish("particles.osk")
        if not os.path.isfile(self.o("particles_textures_needed.txt")):
            self.echo("osk-particles wrote no texture list")
            raise StageFail(1)
        self.run(self.t("osk-tex"), "--outdir", S, "--data", D, "--list", self.o("particles_textures_needed.txt"),
                 "--out", self.o("particles_tex.osk.tmp"), *self.th)
        self.publish("particles_tex.osk")
        # the mesh parts of those models (glow cones, fireball cores, hand glows) and the textures no other pak has
        # ... and of what scripts place (campfires, trophies, critters) as far as no cell has it
        M = S + "/magicfx"
        os.makedirs(M, exist_ok=True)
        with open(M + "/placed_new.raw", "wb") as f:
            self.run(sys.executable, "-I", "-X", "utf8", ROOT + "/scripts/pak_missing.py", S + "/placed_models.txt",
                     self.o("meshes.osk"), stdout=f)
        art = self.read_lines(S + "/magic_models.txt") + ["meshes/" + m for m in fx]
        self.write_lines(S + "/magicfx.txt", art + sorted(set(self.read_lines(M + "/placed_new.raw")) - set(art)))
        self.run(self.t("osk-mesh"), "--outdir", M, "--data", D, "--list", S + "/magicfx.txt", "--balls", "--out",
                 M + "/magicfx.osk", *self.th)
        # what a spell holds in the hand, with all its states (osk/castart.h)
        self.run(self.t("osk-castart"), "--data", D, "--list", S + "/magic_models.txt", "--out", M + "/castart.osk")
        # what scripts make a body's own model do, and the bones their visual effects hang on (osk/bodyfx.h). Alduin's
        # skeleton is on nobody's list of clothes: his death puts it on him
        self.write_lines(M + "/worn.txt", ["meshes/actors/dragon/character assets/alduinunderskin.nif"])
        W = self.scratch("effects_worn")
        self.run(self.t("osk-skin"), "--outdir", W, "--data", D, "--list", M + "/worn.txt", "--anims", self.o("anims.osk"), "--out", M + "/worn.osk", *self.th)
        self.write_lines(M + "/bodies.txt", self.read_lines(self.o("actors_meshes_needed.txt")) + self.read_lines(M + "/worn.txt"))
        self.run(self.t("osk-bodyfx"), "--data", D, "--bodies", M + "/bodies.txt", "--variants", self.o("actors_variants.txt"),
                 "--arts", S + "/magic_models.txt", "--out", M + "/bodyfx.osk")
        merge_paks(self.o("magicfx.osk.tmp"), [M + "/magicfx.osk", S + "/placed.osk", M + "/castart.osk", M + "/worn.osk", M + "/bodyfx.osk"])
        # ... and of what spells and enchantments lay over bodies and weapons (EFSH)
        self.write_lines(M + "/tex_all.txt", sorted(set(self.read_lines(M + "/textures_referenced.txt")) | set(self.read_lines(S + "/shader_tex.txt")) | set(self.read_lines(W + "/actors_textures_referenced.txt"))))
        self.rmtree(W)
        with open(M + "/tex_new.raw", "wb") as f:
            self.run(sys.executable, "-I", "-X", "utf8", ROOT + "/scripts/pak_missing.py", M + "/tex_all.txt",
                     self.o("textures.osk"), self.o("particles_tex.osk"), stdout=f)
        self.write_lines(M + "/tex_new.txt", self.read_lines(M + "/tex_new.raw"))  # LF ends (Windows prints CRLF)
        self.run(self.t("osk-tex"), "--outdir", M, "--data", D, "--list", M + "/tex_new.txt", "--out",
                 M + "/magicfx_tex.osk", *self.th)
        merge_paks(self.o("magicfx_tex.osk.tmp"), [M + "/magicfx_tex.osk", S + "/shader_bakes.osk"])  # ... and their flames (osk/efsh_bake.h)
        self.publish("magicfx.osk")
        self.publish("magicfx_tex.osk")
        self.rmtree(S)

    def stage_ui(self):
        S, D = self.scratch("ui"), self.data
        # the baked HUD, system menus and race menu, and the game's own menu movies (packed: the game reads NAME.oswz
        # first)
        self.run(self.t("osk-hud"), "bake", D, self.o("hud.osk.tmp"), "--lang", self.lang)
        self.publish("hud.osk")
        self.run(self.t("osk-hud"), "bake-menus", D, self.o("menus.osk.tmp"), "--lang", self.lang)
        self.publish("menus.osk")
        self.run(self.t("osk-hud"), "bake-racemenu", D, self.o("racemenu.osk.tmp"), "--lang", self.lang)
        self.publish("racemenu.osk")
        # the letters of a language with thousands of them (3 = this one has no need for it)
        rc = self.call([self.t("osk-hud"), "letters", tool_path(D), tool_path(self.o("letters.osk.tmp")), "--lang", self.lang], None)
        if rc == 0:
            self.publish("letters.osk")
        elif rc != 3:
            raise StageFail(rc)
        elif os.path.isfile(self.o("letters.osk")):
            os.remove(self.o("letters.osk"))
        # the movies are interface/NAME.swf or interface/exported/NAME.gfx, in the archive or as loose files (those win)
        with open(S + "/bsa_interface.txt", "wb") as f:
            self.run(self.t("osk-bsa"), "list", "--prefix", "interface/", D + "/Skyrim - Interface.bsa",
                     D + "/Update.bsa", stdout=f)
        movies = [line.split()[-1].lower() for line in self.read_lines(S + "/bsa_interface.txt") if line.split()]
        loose = os.path.join(D, "Interface")
        if os.path.isdir(loose):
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
            self.run(self.t("osk-hud"), "swf", D, mv, S + "/" + m + ".oswf", *fonts, "--lang", self.lang)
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
                                           "meshes/interface/lockpicking/lockpickshiv01.nif",
                                           "meshes/interface/lockpicking/lockpickskeletonkey01.nif"])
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
                 self.o("actors_npc.osk"), self.o("player_skin.osk"), self.o("wardrobe.osk"))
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


def csv_set(s):
    return {x for x in (s or "").split(",") if x}


# The languages Skyrim (2011) was sold in, as its string tables name them; English first (preferred when several are there).
LANGUAGES = ("English", "German", "French", "Italian", "Spanish", "Polish", "Czech", "Russian", "Japanese", "Chinese")


def strings_dir(data):
    """Skyrim's "Strings" folder, whatever case it is written in (a Windows copy on a case-sensitive file system)."""
    try:
        for n in sorted(os.listdir(data)):
            if n.lower() == "strings" and os.path.isdir(os.path.join(data, n)):
                return os.path.join(data, n)
    except OSError:
        pass
    return os.path.join(data, "Strings")


def has_strings(data, lang):
    target = f"skyrim_{lang}.strings".lower()
    d = strings_dir(data)
    try:
        names = os.listdir(d)
    except OSError:
        return False
    return any(n.lower() == target and os.path.isfile(os.path.join(d, n)) for n in names)


def found_languages(data):
    """The languages of this copy of the game: those it was sold in first, then others (players' translations have their own names)"""
    try:
        names = os.listdir(strings_dir(data))
    except OSError:
        return []
    here = {m.group(1).lower(): m.group(1) for m in (re.fullmatch(r"skyrim_(\w+)\.strings", n, re.I) for n in sorted(names)) if m}
    known = [x for x in LANGUAGES if x.lower() in here]
    return known + [v.capitalize() for k, v in sorted(here.items()) if k not in {x.lower() for x in LANGUAGES}]


def thousands_of_letters(data, lang):
    """Is the text Chinese or Japanese (UTF-8)? Translations made by players often sit in the English files."""
    target = f"skyrim_{lang}.strings".lower()
    try:
        folder = os.path.join(data, "Strings")
        name = next(n for n in os.listdir(folder) if n.lower() == target)
        with open(os.path.join(folder, name), "rb") as f:
            text = f.read()
    except (OSError, StopIteration):
        return False
    return len(re.findall(rb"[\xe3-\xe9][\x80-\xbf][\x80-\xbf]", text)) >= 1000


# What signs, books and maps are made from. A translation often brings its own, as loose files or in an archive of its own.
WRITING_STAGES = "meshes collision actors doors effects ui occmesh physics".split()


def own_writing(bin_dir, data, lang):
    """The signs, books and maps that override Bethesda's, one a line: their contents, name and where they are"""
    try:
        p = subprocess.run([tool_path(os.path.join(bin_dir, "osk-bsa" + EXE)), "writing", tool_path(data), lang], capture_output=True, text=True,
                           encoding="utf-8", errors="replace")
    except OSError:
        return ""
    return p.stdout if p.returncode == 0 else ""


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
    if not os.path.isfile(os.path.join(data, "Skyrim.esm")):
        die(f'no Skyrim.esm in "{data}": point --data at Skyrim\'s Data folder')
    for f in ("Update.esm", "Skyrim - Meshes.bsa", "Skyrim - Textures.bsa", "Skyrim - Animations.bsa",
              "Skyrim - Interface.bsa", "Skyrim - Misc.bsa", "Skyrim - Sounds.bsa", "Update.bsa"):
        if not os.path.isfile(os.path.join(data, f)):
            die(f'"{data}" has no "{f}". OpenSK-Vita needs Skyrim (2011) with its original archives.')
    # Select the localized text tables before doing any expensive conversion. Skyrim's English and German archives may
    # coexist; allow an explicit choice in that case.
    lang = a["lang"]
    if not lang:
        found = [x for x in LANGUAGES if has_strings(data, x)]
        if not found:
            die(f"no Skyrim string table of a known language found in {data}/Strings; specify --lang LANGUAGE")
        if len(found) > 1 and found[0] != "English":
            die(f"{', '.join(found)} strings found in {data}/Strings; choose one with --lang LANGUAGE")
        lang = found[0]
        if len(found) > 1:
            print(f"convert_all: {' and '.join(found)} strings found; using English (pass --lang {found[1]} to select "
                  f"{found[1]})", file=sys.stderr, flush=True)
    if not has_voices(data):  # osk-audio --lang opens the neutral archive and the chosen language's
        die(f'"{data}" has no "Skyrim - Voices.bsa". OpenSK-Vita needs Skyrim (2011) with its original archives.')
    if not has_strings(data, lang):
        die(f"no Skyrim_{lang}.STRINGS found in {data}/Strings")
    out = a["out"]
    os.makedirs(out, exist_ok=True)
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

    def missing_programs():
        """a virus scanner may take one away at any time, also while its stage runs"""
        gone = [t + EXE for t in CONVERTERS if not os.access(os.path.join(bin_dir, t + EXE), os.X_OK)]
        return gone + ([] if os.path.isfile(view) else ["osk-view" + EXE])

    if missing_programs():
        die(blocked_text(missing_programs()))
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

    if any(want_stage(s) for s in ("audio", "voices", "film")) and not ffmpeg:
        how = "winget install Gyan.FFmpeg" if WINDOWS else "brew install ffmpeg"
        die(f"ffmpeg not found; it decodes Skyrim's music, voices and logo film. Install it ({how}) or set FFMPEG=/path")
    free_gb = shutil.disk_usage(out).free // (1 << 30)
    if free_gb < 17:
        print(f"convert_all: warning: only {free_gb} GB free on the output disk; a full run needs about 17 GB",
              file=sys.stderr, flush=True)

    stages_dir = os.path.join(out, ".stages")
    for d in (stages_dir, os.path.join(out, "logs"), os.path.join(out, ".work")):
        os.makedirs(d, exist_ok=True)
    # Old runs always used English. Invalidate their stage markers when switching languages, so interrupted or partial
    # reruns cannot mix localized outputs.
    try:
        with open(os.path.join(stages_dir, "language")) as f:
            previous_lang = f.read().strip() or "English"
    except OSError:
        previous_lang = "English"
    # "German 2": since 1.1 every text is UTF-8 and the menus' own labels are in the language too; before, only English came out right
    # "Chinese 3": since 1.1.3 the thousands of letters of Chinese and Japanese are in a file of their own (letters.osk)
    lang_mark = lang + " 3" if thousands_of_letters(data, lang) else lang if lang.lower() == "english" else lang + " 2"
    if previous_lang.lower() != lang_mark.lower():
        say(f"convert_all: language changed from {previous_lang} to {lang_mark}; completed stages will be rebuilt")
        for s in STAGES:
            try:
                os.remove(os.path.join(stages_dir, s + ".done"))
            except OSError:
                pass
        try:
            os.remove(os.path.join(out, "opensk_manifest.txt"))
        except OSError:
            pass
    with open(os.path.join(stages_dir, "language.tmp"), "w", newline="\n") as f:
        f.write(lang_mark + "\n")
    replace(os.path.join(stages_dir, "language.tmp"), os.path.join(stages_dir, "language"))
    os.environ["OSK_LANG"] = lang  # every converter reads that language's archives (tools/oskc/bsa.h)
    writing = own_writing(bin_dir, data, lang)
    writing_mark = "".join(sorted(" ".join(x.split(" ")[:2]) + "\n" for x in writing.splitlines()))
    try:
        with open(os.path.join(stages_dir, "writing"), encoding="utf-8") as f:
            had = f.read()
    except OSError:
        had = ""
    if writing_mark != had:
        say("convert_all: the game's own signs, books and maps changed; the stages that show them will be rebuilt")
        for s in WRITING_STAGES:
            try:
                os.remove(os.path.join(stages_dir, s + ".done"))
            except OSError:
                pass
        with open(os.path.join(stages_dir, "writing"), "w", encoding="utf-8", newline="\n") as f:
            f.write(writing_mark)
    if writing:
        say(f"convert_all: signs        {len(writing.splitlines())} signs, books and maps of this copy's own (translated)")
    t0 = time.time()

    conv = Converter({"data": tool_path(data), "out": tool_path(out), "bin": tool_path(bin_dir),
                      "lists": tool_path(lists), "view": view, "ffmpeg": ffmpeg, "lang": lang,
                      "extra_voices": a["extra_voices"], "threads": a["threads"]})
    esm_bytes = os.path.getsize(os.path.join(data, "Skyrim.esm"))
    converters_id = build_id(bin_dir)

    def done(s):
        return os.path.isfile(os.path.join(stages_dir, s + ".done"))

    def write_manifest():
        # what the finished stages made, by which converters, from which game files; "complete yes" once every stage
        # but the optional ones is done. The installer copies exactly what it lists. Rewritten after every stage, so it
        # always matches the files (a run stopped in the optional last stage leaves a complete, copyable set).
        complete = all(done(s) for s in STAGES if s not in OPTIONAL_STAGES)
        files = {}
        for s in STAGES:
            if not done(s):
                continue
            for f in stage_outs(s, a["extra_voices"]):
                if f.endswith((".osk", ".oswf", ".oswz")):
                    try:
                        files[f] = os.path.getsize(os.path.join(out, f))
                    except OSError:
                        files[f] = 0
            if s == "ui" and os.path.isfile(os.path.join(out, "letters.osk")):  # only some languages have it
                files["letters.osk"] = os.path.getsize(os.path.join(out, "letters.osk"))
        tmp = os.path.join(out, "opensk_manifest.txt.tmp")
        with open(tmp, "w", newline="\n") as m:
            m.write("# OpenSK-Vita converted data. Derived from your copy of Skyrim: for your own use, never share it.\n")
            m.write("made " + time.strftime("%Y-%m-%d %H:%M:%S") + "\n")
            m.write("converters " + converters_id + "\n")
            m.write(f"skyrim_esm_bytes {esm_bytes}\n")
            m.write("complete " + ("yes" if complete else "no") + "\n")
            for s in STAGES:  # the game compares them with what it reads (engine/app/data_check.c)
                if done(s) and s not in OPTIONAL_STAGES:
                    m.write(f"format {s} {stage_format_done(os.path.join(stages_dir, s + '.done'))}\n")
            for f in sorted(files):
                m.write(f"file {f} {files[f]}\n")
            film = os.path.join(out, "intro.mp4")
            if done("film") and os.path.isfile(film):  # to copy, but the game does not miss it: whoever wants no film removes it
                m.write(f"extra intro.mp4 {os.path.getsize(film)}\n")
        replace(tmp, os.path.join(out, "opensk_manifest.txt"))

    n = sum(1 for s in STAGES if want_stage(s))
    say(f"convert_all: Skyrim data  {data}", f"convert_all: output       {out}", f"convert_all: language     {lang}",
        f"convert_all: converters   {bin_dir}", f"convert_all: ffmpeg       {ffmpeg or '(not found)'}", f"@@ BEGIN {n}")
    i = 0
    ran = set()
    for s in STAGES:
        if not want_stage(s):
            continue
        # the tail table and the access-order layout record offsets in the big paks: redo them when one was rewritten
        if s in ("lodsnow", "textail", "relayout") and ran & {"world", "world2", "meshes", "collision", "actors", "lodblk"}:
            if s != "lodsnow" or ("meshes" in ran or "lodblk" in ran):
                redo.add(s)
        # textures.osk holds what only a door's or a lit thing's own pieces wear
        if s == "meshes" and "doors" in ran:
            redo.add(s)
        # the map's land is the farthest blocks'
        if s == "worldmap" and ran & {"world", "meshes", "lodblk"}:
            redo.add(s)
        # people's lower-detail levels are made from their meshes
        if s == "wardrobe" and ran & {"records", "actors", "player", "meshes", "chargen"}:
            redo.add(s)
        if s == "actorlod" and ran & {"actors", "player", "wardrobe"}:
            redo.add(s)
        # the alpha table records where each mesh is in the paks the game reads it from
        if s == "atsolid" and ran & {"env", "actors", "player", "wardrobe", "meshes", "lodblk", "effects", "ui", "relayout"}:
            redo.add(s)
        if s == "waters" and ran & {"world", "world2", "meshes"}:
            redo.add(s)
        i += 1
        say(f"@@ STAGE {i} {n} {s} {STAGE_DESC[s]}")
        mark = os.path.join(stages_dir, s + ".done")
        outs = stage_outs(s, a["extra_voices"])
        if os.path.isfile(mark) and stage_format_done(mark) < STAGE_FORMAT.get(s, 1):
            redo.add(s)  # made by an older converter format
        if not ("all" in redo or s in redo) and os.path.isfile(mark):
            if all(os.path.isfile(os.path.join(out, f)) and os.path.getsize(os.path.join(out, f)) > 0 for f in outs):
                say(f"@@ SKIP {s}")
                continue
        try:
            os.remove(mark)
        except OSError:
            pass
        log_path = os.path.join(out, "logs", s + ".log")
        t = time.time()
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
            blocked = sorted(conv.blocked | set(missing_programs()))
            if blocked:
                print("\nconvert_all: " + blocked_text(blocked), file=sys.stderr)
            sys.stderr.flush()
            say(f"@@ FAIL {s} {log_path}", "@@ END fail")
            return 1
        with open(mark, "w", newline="\n") as f:
            f.write(time.strftime("%Y-%m-%d %H:%M:%S") + "\n")
            f.write(f"format {STAGE_FORMAT.get(s, 1)}\n")
        ran.add(s)
        write_manifest()
        say(f"@@ DONE {s} {int(time.time() - t)}")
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


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except KeyboardInterrupt:
        say("@@ END fail")
        sys.exit(130)
