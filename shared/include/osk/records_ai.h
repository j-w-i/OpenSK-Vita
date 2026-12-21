/* Quest AI tables: AI package procedures, alias / scene / NPC package lists, trigger volumes, door teleports and the
 * references AI packages walk to. PROPOSED contract v1 (records v1.6 "AI"; owner T-QUEST, 2026-12-09).
 *
 * Pak: quest_ai.osk (written by osk-questai, NOT part of records.osk so the shared records pipeline is untouched).
 * Missing pak or table = the feature is off (the quest module falls back to the Q2/Q3 behaviour). Same OSKR table
 * layout as osk/records.h: key = osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0), sorted u32 keys,
 * fixed rows, u32 lists. Little-endian, C11/C++17, used in place.
 *
 *   'PKAI' key PACK   OskRecPkai: schedule, conditions, the procedure leaves of the (template-resolved) procedure tree
 *                     with their data inputs resolved (instance value, else the template chain's default)
 *   'AICN' pool       OskRecCond[count] (osk/records_dialogue.h layout) for PKAI conditions (keys_offset = 0)
 *   'QAPK' key QUST   list of 2 u32 {alias id, PACK}: alias package lists (ALPC), alias order then ALPC order
 *   'SCAP' key SCEN   list of 2 u32 {action index (INAM), PACK}: package actions' package lists (PNAM)
 *   'NPKG' key NPC_   list of 1 u32 PACK: the NPC's own packages (PKID after the TPLT "use AI packages" chain, then
 *                     the DPLT default package list), priority order
 *   'TRIG' key REFR   OskRecTrig: trigger volume (XPRM primitive) of a reference whose base or reference has scripts
 *   'DOOR' key REFR   OskRecDoor: every XTEL door teleport (both sides are rows)
 *   'DNAV' key REFR   OskRecDoorNav: which walkable region is on either side of a teleport door [optional]
 *   'RGNR' key region list of 1 u32: the regions one can get to from it on foot, drops included [optional]
 *   'RGNP' key CELL / WRLD  OskRecRegionMap: where the regions are, of spaces that have several [optional]
 *   'AREF' key REFR   OskRecAiRef: references the AI walks to (package inputs, XLKR chains of actors and of those refs,
 *                     idle markers, furniture), with their linked refs
 *   'HRSE' key NPC_   u32 RACE: actor bases that are horses (mounts for "ride horse if possible" packages)
 *   'SMHR' key QUST   f32: hours before the story manager starts the quest again (SMQN RNAM) [T-QUEST8, optional]
 *   'RAKW' key RACE   list of 1 u32 KYWD: the race's keywords [T-QUEST8, optional]
 *   'QAFC' key QUST   list of 2 u32 {alias id, FACT}: alias factions (ALFC): the filled reference is a member (rank 0)
 *                     while the quest runs (MQ102A Hadvar -> the MQ102 chatter trigger faction)
 *   'IDLC' key IDLE   u64 clip key (2 u32, lo then hi) [T-INTROVIS, optional]: osk_path_key of
 *                     "meshes/actors/character/animations/<ENAM without its 'Idle' prefix>.hkx" (lower-cased by the key):
 *                     the clip an Actor.PlayIdle(idle) plays (IdleCartPrisonerAIdle -> cartprisoneraidle.hkx). The engine
 *                     uses it only when the key is in the mounted anims pak.
 */
#ifndef OSK_RECORDS_AI_H
#define OSK_RECORDS_AI_H

#include <osk/records_dialogue.h>

#define OSK_QUEST_AI_VERSION 1u /* 'PKAI' table header .version is OSK_RECORDS_VERSION; this is the contract */

/* Procedure types (PNAM of a "Procedure" branch). */
enum {
    OSK_AIPROC_NONE = 0, OSK_AIPROC_TRAVEL, OSK_AIPROC_ESCORT, OSK_AIPROC_FOLLOW, OSK_AIPROC_FOLLOW_TO,
    OSK_AIPROC_PATROL, OSK_AIPROC_WANDER, OSK_AIPROC_SANDBOX, OSK_AIPROC_SIT, OSK_AIPROC_SLEEP, OSK_AIPROC_EAT,
    OSK_AIPROC_USE_IDLE_MARKER, OSK_AIPROC_ACTIVATE, OSK_AIPROC_ACQUIRE, OSK_AIPROC_HOLD_POSITION, OSK_AIPROC_WAIT,
    OSK_AIPROC_GUARD, OSK_AIPROC_FORCE_GREET, OSK_AIPROC_SAY, OSK_AIPROC_USE_WEAPON, OSK_AIPROC_USE_MAGIC,
    OSK_AIPROC_SHOUT, OSK_AIPROC_FLEE, OSK_AIPROC_FIND, OSK_AIPROC_KEEP_EYE_ON, OSK_AIPROC_LOCK_DOORS,
    OSK_AIPROC_UNLOCK_DOORS, OSK_AIPROC_ORBIT, OSK_AIPROC_HOVER, OSK_AIPROC_FLIGHT_GRAB, OSK_AIPROC_DIALOGUE_ACTIVATE,
    OSK_AIPROC_OTHER, OSK_AIPROC_COUNT
};

