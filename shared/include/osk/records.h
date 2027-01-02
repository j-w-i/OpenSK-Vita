/* Gameplay record tables "OSKR" (records.osk), contract v1.2 first slice; owner Agent B3.
 * C11 + C++17 compatible, little-endian, used in place after one read (offsets, no pointers).
 *
 * One payload per table (pak entry type OSK_ASSET_RECORDS):
 *   key = osk_synth_key(OSK_ASSET_RECORDS, OSK_REC_KIND_TABLE, table_fourcc, 0)
 *   table_fourcc = the Skyrim record type ('WEAP' = OSK_FOURCC('W','E','A','P'), 'NPC_', ...) or one of the
 *   auxiliary tables below ('STRP', 'EDST', 'STRL', 'EDID', 'EDHX', 'FDIR').
 *
 * Table payload:
 *   OskRecTableHeader (64 B)
 *   u32 keys[count]            @ keys_offset   strictly ascending -> binary search (osk_rec_find)
 *   rows[count] (row_size B)   @ rows_offset   same order as keys ("SoA-ish": the key column is separate and dense)
 *   u32 lists[lists_count]     @ lists_offset  variable-length data referenced by OskRecList {first, count}
 *                                              (first/count in ENTRIES; entry width depends on the list, see rows)
 * Keys are load-order-resolved form ids (Skyrim.esm = 0x00, Update.esm = 0x01) unless key_kind says otherwise.
 *
 * Strings: u32 byte offsets into a string pool payload. 0 = empty string (every pool starts with a NUL byte).
 *   'STRP' names, model paths, short strings (load with the tables)   — OskRecStr
 *   'EDST' editor ids (debug / script lookup; optional at runtime)
 *   'STRL' long texts (book text) — load on demand
 *   A pool payload = OskRecTableHeader (rec_type = pool fourcc, count = byte size, row_size = 1, keys_offset = 0)
 *   followed by the bytes @ rows_offset. Strings are NUL-terminated UTF-8/Windows-1252 as stored by Bethesda.
 *
 * Auxiliary tables:
 *   'EDID' key = form id, row = u32 offset into 'EDST' (editor id of every converted record)
 *   'EDHX' key_kind = OSK_REC_KEY_EDID_HASH (osk_rec_edid_hash), row = u32 form id (collisions: first wins,
 *          count reported by the converter; resolve with 'EDID' when it matters)
 *   'FDIR' key = form id, row = u32 table fourcc (which table holds the form)
 *   'BTYP' key = form id, row = u32 record type of a placed base no table holds: DOOR ACTI FURN MSTT TREE FLOR TACT APPA IDLM
 *   'GMST' key_kind = OSK_REC_KEY_EDID_HASH (game settings are looked up by name)
 */
#ifndef OSK_RECORDS_FORMAT_H
#define OSK_RECORDS_FORMAT_H

#include <osk/types.h>

#define OSK_RECORDS_MAGIC OSK_FOURCC('O', 'S', 'K', 'R')
#define OSK_RECORDS_VERSION 1
#define OSK_REC_KIND_TABLE OSK_FOURCC('R', 'T', 'A', 'B')

enum { OSK_REC_KEY_FORM_ID = 0, OSK_REC_KEY_EDID_HASH = 1, OSK_REC_KEY_AV_INDEX = 2 /* T-SKILLS 'AVIF' */ };

typedef struct OskRecTableHeader {
    u32 magic;          /* OSK_RECORDS_MAGIC */
    u16 version;        /* OSK_RECORDS_VERSION */
    u16 key_kind;       /* OSK_REC_KEY_* */
    u32 rec_type;       /* table fourcc */
    u32 count;          /* rows (pools: byte size) */
    u32 row_size;
    u32 keys_offset;
    u32 rows_offset;
    u32 lists_offset;
    u32 lists_count;    /* u32 entries */
    u32 reserved[7];
} OskRecTableHeader;    /* 64 B */
OSK_STATIC_ASSERT(sizeof(OskRecTableHeader) == 64, "OskRecTableHeader size");

