/* Skyrim LE playable perk FormIDs & pure gameplay-effect helpers (verified directly against Skyrim.esm).
 * All helpers take a `has_perk(user, form_id)` predicate so core modules (magic, combat, ui, app) stay decoupled. */
#ifndef OSK_GAME_PERKS_H
#define OSK_GAME_PERKS_H

#include <osk/actor_values.h>
#include <osk/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*OskPerkHasFn)(void *user, u32 perk_form);

/* ---- Magic: Dual Casting (0x153CD..0x153D1) ---- */
#define OSK_PERK_ALT_DUAL_CAST  0x000153CDu
#define OSK_PERK_CONJ_DUAL_CAST 0x000153CEu
#define OSK_PERK_DEST_DUAL_CAST 0x000153CFu
#define OSK_PERK_ILL_DUAL_CAST  0x000153D0u
#define OSK_PERK_REST_DUAL_CAST 0x000153D1u

/* ---- Magic: Novice / Apprentice / Adept / Expert / Master cost-halving (25 perks) ---- */
#define OSK_PERK_ALT_NOVICE     0x000F2CA6u
#define OSK_PERK_ALT_APPRENTICE 0x000C44B7u
#define OSK_PERK_ALT_ADEPT      0x000C44B8u
#define OSK_PERK_ALT_EXPERT     0x000C44B9u
#define OSK_PERK_ALT_MASTER     0x000C44BAu

#define OSK_PERK_CONJ_NOVICE     0x000F2CA7u
#define OSK_PERK_CONJ_APPRENTICE 0x000C44BBu
#define OSK_PERK_CONJ_ADEPT      0x000C44BCu
#define OSK_PERK_CONJ_EXPERT     0x000C44BDu
#define OSK_PERK_CONJ_MASTER     0x000C44BEu

#define OSK_PERK_DEST_NOVICE     0x000F2CA8u
#define OSK_PERK_DEST_APPRENTICE 0x000C44BFu
#define OSK_PERK_DEST_ADEPT      0x000C44C0u
#define OSK_PERK_DEST_EXPERT     0x000C44C1u
#define OSK_PERK_DEST_MASTER     0x000C44C2u

#define OSK_PERK_ILL_NOVICE     0x000F2CA9u
#define OSK_PERK_ILL_APPRENTICE 0x000C44C3u
#define OSK_PERK_ILL_ADEPT      0x000C44C4u
#define OSK_PERK_ILL_EXPERT     0x000C44C5u
#define OSK_PERK_ILL_MASTER     0x000C44C6u

#define OSK_PERK_REST_NOVICE     0x000F2CAAu
#define OSK_PERK_REST_APPRENTICE 0x000C44C7u
#define OSK_PERK_REST_ADEPT      0x000C44C8u
#define OSK_PERK_REST_EXPERT     0x000C44C9u
#define OSK_PERK_REST_MASTER     0x000C44CAu

/* ---- Magic: Destruction ---- */
#define OSK_PERK_AUG_FLAMES_1   0x000581E7u
#define OSK_PERK_AUG_FLAMES_2   0x0010FCF8u
#define OSK_PERK_AUG_FROST_1    0x000581EAu
#define OSK_PERK_AUG_FROST_2    0x0010FCF9u
#define OSK_PERK_AUG_SHOCK_1    0x00058200u
#define OSK_PERK_AUG_SHOCK_2    0x0010FCFAu
#define OSK_PERK_INTENSE_FLAMES 0x000F392Eu
#define OSK_PERK_DEEP_FREEZE    0x000F3933u
#define OSK_PERK_DISINTEGRATE   0x000F3F0Eu
#define OSK_PERK_IMPACT         0x000153D2u

