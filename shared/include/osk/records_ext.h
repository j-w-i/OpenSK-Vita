/* Parity record tables in records.osk (records contract v1.6, 2026-12-18; ADDITIVE: new tables only, no existing row
 * layout changes). Same OSKR table layout as records.h (key = load-order form id unless noted, sorted key column,
 * fixed rows, u32 lists). A runtime that does not know a table never opens it; old paks simply lack them
 * (osk_rec_find on a missing table = "not converted").
 *
 *   'SCRL' scrolls                                  OskRecScrl   (records_convert.cpp)
 *   'LVSP' leveled spells                           OskRecLvsp   (records_convert.cpp)
 *   'HAZD' magic hazards                            OskRecHazd   (magic_records.cpp)
 *   'CSTY' combat styles                            OskRecCsty   (records_convert.cpp)
 *   'ECZN' encounter zones                          OskRecEczn   (records_convert.cpp)
 *   'SPGD' shader particle geometry (rain / snow)   OskRecSpgd   (records_convert.cpp)
 *   'ASPC' acoustic spaces                          OskRecAspc   (records_convert.cpp)
 *   'REVB' reverb parameters                        OskRecRevb   (records_convert.cpp)
 *   'EQUP' equip slots                              OskRecEqup   (records_convert.cpp)
 *   'DEBR' debris model sets                        OskRecDebr   (magic_records.cpp)
 *   'PRKE' perk entry points, keyed by PERK form id OskRecPerkEntries (records_convert.cpp; the 'PERK' rows of
 *          ui_records.osk are untouched)
 *   'QALX' quest alias extras, keyed by QUST        OskRecQuestAliasExtras (quest_records.cpp): alias spells (ALSP),
 *          alias inventory (CNTO), alias factions (ALFC), alias packages (ALPC), alias keywords (KWDA)
 * Field offsets name the source subrecord (UESP "Skyrim Mod:Mod File Format/<TYPE>"). Strings are 'STRP' offsets. */
#ifndef OSK_RECORDS_EXT_H
#define OSK_RECORDS_EXT_H

#include <osk/records.h>
#include <osk/records_dialogue.h>

/* ---------------- SCRL ---------------- */
typedef struct OskRecScrl {
    OskRecItem item;       /* FULL, MODL, DATA @0 value, DATA @4 weight, KWDA */
    u32 base_cost;         /* SPIT @0 */
    u32 flags;             /* SPIT @4 (OSK_SPEL_F_*) */
    u8 type;               /* SPIT @8 (OSK_SPEL_*; scrolls store 0) */
    u8 cast_type;          /* SPIT @16 */
    u8 delivery;           /* SPIT @20 */
    u8 pad0;
    f32 charge_time;       /* SPIT @12 */
    f32 cast_duration;     /* SPIT @24 */
    f32 range;             /* SPIT @28 */
    u32 half_cost_perk;    /* SPIT @32 PERK */
    u32 equip_type;        /* ETYP (EQUP) */
    u32 menu_object;       /* MDOB */
    OskRecStr desc;        /* DESC (localized) */
    OskRecList effects;    /* entry = 4 u32: MGEF, f32 magnitude bits, area, duration (EFID + EFIT) */
    u32 cond_mask;         /* bit i: effect i carries CTDA conditions */
    u32 pad1;
} OskRecScrl;              /* 88 B */

/* ---------------- LVSP: same row as LVLI / LVLN (LVLD, LVLF, LVLO; no LVLG) ---------------- */
typedef OskRecLvl OskRecLvsp; /* 16 B; entries = 3 u32: level, SPEL/LVSP form id, count */

/* ---------------- HAZD ---------------- */
#ifndef OSK_HAZD_FLAGS_DEFINED
#define OSK_HAZD_FLAGS_DEFINED
enum { OSK_HAZD_F_PLAYER_ONLY = 0x1, OSK_HAZD_F_INHERIT_DURATION = 0x2, OSK_HAZD_F_ALIGN_TO_NORMAL = 0x4,
       OSK_HAZD_F_ALIGN_NORMAL = 0x4,
       OSK_HAZD_F_INHERIT_RADIUS = 0x8, OSK_HAZD_F_DROP_TO_GROUND = 0x10 };