typedef u32 OskRecStr;  /* offset into 'STRP' (or the pool named in the field comment) */

typedef struct OskRecList {
    u32 first;          /* entry index into the table's lists[] (entry = N u32, N given per field) */
    u32 count;          /* entries */
} OskRecList;

/* FNV-1a 32 of the ASCII-lowercased editor id (GMST names, 'EDHX'). */
static inline u32 osk_rec_edid_hash(const char *s) {
    u32 h = 2166136261u;
    for (; *s; s++) {
        u8 c = (u8)*s;
        if (c >= 'A' && c <= 'Z') c = (u8)(c + 32);
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static inline int osk_rec_is_pool(const OskRecTableHeader *h) { return h->row_size == 1u && !h->keys_offset; }
/* Do the columns the header names lie inside a payload of `size` bytes, one after the other (a damaged file)? Says nothing
 * about what is in the rows. Every table the converter writes passes. */
static inline int osk_rec_table_sound(const OskRecTableHeader *h, u32 size) {
    if (size < sizeof *h || h->magic != OSK_RECORDS_MAGIC || ((h->rows_offset | h->keys_offset | h->lists_offset) & 3u) ||
        (h->row_size != 1u && (h->row_size & 3u)))
        return 0;
    const u64 keys_end = osk_rec_is_pool(h) ? 0u : (u64)h->keys_offset + (u64)h->count * 4u;
    const u64 rows_end = (u64)h->rows_offset + (u64)h->count * h->row_size, lists_end = (u64)h->lists_offset + (u64)h->lists_count * 4u;
    return h->rows_offset >= sizeof *h && keys_end <= size && rows_end <= size && lists_end <= size &&
           (!h->keys_offset || (h->keys_offset >= sizeof *h && keys_end <= h->rows_offset)) && (!h->lists_count || rows_end <= h->lists_offset);
}

/* Binary search: returns the row pointer or NULL. `payload` = start of the table payload. */
static inline const void *osk_rec_find(const void *payload, u32 key) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)payload;
    const u32 *keys = (const u32 *)((const u8 *)payload + h->keys_offset);
    u32 lo = 0, hi = h->count;
    while (lo < hi) {
        u32 mid = lo + ((hi - lo) >> 1);
        if (keys[mid] < key) lo = mid + 1;
        else hi = mid;
    }
    if (lo < h->count && keys[lo] == key) return (const u8 *)payload + h->rows_offset + (size_t)lo * h->row_size;
    return 0;
}
static inline const u32 *osk_rec_list(const void *payload, OskRecList l, u32 entry_u32s) {
    const OskRecTableHeader *h = (const OskRecTableHeader *)payload;
    return (const u32 *)((const u8 *)payload + h->lists_offset) + (size_t)l.first * entry_u32s;
}

/* Does the list lie inside the table's lists (a damaged row)? */
static inline int osk_rec_list_sound(const void *payload, OskRecList l, u32 entry_u32s) {
    return ((u64)l.first + l.count) * entry_u32s <= ((const OskRecTableHeader *)payload)->lists_count;
}

/* ---------------- GMST (key = osk_rec_edid_hash(name)) ---------------- */
typedef struct OskRecGmst {
    u32 form_id;
    OskRecStr name;     /* editor id, in 'STRP' */
    u8 type;            /* 'f' float, 'i' int, 's' string (value = 'STRP' offset, localized string resolved), 'b' bool */
    u8 pad[3];
    union { f32 f; s32 i; u32 s; u32 b; } v;
} OskRecGmst;           /* 16 B */

/* ---------------- items (common prefix) ---------------- */
typedef struct OskRecItem {
    u64 model_key;      /* osk_path_key(model) or 0 */
    OskRecStr name;     /* FULL (localized, resolved) */
    OskRecStr model;    /* MODL path, normalised "meshes/..." (ARMO: male world model MOD2) */
    s32 value;
    f32 weight;         /* AMMO: 0 (LE AMMO has no weight) */
    OskRecList keywords;/* entry = 1 u32 (KYWD form id) */
} OskRecItem;           /* 32 B */