/* ---- Magic: Restoration ---- */
#define OSK_PERK_REGENERATION   0x000581F8u
#define OSK_PERK_RECOVERY_1     0x000581F4u
#define OSK_PERK_RECOVERY_2     0x000581F5u
#define OSK_PERK_RESPITE        0x000581F9u
#define OSK_PERK_NECROMAGE      0x000581E4u
#define OSK_PERK_WARD_ABSORB    0x00068BCCu
#define OSK_PERK_AVOID_DEATH    0x000A3F64u

/* ---- Magic: Alteration ---- */
#define OSK_PERK_MAGIC_RES_1    0x00053128u
#define OSK_PERK_MAGIC_RES_2    0x00053129u
#define OSK_PERK_MAGIC_RES_3    0x0005312Au
#define OSK_PERK_MAGE_ARMOR_1   0x000D7999u
#define OSK_PERK_MAGE_ARMOR_2   0x000D799Au
#define OSK_PERK_MAGE_ARMOR_3   0x000D799Bu
#define OSK_PERK_STABILITY      0x000581FCu
#define OSK_PERK_ATRONACH       0x000581F7u

/* ---- Magic: Illusion & Conjuration ---- */
#define OSK_PERK_QUIET_CASTING  0x000581FDu
#define OSK_PERK_SUMMONER_1     0x00105F30u
#define OSK_PERK_SUMMONER_2     0x00105F31u
#define OSK_PERK_ATROMANCY      0x000CB419u

/* ---- Combat: One-Handed / Two-Handed / Archery / Block ---- */
#define OSK_PERK_ARMSMAN_1      0x000BABE4u
#define OSK_PERK_ARMSMAN_2      0x00079343u
#define OSK_PERK_ARMSMAN_3      0x00079342u
#define OSK_PERK_ARMSMAN_4      0x00079344u
#define OSK_PERK_ARMSMAN_5      0x00079345u
#define OSK_PERK_FIGHTING_STANCE 0x00052D50u
#define OSK_PERK_SAVAGE_STRIKE  0x0003AF81u
#define OSK_PERK_CRIT_CHARGE    0x000CB406u
#define OSK_PERK_DUAL_FLURRY_1  0x00106256u
#define OSK_PERK_DUAL_FLURRY_2  0x00106257u
#define OSK_PERK_DUAL_SAVAGERY  0x00106258u

#define OSK_PERK_BARBARIAN_1    0x000BABE8u
#define OSK_PERK_BARBARIAN_2    0x00079346u
#define OSK_PERK_BARBARIAN_3    0x00079347u
#define OSK_PERK_BARBARIAN_4    0x00079348u
#define OSK_PERK_BARBARIAN_5    0x00079349u
#define OSK_PERK_CHAMP_STANCE   0x00052D51u
#define OSK_PERK_DEV_BLOW       0x00052D52u
#define OSK_PERK_SWEEP          0x0003AF9Eu

#define OSK_PERK_OVERDRAW_1     0x000BABEDu
#define OSK_PERK_OVERDRAW_2     0x0007934Au
#define OSK_PERK_OVERDRAW_3     0x0007934Bu
#define OSK_PERK_OVERDRAW_4     0x0007934Du
#define OSK_PERK_OVERDRAW_5     0x00079354u
#define OSK_PERK_POWER_SHOT     0x00058F62u
#define OSK_PERK_EAGLE_EYE      0x00058F61u
#define OSK_PERK_RANGER         0x00058F63u
#define OSK_PERK_BULLSEYE       0x00058F64u
#define OSK_PERK_STEADY_HAND_1  0x00103ADAu
#define OSK_PERK_STEADY_HAND_2  0x00103ADBu
#define OSK_PERK_QUICK_SHOT     0x00105F19u
#define OSK_PERK_CRIT_SHOT_1    0x00105F1Cu
#define OSK_PERK_CRIT_SHOT_2    0x00105F1Eu
#define OSK_PERK_CRIT_SHOT_3    0x00105F1Fu

