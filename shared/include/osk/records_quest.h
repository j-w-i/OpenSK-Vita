/* Quest-side record tables in records.osk (OSKR, see records.h). contract v1 (records v1.3; owner Agent Q1, adopted 2026-12-08).
 * Same table layout as records.h: key = osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, fourcc, 0),
 * sorted u32 form-id keys + fixed rows + u32 lists. Strings are offsets into 'STRP' unless noted.
 *
 *   'QUST' OskRecQust        every winning QUST: DNAM, stages + journal log entries, objectives + targets,
 *                            aliases (definition + statically resolved fill), quest globals (QTGL)
 *   'GLOB' OskRecGlob        global variables (FNAM type, FLTV value, constant flag)
 *   'REFL' OskRecRefLoc      script-relevant references: persistent REFR/ACHR, every ACHR, every REFR with VMAD,
 *                            refs used by quest aliases / location data, shout triggers (T-QUEST7), every REFR whose
 *                            base ACTI has a script (issue #9, OSK_REFL_BASE_SCRIPT). Placement, base, enable parent, linked
 *                            refs (XLKR), persistent location (XLCN).
 *   'LCTN' OskRecLctn        locations: name, parent, keywords, location-ref-type refs (LCSR/ACSR),
 *                            unique actors (LCUN/ACUN), world location marker
 *   'XLOC' OskRecExtCellLoc  T-QUEST7: exterior cells that have a location (CELL XLCN), every world in full, sorted by
 *                            (world, grid y, grid x); key = row index. osk_quest_exterior_location() searches it.
 *   'XAPR' OskRecXapr        T-QUEST7: activate parents, turned round: key = parent ref, list = the scripted refs that
 *                            are activated when it is (lever -> gate, button -> puzzle piece, coffin -> draugr).
 *   'XLRT' OskRecRefType     location ref types that only the reference itself names (REFR/ACHR XLRT), not the list of a
 *                            location: the centres of the roadside encounters. Key = LCRT; optional (records.osk v14).
 *   'XATR' u32                key = REFR/ACHR, the reference whose machinery carries it (engine/world/world_prop.h,
 *                            osk_world_prop_set_attached); optional (records.osk v32).
 * Little-endian, C11/C++17, used in place. */
#ifndef OSK_RECORDS_QUEST_H
#define OSK_RECORDS_QUEST_H

#include <osk/records.h>

typedef struct OskRecRefType { OskRecList refs; } OskRecRefType; /* 1 u32: the references */

/* ---------------- QUST ---------------- */
enum {
    OSK_QUST_F_START_GAME_ENABLED = 0x0001, /* DNAM flags (Skyrim) */
    OSK_QUST_F_ALLOW_REPEATED_STAGES = 0x0008,
    OSK_QUST_F_RUN_ONCE = 0x0100,
    OSK_QUST_F_EXCLUDE_DIALOGUE_EXPORT = 0x0200,
    OSK_QUST_F_WARN_ALIAS_FILL = 0x0400
};
enum { /* stage INDX flags */
    OSK_QSTAGE_F_START_UP = 0x02,
    OSK_QSTAGE_F_SHUT_DOWN = 0x04,
    OSK_QSTAGE_F_KEEP_INSTANCE = 0x08
};
enum { /* log entry QSDT flags */
    OSK_QLOG_F_COMPLETE_QUEST = 0x01,
    OSK_QLOG_F_FAIL_QUEST = 0x02
};

/* Per-quest list entry layouts (all u32). first/count fields are entry indices relative to THIS quest's list. */
typedef struct OskRecQuestStage {
    u32 index;          /* INDX @0 (u16) */
    u32 flags;          /* INDX @2 (u8) OSK_QSTAGE_F_* */
    u32 log_first;      /* first entry in OskRecQust.logs (relative) */
    u32 log_count;
} OskRecQuestStage;     /* 4 u32 */

typedef struct OskRecQuestLog {
    u32 stage;          /* owning stage index */
    u32 flags;          /* QSDT OSK_QLOG_F_* */
    u32 text;           /* CNAM journal text, offset into 'STRL' (0 = none) */
    u32 next_quest;     /* NAM0 */
} OskRecQuestLog;       /* 4 u32 */

typedef struct OskRecQuestObjective {
    u32 index;          /* QOBJ (u16) */
    u32 flags;          /* FNAM: 0x1 ORed with previous */
    OskRecStr text;     /* NNAM display text (may contain <Alias=Name> tokens) */
    u32 target_first;   /* relative entry in OskRecQust.targets */
    u32 target_count;
    u32 pad[3];
} OskRecQuestObjective; /* 8 u32 */