/* Branch type of the leaf's parent ("Procedure" leaves directly under the root have OSK_AIBR_ROOT). */
enum { OSK_AIBR_ROOT = 0, OSK_AIBR_SEQUENCE = 1, OSK_AIBR_STACKED = 2, OSK_AIBR_SIMULTANEOUS = 3, OSK_AIBR_RANDOM = 4 };

/* Data input kinds (ANAM of the data input values) */
enum {
    OSK_AIIN_NONE = 0, OSK_AIIN_BOOL = 1, OSK_AIIN_FLOAT = 2, OSK_AIIN_INT = 3, OSK_AIIN_LOCATION = 4,
    OSK_AIIN_SINGLE_REF = 5, OSK_AIIN_TARGET_SELECTOR = 6, OSK_AIIN_OBJECT_LIST = 7, OSK_AIIN_TOPIC = 8
};
/* PTDA target types (SingleRef / TargetSelector) */
enum { OSK_AITGT_REF = 0, OSK_AITGT_OBJECT_ID = 1, OSK_AITGT_OBJECT_TYPE = 2, OSK_AITGT_LINKED_REF = 3,
       OSK_AITGT_ALIAS = 4, OSK_AITGT_SELF = 6 };

/* One resolved data input. kind = OSK_AIIN_*:
 *   BOOL / INT     a = value
 *   FLOAT          a = f32 bits
 *   LOCATION       sub = PLDT type (osk/packages.h OSK_PLOC_*), a = form (refs/cells/objects resolved) or raw value
 *                  (alias id, keyword form for "near linked ref", object type), b = radius (s32)
 *   SINGLE_REF / TARGET_SELECTOR   sub = PTDA type (OSK_AITGT_*), a = form / alias id / keyword (linked ref) /
 *                  object type, b = count or distance (PTDA @8)
 *   OBJECT_LIST    a = CNAM f32 bits (count / radius as stored)
 *   TOPIC          sub = PDTO type (0 topic form, 1 subtype), a = DIAL form or subtype fourcc */
typedef struct OskRecPkaiInput {
    u8 kind, sub;
    u8 index;          /* UNAM data input index: package data conditions name their input by it */
    u8 role;           /* OSK_AIIN_ROLE_*: extra inputs of a force greet (T-QUEST8; 0 in older files) */
    u32 a;
    s32 b;
    u32 c;
} OskRecPkaiInput;     /* 4 u32 */
/* Force greet leaves carry two more inputs: where the NPC waits, and where the player has to be for the greeting. */
enum { OSK_AIIN_ROLE_NONE = 0, OSK_AIIN_ROLE_WAIT = 1, OSK_AIIN_ROLE_TRIGGER = 2 };
/* OskRecCond.str of an 'AICN' condition: offset into 'AIST' (strings of the package conditions, T-QUEST8) | OSK_AI_STR */
#define OSK_AI_STR 0x80000000u

enum { /* leaf flags (procedure FNAM, low byte) */
    OSK_AILEAF_F_SUCCESS_COMPLETES = 0x01
};
typedef struct OskRecPkaiLeaf {
    u8 proc;           /* OSK_AIPROC_* */
    u8 branch;         /* OSK_AIBR_* of the parent branch */
    u8 depth;          /* tree depth (root children = 1) */
    u8 flags;          /* OSK_AILEAF_F_* */
    OskRecCondRef cond;/* conditions (CITC) of the leaf and of its enclosing branches, 'AICN' */
    u32 input_first;   /* entry index in the package's inputs list (relative) */
    u32 input_count;   /* inputs of this procedure, PKC2 order */
} OskRecPkaiLeaf;      /* 5 u32 */

