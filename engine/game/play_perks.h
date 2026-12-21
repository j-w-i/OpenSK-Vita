/* The perk entry points outside a blow (combat_perks.h) and a spell (magic.h): crafting, locks, activation, summons,
 * books, movement. One function per entry point, with the starting value, the order of the arguments and the rounding of
 * TESV.exe, so a caller cannot ask it wrongly.
 *
 * `o` may be NULL: the answer is then what somebody without perks gets. Give the engine's number in and use the one that
 * comes back in place of the has-perk helpers of perks.h / perk_engine.h for the same perks, never on top of them. */
#ifndef OSK_GAME_PLAY_PERKS_H
#define OSK_GAME_PLAY_PERKS_H

#include "game/perk_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ the body */
/* "Get Max Carry Weight" (10): actor value CarryWeight through the perks. */
f32 osk_pperk_carry_weight(const OskPerkOwner *o, f32 carry_weight);
/* "Mod Armor Weight" (32): what ONE worn piece weighs (Conditioning, Unhindered, the Steed Stone: 0). */
f32 osk_pperk_armor_weight(const OskPerkOwner *o, u32 armor, f32 weight);
/* "Modify Recovered Health" (6): health that comes back on its own, per second. */
f32 osk_pperk_regen_health(const OskPerkOwner *o, f32 per_second);
/* "Adjust Book Skill Points" (5): levels a skill book teaches, 1 without perks. */
u32 osk_pperk_book_points(const OskPerkOwner *o);
/* "Modify Skill Use" (22): skill XP of one use, after the use multiplier and offset. */
f32 osk_pperk_skill_use(const OskPerkOwner *o, f32 xp);
/* "Allow Mount Actor" (91): may the rider mount something that is not a horse? */
int osk_pperk_can_mount(const OskPerkOwner *rider, u32 mount);
/* "Set Boolean Graph Variable" (54): is this behaviour graph variable on (bPerkQuickDraw, ...)? Case does not matter. */
int osk_pperk_graph_variable(const OskPerkOwner *o, const char *name);

/* ------------------------------------------------------------------ activation */
/* "Filter Activation" (74): 1 = the target cannot be activated at all (no label, no default action). */
int osk_pperk_activation_blocked(const OskPerkOwner *o, u32 target);
/* "Activate" (14): the extra choices, in order; at most cap into out, returns how many there are. entry->label is the 'STRP'
 * text, entry->form the spell, entry->stage_or_flags bit 0 = it runs at once in place of the default action. */
u32 osk_pperk_activate_choices(const OskPerkOwner *o, u32 target, const OskPerkActive **out, u32 cap);
/* "Set Activate Label" (81): 'STRP' offset of the verb, 0 = the target's own. */
OskRecStr osk_pperk_activate_label(const OskPerkOwner *o, u32 target);
/* "Add Leveled List On Death" (9): LVLI forms added to what `target` dropped when the owner killed it. */
u32 osk_pperk_death_lists(const OskPerkOwner *killer, u32 target, u32 *out, u32 cap);
/* "Modify Ingredients Harvested" (87): how many come off a plant that gives `count`. */
u32 osk_pperk_harvest(const OskPerkOwner *o, u32 item, u32 count);
/* "Can Pickpocket Equipped Item" (61) and "Should Apply Placed Item" (84: a poison slipped into a pocket is drunk). */
int osk_pperk_can_steal_worn(const OskPerkOwner *thief, u32 target, u32 item);
int osk_pperk_applies_placed(const OskPerkOwner *thief, u32 target, u32 item);