#endif
typedef struct OskRecHazd {
    u64 model_key;         /* osk_path_key(model) or 0 */
    OskRecStr model;       /* MODL */
    OskRecStr name;        /* FULL */
    u32 image_space;       /* MNAM IMAD */
    u32 limit;             /* DATA @0 */
    f32 radius;            /* DATA @4 */
    f32 lifetime;          /* DATA @8 seconds */
    f32 image_space_radius;/* DATA @12 */
    f32 target_interval;   /* DATA @16 seconds between applications */
    u32 flags;             /* DATA @20 OSK_HAZD_F_* */
    u32 spell;             /* DATA @24 SPEL */
    u32 light;             /* DATA @28 LIGH */
    u32 impact_set;        /* DATA @32 IPDS */
    u32 sound;             /* DATA @36 SNDR */
    u32 pad0;
} OskRecHazd;              /* 64 B */

/* ---------------- CSTY ---------------- */
enum { OSK_CSTY_F_DUELING = 0x1, OSK_CSTY_F_FLANKING = 0x2, OSK_CSTY_F_ALLOW_DUAL_WIELDING = 0x4 };
enum { /* CSMD */
    OSK_CSTY_MELEE_ATTACK_STAGGERED = 0, OSK_CSTY_MELEE_POWER_ATTACK_STAGGERED, OSK_CSTY_MELEE_POWER_ATTACK_BLOCKING,
    OSK_CSTY_MELEE_BASH, OSK_CSTY_MELEE_BASH_RECOIL, OSK_CSTY_MELEE_BASH_ATTACK, OSK_CSTY_MELEE_BASH_POWER_ATTACK,
    OSK_CSTY_MELEE_SPECIAL_ATTACK, OSK_CSTY_MELEE_COUNT
};
enum { /* CSFL */
    OSK_CSTY_FLIGHT_HOVER_CHANCE = 0, OSK_CSTY_FLIGHT_DIVE_BOMB_CHANCE, OSK_CSTY_FLIGHT_GROUND_ATTACK_CHANCE,
    OSK_CSTY_FLIGHT_HOVER_TIME, OSK_CSTY_FLIGHT_GROUND_ATTACK_TIME, OSK_CSTY_FLIGHT_PERCH_ATTACK_CHANCE,
    OSK_CSTY_FLIGHT_PERCH_ATTACK_TIME, OSK_CSTY_FLIGHT_FLYING_ATTACK_CHANCE, OSK_CSTY_FLIGHT_COUNT
};
typedef struct OskRecCsty {
    f32 offensive_mult;        /* CSGD @0 */
    f32 defensive_mult;        /* CSGD @4 */
    f32 group_offensive_mult;  /* CSGD @8 */
    f32 equip_melee;           /* CSGD @12 equipment score mults */
    f32 equip_magic;           /* CSGD @16 */
    f32 equip_ranged;          /* CSGD @20 */
    f32 equip_shout;           /* CSGD @24 */
    f32 equip_unarmed;         /* CSGD @28 */
    f32 equip_staff;           /* CSGD @32 (when present) */
    f32 avoid_threat_chance;   /* CSGD @36 (when present) */
    f32 melee[OSK_CSTY_MELEE_COUNT];   /* CSMD */
    f32 close_circle_mult;     /* CSCR @0 */
    f32 close_fallback_mult;   /* CSCR @4 */
    f32 close_flank_distance;  /* CSCR @8 (when present) */
    f32 close_stalk_time;      /* CSCR @12 (when present) */
    f32 long_range_strafe_mult;/* CSLR @0 */
    f32 flight[OSK_CSTY_FLIGHT_COUNT]; /* CSFL */
    u32 flags;                 /* DATA OSK_CSTY_F_* */
} OskRecCsty;                  /* 128 B */