#define OSK_PERK_SHIELD_WALL_1  0x000BCCAEu
#define OSK_PERK_SHIELD_WALL_2  0x00079355u
#define OSK_PERK_SHIELD_WALL_3  0x00079356u
#define OSK_PERK_SHIELD_WALL_4  0x00079357u
#define OSK_PERK_SHIELD_WALL_5  0x00079358u
#define OSK_PERK_DEFLECT_ARROWS 0x00058F68u
#define OSK_PERK_ELEM_PROTECT   0x00058F69u
#define OSK_PERK_POWER_BASH     0x00058F67u
#define OSK_PERK_DEADLY_BASH    0x0005F594u
#define OSK_PERK_DISARM_BASH    0x00058F66u
#define OSK_PERK_BLOCK_RUNNER   0x00106253u
#define OSK_PERK_SILENT_ROLL    0x00105F23u
#define OSK_PERK_SHIELD_CHARGE  0x00058F6Au

/* ---- Armor: Heavy / Light ---- */
#define OSK_PERK_JUGGERNAUT_1   0x000BCD2Au
#define OSK_PERK_JUGGERNAUT_2   0x0007935Eu
#define OSK_PERK_JUGGERNAUT_3   0x00079361u
#define OSK_PERK_JUGGERNAUT_4   0x00079362u
#define OSK_PERK_JUGGERNAUT_5   0x00079374u
#define OSK_PERK_WELL_FITTED    0x00058F6Fu
#define OSK_PERK_MATCH_HEAVY    0x00107832u
#define OSK_PERK_CONDITIONING   0x00058F6Du
#define OSK_PERK_CUSHIONED      0x000BCD2Bu
#define OSK_PERK_TOWER_STRENGTH 0x00058F6Cu
#define OSK_PERK_FISTS_OF_STEEL 0x00058F6Eu
#define OSK_PERK_REFLECT_BLOWS  0x00105F33u

#define OSK_PERK_AGILE_DEF_1    0x000BE123u
#define OSK_PERK_AGILE_DEF_2    0x00079376u
#define OSK_PERK_AGILE_DEF_3    0x00079389u
#define OSK_PERK_AGILE_DEF_4    0x00079391u
#define OSK_PERK_AGILE_DEF_5    0x00079392u
#define OSK_PERK_CUSTOM_FIT     0x00051B1Bu
#define OSK_PERK_MATCH_LIGHT    0x00051B17u
#define OSK_PERK_UNHINDERED     0x00051B1Cu
#define OSK_PERK_WIND_WALKER    0x00105F22u
#define OSK_PERK_DEFT_MOVEMENT  0x00107831u

/* ---- Stealth / Pickpocket / Speech / Crafting ---- */
#define OSK_PERK_STEALTH_1      0x000BE126u
#define OSK_PERK_STEALTH_2      0x000C07C6u
#define OSK_PERK_STEALTH_3      0x000C07C7u
#define OSK_PERK_STEALTH_4      0x000C07C8u
#define OSK_PERK_STEALTH_5      0x000C07C9u
#define OSK_PERK_BACKSTAB       0x00058210u
#define OSK_PERK_DEADLY_AIM     0x001036F0u
#define OSK_PERK_ASSASSIN_BLADE 0x00058211u
#define OSK_PERK_MUFFLED_MOVE   0x00058213u
#define OSK_PERK_SILENCE        0x00105F24u

#define OSK_PERK_EXTRA_POCKETS  0x00096590u

#define OSK_PERK_HAGGLING_1     0x000BE128u
#define OSK_PERK_HAGGLING_2     0x000C07CEu
#define OSK_PERK_HAGGLING_3     0x000C07CFu
#define OSK_PERK_HAGGLING_4     0x000C07D0u
#define OSK_PERK_HAGGLING_5     0x000C07D1u
#define OSK_PERK_ALLURE         0x00058F75u
#define OSK_PERK_MERCHANT       0x00058F7Au
#define OSK_PERK_FENCE          0x00058F79u
#define OSK_PERK_PERSUASION     0x001090A2u
#define OSK_PERK_INTIMIDATION   0x00105F29u