#define OSK_RMISC_NOT_PLAYABLE 1u /* record flag 0x4: what only the game itself counts (the parts of a Hearthfire house) */
typedef struct OskRecMisc {
    OskRecItem item;
    u32 flags;          /* OSK_RMISC_*; rows made before records format 37 end after `item` (read as 0) */
    u32 pad0;
} OskRecMisc;           /* 40 B */

typedef struct OskRecWeap {
    OskRecItem item;
    u16 damage;         /* DATA @8 */
    u8 anim_type;       /* DNAM @0: 0 hand-to-hand, 1 1h sword, 2 1h dagger, 3 1h axe, 4 1h mace, 5 2h sword, 6 2h axe, 7 bow, 8 staff, 9 crossbow */
    u8 sound_level;     /* VNAM + 1: 1 loud, 2 normal, 3 silent, 4 very loud; 0 = made before records format 12 */
    u16 flags;          /* DNAM @12 (offset not verified against a known flagged weapon; 0x91 appears at @14 on IronSword) */
    u16 crit_damage;    /* CRDT @0 */
    f32 speed;          /* DNAM @4 */
    f32 reach;          /* DNAM @8 */
    f32 range_min;      /* DNAM @28 */
    f32 range_max;      /* DNAM @32 */
    f32 crit_mult;      /* CRDT @4 */
    f32 stagger;        /* DNAM @96 */
    s32 skill;          /* DNAM @76 actor value index (-1 none) */
    u32 enchantment;    /* EITM */
    u32 template_form;  /* CNAM (template weapon) */
    u32 equip_type;     /* ETYP */
} OskRecWeap;           /* 80 B */

#define OSK_RARMO_NOT_PLAYABLE 1u /* record flag 0x4 or BODT general flags 0x10 */
typedef struct OskRecArmo {
    OskRecItem item;
    u64 female_model_key;
    OskRecStr female_model; /* MOD4 */
    f32 armor_rating;   /* DNAM / 100 */
    u32 biped_flags;    /* BODT/BOD2 @0 */
    u32 armor_type;     /* 0 light, 1 heavy, 2 clothing (BODT @8 / BOD2 @4) */
    u32 race;           /* RNAM */
    u32 enchantment;    /* EITM */
    u32 template_form;  /* TNAM */
    u32 flags;          /* OSK_RARMO_*; 0 in records made before 1.1.2 */
    OskRecList addons;  /* entry = 1 u32 (ARMA form ids, MODL list) */
} OskRecArmo;           /* 80 B */
/* What a piece of armour protects: clothing nothing, whatever its record says (33 of Skyrim.esm's do, the novice's hood 5). */
static inline f32 osk_armo_rating(const OskRecArmo *a) { return a->armor_type == 2u ? 0.f : a->armor_rating; }

typedef struct OskRecAmmo {
    OskRecItem item;
    u32 projectile;     /* DATA @0 */
    u32 flags;          /* DATA @4 */
    f32 damage;         /* DATA @8 */
    u32 pad0;
} OskRecAmmo;           /* 48 B */

typedef struct OskRecBook {
    OskRecItem item;
    u8 flags;           /* DATA @0: 0x1 teaches skill, 0x2 can't take, 0x4 teaches spell */
    u8 type;            /* DATA @1 */
    u16 pad0;
    u32 teaches;        /* DATA @4: actor value index or SPEL form id (see flags) */
    u32 text;           /* DESC book text, offset into 'STRL' */
    u32 pad1;
} OskRecBook;           /* 48 B */

/* effect list entry = 4 u32: MGEF form id, f32 magnitude (bits), u32 area, u32 duration (EFID + EFIT) */
typedef struct OskRecAlch {
    OskRecItem item;
    u32 flags;          /* ENIT @4: 0x1 manual calc, 0x2 food, 0x10000 medicine, 0x20000 poison */
    u32 addiction;      /* ENIT @8 */
    f32 addiction_chance; /* ENIT @12 */
    u32 sound_consume;  /* ENIT @16 */
    OskRecList effects; /* entry = 4 u32 */
} OskRecAlch;           /* 56 B */