typedef struct OskRecQuestTarget {
    s32 alias;          /* QSTA @0: reference alias id */
    u32 flags;          /* QSTA @4: 0x1 the compass marker ignores locks */
} OskRecQuestTarget;    /* 2 u32 */

enum { OSK_QALIAS_REF = 0, OSK_QALIAS_LOC = 1 };
enum { /* how the alias is filled (as seen by the converter) */
    OSK_QFILL_CONDITIONS = 0,   /* "find matching reference/location" or none: runtime only */
    OSK_QFILL_FORCED_REF = 1,   /* ALFR specific reference */
    OSK_QFILL_UNIQUE_ACTOR = 2, /* ALUA: the single ACHR of that NPC_ */
    OSK_QFILL_LOC_ALIAS_REF = 3,/* ALFA location alias + ALRT location ref type */
    OSK_QFILL_EXTERNAL = 4,     /* ALEQ quest + ALEA alias */
    OSK_QFILL_CREATED = 5,      /* ALCO created reference (runtime PlaceAtMe) */
    OSK_QFILL_SPECIFIC_LOC = 6, /* location alias ALFL */
    OSK_QFILL_FROM_EVENT = 7,   /* ALFE/ALFD story manager event data */
    OSK_QFILL_LOC_OF_ALIAS = 8, /* location alias: location of a reference alias (ALFA) */
    OSK_QFILL_COUNT
};
enum { /* alias FNAM flags (subset) */
    OSK_QALIAS_F_OPTIONAL = 0x0002,
    OSK_QALIAS_F_QUEST_OBJECT = 0x0004,
    OSK_QALIAS_F_ALLOW_REUSE = 0x0008,
    OSK_QALIAS_F_ESSENTIAL = 0x0040,
    OSK_QALIAS_F_ALLOW_DISABLED = 0x0080,
    OSK_QALIAS_F_INITIALLY_DISABLED = 0x8000,
    OSK_QALIAS_F_ALLOW_CLEARED = 0x10000 /* a location: also one that is cleared */
};

typedef struct OskRecQuestAlias {
    u32 id;             /* ALST / ALLS alias id (VM objects carry alias id + 1) */
    u32 kind;           /* OSK_QALIAS_* */
    u32 flags;          /* FNAM */
    u32 fill;           /* OSK_QFILL_* */
    u32 resolved;       /* statically resolved REFR/ACHR (ref alias) or LCTN (location alias) form id, 0 = runtime */
    OskRecStr name;     /* ALID */
    u32 forced;         /* ALFR forced reference / ALFL specific location */
    u32 unique_actor;   /* ALUA NPC_ */
    u32 ext_quest;      /* ALEQ */
    s32 alias_ref;      /* ALFA (location alias id / ref alias id), ALEA (external alias id); -1 = none */
    u32 ref_type;       /* ALRT location ref type (LCRT); location aliases: KNAM keyword */
    u32 create_obj;     /* ALCO */
    u32 create_at;      /* ALCA raw (s16 alias id | u16 flags << 16) */
    u32 display_name;   /* ALDN MESG */
    u32 force_into;     /* ALFI raw */
    u32 pad;
} OskRecQuestAlias;     /* 16 u32 */

typedef struct OskRecQust {
    OskRecStr name;     /* FULL */
    OskRecStr edid;     /* editor id (STRP; debug/HUD) */
    u16 flags;          /* DNAM @0 OSK_QUST_F_* */
    u8 priority;        /* DNAM @2 */
    u8 type;            /* DNAM @8 quest type (1 main quest, 6 misc, 8 side ...) */
    u32 event;          /* ENAM story manager event fourcc (0 = not started by the story manager) */
    OskRecList stages;      /* OskRecQuestStage (4 u32), ascending stage index */
    OskRecList logs;        /* OskRecQuestLog (4 u32) */
    OskRecList objectives;  /* OskRecQuestObjective (8 u32) */
    OskRecList targets;     /* OskRecQuestTarget (2 u32) */
    OskRecList aliases;     /* OskRecQuestAlias (16 u32), as stored (ALST/ALLS order) */
    OskRecList globals;     /* 1 u32: QTGL global form ids */
} OskRecQust;           /* 64 B */

/* ---------------- GLOB ---------------- */
enum { OSK_GLOB_F_CONSTANT = 0x1 };
typedef struct OskRecGlob {
    f32 value;          /* FLTV (Skyrim stores every global as float) */
    u8 type;            /* FNAM 's' short, 'l' long, 'f' float */
    u8 flags;           /* OSK_GLOB_F_* (record flag 0x40) */
    u16 pad;
} OskRecGlob;           /* 8 B */

