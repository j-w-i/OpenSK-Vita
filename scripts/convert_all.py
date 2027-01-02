#!/usr/bin/env python3
"""Converts your own copy of Skyrim (the 2011 game or the Special Edition) into everything OpenSK-Vita loads: the whole
world, interiors, people, animations, sound, menus and the optional extras the game mounts when present.

  convert_all.py [--data "<Skyrim>/Data"] [--out DIR] [options]      (macOS, Windows, Linux; Python 3.9 or newer)

  --data DIR         Skyrim's Data folder (default: Steam's usual folder; the 2011 game's when both editions are there).
                     Opened READ ONLY.
  --out DIR          where the converted files go (default ~/OpenSK-Vita-install). Never the Data folder.
  --bin DIR          the converters (default: bin/ of a release, else build/host/tools/oskc of a checkout)
  --lang LANGUAGE    text and voice language: English, German, French, Italian, Spanish, Polish, Czech, Russian, Chinese (Japanese: untested)
                     (detected from Data/Strings, English when it is there too; from the voices in the Special Edition)
  --dlc auto|none    Dawnguard, Hearthfire and Dragonborn: those found in the Data folder (auto, the default), or none of them
  --no-extra-voices  leave out voices_quests.osk, voices_generic.osk and voices_dlc.osk (about 2.9 GB: every voice line but those of the first main quests,
                     Riverwood and Whiterun's quests; people elsewhere are then silent)
  --threads N        converter threads (default: all cores)
  --redo A,B         run these stages again even if they finished before (--redo all = everything)
  --only A,B         run only these stages (they must have what they need from earlier stages)
  --skip A,B         leave these stages out. Only film and pvs are optional: without film there is no logo film before the
                     title, --skip pvs saves a minute or two (far more without a graphics card), at some speed in the walled cities
  --list             print the stages and exit

Every stage writes its files under a temporary name, renames them when complete and leaves a mark in DIR/.stages/,
so an interrupted run continues where it stopped. Each stage's output goes to DIR/logs/STAGE.log.
Lines starting with "@@ " are for the installer (scripts/opensk_install.py): @@ BEGIN n, @@ STAGE i n name text,
@@ SKIP name, @@ DONE name seconds, @@ FAIL name log, @@ END ok. Several stages run at the same time: each starts as soon as
what it reads is there (WAITS), as cores and memory allow (Gate).

Needs: ffmpeg for music, voices and the logo film (macOS: brew install ffmpeg; Windows: winget install Gyan.FFmpeg), about 17 GB of
free space during the run (about 7 GB at the end). Time on an M4 Pro Mac: about 3 minutes, on older computers more. The
optional stage pvs is computed on the graphics card and ends last (stop it any time, the rest stays complete); without a
Vulkan graphics card it takes the processor an hour or more. Nothing it writes may be shared: it is derived from your copy
of the game.
"""
import copy
import functools
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # (the Python of the Windows release does not look beside the script)
from pak_missing import missing  # noqa: E402  (scripts/pak_missing.py)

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
#   records v29, v30 (what bars doors; what is not for the player by the record's own flag) and killmoves v7 (the moves of the 1.5 patch: shields, two
#   blades, bare hands, from behind; those of Dawnguard's and Dragonborn's creatures).
#   records v31 (dialogue lines stand where their plugin puts them, INFO PNAM: the courier hands over the DLCs' letters).
#   doors v15 (picked.osk: plants, mushrooms and nests as they look once they are picked).
#   anims v14 (mining at a wall or a table: its sound and the ore it yields; the feet of who runs with a sword drawn).
#   physics v7 (buckets, baskets and kettles are hollow: made of more than eight pieces they were solid, and could not go over a head).
#   anims v15 (the DLCs' clips for people have their movement and events: the shaft of Tel Mithryn, every step with a crossbow).
#   wardrobe v2 (what fades in once it is put on, Dragon Aspect's armour, is seen).
#   effects v23 (the DLCs' own palettes are fitted as well).
#   records v32 (lines that an expansion moves to another topic: the children's bedroom of the town houses, a spouse who is to move to
#   one of Hearthfire's homes).
#   records v33 (what hangs on a machine that moves: the bridges of Fahlbtharz, the covers on Apocrypha's summit).
#   ui v12 (a map that is one sheet lies open as notes do: the one of the Skaal's smith showed its back).
#   navmesh v4 (the idle markers, where people sweep, warm their hands and look about, are with the furniture).
#   collision v6, navmesh v4 (else nothing new: what 1.2 to 1.4 changed in them without a new number, so whoever updated kept the older
#   files: the Oculory's domes, traps that hit, anvils beside a forge).
#   records v37 (the parts of Hearthfire's houses are not for the player, MISC by the record's own flag: they lay in the bag to be dropped and sold).
#   navmesh v5 (navroute.osk: long ways by the roads, as in the original).
#   doors v17 (picked.osk: corpses to search and game on tables lie as they were left; arrows that lie about, as many in the quiver as there are and one alone without it; Meridia's statue lifts her
#   beacon), physics v8 (those arrows' bodies), effects v24 (magicfx.osk: what is left of ghosts, as big and dark as it gets).
STAGE_FORMAT = {"env": 4, "records": 37, "scripts": 3, "doors": 17, "questai": 16, "actors": 15, "player": 11, "chargen": 2, "meshes": 8, "world": 3,
                "world2": 4, "lodblk": 4, "anims": 15, "collision": 6, "effects": 24, "ui": 12, "audio": 5, "voices": 4,
                "occmesh": 3, "physics": 8, "navmesh": 5, "tails": 2, "waters": 2, "killmoves": 7, "wardrobe": 2, "actorlod": 2}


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
    "meshes": "Models and textures of the world",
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
    "doors": "Doors that swing, picked plants",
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
        "doors": "doors.osk picked.osk doors_textures_needed.txt",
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
    """where Steam puts Skyrim: the 2011 game in every library first, then the Special Edition"""
    return [os.path.join(lib, "steamapps", "common", name, "Data") for name in ("Skyrim", "Skyrim Special Edition") for lib in steam_libraries()]


def special_edition(data):
    """Is this the Data folder of Skyrim Special Edition (or the Anniversary Edition, the same with more add-ons)?"""
    return (os.path.isfile(os.path.join(data, "Skyrim - Meshes0.bsa")) and not os.path.isfile(os.path.join(data, "Skyrim - Meshes.bsa")))


def edition(data):
    return "Special Edition" if special_edition(data) else "2011"


def needed_game_files(data):
    """what the conversion reads, and the voices (has_voices). The Special Edition has everything of the DLCs in its own
    archives; of its creation club (cc*, _ResourcePack) only Survival Mode is used (dlcs_there)."""
    if special_edition(data):
        return (["Skyrim.esm", "Update.esm", "Skyrim - Meshes0.bsa", "Skyrim - Meshes1.bsa"] + [f"Skyrim - Textures{i}.bsa" for i in range(9)]
                + ["Skyrim - Animations.bsa", "Skyrim - Interface.bsa", "Skyrim - Misc.bsa", "Skyrim - Sounds.bsa"])
    return ["Skyrim.esm", "Update.esm", "Skyrim - Meshes.bsa", "Skyrim - Textures.bsa", "Skyrim - Animations.bsa",
            "Skyrim - Interface.bsa", "Skyrim - Misc.bsa", "Skyrim - Sounds.bsa", "Update.bsa"]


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


def ram_mb():
    """the computer's memory"""
    try:
        if WINDOWS:
            import ctypes

            class Status(ctypes.Structure):
                _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + \
                           [(n, ctypes.c_ulonglong) for n in ("phys", "phys_free", "page", "page_free", "virt", "virt_free", "ext")]
            st = Status(length=ctypes.sizeof(Status))
            if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(st)):
                return st.phys >> 20
        return os.sysconf("SC_PAGE_SIZE") * os.sysconf("SC_PHYS_PAGES") >> 20
    except (OSError, ValueError, AttributeError):
        return 8192