typedef struct OskRecIngr {
    OskRecItem item;
    s32 ingredient_value; /* ENIT @0 */
    u32 flags;          /* ENIT @4 */
    OskRecList effects; /* entry = 4 u32 */
} OskRecIngr;           /* 48 B */

typedef struct OskRecSlgm {
    OskRecItem item;
    u8 soul;            /* SOUL: contained soul 0..5 */
    u8 capacity;        /* SLCP */
    u16 pad0;
    u32 linked_filled;  /* NAM0 */
} OskRecSlgm;           /* 40 B */

/* MISC and KEYM rows are a bare OskRecItem (32 B). */

/* ---------------- containers, outfits, levelled lists ---------------- */
typedef struct OskRecCont {
    u64 model_key;
    OskRecStr name;
    OskRecStr model;
    u32 flags;          /* DATA @0: 0x1 allow sounds when animation, 0x2 respawns, 0x4 show owner */
    f32 weight;         /* DATA @1 */
    OskRecList items;   /* entry = 2 u32: item form id, s32 count (CNTO) */
} OskRecCont;           /* 32 B */

typedef struct OskRecOtft {
    OskRecList items;   /* entry = 1 u32 (INAM: ARMO/LVLI form ids) */
} OskRecOtft;           /* 8 B */

typedef struct OskRecLvl {     /* LVLI and LVLN */
    u8 chance_none;     /* LVLD */
    u8 flags;           /* LVLF: 0x1 all levels, 0x2 each item in count, 0x4 use all (LVLI) */
    u16 pad0;
    u32 global;         /* LVLG (chance-none global, LVLI only) */
    OskRecList entries; /* entry = 3 u32: level, form id, count (LVLO, sorted by level as stored) */
} OskRecLvl;            /* 16 B */

/* ---------------- factions, classes, keywords ---------------- */
typedef struct OskRecFact {
    OskRecStr name;
    u32 flags;          /* DATA */
    OskRecList relations; /* entry = 3 u32: faction, s32 modifier, u32 combat reaction (0 neutral, 1 enemy, 2 ally, 3 friend) */
    u32 jail_marker;    /* JAIL */
    u32 stolen_goods;   /* STOL */
    u32 vendor_list;    /* VEND */
    u8 crime_arrest, crime_attack_on_sight;
    u16 crime_murder, crime_assault, crime_trespass, crime_pickpocket, crime_escape, crime_werewolf;
    u16 pad0;
    f32 crime_steal_mult; /* CRVA */
} OskRecFact;           /* 48 B */

typedef struct OskRecClas {
    OskRecStr name;
    s8 teaches;         /* DATA @4 actor value (skill) */
    u8 max_training;    /* DATA @5 */
    u8 skill_weights[18]; /* DATA @6 */
    u8 health_weight, magicka_weight, stamina_weight, flags; /* DATA @32..35 */
    f32 bleedout;       /* DATA @24 */
    u32 voice_points;   /* DATA @28 */
} OskRecClas;           /* 36 B */

typedef struct OskRecKywd {
    OskRecStr edid;     /* keyword editor id in 'STRP' (keywords are matched by id or name at runtime) */
} OskRecKywd;           /* 4 B */

/* ---------------- movement types ---------------- */
typedef struct OskRecMovt {
    OskRecStr name;     /* MNAM (not localized) */
    f32 speed[11];      /* SPED: left walk/run, right walk/run, forward walk/run, back walk/run,
                           rotate in place walk/run (rad/s), rotate while moving run (0 if 40-byte SPED) */
    f32 anim_change[3]; /* INAM: directional scale, movement speed scale, rotation speed scale */
} OskRecMovt;           /* 60 B */

