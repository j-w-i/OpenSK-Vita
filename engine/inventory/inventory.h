/* Core item gameplay (engine/inventory, Agent I1): item database, inventories (player + containers + corpses),
 * equipment -> combat stats, consumables, levelled-list loot, world item pickup and save blobs.
 *
 * Pure C11, game thread only. Fixed storage (no per-frame allocation): the player inventory holds
 * OSK_INV_PLAYER_CAP stacks, the container store OSK_CONT_MAX opened containers/corpses (16384 stacks in all, at most
 * OSK_CONT_STACKS in one),
 * the taken-ref set OSK_WITEMS_TAKEN_MAX refs, the pickable index OSK_WITEMS_INDEX_MAX refs of the loaded cells.
 * The only allocations are the record key columns at osk_items_init (load time).
 *
 * Records: rows come from records.osk (WEAP ARMO AMMO MISC KEYM BOOK ALCH INGR SLGM CONT LVLI OTFT NPC_ STRP) and
 * actor_records.osk (ARMA, ASTR) through engine/game/rec_lookup (key columns resident, single-row synchronous reads),
 * cached in a 512-entry item cache. Without the tables (synthetic test paks) every API keeps working with what it
 * knows (unknown forms are MISC with weight 0 and their hex id as name).
 *
 * Loot (osk_loot_*): CONT CNTO lists, NPC_ inventories (CNTO, "use inventory" templates), outfits (OTFT) and death
 * items resolved through LVLI with a deterministic seed per reference (xorshift32 of the ref id), so an untouched
 * container always shows the same contents and only containers the player changed are stored and saved.
 *
 * World items (osk_witems_*): loose WEAP/ARMO/AMMO/MISC/INGR/ALCH/BOOK/KEYM/SLGM refs and CONT refs of the loaded
 * cells are indexed when a cell becomes ready (one pass per cell); activation picks along the view ray against
 * their reference spheres. Taken refs are kept in a sorted set (saved) and reported to engine/world as disabled
 * through the app's ref-state callback (osk_world_set_ref_candidate_fn makes world consult it for these refs). */
#ifndef OSK_INVENTORY_H
#define OSK_INVENTORY_H

#include <osk/actor_values.h>
#include <osk/actors.h>
#include <osk/types.h>
#include <osk/utf8.h>