#define OSK_PERK_ADV_ARMORS     0x000CB414u
#define OSK_PERK_ALCHEMIST_1    0x000BE127u
#define OSK_PERK_PHYSICIAN      0x00058215u
#define OSK_PERK_BENEFACTOR     0x00058216u
#define OSK_PERK_POISONER       0x00058217u
#define OSK_PERK_SNAKEBLOOD     0x00105F2Cu

#define OSK_PERK_ENCHANTER_1    0x000BEE97u
#define OSK_PERK_TWIN_SOULS     0x000D5F1Cu
#define OSK_PERK_FIRE_ENCH      0x00058F80u
#define OSK_PERK_FROST_ENCH     0x00058F81u
#define OSK_PERK_STORM_ENCH     0x00058F82u
#define OSK_PERK_INSIGHT_ENCH   0x00058F7Eu
#define OSK_PERK_CORPUS_ENCH    0x00058F7Du
#define OSK_PERK_EXTRA_EFFECT   0x00058F7Fu

/* ---- Pure helper queries ---- */
static inline int osk_perk_rank_count(OskPerkHasFn has, void *u, const u32 *ids, int n) {
    if (!has) return 0;
    int r = 0;
    for (int i = 0; i < n; i++)
        if (has(u, ids[i])) r++;
    return r;
}

/* Dual-casting perk FormID for magic skill AV 18..22 (0 if not a magic school). */
static inline u32 osk_perk_dual_cast_for_skill(int skill_av) {
    static const u32 k[5] = {OSK_PERK_ALT_DUAL_CAST, OSK_PERK_CONJ_DUAL_CAST, OSK_PERK_DEST_DUAL_CAST,
                             OSK_PERK_ILL_DUAL_CAST, OSK_PERK_REST_DUAL_CAST};
    return (skill_av >= OSK_AV_ALTERATION && skill_av <= OSK_AV_RESTORATION) ? k[skill_av - OSK_AV_ALTERATION] : 0u;
}

/* Cost-halving perk FormID for magic skill AV 18..22 and MGEF minimum skill tier (0/25/50/75/100). */
static inline u32 osk_perk_spell_tier_for_skill(int skill_av, u32 min_skill) {
    static const u32 k[5][5] = {
        {OSK_PERK_ALT_NOVICE, OSK_PERK_ALT_APPRENTICE, OSK_PERK_ALT_ADEPT, OSK_PERK_ALT_EXPERT, OSK_PERK_ALT_MASTER},
        {OSK_PERK_CONJ_NOVICE, OSK_PERK_CONJ_APPRENTICE, OSK_PERK_CONJ_ADEPT, OSK_PERK_CONJ_EXPERT, OSK_PERK_CONJ_MASTER},
        {OSK_PERK_DEST_NOVICE, OSK_PERK_DEST_APPRENTICE, OSK_PERK_DEST_ADEPT, OSK_PERK_DEST_EXPERT, OSK_PERK_DEST_MASTER},
        {OSK_PERK_ILL_NOVICE, OSK_PERK_ILL_APPRENTICE, OSK_PERK_ILL_ADEPT, OSK_PERK_ILL_EXPERT, OSK_PERK_ILL_MASTER},
        {OSK_PERK_REST_NOVICE, OSK_PERK_REST_APPRENTICE, OSK_PERK_REST_ADEPT, OSK_PERK_REST_EXPERT, OSK_PERK_REST_MASTER},
    };
    if (skill_av < OSK_AV_ALTERATION || skill_av > OSK_AV_RESTORATION) return 0u;
    const int tier = min_skill >= 100u ? 4 : min_skill >= 75u ? 3 : min_skill >= 50u ? 2 : min_skill >= 25u ? 1 : 0;
    return k[skill_av - OSK_AV_ALTERATION][tier];
}