/* ---------------- races ---------------- */
typedef struct OskRecRace {
    u64 skeleton_key[2];  /* osk_path_key(skeleton) male, female */
    OskRecStr name;
    OskRecStr skeleton[2]; /* ANAM after MNAM / FNAM, normalised "meshes/..." */
    u32 flags;            /* DATA @32 */
    f32 height[2];        /* DATA @16 male, @20 female */
    f32 weight[2];        /* DATA @24, @28 */
    f32 start_health, start_magicka, start_stamina; /* DATA @36..44 */
    f32 carry_weight;     /* DATA @48 */
    f32 mass;             /* DATA @52 */
    f32 accel, decel;     /* DATA @56, @60 */
    u32 size;             /* DATA @64: 0 small, 1 medium, 2 large, 3 extra large */
    f32 regen_health, regen_magicka, regen_stamina; /* DATA @84..92 */
    f32 unarmed_damage, unarmed_reach; /* DATA @96, @100 */
    u32 movt[6];          /* WKMV, RNMV, SWMV, FLMV, SNMV, SPMV (MOVT form ids, 0 = none) */
    u32 skin;             /* WNAM (ARMO) */
    u32 armor_race;       /* RNAM */
    u8 skill_boosts[14];  /* DATA @0: 7 x (actor value, boost) */
    u16 pad0;
    OskRecList keywords;  /* entry = 1 u32 */
    OskRecList spells;    /* entry = 1 u32 (SPLO) */
    /* ---- appended issue #4 (2026-12-17): present only when the table's row_size >= 168 ---- */
    u32 voice[2];         /* VTCK: default voice type (VTYP) male, female; the player's voice files and GetIsVoiceType */
} OskRecRace;             /* 168 B (160 before issue #4) */

/* ---------------- NPCs ---------------- */
typedef struct OskRecNpc {
    u64 face_geom_key;    /* osk_path_key(face_geom) */
    u64 face_tint_key;    /* osk_path_key(face_tint) */
    OskRecStr name;       /* FULL */
    OskRecStr short_name; /* SHRT */
    OskRecStr face_geom;  /* "meshes/actors/character/facegendata/facegeom/<plugin>/<local id %08x>.nif" (derived, see notes) */
    OskRecStr face_tint;  /* "textures/actors/character/facegendata/facetint/<plugin>/<local id %08x>.dds" */
    u32 race;             /* RNAM */
    u32 klass;            /* CNAM */
    u32 acbs_flags;       /* ACBS @0: 0x1 female, 0x2 essential, 0x4 is chargen preset, 0x8 respawn, 0x10 auto calc stats,
                             0x20 unique, 0x40 doesn't affect stealth meter, 0x80 PC level mult, 0x100 audio template?,
                             0x800 protected, 0x4000 summonable, 0x10000 doesn't bleed, 0x40000 bleedout override,
                             0x80000 opposite gender anims, 0x100000 simple actor, 0x200000 looped script?,
                             0x10000000 looped audio?, 0x20000000 ghost, 0x80000000 invulnerable */
    s16 level;            /* ACBS @8 (if PC level mult: level mult * 1000) */
    u16 calc_min_level, calc_max_level; /* ACBS @10, @12 */
    u16 speed_mult;       /* ACBS @14 */
    s16 magicka_offset, stamina_offset, health_offset; /* ACBS @4, @6, @20 */
    u16 template_flags;   /* ACBS @18 (which data comes from TPLT) */
    s16 disposition_base; /* ACBS @16 */
    u16 bleedout_override; /* ACBS @22 */
    u32 template_form;    /* TPLT (NPC_ or LVLN) */
    u32 voice;            /* VTCK */
    u32 outfit;           /* DOFT */
    u32 sleep_outfit;     /* SOFT */
    u32 combat_style;     /* ZNAM */
    u32 skin;             /* WNAM */
    u32 death_item;       /* INAM */
    u32 crime_faction;    /* CRIF */
    u32 hair_color;       /* HCLF */
    u32 face_texture_set; /* FTST */
    u32 default_package_list; /* DPLT */
    f32 height, weight;   /* NAM6, NAM7 */
    u8 skill_values[18];  /* DNAM @0 */
    u8 skill_offsets[18]; /* DNAM @18 */
    u16 health, magicka, stamina; /* DNAM @36..41 (base) */
    u8 ai[8];             /* AIDT @0..7: aggression, confidence, energy, morality, mood, assistance, aggro radius flag, unknown */
    u16 aggro_radius;     /* AIDT @12, units: with ai[6] bit 0, how near the actor lets one who is neither friend nor enemy come
                             before it attacks (@16, then @8, where @12 is 0). 0 = none, or records.osk before format 7 */
    OskRecList factions;  /* entry = 2 u32: faction, s32 rank (SNAM) */
    OskRecList packages;  /* entry = 1 u32 (PKID, AI package form ids, priority order as stored) */
    OskRecList inventory; /* entry = 2 u32: item, s32 count (CNTO) */
    OskRecList spells;    /* entry = 1 u32 (SPLO) */
    OskRecList keywords;  /* entry = 1 u32 */
    OskRecList head_parts;/* entry = 1 u32 (PNAM) */
    OskRecList perks;     /* entry = 2 u32: perk, rank (PRKR) */
} OskRecNpc;              /* 232 B */