enum { /* OskRecPkai.flags */
    OSK_PKAI_F_QUEST = 1u << 0,        /* QNAM owner quest */
    OSK_PKAI_F_TEMPLATE = 1u << 1,     /* procedure tree from the PKCU template chain */
    OSK_PKAI_F_HAS_FRAGMENTS = 1u << 2,/* VMAD package fragments (begin/end/change) */
    OSK_PKAI_F_IS_TEMPLATE = 1u << 3,  /* PKDT type 19: the record is itself a template */
    OSK_PKAI_F_UNARMED = 1u << 5,      /* PKDT bit 27 ("no combat alert"; the name is a mistake: unused, see pkdt_flags) */
    OSK_PKAI_F_RIDE_HORSE = 1u << 4    /* "Ride Horse if Possible?" input true (PKAI v1 tables built before: never set) */
};
typedef struct OskRecPkai {
    u8 proc;           /* procedure of the first leaf (summary) */
    u8 speed;          /* PKDT @6: 0 walk, 1 jog, 2 run, 3 fast walk */
    u8 type;           /* PKDT @4 */
    u8 flags;          /* OSK_PKAI_F_* */
    s8 month, day_of_week; /* PSDT (see osk/packages.h OskRecPackage) */
    u8 date;
    s8 hour, minute;
    u8 pad[3];
    s32 duration;      /* PSDT minutes */
    u32 pkdt_flags;    /* PKDT @0 general flags (0x4 must complete, 0x100000 ignore combat, 0x200000 weapons unequipped,
                          0x800000 weapon drawn, ...) */
    u32 quest;         /* QNAM */
    u32 root_template; /* package whose procedure tree is used (self when it has its own) */
    OskRecCondRef cond;/* package conditions (CTDA before the data inputs), 'AICN' */
    OskRecList leaves; /* OskRecPkaiLeaf (5 u32), tree order (depth first) */
    OskRecList inputs; /* OskRecPkaiInput (4 u32): the procedures' own, then those only conditions use */
} OskRecPkai;          /* 52 B */

/* ---------------- TRIG ---------------- */
enum { OSK_TRIG_BOX = 1, OSK_TRIG_SPHERE = 2, OSK_TRIG_PORTAL_BOX = 3, OSK_TRIG_PLANE = 4 };
enum {
    OSK_TRIG_F_REF_SCRIPT = 1u << 0,   /* the reference has VMAD scripts */
    OSK_TRIG_F_BASE_SCRIPT = 1u << 1,  /* the base object has VMAD scripts */
    OSK_TRIG_F_INITIALLY_DISABLED = 1u << 2
};
typedef struct OskRecTrig {
    u32 base;          /* NAME (usually ACTI) */
    u32 world, cell;   /* exterior world (cell 0) or interior cell (world 0) */
    u32 flags;         /* OSK_TRIG_F_* | shape << 16 (OSK_TRIG_*) */
    f32 pos[3];
    f32 half[3];       /* XPRM bounds (half extents) * XSCL */
    f32 rot[9];        /* object -> world rotation R, row-major (osk-world convention: R = Rx(-rx) Ry(-ry) Rz(-rz));
                          a world point p is inside when |R^T (p - pos)| <= half on every axis (sphere: |.| <= half[0]) */
    u32 enable_parent; /* XESP ref (0 = none) */
    u32 enable_flags;  /* XESP flags (0x1 opposite of parent) */
} OskRecTrig;          /* 84 B */

/* ---------------- ACTV (T-QUEST8) ----------------
 * Base forms the player can activate and that do something for scripts: named activators (ACTI), furniture (FURN) and
 * talking activators (TACT: a shrine, the Night Mother, a speaking door). */
typedef struct OskRecActv {
    u32 kind;          /* record type (FourCC) */
    u32 name;          /* FULL, offset in 'AIST' (0 = none) */
    u32 verb;          /* ACTI RNAM ("Pull", "Pray at"), offset in 'AIST' (0 = none: "Activate") */
    u32 voice;         /* TACT VNAM: voice type */
} OskRecActv;          /* 16 B */

/* ---------------- DEST (T-QUEST8) ----------------
 * Base forms that break (DEST): stages as the health goes down. Health and stages in the record's order. */
#define OSK_DEST_STAGES 8
enum { OSK_DESTF_CAP = 1, OSK_DESTF_DISABLE = 2, OSK_DESTF_DESTROY = 4, OSK_DESTF_NO_EXTERNAL = 8 };
typedef struct OskRecDest {
    s32 health;
    u32 n;
    struct {
        u8 pct;        /* reached when the health is at or below this percentage */
        u8 index;      /* the stage's number (OnDestructionStageChanged) */
        u8 flags;      /* OSK_DESTF_* */
        u8 pad;
        s32 dps;       /* damage a second to itself while in this stage */
    } stage[OSK_DEST_STAGES];
} OskRecDest;          /* 72 B */

/* ---------------- DOOR ---------------- */
typedef struct OskRecDoor {
    u32 world, cell;   /* this door's space (exterior world / interior cell) */
    f32 pos[3];        /* door reference position */
    u32 dest_door;     /* XTEL door */
    u32 dest_world, dest_cell; /* the destination door's space */
    f32 dest_pos[3];   /* XTEL teleport marker (where travellers appear) */
    f32 dest_rot_z;
    u32 flags;         /* XTEL flags | 0x100 locked (XLOC present) */
} OskRecDoor;          /* 52 B */