/* 0.5x spell magicka cost when the caster holds the matching school+tier perk (Novice..Master), else 1.0x. */
static inline f32 osk_perk_spell_cost_mult(OskPerkHasFn has, void *u, int skill_av, u32 min_skill) {
    const u32 p = osk_perk_spell_tier_for_skill(skill_av, min_skill);
    return (has && p && has(u, p)) ? 0.5f : 1.f;
}

/* Augmented Flames / Frost / Shock multiplier (1.0 / 1.25 / 1.50) from resist_av (41 fire, 42 shock, 43 frost). */
static inline f32 osk_perk_element_mult(OskPerkHasFn has, void *u, int resist_av) {
    if (!has) return 1.f;
    static const u32 kFire[2] = {OSK_PERK_AUG_FLAMES_1, OSK_PERK_AUG_FLAMES_2};
    static const u32 kShock[2] = {OSK_PERK_AUG_SHOCK_1, OSK_PERK_AUG_SHOCK_2};
    static const u32 kFrost[2] = {OSK_PERK_AUG_FROST_1, OSK_PERK_AUG_FROST_2};
    int r = 0;
    if (resist_av == 41) r = osk_perk_rank_count(has, u, kFire, 2);
    else if (resist_av == 42) r = osk_perk_rank_count(has, u, kShock, 2);
    else if (resist_av == 43) r = osk_perk_rank_count(has, u, kFrost, 2);
    return 1.f + 0.25f * (f32)r;
}

/* Armsman / Barbarian / Overdraw weapon damage multiplier (1.0 .. 2.0) by skill AV (6=1H, 7=2H, 8=Marksman). */
static inline f32 osk_perk_weapon_damage_mult(OskPerkHasFn has, void *u, int skill_av) {
    static const u32 k1h[5] = {OSK_PERK_ARMSMAN_1, OSK_PERK_ARMSMAN_2, OSK_PERK_ARMSMAN_3, OSK_PERK_ARMSMAN_4, OSK_PERK_ARMSMAN_5};
    static const u32 k2h[5] = {OSK_PERK_BARBARIAN_1, OSK_PERK_BARBARIAN_2, OSK_PERK_BARBARIAN_3, OSK_PERK_BARBARIAN_4, OSK_PERK_BARBARIAN_5};
    static const u32 kbow[5] = {OSK_PERK_OVERDRAW_1, OSK_PERK_OVERDRAW_2, OSK_PERK_OVERDRAW_3, OSK_PERK_OVERDRAW_4, OSK_PERK_OVERDRAW_5};
    int r = 0;
    if (skill_av == OSK_AV_ONE_HANDED) r = osk_perk_rank_count(has, u, k1h, 5);
    else if (skill_av == OSK_AV_TWO_HANDED) r = osk_perk_rank_count(has, u, k2h, 5);
    else if (skill_av == OSK_AV_MARKSMAN) r = osk_perk_rank_count(has, u, kbow, 5);
    return 1.f + 0.20f * (f32)r;
}

/* Juggernaut / Agile Defender armor multiplier (1.0 .. 2.0) by skill AV (11=Heavy, 12=Light). */
static inline f32 osk_perk_armor_mult(OskPerkHasFn has, void *u, int skill_av) {
    static const u32 kh[5] = {OSK_PERK_JUGGERNAUT_1, OSK_PERK_JUGGERNAUT_2, OSK_PERK_JUGGERNAUT_3, OSK_PERK_JUGGERNAUT_4, OSK_PERK_JUGGERNAUT_5};
    static const u32 kl[5] = {OSK_PERK_AGILE_DEF_1, OSK_PERK_AGILE_DEF_2, OSK_PERK_AGILE_DEF_3, OSK_PERK_AGILE_DEF_4, OSK_PERK_AGILE_DEF_5};
    int r = 0;
    if (skill_av == OSK_AV_HEAVY_ARMOR) r = osk_perk_rank_count(has, u, kh, 5);
    else if (skill_av == OSK_AV_LIGHT_ARMOR) r = osk_perk_rank_count(has, u, kl, 5);
    return 1.f + 0.20f * (f32)r;
}