/* ---------------- ECZN ---------------- */
enum { OSK_ECZN_F_NEVER_RESETS = 0x1, OSK_ECZN_F_MATCH_PC_BELOW_MIN = 0x2, OSK_ECZN_F_DISABLE_COMBAT_BOUNDARY = 0x4 };
typedef struct OskRecEczn {
    u32 owner;             /* DATA @0 NPC_ or FACT */
    u32 location;          /* DATA @4 LCTN */
    s8 rank;               /* DATA @8 owner faction rank */
    u8 min_level;          /* DATA @9 */
    u8 flags;              /* DATA @10 OSK_ECZN_F_* */
    u8 max_level;          /* DATA @11 (0 = no maximum) */
} OskRecEczn;              /* 12 B */

/* ---------------- SPGD ---------------- */
enum { OSK_SPGD_RAIN = 0, OSK_SPGD_SNOW = 1 };
typedef struct OskRecSpgd {
    u64 texture_key;       /* osk_path_key(texture) or 0 */
    OskRecStr texture;     /* ICON, normalised "textures/..." */
    f32 gravity_velocity;  /* DATA @0 */
    f32 rotation_velocity; /* DATA @4 */
    f32 particle_size_x;   /* DATA @8 */
    f32 particle_size_y;   /* DATA @12 */
    f32 center_offset_min; /* DATA @16 */
    f32 center_offset_max; /* DATA @20 */
    f32 initial_rotation;  /* DATA @24 rotation range */
    u32 subtex_x;          /* DATA @28 */
    u32 subtex_y;          /* DATA @32 */
    u32 type;              /* DATA @36 OSK_SPGD_* */
    u32 box_size;          /* DATA @40 */
    f32 density;           /* DATA @44 particles per box */
    u32 pad0;
} OskRecSpgd;              /* 64 B */

/* ---------------- ASPC / REVB ---------------- */
typedef struct OskRecAspc {
    u32 ambient_sound;     /* SNAM SNDR (looping room tone) */
    u32 region;            /* RDAT REGN (region sound data) */
    u32 reverb;            /* BNAM REVB */
} OskRecAspc;              /* 12 B */

typedef struct OskRecRevb {
    u16 decay_time_ms;     /* DATA @0 */
    u16 hf_reference_hz;   /* DATA @2 */
    s8 room_filter;        /* DATA @4 dB */
    s8 room_hf_filter;     /* DATA @5 dB */
    s8 reflect_gain;       /* DATA @6 reflections dB */
    s8 reverb_gain;        /* DATA @7 reverb amp dB */
    f32 hf_ratio;          /* DATA @8 decay HF ratio (stored / 100) */
    u8 reflect_delay_ms;   /* DATA @9 */
    u8 reverb_delay_ms;    /* DATA @10 */
    u8 diffusion;          /* DATA @11 percent */
    u8 density;            /* DATA @12 percent */
} OskRecRevb;              /* 16 B */

/* ---------------- EQUP ---------------- */
enum { OSK_EQUP_F_USE_ALL_PARENTS = 0x1, OSK_EQUP_F_PARENTS_OPTIONAL = 0x2, OSK_EQUP_F_ITEM_SLOT = 0x4 };
typedef struct OskRecEqup {
    u32 flags;             /* DATA OSK_EQUP_F_* */
    u32 pad0;
    OskRecList parents;    /* entry = 1 u32: PNAM EQUP form ids */
} OskRecEqup;              /* 16 B */

/* ---------------- DEBR ---------------- */
enum { OSK_DEBR_F_HAS_COLLISION = 0x1 };
typedef struct OskRecDebrModel {
    OskRecStr model;       /* DATA path, normalised "meshes/..." */
    u32 percentage;        /* DATA @0 (u8) */
    u32 flags;             /* DATA after the path (u8) OSK_DEBR_F_* */
    u32 model_key_lo;      /* osk_path_key(model) low / high words */
    u32 model_key_hi;
} OskRecDebrModel;         /* 5 u32 */
typedef struct OskRecDebr {
    OskRecList models;     /* entry = OskRecDebrModel (5 u32), as stored */
} OskRecDebr;              /* 8 B */