/* ---------------- REFL ---------------- */
enum {
    OSK_REFL_STARTS_DEAD = 0x00000200,   /* T-QUEST4: ACHR "Starts Dead" (a placed body: lootable, GetDead 1) */
    OSK_REFL_PERSISTENT = 0x00000400,    /* record flags (low bits kept as stored) */
    OSK_REFL_INITIALLY_DISABLED = 0x00000800,
    OSK_REFL_FX_ONLOAD = 0x00001000,     /* exterior ref of an FX* presentation script (own or base): OnLoad when near */
    OSK_REFL_BASE_SCRIPT = 0x00002000,   /* issue #9 (records v1.6): non-persistent REFR whose base ACTI carries a script
                                            (Standing Stones, shrines); attach the base's VMAD scripts to the ref */
    OSK_REFL_PARENT_ACTIVATE_ONLY = 0x00008000, /* REFR.XAPD bit 0: player cannot activate directly; activated only by XAPR parent */
    OSK_REFL_ACTOR = 0x80000000u         /* ACHR */
};
typedef struct OskRecRefLoc {
    u32 base;           /* NAME */
    u32 cell;           /* interior CELL form id; exteriors: 0 (grid from pos) */
    u32 world;          /* WRLD form id (exteriors), 0 for interiors */
    f32 pos[3];         /* DATA */
    f32 rot[3];         /* DATA radians */
    f32 scale;          /* XSCL (1 if absent) */
    u32 flags;          /* OSK_REFL_* */
    u32 enable_parent;  /* XESP ref */
    u32 enable_flags;   /* XESP flags: 0x1 opposite of parent */
    u32 location;       /* XLCN */
    OskRecList linked;  /* 2 u32: keyword (0 = none), ref (XLKR) */
} OskRecRefLoc;         /* 64 B */

/* ---------------- LCTN ---------------- */
typedef struct OskRecLctn {
    OskRecStr name;     /* FULL */
    u32 parent;         /* PNAM */
    u32 marker;         /* MNAM world location marker ref */
    u32 pad;
    OskRecList keywords;/* 1 u32 */
    OskRecList refs;    /* 2 u32: location ref type (LCRT), ref (LCSR/ACSR) */
    OskRecList uniques; /* 2 u32: NPC_, actor ref (LCUN/ACUN) */
} OskRecLctn;           /* 40 B */

/* ---------------- XAPR (T-QUEST7) ---------------- */
typedef struct OskRecXapr {
    OskRecList children; /* OskRecXaprChild (3 u32) */
} OskRecXapr;            /* 8 B */
typedef struct OskRecXaprChild {
    u32 ref;             /* activated with akActionRef = the parent */
    u32 base;            /* NAME (its scripts attach from here: most children are not in 'REFL') */
    f32 delay;           /* seconds */
} OskRecXaprChild;       /* 12 B */

/* ---------------- XLOC (T-QUEST7) ---------------- */
#define OSK_XLOC_WORLD 0x7fff /* grid_x and grid_y of the row with the world's own location (WRLD XLCN) */
typedef struct OskRecExtCellLoc {
    u32 world;          /* WRLD form id */
    s16 grid_x, grid_y; /* XCLC; OSK_XLOC_WORLD: every cell of the world without a row of its own */
    u32 location;       /* XLCN */
} OskRecExtCellLoc;     /* 12 B */

#if defined(__cplusplus)
static_assert(sizeof(OskRecExtCellLoc) == 12, "OskRecExtCellLoc");
static_assert(sizeof(OskRecQust) == 64, "OskRecQust");
static_assert(sizeof(OskRecQuestAlias) == 64, "OskRecQuestAlias");
static_assert(sizeof(OskRecQuestObjective) == 32, "OskRecQuestObjective");
static_assert(sizeof(OskRecGlob) == 8, "OskRecGlob");
static_assert(sizeof(OskRecRefLoc) == 64, "OskRecRefLoc");
static_assert(sizeof(OskRecLctn) == 40, "OskRecLctn");
#else
OSK_STATIC_ASSERT(sizeof(OskRecQust) == 64, "OskRecQust");
OSK_STATIC_ASSERT(sizeof(OskRecQuestAlias) == 64, "OskRecQuestAlias");
OSK_STATIC_ASSERT(sizeof(OskRecRefLoc) == 64, "OskRecRefLoc");
#endif

#endif