/* Shield Wall block multiplier (1.0, 1.20, 1.25, 1.30, 1.35, 1.40). */
static inline f32 osk_perk_block_mult(OskPerkHasFn has, void *u) {
    static const u32 k[5] = {OSK_PERK_SHIELD_WALL_1, OSK_PERK_SHIELD_WALL_2, OSK_PERK_SHIELD_WALL_3, OSK_PERK_SHIELD_WALL_4, OSK_PERK_SHIELD_WALL_5};
    const int r = osk_perk_rank_count(has, u, k, 5);
    return r > 0 ? 1.15f + 0.05f * (f32)r : 1.f;
}

/* Stealth detection reduction multiplier (1.0, 0.80, 0.75, 0.70, 0.65, 0.60). */
static inline f32 osk_perk_stealth_detect_mult(OskPerkHasFn has, void *u) {
    static const u32 k[5] = {OSK_PERK_STEALTH_1, OSK_PERK_STEALTH_2, OSK_PERK_STEALTH_3, OSK_PERK_STEALTH_4, OSK_PERK_STEALTH_5};
    const int r = osk_perk_rank_count(has, u, k, 5);
    return r > 0 ? 0.85f - 0.05f * (f32)r : 1.f;
}

/* Haggling price bonus fraction (0.0, 0.10, 0.15, 0.20, 0.25, 0.30). */
static inline f32 osk_perk_haggling_bonus(OskPerkHasFn has, void *u) {
    static const u32 k[5] = {OSK_PERK_HAGGLING_1, OSK_PERK_HAGGLING_2, OSK_PERK_HAGGLING_3, OSK_PERK_HAGGLING_4, OSK_PERK_HAGGLING_5};
    const int r = osk_perk_rank_count(has, u, k, 5);
    return r > 0 ? 0.05f + 0.05f * (f32)r : 0.f;
}

/* The same perks on what the player pays: their "Modify Buy Prices" entries are not 1 / (1 + bonus). */
static inline f32 osk_perk_haggling_buy_mult(OskPerkHasFn has, void *u) {
    static const u32 k[5] = {OSK_PERK_HAGGLING_1, OSK_PERK_HAGGLING_2, OSK_PERK_HAGGLING_3, OSK_PERK_HAGGLING_4, OSK_PERK_HAGGLING_5};
    static const f32 m[6] = {1.f, 0.91f, 0.87f, 0.83f, 0.80f, 0.77f};
    return m[osk_perk_rank_count(has, u, k, 5)];
}
#define OSK_PERK_ALLURE_BUY_MULT  0.91f
#define OSK_PERK_ALLURE_SELL_MULT 1.10f

/* Recovery magicka regen multiplier (1.0, 1.25, 1.50). */
static inline f32 osk_perk_magicka_regen_mult(OskPerkHasFn has, void *u) {
    static const u32 k[2] = {OSK_PERK_RECOVERY_1, OSK_PERK_RECOVERY_2};
    return 1.f + 0.25f * (f32)osk_perk_rank_count(has, u, k, 2);
}

/* Alteration Magic Resistance passive bonus (0, 10, 20, 30 percent). */
static inline f32 osk_perk_magic_resist_bonus(OskPerkHasFn has, void *u) {
    static const u32 k[3] = {OSK_PERK_MAGIC_RES_1, OSK_PERK_MAGIC_RES_2, OSK_PERK_MAGIC_RES_3};
    return 10.f * (f32)osk_perk_rank_count(has, u, k, 3);
}

#ifdef __cplusplus
}
#endif

#endif