# What a program holds at its most (MB, measured with the whole game and its DLCs); the others stay below 300.
PROGRAM_MB = {"osk-world": 1250, "osk-view": 1050, "osk-snow": 1050, "osk-navmesh": 950, "osk-audio": 1800, "osk-particles": 850,
              "osk-doors": 800, "osk-records": 700, "osk-uirec": 700, "osk-questai": 700, "osk-physics": 700, "osk-script": 650,
              "osk-occmesh": 650, "osk-navroute": 600, "osk-skin": 600, "osk-chargen": 600, "osk-actorlod": 600, "osk-castart": 550,
              "osk-emittance": 550, "osk-env": 550, "osk-combatsnd": 550, "osk-ragdoll": 550, "osk-skillsky": 550, "osk-map": 550,
              "osk-soundscape": 550, "osk-effpal": 300, "osk-mesh": 450, "osk-lodsnow": 450, "osk-worldmap": 450, "osk-pvs": 1500}


class Gate:
    """How many programs run at once: as many as the processor has threads and as fit into half of the memory. Whoever waits
    longest-chain-first gets the next place; who needs less memory than is left goes ahead of those who need more."""

    def __init__(self, cores=None, mb=None):
        # (OSKC_JOBS, OSKC_MB: to try a smaller computer)
        self.free = max(2, cores or int(os.environ.get("OSKC_JOBS") or os.cpu_count() or 4))
        self.mb = self.all_mb = mb or int(os.environ.get("OSKC_MB") or max(3000, ram_mb() // 2))
        self.busy = 0
        self.queue = []
        self.n = 0
        self.cond = threading.Condition()
        self.procs = set()
        self.stopped = False

    def enter(self, rank, mb):
        mb = min(mb, self.all_mb)
        with self.cond:
            self.n += 1
            me = (rank, self.n, mb)
            self.queue.append(me)
            while not self.stopped and not (self.free > 0 and me == min((x for x in self.queue if x[2] <= self.mb or not self.busy), default=None)):
                self.cond.wait()
            self.queue.remove(me)
            if self.stopped:
                self.cond.notify_all()
                raise StageFail(130)
            self.free -= 1
            self.mb -= mb
            self.busy += 1
            self.cond.notify_all()
        return mb

    def leave(self, mb):
        with self.cond:
            self.free += 1
            self.mb += mb
            self.busy -= 1
            self.cond.notify_all()

    def started(self, p):
        with self.cond:
            self.procs.add(p)
            if self.stopped:
                p.kill()

    def ended(self, p):
        with self.cond:
            self.procs.discard(p)

    def stop(self):
        """a stage failed or somebody stopped the run: nothing more is started, what runs ends now"""
        with self.cond:
            self.stopped = True
            for p in self.procs:
                try:
                    p.kill()
                except OSError:
                    pass
            self.cond.notify_all()


class Converter:
    def __init__(self, a):
        self.data, self.out, self.bin, self.lists = a["data"], a["out"], a["bin"], a["lists"]
        self.view, self.ffmpeg, self.lang = a["view"], a["ffmpeg"], a["lang"]
        self.extra_voices = a["extra_voices"]
        self.th = ["--threads", a["threads"]] if a["threads"] else []
        self.w = self.out + "/.work"
        self.log = None
        self.gate = a.get("gate") or Gate()
        self.rank = 0         # of its stage: the lower, the sooner a program of it gets a place
        self.behind = 0       # its programs leave the processor to those of the stages with less of it (0, 5, 10: BEHIND)
        self.blocked = set()  # programs the system did not start
        self.paks_free = lambda: None  # waits until nobody reads the big paks (Run)
        self.ready = lambda part: None      # a part of the stage is done (WAITS)
        self.wait_stage = lambda stage: None  # waits for another stage
        self.textail_too = True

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
            return self.wait_for(args, stdout or self.log)[0]
        except OSError as e:
            self.cannot_run(args[0], e)
            return 127

    def wait_for(self, args, stdout, reader=None):
        """run a program when there is a place for it; (its exit code, what reader(its output) returned)"""
        name = os.path.basename(args[0])
        mb = 800 if "--slice-voices" in args else PROGRAM_MB.get(name[:-len(EXE)] if EXE and name.endswith(EXE) else name, 300)
        held = self.gate.enter(self.rank, mb)
        try:
            how = {"creationflags": subprocess.BELOW_NORMAL_PRIORITY_CLASS} if WINDOWS and self.behind >= 10 else {}
            p = subprocess.Popen(args, stdout=stdout, stderr=self.log, **how)
            self.gate.started(p)
            try:
                if self.behind and not WINDOWS:
                    try:
                        os.setpriority(os.PRIO_PROCESS, p.pid, self.behind)
                    except OSError:
                        pass
                got = reader(p.stdout) if reader else None
                return p.wait(), got
            finally:
                self.gate.ended(p)
        finally:
            self.gate.leave(held)

    def par(self, *jobs):
        """do these at the same time; each gets a converter like this one, and their logs follow one another in this order"""
        parts, fails = [], [None] * len(jobs)

        def work(i, job, c):
            try:
                job(c)
            except BaseException as e:  # (given on below)
                fails[i] = e
        for i, job in enumerate(jobs):
            c = copy.copy(self)
            c.log = tempfile.TemporaryFile("w+", encoding="utf-8", errors="replace", newline="\n", dir=self.w)
            parts.append((c, threading.Thread(target=work, args=(i, job, c), daemon=True)))
        for _, t in parts:
            t.start()
        for c, t in parts:
            t.join()
            c.log.flush()
            c.log.seek(0)
            shutil.copyfileobj(c.log, self.log)
            c.log.close()
        self.log.flush()
        for e in fails:
            if e:
                raise e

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

        def tee(src):
            with open(path, "wb") as f:
                for chunk in iter(lambda: src.read(65536), b""):
                    f.write(chunk)
                    self.log.buffer.write(chunk)
                    self.log.buffer.flush()
        self.log.flush()
        try:
            rc, _ = self.wait_for(args, subprocess.PIPE, tee)
        except OSError as e:
            self.cannot_run(args[0], e)
            raise StageFail(127)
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
        def pictures(c):  # the pictures in the books and notes (treasure maps, painted letters)
            c.run(c.t("osk-hud"), "bookpics", c.data, c.o("bookpics.osk.tmp"))
            c.publish("bookpics.osk")
        self.par(lambda c: c.run(c.t("osk-records"), "--lang", c.lang, "--data", c.data, "--out", c.o("records.osk"),
                                 "--no-keep-existing", "--allow-drop"), pictures)

    def stage_scripts(self):
        self.run(self.t("osk-script"), "convert", "--data", self.data, "--out", self.o("scripts.osk.tmp"))
        self.publish("scripts.osk")
        if os.path.isfile(self.o("scripts.osk.tmp_report.txt")):
            replace(self.o("scripts.osk.tmp_report.txt"), self.o("scripts_report.txt"))

    def stage_questai(self):
        self.run(self.t("osk-questai"), "--lang", self.lang, "--data", self.data, "--out", self.o("quest_ai.osk"))

    def stage_env(self):
        D, O = self.data, self.out

        def sky(c):
            c.run(c.t("osk-env"), "--data", D, "--out", c.o("env.osk.tmp"))
            c.publish("env.osk")
            c.run(c.t("osk-sky"), "--data", D, "--outdir", O, "--out", c.o("sky.osk.tmp"), "--env", c.o("env.osk"))
            c.publish("sky.osk")
            c.ready("sky")

        def rooms(c):
            c.run(c.t("osk-env"), "--data", D, "--rooms", c.o("roomenv.osk.tmp"))
            c.publish("roomenv.osk")

        def stars(c):
            c.run(c.t("osk-sky"), "--stars", "--data", D, "--outdir", O, "--out", c.o("stars.osk.tmp"))
            c.publish("stars.osk")
            c.run(c.t("osk-tex"), "--data", D, "--list", c.o("stars_textures.txt"), "--outdir", O, "--out",
                  c.o("stars_tex.osk.tmp"), "--report", c.o("stars_tex_report"))
            c.publish("stars_tex.osk")

        def skyfx(c):
            # skyfx.osk: the weathers' sky models (WTHR MODL: auroras, Sovngarde's sky) with their textures, the table of
            # which weather shows which, and the precipitation records' textures; in a folder of its own, as osk-mesh
            # writes its side files (meshes_nonrender.txt ...) next to its output
            X = os.path.join(O, "skyfx")
            os.makedirs(X, exist_ok=True)
            c.run(c.t("osk-sky"), "--statics", "--data", D, "--outdir", X, "--out", os.path.join(X, "skyfx_table.osk"))
            c.run(c.t("osk-mesh"), "--data", D, "--outdir", X, "--list", os.path.join(X, "skyfx_meshes.txt"),
                  "--out", os.path.join(X, "skyfx_meshes.osk"), "--report", os.path.join(X, "skyfx_mesh_report"),
                  "--textures", "--tex-out", os.path.join(X, "skyfx_tex.osk"), "--tex-list",
                  os.path.join(X, "skyfx_textures.txt"))
            merge_paks(c.o("skyfx.osk.tmp"), [os.path.join(X, n) for n in ("skyfx_table.osk", "skyfx_meshes.osk",
                                                                             "skyfx_tex.osk")])
            c.publish("skyfx.osk")
        self.par(sky, rooms, stars, skyfx)

    def world_passes(self):
        # the whole map: Tamriel, every other exterior worldspace (test / FX worlds left out), every interior, and three
        # side tables. Run twice: the second pass reads meshes.osk from OUT for the real reference bounds.
        L, D = self.lang, self.data

        def one(name, *args):
            def job(c):
                c.run(c.t("osk-world"), "--lang", L, "--data", D, *args, c.o(name + ".tmp"))
                c.publish(name)
                c.ready(name)
            return job

        def outside(c):
            one("world_tamriel.osk", "--world", "Tamriel", "--whole", "--out")(c)
            c.run_tee(c.o("logs/worlds_list.txt"), c.t("osk-world"), "--lang", L, "--data", D, "--all-worlds", "--exclude-worlds",
                      "CWTestHold,CWSiegeTestWorld,FXLightWorldSpace,TestMeganWorld,Tamriel", "--exclude-pak",
                      c.o("world_tamriel.osk"), "--out", c.o("worlds.osk.tmp"))
            c.publish("worlds.osk")
            c.ready("worlds.osk")
        self.run(self.t("osk-world"), "--lang", L, "--data", D, "--mesh-variants", self.o("mesh_variants.txt"))
        self.ready("variants")
        # exit 3 = a requested cell not found (never with --all-interiors)
        self.par(outside, one("interiors.osk", "--all-interiors", "--out"), one("landhide.osk", "--land-hide"), one("lights.osk", "--lights"))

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
        A, M = self.data + "/Skyrim - Animations.bsa", self.data + "/Skyrim - Meshes.bsa"

        def one(name, tool, *args):
            def job(c):
                c.run(c.t(tool), *args)
                c.publish(name)
                c.ready(name[:-4])
            return job
        # the built-in list: every humanoid, beast-race and creature set (the beast skeletons extend the human one from
        # the meshes archive)
        self.par(one("anims.osk", "osk-anim", "convert", A, self.o("anims.osk.tmp"), self.o("anims_report.md"), "--meshes", M),
                 one("anims_turn.osk", "osk-anim", "convert", A, self.o("anims_turn.osk.tmp"), self.o("logs/anims_turn_report.md"),
                     self.list_of("anims_turn.txt", self.o("logs")), "--meshes", M),  # (its skeletons are the same ones)
                 one("ragdoll.osk", "osk-ragdoll", "--data", self.data, "--out", self.o("ragdoll.osk.tmp")),
                 one("fpcam.osk", "osk-anim", "fpcam", A, self.o("fpcam.osk.tmp")))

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
                 self.o("logs/werewolf_report.md"), self.list_of("werewolf.txt", S))
        # the fur that comes through while he changes, with its material's animation
        self.run(self.t("osk-skin"), "--outdir", S, "--data", self.data, "--anims", self.o("anims.osk"), "--matanim", "--out", S + "/fur.osk",
                 "meshes/effects/fxwerewolftransitionskin.nif")
        merge_paks(self.o("werewolf.osk.tmp"), [S + "/clips.osk", S + "/fur.osk"])
        self.publish("werewolf.osk")
        self.rmtree(S)

    def stage_killmoves(self): # (a stage of its own: an install that lacks only this file makes only this file)
        S = self.scratch("killmoves")
        self.run(self.t("osk-anim"), "convert", self.data + "/Skyrim - Animations.bsa", S + "/clips.osk",
                 self.o("logs/killmoves_report.md"), self.list_of("killmoves.txt", S), "--meshes", self.data + "/Skyrim - Meshes.bsa", "--patched")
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

        def bodies(c):
            # the default set (bodies, heads the game builds on the fly); its textures go into textures.osk (meshes stage)
            S = c.scratch("actors")
            c.run(c.t("osk-skin"), "--outdir", S, "--data", D, "--default-set", "--anims", c.o("anims.osk"),
                     "--out", c.o("actors.osk.tmp"), "--report", c.o("actors_report"), *c.th)
            c.publish("actors.osk")
            shutil.copyfile(S + "/actors_textures_referenced.txt", c.o("actors_textures_referenced.txt"))
            c.ready("bodies")

        def people(c):
            # every skinned mesh the actor records use: people, the outfits they wear, creatures, people only scripts
            # create. osk-skin exits 1 for the few static NIFs in the list (they are drawn from actors_static.osk)
            c.wait_stage("records")
            S = c.scratch("actors_npc")
            c.echo("+ osk-skin actors_meshes_needed.txt")
            rc = c.call([c.t("osk-skin"), "--outdir", S, "--data", D, "--list", c.o("actors_meshes_needed.txt"),
                            "--variants", c.o("actors_variants.txt"),
                            "--anims", c.o("anims.osk"), "--out", c.o("actors_npc.osk.tmp"), "--report",
                            c.o("actors_npc_report"), "--lip"] + c.th)  # issue 4: FaceGen jaws for lip sync
            if rc != 0:
                c.echo(f"(osk-skin exit {rc}: static NIFs skipped)")
            c.publish("actors_npc.osk")
            shutil.copyfile(S + "/actors_textures_referenced.txt", c.o("actors_npc_textures_referenced.txt"))
            # and those no model names: the races' own skins ('ASKN': the Afflicted's sores, Astrid's burns)
            if os.path.isfile(c.o("actors_skin_textures.txt")):
                with open(c.o("actors_npc_textures_referenced.txt")) as f:
                    have = f.read().splitlines()
                with open(c.o("actors_skin_textures.txt")) as f:
                    more = [x for x in f.read().splitlines() if x and x not in set(have)]
                with open(c.o("actors_npc_textures_referenced.txt"), "a", newline="\n") as f:
                    f.write("".join(x + "\n" for x in more))
            # their textures, people's capped at 512 (they rarely cover more than ~300 px of the 960x544 screen)
            c.run(c.t("osk-tex"), "--outdir", S, "--data", D, "--list", c.o("actors_npc_textures_referenced.txt"),
                     "--cap", "hero=512", "--out", c.o("actors_npc_tex.osk.tmp"), "--report",
                     c.o("actors_npc_tex_report"), *c.th)
            c.publish("actors_npc_tex.osk")

        def carried(c):
            # weapons and shields people carry
            c.wait_stage("records")
            S = c.scratch("actors_static")
            c.run(c.t("osk-mesh"), "--outdir", S, "--data", D, "--list", c.o("actors_static_needed.txt"),
                     "--variants", c.o("actors_variants.txt"),
                     "--out", c.o("actors_static.osk.tmp"), "--textures", "--tex-out", c.o("actors_static_tex.osk.tmp"),
                     *c.th)
            c.publish("actors_static.osk")
            c.publish("actors_static_tex.osk")

        self.par(bodies, people, carried)
        for d in ("actors", "actors_npc", "actors_static"):
            self.rmtree(self.w + "/" + d)

    def list_of(self, name, folder):
        """a list of lists/, with those lines of lists/dlc/ whose plugin is converted too ("[Dawnguard.esm]" over them)"""
        base, more = os.path.join(self.lists, name), os.path.join(self.lists, "dlc", name)
        have = {p.lower() for p in os.environ.get("OSKC_PLUGINS", "").split(",")}
        if not os.path.isfile(more) or len(have) < 2:
            return base
        lines, on = self.read_lines(base), False
        for line in self.read_lines(more):
            if line.startswith("["):
                on = line.strip("[] \n").lower() in have
            elif on and line.strip() and not line.startswith("#"):
                lines.append(line)
        out = os.path.join(folder, "with_dlc_" + name)
        self.write_lines(out, lines)  # (never with Windows' line ends: the tools would look for "skeleton.hkx\r")
        return out

    def stage_player(self):
        D, A = self.data, self.data + "/Skyrim - Animations.bsa"
        S = self.scratch("player")

        def arrows(c):
            c.run(c.t("osk-mesh"), "--outdir", S, "--data", D, "--list", c.list_of("player_arrows.txt", S), "--out",
                  S + "/arrows.osk")
            # quivers whose arrows run out (the same models as in meshes.osk, their arrows apart)
            c.run(c.t("osk-mesh"), "--outdir", S + "/quivers", "--data", D, "--list", c.list_of("player_quivers.txt", S),
                  "--quivers", "--out", S + "/quivers.osk")
            merge_paks(c.o("arrows.osk.tmp"), [S + "/arrows.osk", S + "/quivers.osk"])

        def bows(c):
            # bows that bend: their skeletons and clips, and the bows skinned (textures: those of the rigid ones)
            c.par(lambda c: c.run(c.t("osk-anim"), "convert", A, S + "/bow_anims.osk", S + "/bows_report.md", c.list_of("player_bows_anims.txt", S)),
                  lambda c: c.run(c.t("osk-skin"), "--outdir", S + "/bows", "--data", D, "--list", c.list_of("player_bows.txt", S), "--bows",
                                  "--out", S + "/bow_skins.osk"))
            merge_paks(c.o("bows.osk.tmp"), [S + "/bow_anims.osk", S + "/bow_skins.osk"])
        self.par(lambda c: c.run(c.t("osk-anim"), "convert", A, c.o("player_anims.osk.tmp"), c.o("player_anims_report.md"),
                                 c.lists + "/player_anims_1st.txt"),
                 lambda c: c.run(c.t("osk-anim"), "convert", A, c.o("player_moves.osk.tmp"), S + "/moves_report.md",
                                 c.list_of("player_moves_1st.txt", S)),
                 lambda c: c.run(c.t("osk-skin"), "--outdir", S, "--data", D, "--list", c.lists + "/player_meshes.txt", "--out",
                                 c.o("player_skin.osk.tmp"), "--report", c.o("player_skin_report")),
                 arrows, bows,
                 lambda c: c.run(c.t("osk-combatsnd"), "--data", D, "--out", c.o("combatsnd.osk")))
        shutil.copyfile(S + "/actors_textures_referenced.txt", self.o("player_textures_referenced.txt"))
        try:
            with open(S + "/textures_referenced.txt", "rb") as src, \
                    open(self.o("player_textures_referenced.txt"), "ab") as dst:
                shutil.copyfileobj(src, dst)
        except OSError:
            pass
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
        self.ready("navmesh")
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
            self.write_lines(S + "/" + name, missing(wanted, [self.o(p) for p in paks]))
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
        dlc = self.o("voices_dlc.osk")  # (written only when there are any)
        if os.path.isfile(dlc):
            os.remove(dlc)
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
        # plants and nests once they are picked: the same models as in meshes.osk, without their blossoms or eggs
        self.run(self.t("osk-mesh"), "--outdir", self.scratch("picked"), "--data", self.data, "--variants", self.o("mesh_variants.txt"),
                 "--picked", "--out", self.o("picked.osk.tmp"))
        self.publish("picked.osk")

    def stage_effects(self):
        S, D = self.scratch("effects"), self.data
        M = S + "/magicfx"
        os.makedirs(M, exist_ok=True)

        def emittance(c):
            c.run(c.t("osk-emittance"), "--data", D, "--out", c.o("emittance.osk.tmp"))
            c.publish("emittance.osk")

        def snow(c):
            c.run(c.t("osk-snow"), "--data", D, "--out", c.o("snow.osk.tmp"), "--marks-textures", S + "/marks_tex.txt",
                  *[x for f in ("meshes.osk", "world_tamriel.osk", "worlds.osk", "interiors.osk") if os.path.exists(c.o(f)) for x in ("--geometry", c.o(f))])
            c.publish("snow.osk")

        def palettes(c):
            c.run(c.t("osk-effpal"), "--data", D, "--out", c.o("effpal.osk.tmp"), "--layers", S + "/layers.txt")
            c.publish("effpal.osk")

        def ground(c):
            c.par(snow, palettes)
            # (and the blood on the screen: engine/app/app_flash.inc.h; the lichen of Falmer caves: osk/snow.h OSK_SNOW_GLOW_TEX; ice
            # walls, glaciers and windows with both their layers: tools/oskc/subspec.h)
            with open(S + "/layers.txt", encoding="utf-8") as f:
                layered = f.read().split("\n")[:-1]
            c.write_lines(S + "/snow_tex.txt", ["textures/effects/projectednoise.dds", "textures/blood/screenbloodalpha01opt.dds",
                                                "textures/blood/screenbloodcolor01opt.dds",
                                                "textures/clutter/falmerglow01.dds|glows|2.5 200"] + layered + c.read_lines(S + "/marks_tex.txt"))
            c.run(c.t("osk-tex"), "--outdir", S, "--data", D, "--list", S + "/snow_tex.txt", "--out",
                  c.o("snow_tex.osk.tmp"))
            c.publish("snow_tex.osk")
        # the effect models the game starts itself (engine/app/app.c FXM_*): dragon fire breath, its impact and burning
        # ground, blood sprays; and every magic effect's art (--magic-art: hand, projectile, impact, explosion models,
        # engine/app/app_magic.c) (issue #4)
        fx = ["magic/magdragonfire01.nif", "magic/magdragonfrost01.nif", "effects/impacteffects/fxdragonfireimpact.nif", "effects/fxfire01new.nif",
              "effects/impacteffects/bloodsprayimpact01.nif", "effects/impacteffects/bloodsprayalduinimpact.nif",
              "effects/impacteffects/bloodspraylargeimpact01.nif", "effects/bloodspraydecap01.nif"]

        def particle_textures(c):
            c.run(c.t("osk-tex"), "--outdir", S, "--data", D, "--list", c.o("particles_textures_needed.txt"),
                  "--out", c.o("particles_tex.osk.tmp"), *c.th)
            c.publish("particles_tex.osk")

        def models(c):
            # the mesh parts of those models (glow cones, fireball cores, hand glows) and the textures no other pak has
            # ... and of what scripts place (campfires, trophies, critters) as far as no cell has it
            art = c.read_lines(S + "/magic_models.txt") + ["meshes/" + m for m in fx]
            c.write_lines(S + "/magicfx.txt", art + sorted(set(missing(S + "/placed_models.txt", [c.o("meshes.osk")])) - set(art)))
            c.run(c.t("osk-mesh"), "--outdir", M, "--data", D, "--list", S + "/magicfx.txt", "--balls", "--out",
                  M + "/magicfx.osk", *c.th)

        def held(c):
            # what a spell holds in the hand, with all its states (osk/castart.h)
            c.run(c.t("osk-castart"), "--data", D, "--list", S + "/magic_models.txt", "--out", M + "/castart.osk")
        W = self.scratch("effects_worn")

        def worn(c):
            # what scripts make a body's own model do, and the bones their visual effects hang on (osk/bodyfx.h). Alduin's
            # skeleton is on nobody's list of clothes: his death puts it on him
            c.run(c.t("osk-skin"), "--outdir", W, "--data", D, "--list", M + "/worn.txt", "--anims", c.o("anims.osk"), "--out", M + "/worn.osk", *c.th)

        def bodies(c):
            c.write_lines(M + "/bodies.txt", c.read_lines(c.o("actors_meshes_needed.txt")) + c.read_lines(M + "/worn.txt"))
            c.run(c.t("osk-bodyfx"), "--data", D, "--bodies", M + "/bodies.txt", "--variants", c.o("actors_variants.txt"),
                  "--arts", S + "/magic_models.txt", "--out", M + "/bodyfx.osk")

        def magic(c):
            c.write_lines(M + "/worn.txt", ["meshes/actors/dragon/character assets/alduinunderskin.nif"])
            c.run(c.t("osk-particles"), "--data", D, "--out", c.o("particles.osk.tmp"), "--magic-art",
                  S + "/magic_models.txt", "--shader-textures", S + "/shader_tex.txt", "--shader-bakes", S + "/shader_bakes.osk", "--placed", S + "/placed_models.txt", S + "/placed.osk", *[a for m in fx for a in ("--mesh", m)])
            c.publish("particles.osk")
            if not os.path.isfile(c.o("particles_textures_needed.txt")):
                c.echo("osk-particles wrote no texture list")
                raise StageFail(1)
            c.par(particle_textures, models, held, worn, bodies)
            merge_paks(c.o("magicfx.osk.tmp"), [M + "/magicfx.osk", S + "/placed.osk", M + "/castart.osk", M + "/worn.osk", M + "/bodyfx.osk"])
            # ... and of what spells and enchantments lay over bodies and weapons (EFSH)
            c.write_lines(M + "/tex_all.txt", sorted(set(c.read_lines(M + "/textures_referenced.txt")) | set(c.read_lines(S + "/shader_tex.txt")) | set(c.read_lines(W + "/actors_textures_referenced.txt"))))
            c.rmtree(W)
            c.write_lines(M + "/tex_new.txt", missing(M + "/tex_all.txt", [c.o("textures.osk"), c.o("particles_tex.osk")]))
            c.run(c.t("osk-tex"), "--outdir", M, "--data", D, "--list", M + "/tex_new.txt", "--out",
                  M + "/magicfx_tex.osk", *c.th)
            merge_paks(c.o("magicfx_tex.osk.tmp"), [M + "/magicfx_tex.osk", S + "/shader_bakes.osk"])  # ... and their flames (osk/efsh_bake.h)
            c.publish("magicfx.osk")
            c.publish("magicfx_tex.osk")
        self.par(emittance, ground, magic)
        self.rmtree(S)

    def stage_ui(self):
        S, D = self.scratch("ui"), self.data

        def one(name, tool, *args):
            def job(c):
                c.run(c.t(tool), *args)
                c.publish(name)
            return job

        def letters(c):
            # the letters of a language with thousands of them (3 = this one has no need for it)
            rc = c.call([c.t("osk-hud"), "letters", tool_path(D), tool_path(c.o("letters.osk.tmp")), "--lang", c.lang], None)
            if rc == 0:
                c.publish("letters.osk")
            elif rc != 3:
                raise StageFail(rc)
            elif os.path.isfile(c.o("letters.osk")):
                os.remove(c.o("letters.osk"))

        def movies(c):
            # the movies are interface/NAME.swf or interface/exported/NAME.gfx, in the archive or as loose files (those win)
            with open(S + "/bsa_interface.txt", "wb") as f:
                c.run(c.t("osk-bsa"), "list", "--prefix", "interface/", D + "/Skyrim - Interface.bsa",
                      D + "/Update.bsa", stdout=f)
            found = [line.split()[-1].lower() for line in c.read_lines(S + "/bsa_interface.txt") if line.split()]
            loose = os.path.join(D, "Interface")
            if os.path.isdir(loose):
                for dirpath, _, files in os.walk(loose):
                    rel = os.path.relpath(dirpath, D).replace("\\", "/")
                    found += [(rel + "/" + n).lower() for n in files]
            c.write_lines(S + "/movies.txt", found)
            found = set(found)
            jobs = []
            for m in UI_MOVIES:
                mv = next((x for x in (m + ".swf", "exported/" + m + ".gfx", m + ".gfx", "exported/" + m + ".swf")
                           if "interface/" + x in found), "")
                if not mv:
                    c.echo(f"interface movie {m} not found in Skyrim - Interface.bsa")
                    raise StageFail(1)
                # a book's text can switch to the game's other book fonts: bake them at the sizes the pages show them
                fonts = []
                if m == "book":
                    fonts = ["$SkyrimBooks=18,34", "$HandwrittenFont=18,30", "$DaedricFont=18,34", "$DragonFont=18,34",
                             "$DwemerFont=18", "$FalmerFont=18", "$MageScriptFont=18", "$SkyrimBooks_UnreadableFont=18"]
                args = (c.t("osk-hud"), "swf", D, mv, S + "/" + m + ".oswf", *fonts, "--lang", c.lang)
                jobs.append(lambda c, args=args: c.run(*args))
            c.par(*jobs)
            c.run(c.t("osk-oswz"), S, *sorted(glob.glob(glob.escape(S) + "/*.oswf")))
            for m in UI_MOVIES:
                for ext in (".oswf", ".oswz"):
                    replace(S + "/" + m + ext, c.o(m + ext))

        def shown(c):
            # what the menus read from the plugins, and the models only they show (items in the inventory, spells, loading
            # screens), with their textures
            with open(S + "/uirec.txt", "wb") as f:
                c.run(c.t("osk-uirec"), "--lang", c.lang, "--data", D, "--out", c.o("ui_records.osk.tmp"),
                      "--have", ",".join(c.o(p) for p in ("meshes.osk", "actors_static.osk", "actors.osk",
                                                          "actors_npc.osk")),
                      "--missing", S + "/menu_missing.txt", stdout=f)
            c.publish("ui_records.osk")
            for what in ("book", "note"):
                c.write_lines(S + "/" + what + "s.txt", [line[5:] for line in c.read_lines(S + "/uirec.txt") if line.startswith(what + " ")])
            # loading-screen models are posed through their nodes; their skinned parts keep a standing bind pose (issue 4)
            c.write_lines(S + "/screens.txt", [line[7:] for line in c.read_lines(S + "/uirec.txt")
                                               if line.startswith("screen ")])

            def particles(c):
                # particle systems of the models the menus show (the magic menu's spell art)
                c.run(c.t("osk-particles"), "--data", D, "--menu", S + "/menu_missing.txt", "--out",
                      S + "/menu_particles.osk")
                replace(S + "/menu_particles.osk", c.o("menu_particles.osk"))
            c.par(lambda c: c.menu_pak("menu_meshes.osk", "menu_textures.osk", S + "/menu_missing.txt", "--node-pose-list",
                                       S + "/screens.txt", only_new=True),
                  # books and notes as they lie open (the end of their opening animation)
                  lambda c: c.menu_pak("menu_books.osk", "menu_books_tex.osk", S + "/books.txt", "--pose",
                                       "meshes/clutter/books/book01/character assets/skeleton.hkx",
                                       "meshes/clutter/books/book01/animations/bookopen.hkx"),
                  lambda c: c.menu_pak("menu_notes.osk", "menu_notes_tex.osk", S + "/notes.txt", "--pose",
                                       "meshes/clutter/books/note01/character assets/skeleton.hkx",
                                       "meshes/clutter/books/note01/animations/noteopen.hkx"),
                  particles)
        self.write_lines(S + "/lock.txt", ["meshes/interface/lockpicking/lockpick01.nif",
                                           "meshes/interface/lockpicking/lockpicklock01.nif",
                                           "meshes/interface/lockpicking/lockpickshiv01.nif",
                                           "meshes/interface/lockpicking/lockpickskeletonkey01.nif"])
        # the baked HUD, system menus and race menu, and the game's own menu movies (packed: the game reads NAME.oswz
        # first)
        jobs = [one("hud.osk", "osk-hud", "bake", D, self.o("hud.osk.tmp"), "--lang", self.lang),
                one("menus.osk", "osk-hud", "bake-menus", D, self.o("menus.osk.tmp"), "--lang", self.lang),
                one("racemenu.osk", "osk-hud", "bake-racemenu", D, self.o("racemenu.osk.tmp"), "--lang", self.lang),
                letters, movies,
                one("skillsky.osk", "osk-skillsky", "--data", D, "--out", self.o("skillsky.osk.tmp"))]
        if "dawnguard.esm" in os.environ.get("OSKC_PLUGINS", "").lower().split(","):  # the werewolf's and vampire lord's perks have a sky of their own
            jobs.append(one("skillsky_forms.osk", "osk-skillsky", "--data", D, "--dome", "meshes/dlc01/interface/intvampireperkskydome.nif",
                            "--out", self.o("skillsky_forms.osk.tmp")))
        jobs += [one("map.osk", "osk-map", "--lang", self.lang, "--data", D, "--out", self.o("map.osk.tmp")), shown,
                 lambda c: c.menu_pak("menu_lock.osk", "menu_lock_tex.osk", S + "/lock.txt")]
        self.par(*jobs)
        self.rmtree(S)

    def menu_pak(self, meshes, textures, lst, *opts, only_new=False):
        """the models of a menu list and their textures; only_new leaves out the textures the game already has in its
        other texture paks"""
        mo, to = self.o(meshes), self.o(textures)
        d = self.scratch("ui_" + meshes)
        if only_new:
            self.run(self.t("osk-mesh"), "--outdir", d, "--data", self.data, "--variants", self.o("mesh_variants.txt"),
                     "--list", lst, "--out", mo + ".tmp", *opts, *self.th)
            self.write_lines(d + "/tex_new.txt", missing(d + "/textures_referenced.txt", [
                self.o("textures.osk"), self.o("actors_npc_tex.osk"), self.o("actors_static_tex.osk"), self.o("chargen_tex.osk")]))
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
        self.par(lambda c: c.run(W, "--lang", L, "--data", D, "--world", "Tamriel", "--min-x", "0", "--max-x", "11", "--min-y", "-25",
                 "--max-y", "0", "--mesh-pak", self.o("meshes.osk"), "--out", S + "/world_tamriel.osk"),
                 lambda c: c.run(W, "--lang", L, "--data", D, "--world", "WhiterunWorld", "--min-x", "4", "--max-x", "7", "--min-y",
                 "-3", "--max-y", "0", "--mesh-pak", self.o("meshes.osk"), "--out", S + "/world_whiterun.osk"))
        self.run(self.t("osk-occmesh"), "--world", S + "/world_tamriel.osk", "--world", S + "/world_whiterun.osk",
                 "--meshes", self.o("meshes.osk"), "--max-tris", "48", "--out", self.o("occmesh.osk.tmp"))
        self.publish("occmesh.osk")
        self.rmtree(S)

    def stage_pvs(self):
        # the walled cities, each kept when it is done (resumable), then one table
        # Whiterun, Windhelm, Riften, Markarth, Solitude (OSK_PVS_WORLDS overrides: world form ids, comma separated)
        S = self.w + "/pvs"
        os.makedirs(S, exist_ok=True)
        W = [w.strip() for w in os.environ.get("OSK_PVS_WORLDS", "0x1A26F,0x1691D,0x16BB4,0x16D71,0x37EDF").split(",") if w.strip()]
        self.run(self.t("osk-pvs"), "--data", self.out + "/", *[x for w in W for x in ("--world", w)], "--parts", S,
                 "--read", S + "/read", *self.th, "--out", self.o("pvs.osk.tmp"))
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
        # equal; the tail table and atsolid.osk, which record offsets, are made after it
        S = self.scratch("relayout")
        self.run(self.t("osk-pakorder"), "order", "--data", self.out + "/", "--out", S + "/pak_order.txt")

        def one(p):
            def job(c):
                c.run(c.t("osk-pakorder"), "apply", c.o(p), S + "/pak_order.txt", S + "/" + p)
                c.run(c.t("osk-pakorder"), "verify", c.o(p), S + "/" + p)
            return job
        paks = ("world_tamriel.osk", "interiors.osk", "meshes.osk", "textures.osk", "collision.osk")
        self.par(*[one(p) for p in paks])
        self.paks_free()  # (pvs has read them)
        for p in paks:
            replace(S + "/" + p, self.o(p))
        if self.textail_too:  # (else that stage follows)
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


# What each stage waits for: the stages whose files it reads, those that make a file anew it would otherwise replace under
# somebody's hands (world2 the first world's, relayout the big paks), and those Run.must_redo asks about. The others may
# run at the same time. "world:variants" is a part of a stage: Converter.ready says when it is there.
WAITS = {s: set(w.split()) for s, w in {
    "records": "", "scripts": "", "questai": "", "env": "", "world": "", "anims": "", "horses": "", "killmoves": "", "audio": "",
    "film": "", "player": "",
    "werewolf": "anims:anims",
    "tails": "anims horses",
    "actors": "anims:anims",  # (and in it for the records)
    "chargen": "anims:anims",
    "doors": "world:variants",
    "meshes": "records env:sky world actors:bodies player doors",
    "world2": "world doors meshes lodblk",
    "waters": "world world2 meshes",
    "lodblk": "records world",  # (the distant blocks are the same ones in both passes)
    "collision": "records world2",
    "physics": "world2",
    "navmesh": "world2:interiors.osk world2:worlds.osk",
    "wardrobe": "records anims actors player meshes chargen",
    "voices": "records audio",
    "effects": "records anims world2 meshes",
    "ui": "actors meshes world2 chargen",
    "worldmap": "world world2 meshes lodblk",
    "lodsnow": "world world2 meshes collision actors lodblk",
    "occmesh": "world2 meshes",
    "actorlod": "actors player wardrobe",
    "pvs": "world2 meshes lodblk navmesh:navmesh",
    # (pvs still reads the big paks when this starts: stage_relayout)
    "relayout": "world world2 meshes collision actors lodblk waters navmesh wardrobe effects ui worldmap lodsnow occmesh",
    "textail": "relayout",
    "atsolid": "env actors player wardrobe chargen waters meshes lodblk effects ui relayout textail",
}.items()}


def chain(s):
    """seconds from the start of stage s to the end of the longest row of stages behind it"""
    return STAGE_TIME.get(s, 1) + max((chain(x) for x in STAGES if s in {w.split(":")[0] for w in WAITS[x]}), default=0)


# How long the stages take, about (a new Mac, seconds; the others 1), to start the longest rows first.
STAGE_TIME = {"records": 4, "env": 2, "world": 9, "anims": 2, "actors": 3, "doors": 4, "meshes": 6, "world2": 9, "navmesh": 2, "audio": 20,
              "voices": 70, "effects": 10, "ui": 6, "occmesh": 2, "actorlod": 5, "relayout": 9, "textail": 5, "atsolid": 7, "pvs": 100}
RANK = {s: -chain(s) for s in STAGES}


def before(s):
    """the stages that have to be done before s"""
    now = {w.split(":")[0] for w in WAITS[s]}
    return now.union(*map(before, now))


# Who leaves the processor to whom. First what leads to pvs, whose minutes on the graphics card can begin the sooner; last the
# work for every core for minutes that hardly anything waits for.
BEHIND = {s: 10 if s in ("audio", "voices", "film") else 0 if s in before("pvs") | {"pvs"} else 5 for s in STAGES}


class Run:
    """The stages, each in a thread of its own as soon as those in WAITS are settled."""

    def __init__(self, conv, stages, redo, stages_dir, missing_programs, write_manifest, extra_voices, t0):
        self.conv, self.stages, self.redo, self.stages_dir = conv, stages, redo, stages_dir
        self.missing_programs, self.write_manifest, self.extra_voices, self.t0 = missing_programs, write_manifest, extra_voices, t0
        self.settled = set(STAGES) - set(stages)
        self.parts = set()  # "stage:part", those of running stages that are done already
        self.running = set()
        self.ran = set()
        self.started = 0
        self.failed = None  # the first stage that did: (name, log)
        self.cond = threading.Condition()

    @staticmethod
    def must_redo(s, ran):
        """follows from what ran in this run: files that hold offsets or contents of others"""
        if s in ("lodsnow", "textail", "relayout") and ran & {"world", "world2", "meshes", "collision", "actors", "lodblk"}:
            # the tail table and the access-order layout record offsets in the big paks: redo them when one was rewritten
            if s != "lodsnow" or ("meshes" in ran or "lodblk" in ran):
                return True
        return bool(ran & {
            "meshes": {"doors"},  # textures.osk holds what only a door's or a lit thing's own pieces wear
            "worldmap": {"world", "meshes", "lodblk"},  # the map's land is the farthest blocks'
            "wardrobe": {"records", "actors", "player", "meshes", "chargen"},
            "actorlod": {"actors", "player", "wardrobe"},  # people's lower-detail levels are made from their meshes
            # the alpha table records where each mesh is in the paks the game reads it from
            "atsolid": {"env", "actors", "player", "wardrobe", "meshes", "lodblk", "effects", "ui", "relayout"},
            "textail": {"relayout"},
            "waters": {"world", "world2", "meshes"},
        }.get(s, set()))

    def stage(self, s, i):
        """make one stage, or find it made; True = go on"""
        n, out = len(self.stages), self.conv.out
        mark = os.path.join(self.stages_dir, s + ".done")
        outs = stage_outs(s, self.extra_voices)
        if s == "relayout" and "textail" in self.stages:
            outs = []  # (which follows)
        with self.cond:
            redo = self.must_redo(s, self.ran) or "all" in self.redo or s in self.redo
            say(f"@@ STAGE {i} {n} {s} {STAGE_DESC[s]}")
            if os.path.isfile(mark) and stage_format_done(mark) < STAGE_FORMAT.get(s, 1):
                redo = True  # made by an older converter format
            if not redo and os.path.isfile(mark):
                if all(os.path.isfile(os.path.join(out, f)) and os.path.getsize(os.path.join(out, f)) > 0 for f in outs):
                    say(f"@@ SKIP {s}")
                    return True
            # what follows from this one is out of date from now on, also when this run is stopped before its turn
            for x in [s] + [x for x in self.stages if self.must_redo(x, {s})]:
                try:
                    os.remove(os.path.join(self.stages_dir, x + ".done"))
                except OSError:
                    pass
            self.running.add(s)
            t = time.time()
            say(f"== [{int(t - self.t0)}s] {i}/{n} {s}: {STAGE_DESC[s]}")
        log_path = os.path.join(out, "logs", s + ".log")
        rc = 0
        conv = copy.copy(self.conv)
        conv.rank, conv.behind = RANK[s], BEHIND[s]
        conv.ready, conv.wait_stage = lambda part: self.ready(s, part), lambda stage: self.wait(stage)
        if s == "pvs" and (self.ran | self.running) & {"world", "world2", "meshes", "lodblk", "navmesh"}:
            conv.rmtree(conv.w + "/pvs")  # cities of an earlier run, seen in an older world
        conv.paks_free, conv.textail_too = self.paks_free, "textail" not in self.stages
        with open(log_path, "w", encoding="utf-8", errors="replace", newline="\n") as log:
            conv.log = log
            try:
                getattr(conv, "stage_" + s)()
            except StageFail as e:
                rc = e.rc or 1
            except OSError as e:
                log.write(f"convert_all: {e}\n")
                rc = 1
            except Exception:
                log.write(traceback.format_exc())
                rc = 1
            if rc == 0:
                for f in outs:
                    p = os.path.join(out, f)
                    if not (os.path.isfile(p) and os.path.getsize(p) > 0):
                        log.write(f"convert_all: stage {s} finished but {f} is missing\n")
                        rc = 1
        with self.cond:
            if rc != 0:
                if not self.failed:  # (those stopped because of it fail too)
                    self.failed = (s, log_path)
                    self.conv.gate.stop()
                return False
            with open(mark, "w", newline="\n") as f:
                f.write(time.strftime("%Y-%m-%d %H:%M:%S") + "\n")
                f.write(f"format {STAGE_FORMAT.get(s, 1)}\n")
            self.ran.add(s)
            self.write_manifest()
            say(f"@@ DONE {s} {int(time.time() - t)}")
        return True

    def there(self, what):
        return what.split(":")[0] in self.settled or what in self.parts

    def ready(self, s, part):
        with self.cond:
            self.parts.add(s + ":" + part)
            self.cond.notify_all()

    def wait(self, s):
        with self.cond:
            self.cond.wait_for(lambda: self.failed or self.there(s))
            if self.failed:
                raise StageFail(130)

    def one(self, s):
        try:
            with self.cond:
                self.cond.wait_for(lambda: self.failed or all(map(self.there, WAITS[s])))
                if self.failed:
                    return
                self.started += 1
                i = self.started
            if self.stage(s, i):
                with self.cond:
                    self.settled.add(s)
        except BaseException:
            with self.cond:
                self.failed = self.failed or (s, "")
            self.conv.gate.stop()
            traceback.print_exc()
        finally:
            with self.cond:
                self.cond.notify_all()

    def paks_free(self):
        """wait until pvs, if it is to run, has its paks in memory"""
        with self.cond:
            while not (self.failed or "pvs" in self.settled or os.path.isfile(self.conv.w + "/pvs/read")):
                self.cond.wait(0.2)
            if self.failed:
                raise StageFail(130)

    def all(self):
        try:
            os.remove(self.conv.w + "/pvs/read")  # (of a run that was stopped)
        except OSError:
            pass
        threads = [threading.Thread(target=self.one, args=(s,), daemon=True) for s in self.stages]
        for t in threads:
            t.start()
        try:
            for t in threads:
                while t.is_alive():
                    t.join(0.5)  # (without a limit Windows doesn't let Ctrl+C through)
        except KeyboardInterrupt:
            self.conv.gate.stop()
            raise
        if not self.failed:
            return True
        s, log_path = self.failed
        print(f"convert_all: stage '{s}' failed. Last lines of {log_path}:", file=sys.stderr)
        try:
            with open(log_path, encoding="utf-8", errors="replace") as f:
                sys.stderr.write("".join(f.readlines()[-25:]))
        except OSError:
            pass
        blocked = sorted(self.conv.blocked | set(self.missing_programs()))
        if blocked:
            print("\nconvert_all: " + blocked_text(blocked), file=sys.stderr)
        sys.stderr.flush()
        say(f"@@ FAIL {s} {log_path}", "@@ END fail")
        return False


# ------------------------------------------------------------------------------------------------------------- main
def say(*lines):
    sys.stdout.write("".join(line + "\n" for line in lines))  # (in one piece: several threads speak)
    sys.stdout.flush()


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


# The game's own plugins after Update.esm, in load order: what each is called, and its archive.
DLCS = (("Dawnguard.esm", "Dawnguard", "Dawnguard.bsa"), ("HearthFires.esm", "Hearthfire", "HearthFires.bsa"),
        ("Dragonborn.esm", "Dragonborn", "Dragonborn.bsa"))
# Survival Mode comes free with the Special Edition, as a plugin with an archive that builds on all the others.
SURVIVAL = ("ccQDRSSE001-SurvivalMode.esl", "Survival Mode", "ccQDRSSE001-SurvivalMode.bsa")


def dlcs_there(data):
    """the DLCs whose plugin and archive are both in the Data folder: [(plugin, name)]; the Special Edition has no archives for them.
    After them its Survival Mode."""
    have = {n.lower(): n for n in os.listdir(data)}
    se = special_edition(data)
    there = [(have[esm.lower()], name) for esm, name, bsa in DLCS if esm.lower() in have and (se or bsa.lower() in have)]
    if se and len(there) == len(DLCS) and SURVIVAL[0].lower() in have and SURVIVAL[2].lower() in have:
        there.append((have[SURVIVAL[0].lower()], SURVIVAL[1]))
    return there


@functools.lru_cache(maxsize=8)
def archive_names(path, _size, _changed):
    """the files in an archive of the Special Edition (version 105), as folder\\name; the contents are tools/oskc/bsa.cpp's affair"""
    with open(path, "rb") as f:
        head = f.read(36)
        magic, version, at, _, folders, files, _, names_size, _ = struct.unpack("<4s8I", head)
        if magic != b"BSA\0" or version != 105 or folders > 1 << 20 or files > 1 << 24:
            return []
        f.seek(at)
        counts = [struct.unpack_from("<8xI", f.read(24))[0] for _ in range(folders)]
        out = []
        for n in counts:
            out += [f.read(f.read(1)[0]).rstrip(b"\0")] * n
            f.seek(16 * n, 1)
        names = f.read(names_size).split(b"\0")
    return [(d + b"\\" + n).decode("cp1252", "replace").lower() for d, n in zip(out, names)]


def string_tables(data):
    """{language in small letters: its name} of the string tables of this copy: in the "Strings" folder, or in the Special Edition's
    interface archive, which has all of them whatever language was installed"""
    try:
        names = sorted(os.listdir(strings_dir(data)))
    except OSError:
        names = []
    if special_edition(data):
        for a in ("Skyrim - Interface.bsa", "Skyrim - Patch.bsa"):
            path = os.path.join(data, a)
            try:
                st = os.stat(path)
                names += [n[8:] for n in archive_names(path, st.st_size, st.st_mtime_ns) if n.startswith("strings\\")]
            except (OSError, struct.error, IndexError):
                pass
    return {m.group(1).lower(): m.group(1) for m in (re.fullmatch(r"skyrim_(\w+)\.strings", n, re.I) for n in names) if m}


def has_strings(data, lang):
    return lang.lower() in string_tables(data)


def voice_language(data):
    """The language the Special Edition was installed in: that of its voices ("Skyrim - Voices_de0.bsa"), or "" """
    codes = {"en": "English", "de": "German", "fr": "French", "it": "Italian", "es": "Spanish", "pl": "Polish", "ru": "Russian", "ja": "Japanese"}
    here = {m.group(1) for m in (re.fullmatch(r"skyrim - voices_([a-z]+)\d*\.bsa", n.lower()) for n in os.listdir(data)) if m}
    return next((v for k, v in codes.items() if k in here and (k != "en" or len(here) == 1)), "")


def found_languages(data):
    """The languages of this copy of the game: those it was sold in first, then others (players' translations have their own names)"""
    here = string_tables(data)
    known = [x for x in LANGUAGES if x.lower() in here]
    if special_edition(data):  # its voices' language before the others
        known.sort(key=lambda x: x != voice_language(data))
    return known + [v.capitalize() for k, v in sorted(here.items()) if k not in {x.lower() for x in LANGUAGES}]


def thousands_of_letters(data, lang):
    """Is the text Chinese or Japanese (UTF-8)? Translations made by players often sit in the English files."""
    target = f"skyrim_{lang}.strings".lower()
    if special_edition(data) and lang.lower() in ("chinese", "japanese"):
        return True
    try:
        folder = os.path.join(data, "Strings")
        name = next(n for n in os.listdir(folder) if n.lower() == target)
        with open(os.path.join(folder, name), "rb") as f:
            text = f.read()
    except (OSError, StopIteration):
        return False
    return len(re.findall(rb"[\xe3-\xe9][\x80-\xbf][\x80-\xbf]", text)) >= 1000


def done_marks(stages_dir):
    return glob.glob(os.path.join(glob.escape(stages_dir), "*.done"))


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
         "skip": "", "list": False, "dlc": "auto"}
    i = 0
    takes = {"--data": "data", "--out": "out", "--bin": "bin", "--lang": "lang", "--threads": "threads",
             "--redo": "redo", "--only": "only", "--skip": "skip", "--dlc": "dlc"}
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
    se = special_edition(data)
    for f in needed_game_files(data):
        if not os.path.isfile(os.path.join(data, f)):
            die(f'"{data}" has no "{f}". OpenSK-Vita needs Skyrim (2011) or Skyrim Special Edition with its original archives.')
    # Select the localized text tables before doing any expensive conversion. Skyrim's English and German archives may
    # coexist; allow an explicit choice in that case.
    lang = a["lang"]
    if not lang:
        found = [x for x in LANGUAGES if has_strings(data, x)]
        if se and voice_language(data) in found:  # every copy has all the texts
            found = [voice_language(data)]
        if not found:
            die(f"no Skyrim string table of a known language found in {data}/Strings; specify --lang LANGUAGE")
        if len(found) > 1 and found[0] != "English":
            die(f"{', '.join(found)} strings found in {data}/Strings; choose one with --lang LANGUAGE")
        lang = found[0]
        if len(found) > 1:
            print(f"convert_all: {' and '.join(found)} strings found; using English (pass --lang {found[1]} to select "
                  f"{found[1]})", file=sys.stderr, flush=True)
    if a["dlc"] not in ("auto", "none"):
        die("--dlc takes auto or none")
    dlcs = dlcs_there(data) if a["dlc"] == "auto" else []
    plugins = ["Skyrim.esm", "Update.esm"] + [esm for esm, _ in dlcs]
    # every converter reads this one (tools/oskc/plugin_list.h); without a DLC they are left at their defaults
    if dlcs:
        os.environ["OSKC_PLUGINS"] = ",".join(plugins)
    else:
        os.environ.pop("OSKC_PLUGINS", None)
    if not has_voices(data):  # osk-audio --lang opens the neutral archive and the chosen language's
        voices = "Skyrim - Voices_en0.bsa" if se else "Skyrim - Voices.bsa"
        die(f'"{data}" has no "{voices}". OpenSK-Vita needs Skyrim (2011) or Skyrim Special Edition with its original archives.')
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
    # ... and so do other plugins: nearly every file holds records or models of all of them
    try:
        with open(os.path.join(stages_dir, "plugins")) as f:
            previous_plugins = f.read().strip()
    except OSError:
        previous_plugins = "Skyrim.esm,Update.esm"
    changed = []
    if previous_lang.lower() != lang_mark.lower():
        changed.append(f"language changed from {previous_lang} to {lang_mark}")
    try:
        with open(os.path.join(stages_dir, "edition")) as f:
            previous_edition = f.read().strip()
    except OSError:
        previous_edition = "2011"
    if previous_edition != edition(data):
        changed.append(f"Skyrim's edition changed from {previous_edition} to {edition(data)}" if any(done_marks(stages_dir)) else "")
    if previous_plugins.lower() != ",".join(plugins).lower():
        changed.append("the DLCs changed" if any(done_marks(stages_dir)) else "")
    if changed:
        if any(changed):
            say(f"convert_all: {' and '.join(x for x in changed if x)}; completed stages will be rebuilt")
        for s in STAGES:
            try:
                os.remove(os.path.join(stages_dir, s + ".done"))
            except OSError:
                pass
        try:
            os.remove(os.path.join(out, "opensk_manifest.txt"))
        except OSError:
            pass
    for name, text in (("language", lang_mark), ("plugins", ",".join(plugins)), ("edition", edition(data))):
        with open(os.path.join(stages_dir, name + ".tmp"), "w", newline="\n") as f:
            f.write(text + "\n")
        replace(os.path.join(stages_dir, name + ".tmp"), os.path.join(stages_dir, name))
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
            # only some languages have the first, only the DLCs the others
            for stage, f in (("ui", "letters.osk"), ("ui", "skillsky_forms.osk"), ("voices", "voices_dlc.osk")):
                if s == stage and os.path.isfile(os.path.join(out, f)):
                    files[f] = os.path.getsize(os.path.join(out, f))
        tmp = os.path.join(out, "opensk_manifest.txt.tmp")
        with open(tmp, "w", newline="\n") as m:
            m.write("# OpenSK-Vita converted data. Derived from your copy of Skyrim: for your own use, never share it.\n")
            m.write("made " + time.strftime("%Y-%m-%d %H:%M:%S") + "\n")
            m.write("converters " + converters_id + "\n")
            m.write(f"skyrim_esm_bytes {esm_bytes}\n")
            for esm, _ in dlcs:
                m.write(f"plugin {esm} {os.path.getsize(os.path.join(data, esm))}\n")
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
    say(f"convert_all: Skyrim data  {data}{' (Special Edition)' if se else ''}", f"convert_all: output       {out}", f"convert_all: language     {lang}",
        f"convert_all: DLCs         {', '.join(name for _, name in dlcs) or 'none'}",
        f"convert_all: converters   {bin_dir}", f"convert_all: ffmpeg       {ffmpeg or '(not found)'}", f"@@ BEGIN {n}")
    run = Run(conv, [s for s in STAGES if want_stage(s)], redo, stages_dir, missing_programs, write_manifest, a["extra_voices"], t0)
    if not run.all():
        return 1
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
