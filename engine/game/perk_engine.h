/* Perk entry points, data driven: the original's BGSPerkEntry evaluation over the 'PRKE' table (osk/records_ext.h).
 *
 * A perk has entries of three types: a quest entry starts a quest and sets a stage, an ability entry gives a spell, an
 * entry-point entry changes one of 92 values the game asks for ("Mod Attack Damage", "Modify Buy Prices", ...) when
 * its conditions hold. The entry points, their filter tabs and the functions are the tables of TESV.exe (0x12560d0,
 * 0x12566e8); the order of evaluation is its insertion order (0x54f9f0): per entry point, higher priority first, then
 * lower rank, so the last entry applied is the one of lowest priority.
 *
 * An OskPerkOwner keeps the entries of the perks one actor has, sorted by entry point. It changes only when a perk is
 * added or removed; asking for a value walks the entries of that entry point alone (first[ep] .. first[ep + 1]) and
 * allocates nothing. The storage is the caller's. Game thread only. */
#ifndef OSK_GAME_PERK_ENGINE_H
#define OSK_GAME_PERK_ENGINE_H

#include <osk/records_dialogue.h>
#include <osk/records_ext.h>

#include "game/perks.h"

#ifdef __cplusplus
extern "C" {
#endif

/* clang-format off */
/* X(id, ID, name, tabs, result, "tabs after the perk owner") */
#define OSK_EP_LIST(X) \
    X( 0, CALCULATE_WEAPON_DAMAGE, "Calculate Weapon Damage", 3, 0, "Weapon|Target") \
    X( 1, CALCULATE_MY_CRITICAL_HIT_CHANCE, "Calculate My Critical Hit Chance", 3, 0, "Weapon|Target") \
    X( 2, CALCULATE_MY_CRITICAL_HIT_DAMAGE, "Calculate My Critical Hit Damage", 3, 0, "Weapon|Target") \
    X( 3, CALCULATE_MINE_EXPLODE_CHANCE, "Calculate Mine Explode Chance", 2, 0, "Item") \
    X( 4, ADJUST_LIMB_DAMAGE, "Adjust Limb Damage", 3, 0, "Attacker|Attacker Weapon") \
    X( 5, ADJUST_BOOK_SKILL_POINTS, "Adjust Book Skill Points", 1, 0, "") \
    X( 6, MODIFY_RECOVERED_HEALTH, "Modify Recovered Health", 1, 0, "") \
    X( 7, GET_SHOULD_ATTACK, "Get Should Attack", 2, 0, "Attacker") \
    X( 8, MODIFY_BUY_PRICES, "Modify Buy Prices", 2, 0, "Target") \
    X( 9, ADD_LEVELED_LIST_ON_DEATH, "Add Leveled List On Death", 2, 1, "Target") \
    X(10, GET_MAX_CARRY_WEIGHT, "Get Max Carry Weight", 1, 0, "") \
    X(11, MODIFY_ADDICTION_CHANCE, "Modify Addiction Chance", 1, 0, "") \
    X(12, MODIFY_ADDICTION_DURATION, "Modify Addiction Duration", 1, 0, "") \
    X(13, MODIFY_POSITIVE_CHEM_DURATION, "Modify Positive Chem Duration", 1, 0, "") \
    X(14, ACTIVATE, "Activate", 2, 2, "Target") \
    X(15, IGNORE_RUNNING_DURING_DETECTION, "Ignore Running During Detection", 1, 0, "") \
    X(16, IGNORE_BROKEN_LOCK, "Ignore Broken Lock", 1, 0, "") \
    X(17, MODIFY_ENEMY_CRITICAL_HIT_CHANCE, "Modify Enemy Critical Hit Chance", 3, 0, "Weapon|Target") \
    X(18, MODIFY_SNEAK_ATTACK_MULT, "Modify Sneak Attack Mult", 3, 0, "Weapon|Target") \
    X(19, MODIFY_MAX_PLACEABLE_MINES, "Modify Max Placeable Mines", 1, 0, "") \
    X(20, MODIFY_BOW_ZOOM, "Modify Bow Zoom", 2, 0, "Weapon") \
    X(21, MODIFY_RECOVER_ARROW_CHANCE, "Modify Recover Arrow Chance", 1, 0, "") \
    X(22, MODIFY_SKILL_USE, "Modify Skill Use", 1, 0, "") \
    X(23, MODIFY_TELEKINESIS_DISTANCE, "Modify Telekinesis Distance", 1, 0, "") \
    X(24, MODIFY_TELEKINESIS_DAMAGE_MULT, "Modify Telekinesis Damage Mult", 1, 0, "") \
    X(25, MODIFY_TELEKINESIS_DAMAGE, "Modify Telekinesis Damage", 2, 0, "Target") \
    X(26, MOD_BASHING_DAMAGE, "Mod Bashing Damage", 2, 0, "Target") \
    X(27, MOD_POWER_ATTACK_STAMINA, "Mod Power Attack Stamina", 2, 0, "Weapon") \
    X(28, MOD_POWER_ATTACK_DAMAGE, "Mod Power Attack Damage", 3, 0, "Weapon|Target") \
    X(29, MOD_SPELL_MAGNITUDE, "Mod Spell Magnitude", 3, 0, "Spell|Target") \
    X(30, MOD_SPELL_DURATION, "Mod Spell Duration", 3, 0, "Spell|Target") \
    X(31, MOD_SECONDARY_VALUE_WEIGHT, "Mod Secondary Value Weight", 3, 0, "Spell|Target") \
    X(32, MOD_ARMOR_WEIGHT, "Mod Armor Weight", 2, 0, "Item") \
    X(33, MOD_INCOMING_STAGGER, "Mod Incoming Stagger", 2, 0, "Attacker") \
    X(34, MOD_TARGET_STAGGER, "Mod Target Stagger", 2, 0, "Target") \
    X(35, MOD_ATTACK_DAMAGE, "Mod Attack Damage", 3, 0, "Weapon|Target") \
    X(36, MOD_INCOMING_DAMAGE, "Mod Incoming Damage", 3, 0, "Attacker|Attacker Weapon") \
    X(37, MOD_TARGET_DAMAGE_RESISTANCE, "Mod Target Damage Resistance", 3, 0, "Weapon|Target") \
    X(38, MOD_SPELL_COST, "Mod Spell Cost", 2, 0, "Spell") \
    X(39, MOD_PERCENT_BLOCKED, "Mod Percent Blocked", 1, 0, "") \
    X(40, MOD_SHIELD_DEFLECT_ARROW_CHANCE, "Mod Shield Deflect Arrow Chance", 1, 0, "") \
    X(41, MOD_INCOMING_SPELL_MAGNITUDE, "Mod Incoming Spell Magnitude", 2, 0, "Spell") \
    X(42, MOD_INCOMING_SPELL_DURATION, "Mod Incoming Spell Duration", 2, 0, "Spell") \
    X(43, MOD_PLAYER_INTIMIDATION, "Mod Player Intimidation", 2, 0, "Target") \
    X(44, MOD_PLAYER_REPUTATION, "Mod Player Reputation", 1, 0, "") \
    X(45, MOD_FAVOR_POINTS, "Mod Favor Points", 2, 0, "Target") \
    X(46, MOD_BRIBE_AMOUNT, "Mod Bribe Amount", 2, 0, "Target") \
    X(47, MOD_DETECTION_LIGHT, "Mod Detection Light", 2, 0, "Target") \
    X(48, MOD_DETECTION_MOVEMENT, "Mod Detection Movement", 2, 0, "Target") \
    X(49, MOD_SOUL_GEM_RECHARGE, "Mod Soul Gem Recharge", 2, 0, "Item") \
    X(50, SET_SWEEP_ATTACK, "Set Sweep Attack", 2, 0, "Weapon") \
    X(51, APPLY_COMBAT_HIT_SPELL, "Apply Combat Hit Spell", 3, 4, "Weapon|Target") \
    X(52, APPLY_BASHING_SPELL, "Apply Bashing Spell", 2, 4, "Target") \
    X(53, APPLY_REANIMATE_SPELL, "Apply Reanimate Spell", 3, 4, "Spell|Target") \
    X(54, SET_BOOLEAN_GRAPH_VARIABLE, "Set Boolean Graph Variable", 1, 5, "") \
    X(55, MOD_SPELL_CASTING_SOUND_EVENT, "Mod Spell Casting Sound Event", 2, 0, "Spell") \
    X(56, MODIFY_PICKPOCKET_CHANCE, "Modify Pickpocket Chance", 3, 0, "Target|Item") \
    X(57, MODIFY_DETECTION_SNEAK_SKILL, "Modify Detection Sneak Skill", 2, 0, "Target") \
    X(58, MODIFY_FALLING_DAMAGE, "Modify Falling Damage", 1, 0, "") \
    X(59, MODIFY_LOCKPICK_SWEET_SPOT, "Modify Lockpick Sweet Spot", 2, 0, "Locked Ref") \
    X(60, MODIFY_SELL_PRICES, "Modify Sell Prices", 2, 0, "Target") \
    X(61, CAN_PICKPOCKET_EQUIPPED_ITEM, "Can Pickpocket Equipped Item", 3, 0, "Target|Item") \
    X(62, MODIFY_LOCKPICK_LEVEL_ALLOWED, "Modify Lockpick level allowed", 1, 0, "") \
    X(63, SET_LOCKPICK_STARTING_ARC, "Set Lockpick Starting Arc", 1, 0, "") \
    X(64, SET_PROGRESSION_PICKING, "Set Progression Picking", 1, 0, "") \
    X(65, MAKE_LOCKPICKS_UNBREAKABLE, "Make lockpicks unbreakable ", 1, 0, "") \
    X(66, MODIFY_ALCHEMY_EFFECTIVENESS, "Modify Alchemy Effectiveness", 1, 0, "") \
    X(67, APPLY_WEAPON_SWING_SPELL, "Apply Weapon Swing Spell", 3, 4, "Attacker|Attacker Weapon") \
    X(68, MODIFY_COMMANDED_ACTOR_LIMIT, "Modify Commanded Actor Limit", 2, 0, "Spell") \
    X(69, APPLY_SNEAKING_SPELL, "Apply Sneaking Spell", 1, 4, "") \
    X(70, MODIFY_PLAYER_MAGIC_SLOWDOWN, "Modify Player Magic Slowdown", 2, 0, "Spell") \
    X(71, MODIFY_WARD_MAGICKA_ABSORPTION_PCT, "Modify Ward Magicka Absorption Pct", 2, 0, "Spell") \
    X(72, MODIFY_INITIAL_INGREDIENT_EFFECTS_LEARNED, "Modify Initial Ingredient Effects Learned", 2, 0, "Spell") \
    X(73, PURIFY_ALCHEMY_INGREDIENTS, "Purify Alchemy Ingredients", 1, 0, "") \
    X(74, FILTER_ACTIVATION, "Filter Activation", 2, 0, "Target") \
    X(75, CAN_DUAL_CAST_SPELL, "Can dual cast spell", 2, 0, "Spell") \
    X(76, MODIFY_TEMPERING_HEALTH, "Modify Tempering Health", 2, 0, "Item") \
    X(77, MODIFY_ENCHANTMENT_POWER, "Modify Enchantment Power", 3, 0, "Enchantment|Item") \
    X(78, MODIFY_SOUL_PCT_CAPTURED_TO_WEAPON, "Modify Soul Pct Captured to Weapon", 3, 0, "Target|Item") \
    X(79, MOD_SOUL_GEM_ENCHANTING, "Mod Soul Gem Enchanting", 3, 0, "Enchantment|Item") \
    X(80, MOD_NUM_APPLIED_ENCHANTMENTS_ALLOWED, "Mod # applied enchantments allowed", 1, 0, "") \
    X(81, SET_ACTIVATE_LABEL, "Set Activate Label", 2, 6, "Target") \
    X(82, MOD_SHOUT_OK, "Mod Shout OK", 1, 0, "") \
    X(83, MOD_POISON_DOSE_COUNT, "Mod Poison Dose Count", 3, 0, "Weapon|Spell") \
    X(84, SHOULD_APPLY_PLACED_ITEM, "Should Apply Placed Item", 3, 0, "Target|Item") \
    X(85, MODIFY_ARMOR_RATING, "Modify Armor Rating", 2, 0, "Item") \
    X(86, MODIFY_LOCKPICKING_CRIME_CHANCE, "Modify lockpicking crime chance", 2, 0, "Locked Ref") \
    X(87, MODIFY_INGREDIENTS_HARVESTED, "Modify ingredients harvested", 2, 0, "Item") \
    X(88, MODIFY_SPELL_RANGE_LOC, "Modify Spell Range (Target Loc.)", 2, 0, "Spell") \
    X(89, MODIFY_POTIONS_CREATED, "Modify Potions Created", 2, 0, "Spell") \
    X(90, MODIFY_LOCKPICKING_KEY_REWARD_CHANCE, "Modify lockpicking key reward chance", 2, 0, "Locked Ref") \
    X(91, ALLOW_MOUNT_ACTOR, "Allow Mount Actor", 2, 0, "Target")
/* clang-format on */
enum {
#define OSK_EP_ENUM_(id, ID, name, tabs, result, names) OSK_EP_##ID = id,
    OSK_EP_LIST(OSK_EP_ENUM_)
#undef OSK_EP_ENUM_
    OSK_EP_COUNT = 92
};
enum { /* what an entry point yields; a function only acts on entry points of its type */
    OSK_EPR_VALUE = 0, OSK_EPR_LEVELED_LIST = 1, OSK_EPR_ACTIVATE = 2, OSK_EPR_SPELL = 4, OSK_EPR_GRAPH_VARIABLE = 5,
    OSK_EPR_TEXT = 6
};
enum { /* OskRecPerkEntry.function */
    OSK_EPF_NULL = 0, OSK_EPF_SET = 1, OSK_EPF_ADD = 2, OSK_EPF_MULTIPLY = 3,
    OSK_EPF_ADD_RANGE = 4,             /* v += random(a, b) */
    OSK_EPF_ADD_AV_MULT = 5,           /* v += AV * b */
    OSK_EPF_ABS = 6, OSK_EPF_NEG_ABS = 7,
    OSK_EPF_ADD_LEVELED_LIST = 8, OSK_EPF_ADD_ACTIVATE_CHOICE = 9, OSK_EPF_SELECT_SPELL = 10, OSK_EPF_SELECT_TEXT = 11,
    OSK_EPF_SET_TO_AV_MULT = 12,       /* v = AV * b */
    OSK_EPF_MULTIPLY_AV_MULT = 13,     /* v *= AV * b */
    OSK_EPF_MULTIPLY_1_PLUS_AV_MULT = 14, /* v *= 1 + AV * b */
    OSK_EPF_SET_TEXT = 15, OSK_EPF_COUNT = 16
};
const char *osk_perk_ep_name(int ep);       /* NULL = no such entry point */
int osk_perk_ep_tabs(int ep);               /* filter tabs = arguments of a query (1..3), 0 = no such entry point */
int osk_perk_ep_result(int ep);             /* OSK_EPR_*, -1 = no such entry point */
int osk_perk_function_result(int function); /* the OSK_EPR_* a function acts on, -1 = none */

/* What the evaluation asks the game. Any callback may be NULL (conditions then fail, AVs are 0, random gives lo). */
typedef struct OskPerkFns {
    /* One condition of a tab: 1 = holds. `subject` is the tab's argument (a reference or a base form), the target is
     * none, as in TESV.exe 0x54fe89. The engine does the OR / AND grouping; a quest system's list evaluator called with
     * one condition fits. */
    int (*cond)(void *user, const OskRecCond *c, u32 subject);
    f32 (*actor_value)(void *user, u32 owner, int av);
    f32 (*random)(void *user, f32 lo, f32 hi);
    /* ability entries: the spell comes and goes with the perk; quest entries: start the quest, set the stage (once, on add) */
    void (*add_spell)(void *user, u32 owner, u32 spell);
    void (*remove_spell)(void *user, u32 owner, u32 spell);
    void (*quest_stage)(void *user, u32 quest, u32 stage);
    void *user;
} OskPerkFns;
/* value <op> comparison of a condition (c->op). */
int osk_perk_cond_compare(const OskRecCond *c, f32 value, f32 comparison);

/* The 'PRKE' payload of the mounted paks, NULL = none (a records.osk before v1.6). */
const void *osk_perk_table(void);

typedef struct OskPerkDef { /* one perk in the table, in place */
    u32 form;
    const OskRecPerkEntry *entries;
    const OskRecPerkCond *conds;
    const OskRecCond *perk_conds;
    u32 entry_count, cond_count, perk_cond_count;
    u32 next_perk;              /* the next rank, 0 = none */
} OskPerkDef;
int osk_perk_def(const void *table, u32 perk, OskPerkDef *out); /* 0 = not in the table, or a broken row */
/* The perk's own requirements (skill level, the perk before it) for `subject`. 1 when it has none. */
int osk_perk_available(const OskPerkDef *d, const OskPerkFns *fns, u32 subject);

/* What an entry point is worked out for, beyond its tabs: the EP* conditions read it. Set around a query, zeroes otherwise;
 * the owner's cond callback hands it on (osk_perk_asked, never NULL). */
typedef struct OskPerkAsk {
    u32 effect;                 /* EPAlchemyEffectHasKeyword: the MGEF of what is being mixed */
    u8 poison;                  /* EPAlchemyGetMakingPoison */
    u8 pad[3];
} OskPerkAsk;
void osk_perk_ask(const OskPerkAsk *what); /* NULL = nothing */
const OskPerkAsk *osk_perk_asked(void);

typedef struct OskPerkActive {
    const OskRecPerkEntry *entry;
    const OskRecPerkCond *conds; /* entry->cond_count of them */
    u32 perk;
    u8 tab_mask;                /* tabs with conditions */
    u8 pad[3];
} OskPerkActive;                /* 16 B on a 32-bit target */

typedef struct OskPerkOwner {
    OskPerkActive *active;      /* by entry point, then order of evaluation */
    u32 *perks;                 /* sorted */
    const void *table;
    const OskPerkFns *fns;
    u32 ref;                    /* the owner's reference (actor values, abilities) */
    u16 active_cap, perk_cap, perk_count;
    u16 first[OSK_EP_COUNT + 1];
    u32 refused;                /* entries or perks lost because the storage was full */
} OskPerkOwner;

/* Every entry point entry of Skyrim.esm and Update.esm fits in 450 OskPerkActive, every perk in 375; an NPC has a handful. */
void osk_perks_init(OskPerkOwner *o, u32 ref, const void *table, const OskPerkFns *fns, OskPerkActive *active, u32 active_cap,
                    u32 *perks, u32 perk_cap);
int osk_perks_has(const OskPerkOwner *o, u32 perk); /* binary search */
/* 1 = changed. A perk that is not in the table is still had (osk_perks_has). `quiet`: no quest stage (loading a save;
 * the spells are given again). Adding is all or nothing: 0 and nothing changed when the storage is full. */
int osk_perks_add(OskPerkOwner *o, u32 perk, int quiet);
int osk_perks_remove(OskPerkOwner *o, u32 perk);
void osk_perks_clear(OskPerkOwner *o);              /* removes every perk, spells included */
static inline u32 osk_perks_entry_count(const OskPerkOwner *o, int ep) {
    return (u32)ep < OSK_EP_COUNT ? (u32)(o->first[ep + 1] - o->first[ep]) : 0u;
}

/* ------------------------------------------------------------------ queries
 * args = the arguments of the entry point's tabs, args[0] the perk owner's reference; nargs must be osk_perk_ep_tabs.
 * A missing argument (0) fails entries that have conditions on its tab. */

/* The value after every entry that applies (OSK_EPR_VALUE); v unchanged when nothing does. */
f32 osk_perk_value(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs, f32 v);
static inline f32 osk_perk_value1(const OskPerkOwner *o, int ep, f32 v) { return osk_perk_value(o, ep, &o->ref, 1, v); }
static inline f32 osk_perk_value2(const OskPerkOwner *o, int ep, u32 a, f32 v) {
    const u32 args[2] = {o->ref, a};
    return osk_perk_value(o, ep, args, 2, v);
}
static inline f32 osk_perk_value3(const OskPerkOwner *o, int ep, u32 a, u32 b, f32 v) {
    const u32 args[3] = {o->ref, a, b};
    return osk_perk_value(o, ep, args, 3, v);
}
/* OSK_EPR_SPELL: the spell chosen, 0 = none. Several entries: the last one evaluated wins (as in the original). */
u32 osk_perk_spell(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs);
/* Every entry that applies, in order (leveled lists, activate choices: label, form = the spell, stage_or_flags bit 0 =
 * run at once). Returns how many there are; at most cap are written. */
u32 osk_perk_collect(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs, const OskPerkActive **out, u32 cap);
/* OSK_EPR_TEXT / OSK_EPR_GRAPH_VARIABLE: 'STRP' offset of the last text, 0 = none. */
OskRecStr osk_perk_text(const OskPerkOwner *o, int ep, const u32 *args, u32 nargs);
/* Do the conditions of one entry hold for these arguments? */
int osk_perk_entry_applies(const OskPerkOwner *o, const OskPerkActive *a, const u32 *args, u32 nargs);

/* ------------------------------------------------------------------ the perks without a query in perks.h
 * Plain questions for modules that have only a has-perk callback; all numbers are Skyrim.esm's. */

#define OSK_PERK_ALCHEMIST_2 0x000C07CAu
#define OSK_PERK_ALCHEMIST_3 0x000C07CBu
#define OSK_PERK_ALCHEMIST_4 0x000C07CCu
#define OSK_PERK_ALCHEMIST_5 0x000C07CDu
#define OSK_PERK_ENCHANTER_2 0x000C367Cu
#define OSK_PERK_ENCHANTER_3 0x000C367Du
#define OSK_PERK_ENCHANTER_4 0x000C367Eu
#define OSK_PERK_ENCHANTER_5 0x000C367Fu

static inline int osk_perk_on_(OskPerkHasFn has, void *u, u32 perk) { return has && has(u, perk); }

/* Intense Flames: fire spells on a target under 20 % health break its confidence (-99) for this many seconds; not the
 * undead, daedra or dwarven machines (`immune`). 0 = no effect. */
static inline f32 osk_perk_intense_flames_seconds(OskPerkHasFn has, void *u, f32 target_health_pct, int immune) {
    return !immune && target_health_pct < 0.20f && osk_perk_on_(has, u, OSK_PERK_INTENSE_FLAMES) ? 15.f : 0.f;
}
/* Deep Freeze: frost spells on a target under 20 % health paralyse it for this many seconds; `immune` = a dragon, or
 * the keyword ImmuneParalysis. */
static inline f32 osk_perk_deep_freeze_seconds(OskPerkHasFn has, void *u, f32 target_health_pct, int immune) {
    return !immune && target_health_pct < 0.20f && osk_perk_on_(has, u, OSK_PERK_DEEP_FREEZE) ? 3.f : 0.f;
}
/* Disintegrate: shock spells do this much extra damage to a target under 15 % health and turn it to ash; `immune` =
 * the keyword MagicNoDistintegrate (sic). */
static inline f32 osk_perk_disintegrate_damage(OskPerkHasFn has, void *u, f32 target_health_pct, int immune) {
    return !immune && target_health_pct < 0.15f && osk_perk_on_(has, u, OSK_PERK_DISINTEGRATE) ? 200.f : 0.f;
}
/* Necromage: spells on the undead (keyword ActorTypeUndead) x1.25 magnitude, x1.5 duration. */
static inline f32 osk_perk_necromage_magnitude(OskPerkHasFn has, void *u, int target_undead) {
    return target_undead && osk_perk_on_(has, u, OSK_PERK_NECROMAGE) ? 1.25f : 1.f;
}
static inline f32 osk_perk_necromage_duration(OskPerkHasFn has, void *u, int target_undead) {
    return target_undead && osk_perk_on_(has, u, OSK_PERK_NECROMAGE) ? 1.5f : 1.f;
}
/* Avoid Death: health healed at once when it falls under 10 %, once a day (hours_since: game hours since the last time,
 * < 0 = never). */
#define OSK_PERK_AVOID_DEATH_ABILITY 0x000A3F65u
static inline f32 osk_perk_avoid_death_heal(OskPerkHasFn has, void *u, f32 health_pct, f32 hours_since) {
    return health_pct < 0.10f && (hours_since < 0.f || hours_since >= 24.f) && osk_perk_on_(has, u, OSK_PERK_AVOID_DEATH) ? 250.f : 0.f;
}
/* Summoner: how much farther away atronachs and the dead can be raised (x1, x2, x3). */
static inline f32 osk_perk_summon_range_mult(OskPerkHasFn has, void *u) {
    return osk_perk_on_(has, u, OSK_PERK_SUMMONER_2) ? 3.f : osk_perk_on_(has, u, OSK_PERK_SUMMONER_1) ? 2.f : 1.f;
}
/* Sweep: a sideways power attack with a greatsword, battleaxe or warhammer hits everyone in front. */
static inline int osk_perk_sweeps(OskPerkHasFn has, void *u, int two_handed_melee, int side_power_attack) {
    return two_handed_melee && side_power_attack && osk_perk_on_(has, u, OSK_PERK_SWEEP);
}
/* Critical Shot: percent chance of a critical hit with a bow, and what it multiplies the critical damage by. */
static inline f32 osk_perk_bow_crit_chance(OskPerkHasFn has, void *u) {
    return osk_perk_on_(has, u, OSK_PERK_CRIT_SHOT_3) ? 20.f : osk_perk_on_(has, u, OSK_PERK_CRIT_SHOT_2) ? 15.f
         : osk_perk_on_(has, u, OSK_PERK_CRIT_SHOT_1) ? 10.f : 0.f;
}
static inline f32 osk_perk_bow_crit_damage_mult(OskPerkHasFn has, void *u) {
    return osk_perk_on_(has, u, OSK_PERK_CRIT_SHOT_3) ? 1.5f : osk_perk_on_(has, u, OSK_PERK_CRIT_SHOT_2) ? 1.25f : 1.f;
}
/* Persuasion: what the speech skill needed is multiplied by. The perk's quest entry (PerksQuest 0x5F596 stage 60) does
 * this by setting the globals SpeechEasy .. SpeechVeryHard to x0.7: use one or the other, not both. */
static inline f32 osk_perk_persuasion_need_mult(OskPerkHasFn has, void *u) {
    return osk_perk_on_(has, u, OSK_PERK_PERSUASION) ? 0.7f : 1.f;
}
/* Intimidation is twice as successful. */
static inline f32 osk_perk_intimidation_mult(OskPerkHasFn has, void *u) {
    return osk_perk_on_(has, u, OSK_PERK_INTIMIDATION) ? 2.f : 1.f;
}
/* Advanced Armors: tempering of scaled and steel plate armor counts double. */
static inline f32 osk_perk_advanced_armors_mult(OskPerkHasFn has, void *u, int scaled_or_steel_plate) {
    return scaled_or_steel_plate && osk_perk_on_(has, u, OSK_PERK_ADV_ARMORS) ? 2.f : 1.f;
}
/* Alchemist / Enchanter: x1.2 .. x2.0 by the highest rank. */
static inline f32 osk_perk_alchemist_mult(OskPerkHasFn has, void *u) {
    static const u32 k[5] = {OSK_PERK_ALCHEMIST_1, OSK_PERK_ALCHEMIST_2, OSK_PERK_ALCHEMIST_3, OSK_PERK_ALCHEMIST_4, OSK_PERK_ALCHEMIST_5};
    for (int i = 5; i-- > 0;) if (osk_perk_on_(has, u, k[i])) return 1.2f + 0.2f * (f32)i;
    return 1.f;
}
static inline f32 osk_perk_enchanter_mult(OskPerkHasFn has, void *u) {
    static const u32 k[5] = {OSK_PERK_ENCHANTER_1, OSK_PERK_ENCHANTER_2, OSK_PERK_ENCHANTER_3, OSK_PERK_ENCHANTER_4, OSK_PERK_ENCHANTER_5};
    for (int i = 5; i-- > 0;) if (osk_perk_on_(has, u, k[i])) return 1.2f + 0.2f * (f32)i;
    return 1.f;
}
/* Snakeblood: +50 poison resistance (ability 0x105F2D). */
static inline f32 osk_perk_poison_resist_bonus(OskPerkHasFn has, void *u) {
    return osk_perk_on_(has, u, OSK_PERK_SNAKEBLOOD) ? 50.f : 0.f;
}

#ifdef __cplusplus
}
#endif

#endif