/* ------------------------------------------------------------------ locks and traps */
typedef struct OskLockPerks {
    f32 sweet_spot_mult;    /* "Modify Lockpick Sweet Spot" (59) */
    f32 start_arc_deg;      /* "Set Lockpick Starting Arc" (63): the pick starts this near the solution, 0 = anywhere */
    f32 crime_chance;       /* "Modify lockpicking crime chance" (86), 0..1: picking it can be seen */
    f32 key_chance;         /* "Modify lockpicking key reward chance" (90), 0..1: the key comes with it */
    u8 unbreakable;         /* "Make lockpicks unbreakable" (65) */
    u8 broken_lock_level;   /* "Ignore Broken Lock" (16): how broken a lock may be to be picked, 1 or 2 */
    u8 pad[2];
} OskLockPerks;
void osk_pperk_lock(const OskPerkOwner *o, u32 locked_ref, OskLockPerks *out);
/* Half width of the sweet spot in degrees as TESV.exe 0x870598 has it: lock_mult is the lock's fSweetSpot<level>. */
f32 osk_lock_sweet_spot(f32 lock_mult, f32 skill, u32 broken_picks, const OskLockPerks *p);
/* "Calculate Mine Explode Chance" (3), 0..1: touching a placed mine or rune sets it off. */
f32 osk_pperk_mine_explodes(const OskPerkOwner *o, u32 mine);
/* "Modify Max Placeable Mines" (19): runes the player can have out (iMaxPlayerRunes). */
u32 osk_pperk_max_mines(const OskPerkOwner *o);

/* ------------------------------------------------------------------ crafting */
/* Power of one effect (its MGEF) of a potion or poison by Alchemy skill: fAlchemyIngredientInitMult, fAlchemySkillFactor,
 * "Modify Alchemy Effectiveness" (66), whose perks ask what the effect is and whether a poison is being made. */
f32 osk_pperk_alchemy_power(const OskPerkOwner *o, f32 skill, u32 effect, int poison);
/* "Purify Alchemy Ingredients" (73): only the good effects of a potion and the bad ones of a poison stay. */
int osk_pperk_purifies(const OskPerkOwner *o);
/* "Modify Potions Created" (89). `potion` = the form of what is made. */
u32 osk_pperk_potions_made(const OskPerkOwner *o, u32 potion);
/* "Modify Initial Ingredient Effects Learned" (72): effects eating one teaches, 1 without perks, at most effect_count. */
u32 osk_pperk_ingredient_effects(const OskPerkOwner *o, u32 ingredient, u32 effect_count);
/* Power of an enchantment by skill: 1 + skill / 100 x (fEnchantingSkillFactor - 1), then "Modify Enchantment Power" (77). */
f32 osk_pperk_enchant_power(const OskPerkOwner *o, u32 enchantment, u32 item, f32 skill, f32 magnitude);
/* "Mod Soul Gem Enchanting" (79): charge a soul gives the weapon being enchanted. */
f32 osk_pperk_enchant_charge(const OskPerkOwner *o, u32 enchantment, u32 item, f32 charge);
/* "Mod # applied enchantments allowed" (80): 1 without perks. */
u32 osk_pperk_enchantments_allowed(const OskPerkOwner *o);
/* "Modify Tempering Health" (76): improvement step (0 plain, 1 Fine .. 6 Legendary and on) `item` reaches from step `now`. */
u32 osk_pperk_temper(const OskPerkOwner *o, u32 item, f32 skill, u32 now);

/* ------------------------------------------------------------------ souls and poisons */
/* iSoulLevelValuePetty .. Grand of a soul 1..5 (0 = none). */
f32 osk_soul_charge(u32 soul_level);
/* The soul (1 petty .. 5 grand) of a creature of this level: iLesserSoulActorLevel .. iGrandSoulActorLevel. */
u32 osk_soul_of_level(u32 actor_level);
/* "Mod Soul Gem Recharge" (49): charge one soul gem puts back into `weapon`. */
f32 osk_pperk_recharge(const OskPerkOwner *o, u32 weapon, u32 soul_level);
/* "Modify Soul Pct Captured to Weapon" (78): charge killing `target` puts back into the enchanted `weapon`. */
f32 osk_pperk_soul_siphon(const OskPerkOwner *killer, u32 target, u32 weapon, u32 target_level);
/* "Mod Poison Dose Count" (83): hits one vial is good for, at least 1. */
u32 osk_pperk_poison_doses(const OskPerkOwner *o, u32 weapon, u32 poison);

#ifdef __cplusplus
}
#endif

#endif