/* ---------------- KEEP: interiors somebody owns or looks after ----------------
 * CELL's lock list (XILL): when the last of these people walks out, the doors of the place are locked behind them, and
 * whoever is none of the owner's is asked to leave first. */
enum { OSK_KEEP_F_PUBLIC = 0x20u /* CELL DATA: anybody may be here at any hour */ };
typedef struct OskRecKeep {
    OskRecList who;    /* NPC_ (1 u32) */
    u32 flags;         /* CELL DATA */
} OskRecKeep;          /* 12 B */

/* ---------------- DNAV, RGNR, RGNP (issue #21: quest marker routes) ----------------
 * A region is a connected piece of a space's navmesh. Ledges one can only drop from join two regions one way, so that
 * the way out at the end of a dungeon is no way in. A space whose doors all stand on one region has region 0
 * throughout: everything in it can be reached from everywhere in it. Region ids are unique over all spaces. */
enum {
    OSK_DNAV_F_NO_NAVMESH = 1u << 0 /* no navmesh leads up to this door (REFR without XNDP): people only come out of it */
};
typedef struct OskRecDoorNav {
    u16 stand;         /* region in front of this door */
    u16 arrive;        /* region its travellers come out on, in the destination's space */
    u32 flags;         /* OSK_DNAV_F_* */
} OskRecDoorNav;       /* 8 B */
typedef struct OskRecRegionPoint {
    s16 pos[3];        /* units of OSK_REGION_UNIT */
    u16 region;
} OskRecRegionPoint;   /* 8 B */
#define OSK_REGION_UNIT 8.f
typedef struct OskRecRegionMap {
    OskRecList points; /* OskRecRegionPoint (2 u32 each): spots on the space's regions, by x. Worlds: round the small regions */
    u32 main;          /* the region of whatever lies farther than OSK_REGION_NEAR from every point; 0 = the nearest's */
} OskRecRegionMap;     /* 12 B */
#define OSK_REGION_NEAR 512.f

/* ---------------- AREF ---------------- */
enum {
    OSK_AREF_F_ACTOR = 1u << 0, OSK_AREF_F_IDLE_MARKER = 1u << 1, OSK_AREF_F_FURNITURE = 1u << 2,
    OSK_AREF_F_DOOR = 1u << 3, OSK_AREF_F_PERSISTENT = 1u << 4, OSK_AREF_F_INITIALLY_DISABLED = 1u << 5
};
typedef struct OskRecAiRef {
    u32 base;
    u32 world, cell;
    f32 pos[3];
    f32 rot_z;         /* heading (radians) */
    u32 flags;         /* OSK_AREF_F_* */
    f32 param;         /* idle marker: IDLT idle timer seconds; otherwise 0 */
    OskRecList linked; /* 2 u32: keyword (0 = none), ref (XLKR) */
} OskRecAiRef;         /* 44 B */

#if defined(__cplusplus)
static_assert(sizeof(OskRecPkaiInput) == 16, "OskRecPkaiInput");
static_assert(sizeof(OskRecPkaiLeaf) == 20, "OskRecPkaiLeaf");
static_assert(sizeof(OskRecPkai) == 52, "OskRecPkai");
static_assert(sizeof(OskRecTrig) == 84, "OskRecTrig");
static_assert(sizeof(OskRecDoor) == 52, "OskRecDoor");
static_assert(sizeof(OskRecKeep) == 12, "OskRecKeep");
static_assert(sizeof(OskRecDoorNav) == 8 && sizeof(OskRecRegionPoint) == 8 && sizeof(OskRecRegionMap) == 12, "regions");
static_assert(sizeof(OskRecAiRef) == 44, "OskRecAiRef");
#else
OSK_STATIC_ASSERT(sizeof(OskRecPkaiInput) == 16, "OskRecPkaiInput");
OSK_STATIC_ASSERT(sizeof(OskRecPkaiLeaf) == 20, "OskRecPkaiLeaf");
OSK_STATIC_ASSERT(sizeof(OskRecPkai) == 52, "OskRecPkai");
OSK_STATIC_ASSERT(sizeof(OskRecTrig) == 84, "OskRecTrig");
OSK_STATIC_ASSERT(sizeof(OskRecDoor) == 52, "OskRecDoor");
OSK_STATIC_ASSERT(sizeof(OskRecKeep) == 12, "OskRecKeep");
OSK_STATIC_ASSERT(sizeof(OskRecDoorNav) == 8 && sizeof(OskRecRegionPoint) == 8 && sizeof(OskRecRegionMap) == 12, "regions");
OSK_STATIC_ASSERT(sizeof(OskRecAiRef) == 44, "OskRecAiRef");
#endif

#endif