/* ---------------- PLCM: what scripts place (magicfx.osk) ----------------
 * The model of every ACTI / STAT / MSTT / FURN / FLOR / TREE / LIGH / CONT that a script's property names, directly or in
 * a form list, or a quest alias creates (PlaceAtMe makes references of them that no cell holds), and of the placed ones
 * those name (MoveTo takes them to where their cell is not loaded). Items have theirs in their own tables. */
typedef struct OskRecPlcm {
    u32 type;              /* the base's record type (fourcc) */
    u32 model_key_lo;      /* osk_path_key(model) low / high words */
    u32 model_key_hi;
} OskRecPlcm;              /* 12 B */

/* ---------------- PRKE: perk entry points ----------------
 * PRKE (type, rank, priority), DATA (by type), PRKC tab + CTDA conditions, EPFT / EPF2 / EPF3 / EPFD, PRKF (end). */
enum { OSK_PERK_ENTRY_QUEST = 0, OSK_PERK_ENTRY_ABILITY = 1, OSK_PERK_ENTRY_POINT = 2 };
enum { /* EPFT */
    OSK_PERK_PARAM_NONE = 0, OSK_PERK_PARAM_FLOAT = 1, OSK_PERK_PARAM_FLOAT2 = 2, OSK_PERK_PARAM_LVLI = 3,
    OSK_PERK_PARAM_SPEL = 4, OSK_PERK_PARAM_TEXT = 5, OSK_PERK_PARAM_LSTRING = 6, OSK_PERK_PARAM_AV_FLOAT = 7
};
typedef struct OskRecPerkEntry {
    u8 type;               /* PRKE @0 OSK_PERK_ENTRY_* */
    u8 rank;               /* PRKE @1 */
    u8 priority;           /* PRKE @2 */
    u8 entry_point;        /* DATA @0 (entry point type) */
    u8 function;           /* DATA @1 (entry point function: 1 set, 2 add, 3 multiply, ...) */
    u8 param_type;         /* EPFT OSK_PERK_PARAM_* */
    u8 cond_tabs;          /* DATA @2 (number of condition tabs of the entry point) */
    u8 pad0;
    u32 form;              /* quest: QUST; ability: SPEL; entry point: EPFD form (LVLI, SPEL); AV_FLOAT: the first
                            * EPFD word, i.e. the BITS of the actor value index as a float (145.0f) */
    u32 stage_or_flags;    /* quest: stage; entry point: EPF3 script flags */
    f32 value[2];          /* EPFD floats (FLOAT, FLOAT2, AV_FLOAT value in [0]) */
    u16 cond_first;        /* into OskRecPerkEntries.conds, relative to this perk */
    u16 cond_count;
    OskRecStr label;       /* EPF2 button label (localized) or EPFD text */
} OskRecPerkEntry;         /* 8 u32 */
typedef struct OskRecPerkCond {
    u32 tab;               /* PRKC run-on tab index of the entry point (0 = perk owner, 1 = target / item, ...) */
    OskRecCond cond;       /* CTDA, same resolution as 'CNDP' */
} OskRecPerkCond;          /* 9 u32 */
typedef struct OskRecPerkEntries {
    OskRecList entries;    /* OskRecPerkEntry (8 u32), as stored */
    OskRecList conds;      /* OskRecPerkCond (9 u32) */
    OskRecList perk_conds; /* OskRecCond (8 u32): the perk's own availability conditions (CTDA before the first PRKE) */
    u32 next_perk;         /* NNAM */
    u32 data;              /* DATA bytes 0..3: trait, level, ranks, playable (hidden in byte 4 is dropped) */
} OskRecPerkEntries;       /* 32 B */