/* 'AGRO' (optional, records format 21), key = NPC_ form: the three rings round one with ai[6] bit 0, units (AIDT @8, @12, @16;
 * 0 = none). In the first it threatens for as long as somebody stays, in the second it attacks after a while, in the third at
 * once. */
typedef struct OskRecAggro { u16 warn, warn_attack, attack, pad; } OskRecAggro;

/* ---------------- actor value info (T-SKILLS) ----------------
 * 'AVIF' key_kind = OSK_REC_KEY_AV_INDEX: key = actor value index (osk/actor_values.h; the converter maps the AVIF
 * editor id "AV<Name>" to the index, AVMysticism = Illusion), not a form id. Only AVIF records with an AVSK subrecord
 * (the 18 skills) are exported. Skill XP (UESP Skyrim:Leveling): a use worth `base` XP gives
 * base * use_mult + use_offset skill XP; the next level needs improve_mult * level ^ fSkillUseCurve + improve_offset. */
typedef struct OskRecAvif {
    u32 form_id;
    OskRecStr name;       /* FULL (localized) */
    OskRecStr edid;       /* editor id, in 'STRP' */
    f32 use_mult;         /* AVSK @0 skill use mult */
    f32 use_offset;       /* AVSK @4 skill use offset */
    f32 improve_mult;     /* AVSK @8 skill improve mult */
    f32 improve_offset;   /* AVSK @12 skill improve offset */
} OskRecAvif;             /* 28 B */

#if defined(__cplusplus)
static_assert(sizeof(OskRecItem) == 32, "OskRecItem");
static_assert(sizeof(OskRecWeap) == 80, "OskRecWeap");
static_assert(sizeof(OskRecArmo) == 80, "OskRecArmo");
static_assert(sizeof(OskRecAmmo) == 48, "OskRecAmmo");
static_assert(sizeof(OskRecBook) == 48, "OskRecBook");
static_assert(sizeof(OskRecAlch) == 56, "OskRecAlch");
static_assert(sizeof(OskRecIngr) == 48, "OskRecIngr");
static_assert(sizeof(OskRecSlgm) == 40, "OskRecSlgm");
static_assert(sizeof(OskRecCont) == 32, "OskRecCont");
static_assert(sizeof(OskRecLvl) == 16, "OskRecLvl");
static_assert(sizeof(OskRecFact) == 48, "OskRecFact");
static_assert(sizeof(OskRecClas) == 36, "OskRecClas");
static_assert(sizeof(OskRecMovt) == 60, "OskRecMovt");
static_assert(sizeof(OskRecGmst) == 16, "OskRecGmst");
static_assert(sizeof(OskRecAvif) == 28, "OskRecAvif");
static_assert(sizeof(OskRecAggro) == 8, "OskRecAggro");
#endif

#endif