#ifdef __cplusplus
extern "C" {
#endif

struct OskWorldCell;
struct OskCellRef;

#define OSK_FORM_GOLD 0x0000000Fu   /* MISC Gold001 */
#define OSK_FORM_PLAYER 0x00000014u /* PlayerRef */

/* ------------------------------------------------------------------ item database */
typedef enum OskItemKind {
    OSK_ITEM_NONE = 0,
    OSK_ITEM_WEAPON,
    OSK_ITEM_ARMOR,      /* ARMO: armour, clothing, jewellery, shields */
    OSK_ITEM_AMMO,
    OSK_ITEM_POTION,     /* ALCH without the food/poison flags */
    OSK_ITEM_FOOD,       /* ALCH flag 0x2 */
    OSK_ITEM_POISON,     /* ALCH flag 0x20000 */
    OSK_ITEM_INGREDIENT,
    OSK_ITEM_BOOK,
    OSK_ITEM_KEY,
    OSK_ITEM_SOULGEM,
    OSK_ITEM_MISC,
    OSK_ITEM_GOLD,
    OSK_ITEM_LIGHT,      /* carryable LIGH (torches, flag 0x2) */
    OSK_ITEM_SCROLL,     /* SCRL */
    OSK_ITEM_KIND_COUNT
} OskItemKind;

/* Inventory screen categories. */
typedef enum OskItemCategory {
    OSK_ICAT_ALL = 0,
    OSK_ICAT_WEAPONS,    /* weapons + ammo */
    OSK_ICAT_APPAREL,
    OSK_ICAT_POTIONS,    /* potions + poisons */
    OSK_ICAT_FOOD,
    OSK_ICAT_INGREDIENTS,
    OSK_ICAT_BOOKS,
    OSK_ICAT_KEYS,
    OSK_ICAT_MISC,       /* misc, soul gems, gold */
    OSK_ICAT_COUNT
} OskItemCategory;

typedef struct OskItemEffect {
    u32 mgef;            /* MGEF form id */
    f32 magnitude;
    u32 duration;        /* seconds (0 = instant) */
} OskItemEffect;

#define OSK_ITEM_EFFECTS 8 /* the Archmage's robes have seven */
#define OSK_MADE_EFFECTS 4 /* of what the player made; in saved games */
typedef struct OskItemInfo {
    u32 form;
    u32 fourcc;          /* record type ('WEAP', ...), 0 unknown */
    u8 kind;             /* OskItemKind */
    u8 anim_type;        /* WEAP DNAM animation type (0 h2h, 1 sword, 2 dagger, 3 axe, 4 mace, 5 2h sword, 6 2h axe, 7 bow, 8 staff, 9 crossbow);
                          * SCRL: 1 = for both hands (ETYP) */
    u8 effect_count;
    u8 playable;         /* 0 for what the game marks as not playable (a giant's club, a draugr's helmet) and skins: never shown */
    u32 flags;           /* ALCH ENIT flags, BOOK DATA flags, AMMO flags, MISC OSK_RMISC_* */
    char name[OSK_NAME_LEN];
    f32 weight;
    s32 value;
    f32 damage;          /* WEAP DATA damage, AMMO damage */
    f32 reach, speed;    /* WEAP */
    f32 armor_rating;    /* ARMO DNAM / 100 */
    u32 biped;           /* ARMO biped slots (bit 2 body, 0 head, 1 hair, 3 hands, 7 feet, 9 shield, ...) */
    u32 armor_type;      /* 0 light, 1 heavy, 2 clothing */
    u32 addon;           /* first ARMA (3rd-person model) */
    u64 model_key;       /* world model */
    OskItemEffect effects[OSK_ITEM_EFFECTS];
    u32 enchantment;     /* WEAP/ARMO EITM or OskMadeItem.ench (0 = none) */
    s32 base_value;      /* the record's own; value has what improving and an enchantment add as well */
    s32 ench_value;      /* what the enchantment adds to it */
} OskItemInfo;

/* Opens the record tables from the mounted paks (records.osk, actor_records.osk). Returns OSK_OK even when tables
 * are missing (reduced functionality, logged once). Idempotent. */
OskResult osk_items_init(void);
void osk_items_shutdown(void);
/* Kind of a form from the resident key columns (no IO). OSK_ITEM_NONE = not an item (or unknown). */
u8 osk_items_kind(u32 form);
int osk_items_is_container(u32 base_form); /* CONT */
int osk_items_is_npc(u32 base_form);       /* NPC_ */
/* Row data (cached; the first lookup of a form reads one row + its name). Returns 1 when the form is a known item;
 * unknown forms still fill a MISC placeholder and return 0. */
int osk_items_get(u32 form, OskItemInfo *out);
int osk_items_get_plain(u32 form, OskItemInfo *out); /* the same, a name of a quest's not filled in: cheap */
f32 osk_items_weight(u32 form, u32 *kind, s32 *armor_type); /* of one; remembered for all that a bag can hold (kind, armor_type: as OskItemInfo, may be NULL) */
/* Survival Mode: while it is on, arrows, bolts and lockpicks have a weight */
void osk_items_set_survival(int on);
int osk_items_survival(void);
f32 osk_item_warmth(u32 form); /* what wearing it gives (0 for jewelry and whatever is no clothing) */
/* a name with a quest's in it ("Letter from <Alias=Enemy>"); `gen` changes whenever the names may (NULL: asked every time) */
void osk_items_set_name_fn(void (*fn)(u32 form, char *name, u32 cap), u32 (*gen)(void));
u32 osk_items_names_made(void); /* how often `fn` was asked (tests) */
int osk_item_shown(u32 form); /* 0 = not playable: in no list, nobody can take it. Scripts may still give it to the player (cuffs) */
const char *osk_item_kind_name(u8 kind);
const char *osk_item_category_name(u32 cat);
int osk_item_in_category(u8 kind, u32 cat);
/* Container base data: name + CONT flags. Returns 1 when found. */
int osk_items_container_info(u32 cont_form, char *name, u32 cap, u32 *flags);
/* Keywords of an item (of the base of a thing the player made). Returns how many were written. */
u32 osk_items_keywords(u32 form, u32 *out, u32 cap);
/* Display name of an NPC_: its own (FULL), else its template's (soldiers, guards and bandits are named by theirs). An
 * NPC_ template is followed here; one that is a levelled list was resolved offline, see osk_items_set_npc_look_fn.
 * Returns 0 (and "") for a nameless one. */
int osk_items_npc_name(u32 npc_form, char *name, u32 cap);
/* Where the 'NPCA' rows are (the actor module has them in memory: osk_actors_npc_look). NULL = NPC_ templates only. */
void osk_items_set_npc_look_fn(const OskRecNpcLook *(*fn)(u32 npc));
/* What an NPC_ carries where its templates lead to a levelled list, and the weapon and shield (its inventory's) it was seen
 * with (osk_actors_npc_carries): all are on its body (osk_loot_resolve_npc). NULL = its NPC_ templates only. */
void osk_items_set_npc_carries_fn(void (*fn)(u32 npc, u32 *inventory, u32 *weapon, u32 *shield));
/* 3rd-person male model key of an armour (ARMA MOD2, weight-slider variant _1 applied) and whether it exists in the
 * mounted paks. Returns 0 when unknown. */
u64 osk_items_armor_model(u32 armo_form, int first_person);
/* The paths of all it puts on one of that race (0 = any) and sex: a hooded robe is two. biped: the slots they take. */
#define OSK_ITEM_PATH 220
u32 osk_items_armor_paths(u32 armo_form, u32 race, int female, int first_person, char (*path)[OSK_ITEM_PATH], u32 cap, u32 *biped);

/* ---- things the player made: potions, improved and enchanted gear. Each has a form id of its own that the item
 * database knows like any other; osk_item_base() is the record it was made from. */
#define OSK_FORM_MADE 0xFF800000u
#define OSK_MADE_MAX 1024
typedef struct OskMadeItem { /* compared as bytes: clear it first */
    u32 base;
    u8 kind;             /* OskItemKind, 0 = the base's */
    u8 quality;          /* 0 as bought, 1 fine .. 6 legendary; on */
    u8 n, pad;           /* effects */
    s32 value;           /* 0 = the base's */
    OskItemEffect fx[OSK_MADE_EFFECTS];
    u32 ench;            /* ENCH put on it, 0 = the base's */
    u32 ench2;           /* second ENCH (Extra Effect perk), 0 = none */
    f32 max_charge;      /* weapon enchantment max charge (0 = default from ENCH) */
    f32 charge_cost;     /* weapon enchantment charge cost per strike (0 = auto) */
    char name[44];       /* "" = the base's */
} OskMadeItem;
u32 osk_items_make(const OskMadeItem *m);   /* its form (the same thing made twice has one form); 0 = no room */
const OskMadeItem *osk_item_made(u32 form); /* NULL = an ordinary thing */
u32 osk_item_base(u32 form);
void osk_item_preview(const OskMadeItem *m, OskItemInfo *out); /* what making it would give */
u32 osk_item_quality(f32 skill, int perk);  /* how well the player improves things at a Smithing level */
/* What the player knows: enchantments (base ENCH forms) and the effects of ingredients (a bit for each). */
int osk_ench_known(u32 ench);
void osk_ench_learn(u32 ench);
u32 osk_ench_list(u32 *out, u32 cap);
u32 osk_ingr_known(u32 form);
void osk_ingr_learn(u32 form, u32 effects);
void osk_made_reset(void);
u32 osk_made_save(void *dst, u32 cap);      /* 'MADE'; load it before every inventory */
OskResult osk_made_load(const void *src, u32 size);

typedef struct OskItemDbStats {
    u32 tables;          /* tables opened */
    u32 cache_hits, cache_misses, row_reads;
    u32 key_bytes;       /* resident key columns */
} OskItemDbStats;
void osk_items_stats(OskItemDbStats *out);

/* ------------------------------------------------------------------ inventories */
enum {
    OSK_INVF_EQUIPPED = 1u << 0,
    OSK_INVF_QUEST = 1u << 1,  /* quest item: cannot be dropped / stored */
    OSK_INVF_STOLEN = 1u << 2, /* taken from an owned container / ref */
    OSK_INVF_EQUIP_R = 1u << 3,/* equipped in right hand (weapons / scrolls) */
    OSK_INVF_EQUIP_L = 1u << 4,/* equipped in left hand (offhand weapon / shield / torch / scroll) */
    OSK_INVF_GIVEN = 1u << 5,  /* on somebody: handed over by the player or a script, not from its lists (osk_loot_give) */
    OSK_INVF_LAID = 1u << 6,   /* the same on one who was dead by then: nobody puts it on */
    OSK_INVF_EXTRA_MASK = 0xF000u /* with `pad`: the stack's extra data (osk_inv_stack_extra); not for callers */
};

typedef struct OskInvStack {
    u32 form;
    s32 count;
    u16 flags;           /* OSK_INVF_* */
    u8 kind;             /* OskItemKind */
    u8 pad;              /* extra data, see OSK_INVF_EXTRA_MASK; 0 in a stack made by hand */
} OskInvStack;           /* 12 B */

/* Extra data: what one particular item has over the others of its form (the original's ExtraDataList). It lives in a
 * pool shared by all inventories and dropped piles; a stack with none costs nothing. Items with different extra data do
 * not stack; a stack's data moves with it (transfer, drop, save) and goes when the stack goes. */
enum { /* OskItemExtra.has: which fields count */
    OSK_XD_CHARGE = 1u << 0,      /* ExtraCharge: charge left in an enchanted weapon (absent = full) */
    OSK_XD_SOUL = 1u << 1,        /* ExtraSoul: soul in this gem, 1..5 */
    OSK_XD_OWNER = 1u << 2,       /* ExtraOwnership: the NPC_ / FACT it belongs to */
    OSK_XD_POISON = 1u << 3,      /* ExtraPoison: ALCH and the doses left */
    OSK_XD_NAME = 1u << 4,        /* ExtraTextDisplayData: a name of its own */
    OSK_XD_HEALTH = 1u << 5,      /* ExtraHealth: tempering, 1.1 fine .. 1.6 legendary and on */
    OSK_XD_CANNOT_WEAR = 1u << 6, /* ExtraCannotWear: cannot be equipped */
    OSK_XD_OUTFIT = 1u << 7,      /* ExtraOutfitItem: part of the outfit an actor was given */
    OSK_XD_DROPPER = 1u << 8,     /* ExtraItemDropper: the reference that dropped it (goes when it is picked up) */
    OSK_XD_LEVELED = 1u << 9,     /* ExtraLeveledItem: the LVLI it came from and the level that was rolled for */
    OSK_XD_ZONE = 1u << 10        /* ExtraEncounterZone: ECZN */
};
typedef struct OskItemExtra { /* clear it first */
    u32 has;             /* OSK_XD_* */
    f32 charge;
    f32 health;
    u32 owner;
    u32 poison;
    u32 dropper;
    u32 leveled;
    u32 zone;
    u16 level;
    u8 poison_doses;
    u8 soul;
    char name[44];
} OskItemExtra;          /* 80 B */
#define OSK_XD_MAX 1023  /* items with extra data at a time, everywhere */

typedef struct OskInventory {
    OskInvStack *s;
    u16 n, cap;
    u32 revision;        /* bumped on every change */
} OskInventory;

void osk_inv_init(OskInventory *inv, OskInvStack *storage, u32 cap);
void osk_inv_clear(OskInventory *inv);
/* Adds count (> 0) of form. Stacks merge by form + STOLEN/QUEST flags. Returns the count added (0 when full). */
s32 osk_inv_add(OskInventory *inv, u32 form, s32 count, u16 flags);
/* Removes up to count; unequips and drops the stack at 0. Returns the count removed. */
s32 osk_inv_remove(OskInventory *inv, u32 form, s32 count);
/* Removes up to count from exact stack index `idx` (preserving stolen/plain separation). Returns count removed. */
s32 osk_inv_remove_at(OskInventory *inv, u32 idx, s32 count);
s32 osk_inv_count(const OskInventory *inv, u32 form);
int osk_inv_find(const OskInventory *inv, u32 form); /* first stack index, -1 */
f32 osk_inv_weight(const OskInventory *inv);         /* gold weighs 0 */
/* Effective carry weight honoring the perk entries ("Mod Armor Weight", the player's own inventory) and weightless equipped Heavy (Conditioning) / Light (Unhindered) / all (Steed Stone) armor. */
f32 osk_inv_carry_weight(const OskInventory *inv, int weightless_heavy, int weightless_light);
/* Stack indices of a category, sorted (equipped first, then by name). Returns the count. */
u32 osk_inv_list(const OskInventory *inv, u32 category, u16 *out, u32 cap);
/* Moves count of stack `idx` from src to dst (keeps the stolen flag; equipped is cleared). Returns moved. */
s32 osk_inv_transfer(OskInventory *src, u32 idx, s32 count, OskInventory *dst, u16 add_flags);

/* Extra data of a stack. Returns its `has` (0 = none; out, optional, is cleared then). */
u32 osk_inv_stack_extra(const OskInvStack *s, OskItemExtra *out);
/* Gives one item of stack idx this extra data (NULL or has = 0: takes it away). With more than one in the stack that
 * item is split off, with the stack's equipped flags. Returns the item's stack index, -1 when there is no room. */
int osk_inv_set_extra(OskInventory *inv, u32 idx, const OskItemExtra *x);
/* Makes one item of stack idx this form, in place: it keeps its owner's marks, the hand that holds it and its extra data but
 * for drop (OSK_XD_*). Returns its stack index, -1 when there is no room to take it out of its stack (nothing changes). */
int osk_inv_remake(OskInventory *inv, u32 idx, u32 form, u32 drop);
/* osk_inv_add of items that have extra data (NULL = none). They join a stack with the same data. */
s32 osk_inv_add_extra(OskInventory *inv, u32 form, s32 count, u16 flags, const OskItemExtra *x);
/* osk_items_get of this very item: its own name, its tempering. */
int osk_inv_stack_info(const OskInvStack *s, OskItemInfo *out);
u32 osk_inv_extra_used(void);
/* Tempering grade (OskMadeItem.quality: 1 fine .. 6 legendary) <-> ExtraHealth. */
u32 osk_item_health_quality(f32 health);
f32 osk_item_quality_health(u32 quality);

/* ---- the player ---- */
#define OSK_INV_PLAYER_CAP 1024
#define OSK_INV_WORN_MAX 16
OskInventory *osk_inv_player(void);
/* Starting gear (G1's set): Iron Sword, Iron Armor, Iron Gauntlets, Iron Boots, Iron Helmet, Iron Shield, all equipped. */
void osk_inv_player_reset(void);
/* Optional perk predicate for inventory runtime (Experimenter, Concentrated Poison, etc.). */
void osk_inv_set_perk_fn(int (*fn)(u32 perk));
/* Is a thing the player carries (base form) a quest's own item? The quest system knows; not kept in the stack, as the item
 * is free again when the quest ends. osk_inv_quest_item: can't be dropped, stored, sold or given away. */
void osk_inv_set_quest_item_fn(int (*fn)(u32 base));
int osk_inv_quest_item(const OskInvStack *s);
void osk_inv_set_quest_place_fn(int (*fn)(u32 base, u32 container));
int osk_inv_stays(const OskInvStack *s, u32 container); /* a quest item, and not one that belongs into this container */
/* Told when the player sold something to a merchant (`to`: the chest or person that has it now) or dropped it (0). */
void osk_inv_set_left_fn(void (*fn)(u32 form, s32 count, u32 to));
void osk_inv_left(u32 form, s32 count, u32 to);
/* The player's perk entries (game/perk_engine.h; NULL = none, the perk_fn is asked instead). They decide how much a worn
 * piece of armour weighs, how many hits a poison lasts, what eating an ingredient teaches and what a soul gem puts back. `o`
 * stays the caller's. */
struct OskPerkOwner;
void osk_inv_set_perks(const struct OskPerkOwner *o);
/* Optional: the charge a weapon holds when full (WEAP EAMT), 0 none, ~0 unknown (then the enchantment's own amount). */
void osk_inv_set_charge_fn(u32 (*fn)(u32 weapon_base));
/* Optional skill value callback (Skyrim AV index -> effective skill) for weapon enchantment charge drain scaling. */
void osk_inv_set_skill_fn(f32 (*fn)(int av));
/* Told what eating a raw ingredient teaches (Alchemy, base skill use). */
void osk_inv_set_resist_fn(f32 (*fn)(s32 av)); /* how much of a harmful effect gets through the player's resistance to it */
void osk_inv_set_learnt_fn(void (*fn)(int av, f32 xp));

typedef struct OskInvEquipStats {
    u32 weapon;          /* right-hand WEAP form (0 = unarmed) */
    f32 weapon_damage, weapon_weight, weapon_reach, weapon_speed;
    u32 weapon_anim;
    u32 shield;          /* ARMO form with biped bit 9 (0 none) */
    f32 armor_rating;    /* sum of worn ARMO (shield included) */
    u32 armor_pieces;    /* worn armour pieces with a rating (fArmorBaseFactor) */
    f32 equip_weight;    /* weapon + worn apparel */
    u32 ammo, ammo_count; /* AMMO form (0 none) */
    f32 ammo_damage;
    u32 worn[OSK_INV_WORN_MAX]; /* worn ARMO forms (excluding the shield) */
    u32 worn_count;
    u32 revision;
    /* Extended dual-wield / torch / scroll slots */
    u32 offhand_weapon;  /* left-hand 1H WEAP form (0 none) */
    f32 offhand_damage, offhand_weight, offhand_reach, offhand_speed;
    u32 offhand_anim;
    u32 torch;           /* equipped carryable LIGH form in left hand (0 none) */
    u32 scroll, offhand_scroll; /* SCRL in the right and the left hand (0 none) */
    u8 dual_wield;       /* 1 = both weapon and offhand_weapon equipped */
    u8 pad_e[3];
} OskInvEquipStats;

/* Equips (on = 1) or unequips a stack's form. Weapons (including crossbows), shields, armour, ammo, torches, scrolls.
 * Two-handed weapons unequip the shield/offhand/torch and the reverse. Armour sharing a biped slot is unequipped.
 * Returns OSK_OK, OSK_ERR_NOT_FOUND (not carried) or OSK_ERR_UNSUPPORTED. */
OskResult osk_inv_equip(u32 form, int on);
/* Hand-targeted equip: hand 0 = right (default), hand 1 = left (dual-wield 1H weapons, shields, torches, scrolls). */
OskResult osk_inv_equip_hand(u32 form, int hand, int on);
void osk_inv_empty_hands(void); /* weapon, shield, torch: bare fists */
/* A spell comes into a hand (0 right, 1 left): what it held goes, a two-handed weapon from either. 1 = something went. */
int osk_inv_free_hand(int hand);
int osk_inv_two_handed(u32 form); /* 1: a weapon that takes both hands (greatsword, axe and hammer, bow, crossbow) */
/* The same for the item of one stack of the player's (two swords of one form can differ in charge, poison, name). */
OskResult osk_inv_equip_stack(u32 idx, int hand, int on);
int osk_inv_is_equipped(u32 form);
void osk_inv_equip_stats(OskInvEquipStats *out);
/* What the hands held before something took both, and get back (hands.c). Hands: 1 left, 2 right, 3 both. */
typedef struct OskInvSpellHands {
    u32 (*held)(int hand, int *both); /* 0 left, 1 right: the spell there, 0 none; *both: it is one for both hands */
    int (*hold)(u32 spell, int left);
} OskInvSpellHands;
void osk_inv_set_spell_hands(const OskInvSpellHands *f);
int osk_inv_hands_of(u32 form);             /* which hands an item takes of itself: 3 both, 1 the left (shield, torch), 2 either, 0 none */
u32 osk_inv_hands_take(int hands);          /* before something goes there; returns what the other hand gets back when it is done */
void osk_inv_hands_give(u32 form, int left);
void osk_inv_hands_back(void);              /* what took both hands was put away or is gone */
void osk_inv_hands_hush(int on);            /* while hands are emptied for something else: nothing is kept or comes back */
void osk_inv_hands_forget(void);
void osk_inv_hands_kept(u32 kept[2]);       /* (left, right; for the save) */
void osk_inv_hands_keep(const u32 kept[2]);
u32 osk_inv_equip_revision(void); /* changes whenever the equipped set changes */

/* Consumables: drinks/eats one (potion, food, ingredient) or applies a poison to the equipped weapon.
 * Returns OSK_OK, OSK_ERR_NOT_FOUND, or OSK_ERR_UNSUPPORTED (not consumable / no weapon equipped for poison). */
OskResult osk_inv_use(u32 form);
void osk_inv_set_found_fn(void (*fn)(u32 form, u32 mgef)); /* eating an ingredient has shown the player this effect of it */
void osk_inv_set_used_fn(void (*fn)(u32 form, const OskItemEffect *fx, u32 n)); /* eaten or drunk: the effects that began */
/* Advances active restore/damage/buff effects; adds this frame's health/magicka/stamina delta to delta[3]. Instant
 * effects are returned on the first tick (dt may be 0, e.g. while the menu is open). Returns the active count. */
u32 osk_inv_effects_tick(f32 dt, f32 delta[3]);
/* What the player is under of what he drank, ate and wears: for the list of active effects. */
typedef struct OskInvEffect { u32 form, mgef; f32 mag, left; /* 0: as long as it is worn */ } OskInvEffect;
u32 osk_inv_effect_list(OskInvEffect *out, u32 cap);
/* Restore actor value of a magic effect: 0 health, 1 magicka, 2 stamina, -1 not a restore effect. */
int osk_item_effect_av(u32 mgef);

/* Aggregated runtime bonuses from worn armor enchantments and/or active consumable buffs. */
typedef struct OskInvEnchBonuses {
    f32 av_mod[OSK_AV_NAMED_COUNT]; /* flat AV modifiers (Health, Magicka, Stamina, CarryWeight, Resist*, Skills, etc.) */
    f32 school_cost_pct[5];         /* Alteration..Restoration spell cost reduction % (e.g. 25 = 25% cheaper) */
    f32 weapon_dmg_pct[3];          /* One-Handed, Two-Handed, Archery Fortify damage % */
    f32 school_power_pct[5];        /* Alteration..Restoration potions: +% duration (Alteration, Conjuration) or magnitude */
    f32 armor_taken_pct[2];         /* Heavy, Light Armor potions: -% damage taken in that armor */
    f32 fortify_smithing;           /* +% Smithing improvement */
    f32 fortify_alchemy;            /* +% Alchemy potion strength */
    f32 fortify_barter;             /* +% Barter better prices */
    f32 fortify_block;              /* +% Block */
    f32 fortify_sneak;              /* +% Sneak */
    f32 fortify_lockpicking;        /* +% Lockpicking */
    f32 fortify_pickpocket;         /* +% Pickpocket */
    f32 regen_mult_pct[3];          /* +% Health/Magicka/Stamina regen rate */
    f32 muffle;                     /* 0..1 noise reduction (1 = silent) */
    u8 waterbreathing;
    u8 invisibility;
    u8 pad[2];
} OskInvEnchBonuses;

int osk_inv_effect_school(void); /* while perks are asked about a potion or a worn enchantment: the actor value of its school, 0 none; else -1 */
void osk_inv_ench_bonuses(OskInvEnchBonuses *out);       /* worn armor enchantments only */
void osk_inv_consumable_bonuses(OskInvEnchBonuses *out); /* active timed potion/food buffs only */
void osk_inv_total_bonuses(OskInvEnchBonuses *out);      /* worn armor enchantments + active consumable buffs */
/* Reads and clears pending instant cure flags triggered by Cure Disease / Cure Poison potions. */
void osk_inv_consume_cures(u32 *cured_disease, u32 *cured_poison);
/* Breaks active consumable Invisibility (e.g. on attack/activate). */
void osk_inv_break_invisibility(void);
u32 osk_inv_end_effects(void); /* all that was eaten and drunk; how many there were */

/* Charge and poison belong to one weapon, not to its form: these find it by form, the one in the hand first. */
/* Active weapon poison queries & consumption (default: the active equipped weapon). */
u32 osk_inv_weapon_poison(u32 *poison_form, u32 *charges_left, OskItemEffect *out_fx, u32 max_fx);
u32 osk_inv_weapon_poison_for(u32 weapon_form, u32 *poison_form, u32 *charges_left, OskItemEffect *out_fx, u32 max_fx);
u32 osk_inv_weapon_consume_poison(OskItemEffect *out_fx, u32 max_fx);
OskResult osk_inv_apply_poison(u32 weapon_form, u32 poison_form);

/* Soul gem & Azura's Star / Black Star helpers. */
u8 osk_inv_soulgem_soul_level(u32 soulgem_form); /* also finds a gem of the player's that has the soul as extra data */
u8 osk_inv_stack_soul(const OskInvStack *s);
/* Consumes one filled soul gem (emptying Azura's Star / Black Star in place instead of removing it). Returns 1 on success. */
int osk_inv_soulgem_consume(u32 soulgem_form);
/* Captures a trapped soul into the smallest fitting empty soul gem in player inventory (black souls require Black Soul Gem / Black Star). */
int osk_inv_soul_trap_capture(u32 soul_level, int is_black, u32 *out_gem_form);

/* Weapon enchantment charge & strike-trigger API. */
typedef struct OskWeaponStrikeResult {
    f32 health_dmg, magicka_dmg, stamina_dmg;
    f32 absorb_health, absorb_magicka, absorb_stamina;
    f32 fire_dmg, frost_dmg, shock_dmg;
    f32 soul_trap_s, paralyze_s, fear_level, turn_undead_level;
    u8 triggered_ench, triggered_poison, depleted, pad;
    u32 effect_count;
    OskItemEffect effects[OSK_ITEM_EFFECTS * 2]; /* the enchantment's, then the poison's */
    u32 ench, poison, ench_effects; /* the ENCH, the ALCH; how many of `effects` are the enchantment's */
} OskWeaponStrikeResult;

/* Returns 1 when `weapon_form` is enchanted and has a charge: one that holds none (TESV.exe 0x44ffd0: no amount of its own, as bound
 * weapons and the Ebony Blade) shows none, is not recharged, and works as long as a strike costs nothing. */
int osk_inv_weapon_charge(u32 weapon_form, f32 *cur, f32 *max_charge, f32 *cost_per_use);
/* Triggers weapon enchantment (draining charge) and/or active weapon poison on strike. Returns 1 if anything triggered. `depleted`: what
 * is left does not suffice for this strike, or for none after it. */
int osk_inv_weapon_strike(u32 weapon_form, OskWeaponStrikeResult *out);
int osk_inv_weapon_strike_hand(u32 weapon_form, int hand, OskWeaponStrikeResult *out); /* hand 0 right, 1 left */
/* Charge of the player's `weapon_form` in `hand` (as above; -1 any): what it has and its most, the charge a use takes
 * (osk_ench_cost); and takes `spend` off first (a staff's casts). Returns 0 when it has no enchantment. */
int osk_inv_weapon_charge_hand(u32 weapon_form, int hand, f32 spend, f32 *cur, f32 *max_charge, f32 *cost_per_use);
/* Charge one strike uses: cost x (1 - (skill x fMagicCasterPCSkillCostBase) ^ fMagicPCSkillCostScale) x (1 - fortify). `skill` is
 * that of the enchantment's school, `school_fortify` 0..1 what Fortify <School> takes off. */
f32 osk_ench_charge_drain(f32 cost, f32 skill, f32 school_fortify);
/* Charge a strike uses for a weapon enchanted by the player (TESV.exe 0x59b660): fEnchantingSkillCostMult x cost ^
 * fEnchantingCostExponent x (1 - (skill x fEnchantingSkillCostBase) ^ fEnchantingSkillCostScale), skill = Enchanting. */
f32 osk_ench_crafted_cost(f32 effects_cost, f32 enchanting_skill);
/* Gold value of an enchanted item (0x59b0c0): its own + fEnchantmentPointsMult x the maximum charge +
 * fEnchantmentEffectPointsMult x the enchantment's cost. Something without a value stays without one. */
f32 osk_ench_item_value(f32 base_value, f32 max_charge, f32 ench_cost);
/* The cost of a magic effect in a thing (0x4032f0, 0x59bd10), and of a whole enchantment (0x406ef0): its record's where that is
 * flagged as set by hand, else the sum of its effects'. */
f32 osk_item_effect_cost(u32 mgef, f32 magnitude, u32 duration);
f32 osk_ench_cost(u32 ench);
/* What an enchantment adds to a value (0x475450): weapons and staves by charge and cost, what is worn by the cost alone. */
s32 osk_ench_value_added(int worn, f32 max_charge, f32 ench_cost);
/* The value of something improved to that health (0x59b960). */
f32 osk_item_health_value(f32 value, f32 health);
/* Recharges `weapon_form` using a filled soul gem `soulgem_form` from player inventory. */
OskResult osk_inv_weapon_recharge(u32 weapon_form, u32 soulgem_form);
f32 osk_inv_recharge_amount(u32 weapon_form, u32 soul); /* what a gem with this soul (1..5) gives back to it */
/* The player killed `target_ref` (of this level) with this enchanted weapon: Soul Siphon recharges it with a share of the
 * soul. hand as in osk_inv_weapon_strike_hand. Returns the charge it got. */
f32 osk_inv_weapon_soul_siphon(u32 weapon_form, int hand, u32 target_ref, u32 target_level);

/* ------------------------------------------------------------------ loot (CONT / NPC_ / OTFT / LVLI) */
u32 osk_loot_seed(u32 ref);  /* deterministic per-ref seed */
/* Resolves a levelled item list `count` times into out (player level `level`, default 1). Returns stacks added. */
u32 osk_loot_resolve_lvli(u32 lvli, s32 count, u32 *seed, u32 level, OskInventory *out);
/* Adds an item or levelled list entry (LVLI resolved, others added as-is). */
u32 osk_loot_add_entry(u32 form, s32 count, u32 *seed, u32 level, OskInventory *out);
u32 osk_loot_resolve_container(u32 cont_form, u32 seed, u32 level, OskInventory *out);
/* NPC_ inventory (CNTO, following "use inventory" templates), worn outfit (DOFT) and death item (INAM). */
u32 osk_loot_resolve_npc(u32 npc_form, u32 seed, u32 level, OskInventory *out);

/* Saves from before issue #29 hold levelled lists as items (the player's, in containers, dropped): each becomes what it gives at
 * osk_loot_level(). Call it once the loaded game's level is known. Returns how many there were. */
u32 osk_loot_unlist(void);
/* Takes the gear that is not playable (osk_item_shown) out of the player's bag and the containers a save holds. Returns the stacks. */
u32 osk_loot_drop_hidden(void);
int osk_items_is_list(u32 form); /* LVLI: osk_inv_add adds what it gives, never the list */

/* ---- people from levelled lists (dress.c). Who somebody is, at which level, is for the game to say (osk_quest_person);
 * what the lists then give it is rolled from its reference, so what it wears and holds is what its body has. ---- */
typedef struct OskDressWho {
    u32 ref, inventory;  /* whose items and outfit: an NPC_ */
    u32 level;           /* for the lists */
    u32 own_level;       /* its own: for a weapon, where no list gives one yet at `level` */
    u32 race, armor_race;
    f32 weight;          /* 0..100: which build of a piece */
    u8 female, bow;      /* fights with a bow if it has one */
    u8 left;             /* only what is still on it (osk_loot_has): it was robbed */
    const u32 *given;    /* what the player and scripts gave it besides: worn and taken up where it is better (osk_loot_given) */
    u32 given_n;
    u8 follows;          /* goes with the player: only then armour and clothes that were given are put on (anybody takes up a weapon) */
    const u32 *on, *off; /* what scripts put on it, over what is there, and took off it (Actor.EquipItem, UnequipItem) */
    u32 on_n, off_n;
} OskDressWho;
#define OSK_DRESS_WORN 24
#define OSK_DRESS_HELD 3
typedef struct OskDress {
    u32 worn[OSK_DRESS_WORN][4]; /* as the mesh entries of 'NPCA': key lo, key hi, biped slots, ARMA */
    u32 held[OSK_DRESS_HELD][4]; /* as 'ATTA': key lo, key hi, bone, WEAP / ARMO / AMMO */
    u32 worn_n, held_n, covered;
    u32 weapon, shield, ammo, staff;
    u32 missing; /* (left) so many things were taken from it */
    u32 wears[OSK_DRESS_WORN], wears_n; /* the pieces themselves (ARMO), a shield in hand is not among them */
    u32 gained;  /* so many of the things it was given are on it or in its hands */
} OskDress;
/* Is there a weapon or something to wear among its levelled items? */
int osk_items_levelled_gear(u32 npc);
int osk_loot_dress(const OskDressWho *who, OskDress *out);
void osk_loot_set_outfit_fn(u32 (*fn)(u32 ref)); /* the outfit scripts gave somebody (Actor.SetOutfit), 0 = its own: worn, and on its body */
/* What a creature of that race looks like with one piece on: rows as OskDress.worn; the slots it takes in *covered. */
u32 osk_items_worn_by(u32 armo, u32 race, int female, u32 (*out)[4], u32 cap, u32 *covered);
/* Who the body is: inventory = whose things are on it (0: as osk_loot_resolve_npc has it, at `level`), base and entry where
 * its death item is looked for, and the weapon and shield it was seen with. Returns 0 when not known. */
typedef struct OskLootPerson { u32 base, entry, inventory, level, weapon, shield; } OskLootPerson;
typedef int (*OskLootPersonFn)(u32 ref, u32 base, OskLootPerson *out);
void osk_loot_set_person_fn(OskLootPersonFn fn);

/* Container / corpse store: only contents that were opened live here; untouched containers are re-resolved. */
#define OSK_CONT_MAX 2048 /* (it was 256: the main quest alone changes about 150, and then the player's own chest could go) */
#define OSK_CONT_STACKS 512 /* at most; a container takes of the shared pool what it needs, inv->s moves when it grows */
enum { OSK_CONT_KIND_CONTAINER = 0, OSK_CONT_KIND_CORPSE = 1, OSK_CONT_KIND_PILE = 2 };
/* Sets/reads the player/encounter level used by osk_loot_open() (default 1). */
void osk_loot_set_level(u32 level);
u32 osk_loot_level(void);
/* Optional global evaluator for LVLI LVLG chance-none globals. */
typedef f32 (*OskLootGlobalFn)(u32 global_form);
void osk_loot_set_global_fn(OskLootGlobalFn fn);
/* Optional: the i-th entry a script added to a levelled list (LeveledItem.AddForm); returns how many there are.
 * Hearthfire's straw reaches the merchants this way. */
typedef u32 (*OskLootAddedFn)(u32 list, u32 i, u32 *form, s32 *level, s32 *count);
void osk_loot_set_added_fn(OskLootAddedFn fn);
/* Opens (resolving on first use) the contents of a container ref (base = CONT form) or a dead actor (base = NPC_).
 * When full, gives up others: untouched ones, corpses, ones that fill up again; what people keep things in last. */
int osk_loot_emptied(u32 ref); /* opened before, with nothing (left) in it */
OskInventory *osk_loot_open(u32 ref, u32 base, u32 kind);
OskInventory *osk_loot_open_level(u32 ref, u32 base, u32 kind, u32 level);
/* Adds what a quest put in a container or on an actor, when its contents are first looked up. */
typedef void (*OskLootExtraFn)(u32 ref, OskInventory *inv, u32 *seed);
void osk_loot_set_extra(OskLootExtraFn fn);
/* The same in an encounter zone (kept with the contents). */
OskInventory *osk_loot_open_zone(u32 ref, u32 base, u32 kind, u32 level, u32 zone);
void osk_loot_peek(u32 ref, u32 base, u32 kind, OskInventory *out); /* what opening it now would find, without opening it */
/* Encounter zones (ECZN) and levelled actors. The level that counts in a zone: the player's between the zone's minimum and
 * maximum (0 = none); below the minimum still the player's when the zone says so. zone 0 or unknown: player_level. */
struct OskRecEczn;
u32 osk_zone_level(const struct OskRecEczn *z, u32 player_level);
u32 osk_zone_level_form(u32 zone, u32 player_level);
/* A placed levelled actor's difficulty (ACHR XLCM): the level its list is rolled for, level x fLeveledActorMult<...>,
 * rounded, at least 1 (TESV.exe 0x420e90). Any other number leaves the level as it is. */
enum { OSK_LVL_EASY = 0, OSK_LVL_MEDIUM = 1, OSK_LVL_HARD = 2, OSK_LVL_VERY_HARD = 3, OSK_LVL_NONE = 4 };
u32 osk_leveled_actor_level(u32 level, int difficulty);
/* The level and zone the contents of an opened container were rolled for. Returns 1 when it is in the store. */
int osk_loot_origin(u32 ref, u32 *level, u32 *zone);
int osk_loot_changed(u32 ref);  /* a container whose contents are not as they were rolled */
void osk_loot_refill(u32 ref);  /* a container that fills up again does */
/* Forgets the contents: the next opening rolls them anew. */
void osk_loot_forget(u32 ref);
/* Marks the container as changed by the player (kept + saved). */
void osk_loot_touch(u32 ref);
/* `form` was put on somebody whose things are known: kept with the stack, so that it is worn where it is better. given: those
 * still there. dead: laid on a body, which puts nothing on (osk_loot_laid says so). */
void osk_loot_give(u32 ref, u32 form, s32 n, int dead);
u32 osk_loot_given(u32 ref, u32 *form, u32 cap);
int osk_loot_laid(u32 ref, u32 form);
/* Somebody was robbed of something worn or held: what is gone is not on the body any more, now and after a load. */
/* The pieces of the outfit somebody whose things are open was given by its record (ExtraOutfitItem). Returns how many. */
u32 osk_loot_outfit(u32 ref, u32 *form, u32 cap);
void osk_loot_rob(u32 ref);
int osk_loot_robbed(u32 ref);         /* 2 = that was said, 1 = it has not all it had perhaps (it was gone through), 0 no */
int osk_loot_has(u32 ref, u32 form);  /* this thing, tempered or not, is there (or nobody has looked yet) */
u32 osk_loot_stored(void);   /* modified containers in the store */

/* ------------------------------------------------------------------ merchants (economy.c)
 * A merchant sells out of the container of a vendor faction (FACT VENC, 'FACX'; 'VEND' of ui_records.osk when the paks
 * are older). Its contents are rolled when the player first trades and again when iDaysToRespawnVendor (2) days have
 * passed, counted in whole days of GameDaysPassed as TESV.exe does (0x55cf60). Saved with the containers (LOOT). */
#define OSK_MERCHANT_MAX 192
#define OSK_MERCHANT_INVESTMENT 500
typedef struct OskMerchantInfo {
    u32 faction;
    u32 chest, base;         /* REFR and its CONT */
    u32 list;                /* FLST of keywords, 0 = trades in everything */
    u16 start_hour, end_hour;
    u8 buys_stolen;          /* a fence */
    u8 not_list;             /* the list names what they do not trade in */
    u8 own;                  /* chest is the merchant: out of his own pack (osk_app_merchant) */
    u8 pad;
} OskMerchantInfo;
int osk_merchant_info(u32 faction, OskMerchantInfo *out); /* 0 = not a vendor faction */
int osk_merchant_open_now(const OskMerchantInfo *m, f32 hour);
/* The player opens the barter menu: rolls new stock and gold when it is time. Returns 1 when it did. */
int osk_merchant_visit(u32 chest, f32 game_days);
/* visit + osk_loot_open: what the merchant has. */
OskInventory *osk_merchant_open(const OskMerchantInfo *m, f32 game_days);
s32 osk_merchant_gold(u32 chest);                 /* of an opened one */
s32 osk_merchant_last_restock(u32 chest);         /* day, -1 = never */
/* Investor: the player pays InvestAmount (500) and the merchant has that much more at every restock from then on.
 * OSK_ERR_UNSUPPORTED: no perk, or done already. OSK_ERR_NOT_FOUND: not enough gold. When the quest's own script does
 * the deal (it sets the store's PerkInvestor<store> global to 0), that alone has the same effect. */
OskResult osk_merchant_invest(u32 chest);
int osk_merchant_invested(u32 chest);
u32 osk_merchant_invest_global(u32 cont);         /* the store's PerkInvestor<store> GLOB, 0 = none */
/* Master Trader: +1000 gold at every restock, for the chests that have LVLI 0x10C1CC (or: GLOB 0x10C1CB set to 0). */
void osk_merchant_set_master_trader(int on);
int osk_merchant_master_trader(void);
/* Will they buy it? Rules of TESV.exe 0x6c3300 / 0x842830: no keys, quest items or unplayable things; a keyword of the
 * list (unless `any_goods`, the Merchant perk); stolen goods only for a fence, or with `any_stolen`, the Fence perk. */
int osk_merchant_buys(const OskMerchantInfo *m, const OskInvStack *s, int any_goods, int any_stolen);
void osk_merchant_player_perks(int *any_goods, int *any_stolen); /* through osk_inv_set_perk_fn */
/* What things cost and bring, as multiples of their value (TESV.exe 0x59b1b0, 0x8446a5): from Speech (over 100 counts),
 * fBarterMax / Min / BuyMin / SellMax, then "Modify Buy Prices" (8) and "Modify Sell Prices" (60) of `buyer` (the player's
 * perk entries with the merchant as their target; NULL = none), then fMinBuyMult and fMaxSellMult. */
struct OskPerkOwner;
void osk_merchant_prices(f32 speech, const struct OskPerkOwner *buyer, u32 merchant_ref, f32 *buy, f32 *sell);

/* Staff enchanter: recipes are the COBJ records of a bench keyword that make a staff out of an unenchanted one. */
typedef struct OskStaffRecipe {
    u32 created;
    u32 blank;               /* the unenchanted staff */
    u32 stone;               /* what is used up with it (a heart stone), 0 = nothing */
    s32 stone_count;
    u32 cobj;
} OskStaffRecipe;
int osk_staff_is_blank(u32 form);                 /* a staff without an enchantment */
u32 osk_staff_recipes(u32 bench_keyword, OskStaffRecipe *out, u32 cap); /* returns how many there are */
/* Takes the ingredients from the player and gives the staff. OSK_ERR_NOT_FOUND = something is missing. */
OskResult osk_staff_craft(const OskStaffRecipe *r);
/* A staff of the player's making: blank + ENCH (its charge and cost) for `stones` of `stone`. Returns its form, 0 = no. */
u32 osk_staff_enchant(u32 blank, u32 ench, u32 stone, s32 stones);

/* ------------------------------------------------------------------ world items */
#define OSK_WITEMS_TAKEN_MAX 16384
#define OSK_WITEMS_INDEX_MAX 2560
#define OSK_WITEMS_DROPPED_MAX 256

enum { OSK_WTARGET_NONE = 0, OSK_WTARGET_ITEM = 1, OSK_WTARGET_CONTAINER = 2, OSK_WTARGET_CORPSE = 3, OSK_WTARGET_DROPPED = 4,
       OSK_WTARGET_USE = 5, /* a bed, a workbench or something to harvest (osk_witems_set_use_fn) */
       OSK_WTARGET_ARROW = 6 /* an arrow standing in the world: ref 0, kind its slot (osk_arrows_pick) */ };
/* OskWorldItemTarget.kind of an OSK_WTARGET_USE */
enum { OSK_WUSE_BED = 1, OSK_WUSE_BENCH,
       OSK_WUSE_PLANT,  /* harvested once, the plant stays */
       OSK_WUSE_PICKUP  /* harvested once and gone: coin purses, hanging game */ };

typedef struct OskWorldItemTarget {
    u32 type;            /* OSK_WTARGET_* */
    u32 ref;             /* REFR / ACHR form id (dropped: 0xFF000000 | slot) */
    u32 base;            /* item / CONT / NPC_ form */
    u8 kind;             /* OskItemKind (items), OSK_WUSE_* */
    u8 owned;            /* owned by someone else: taking = stealing (marker only) */
    u16 pad;
    s32 count;
    f32 dist;            /* along the ray */
    f32 met;             /* where the ray goes into the thing itself, -1 = it passes beside it */
    f32 pos[3];
    u32 cell;            /* CELL form the ref is in, 0 unknown */
    u32 owner;           /* the NPC_ / FACT it belongs to when known (the app): kept as extra data of what is stolen */
} OskWorldItemTarget;

/* Placed things that stand in for one from a levelled list (stand_in.c, osk/actors.h 'XLIB'). table: records.osk's (copied;
 * NULL = older data), level: what a reference's list is rolled for. osk_stand_in: 0 = it is none; else *item is what it is,
 * rolled the first time and remembered (saved), 0 = nothing came of it. osk_placed_count: how many a placed thing is. */
#define OSK_STAND_IN_MAX 3072
void osk_stand_in_init(const void *table, u32 (*level)(u32 ref));
int osk_stand_in(u32 ref, u32 *item);
u32 osk_stand_in_known(u32 ref); /* what it turned out to be, 0 = not rolled, or none */
s32 osk_placed_count(u32 ref);
void osk_stand_in_reset(void);
void osk_stand_in_forget(u32 ref);  /* it is rolled again when its cell loads the next time */
int osk_placed_stays(u32 ref);       /* taken, it never comes back (REFR flag 0x40000000) */
u32 osk_stand_in_save(void *dst, u32 cap);
OskResult osk_stand_in_load(const void *src, u32 size);

/* Places that are as new again (cell_reset.c). osk_cell_comes: a cell is attached, before anything of it is made; hours: how
 * long it takes there (osk_quest_cell_reset_hours), 0 = never. 1 = it is as new: osk_ref_as_new for each of its references.
 * osk_cell_goes: it is detached (changed: osk_ref_changed, or anything else of a reference there); osk_cell_stays: a game is
 * saved with it attached. now: hours of the game's calendar. */
int osk_cell_comes(u32 cell, u32 zone, f32 hours, f32 now_hours);
void osk_cell_goes(u32 cell, u32 zone, int changed, f32 now_hours);
void osk_cell_stays(u32 cell, u32 zone, int changed, f32 now_hours);
int osk_ref_changed(u32 ref);
void osk_ref_as_new(u32 ref, int persistent, int plant);
void osk_cell_reset_due(u32 cell); /* Cell.Reset: as new the next time it is attached, however soon that is */
void osk_cell_reset_forget(void);
u32 osk_cell_reset_save(void *dst, u32 cap);
OskResult osk_cell_reset_load(const void *src, u32 size); /* src NULL: a save without it */

void osk_witems_reset(void);              /* clears the taken set, dropped items and the container store */
/* Cell listener hook (app forwards engine/world READY/UNLOADING events): indexes pickable refs. */
void osk_witems_cell_event(int ready, const struct OskWorldCell *cell);
/* engine/world candidate predicate (world then asks the ref-state callback): OSK_WORLD_CAND_ITEM for a pickable item,
 * OSK_WORLD_CAND_REF for a harvestable that is gone once taken, else 0. */
int osk_witems_ref_candidate(const struct OskCellRef *r);
/* The physics moved ref `ref_index` of ready cell `cell_id`: its pick sphere centre is now `c`. */
void osk_witems_ref_sphere(u32 cell_id, u32 ref_index, const f32 sphere[4]);
void osk_witems_move_ref(u32 cell_id, u32 ref_index, const f32 c[3]);
/* Kind (OSK_WUSE_*) of a base form the player can use, 0 = not such a thing. Set before cells load. */
void osk_witems_set_use_fn(u8 (*fn)(u32 base));
/* The box a reference is in: its bounds in object space and where it is now. 0 = not known (its model is not in yet). The one the
 * crosshair's ray goes into comes before all that it only passes near. */
void osk_witems_set_box_fn(int (*fn)(u32 cell_id, u32 ref_index, u32 ref, f32 mn[3], f32 mx[3], f32 world[12]));
int osk_witems_is_taken(u32 ref);
/* Taken and no longer in the world. A picked OSK_WUSE_PLANT is taken but stands (known once its cell is indexed). */
int osk_witems_is_gone(u32 ref);
void osk_witems_stands(u32 ref); /* this one, taken or not, is such a plant though no cell holds it (a script put it there) */
/* Nearest pickable along the ray within reach that is not behind an occluder: `occluder` = distance of the first
 * static-collision hit along the ray (pass a large value when unknown); hits within max(1.5 r, 40) units before the
 * target's centre do not occlude (its own collision, the cart / basket / shelf it lies in). Items, containers and
 * dropped items; corpses are picked by the caller (actors). A small thing under the crosshair (an item, a harvestable)
 * comes before the container, bed or workbench it lies in, on or in front of. */
int osk_witems_pick(const f32 eye[3], const f32 dir[3], f32 reach, f32 occluder, OskWorldItemTarget *out);
/* Picks up an ITEM / DROPPED target into the player inventory and marks the ref taken. Returns the count taken. */
s32 osk_witems_take(const OskWorldItemTarget *t);
s32 osk_witems_take_to(const OskWorldItemTarget *t, OskInventory *inv); /* somebody else takes it */
/* Marks a ref taken / not taken (scripts, tests). */
void osk_witems_set_taken(u32 ref, int taken);
u32 osk_witems_taken_count(void);
/* The references taken or back since the revision `since` (0 = a change that touches none), a count above max = too many, or not known. */
u32 osk_witems_changes(u32 since, u32 *refs, u32 max);
u32 osk_witems_revision(void);            /* changes when the taken set changes (app re-evaluates world masks) */
/* A script puts one of the player's `item` into the world as the reference `ref` (ObjectReference.DropObject: a weapon on its rack): the
 * one he holds, or any. What it was - improved, enchanted, named - it is again when somebody takes it, this one. 0 = he has none. */
#define OSK_WITEMS_PUT_MAX 256 /* so many that are more than their record says */
int osk_witems_put_ref(u32 ref, u32 item);
u32 osk_witems_put_form(u32 ref);         /* the form such a one is, 0 = as its base */
/* Drops count of a player stack on the ground in front of the player (osk_witems_set_player). Quest items stay.
 * Returns the count dropped. Dropped piles are pickable, drawn by the app and saved. */
s32 osk_witems_drop(u32 stack_idx, s32 count);
typedef struct OskDroppedItem {
    u32 form;
    s32 count;
    f32 pos[3];
    u32 world, cell;
    u16 flags;           /* OSK_INVF_STOLEN kept */
    u16 used;
    u32 from, from_base; /* the weapon that fell out of this one's hand (0: dropped by the player) */
} OskDroppedItem;
/* The weapon `form` falls from the hand of `from` (NPC_ from_base), dead or disarmed. It stays one of their things: who takes it here takes
 * it from them, and it is gone from here once they have it no more. Returns its pile + 1, 0 = no room. */
u32 osk_witems_fallen(u32 from, u32 from_base, u32 form, const f32 pos[3]);
u32 osk_witems_fallen_of(u32 from);       /* its pile + 1, 0 = none */
void osk_witems_fallen_gone(u32 from);    /* it is picked up again */
const OskDroppedItem *osk_witems_dropped(u32 i); /* i < OSK_WITEMS_DROPPED_MAX, NULL if free */
u32 osk_witems_dropped_extra(u32 i, OskItemExtra *out); /* as osk_inv_stack_extra; the dropper is the player */
/* Changes each time something is dropped into pile i this session (the app lets it fall); 0 for loaded piles. */
u32 osk_witems_drop_serial(u32 i);
/* Pile i came to rest elsewhere (it fell): picked and saved there. */
void osk_witems_set_dropped_pos(u32 i, const f32 pos[3]);
/* The player's feet position, heading and space (world = exterior world or 0, cell = interior cell or 0): dropped
 * item placement and picking. The app calls it every frame. */
void osk_witems_set_player(const f32 pos[3], f32 heading, u32 world, u32 cell);

typedef struct OskWitemsStats {
    u32 indexed, indexed_items, indexed_containers, index_overflow;
    u32 taken, dropped, containers_stored;
    u32 picks, pick_tests;
    u32 last_pick_us, last_index_us;
} OskWitemsStats;
void osk_witems_stats(OskWitemsStats *out);

/* ------------------------------------------------------------------ save blobs (engine/save chunks, app writes) */
/* 'INVT' v4: player inventory + active effects. 'WITM' v2: taken refs + dropped items. 'LOOT' v2: modified containers
 * + merchants. Each ends with the extra data of its items; older versions load. Returns bytes written (0 = does not fit). */
u32 osk_inv_save(void *dst, u32 cap);
OskResult osk_inv_load(const void *src, u32 size);
u32 osk_witems_save(void *dst, u32 cap);
OskResult osk_witems_load(const void *src, u32 size);
u32 osk_loot_save(void *dst, u32 cap);
OskResult osk_loot_load(const void *src, u32 size);

/* Memory used by the module's fixed storage (bytes, excluding the record key columns). */
u32 osk_inventory_static_bytes(void);

#ifdef __cplusplus
}
#endif

#endif