/* ---------------- QALX: quest alias extras ---------------- */
enum { OSK_QALX_SPELL = 0, OSK_QALX_ITEM = 1, OSK_QALX_FACTION = 2, OSK_QALX_PACKAGE = 3, OSK_QALX_KEYWORD = 4 };
typedef struct OskRecQuestAliasExtra {
    u32 alias;             /* ALST / ALLS alias id */
    u32 kind;              /* OSK_QALX_* */
    u32 form;              /* resolved SPEL / item / FACT / PACK / KYWD */
    s32 count;             /* CNTO count (1 otherwise) */
} OskRecQuestAliasExtra;   /* 4 u32 */
typedef struct OskRecQuestAliasExtras {
    OskRecList extras;     /* OskRecQuestAliasExtra (4 u32), alias order then subrecord order */
} OskRecQuestAliasExtras;  /* 8 B */

#if defined(__cplusplus)
static_assert(sizeof(OskRecScrl) == 88, "OskRecScrl");
static_assert(sizeof(OskRecLvsp) == 16, "OskRecLvsp");
static_assert(sizeof(OskRecHazd) == 64, "OskRecHazd");
static_assert(sizeof(OskRecCsty) == 128, "OskRecCsty");
static_assert(sizeof(OskRecEczn) == 12, "OskRecEczn");
static_assert(sizeof(OskRecSpgd) == 64, "OskRecSpgd");
static_assert(sizeof(OskRecAspc) == 12, "OskRecAspc");
static_assert(sizeof(OskRecRevb) == 16, "OskRecRevb");
static_assert(sizeof(OskRecEqup) == 16, "OskRecEqup");
static_assert(sizeof(OskRecDebrModel) == 20, "OskRecDebrModel");
static_assert(sizeof(OskRecDebr) == 8, "OskRecDebr");
static_assert(sizeof(OskRecPlcm) == 12, "OskRecPlcm");
static_assert(sizeof(OskRecPerkEntry) == 32, "OskRecPerkEntry");
static_assert(sizeof(OskRecPerkCond) == 36, "OskRecPerkCond");
static_assert(sizeof(OskRecPerkEntries) == 32, "OskRecPerkEntries");
static_assert(sizeof(OskRecQuestAliasExtra) == 16, "OskRecQuestAliasExtra");
static_assert(sizeof(OskRecQuestAliasExtras) == 8, "OskRecQuestAliasExtras");
#else
OSK_STATIC_ASSERT(sizeof(OskRecScrl) == 88, "OskRecScrl");
OSK_STATIC_ASSERT(sizeof(OskRecHazd) == 64, "OskRecHazd");
OSK_STATIC_ASSERT(sizeof(OskRecCsty) == 128, "OskRecCsty");
OSK_STATIC_ASSERT(sizeof(OskRecEczn) == 12, "OskRecEczn");
OSK_STATIC_ASSERT(sizeof(OskRecSpgd) == 64, "OskRecSpgd");
OSK_STATIC_ASSERT(sizeof(OskRecAspc) == 12, "OskRecAspc");
OSK_STATIC_ASSERT(sizeof(OskRecRevb) == 16, "OskRecRevb");
OSK_STATIC_ASSERT(sizeof(OskRecEqup) == 16, "OskRecEqup");
OSK_STATIC_ASSERT(sizeof(OskRecDebrModel) == 20, "OskRecDebrModel");
OSK_STATIC_ASSERT(sizeof(OskRecPlcm) == 12, "OskRecPlcm");
OSK_STATIC_ASSERT(sizeof(OskRecPerkEntry) == 32, "OskRecPerkEntry");
OSK_STATIC_ASSERT(sizeof(OskRecPerkCond) == 36, "OskRecPerkCond");
OSK_STATIC_ASSERT(sizeof(OskRecPerkEntries) == 32, "OskRecPerkEntries");
OSK_STATIC_ASSERT(sizeof(OskRecQuestAliasExtra) == 16, "OskRecQuestAliasExtra");
#endif

#endif
